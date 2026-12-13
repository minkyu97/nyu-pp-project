// test_reach_vgc.cpp
//
// Tests for reach_vgc.h, for both reach_vgc and reach_vgc_store: on every
// graph and for every tau in TAUS, reach must be the set that bfs_seq reaches
// (checker.h reach_mismatch), and the statistics must be consistent with it;
// reach_vgc_store may expand a vertex up to once per worker, so its edge and
// expansion counts are checked against bounds, exact with one worker. The
// suite runs once in a child `test_reach_vgc --threads <P> <variant>` for
// each P in THREAD_COUNTS and each variant (cas: reach_vgc, store:
// reach_vgc_store); the child sets PARLAY_NUM_THREADS to P before its first
// ParlayLib call. Cases where they must die run as
// `test_reach_vgc --source <variant> <n> <s>` (path graph on n vertices) or
// `test_reach_vgc --tau-zero <variant>`.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "checker.h"
#include "generators.h"
#include "graph.h"
#include "graph_testing.h"
#include "reach_vgc.h"
#include "testing.h"

using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::Reach;
using vgc::ReachStats;
using vgc::UNREACHED;
using vgc::VertexId;
using vgc::testing::can_reserve;
using vgc::testing::Child;
using vgc::testing::EdgeList;
using vgc::testing::expect_died;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::from_edges;
using vgc::testing::random_edges;
using vgc::testing::run_child;
using vgc::testing::self_path;
using vgc::testing::skip;
using vgc::testing::symmetric;

static const char* const THREAD_COUNTS[] = {"1", "2", "3", "8"};
static const char* const VARIANTS[] = {"cas", "store"};

// A budget so large that no local search runs out of it.
static const size_t HUGE_TAU = std::numeric_limits<size_t>::max();

static const size_t TAUS[] = {1, 2, 7, 64, 512, HUGE_TAU};

static const EdgeId HEAVY = vgc::detail::VGC_HEAVY_DEGREE;

// Seconds that one child may take for the whole suite.
static const int SUITE_TIMEOUT_SECONDS = 120;

static std::string show_tau(size_t tau) {
  return tau == HUGE_TAU ? "huge" : std::to_string(tau);
}

static std::string show(uint64_t x) { return std::to_string(x); }

using ReachFn = parlay::sequence<Reach> (*)(const Graph&, VertexId, size_t,
                                            ReachStats*);

// The function under test. store: reach_vgc_store, which reports expansions
// and may expand a vertex once per worker, so up to max_claims times (the
// worker count); reach_vgc expands every reached vertex once (max_claims 1).
struct Variant {
  const char* name;
  ReachFn run;
  bool store;
  size_t max_claims;
};

static Variant variant(const std::string& name, size_t workers) {
  if (name == "cas")
    return {"reach_vgc",
            [](const Graph& g, VertexId s, size_t tau, ReachStats* st) {
              return vgc::reach_vgc(g, s, tau, st);
            },
            false, 1};
  if (name == "store")
    return {"reach_vgc_store",
            [](const Graph& g, VertexId s, size_t tau, ReachStats* st) {
              return vgc::reach_vgc_store(g, s, tau, st);
            },
            true, workers};
  fprintf(stderr, "unknown variant %s\n", name.c_str());
  exit(2);
}

// Runs of reach_vgc_store checked with statistics, and those that expanded
// some vertex more than once; printed at the end of the suite.
struct Duplicates {
  size_t runs = 0, runs_with = 0, expansions = 0, edges = 0;
};
static Duplicates duplicates;

// What bfs_seq's distances say about any correct run.
struct Expected {
  size_t reached = 0;
  EdgeId edges = 0;                // sum of the out-degrees of reached vertices
  std::vector<size_t> level_sizes; // vertices at each distance
  bool has_heavy = false;          // a reached vertex has degree > HEAVY
};

static Expected expected(const Graph& g, const parlay::sequence<Dist>& dist) {
  Expected ex;
  for (size_t v = 0; v < g.n; v++) {
    if (dist[v] == UNREACHED)
      continue;
    auto d = static_cast<size_t>(dist[v]);
    if (d >= ex.level_sizes.size())
      ex.level_sizes.resize(d + 1, 0);
    ex.level_sizes[d]++;
    ex.reached++;
    EdgeId deg = g.degree(static_cast<VertexId>(v));
    ex.edges += deg;
    ex.has_heavy = ex.has_heavy || deg > HEAVY;
  }
  return ex;
}

// Checks the statistics of a run against what every run must report: the
// edges of the reached vertices, each examined once (reach_vgc_store: each
// expansion of a vertex examines its edges, and a vertex is expanded between
// 1 and max_claims times); frontier sizes that add up, start with the source
// and cover at most the expansions; no more rounds than BFS levels. With
// tau = 1, the frontiers are the BFS levels (reach_vgc_store: as multisets
// with duplicates); with a huge tau and no heavy vertex, there is one round.
static bool check_stats(const ReachStats& st, const Expected& ex, size_t tau,
                        const Variant& v, const std::string& at) {
  auto differ = [&](const char* what, uint64_t got, const std::string& want) {
    return fail("%s: %s = %llu, expected %s", at.c_str(), what,
                static_cast<unsigned long long>(got), want.c_str());
  };
  // Between x and max_claims * x, as a string.
  auto range = [&](uint64_t x) {
    return v.max_claims == 1
               ? show(x)
               : show(x) + " to " + show(v.max_claims) + " * " + show(x);
  };
  size_t expanded = ex.reached; // vertex expansions
  if (!v.store) {
    if (st.edges_examined != ex.edges)
      return differ("edges_examined", st.edges_examined, show(ex.edges));
    if (st.expansions != 0)
      return differ("expansions", st.expansions, "0 (not counted)");
  } else {
    if (st.expansions < ex.reached || st.expansions > v.max_claims * ex.reached)
      return differ("expansions", st.expansions, range(ex.reached));
    if (st.edges_examined < ex.edges ||
        st.edges_examined > v.max_claims * ex.edges)
      return differ("edges_examined", st.edges_examined, range(ex.edges));
    if (st.expansions == ex.reached && st.edges_examined != ex.edges)
      return differ("edges_examined", st.edges_examined,
                    show(ex.edges) + " (no duplicate expansion)");
    expanded = st.expansions;
    duplicates.runs++;
    if (st.expansions > ex.reached) {
      duplicates.runs_with++;
      duplicates.expansions += st.expansions - ex.reached;
      duplicates.edges += st.edges_examined - ex.edges;
    }
  }
  if (!st.keep_sizes)
    return fail("%s: keep_sizes was reset", at.c_str());
  if (st.frontier_sizes.size() != st.rounds)
    return differ("frontier_sizes.size()", st.frontier_sizes.size(),
                  "rounds = " + show(st.rounds));
  if (st.rounds == 0 || st.frontier_sizes[0] != 1)
    return differ("rounds", st.rounds, "a first frontier of size 1");
  if (st.rounds > ex.level_sizes.size())
    return differ("rounds", st.rounds,
                  "<= BFS levels = " + show(ex.level_sizes.size()));
  size_t total = 0, largest = 0;
  for (size_t k : st.frontier_sizes) {
    if (k == 0)
      return fail("%s: an empty frontier was counted", at.c_str());
    total += k;
    largest = std::max(largest, k);
  }
  if (st.frontier_total != total)
    return differ("frontier_total", st.frontier_total,
                  "the sum of frontier_sizes = " + show(total));
  if (st.max_frontier != largest)
    return differ("max_frontier", st.max_frontier,
                  "the largest frontier size = " + show(largest));
  if (total > expanded)
    return differ("frontier_total", total, "<= expansions = " + show(expanded));
  if (st.searches < total)
    return differ("searches", st.searches, ">= frontier_total");
  if (st.budget_stops > st.searches)
    return differ("budget_stops", st.budget_stops, "<= searches");
  if (st.max_search_edges > st.edges_examined)
    return differ("max_search_edges", st.max_search_edges, "<= edges_examined");
  if (st.heavy_vertices > total)
    return differ("heavy_vertices", st.heavy_vertices, "<= frontier_total");
  if (tau == 1) {
    for (size_t r = 0; r < st.rounds; r++)
      if (st.frontier_sizes[r] < ex.level_sizes[r] ||
          (v.max_claims == 1 && st.frontier_sizes[r] != ex.level_sizes[r]))
        return differ(("tau 1 frontier_sizes[" + show(r) + "]").c_str(),
                      st.frontier_sizes[r],
                      (v.max_claims == 1 ? "" : ">= ") +
                          std::string("the BFS level size ") +
                          show(ex.level_sizes[r]));
    if (st.rounds != ex.level_sizes.size())
      return differ("tau 1 rounds", st.rounds,
                    "BFS levels = " + show(ex.level_sizes.size()));
  }
  if (tau == HUGE_TAU && !ex.has_heavy &&
      (st.rounds != 1 || st.budget_stops != 0))
    return fail("%s: rounds = %zu and budget_stops = %zu, expected 1 and 0 "
                "(no heavy vertex)",
                at.c_str(), st.rounds, st.budget_stops);
  return true;
}

enum class Plain { No, Too };

// Runs v from s with every tau in taus, with statistics, and checks reach
// against bfs_seq and the statistics against its distances; with Plain::Too,
// also checks runs without statistics, the ones benchmarks time. Reports the
// first difference of each run, if any.
static bool check(const Variant& v, const Graph& g, VertexId s,
                  const std::string& what, Plain plain = Plain::No,
                  const std::vector<size_t>& taus = {std::begin(TAUS),
                                                     std::end(TAUS)}) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  Expected ex = expected(g, dist);
  bool ok = true;
  for (size_t tau : taus) {
    std::string at = std::string(v.name) + " " + what + " (s = " + show(s) +
                     ", tau = " + show_tau(tau) + ")";
    if (plain == Plain::Too) {
      std::string err = vgc::reach_mismatch(v.run(g, s, tau, nullptr), dist);
      if (!err.empty()) {
        ok = fail("%s: %s", at.c_str(), err.c_str());
        continue;
      }
    }
    // Whatever *stats held before must be overwritten.
    ReachStats st;
    st.rounds = st.max_frontier = st.frontier_total = st.searches = 7;
    st.budget_stops = st.heavy_vertices = 7;
    st.edges_examined = st.max_search_edges = st.expansions = 7;
    st.frontier_sizes.push_back(7);
    st.keep_sizes = true;
    std::string err = vgc::reach_mismatch(v.run(g, s, tau, &st), dist);
    if (!err.empty())
      ok = fail("%s with stats: %s", at.c_str(), err.c_str());
    else if (!check_stats(st, ex, tau, v, at))
      ok = false;
  }
  return ok;
}

struct SmallCase {
  const char* name;
  size_t n;
  EdgeList es;
};

static EdgeList concat(EdgeList a, const EdgeList& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// The hand-built graphs of test_bfs_frontier, each from every source.
static void test_small(const Variant& v) {
  EdgeList cycle = {{0, 1}, {1, 2}, {2, 0}, {2, 3}, {5, 0}};
  EdgeList triangles = {{0, 1}, {1, 2}, {2, 0}, {2, 3},
                        {3, 4}, {4, 5}, {5, 6}, {6, 4}};
  EdgeList dag_tail = {{1, 2}, {2, 3}, {3, 4}, {6, 4}, {4, 5}};
  EdgeList multi = {{0, 0}, {0, 1}, {0, 1}, {0, 0}, {1, 1}, {1, 2},
                    {1, 2}, {1, 0}, {2, 1}, {3, 3}, {3, 3}};
  EdgeList complete;
  for (int rep = 0; rep < 3; rep++)
    for (VertexId u = 0; u < 50; u++)
      for (VertexId v = 0; v < 50; v++)
        complete.push_back({u, v});
  EdgeList in_tree = {{1, 0}, {2, 1}, {3, 2}, {4, 3}, {5, 0}, {6, 5}};
  EdgeList ring = {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 0}, {0, 3}};

  const SmallCase cases[] = {
      {"cycle", 6, cycle},
      {"undirected cycle", 6, symmetric(cycle)},
      {"triangles", 7, symmetric(triangles)},
      {"dag long first", 7, concat({{0, 1}, {0, 6}}, dag_tail)},
      {"dag short first", 7, concat({{0, 6}, {0, 1}}, dag_tail)},
      {"multi", 4, multi},
      {"complete", 50, complete},
      {"sink source", 3, {{1, 0}, {2, 0}}},
      {"single vertex", 1, {}},
      {"single self-loop", 1, {{0, 0}}},
      {"no edges", 2, {}},
      {"one edge", 2, {{0, 1}}},
      {"in-tree", 7, in_tree},
      {"in-tree sym", 7, symmetric(in_tree)},
      {"ring", 5, ring},
  };
  for (const SmallCase& c : cases) {
    Graph g = from_edges(c.n, c.es);
    for (VertexId s = 0; s < c.n; s++)
      check(v, g, s, c.name, Plain::Too);
  }

  // Without keep_sizes, frontier_sizes stays empty.
  Graph g = from_edges(6, cycle);
  ReachStats st;
  st.frontier_sizes.push_back(7);
  v.run(g, 5, 1, &st);
  EXPECT(st.rounds == 5 && st.frontier_total == 5 && st.edges_examined == 5);
  EXPECT(st.frontier_sizes.empty() && !st.keep_sizes);
  EXPECT(st.expansions == (v.store ? 5 : 0));
}

// On a directed path from vertex 0, every local search walks tau hops (the
// last of them claims its vertex but does not expand it), so there are
// (n - 1) / tau + 1 rounds of one vertex each, whatever the worker count.
static void test_paths(const Variant& v, bool long_path) {
  const size_t n = 50000;
  Graph directed = vgc::chain(n, true);
  for (size_t tau : TAUS) {
    std::string at =
        std::string(v.name) + " directed path tau " + show_tau(tau);
    ReachStats st;
    auto reach = v.run(directed, 0, tau, &st);
    size_t want = (n - 1) / tau + 1;
    if (st.rounds != want || st.max_frontier != 1 || st.frontier_total != want)
      fail("%s: rounds = %zu, max_frontier = %zu, frontier_total = %zu, "
           "expected %zu, 1, %zu",
           at.c_str(), st.rounds, st.max_frontier, st.frontier_total, want,
           want);
    EXPECT(std::all_of(reach.begin(), reach.end(),
                       [](Reach x) { return x == 1; }));
  }
  check(v, directed, 0, "directed path", Plain::Too);
  check(v, directed, static_cast<VertexId>(n / 3), "directed path");
  check(v, vgc::chain(n, false), n / 2, "path", Plain::Too);
  if (long_path)
    check(v, vgc::chain(1000000, true), 0, "directed path", Plain::No,
          {1, 7, 512, HUGE_TAU});
}

static void test_grids(const Variant& v) {
  const size_t rows = 250, cols = 1600;
  for (bool directed : {false, true}) {
    Graph g = vgc::grid(rows, cols, directed);
    const char* name = directed ? "directed grid" : "grid";
    check(v, g, 0, name, Plain::Too);
    check(v, g, static_cast<VertexId>(177 * cols + 611), name);
  }
  check(v, vgc::grid(rows, cols, true), static_cast<VertexId>(rows * cols - 1),
        "directed grid");
  // Many rounds whose frontier has at most 3 vertices.
  check(v, vgc::grid(3, 30000), 1, "thin grid");
}

// Stars whose centre has many more out-edges than VGC_HEAVY_DEGREE, in
// shuffled order, so that the centre is expanded in parallel chunks.
static void test_stars(const Variant& v) {
  const size_t n = 200001;
  const VertexId c = 98765;
  std::vector<VertexId> leaves;
  for (VertexId v = 0; v < n; v++)
    if (v != c)
      leaves.push_back(v);
  std::mt19937_64 rng(5);
  std::shuffle(leaves.begin(), leaves.end(), rng);
  EdgeList out;
  for (VertexId v : leaves)
    out.push_back({c, v});
  EdgeList both = out;
  for (VertexId v : leaves)
    both.push_back({v, c});
  Graph out_star = from_edges(n, out);
  check(v, out_star, c, "out-star", Plain::Too);
  check(v, out_star, leaves[0], "out-star");
  Graph star = from_edges(n, both);
  check(v, star, c, "star");
  check(v, star, leaves[n / 2], "star");

  // From a leaf with a huge tau: the leaf's search claims the centre but must
  // not expand it; the centre is the second round, split into chunks.
  ReachStats st;
  st.keep_sizes = true;
  v.run(star, leaves[7], HUGE_TAU, &st);
  size_t chunks = (n - 1 + HEAVY - 1) / HEAVY;
  EXPECT(st.rounds == 2 && st.heavy_vertices == 1);
  EXPECT((st.frontier_sizes == std::vector<size_t>{1, 1}));
  EXPECT(st.searches == 1 + chunks);
}

// Out-degrees at the heavy threshold: a vertex of degree HEAVY is expanded
// inside a local search, one of degree HEAVY + 1 is deferred to the next
// round and expanded in two chunks.
static void test_heavy_threshold(const Variant& v) {
  const VertexId a = 1, b = 2;
  const size_t n = 3 + HEAVY + (HEAVY + 1);
  EdgeList es = {{0, a}, {0, b}};
  VertexId leaf = 3;
  for (EdgeId i = 0; i < HEAVY; i++)
    es.push_back({a, leaf++});
  for (EdgeId i = 0; i <= HEAVY; i++)
    es.push_back({b, leaf++});
  Graph g = from_edges(n, es);
  check(v, g, 0, "heavy threshold", Plain::Too);
  ReachStats st;
  st.keep_sizes = true;
  v.run(g, 0, HUGE_TAU, &st);
  EXPECT((st.frontier_sizes == std::vector<size_t>{1, 1}));
  EXPECT(st.heavy_vertices == 1 && st.searches == 3);
  EXPECT(st.max_search_edges == 2 + HEAVY);

  // A source of degree exactly HEAVY is light: one search, no chunks.
  check(v, g, a, "light source", Plain::Too);
  v.run(g, a, HUGE_TAU, &st);
  EXPECT(st.rounds == 1 && st.heavy_vertices == 0 && st.searches == 1);
  EXPECT(st.max_search_edges == HEAVY);

  // A heavy source: two chunks in the first round, nothing after.
  check(v, g, b, "heavy source", Plain::Too);
  v.run(g, b, HUGE_TAU, &st);
  EXPECT(st.rounds == 1 && st.heavy_vertices == 1 && st.searches == 2);
  EXPECT(st.max_search_edges == HEAVY);

  // A heavy source of degree exactly 2 * HEAVY: two full chunks, no empty
  // third one.
  EdgeList hub;
  for (VertexId v = 1; v <= 2 * HEAVY; v++)
    hub.push_back({0, v});
  Graph h = from_edges(2 * HEAVY + 1, hub);
  check(v, h, 0, "heavy source of degree 2 * HEAVY", Plain::Too);
  v.run(h, 0, HUGE_TAU, &st);
  EXPECT(st.rounds == 1 && st.heavy_vertices == 1 && st.searches == 2);
  EXPECT(st.max_search_edges == HEAVY);
}

// The source points to k hubs, each pointing to a random quarter of the
// vertices, so that the hubs' chunks compete for the same vertices.
static void test_contention(const Variant& v) {
  const uint64_t seed = 777;
  std::mt19937_64 rng(seed);
  const size_t n = 100000, k = 64;
  EdgeList es;
  for (VertexId h = 1; h <= k; h++) {
    es.push_back({0, h});
    for (size_t i = 0; i < n / 4; i++)
      es.push_back({h, static_cast<VertexId>(rng() % n)});
  }
  Graph g = from_edges(n, es);
  for (int rep = 0; rep < 3; rep++)
    check(v, g, 0, "contention seed " + show(seed),
          rep == 0 ? Plain::Too : Plain::No);

  // Complete graph with self-loops: every search finds most of its targets
  // already claimed.
  const size_t kn = 2000;
  Graph kg;
  kg.n = kn;
  kg.m = kn * kn;
  kg.offsets = parlay::tabulate(kn + 1, [&](size_t v) { return v * kn; });
  kg.edges = parlay::tabulate(
      kg.m, [&](size_t e) { return static_cast<VertexId>(e % kn); });
  check(v, kg, 0, "complete");
  check(v, kg, static_cast<VertexId>(kn - 1), "complete", Plain::No, {1, 512});
}

// A few hubs of degree about n / 4 on top of a sparse random graph, as in
// test_bfs_frontier, plus two large ones. Each worker count has its own seed.
static void test_hubs(const Variant& v, size_t workers) {
  const uint64_t seed = 4242 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 100, large = 2;
  for (int t = 0; t < trials + large; t++) {
    size_t n = t < trials ? 400 + rng() % 3600 : t == trials ? 100000 : 1000000;
    EdgeList es = random_edges(rng, n, n / 2);
    std::vector<VertexId> hubs(1 + rng() % 4);
    for (VertexId& h : hubs) {
      h = static_cast<VertexId>(rng() % n);
      for (size_t i = 0, deg = n / 5 + rng() % (n / 10); i < deg; i++)
        es.push_back({h, static_cast<VertexId>(rng() % n)});
      for (int i = 0; i < 2; i++)
        es.push_back({static_cast<VertexId>(rng() % n), h});
    }
    auto s = t % 2 == 0 ? hubs[0] : static_cast<VertexId>(rng() % n);
    check(v, from_edges(n, es), s,
          "hubs seed " + show(seed) + " trial " + std::to_string(t));
  }
}

// Each worker count has its own seed.
static void test_random(const Variant& v, size_t workers) {
  const uint64_t seed = 20261212 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 3000, medium = 20;
  // Odd trials are symmetric: only the smaller large graph.
  const size_t large[] = {1000000, 100000};
  const int total = trials + medium + static_cast<int>(std::size(large));
  for (int t = 0; t < total; t++) {
    size_t n, m;
    if (t < trials) {
      // Mostly sparse (many unreachable vertices), sometimes dense.
      n = 1 + rng() % 40;
      m = t % 4 == 0 ? rng() % (n * n + 1) : rng() % (2 * n + 1);
    } else if (t < trials + medium) {
      n = 1000 + rng() % 4000;
      m = n / 2 + rng() % (3 * n);
    } else {
      n = large[t - trials - medium];
      m = n + rng() % n;
    }
    EdgeList es = random_edges(rng, n, m);
    if (t % 2 == 1)
      es = symmetric(es);
    check(v, from_edges(n, es), static_cast<VertexId>(rng() % n),
          "random seed " + show(seed) + " trial " + std::to_string(t),
          t < trials ? Plain::Too : Plain::No);
  }
}

// Disconnected graphs: copies of a grid and a random graph side by side, from
// a source in each copy, so that most vertices stay unreached.
static void test_disconnected(const Variant& v, size_t workers) {
  std::mt19937_64 rng(31337 + workers);
  const size_t copies = 4, side = 120;
  EdgeList es;
  const size_t part = side * side;
  for (size_t c = 0; c < copies; c++) {
    auto base = static_cast<VertexId>(c * part);
    for (VertexId r = 0; r < side; r++)
      for (VertexId k = 0; k < side; k++) {
        VertexId v = base + r * side + k;
        if (k + 1 < side)
          es.push_back({v, v + 1});
        if (r + 1 < side)
          es.push_back({v, static_cast<VertexId>(v + side)});
      }
    // A few random edges inside the copy, never to another copy.
    for (size_t i = 0; i < part / 10; i++)
      es.push_back({static_cast<VertexId>(base + rng() % part),
                    static_cast<VertexId>(base + rng() % part)});
  }
  Graph directed = from_edges(copies * part, es);
  Graph undirected = from_edges(copies * part, symmetric(es));
  for (size_t c = 0; c < copies; c++) {
    auto s = static_cast<VertexId>(c * part + rng() % part);
    check(v, directed, s, "disconnected directed", Plain::Too);
    check(v, undirected, s, "disconnected");
  }
}

static void test_huge_m(const Variant& v) {
  // As in test_bfs_frontier: m > 2^32, with the edges that matter at indices
  // >= 2^32, behind an unreachable vertex 0 that owns edges [0, 2^32).
  const EdgeId big = EdgeId(1) << 32;
  const size_t bytes = (big + 2) * sizeof(VertexId);
  if (!can_reserve(bytes + (size_t(1) << 20))) {
    skip("huge-m: cannot reserve %zu GiB of address space (RAM + swap or "
         "ulimit -v too small)",
         bytes >> 30);
    return;
  }
  Graph g;
  g.n = 4;
  g.m = big + 2;
  g.offsets = {0, big, big + 1, big + 2, big + 2};
  g.edges = parlay::sequence<VertexId>::uninitialized(g.m);
  g.edges[0] = 0;
  g.edges[big] = 2;
  g.edges[big + 1] = 3;
  bool ok = true;
  for (size_t tau : {size_t(1), HUGE_TAU}) {
    ReachStats st;
    auto reach = v.run(g, 1, tau, &st);
    ok = ok && reach == parlay::sequence<Reach>{0, 1, 1, 1} &&
         st.edges_examined == 2 && st.rounds == (tau == 1 ? 3 : 1) &&
         st.expansions == (v.store ? 3 : 0);
  }
  EXPECT(ok);
  printf("RAN huge-m (%s): m = 2^32 + 2, %s\n", v.name,
         ok ? "passed" : "FAILED");
}

static int run_suite(const char* threads, const char* name, bool long_path) {
  // Before the first ParlayLib call, which starts the scheduler.
  setenv("PARLAY_NUM_THREADS", threads, 1);
  size_t workers = parlay::num_workers();
  const Variant v = variant(name, workers);
  printf("== %s, PARLAY_NUM_THREADS=%s: %zu workers\n", v.name, threads,
         workers);
  EXPECT(std::to_string(workers) == threads);
  test_small(v);
  test_paths(v, long_path);
  test_grids(v);
  test_stars(v);
  test_heavy_threshold(v);
  test_contention(v);
  test_hubs(v, workers);
  test_random(v, workers);
  test_disconnected(v, workers);
  test_huge_m(v);
  // Not a check: whether races double-claim depends on the schedule.
  if (v.store)
    printf("RAN %s duplicates: %zu of %zu runs expanded a vertex twice or "
           "more, %zu duplicate expansions, %zu duplicate edge visits\n",
           v.name, duplicates.runs_with, duplicates.runs, duplicates.expansions,
           duplicates.edges);
  return finish();
}

// Runs `self args` and expects exit status 1 with an "ERROR: " message
// containing want.
static void expect_fail(const std::vector<std::string>& args,
                        const std::string& want) {
  std::string shown;
  for (const std::string& a : args)
    shown += (shown.empty() ? "" : " ") + a;
  expect_died(run_child(self_path(), args), shown, 26, want);
}

static void test_bad_args() {
  for (const char* name : VARIANTS) {
    const std::string f = variant(name, 1).name;
    expect_fail({"--source", name, "5", "5"}, f + ": source 5 is not < n = 5");
    expect_fail({"--source", name, "5", "4294967295"},
                f + ": source 4294967295 is not < n = 5");
    expect_fail({"--source", name, "0", "0"}, f + ": source 0 is not < n = 0");
    expect_fail({"--tau-zero", name}, f + ": tau must be at least 1");
  }
}

static int child_main(int argc, char** argv) {
  if (argc == 4 && strcmp(argv[1], "--threads") == 0)
    return run_suite(argv[2], argv[3], strcmp(argv[2], THREAD_COUNTS[0]) == 0);
  if (argc == 5 && strcmp(argv[1], "--source") == 0) {
    size_t n = strtoull(argv[3], nullptr, 10);
    auto s = static_cast<VertexId>(strtoull(argv[4], nullptr, 10));
    auto reach = variant(argv[2], 1).run(vgc::chain(n), s, 512, nullptr);
    printf("returned reach of length %zu\n", reach.size());
    return 0;
  }
  if (argc == 3 && strcmp(argv[1], "--tau-zero") == 0) {
    auto reach = variant(argv[2], 1).run(vgc::chain(5), 0, 0, nullptr);
    printf("returned reach of length %zu\n", reach.size());
    return 0;
  }
  fprintf(stderr, "unknown arguments\n");
  return 2;
}

int main(int argc, char** argv) {
  if (argc > 1)
    return child_main(argc, argv);

  for (const char* name : VARIANTS)
    for (const char* threads : THREAD_COUNTS) {
      Child c = run_child(self_path(), {"--threads", threads, name}, "",
                          SUITE_TIMEOUT_SECONDS);
      fputs(c.out.c_str(), stdout);
      fflush(stdout);
      fputs(c.err.c_str(), stderr);
      if (c.status != 0)
        fail("suite %s with PARLAY_NUM_THREADS=%s: exit status %d", name,
             threads, c.status);
    }
  printf("expected failures:\n");
  test_bad_args();
  return finish();
}
