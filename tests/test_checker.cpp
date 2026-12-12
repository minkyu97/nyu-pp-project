// test_checker.cpp
//
// Tests for checker.h. A checker must accept every correct output and reject
// every other, naming the first wrong entry. The truth is bfs_seq's output.
// On thousands of small graphs, bfs_error, dist_mismatch and reach_mismatch
// are run on the truth and on systematic corruptions of it, and for graphs of
// up to 5 vertices bfs_error is run on every array with entries in
// {-1, .., n - 1}; each must accept exactly the arrays equal to the truth.
// Larger graphs (>= 10^6 vertices) cover the parallel passes and that the
// smallest of several wrong indices is reported. The reach_load and
// reach_claim helpers of bfs_common.h are run by many tasks at once.
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "checker.h"
#include "generators.h"
#include "graph.h"
#include "graph_io.h"
#include "testing.h"

using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::Reach;
using vgc::UNREACHED;
using vgc::VertexId;
using vgc::testing::fail;
using vgc::testing::finish;

using EdgeList = std::vector<std::pair<VertexId, VertexId>>;
using Dists = parlay::sequence<Dist>;
using Reaches = parlay::sequence<Reach>;

static_assert(UNREACHED == -1, "the arrays below write UNREACHED as -1");

static constexpr Dist DIST_MAX = std::numeric_limits<Dist>::max();
static constexpr Dist DIST_MIN = std::numeric_limits<Dist>::min();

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

static EdgeList reversed(const EdgeList& es) {
  EdgeList out;
  for (auto [u, v] : es)
    out.push_back({v, u});
  return out;
}

// The edges of g in CSR order.
static EdgeList edge_list(const Graph& g) {
  EdgeList es;
  for (VertexId u = 0; u < g.n; u++)
    for (VertexId v : g.neighbors(u))
      es.push_back({u, v});
  return es;
}

static EdgeList random_edges(std::mt19937_64& rng, size_t n, size_t m) {
  EdgeList es;
  for (size_t i = 0; i < m; i++)
    es.push_back(
        {static_cast<VertexId>(rng() % n), static_cast<VertexId>(rng() % n)});
  return es;
}

// Helpers run once per candidate use plain loops: a parlay primitive wakes
// the idle workers even for a few elements, which made the AddressSanitizer
// build three times slower on 24 threads.

template <typename T>
static bool same(const parlay::sequence<T>& a, const parlay::sequence<T>& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

template <typename F> static Dists dists_of(size_t n, const F& f) {
  Dists d(n);
  for (size_t v = 0; v < n; v++)
    d[v] = f(v);
  return d;
}

static Reaches reach_of(const Dists& d) {
  Reaches r(d.size());
  for (size_t v = 0; v < d.size(); v++)
    r[v] = static_cast<Reach>(d[v] != UNREACHED);
  return r;
}

static std::string show(const Dists& d) {
  if (d.size() > 16)
    return "<array of length " + std::to_string(d.size()) + ">";
  std::string out = "[";
  for (size_t i = 0; i < d.size(); i++)
    out += (i ? ", " : "") + std::to_string(d[i]);
  return out + "]";
}

static std::string show(const Reaches& r) {
  if (r.size() > 16)
    return "<array of length " + std::to_string(r.size()) + ">";
  std::string out = "[";
  for (size_t i = 0; i < r.size(); i++)
    out += (i ? ", " : "") + std::to_string(r[i]);
  return out + "]";
}

// "dist[v]"-style token for a message.
static std::string entry(const char* name, size_t v) {
  return std::string(name) + "[" + std::to_string(v) + "]";
}

static bool has(const std::string& msg, const std::string& sub) {
  bool ok = msg.find(sub) != std::string::npos;
  if (!ok)
    fprintf(stderr, "  message \"%s\" lacks \"%s\"\n", msg.c_str(),
            sub.c_str());
  return ok;
}

// Wrong verdicts in the current test; only the first few are printed, and
// end_test() reports the count.
static long wrong_verdicts = 0;
static constexpr long MAX_SHOWN = 20;

[[gnu::format(printf, 1, 2)]] static bool wrong(const char* fmt, ...) {
  if (wrong_verdicts++ >= MAX_SHOWN)
    return false;
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return fail("%s", buf);
}

static void end_test(const char* name) {
  if (wrong_verdicts > 0)
    fail("%s: %ld wrong verdict(s), at most %ld shown", name, wrong_verdicts,
         MAX_SHOWN);
  wrong_verdicts = 0;
}

static long verdicts = 0;

// Expects bfs_error(g, s, d) to accept d iff d == truth. If d differs from
// truth only at vertex named, the message must name dist[named].
static bool bfs_verdict(const Graph& g, VertexId s, const Dists& d,
                        const Dists& truth, const std::string& what,
                        long named = -1) {
  verdicts++;
  std::string err = vgc::bfs_error(g, s, d);
  bool right = same(d, truth);
  if (err.empty() && !right)
    return wrong("%s: bfs_error accepted %s from s = %u; truth %s",
                 what.c_str(), show(d).c_str(), s, show(truth).c_str());
  if (!err.empty() && right)
    return wrong("%s: bfs_error rejected the truth %s from s = %u: %s",
                 what.c_str(), show(d).c_str(), s, err.c_str());
  if (!right && d.size() != truth.size() && !has(err, "has length"))
    return wrong("%s: wrong message for length %zu", what.c_str(), d.size());
  if (!right && named >= 0 &&
      !has(err, entry("dist", static_cast<size_t>(named))))
    return wrong("%s: bfs_error on %s from s = %u does not name vertex %ld",
                 what.c_str(), show(d).c_str(), s, named);
  return true;
}

// Expects dist_mismatch(d, truth) to accept d iff d == truth and else to
// name the first difference.
static bool dist_verdict(const Dists& d, const Dists& truth,
                         const std::string& what) {
  verdicts++;
  std::string err = vgc::dist_mismatch(d, truth);
  if (err.empty() != same(d, truth))
    return wrong("%s: dist_mismatch(%s, %s) = \"%s\"", what.c_str(),
                 show(d).c_str(), show(truth).c_str(), err.c_str());
  if (err.empty())
    return true;
  if (d.size() != truth.size())
    return has(err, "has length") ||
           wrong("%s: dist_mismatch on length %zu", what.c_str(), d.size());
  size_t i = 0;
  while (d[i] == truth[i])
    i++;
  return has(err, entry("dist", i) + " = ") ||
         wrong("%s: dist_mismatch does not name index %zu", what.c_str(), i);
}

// Expects reach_mismatch(r, truth) to accept r iff r == reach_of(truth) and
// else to name the first difference.
static bool reach_verdict(const Reaches& r, const Dists& truth,
                          const std::string& what) {
  verdicts++;
  std::string err = vgc::reach_mismatch(r, truth);
  Reaches want = reach_of(truth);
  if (err.empty() != same(r, want))
    return wrong("%s: reach_mismatch(%s, %s) = \"%s\"", what.c_str(),
                 show(r).c_str(), show(truth).c_str(), err.c_str());
  if (err.empty())
    return true;
  if (r.size() != want.size())
    return has(err, "has length") ||
           wrong("%s: reach_mismatch on length %zu", what.c_str(), r.size());
  size_t i = 0;
  while (r[i] == want[i])
    i++;
  return has(err, entry("reach", i) + " = ") ||
         wrong("%s: reach_mismatch does not name index %zu", what.c_str(), i);
}

// Calls f(d, v) for corruptions d of truth = BFS distances of g from s, where
// v is the vertex of a single-entry corruption, else -1. es is g's edge list.
static void
for_each_corruption(const Graph& g, const EdgeList& es, VertexId s,
                    const Dists& truth,
                    const std::function<void(const Dists&, long)>& f) {
  const size_t n = g.n;
  Dists d = truth;
  for (size_t v = 0; v < n; v++) {
    int64_t t = truth[v];
    std::vector<int64_t> xs = {DIST_MIN, -3,           -2,      t - 1,
                               t + 1,    DIST_MAX - 1, DIST_MAX};
    for (int64_t x = -1; x <= static_cast<int64_t>(n); x++)
      xs.push_back(x);
    for (int64_t x : xs) {
      if (x < DIST_MIN || x > DIST_MAX)
        continue;
      d[v] = static_cast<Dist>(x);
      f(d, static_cast<long>(v));
    }
    d[v] = truth[v];
  }

  for (Dist c : {-2, -1, 1, 2}) {
    f(dists_of(n, [&](size_t v) { return truth[v] + (truth[v] >= 0 ? c : 0); }),
      -1);
    f(dists_of(n, [&](size_t v) { return truth[v] + c; }), -1);
  }
  f(Dists(n, UNREACHED), -1);
  f(Dists(n, 0), -1);
  f(dists_of(n, [](size_t v) { return static_cast<Dist>(v); }), -1);

  for (size_t u = 0; u < n; u++)
    for (size_t v = u + 1; v < n; v++) {
      if (d[u] == d[v])
        continue;
      std::swap(d[u], d[v]);
      f(d, -1);
      std::swap(d[u], d[v]);
    }

  for (VertexId t = 0; t < n; t++)
    if (t != s)
      f(vgc::bfs_seq(g, t), -1);
  f(vgc::bfs_seq(from_edges(n, reversed(es)), s), -1);
  f(vgc::bfs_seq(from_edges(n, symmetric(es)), s), -1);

  f(Dists(), -1);
  f(Dists(truth.begin(), truth.end() - 1), -1);
  for (Dist x : {UNREACHED, 0, 1, static_cast<Dist>(n)}) {
    Dists longer = truth;
    longer.push_back(x);
    f(longer, -1);
  }
}

// Runs the three checkers on the truth for (g, s) and on its corruptions,
// and reach_mismatch on every single-entry change of the truth's reach array.
static void check_all_corruptions(const Graph& g, const EdgeList& es,
                                  VertexId s, const std::string& what) {
  Dists truth = vgc::bfs_seq(g, s);
  bfs_verdict(g, s, truth, truth, what);
  dist_verdict(truth, truth, what);
  reach_verdict(reach_of(truth), truth, what);
  for_each_corruption(g, es, s, truth, [&](const Dists& d, long v) {
    bfs_verdict(g, s, d, truth, what, v);
    dist_verdict(d, truth, what);
    reach_verdict(reach_of(d), truth, what);
  });
  Reaches r = reach_of(truth);
  for (size_t v = 0; v < r.size(); v++) {
    for (int x : {0, 1, 2, 255}) {
      r[v] = static_cast<Reach>(x);
      reach_verdict(r, truth, what);
    }
    r[v] = static_cast<Reach>(truth[v] != UNREACHED);
  }
}

static void test_messages() {
  // 0 -> {1, 2}, 1 -> 3, 2 -> 3, 3 -> {4, 4}, 4 -> 4, 5 -> 0; edge i is the
  // i-th pair below.
  EdgeList es = {{0, 1}, {0, 2}, {1, 3}, {2, 3},
                 {3, 4}, {3, 4}, {4, 4}, {5, 0}};
  Graph g = from_edges(6, es);
  auto expect = [&](VertexId s, const Dists& d, const std::string& want) {
    std::string got = vgc::bfs_error(g, s, d);
    if (got != want)
      fail("bfs_error(s = %u, %s) = \"%s\", expected \"%s\"", s,
           show(d).c_str(), got.c_str(), want.c_str());
  };
  Dists truth = {0, 1, 1, 2, 3, -1};
  expect(0, truth, "");
  expect(5, {1, 2, 2, 3, 4, 0}, "");
  expect(4, {-1, -1, -1, -1, 0, -1}, "");

  expect(6, truth, "source 6 is not < n = 6");
  expect(UINT32_MAX, truth, "source 4294967295 is not < n = 6");
  EXPECT(vgc::bfs_error(Graph(), 0, {}) == "source 0 is not < n = 0");
  expect(0, {0, 1, 1, 2, 3}, "dist has length 5, expected n = 6");
  expect(0, {0, 1, 1, 2, 3, -1, -1}, "dist has length 7, expected n = 6");
  expect(0, {}, "dist has length 0, expected n = 6");

  expect(0, {0, 1, 1, 2, 3, -2}, "dist[5] = -2 is below UNREACHED = -1");
  expect(0, {0, 1, 1, 2, 3, DIST_MIN},
         "dist[5] = -2147483648 is below UNREACHED = -1");
  expect(0, {1, 2, 2, 3, 4, -1}, "dist[0] = 1 at the source, expected 0");
  expect(0, {-1, 1, 1, 2, 3, -1},
         "dist[0] = UNREACHED at the source, expected 0");
  expect(0, {0, 1, 1, 2, 3, 0}, "dist[5] = 0, but 5 is not the source 0");
  // The smallest vertex with a bad entry of its own comes first.
  expect(0, {0, 1, 0, 2, 3, -2}, "dist[2] = 0, but 2 is not the source 0");
  expect(3, {0, 1, 0, 2, 3, -2}, "dist[0] = 0, but 0 is not the source 3");
  expect(0, {0, 1, 1, 2, -1, -2}, "dist[5] = -2 is below UNREACHED = -1");

  expect(0, {0, 1, 1, 2, -1, -1},
         "edge 4 (3 -> 4): dist[3] = 2, but dist[4] = UNREACHED");
  expect(0, {0, 1, 1, 3, 4, -1},
         "edge 2 (1 -> 3): dist[3] = 3 > dist[1] + 1 = 2");
  expect(0, {0, 1, 1, 2, DIST_MAX, -1},
         "edge 4 (3 -> 4): dist[4] = 2147483647 > dist[3] + 1 = 3");
  expect(0, {0, 1, 1, DIST_MAX, DIST_MAX, -1},
         "edge 2 (1 -> 3): dist[3] = 2147483647 > dist[1] + 1 = 2");
  // An edge problem comes before a missing parent (5).
  expect(0, {0, 1, 1, 2, -1, 7},
         "edge 4 (3 -> 4): dist[3] = 2, but dist[4] = UNREACHED");

  expect(0, {0, 1, 1, 2, 3, 1},
         "dist[5] = 1, but no in-edge of 5 comes from a vertex at distance 0");
  // The self-loop 4 -> 4 and the parallel edges 3 -> 4 are no parent.
  expect(0, {0, 1, 1, 2, 2, -1},
         "dist[4] = 2, but no in-edge of 4 comes from a vertex at distance 1");
  expect(0, {0, 1, 1, 2, 2, 1},
         "dist[4] = 2, but no in-edge of 4 comes from a vertex at distance 1");
  expect(0, {0, 1, 1, 2, 3, DIST_MAX},
         "dist[5] = 2147483647, but no in-edge of 5 comes from a vertex at "
         "distance 2147483646");
  expect(4, {-1, -1, -1, -1, 0, 1},
         "edge 7 (5 -> 0): dist[5] = 1, but dist[0] = UNREACHED");

  auto dm = [](const Dists& a, const Dists& b) {
    return vgc::dist_mismatch(a, b);
  };
  EXPECT(dm({}, {}).empty());
  EXPECT(dm({0, 1, -1}, {0, 1, -1}).empty());
  EXPECT(dm({0, 1, -1}, {0, 1, 2}) == "dist[2] = UNREACHED, expected 2");
  EXPECT(dm({0, 5, -1}, {0, 1, 2}) == "dist[1] = 5, expected 1");
  EXPECT(dm({0, 1}, {0, 1, 2}) == "dist has length 2, expected 3");
  EXPECT(dm({0, 1, 2}, {}) == "dist has length 3, expected 0");

  auto rm = [](const Reaches& r, const Dists& d) {
    return vgc::reach_mismatch(r, d);
  };
  EXPECT(rm({}, {}).empty());
  EXPECT(rm({1, 1, 0}, {0, 1, -1}).empty());
  EXPECT(rm({1, 0, 1}, {0, 1, -1}) == "reach[1] = 0, but dist[1] = 1");
  EXPECT(rm({1, 1, 1}, {0, 1, -1}) == "reach[2] = 1, but dist[2] = UNREACHED");
  EXPECT(rm({1, 2, 0}, {0, 1, -1}) == "reach[1] = 2 is neither 0 nor 1");
  EXPECT(rm({1, 1, 255}, {0, 1, -1}) == "reach[2] = 255 is neither 0 nor 1");
  EXPECT(rm({1, 3, 1}, {0, 1, -1}) == "reach[1] = 3 is neither 0 nor 1");
  EXPECT(rm({1}, {0, 1}) ==
         "reach has length 1, expected 2 (the length of dist)");
}

static void test_accepts() {
  // bfs_seq's and bfs_seq_prefetch's outputs on structured graphs.
  struct Case {
    std::string name;
    Graph g;
  };
  std::vector<Case> cases;
  cases.push_back({"empty-edges", from_edges(5, {})});
  EdgeList loops = {{0, 0}, {0, 1}, {0, 1}, {1, 1},
                    {1, 2}, {2, 1}, {3, 3}, {3, 3}};
  cases.push_back({"loops", from_edges(4, loops)});
  cases.push_back({"chain", vgc::chain(1000)});
  cases.push_back({"directed chain", vgc::chain(1000, true)});
  cases.push_back({"grid", vgc::grid(37, 53)});
  cases.push_back({"directed grid", vgc::grid(37, 53, true)});
  cases.push_back({"grid 1 x 1", vgc::grid(1, 1)});
  EdgeList out_star, in_star;
  for (VertexId v = 1; v < 300; v++) {
    out_star.push_back({0, v});
    in_star.push_back({v, 0});
  }
  cases.push_back({"out-star", from_edges(300, out_star)});
  cases.push_back({"in-star", from_edges(300, in_star)});
  cases.push_back({"star", from_edges(300, symmetric(out_star))});
  long accepted = 0;
  for (const Case& c : cases)
    for (VertexId s = 0; s < c.g.n; s += 1 + static_cast<VertexId>(c.g.n / 7)) {
      Dists d = vgc::bfs_seq(c.g, s);
      std::string what = c.name + " s = " + std::to_string(s);
      bfs_verdict(c.g, s, d, d, what);
      bfs_verdict(c.g, s, vgc::bfs_seq_prefetch(c.g, s), d, what);
      reach_verdict(reach_of(d), d, what);
      accepted++;
    }
  printf("accepts: %zu structured graphs, %ld sources\n", cases.size(),
         accepted);
}

static void test_small_structured() {
  std::vector<std::pair<std::string, Graph>> graphs;
  graphs.emplace_back("chain", vgc::chain(9));
  graphs.emplace_back("directed chain", vgc::chain(9, true));
  graphs.emplace_back("grid", vgc::grid(3, 4));
  graphs.emplace_back("directed grid", vgc::grid(3, 4, true));
  graphs.emplace_back("one vertex", vgc::grid(1, 1));
  graphs.emplace_back("no edges", from_edges(6, {}));
  EdgeList star, cycle, complete;
  for (VertexId v = 0; v < 8; v++) {
    if (v != 3)
      star.push_back({3, v});
    cycle.push_back({v, (v + 1) % 8});
  }
  for (VertexId u = 0; u < 5; u++)
    for (VertexId v = 0; v < 5; v++)
      complete.push_back({u, v});
  graphs.emplace_back("out-star", from_edges(8, star));
  graphs.emplace_back("in-star", from_edges(8, reversed(star)));
  graphs.emplace_back("star", from_edges(8, symmetric(star)));
  graphs.emplace_back("cycle", from_edges(8, cycle));
  graphs.emplace_back("complete with loops", from_edges(5, complete));
  for (const auto& [name, g] : graphs) {
    EdgeList es = edge_list(g);
    for (VertexId s = 0; s < g.n; s++)
      check_all_corruptions(g, es, s, name);
  }
  printf("small structured: %zu graphs, every source\n", graphs.size());
}

static void test_random_corruptions() {
  const uint64_t seed = 20261130;
  std::mt19937_64 rng(seed);
  const int trials = 1500;
  long before = verdicts;
  for (int t = 0; t < trials; t++) {
    size_t n = 1 + rng() % 12;
    size_t m = t % 5 == 0 ? rng() % (n * n + 1) : rng() % (2 * n + 1);
    EdgeList es = random_edges(rng, n, m);
    if (t % 2 == 1)
      es = symmetric(es);
    Graph g = from_edges(n, es);
    for (int k = 0; k < 2; k++) {
      auto s = static_cast<VertexId>(rng() % n);
      check_all_corruptions(g, es, s,
                            "random seed " + std::to_string(seed) + " trial " +
                                std::to_string(t));
    }
  }
  printf("random corruptions: %d graphs, %ld verdicts\n", trials,
         verdicts - before);
}

// Sets d to the next array in {-1, .., hi}^n, counting up from index 0;
// false after the last.
static bool next_array(Dists& d, Dist hi) {
  for (Dist& x : d) {
    if (x < hi) {
      x++;
      return true;
    }
    x = UNREACHED;
  }
  return false;
}

// Every array in {-1, .., n - 1}^n for every source of g; exactly the truth
// must be accepted.
static long check_every_array(const Graph& g, const std::string& what) {
  long arrays = 0;
  for (VertexId s = 0; s < g.n; s++) {
    Dists truth = vgc::bfs_seq(g, s);
    Dists d(g.n, UNREACHED);
    long truths = 0;
    do {
      arrays++;
      truths += same(d, truth);
      bfs_verdict(g, s, d, truth, what);
    } while (next_array(d, static_cast<Dist>(g.n - 1)));
    if (truths != 1)
      fail("test bug: %s s = %u: the truth came up %ld times", what.c_str(), s,
           truths);
  }
  return arrays;
}

// Sets r to the next array in {0, 1, 2}^n; false after the last.
static bool next_reach(Reaches& r) {
  for (Reach& x : r) {
    if (x < 2) {
      x++;
      return true;
    }
    x = 0;
  }
  return false;
}

static void test_exhaustive() {
  // Every graph without parallel edges on up to 3 vertices.
  long graphs = 0, arrays = 0;
  for (size_t n = 1; n <= 3; n++)
    for (uint32_t mask = 0; mask < (1u << (n * n)); mask++) {
      EdgeList es;
      for (size_t i = 0; i < n * n; i++)
        if (mask >> i & 1)
          es.push_back(
              {static_cast<VertexId>(i / n), static_cast<VertexId>(i % n)});
      arrays += check_every_array(from_edges(n, es),
                                  "graph n = " + std::to_string(n) + " mask " +
                                      std::to_string(mask));
      graphs++;
    }
  // Random multigraphs on 4 and 5 vertices.
  const uint64_t seed = 77;
  std::mt19937_64 rng(seed);
  for (size_t n : {4, 5})
    for (int t = 0, trials = n == 4 ? 120 : 24; t < trials; t++) {
      EdgeList es = random_edges(rng, n, rng() % (2 * n + 2));
      if (t % 2 == 1)
        es = symmetric(es);
      arrays += check_every_array(from_edges(n, es),
                                  "exhaustive seed " + std::to_string(seed) +
                                      " n = " + std::to_string(n) + " trial " +
                                      std::to_string(t));
      graphs++;
    }

  // dist_mismatch and reach_mismatch on every pair of arrays of up to 3
  // entries, the reach entries in {0, 1, 2}.
  for (size_t n = 0; n <= 3; n++)
    for (size_t k = 0; k <= 3; k++) {
      Dists a(n, UNREACHED);
      do {
        Dists b(k, UNREACHED);
        do {
          dist_verdict(a, b, "pairs");
          Reaches r(n, 0);
          do
            reach_verdict(r, b, "pairs");
          while (next_reach(r));
        } while (next_array(b, 2));
      } while (next_array(a, 2));
    }
  printf("exhaustive: %ld graphs, %ld arrays\n", graphs, arrays);
}

// Expects msg to be a failure naming each of subs.
static void expect_names(const std::string& msg,
                         const std::vector<std::string>& subs,
                         const char* what) {
  bool ok = !msg.empty();
  for (const std::string& sub : subs)
    ok = has(msg, sub) && ok;
  if (!ok)
    fail("%s: got \"%s\"", what, msg.c_str());
}

static void test_reach_helpers() {
  Reach r = 0;
  EXPECT(!vgc::reach_load(&r));
  EXPECT(vgc::reach_claim(&r) && r == 1);
  EXPECT(vgc::reach_load(&r));
  EXPECT(!vgc::reach_claim(&r) && r == 1);

  // Task i reads and claims entry i % n, so each entry is claimed by many
  // tasks at once. Exactly one claim per entry may succeed, and none after
  // the task's own reach_load saw the entry set.
  const size_t tasks = size_t(1) << 20;
  for (size_t n : {1, 7, 1024, 65536}) {
    Reaches reach(n, 0);
    auto won = parlay::tabulate(tasks, [&](size_t i) -> uint8_t {
      Reach* e = &reach[i % n];
      bool seen = vgc::reach_load(e);
      return vgc::reach_claim(e) ? (seen ? 2 : 1) : 0;
    });
    size_t wins = parlay::count_if(won, [](uint8_t x) { return x != 0; });
    size_t late = parlay::count(won, uint8_t{2});
    std::vector<size_t> per_entry(n);
    for (size_t i = 0; i < tasks; i++)
      per_entry[i % n] += won[i] != 0;
    bool once = std::all_of(per_entry.begin(), per_entry.end(),
                            [](size_t c) { return c == 1; });
    bool set =
        std::all_of(reach.begin(), reach.end(), [](Reach x) { return x == 1; });
    if (wins != n || late != 0 || !once || !set)
      fail("reach_claim on %zu entries by %zu tasks: %zu claims succeeded, "
           "%zu after the entry was seen set, one per entry %s, all set %s",
           n, tasks, wins, late, once ? "yes" : "no", set ? "yes" : "no");
  }
}

static void test_large_grid() {
  const size_t rows = 1000, cols = 1000, n = rows * cols;
  const auto mid = static_cast<VertexId>(rows / 2 * cols + cols / 3);
  for (bool directed : {false, true}) {
    Graph g = vgc::grid(rows, cols, directed);
    for (VertexId s : {VertexId(0), mid}) {
      Dists truth = vgc::bfs_seq(g, s);
      std::string what = std::string(directed ? "directed " : "") +
                         "grid s = " + std::to_string(s);
      bfs_verdict(g, s, truth, truth, what);
      bfs_verdict(g, s, vgc::bfs_seq_prefetch(g, s), truth, what);
      dist_verdict(truth, truth, what);
      reach_verdict(reach_of(truth), truth, what);
    }
  }

  Graph g = vgc::grid(rows, cols);
  Dists truth = vgc::bfs_seq(g, mid);
  const std::vector<size_t> bad = {800000, 123457, 999999, 654321};
  auto with = [&](Dist x) {
    Dists d = truth;
    for (size_t v : bad)
      d[v] = x;
    return d;
  };
  expect_names(vgc::bfs_error(g, mid, with(-2)), {"dist[123457] = -2"},
               "large below UNREACHED");
  expect_names(vgc::bfs_error(g, mid, with(0)),
               {"dist[123457] = 0", "not the source"}, "large stray zero");
  expect_names(vgc::dist_mismatch(with(7), truth), {"dist[123457] = 7"},
               "large dist_mismatch");
  Reaches r = reach_of(truth);
  for (size_t v : bad)
    r[v] = 0;
  r[999998] = 7;
  expect_names(vgc::reach_mismatch(r, truth), {"reach[123457] = 0"},
               "large reach_mismatch");
  r[100000] = 2;
  expect_names(vgc::reach_mismatch(r, truth),
               {"reach[100000] = 2 is neither 0 nor 1"},
               "large reach_mismatch stray value");
  expect_names(vgc::bfs_error(g, mid, vgc::bfs_seq(g, mid + 1)),
               {"dist[" + std::to_string(mid) + "]"}, "large other source");

  // Random single-entry corruptions anywhere.
  std::mt19937_64 rng(99);
  Dists d = truth;
  for (int k = 0; k < 40; k++) {
    size_t v = rng() % n;
    d[v] = k % 4 == 0 ? UNREACHED : truth[v] + (k % 4 == 1 ? 1 : -1);
    if (d[v] == 0 && v != mid)
      d[v] = 2;
    bfs_verdict(g, mid, d, truth, "large grid single entry",
                static_cast<long>(v));
    d[v] = truth[v];
  }
}

static void test_large_star() {
  // Center c with an edge to and from each leaf; c's out-edges are shuffled
  // and span many edge blocks.
  const size_t n = 1000001;
  const VertexId c = 400000;
  std::vector<VertexId> leaves;
  for (VertexId v = 0; v < n; v++)
    if (v != c)
      leaves.push_back(v);
  std::mt19937_64 rng(7);
  std::shuffle(leaves.begin(), leaves.end(), rng);
  EdgeList es;
  for (VertexId v : leaves)
    es.push_back({v, c});
  for (VertexId v : leaves)
    es.push_back({c, v});
  Graph g = from_edges(n, es);
  // Positions in c's edge list; p is the smallest, the last edge of a block
  // of the edge pass, and p + 1 starts the next block.
  const EdgeId first = g.offsets[c], block = vgc::detail::CHECK_BLOCK;
  const size_t p = (first / block + 1) * block - first - 1;
  const std::vector<size_t> pos = {999000, 250123, p + 1, 600000, p};

  Dists truth = vgc::bfs_seq(g, c);
  bfs_verdict(g, c, truth, truth, "star from center");
  Dists d = truth;
  for (size_t i : pos)
    d[leaves[i]] = UNREACHED;
  std::string leaf = std::to_string(leaves[p]);
  expect_names(vgc::bfs_error(g, c, d),
               {"edge " + std::to_string(first + p) + " (" + std::to_string(c) +
                    " -> " + leaf + ")",
                "dist[" + leaf + "] = UNREACHED"},
               "star unreached leaves");

  VertexId s = leaves[123];
  truth = vgc::bfs_seq(g, s);
  bfs_verdict(g, s, truth, truth, "star from a leaf");
  d = truth;
  for (size_t i : pos)
    d[leaves[i]] = 3;
  expect_names(
      vgc::bfs_error(g, s, d),
      {"edge " + std::to_string(first + p) + " (",
       "dist[" + leaf + "] = 3 > dist[" + std::to_string(c) + "] + 1 = 2"},
      "star far leaves");
}

static void test_large_parents() {
  // 0 -> a for each a in 1..k, a -> t = k + 1: t has k parents, which mark
  // it concurrently.
  const VertexId k = 1000000, t = k + 1;
  EdgeList es;
  for (VertexId a = 1; a <= k; a++)
    es.push_back({0, a});
  for (VertexId a = 1; a <= k; a++)
    es.push_back({a, t});
  Graph g = from_edges(k + 2, es);
  Dists truth = vgc::bfs_seq(g, 0);
  bfs_verdict(g, 0, truth, truth, "fan-in");
  Dists d = truth;
  d[t] = 3;
  expect_names(
      vgc::bfs_error(g, 0, d),
      {"edge " + std::to_string(k) + " (1 -> " + std::to_string(t) + ")"},
      "fan-in too far");
  d[t] = 1;
  expect_names(vgc::bfs_error(g, 0, d),
               {"dist[" + std::to_string(t) + "] = 1, but no in-edge"},
               "fan-in too near");

  // Path 0 -> 2 -> 4 -> ..., odd vertices isolated.
  const size_t n = 1000000;
  EdgeList path;
  for (VertexId v = 0; v + 2 < n; v += 2)
    path.push_back({v, v + 2});
  Graph h = from_edges(n, path);
  truth = vgc::bfs_seq(h, 0);
  bfs_verdict(h, 0, truth, truth, "even path");
  d = truth;
  for (size_t v : {999999, 333333, 777777, 333335})
    d[v] = 5;
  expect_names(vgc::bfs_error(h, 0, d),
               {"dist[333333] = 5, but no in-edge of 333333 comes from a "
                "vertex at distance 4"},
               "isolated reached");
}

int main() {
  // Large graphs first: AddressSanitizer unmaps their big blocks when they
  // leave its quarantine but keeps the memory of the many small blocks that
  // the later tests free, so this order cuts its peak RSS from 0.9 to 0.5 GB.
  const std::pair<const char*, void (*)()> tests[] = {
      {"messages", test_messages},
      {"reach helpers", test_reach_helpers},
      {"large grid", test_large_grid},
      {"large star", test_large_star},
      {"large parents", test_large_parents},
      {"accepts", test_accepts},
      {"small structured", test_small_structured},
      {"random corruptions", test_random_corruptions},
      {"exhaustive", test_exhaustive},
  };
  for (auto [name, test] : tests) {
    test();
    end_test(name);
  }
  printf("%ld verdicts checked\n", verdicts);
  return finish();
}
