// test_bfs_vgc.cpp
//
// Tests for bfs_vgc.h and bfs_vgc_edges.h: on every graph, for many (tau,
// depth) settings, its distances must equal bfs_seq's and pass checker.h's
// certificate, and its statistics must obey the bounds argued in bfs_vgc.h
// (bfs_vgc_edges.h for the edge budget, max_search_* and heavy_expansions). The
// suite runs once in a child `test_bfs_vgc --threads <P>` for each P in
// THREAD_COUNTS, for bfs_vgc, and once more in `test_bfs_vgc --threads <P>
// --edges` for the edge-budget variant bfs_vgc_edges, with its own settings
// (also of the heavy threshold) and the tests of its edge bound; the child sets
// PARLAY_NUM_THREADS to P before its first ParlayLib call. Cases where
// bfs_vgc must die run as `test_bfs_vgc --source <n> <s>` (path graph on n
// vertices), `--tau <t>`, `--depth <d>` or `--too-many`, and with `--edges`
// before them for bfs_vgc_edges.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "bfs_vgc.h"
#include "bfs_vgc_edges.h"
#include "checker.h"
#include "generators.h"
#include "graph.h"
#include "graph_testing.h"
#include "testing.h"

using vgc::BfsVgcEdgesStats;
using vgc::BfsVgcStats;
using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::UNREACHED;
using vgc::VertexId;
using vgc::VGC_DEPTH;
using vgc::VGC_NO_TASK_CAP;
using vgc::VGC_TAU_EDGES;
using vgc::VGC_UNCAPPED;
using vgc::detail::HEAVY_DEGREE;
using vgc::testing::can_reserve;
using vgc::testing::Child;
using vgc::testing::concat;
using vgc::testing::EdgeList;
using vgc::testing::expect_died;
using vgc::testing::expect_fail;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::from_edges;
using vgc::testing::random_edges;
using vgc::testing::run_child;
using vgc::testing::same_dist;
using vgc::testing::self_path;
using vgc::testing::skip;
using vgc::testing::symmetric;

static const char* const THREAD_COUNTS[] = {"1", "2", "3", "8"};

// Seconds that one child may take for the whole suite (sanitizer builds are
// several times slower than Release).
static const int SUITE_TIMEOUT_SECONDS = 300;

// Which function the child tests: bfs_vgc, or bfs_vgc_edges with --edges.
static bool edges_mode = false;

static bool edges() { return edges_mode; }

static const size_t TAUS[] = {1, 2, 3, 7, 64, 512, SIZE_MAX};
static const size_t TAUS_EDGES[] = {1, 2, 3, 7, 64, VGC_TAU_EDGES, SIZE_MAX};
static const Dist DEPTHS[] = {1, 2, 5, VGC_DEPTH, VGC_UNCAPPED};
// Heavy thresholds of bfs_vgc_edges besides the default: every vertex with
// an out-edge is heavy, or every vertex of out-degree 3 or more.
static const EdgeId HEAVIES[] = {0, 2};

// tiny: tasks of one seed each, up to 64 per worker, so that even small
// frontiers are split among many racing tasks (bfs_vgc itself keeps
// MIN_SEEDS seeds per task). heavy and cap (the per-task cap): only for
// bfs_vgc_edges.
struct Setting {
  size_t tau;
  Dist depth;
  bool tiny = false;
  EdgeId heavy = HEAVY_DEGREE;
  size_t cap = VGC_NO_TASK_CAP;
};

// For larger graphs: frontier-like, small and large budgets, with and
// without the cap, with bfs_vgc's tasks and with tiny ones.
static const Setting FEW[] = {{1, VGC_UNCAPPED},
                              {7, 2},
                              {64, VGC_DEPTH},
                              {512, 5},
                              {512, VGC_DEPTH},
                              {512, VGC_UNCAPPED},
                              {SIZE_MAX, VGC_UNCAPPED},
                              {1, VGC_DEPTH, true},
                              {7, VGC_UNCAPPED, true},
                              {512, VGC_DEPTH, true},
                              {SIZE_MAX, VGC_UNCAPPED, true}};

// FEW for bfs_vgc_edges, at its default tau, with lower heavy thresholds, and
// with per-task caps (0: only forced pops).
static const Setting FEW_EDGES[] = {
    {1, VGC_UNCAPPED},
    {7, 2},
    {64, VGC_DEPTH},
    {VGC_TAU_EDGES, 5},
    {VGC_TAU_EDGES, VGC_DEPTH},
    {VGC_TAU_EDGES, VGC_UNCAPPED},
    {SIZE_MAX, VGC_UNCAPPED},
    {1, VGC_DEPTH, true},
    {7, VGC_UNCAPPED, true},
    {VGC_TAU_EDGES, VGC_DEPTH, true},
    {SIZE_MAX, VGC_UNCAPPED, true},
    {1, VGC_DEPTH, false, 2},
    {64, VGC_DEPTH, false, 3},
    {VGC_TAU_EDGES, VGC_DEPTH, false, 0},
    {16, VGC_UNCAPPED, true, 1},
    {VGC_TAU_EDGES, VGC_DEPTH, false, HEAVY_DEGREE, 0},
    {VGC_TAU_EDGES, VGC_UNCAPPED, false, HEAVY_DEGREE, 1},
    {SIZE_MAX, VGC_UNCAPPED, true, HEAVY_DEGREE, 100},
    {64, VGC_DEPTH, false, 2, 3000}};

// Sums over the suite, printed at the end, so that a run shows that the
// cases exercised re-relaxation and the heavy pass at all.
static size_t total_decreases = 0;
static size_t total_heavy = 0;
static size_t total_runs = 0;

static std::string show_tau(size_t tau) {
  return tau == SIZE_MAX ? "max" : std::to_string(tau);
}

static std::string show_depth(Dist depth) {
  return depth == VGC_UNCAPPED ? "uncapped" : std::to_string(depth);
}

// a * b, or SIZE_MAX if that overflows.
static size_t sat_mul(size_t a, size_t b) {
  return b != 0 && a > SIZE_MAX / b ? SIZE_MAX : a * b;
}

// a + b, or SIZE_MAX if that overflows.
static size_t sat_add(size_t a, size_t b) {
  return a > SIZE_MAX - b ? SIZE_MAX : a + b;
}

// The most edges one local search of bfs_vgc_edges may scan with s seeds,
// budget tau per seed, heavy threshold h and per-task cap cap (see
// bfs_vgc_edges.h): with b = min(s * tau, cap),
// max(s * max(1, h), b + max(1, h) - 1).
static size_t edge_bound(size_t s, size_t tau, EdgeId h,
                         size_t cap = VGC_NO_TASK_CAP) {
  size_t h1 = std::max<size_t>(1, h);
  size_t b = std::min(sat_mul(s, tau), cap);
  return std::max(sat_mul(s, h1), sat_add(b, h1 - 1));
}

// What the statistics are checked against: the BFS levels of the run.
struct Truth {
  parlay::sequence<Dist> dist;
  size_t reached = 0;
  EdgeId reached_degrees = 0;      // sum of the out-degrees of reached vertices
  std::vector<size_t> level_sizes; // number of vertices at each distance
};

static Truth truth(const Graph& g, VertexId s) {
  Truth t;
  t.dist = vgc::bfs_seq(g, s);
  for (size_t v = 0; v < g.n; v++) {
    if (t.dist[v] == UNREACHED)
      continue;
    auto r = static_cast<size_t>(t.dist[v]);
    if (r >= t.level_sizes.size())
      t.level_sizes.resize(r + 1, 0);
    t.level_sizes[r]++;
    t.reached++;
    t.reached_degrees += g.degree(static_cast<VertexId>(v));
  }
  return t;
}

// The bounds of bfs_vgc.h on the statistics of a correct run, and in edges
// mode those of bfs_vgc_edges.h on max_search_* and heavy_expansions.
// heavy_reached is the number of reached vertices of out-degree above set.heavy
// (above HEAVY_DEGREE for bfs_vgc).
static bool check_stats(const BfsVgcEdgesStats& st, const Truth& t, Setting set,
                        size_t heavy_reached, const std::string& at) {
  auto bad = [&](const char* what, uint64_t got, uint64_t bound) {
    return fail("%s: %s (%llu vs %llu)", at.c_str(), what,
                static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(bound));
  };
  size_t levels = t.level_sizes.size();
  if (!st.keep_sizes)
    return fail("%s: keep_sizes was reset", at.c_str());
  if (st.rounds < 1 || st.rounds > levels)
    return bad("rounds not in [1, eccentricity + 1]", st.rounds, levels);
  if (st.frontier_sizes.size() != st.rounds)
    return bad("frontier_sizes.size() != rounds", st.frontier_sizes.size(),
               st.rounds);
  size_t sum = 0, max = 0;
  for (size_t k : st.frontier_sizes) {
    sum += k;
    max = std::max(max, k);
  }
  if (sum != st.frontier_total)
    return bad("frontier sizes do not add up to frontier_total", sum,
               st.frontier_total);
  if (max != st.max_frontier)
    return bad("largest frontier size != max_frontier", max, st.max_frontier);
  if (st.frontier_sizes[0] != 1)
    return bad("first frontier is not the source", st.frontier_sizes[0], 1);
  // Round invariants: m_k starts at 0 and strictly increases (so it stays at
  // most the eccentricity), and every expansion has d - m_k in [0, depth).
  if (st.frontier_low.size() != st.rounds || st.max_ahead.size() != st.rounds)
    return bad("frontier_low or max_ahead size != rounds",
               std::max(st.frontier_low.size(), st.max_ahead.size()),
               st.rounds);
  for (size_t k = 0; k < st.rounds; k++) {
    Dist low = st.frontier_low[k], ahead = st.max_ahead[k];
    std::string at_k = "round " + std::to_string(k) + ": ";
    if (k == 0 ? low != 0 : low <= st.frontier_low[k - 1])
      return bad((at_k + "m_k not above m_{k-1} (or m_0 != 0)").c_str(),
                 static_cast<uint64_t>(low),
                 k == 0 ? 0 : static_cast<uint64_t>(st.frontier_low[k - 1]));
    if (ahead < 0 || (set.depth != VGC_UNCAPPED && ahead >= set.depth))
      return bad(
          (at_k + "largest d - m_k of an expansion not in [0, depth)").c_str(),
          static_cast<uint64_t>(ahead), static_cast<uint64_t>(set.depth));
  }
  if (st.expansions < t.reached)
    return bad("expansions < reached", st.expansions, t.reached);
  // Entries are the source, one first write per other reached vertex and one
  // per decrease, and each is either expanded once or dropped as stale.
  if (st.expansions + st.stale != t.reached + st.decreases)
    return bad("expansions + stale != reached + decreases",
               st.expansions + st.stale, t.reached + st.decreases);
  if (st.edges_examined < t.reached_degrees)
    return bad("edges_examined < sum of reached out-degrees", st.edges_examined,
               t.reached_degrees);
  if (st.heavy_expansions > st.expansions)
    return bad("heavy_expansions > expansions", st.heavy_expansions,
               st.expansions);
  if (set.depth != VGC_UNCAPPED &&
      st.expansions > static_cast<size_t>(set.depth) * t.reached)
    return bad("expansions > depth * reached", st.expansions,
               static_cast<size_t>(set.depth) * t.reached);
  if (set.depth == VGC_UNCAPPED && st.capped != 0)
    return bad("capped entries without a cap", st.capped, 0);
  // bfs_vgc_edges' statistics of its largest local search: every round has a
  // search with at least one seed, a search has at most a frontier's worth
  // of seeds, scans edges counted in edges_examined, and at most edge_bound
  // of them, which grows with its seeds, so the largest number of seeds
  // bounds every search. (bfs_vgc does not report them.)
  if (edges()) {
    if (st.max_search_seeds < 1 || st.max_search_seeds > st.max_frontier)
      return bad("max_search_seeds not in [1, max_frontier]",
                 st.max_search_seeds, st.max_frontier);
    if (st.max_search_edges > st.edges_examined)
      return bad("max_search_edges > edges_examined", st.max_search_edges,
                 st.edges_examined);
    size_t bound = edge_bound(st.max_search_seeds, set.tau, set.heavy, set.cap);
    if (st.max_search_edges > bound)
      return bad("max_search_edges above the bound of its budget",
                 st.max_search_edges, bound);
  }
  // One BFS level per round, as in bfs_frontier (cap 0: only forced pops).
  if (set.tau == 1 || set.depth == 1 || set.cap == 0) {
    if (st.rounds != levels)
      return bad("rounds != eccentricity + 1", st.rounds, levels);
    if (st.decreases != 0 || st.stale != 0)
      return bad("decreases or stale entries", st.decreases + st.stale, 0);
    if (st.expansions != t.reached)
      return bad("expansions != reached", st.expansions, t.reached);
    if (st.edges_examined != t.reached_degrees)
      return bad("edges_examined != sum of reached out-degrees",
                 st.edges_examined, t.reached_degrees);
    if (st.heavy_expansions != heavy_reached)
      return bad("heavy_expansions != reached vertices above the threshold",
                 st.heavy_expansions, heavy_reached);
    for (size_t r = 0; r < levels; r++)
      if (st.frontier_low[r] != static_cast<Dist>(r) || st.max_ahead[r] != 0)
        return bad(("round " + std::to_string(r) +
                    ": m_k != k or an expansion beyond m_k")
                       .c_str(),
                   static_cast<uint64_t>(st.frontier_low[r]), r);
    for (size_t r = 0; r < levels; r++)
      if (st.frontier_sizes[r] != t.level_sizes[r])
        return bad(("frontier_sizes[" + std::to_string(r) +
                    "] != vertices at that distance")
                       .c_str(),
                   st.frontier_sizes[r], t.level_sizes[r]);
  }
  return true;
}

// Runs bfs_vgc from s with one setting, with statistics, and checks the
// distances against bfs_seq's, the certificate, and the statistics.
static bool check_one(const Graph& g, VertexId s, const Truth& t, Setting set,
                      const std::string& what) {
  if (!edges()) {
    set.heavy = HEAVY_DEGREE;
    set.cap = VGC_NO_TASK_CAP;
  }
  std::string at =
      std::string(edges() ? "bfs_vgc_edges " : "bfs_vgc ") + what +
      " (s = " + std::to_string(s) + ", tau = " + show_tau(set.tau) +
      ", depth = " + show_depth(set.depth) +
      (edges() ? ", heavy = " + std::to_string(set.heavy) : "") +
      (set.cap != VGC_NO_TASK_CAP ? ", task cap = " + std::to_string(set.cap)
                                  : "") +
      (set.tiny ? ", tiny tasks" : "") + ")";
  // Whatever *stats held before must be overwritten.
  BfsVgcEdgesStats st;
  if (edges())
    st.max_search_edges = st.max_search_seeds = 7;
  st.rounds = st.max_frontier = st.frontier_total = st.expansions = 7;
  st.heavy_expansions = st.decreases = st.stale = st.capped = st.deferred = 7;
  st.edges_examined = 7;
  st.frontier_sizes = {7};
  st.frontier_low = {7};
  st.max_ahead = {7};
  st.keep_sizes = true;
  parlay::sequence<Dist> got =
      set.tiny && edges()
          ? vgc::detail::bfs_vgc_edges_run(g, s, {set.tau, set.depth, 64, 1},
                                           set.heavy, set.cap, &st)
      : set.tiny
          ? vgc::detail::bfs_vgc_run(g, s, {set.tau, set.depth, 64, 1}, &st)
      : edges() ? vgc::bfs_vgc_edges(g, s, set.tau, &st, set.depth, set.heavy,
                                     set.cap)
                : vgc::bfs_vgc(g, s, set.tau, &st, set.depth);
  total_runs++;
  total_decreases += st.decreases;
  total_heavy += st.heavy_expansions;
  if (!same_dist(got, t.dist, at))
    return false;
  std::string err = vgc::bfs_error(g, s, got);
  if (!err.empty())
    return fail("%s: certificate: %s", at.c_str(), err.c_str());
  size_t heavy_reached = 0;
  for (size_t v = 0; v < g.n; v++)
    heavy_reached += t.dist[v] != UNREACHED &&
                     g.degree(static_cast<VertexId>(v)) > set.heavy;
  return check_stats(st, t, set, heavy_reached, at);
}

enum class Settings { All, Few };

// check_one for every setting of the list, then a run with the defaults and
// no statistics, the call benchmarks time.
static bool check(const Graph& g, VertexId s, const std::string& what,
                  Settings which = Settings::Few) {
  Truth t = truth(g, s);
  bool ok = true;
  if (which == Settings::All) {
    for (size_t tau : edges() ? TAUS_EDGES : TAUS)
      for (Dist depth : DEPTHS) {
        for (bool tiny : {false, true})
          ok = check_one(g, s, t, {tau, depth, tiny}, what) && ok;
        if (edges()) {
          for (EdgeId heavy : HEAVIES)
            ok = check_one(g, s, t, {tau, depth, false, heavy}, what) && ok;
          // Per-task caps: only forced pops, and a small cap with tiny tasks.
          ok = check_one(g, s, t, {tau, depth, false, HEAVY_DEGREE, 0}, what) &&
               ok;
          ok = check_one(g, s, t, {tau, depth, true, HEAVY_DEGREE, 5}, what) &&
               ok;
        }
      }
  } else {
    for (Setting set : edges() ? std::span<const Setting>(FEW_EDGES)
                               : std::span<const Setting>(FEW))
      ok = check_one(g, s, t, set, what) && ok;
  }
  if (edges())
    return same_dist(vgc::bfs_vgc_edges(g, s, VGC_TAU_EDGES), t.dist,
                     "bfs_vgc_edges " + what + " with defaults") &&
           ok;
  return same_dist(vgc::bfs_vgc(g, s, vgc::VGC_TAU), t.dist,
                   "bfs_vgc " + what + " with defaults") &&
         ok;
}

struct SmallCase {
  const char* name;
  size_t n;
  EdgeList es;
};

// The hand-built graphs of test_bfs_frontier, from every source, with every
// setting.
static void test_small() {
  EdgeList cycle = {{0, 1}, {1, 2}, {2, 0}, {2, 3}, {5, 0}};
  EdgeList triangles = {{0, 1}, {1, 2}, {2, 0}, {2, 3},
                        {3, 4}, {4, 5}, {5, 6}, {6, 4}};
  EdgeList dag_tail = {{1, 2}, {2, 3}, {3, 4}, {6, 4}, {4, 5}};
  EdgeList multi = {{0, 0}, {0, 1}, {0, 1}, {0, 0}, {1, 1}, {1, 2},
                    {1, 2}, {1, 0}, {2, 1}, {3, 3}, {3, 3}};
  EdgeList complete;
  for (int rep = 0; rep < 3; rep++)
    for (VertexId u = 0; u < 30; u++)
      for (VertexId v = 0; v < 30; v++)
        complete.push_back({u, v});
  EdgeList in_tree = {{1, 0}, {2, 1}, {3, 2}, {4, 3}, {5, 0}, {6, 5}};
  EdgeList ring = {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 0}, {0, 3}};
  // Two routes from 0 to 5, of lengths 5 and 2, the long one listed first,
  // then a tail behind 5.
  EdgeList detour = {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5},
                     {0, 6}, {6, 5}, {5, 7}, {7, 8}, {8, 9}};

  const SmallCase cases[] = {
      {"cycle", 6, cycle},
      {"undirected cycle", 6, symmetric(cycle)},
      {"triangles", 7, symmetric(triangles)},
      {"dag long first", 7, concat({{0, 1}, {0, 6}}, dag_tail)},
      {"dag short first", 7, concat({{0, 6}, {0, 1}}, dag_tail)},
      {"multi", 4, multi},
      {"complete", 30, complete},
      {"sink source", 3, {{1, 0}, {2, 0}}},
      {"single vertex", 1, {}},
      {"single self-loop", 1, {{0, 0}}},
      {"no edges", 2, {}},
      {"one edge", 2, {{0, 1}}},
      {"in-tree", 7, in_tree},
      {"in-tree sym", 7, symmetric(in_tree)},
      {"ring", 5, ring},
      {"detour", 10, detour},
      {"detour sym", 10, symmetric(detour)},
  };
  for (const SmallCase& c : cases) {
    Graph g = from_edges(c.n, c.es);
    for (VertexId s = 0; s < c.n; s++)
      check(g, s, c.name, Settings::All);
  }

  // Without keep_sizes, the per-round vectors stay empty; the default depth is
  // VGC_DEPTH.
  Graph g = from_edges(6, cycle);
  BfsVgcEdgesStats st;
  st.frontier_sizes = {7};
  st.frontier_low = {7};
  st.max_ahead = {7};
  if (edges())
    vgc::bfs_vgc_edges(g, 5, 1, &st);
  else
    vgc::bfs_vgc(g, 5, 1, &st);
  EXPECT(st.rounds == 5 && st.expansions == 5 && st.edges_examined == 5);
  EXPECT(st.frontier_sizes.empty() && st.frontier_low.empty() &&
         st.max_ahead.empty() && !st.keep_sizes);
}

static void test_paths() {
  const size_t n = 30000;
  check(vgc::chain(n, true), 0, "directed path");
  check(vgc::chain(n, false), n / 2, "path");
  check(vgc::chain(n, false), n - 1, "path");
  check(vgc::chain(200, false), 77, "short path", Settings::All);
}

static void test_grids() {
  const size_t rows = 150, cols = 700;
  for (bool directed : {false, true}) {
    Graph g = vgc::grid(rows, cols, directed);
    const char* name = directed ? "directed grid" : "grid";
    check(g, 0, name);
    check(g, static_cast<VertexId>(77 * cols + 311), name);
  }
  check(vgc::grid(30, 40), 0, "small grid", Settings::All);
  check(vgc::grid(30, 40), 615, "small grid", Settings::All);
  // Many rounds whose frontier has at most 3 vertices.
  check(vgc::grid(3, 20000), 1, "thin grid");
}

// Two copies of a graph side by side; the source is in the first, so the
// second is unreachable.
static void test_disconnected() {
  const size_t rows = 40, cols = 60, k = rows * cols;
  Graph one = vgc::grid(rows, cols);
  EdgeList es;
  for (VertexId u = 0; u < k; u++)
    for (VertexId v : one.neighbors(u)) {
      es.push_back({u, v});
      es.push_back(
          {static_cast<VertexId>(u + k), static_cast<VertexId>(v + k)});
    }
  Graph two = from_edges(2 * k, es);
  check(two, 0, "two grids");
  check(two, static_cast<VertexId>(k + 1234), "two grids");
}

// Vertices 0 .. layers * width - 1 in layers of width vertices; vertex 0 is
// the source, and every vertex points to every vertex of the next layer, so
// every vertex has many shortest paths of the same length.
static EdgeList layered(size_t layers, size_t width) {
  EdgeList es;
  for (size_t l = 0; l + 1 < layers; l++)
    for (size_t i = 0; i < width; i++)
      for (size_t j = 0; j < width; j++)
        es.push_back({static_cast<VertexId>(l * width + i),
                      static_cast<VertexId>((l + 1) * width + j)});
  return es;
}

// A source with k branches of different lengths, all ending in a shared
// grid of rows x cols vertices at random places: the local searches of the
// branches race into the grid, and the long branches' searches assign too
// large distances that the short ones must correct.
static Graph broom(std::mt19937_64& rng, size_t k, size_t max_len, size_t rows,
                   size_t cols, bool directed) {
  Graph grid = vgc::grid(rows, cols, false);
  size_t base = 1; // grid vertices start here
  size_t n = base + grid.n;
  EdgeList es;
  for (VertexId u = 0; u < grid.n; u++)
    for (VertexId v : grid.neighbors(u))
      es.push_back(
          {static_cast<VertexId>(base + u), static_cast<VertexId>(base + v)});
  for (size_t b = 0; b < k; b++) {
    size_t len = 1 + rng() % max_len;
    VertexId prev = 0;
    for (size_t i = 0; i < len; i++) {
      auto v = static_cast<VertexId>(n++);
      es.push_back({prev, v});
      prev = v;
    }
    es.push_back({prev, static_cast<VertexId>(base + rng() % grid.n)});
  }
  if (!directed)
    es = symmetric(es);
  std::shuffle(es.begin(), es.end(), rng);
  return from_edges(n, es);
}

// A path 0 -> 1 -> ... -> n - 1 with random forward shortcuts of random
// length and random backward edges: many routes of unequal lengths.
static Graph shortcut_path(std::mt19937_64& rng, size_t n, size_t shortcuts,
                           size_t max_jump) {
  EdgeList es;
  for (VertexId v = 0; v + 1 < n; v++)
    es.push_back({v, v + 1});
  for (size_t i = 0; i < shortcuts; i++) {
    auto u = static_cast<VertexId>(rng() % n);
    auto jump = static_cast<VertexId>(2 + rng() % max_jump);
    if (u + jump < n)
      es.push_back({u, u + jump});
    auto w = static_cast<VertexId>(rng() % n);
    es.push_back({w, static_cast<VertexId>(rng() % (w + 1))});
  }
  std::shuffle(es.begin(), es.end(), rng);
  return from_edges(n, es);
}

// Graphs with many alternative routes, equal and unequal, which make local
// searches race and exercise re-relaxation. Each worker count has its own
// seed.
static void test_alternatives(size_t workers) {
  const uint64_t seed = 31337 + workers;
  std::mt19937_64 rng(seed);
  std::string sd = " seed " + std::to_string(seed);
  const size_t layers = 6, width = 40, long_layers = 200, long_width = 5;
  check(from_edges(layers * width, layered(layers, width)), 0, "layered",
        Settings::All);
  check(from_edges(long_layers * long_width,
                   symmetric(layered(long_layers, long_width))),
        0, "layered sym");
  for (int t = 0; t < 6; t++) {
    bool directed = t % 2 == 1;
    Graph g = broom(rng, 50 + rng() % 200, 1 + rng() % 300, 60, 80, directed);
    check(g, 0, "broom" + sd + " trial " + std::to_string(t),
          t < 2 ? Settings::All : Settings::Few);
  }
  for (int t = 0; t < 6; t++) {
    Graph g = shortcut_path(rng, 5000 + rng() % 20000, 50 + rng() % 2000,
                            1 + rng() % 500);
    check(g, 0, "shortcut path" + sd + " trial " + std::to_string(t),
          t < 2 ? Settings::All : Settings::Few);
  }
  // A grid with random long-range edges in both directions.
  Graph grid = vgc::grid(100, 300);
  EdgeList es;
  for (VertexId u = 0; u < grid.n; u++)
    for (VertexId v : grid.neighbors(u))
      es.push_back({u, v});
  for (int i = 0; i < 300; i++) {
    auto u = static_cast<VertexId>(rng() % grid.n);
    auto v = static_cast<VertexId>(rng() % grid.n);
    es.push_back({u, v});
    es.push_back({v, u});
  }
  check(from_edges(grid.n, es), 0, "grid with shortcuts" + sd);
}

// Stars whose centre has more out-edges than HEAVY_DEGREE, in shuffled
// order, so that the heavy pass runs.
// The heavy pass lowers a vertex that a local search reached first by a
// longer path, and that has successors: 0 -> hub 1 (out-degree 1101 >
// HEAVY_DEGREE), 0 -> 2 -> ... -> 6 -> 7, a tail 7 -> 8 -> ... -> 17, and
// 1 -> 7. The source's search reaches 7 with 6 and expands the tail before
// the hub is expanded; the heavy pass lowers 7 to 2, and the new entry must
// be expanded again to correct the tail (dist[8] = 3).
static void test_heavy_lowers() {
  EdgeList es = {{0, 1}, {0, 2}, {6, 7}, {1, 7}};
  for (VertexId v = 3; v <= 6; v++)
    es.push_back({v - 1, v});
  for (VertexId v = 8; v <= 17; v++)
    es.push_back({v - 1, v});
  const VertexId n = 1118;
  for (VertexId v = 18; v < n; v++)
    es.push_back({1, v});
  Graph g = from_edges(n, es);
  check(g, 0, "heavy lowers a reached vertex", Settings::All);
  check(from_edges(n, symmetric(es)), 0, "heavy lowers a reached vertex sym");
}

static void test_stars() {
  const size_t n = 100001;
  const VertexId c = 54321;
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
  check(out_star, c, "out-star");
  check(out_star, leaves[0], "out-star");
  Graph star = from_edges(n, both);
  check(star, c, "star");
  check(star, leaves[n / 2], "star");
  // A path whose every 50th vertex is a hub with 2000 leaves: heavy and
  // light vertices alternate in the same local searches.
  EdgeList es;
  const size_t len = 2000, hub_every = 50, fan = 2000;
  size_t m = len;
  for (VertexId v = 0; v + 1 < len; v++)
    es.push_back({v, v + 1});
  for (VertexId v = 0; v < len; v += hub_every)
    for (size_t i = 0; i < fan; i++)
      es.push_back({v, static_cast<VertexId>(m++)});
  Graph hubs = from_edges(m, symmetric(es));
  check(hubs, 7, "path with hubs");
}

// The source points to k hubs, each pointing to a random quarter of the
// vertices, so the hubs' tasks compete for the same vertices.
static void test_contention() {
  const uint64_t seed = 777;
  std::mt19937_64 rng(seed);
  const size_t n = 50000, k = 64;
  EdgeList es;
  for (VertexId h = 1; h <= k; h++) {
    es.push_back({0, h});
    for (size_t i = 0; i < n / 4; i++)
      es.push_back({h, static_cast<VertexId>(rng() % n)});
  }
  Graph g = from_edges(n, es);
  for (int rep = 0; rep < 3; rep++)
    check(g, 0, "contention seed " + std::to_string(seed));

  // Complete graph with self-loops: every vertex is heavy.
  const size_t kn = 1500;
  Graph kg;
  kg.n = kn;
  kg.m = kn * kn;
  kg.offsets = parlay::tabulate(kn + 1, [&](size_t v) { return v * kn; });
  kg.edges = parlay::tabulate(
      kg.m, [&](size_t e) { return static_cast<VertexId>(e % kn); });
  check(kg, 0, "complete");
}

// A few hubs of degree about n / 4 on top of a sparse random graph, as in
// test_bfs_frontier. Each worker count has its own seed.
static void test_hubs(size_t workers) {
  const uint64_t seed = 4242 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 40;
  for (int t = 0; t < trials; t++) {
    size_t n = 400 + rng() % 3600;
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

// Each worker count has its own seed. Mostly small graphs with every
// setting; odd trials are symmetric.
static void test_random(size_t workers) {
  const uint64_t seed = 20261212 + workers;
  std::mt19937_64 rng(seed);
  const int trials = 600, medium = 12, large = 2;
  for (int t = 0; t < trials + medium + large; t++) {
    size_t n, m;
    if (t < trials) {
      n = 1 + rng() % 40;
      m = t % 4 == 0 ? rng() % (n * n + 1) : rng() % (2 * n + 1);
    } else if (t < trials + medium) {
      n = 1000 + rng() % 4000;
      m = n / 2 + rng() % (3 * n);
    } else {
      n = 200000;
      m = n + rng() % n;
    }
    EdgeList es = random_edges(rng, n, m);
    if (t % 2 == 1)
      es = symmetric(es);
    check(from_edges(n, es), static_cast<VertexId>(rng() % n),
          "random seed " + std::to_string(seed) + " trial " + std::to_string(t),
          t < trials ? Settings::All : Settings::Few);
  }
}

// write_min under contention: every successful write of a cell must replace
// the value of the previous one, so that the successes of a cell, ordered by
// value, form one chain from UNREACHED down to the cell's final value, which
// is the smallest value written. A lost update would break the chain.
// One local search (detail::vgc_search) without budget or cap, from seeds
// with mixed distances in shuffled order: it must pop entries in
// nondecreasing order of distance (seeds sorted, merged with its queue), so
// it computes the multi-source distances exactly and expands every vertex it
// reaches exactly once; a seed lowered before it is popped is dropped as
// stale. Each worker count has its own seed.
static void test_search_order(size_t workers) {
  const uint64_t seed = 515 + workers;
  std::mt19937_64 rng(seed);
  for (int t = 0; t < 300; t++) {
    size_t n = 2 + rng() % 300;
    EdgeList es = random_edges(rng, n, rng() % (3 * n));
    if (t % 2 == 1)
      es = symmetric(es);
    Graph g = from_edges(n, es);
    // Distinct seeds with distances in [0, 20).
    std::vector<VertexId> order(n);
    for (VertexId v = 0; v < n; v++)
      order[v] = v;
    std::shuffle(order.begin(), order.end(), rng);
    size_t k = 1 + rng() % std::min<size_t>(n, 20);
    std::vector<vgc::detail::VgcEntry> seeds;
    seeds.reserve(k);
    for (size_t i = 0; i < k; i++)
      seeds.push_back({order[i], static_cast<Dist>(rng() % 20)});

    // Reference: Dijkstra with unit weights (seeds by distance, then BFS).
    std::vector<Dist> want(n, UNREACHED);
    std::vector<std::vector<VertexId>> bucket(20 + n);
    for (auto e : seeds)
      bucket[static_cast<size_t>(e.d)].push_back(e.v);
    size_t reached = 0;
    for (size_t b = 0; b < bucket.size(); b++)
      for (size_t i = 0; i < bucket[b].size(); i++) {
        VertexId v = bucket[b][i];
        if (want[v] != UNREACHED)
          continue;
        want[v] = static_cast<Dist>(b);
        reached++;
        for (VertexId y : g.neighbors(v))
          if (want[y] == UNREACHED)
            bucket[b + 1].push_back(y);
      }

    parlay::sequence<Dist> dist(n, UNREACHED);
    for (auto e : seeds)
      dist[e.v] = e.d;
    vgc::detail::VgcWorker w;
    vgc::detail::VgcGraph vg{g.offsets.data(), g.edges.data(), dist.data()};
    Dist low = std::min_element(seeds.begin(), seeds.end(), [](auto a, auto b) {
                 return a.d < b.d;
               })->d;
    vgc::detail::VgcSearchMax x;
    if (edges())
      vgc::detail::vgc_search_edges(vg, HEAVY_DEGREE, w, x, seeds.data(),
                                    seeds.size(), SIZE_MAX, VGC_UNCAPPED, low);
    else
      vgc::detail::vgc_search(vg, w, seeds.data(), seeds.size(), SIZE_MAX,
                              VGC_UNCAPPED);
    std::string at = "vgc_search seed " + std::to_string(seed) + " trial " +
                     std::to_string(t);
    bool ok =
        same_dist(dist, parlay::sequence<Dist>(want.begin(), want.end()), at);
    if (ok && (w.expansions != reached || !w.next.empty() || !w.heavy.empty()))
      fail("%s: %zu expansions for %zu reached vertices, %zu passed on",
           at.c_str(), w.expansions, reached, w.next.size() + w.heavy.size());
  }
}

static void test_write_min() {
  const size_t cells = 16, writes = 400000;
  parlay::sequence<Dist> d(cells, UNREACHED);
  struct Success {
    Dist value, old;
  };
  // Slot i holds the result of write i: the cell and whether it succeeded.
  parlay::sequence<Success> result(writes, Success{UNREACHED, UNREACHED});
  auto value = [](size_t i) {
    return static_cast<Dist>((i * 2654435761u) % 100000);
  };
  parlay::parallel_for(
      0, writes,
      [&](size_t i) {
        Dist old;
        if (vgc::detail::write_min(&d[i % cells], value(i), old))
          result[i] = {value(i), old};
      },
      1);
  bool ok = true;
  for (size_t c = 0; c < cells && ok; c++) {
    std::vector<Success> chain;
    Dist want = UNREACHED;
    for (size_t i = c; i < writes; i += cells) {
      want = vgc::detail::vgc_less(value(i), want) ? value(i) : want;
      if (result[i].value != UNREACHED)
        chain.push_back(result[i]);
    }
    std::sort(chain.begin(), chain.end(),
              [](Success a, Success b) { return a.value > b.value; });
    Dist prev = UNREACHED;
    for (Success s : chain) {
      ok = ok && s.old == prev && vgc::detail::vgc_less(s.value, s.old);
      prev = s.value;
    }
    ok = ok && prev == want && d[c] == want;
  }
  EXPECT(ok);
}

// Repeated runs on graphs where many waves race, checking every result: a
// lost or wrong update shows up as a wrong distance in some run.
static void test_stress(size_t workers) {
  const uint64_t seed = 99 + workers;
  std::mt19937_64 rng(seed);
  Graph b = broom(rng, 400, 200, 120, 120, false);
  Graph sp = shortcut_path(rng, 60000, 3000, 300);
  EdgeList es = symmetric(random_edges(rng, 30000, 45000));
  Graph r = from_edges(30000, es);
  const Setting settings[] = {
      {7, VGC_UNCAPPED}, {64, 3}, {512, VGC_DEPTH}, {SIZE_MAX, VGC_UNCAPPED}};
  const Setting settings_edges[] = {{7, VGC_UNCAPPED},
                                    {64, 3},
                                    {VGC_TAU_EDGES, VGC_DEPTH},
                                    {SIZE_MAX, VGC_UNCAPPED},
                                    {64, VGC_DEPTH, false, 2}};
  const int reps = 8;
  for (const Graph* g : {&b, &sp, &r}) {
    Truth t = truth(*g, 0);
    bool ok = true;
    for (int rep = 0; rep < reps && ok; rep++)
      for (Setting set : edges() ? std::span<const Setting>(settings_edges)
                                 : std::span<const Setting>(settings))
        ok = check_one(*g, 0, t, set, "stress seed " + std::to_string(seed)) &&
             ok;
  }
}

static void test_huge_m() {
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
  BfsVgcEdgesStats st;
  bool ok = same_dist(edges() ? vgc::bfs_vgc_edges(g, 1, VGC_TAU_EDGES, &st)
                              : vgc::bfs_vgc(g, 1, 512, &st),
                      {-1, 0, 1, 2}, "m > 2^32");
  ok = ok && st.rounds == 1 && st.edges_examined == 2;
  EXPECT(ok);
  printf("RAN huge-m: m = 2^32 + 2, %s\n", ok ? "passed" : "FAILED");
}

// A skewed graph, as a social network: a sparse random graph, `semis`
// vertices of out-degree about semi_degree (at most HEAVY_DEGREE, so they
// stay in the local searches), and one hub of out-degree hub_degree (heavy);
// symmetric, so every vertex has semi-hubs among its neighbors. The hub is
// vertex 0, the semi-hubs 1 .. semis.
static Graph skewed(std::mt19937_64& rng, size_t n, size_t semis,
                    size_t semi_degree, size_t hub_degree) {
  EdgeList es = random_edges(rng, n, 2 * n);
  for (VertexId h = 1; h <= semis; h++)
    for (size_t i = 0; i < semi_degree; i++)
      es.push_back({h, static_cast<VertexId>(rng() % n)});
  for (size_t i = 0; i < hub_degree; i++)
    es.push_back({0, static_cast<VertexId>(rng() % n)});
  return from_edges(n, symmetric(es));
}

// The edge bound of one local search (detail::vgc_search), on a skewed graph
// where the vertex budget lets a search scan far more: from k seeds with
// distances low .. low + 2, an edge budget of k * tau scans at most
// edge_bound(k, tau, heavy) edges, and every seed with d = low is popped
// (expanded or handed to the heavy pass) even when the budget is gone.
// Then whole runs of both functions on the graph. Each worker count has its
// own seed.
static void test_edge_budget(size_t workers) {
  const uint64_t seed = 8080 + workers;
  std::mt19937_64 rng(seed);
  const size_t n = 20000, semis = 200, semi_degree = 700, hub_degree = 5000;
  Graph g = skewed(rng, n, semis, semi_degree, hub_degree);
  std::string sd = "skewed seed " + std::to_string(seed);
  EdgeId max_semi = 0;
  for (VertexId h = 1; h <= semis; h++)
    max_semi = std::max(max_semi, g.degree(h));
  if (max_semi > HEAVY_DEGREE || g.degree(0) <= HEAVY_DEGREE) {
    fail("%s: semi-hubs up to degree %llu, hub %llu: not as designed",
         sd.c_str(), static_cast<unsigned long long>(max_semi),
         static_cast<unsigned long long>(g.degree(0)));
    return;
  }

  using vgc::detail::VgcEntry;
  struct Search {
    vgc::detail::VgcWorker w;
    vgc::detail::VgcSearchMax x;
    parlay::sequence<Dist> dist;
  };
  // One search with the edge budget (by_edges) or bfs_vgc's vertex budget
  // (then low and heavy are not used: its threshold is HEAVY_DEGREE).
  auto search = [&](bool by_edges, std::vector<VgcEntry> seeds, size_t budget,
                    Dist low, EdgeId heavy) {
    Search r;
    r.dist = parlay::sequence<Dist>(n, UNREACHED);
    for (VgcEntry e : seeds)
      r.dist[e.v] = e.d;
    vgc::detail::VgcGraph vg{g.offsets.data(), g.edges.data(), r.dist.data()};
    if (by_edges)
      vgc::detail::vgc_search_edges(vg, heavy, r.w, r.x, seeds.data(),
                                    seeds.size(), budget, VGC_UNCAPPED, low);
    else
      vgc::detail::vgc_search(vg, r.w, seeds.data(), seeds.size(), budget,
                              VGC_UNCAPPED);
    return r;
  };

  // One seed, a light vertex that is not a semi-hub: the vertex budget of
  // 512 expansions meets semi-hubs and scans many times what the edge budget
  // allows; the edge budget stops within its bound, with entries left over.
  const VgcEntry one{static_cast<VertexId>(semis + 1), 0};
  const size_t one_bound = edge_bound(1, VGC_TAU_EDGES, HEAVY_DEGREE);
  Search sv = search(false, {one}, 512, 0, HEAVY_DEGREE);
  if (sv.w.edges <= 4 * one_bound)
    fail("%s: the vertex budget scanned only %llu edges (edge bound %zu); "
         "the graph is not skewed enough to show the difference",
         sd.c_str(), static_cast<unsigned long long>(sv.w.edges), one_bound);
  Search se = search(true, {one}, VGC_TAU_EDGES, 0, HEAVY_DEGREE);
  if (se.w.edges < VGC_TAU_EDGES || se.w.edges > one_bound ||
      se.x.edges != se.w.edges || se.x.seeds != 1 || se.w.deferred == 0)
    fail("%s: one seed, edge budget %zu: %llu edges (bound %zu), "
         "max_search_edges %llu, %zu deferred",
         sd.c_str(), VGC_TAU_EDGES, static_cast<unsigned long long>(se.w.edges),
         one_bound, static_cast<unsigned long long>(se.x.edges), se.w.deferred);
  printf("%s: one search from one seed: %llu edges with a vertex budget of "
         "512, %llu with an edge budget of %zu\n",
         sd.c_str(), static_cast<unsigned long long>(sv.w.edges),
         static_cast<unsigned long long>(se.w.edges), VGC_TAU_EDGES);

  // Once the budget is gone, only seeds with d = low are popped: a semi-hub
  // at low, which costs more than the whole budget of k (tau 1), then k - 1
  // light seeds at low + 1, which must all be passed on unpopped, with the
  // semi-hub's out-neighbors.
  {
    const size_t k = 10;
    std::vector<VgcEntry> seeds = {{1, 3}};
    for (VertexId v = semis + 1; seeds.size() < k; v++)
      seeds.push_back({v, 4});
    Search r = search(true, seeds, k, 3, HEAVY_DEGREE);
    size_t next_seeds = 0;
    for (VgcEntry e : r.w.next)
      next_seeds +=
          e.v > semis && e.v <= semis + k && e.d == 4 && r.dist[e.v] == 4;
    if (r.w.expansions != 1 || r.w.edges != g.degree(1) ||
        next_seeds != k - 1 || r.w.deferred != r.w.next.size())
      fail("%s: budget gone after a forced pop: %zu expansions, %llu edges "
           "(want 1 and %llu), %zu of %zu later seeds passed on",
           sd.c_str(), r.w.expansions,
           static_cast<unsigned long long>(r.w.edges),
           static_cast<unsigned long long>(g.degree(1)), next_seeds, k - 1);
  }

  // A per-task cap below seeds x tau: 40 light seeds at low + 1 (no forced
  // pops) with tau = VGC_TAU_EDGES. Without the cap the search scans more
  // than the capped bound; with it, at most that bound, with entries left.
  {
    const size_t k = 40, cap = 1000;
    std::vector<VgcEntry> seeds;
    for (VertexId v = semis + 1; seeds.size() < k; v++)
      seeds.push_back({v, 1});
    const size_t capped_bound = edge_bound(k, VGC_TAU_EDGES, HEAVY_DEGREE, cap);
    Search uncapped = search(true, seeds, k * VGC_TAU_EDGES, 0, HEAVY_DEGREE);
    Search capped =
        search(true, seeds, std::min(k * VGC_TAU_EDGES, cap), 0, HEAVY_DEGREE);
    if (uncapped.w.edges <= capped_bound || capped.w.edges > capped_bound ||
        capped.w.edges < cap || capped.w.deferred == 0)
      fail("%s: %zu seeds, cap %zu: %llu edges without the cap, %llu with it "
           "(bound %zu), %zu deferred",
           sd.c_str(), k, cap,
           static_cast<unsigned long long>(uncapped.w.edges),
           static_cast<unsigned long long>(capped.w.edges), capped_bound,
           capped.w.deferred);
  }

  // Random seeds, small and large budgets, lower heavy thresholds, per-task
  // caps. The hub and the semi-hubs are among the candidates, so that seeds
  // with d = low are heavy or cost more than the whole budget.
  for (int t = 0; t < 90; t++) {
    size_t k = 1 + rng() % 40;
    std::vector<VertexId> order;
    for (size_t i = 0; order.size() < k; i++) {
      auto v = static_cast<VertexId>(i < 3 && t % 2 == 0 ? rng() % (semis + 1)
                                                         : rng() % n);
      if (std::find(order.begin(), order.end(), v) == order.end())
        order.push_back(v);
    }
    const Dist low = static_cast<Dist>(rng() % 5);
    std::vector<VgcEntry> seeds;
    seeds.reserve(k);
    for (VertexId v : order)
      seeds.push_back({v, static_cast<Dist>(low + rng() % 3)});
    seeds[rng() % k].d = low; // at least one seed has d = low
    const size_t taus[] = {1, 64, VGC_TAU_EDGES};
    const EdgeId heavies[] = {HEAVY_DEGREE, 100, 0};
    const size_t caps[] = {VGC_NO_TASK_CAP, 0, 1, 500, 3000};
    size_t tau = taus[t % 3];
    EdgeId heavy = heavies[(t / 3) % 3];
    size_t cap = caps[(t / 9) % 5];
    std::string at = sd + " trial " + std::to_string(t) + " (" +
                     std::to_string(k) + " seeds, tau " + std::to_string(tau) +
                     ", heavy " + std::to_string(heavy) + ", cap " +
                     (cap == VGC_NO_TASK_CAP ? "none" : std::to_string(cap)) +
                     ")";
    Search r = search(true, seeds, std::min(k * tau, cap), low, heavy);
    size_t bound = edge_bound(k, tau, heavy, cap);
    if (r.w.edges > bound)
      fail("%s: %llu edges, bound %zu", at.c_str(),
           static_cast<unsigned long long>(r.w.edges), bound);
    for (VgcEntry e : r.w.next)
      if (e.d == low) {
        fail("%s: seed %u with d = low = %d was passed on", at.c_str(), e.v,
             low);
        break;
      }
    // The seeds with d = low are final (nothing writes below low), and each
    // was expanded or handed off once.
    size_t at_low = 0;
    for (VgcEntry e : seeds)
      at_low += e.d == low;
    if (r.w.expansions + r.w.heavy.size() < at_low)
      fail("%s: %zu expansions and %zu hand-offs for %zu seeds at low",
           at.c_str(), r.w.expansions, r.w.heavy.size(), at_low);
  }

  // Whole runs, from the hub (heavy) and from a light vertex. (On a graph
  // this small, a search with many seeds runs out of vertices before either
  // budget binds, so their max_search_edges are not compared.)
  check(g, 0, sd);
  check(g, static_cast<VertexId>(semis + 7), sd);
}

static int run_suite(const char* threads) {
  // Before the first ParlayLib call, which starts the scheduler.
  setenv("PARLAY_NUM_THREADS", threads, 1);
  size_t workers = parlay::num_workers();
  printf("== PARLAY_NUM_THREADS=%s: %zu workers, %s\n", threads, workers,
         edges() ? "bfs_vgc_edges" : "bfs_vgc");
  EXPECT(std::to_string(workers) == threads);
  test_write_min();
  test_search_order(workers);
  test_small();
  test_paths();
  test_grids();
  test_disconnected();
  test_alternatives(workers);
  test_heavy_lowers();
  test_stars();
  test_contention();
  test_hubs(workers);
  test_random(workers);
  test_stress(workers);
  if (edges())
    test_edge_budget(workers);
  test_huge_m();
  printf("%zu runs: %zu decreases, %zu heavy expansions in total\n", total_runs,
         total_decreases, total_heavy);
  // The cases are built to make waves race and to have heavy vertices.
  EXPECT(total_decreases > 0);
  EXPECT(total_heavy > 0);
  return finish();
}

// Each function names itself: bfs_vgc's messages, or bfs_vgc_edges's after
// --edges.
static void test_bad_args() {
  for (bool e : {false, true}) {
    auto with = [e](std::vector<std::string> args) {
      if (e)
        args.insert(args.begin(), "--edges");
      return args;
    };
    auto msg = [e](const std::string& m) {
      return std::string(e ? "bfs_vgc_edges: " : "bfs_vgc: ") + m;
    };
    expect_fail(with({"--source", "5", "5"}), msg("source 5 is not < n = 5"));
    expect_fail(with({"--source", "5", "4294967295"}),
                msg("source 4294967295 is not < n = 5"));
    expect_fail(with({"--source", "0", "0"}), msg("source 0 is not < n = 0"));
    expect_fail(with({"--too-many"}),
                msg("n = 2147483648 is too large for Dist"));
    expect_fail(with({"--tau", "0"}), msg("tau must be at least 1"));
    expect_fail(with({"--depth", "0"}), msg("depth must be at least 1"));
    expect_fail(with({"--depth", "-1"}), msg("depth must be at least 1"));
  }
}

// bfs_vgc, or bfs_vgc_edges after --edges.
static parlay::sequence<Dist> run_vgc(const Graph& g, VertexId s, size_t tau,
                                      Dist depth = VGC_DEPTH) {
  return edges() ? vgc::bfs_vgc_edges(g, s, tau, nullptr, depth)
                 : vgc::bfs_vgc(g, s, tau, nullptr, depth);
}

static int child_main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "--edges") == 0) {
    edges_mode = true;
    argv[1] = argv[0];
    argc--;
    argv++;
  }
  if (argc == 3 && strcmp(argv[1], "--threads") == 0)
    return run_suite(argv[2]);
  if (argc == 4 && strcmp(argv[1], "--source") == 0) {
    size_t n = strtoull(argv[2], nullptr, 10);
    auto s = static_cast<VertexId>(strtoull(argv[3], nullptr, 10));
    auto d = run_vgc(vgc::chain(n), s, vgc::VGC_TAU);
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  if (argc == 3 && strcmp(argv[1], "--tau") == 0) {
    auto d = run_vgc(vgc::chain(5), 0, strtoull(argv[2], nullptr, 10));
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  if (argc == 3 && strcmp(argv[1], "--depth") == 0) {
    auto d = run_vgc(vgc::chain(5), 0, vgc::VGC_TAU,
                     static_cast<Dist>(atoi(argv[2])));
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  if (argc == 2 && strcmp(argv[1], "--too-many") == 0) {
    // Only n is looked at before bfs_vgc must give up.
    Graph g;
    g.n = size_t(1) << 31;
    auto d = run_vgc(g, 0, vgc::VGC_TAU);
    printf("returned dist of length %zu\n", d.size());
    return 0;
  }
  fprintf(stderr, "unknown arguments\n");
  return 2;
}

int main(int argc, char** argv) {
  if (argc > 1)
    return child_main(argc, argv);

  for (bool e : {false, true})
    for (const char* threads : THREAD_COUNTS) {
      std::vector<std::string> args = {"--threads", threads};
      if (e)
        args.insert(args.begin(), "--edges");
      Child c = run_child(self_path(), args, "", SUITE_TIMEOUT_SECONDS);
      fputs(c.out.c_str(), stdout);
      fflush(stdout);
      fputs(c.err.c_str(), stderr);
      if (c.status != 0)
        fail("suite with PARLAY_NUM_THREADS=%s%s: exit status %d", threads,
             e ? " --edges" : "", c.status);
    }
  printf("expected failures:\n");
  test_bad_args();
  return finish();
}
