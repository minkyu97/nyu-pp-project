// test_bfs_frontier.cpp
//
// Tests for bfs_frontier.h: on every graph its distances must equal bfs_seq's,
// and its statistics must agree with those distances. The suite runs once in
// a child `test_bfs_frontier --threads <P>` for each P in THREAD_COUNTS; the
// child sets PARLAY_NUM_THREADS to P before its first ParlayLib call. Cases
// where bfs_frontier must die run as `test_bfs_frontier --source <n> <s>`
// (path graph on n vertices) or `test_bfs_frontier --too-many`.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_frontier.h"
#include "bfs_seq.h"
#include "generators.h"
#include "graph.h"
#include "graph_testing.h"
#include "testing.h"

using vgc::BfsStats;
using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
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

// Seconds that one child may take for the whole suite.
static const int SUITE_TIMEOUT_SECONDS = 60;

// The statistics a run must report, given the distances.
static BfsStats expected_stats(const Graph& g,
                               const parlay::sequence<Dist>& dist) {
  BfsStats st;
  for (size_t v = 0; v < g.n; v++) {
    if (dist[v] == UNREACHED)
      continue;
    auto r = static_cast<size_t>(dist[v]);
    if (r >= st.frontier_sizes.size())
      st.frontier_sizes.resize(r + 1, 0);
    st.frontier_sizes[r]++;
    st.frontier_total++;
    st.edges_examined += g.degree(static_cast<VertexId>(v));
  }
  st.rounds = st.frontier_sizes.size();
  for (size_t k : st.frontier_sizes)
    st.max_frontier = std::max(st.max_frontier, k);
  return st;
}

static bool same_dist(const parlay::sequence<Dist>& got,
                      const parlay::sequence<Dist>& want,
                      const std::string& what) {
  if (got.size() != want.size())
    return fail("%s: dist has length %zu, expected %zu", what.c_str(),
                got.size(), want.size());
  for (size_t v = 0; v < want.size(); v++)
    if (got[v] != want[v])
      return fail("%s: dist[%zu] = %d, expected %d", what.c_str(), v, got[v],
                  want[v]);
  return true;
}

static bool same_stats(const BfsStats& got, const BfsStats& want,
                       const std::string& what) {
  auto differ = [&](const char* field, uint64_t g, uint64_t w) {
    return fail("%s: %s = %llu, expected %llu", what.c_str(), field,
                static_cast<unsigned long long>(g),
                static_cast<unsigned long long>(w));
  };
  if (got.rounds != want.rounds)
    return differ("rounds", got.rounds, want.rounds);
  if (got.max_frontier != want.max_frontier)
    return differ("max_frontier", got.max_frontier, want.max_frontier);
  if (got.frontier_total != want.frontier_total)
    return differ("frontier_total", got.frontier_total, want.frontier_total);
  if (got.edges_examined != want.edges_examined)
    return differ("edges_examined", got.edges_examined, want.edges_examined);
  if (got.frontier_sizes.size() != want.frontier_sizes.size())
    return differ("frontier_sizes.size()", got.frontier_sizes.size(),
                  want.frontier_sizes.size());
  for (size_t r = 0; r < want.frontier_sizes.size(); r++)
    if (got.frontier_sizes[r] != want.frontier_sizes[r])
      return differ(("frontier_sizes[" + std::to_string(r) + "]").c_str(),
                    got.frontier_sizes[r], want.frontier_sizes[r]);
  return true;
}

enum class Plain { No, Too };

// Runs bfs_frontier from s with statistics and checks the distances against
// bfs_seq and the statistics against the distances; with Plain::Too, also
// checks a run without statistics, the one benchmarks time. Reports the first
// difference, if any.
static bool check(const Graph& g, VertexId s, const std::string& what,
                  Plain plain = Plain::No) {
  std::string at = "bfs_frontier " + what + " (s = " + std::to_string(s) + ")";
  parlay::sequence<Dist> want = vgc::bfs_seq(g, s);
  if (plain == Plain::Too && !same_dist(vgc::bfs_frontier(g, s), want, at))
    return false;
  // Whatever *stats held before must be overwritten.
  BfsStats st;
  st.rounds = st.max_frontier = st.frontier_total = 7;
  st.edges_examined = 7;
  st.frontier_sizes = {7};
  st.keep_sizes = true;
  if (!same_dist(vgc::bfs_frontier(g, s, &st), want, at + " with stats"))
    return false;
  if (!same_stats(st, expected_stats(g, want), at))
    return false;
  if (!st.keep_sizes)
    return fail("%s: keep_sizes was reset", at.c_str());
  return true;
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

// The hand-built graphs of test_bfs_seq, each from every source.
static void test_small() {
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
      check(g, s, c.name, Plain::Too);
  }

  // Without keep_sizes, frontier_sizes stays empty.
  Graph g = from_edges(6, cycle);
  BfsStats st;
  st.frontier_sizes = {7};
  vgc::bfs_frontier(g, 5, &st);
  EXPECT(st.rounds == 5 && st.frontier_total == 5 && st.edges_examined == 5);
  EXPECT(st.frontier_sizes.empty() && !st.keep_sizes);
}

// One round per vertex, each with a frontier of one or two vertices, which
// ParlayLib runs without forking: the worker count cannot matter, so only the
// first child runs the long path.
static void test_paths(bool long_path) {
  const size_t n = 50000;
  check(vgc::chain(n, true), 0, "directed path", Plain::Too);
  check(vgc::chain(n, false), n / 2, "path", Plain::Too);
  if (long_path)
    check(vgc::chain(1000000, true), 0, "directed path");
}

static void test_grids() {
  const size_t rows = 250, cols = 1600;
  for (bool directed : {false, true}) {
    Graph g = vgc::grid(rows, cols, directed);
    const char* name = directed ? "directed grid" : "grid";
    check(g, 0, name, Plain::Too);
    check(g, static_cast<VertexId>(177 * cols + 611), name);
  }
  check(vgc::grid(rows, cols, true), static_cast<VertexId>(rows * cols - 1),
        "directed grid");
  // Many rounds whose frontier has at most 3 vertices.
  check(vgc::grid(3, 30000), 1, "thin grid");
}

// Stars whose centre has more out-edges than one task scans, in shuffled
// order, so that the centre's round runs in parallel.
static void test_stars() {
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
  check(out_star, c, "out-star", Plain::Too);
  check(out_star, leaves[0], "out-star");
  Graph star = from_edges(n, both);
  check(star, c, "star");
  check(star, leaves[n / 2], "star");
}

// The source points to k hubs, each pointing to a random quarter of the
// vertices, so the hubs' tasks in round 1 compete for the same vertices.
static void test_contention() {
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
  for (int rep = 0; rep < 5; rep++)
    check(g, 0, "contention seed " + std::to_string(seed),
          rep == 0 ? Plain::Too : Plain::No);

  // Complete graph with self-loops: the source claims every vertex in round
  // 0, and in round 1 every vertex finds all its neighbors claimed.
  const size_t kn = 2000;
  Graph kg;
  kg.n = kn;
  kg.m = kn * kn;
  kg.offsets = parlay::tabulate(kn + 1, [&](size_t v) { return v * kn; });
  kg.edges = parlay::tabulate(
      kg.m, [&](size_t e) { return static_cast<VertexId>(e % kn); });
  check(kg, 0, "complete");
  check(kg, static_cast<VertexId>(kn - 1), "complete");
}

// A few hubs of degree about n / 4 on top of a sparse random graph, as in
// test_bfs_seq, plus two large ones. Each worker count has its own seed.
static void test_hubs(size_t workers) {
  const uint64_t seed = 4242 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 200, large = 2;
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
    check(from_edges(n, es), s,
          "hubs seed " + std::to_string(seed) + " trial " + std::to_string(t));
  }
}

// Each worker count has its own seed.
static void test_random(size_t workers) {
  const uint64_t seed = 20261130 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 5000, medium = 20;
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
    check(from_edges(n, es), static_cast<VertexId>(rng() % n),
          "random seed " + std::to_string(seed) + " trial " + std::to_string(t),
          Plain::Too);
  }
}

// The edge buffer layout of one round, for out-degrees and sums beyond
// 32 bits. Only offsets is read, so the graphs need no edges.
static void test_frontier_offsets() {
  const EdgeId big = EdgeId(1) << 31;
  Graph g;
  g.n = 4;
  g.offsets = {0, big, 3 * big + 1, 3 * big + 4, 3 * big + 4};
  auto [pos, total] = vgc::detail::frontier_offsets(g, {1, 0, 2, 3});
  EXPECT((pos ==
          parlay::sequence<EdgeId>{0, 2 * big + 1, 3 * big + 1, 3 * big + 4}));
  EXPECT(total == 3 * big + 4);

  // Enough frontier vertices for a parallel scan; the sum passes 2^32 midway.
  const size_t k = 5000;
  const EdgeId deg = EdgeId(1) << 20;
  Graph h;
  h.n = k;
  h.offsets = parlay::tabulate(k + 1, [&](size_t v) { return v * deg; });
  auto frontier = parlay::tabulate(
      k, [&](size_t i) { return static_cast<VertexId>(k - 1 - i); });
  auto [hpos, htotal] = vgc::detail::frontier_offsets(h, frontier);
  bool ok = hpos.size() == k;
  for (size_t i = 0; ok && i < k; i++)
    ok = hpos[i] == i * deg;
  EXPECT(ok);
  EXPECT(htotal == k * deg);
}

static void test_huge_m() {
  // As in test_bfs_seq: m > 2^32, with the edges that matter at indices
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
  BfsStats st;
  bool ok = same_dist(vgc::bfs_frontier(g, 1, &st), {-1, 0, 1, 2}, "m > 2^32");
  ok = ok && st.rounds == 3 && st.edges_examined == 2;
  EXPECT(ok);
  printf("RAN huge-m: m = 2^32 + 2, %s\n", ok ? "passed" : "FAILED");
}

static int run_suite(const char* threads, bool long_path) {
  // Before the first ParlayLib call, which starts the scheduler.
  setenv("PARLAY_NUM_THREADS", threads, 1);
  size_t workers = parlay::num_workers();
  printf("== PARLAY_NUM_THREADS=%s: %zu workers\n", threads, workers);
  EXPECT(std::to_string(workers) == threads);
  test_small();
  test_paths(long_path);
  test_grids();
  test_stars();
  test_contention();
  test_hubs(workers);
  test_random(workers);
  test_frontier_offsets();
  test_huge_m();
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

static void test_bad_source() {
  expect_fail({"--source", "5", "5"}, "bfs_frontier: source 5 is not < n = 5");
  expect_fail({"--source", "5", "4294967295"},
              "bfs_frontier: source 4294967295 is not < n = 5");
  expect_fail({"--source", "0", "0"}, "bfs_frontier: source 0 is not < n = 0");
  expect_fail({"--too-many"},
              "bfs_frontier: n = 2147483648 is too large for Dist");
}

static int child_main(int argc, char** argv) {
  if (argc == 3 && strcmp(argv[1], "--threads") == 0)
    return run_suite(argv[2], strcmp(argv[2], THREAD_COUNTS[0]) == 0);
  if (argc == 4 && strcmp(argv[1], "--source") == 0) {
    size_t n = strtoull(argv[2], nullptr, 10);
    auto s = static_cast<VertexId>(strtoull(argv[3], nullptr, 10));
    auto d = vgc::bfs_frontier(vgc::chain(n), s);
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  if (argc == 2 && strcmp(argv[1], "--too-many") == 0) {
    // Only n is looked at before bfs_frontier must give up.
    Graph g;
    g.n = size_t(1) << 31;
    auto d = vgc::bfs_frontier(g, 0);
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  fprintf(stderr, "unknown arguments\n");
  return 2;
}

int main(int argc, char** argv) {
  if (argc > 1)
    return child_main(argc, argv);

  for (const char* threads : THREAD_COUNTS) {
    Child c = run_child(self_path(), {"--threads", threads}, "",
                        SUITE_TIMEOUT_SECONDS);
    fputs(c.out.c_str(), stdout);
    fflush(stdout);
    fputs(c.err.c_str(), stderr);
    if (c.status != 0)
      fail("suite with PARLAY_NUM_THREADS=%s: exit status %d", threads,
           c.status);
  }
  printf("expected failures:\n");
  test_bad_source();
  return finish();
}
