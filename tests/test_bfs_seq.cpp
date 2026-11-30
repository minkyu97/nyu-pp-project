// test_bfs_seq.cpp
//
// Tests for bfs_seq.h. The whole suite runs once for each BFS function in
// `FUNCTIONS`. Every graph is built here. Cases where a function must die
// are run by re-invoking this binary as `test_bfs_seq --source <function>
// <n> <s>` (path graph on n vertices) or `test_bfs_seq --too-many
// <function>`.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "graph.h"
#include "graph_io.h"

using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::VertexId;

using EdgeList = std::vector<std::pair<VertexId, VertexId>>;
using Dists = std::vector<Dist>;

// Expected distances below write UNREACHED as -1.
static_assert(vgc::UNREACHED == -1);

struct Function {
  const char* name;
  parlay::sequence<Dist> (*run)(const Graph&, VertexId);
};

static const Function FUNCTIONS[] = {
    {"bfs_seq", vgc::bfs_seq},
    {"bfs_seq_prefetch", vgc::bfs_seq_prefetch},
};

// The function under test.
static const Function* fn = &FUNCTIONS[0];

static parlay::sequence<Dist> bfs(const Graph& g, VertexId s) {
  return fn->run(g, s);
}

static int failures = 0;
static int skips = 0;
static std::string self_path;

#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                              \
    }                                                                          \
  } while (0)

// CSR graph with the edges of es; each vertex keeps its out-edges in the
// order they appear in es.
static Graph from_edges(size_t n, const EdgeList& es) {
  Graph g;
  g.n = n;
  g.m = es.size();
  g.offsets = parlay::sequence<EdgeId>(n + 1, 0);
  for (auto [u, v] : es)
    g.offsets[u + 1]++;
  for (size_t v = 0; v < n; v++)
    g.offsets[v + 1] += g.offsets[v];
  g.edges = parlay::sequence<VertexId>(es.size());
  std::vector<EdgeId> pos(g.offsets.begin(), g.offsets.end() - 1);
  for (auto [u, v] : es)
    g.edges[pos[u]++] = v;
  std::string err = vgc::graph_error(g);
  if (!err.empty()) {
    fprintf(stderr, "test bug: invalid graph: %s\n", err.c_str());
    std::exit(2);
  }
  return g;
}

static EdgeList symmetric(const EdgeList& es) {
  EdgeList out;
  for (auto [u, v] : es) {
    out.push_back({u, v});
    out.push_back({v, u});
  }
  return out;
}

// Reports the first mismatch, if any.
static bool check(const parlay::sequence<Dist>& got, const Dists& want,
                  const std::string& what) {
  if (got.size() != want.size()) {
    fprintf(stderr, "FAIL %s %s: dist has length %zu, expected %zu\n", fn->name,
            what.c_str(), got.size(), want.size());
    failures++;
    return false;
  }
  for (size_t v = 0; v < want.size(); v++) {
    if (got[v] != want[v]) {
      fprintf(stderr, "FAIL %s %s: dist[%zu] = %d, expected %d\n", fn->name,
              what.c_str(), v, got[v], want[v]);
      failures++;
      return false;
    }
  }
  return true;
}

static void expect_bfs(size_t n, const EdgeList& es, VertexId s,
                       const Dists& want, const std::string& what) {
  check(bfs(from_edges(n, es), s), want,
        what + " (s = " + std::to_string(s) + ")");
}

static void test_small_directed() {
  // Cycle 0 -> 1 -> 2 -> 0 with a tail 2 -> 3; 5 -> 0 is only an in-edge
  // of the cycle; 4 is isolated.
  EdgeList es = {{0, 1}, {1, 2}, {2, 0}, {2, 3}, {5, 0}};
  expect_bfs(6, es, 0, {0, 1, 2, 3, -1, -1}, "cycle");
  expect_bfs(6, es, 1, {2, 0, 1, 2, -1, -1}, "cycle");
  expect_bfs(6, es, 5, {1, 2, 3, 4, -1, 0}, "cycle");
  expect_bfs(6, es, 3, {-1, -1, -1, 0, -1, -1}, "cycle");
  expect_bfs(6, es, 4, {-1, -1, -1, -1, 0, -1}, "cycle");
}

static void test_small_undirected() {
  EdgeList es = symmetric({{0, 1}, {1, 2}, {2, 0}, {2, 3}, {5, 0}});
  expect_bfs(6, es, 0, {0, 1, 1, 2, -1, 1}, "undirected cycle");
  expect_bfs(6, es, 3, {2, 2, 1, 0, -1, 3}, "undirected cycle");
  expect_bfs(6, es, 4, {-1, -1, -1, -1, 0, -1}, "undirected cycle");

  // Two triangles joined by the path 2 - 3 - 4.
  EdgeList t = symmetric(
      {{0, 1}, {1, 2}, {2, 0}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 4}});
  expect_bfs(7, t, 0, {0, 1, 1, 2, 3, 4, 4}, "triangles");
  expect_bfs(7, t, 3, {2, 2, 1, 0, 1, 2, 2}, "triangles");
}

static void test_dag_two_paths() {
  // 0 reaches 4 by 0 -> 1 -> 2 -> 3 -> 4 and by 0 -> 6 -> 4. Both orders
  // of 0's out-edges are tried, so neither a FIFO-vs-LIFO mix-up nor
  // "first visit wins" in the wrong order can pass by luck.
  EdgeList tail = {{1, 2}, {2, 3}, {3, 4}, {6, 4}, {4, 5}};
  Dists want = {0, 1, 2, 3, 2, 3, 1};
  for (bool long_first : {true, false}) {
    EdgeList es =
        long_first ? EdgeList{{0, 1}, {0, 6}} : EdgeList{{0, 6}, {0, 1}};
    es.insert(es.end(), tail.begin(), tail.end());
    expect_bfs(7, es, 0, want, long_first ? "dag long first" : "dag short");
  }
  expect_bfs(7, {{0, 1}, {0, 6}, {1, 2}, {2, 3}, {3, 4}, {6, 4}, {4, 5}}, 2,
             {-1, -1, 0, 1, 2, 3, -1}, "dag");
}

static void test_loops_and_multi_edges() {
  // Self-loops and parallel edges, some to an already visited vertex.
  EdgeList es = {{0, 0}, {0, 1}, {0, 1}, {0, 0}, {1, 1}, {1, 2},
                 {1, 2}, {1, 0}, {2, 1}, {3, 3}, {3, 3}};
  expect_bfs(4, es, 0, {0, 1, 2, -1}, "multi");
  expect_bfs(4, es, 2, {2, 1, 0, -1}, "multi");
  expect_bfs(4, es, 3, {-1, -1, -1, 0}, "multi");

  // Every vertex points to every vertex, including itself, three times.
  EdgeList k;
  for (int rep = 0; rep < 3; rep++)
    for (VertexId u = 0; u < 50; u++)
      for (VertexId v = 0; v < 50; v++)
        k.push_back({u, v});
  Dists want(50, 1);
  want[17] = 0;
  expect_bfs(50, k, 17, want, "complete");
}

static void test_tiny() {
  expect_bfs(3, {{1, 0}, {2, 0}}, 0, {0, -1, -1}, "sink source");
  expect_bfs(3, {{1, 0}, {2, 0}}, 2, {1, -1, 0}, "sink source");
  expect_bfs(1, {}, 0, {0}, "single vertex");
  expect_bfs(1, {{0, 0}}, 0, {0}, "single self-loop");
  expect_bfs(2, {}, 1, {-1, 0}, "no edges");
  expect_bfs(2, {{0, 1}}, 1, {-1, 0}, "one edge");
}

static void test_directed_vs_undirected() {
  // Edges point toward 0: from 0 nothing else is reachable unless the
  // edges are made symmetric.
  EdgeList in = {{1, 0}, {2, 1}, {3, 2}, {4, 3}, {5, 0}, {6, 5}};
  expect_bfs(7, in, 0, {0, -1, -1, -1, -1, -1, -1}, "in-tree");
  expect_bfs(7, in, 4, {4, 3, 2, 1, 0, -1, -1}, "in-tree");
  expect_bfs(7, symmetric(in), 0, {0, 1, 2, 3, 4, 1, 2}, "in-tree sym");
  expect_bfs(7, symmetric(in), 4, {4, 3, 2, 1, 0, 5, 6}, "in-tree sym");

  // A one-way shortcut: 0 -> 3 shortens 0 to 3 but not 3 to 0.
  EdgeList ring = {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 0}, {0, 3}};
  expect_bfs(5, ring, 0, {0, 1, 2, 1, 2}, "ring");
  expect_bfs(5, ring, 3, {2, 3, 4, 0, 1}, "ring");
}

static void test_long_path() {
  const size_t n = 1000000;
  EdgeList es;
  for (size_t v = n - 1; v-- > 0;)
    es.push_back({static_cast<VertexId>(v), static_cast<VertexId>(v + 1)});
  Graph g = from_edges(n, es);

  auto d = bfs(g, 0);
  Dists want(n);
  for (size_t v = 0; v < n; v++)
    want[v] = static_cast<Dist>(v);
  check(d, want, "path from 0");

  const size_t mid = n / 2;
  for (size_t v = 0; v < n; v++)
    want[v] = v < mid ? -1 : static_cast<Dist>(v - mid);
  check(bfs(g, static_cast<VertexId>(mid)), want, "path from mid");

  Graph h = from_edges(n, symmetric(es));
  for (size_t v = 0; v < n; v++)
    want[v] = static_cast<Dist>(v < mid ? mid - v : v - mid);
  check(bfs(h, static_cast<VertexId>(mid)), want, "undirected path from mid");
}

static void test_grid() {
  // rows x cols grid, 4-neighbor, vertex r * cols + c.
  const size_t rows = 300, cols = 457;
  auto id = [&](size_t r, size_t c) {
    return static_cast<VertexId>(r * cols + c);
  };
  EdgeList es;
  for (size_t r = 0; r < rows; r++)
    for (size_t c = 0; c < cols; c++) {
      if (r + 1 < rows)
        es.push_back({id(r, c), id(r + 1, c)});
      if (c + 1 < cols)
        es.push_back({id(r, c), id(r, c + 1)});
    }
  Graph g = from_edges(rows * cols, symmetric(es));

  auto manhattan = [&](size_t r0, size_t c0) {
    Dists want(rows * cols);
    for (size_t r = 0; r < rows; r++)
      for (size_t c = 0; c < cols; c++) {
        size_t dr = r > r0 ? r - r0 : r0 - r, dc = c > c0 ? c - c0 : c0 - c;
        want[id(r, c)] = static_cast<Dist>(dr + dc);
      }
    return want;
  };
  check(bfs(g, id(0, 0)), manhattan(0, 0), "grid from corner");
  check(bfs(g, id(rows - 1, cols - 1)), manhattan(rows - 1, cols - 1),
        "grid from far corner");
  check(bfs(g, id(123, 45)), manhattan(123, 45), "grid interior");

  // Directed edges only go down and right, so the corner still reaches
  // everything at the same distance, but an interior vertex only reaches
  // its lower-right quadrant.
  Graph dg = from_edges(rows * cols, es);
  check(bfs(dg, id(0, 0)), manhattan(0, 0), "directed grid corner");
  Dists want = manhattan(123, 45);
  for (size_t r = 0; r < rows; r++)
    for (size_t c = 0; c < cols; c++)
      if (r < 123 || c < 45)
        want[id(r, c)] = -1;
  check(bfs(dg, id(123, 45)), want, "directed grid interior");
}

// Deliberately naive reference: relax every edge until nothing changes.
static Dists reference(size_t n, const EdgeList& es, VertexId s) {
  Dists d(n, -1);
  d[s] = 0;
  for (bool changed = true; changed;) {
    changed = false;
    for (auto [u, v] : es) {
      if (d[u] >= 0 && (d[v] < 0 || d[u] + 1 < d[v])) {
        d[v] = d[u] + 1;
        changed = true;
      }
    }
  }
  return d;
}

static void cross_check(size_t n, const EdgeList& es, VertexId s,
                        const std::string& what, size_t& reached,
                        size_t& missed) {
  Dists want = reference(n, es, s);
  if (!check(bfs(from_edges(n, es), s), want, what))
    fprintf(stderr, "  n = %zu, m = %zu, s = %u\n", n, es.size(), s);
  for (Dist x : want)
    (x < 0 ? missed : reached)++;
}

static EdgeList random_edges(std::mt19937_64& rng, size_t n, size_t m) {
  EdgeList es;
  for (size_t i = 0; i < m; i++)
    es.push_back(
        {static_cast<VertexId>(rng() % n), static_cast<VertexId>(rng() % n)});
  return es;
}

static void test_random() {
  const uint64_t seed = 20261128;
  std::mt19937_64 rng(seed);
  size_t reached = 0, missed = 0;
  const int trials = 5000, large = 20;
  for (int t = 0; t < trials + large; t++) {
    size_t n, m;
    if (t < trials) {
      // Mostly sparse (many unreachable vertices), sometimes dense.
      n = 1 + rng() % 40;
      m = t % 4 == 0 ? rng() % (n * n + 1) : rng() % (2 * n + 1);
    } else {
      n = 1000 + rng() % 4000;
      m = n / 2 + rng() % (3 * n);
    }
    EdgeList es = random_edges(rng, n, m);
    if (t % 2 == 1)
      es = symmetric(es);
    auto s = static_cast<VertexId>(rng() % n);
    cross_check(n, es, s,
                "random seed " + std::to_string(seed) + " trial " +
                    std::to_string(t),
                reached, missed);
  }
  printf("random: %d small + %d large graphs, %zu reached and %zu "
         "unreached vertices checked\n",
         trials, large, reached, missed);
  EXPECT(reached > 10000 && missed > 10000);
}

static void test_star() {
  // Each leaf is reachable only through its own edge from the centre c; the
  // leaves are shuffled so the centre's first and last edges are arbitrary.
  const size_t n = 3001;
  const VertexId c = 1234;
  std::vector<VertexId> leaves;
  for (VertexId v = 0; v < n; v++)
    if (v != c)
      leaves.push_back(v);
  std::mt19937_64 rng(5);
  std::shuffle(leaves.begin(), leaves.end(), rng);
  VertexId leaf = leaves[n / 2];

  EdgeList out;
  for (VertexId v : leaves)
    out.push_back({c, v});
  Dists one(n, 1);
  one[c] = 0;
  expect_bfs(n, out, c, one, "out-star");
  Dists alone(n, -1);
  alone[leaf] = 0;
  expect_bfs(n, out, leaf, alone, "out-star");

  EdgeList both = out;
  for (VertexId v : leaves)
    both.push_back({v, c});
  expect_bfs(n, both, c, one, "star");
  Dists two(n, 2);
  two[c] = 1;
  two[leaf] = 0;
  expect_bfs(n, both, leaf, two, "star");
}

static void test_hubs() {
  // A few hubs of degree about n / 4 on top of a sparse random graph, so
  // that many vertices are reachable only through one hub edge.
  const uint64_t seed = 4242;
  std::mt19937_64 rng(seed);
  size_t reached = 0, missed = 0;
  const int trials = 200;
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
    cross_check(n, es, s,
                "hubs seed " + std::to_string(seed) + " trial " +
                    std::to_string(t),
                reached, missed);
  }
  printf("hubs: %d graphs, %zu reached and %zu unreached vertices checked\n",
         trials, reached, missed);
  EXPECT(reached > 100000 && missed > 100000);
}

// True if a private anonymous mapping of the given size can be created.
// Without MAP_NORESERVE it goes through the same overcommit accounting as a
// heap allocation of that size, which with vm.overcommit_memory = 0 fails
// (bad_alloc, or an AddressSanitizer abort) above RAM + swap.
static bool can_reserve(size_t bytes) {
  void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED)
    return false;
  munmap(p, bytes);
  return true;
}

static void test_huge_m() {
  // m > 2^32, with the edges that matter at indices >= 2^32. Vertex 0 owns
  // edges [0, 2^32) but is unreachable from the source, so the 16 GiB of
  // fresh uninitialized memory is never touched; edges[0] is set only so
  // that a truncated 32-bit edge index reads a valid vertex.
  const EdgeId big = EdgeId(1) << 32;
  const size_t bytes = (big + 2) * sizeof(VertexId);
  // 1 MiB of slack for the allocator's own header.
  if (!can_reserve(bytes + (size_t(1) << 20))) {
    printf("SKIP huge-m: cannot reserve %zu GiB of address space (RAM + swap "
           "or ulimit -v too small)\n",
           bytes >> 30);
    skips++;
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
  bool ok = check(bfs(g, 1), {-1, 0, 1, 2}, "m > 2^32");
  printf("RAN huge-m: m = 2^32 + 2, %s\n", ok ? "passed" : "FAILED");
}

static std::string quote(const std::string& s) { return "'" + s + "'"; }

// Runs `self args` and expects exit status 1 with an "ERROR: " message
// containing want.
static void expect_fail(const std::string& args, const std::string& want) {
  std::string cmd = "timeout 20 " + quote(self_path) + " " + args + " 2>&1";
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) {
    fprintf(stderr, "FAIL %s: popen failed\n", args.c_str());
    failures++;
    return;
  }
  std::string out;
  char buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof(buf), p)) > 0)
    out.append(buf, k);
  int st = pclose(p);
  int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  bool ok = code == 1 && out.rfind("ERROR: ", 0) == 0 &&
            out.find(want) != std::string::npos;
  if (!out.empty() && out.back() == '\n')
    out.pop_back();
  printf("  %-39s exit %d: %s\n", args.c_str(), code, out.c_str());
  if (!ok) {
    fprintf(stderr, "FAIL %s: expected exit 1 and a message with \"%s\"\n",
            args.c_str(), want.c_str());
    failures++;
  }
}

static void test_bad_source() {
  std::string f = fn->name;
  expect_fail("--source " + f + " 5 5", f + ": source 5 is not < n = 5");
  expect_fail("--source " + f + " 5 4294967295",
              f + ": source 4294967295 is not < n = 5");
  expect_fail("--source " + f + " 0 0", f + ": source 0 is not < n = 0");
  expect_fail("--too-many " + f, f + ": n = 2147483648 is too large for Dist");
}

static const Function* find_function(const char* name) {
  for (const Function& f : FUNCTIONS)
    if (strcmp(f.name, name) == 0)
      return &f;
  fprintf(stderr, "unknown function %s\n", name);
  std::exit(2);
}

static void run_child(int argc, char** argv) {
  if (argc == 5 && strcmp(argv[1], "--source") == 0) {
    fn = find_function(argv[2]);
    size_t n = strtoull(argv[3], nullptr, 10);
    EdgeList es;
    for (size_t v = 0; v + 1 < n; v++)
      es.push_back({static_cast<VertexId>(v), static_cast<VertexId>(v + 1)});
    auto s = static_cast<VertexId>(strtoull(argv[4], nullptr, 10));
    auto d = bfs(from_edges(n, es), s);
    printf("returned dist of length %zu\n", d.size());
    std::exit(0);
  }
  if (argc == 3 && strcmp(argv[1], "--too-many") == 0) {
    fn = find_function(argv[2]);
    // n = 2^31 is the smallest n where d[u] + 1 could overflow. Only n is
    // looked at before the function must give up, so the CSR arrays stay
    // empty.
    Graph g;
    g.n = size_t(1) << 31;
    auto d = bfs(g, 0);
    printf("returned dist of length %zu\n", d.size());
    std::exit(0);
  }
}

int main(int argc, char** argv) {
  if (argc > 1) {
    run_child(argc, argv);
    fprintf(stderr, "unknown arguments\n");
    return 2;
  }
  char exe[4096];
  ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (len <= 0) {
    fprintf(stderr, "setup failed: cannot read /proc/self/exe\n");
    return 2;
  }
  exe[len] = '\0';
  self_path = exe;

  for (const Function& f : FUNCTIONS) {
    fn = &f;
    printf("== %s\n", fn->name);
    test_small_directed();
    test_small_undirected();
    test_dag_two_paths();
    test_loops_and_multi_edges();
    test_tiny();
    test_directed_vs_undirected();
    test_star();
    test_long_path();
    test_grid();
    test_random();
    test_hubs();
    test_huge_m();
    printf("expected failures:\n");
    test_bad_source();
  }

  if (failures > 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("all bfs_seq.h tests passed (%d case(s) skipped)\n", skips);
  return 0;
}
