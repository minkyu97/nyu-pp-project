// test_reach_seq.cpp
//
// Tests for reach_seq.h: on every graph its flags must be the set
// that bfs_seq reaches (checker.h reach_mismatch). reach_seq is sequential,
// so the suite runs once, with the default worker count. Cases where
// reach_seq must die run as `test_reach_seq --source <n> <s>` (path graph on
// n vertices).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "checker.h"
#include "generators.h"
#include "graph.h"
#include "graph_testing.h"
#include "reach_seq.h"
#include "testing.h"

using vgc::EdgeId;
using vgc::Graph;
using vgc::Reach;
using vgc::VertexId;
using vgc::testing::can_reserve;
using vgc::testing::concat;
using vgc::testing::EdgeList;
using vgc::testing::expect_fail;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::from_edges;
using vgc::testing::random_edges;
using vgc::testing::skip;
using vgc::testing::symmetric;

// Checks reach_seq from s against bfs_seq; reports the difference, if any.
static bool check(const Graph& g, VertexId s, const std::string& what) {
  std::string err =
      vgc::reach_mismatch(vgc::reach_seq(g, s), vgc::bfs_seq(g, s));
  if (!err.empty())
    return fail("reach_seq %s (s = %u): %s", what.c_str(), s, err.c_str());
  return true;
}

struct SmallCase {
  const char* name;
  size_t n;
  EdgeList es;
};

// The hand-built graphs of test_bfs_frontier, each from every source.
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
      check(g, s, c.name);
  }

  // A few outputs written out, independent of bfs_seq.
  using Flags = parlay::sequence<Reach>;
  EXPECT((vgc::reach_seq(from_edges(1, {}), 0) == Flags{1}));
  EXPECT((vgc::reach_seq(from_edges(6, cycle), 3) == Flags{0, 0, 0, 1, 0, 0}));
  EXPECT((vgc::reach_seq(from_edges(6, cycle), 5) == Flags{1, 1, 1, 1, 0, 1}));
  EXPECT(
      (vgc::reach_seq(from_edges(3, {{1, 0}, {2, 0}}), 0) == Flags{1, 0, 0}));
}

static void test_paths() {
  const size_t n = 50000;
  check(vgc::chain(n, true), 0, "directed path");
  check(vgc::chain(n, true), static_cast<VertexId>(n / 3), "directed path");
  check(vgc::chain(n, false), n / 2, "path");
  check(vgc::chain(1000000, true), 0, "directed path");
}

static void test_grids() {
  const size_t rows = 250, cols = 1600;
  for (bool directed : {false, true}) {
    Graph g = vgc::grid(rows, cols, directed);
    const char* name = directed ? "directed grid" : "grid";
    check(g, 0, name);
    check(g, static_cast<VertexId>(177 * cols + 611), name);
  }
  check(vgc::grid(rows, cols, true), static_cast<VertexId>(rows * cols - 1),
        "directed grid");
  check(vgc::grid(3, 30000), 1, "thin grid");
}

// Stars with out-edges in shuffled order, from the centre and from a leaf.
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
  check(out_star, c, "out-star");
  check(out_star, leaves[0], "out-star");
  Graph star = from_edges(n, both);
  check(star, c, "star");
  check(star, leaves[n / 2], "star");
}

// A few hubs of degree about n / 4 on top of a sparse random graph, as in
// test_bfs_frontier, plus a large one.
static void test_hubs() {
  const uint64_t seed = 4242;
  std::mt19937_64 rng(seed);
  const int trials = 100, large = 1;
  for (int t = 0; t < trials + large; t++) {
    size_t n = t < trials ? 400 + rng() % 3600 : 1000000;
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

static void test_random() {
  const uint64_t seed = 20261213;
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
          "random seed " + std::to_string(seed) + " trial " +
              std::to_string(t));
  }
}

// Disconnected graphs, as in test_reach_vgc: copies of a grid and a random
// graph side by side, from a source in each copy.
static void test_disconnected() {
  std::mt19937_64 rng(31337);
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
    for (size_t i = 0; i < part / 10; i++)
      es.push_back({static_cast<VertexId>(base + rng() % part),
                    static_cast<VertexId>(base + rng() % part)});
  }
  Graph directed = from_edges(copies * part, es);
  Graph undirected = from_edges(copies * part, symmetric(es));
  for (size_t c = 0; c < copies; c++) {
    auto s = static_cast<VertexId>(c * part + rng() % part);
    check(directed, s, "disconnected directed");
    check(undirected, s, "disconnected");
  }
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
  bool ok = vgc::reach_seq(g, 1) == parlay::sequence<Reach>{0, 1, 1, 1};
  EXPECT(ok);
  printf("RAN huge-m: m = 2^32 + 2, %s\n", ok ? "passed" : "FAILED");
}

static void test_bad_source() {
  expect_fail({"--source", "5", "5"}, "reach_seq: source 5 is not < n = 5");
  expect_fail({"--source", "5", "4294967295"},
              "reach_seq: source 4294967295 is not < n = 5");
  expect_fail({"--source", "0", "0"}, "reach_seq: source 0 is not < n = 0");
}

int main(int argc, char** argv) {
  if (argc == 4 && strcmp(argv[1], "--source") == 0) {
    size_t n = strtoull(argv[2], nullptr, 10);
    auto s = static_cast<VertexId>(strtoull(argv[3], nullptr, 10));
    auto reach = vgc::reach_seq(vgc::chain(n), s);
    printf("returned reach of length %zu\n", reach.size());
    return 0;
  }
  if (argc > 1) {
    fprintf(stderr, "unknown arguments\n");
    return 2;
  }
  test_small();
  test_paths();
  test_grids();
  test_stars();
  test_hubs();
  test_random();
  test_disconnected();
  test_huge_m();
  printf("expected failures:\n");
  test_bad_source();
  return finish();
}
