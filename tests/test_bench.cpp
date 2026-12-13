// test_bench.cpp
//
// Runs the bench program from this binary's directory on small graphs written
// to the temporary directory, and checks its `key value` output against a
// reference BFS and source rule computed here, and its argument errors. The
// test-only implementations of bench (TEST_IMPLS in apps/bench.cpp) check that
// a wrong answer in any timed run fails the check, for distances and for
// reachability flags, that wrong-length output and bad statistic keys end the
// run, that --tau reaches the implementation (--tau and --depth reaching
// bfs-vgc is checked with bfs-vgc itself, and --heavy-degree and --task-cap
// with bfs-vgc-edges), and that ParlayLib's workers get bench's timer slack.
// The reachability baselines (reach-seq, reach-frontier) are checked with the
// BFS ones, and the real VGC implementations (reach-vgc, bfs-vgc,
// bfs-vgc-edges) likewise, with their statistics. Children run with
// PARLAY_NUM_THREADS=1 unless a case sets it.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/prctl.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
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
using vgc::testing::expect_died;
using vgc::testing::fail;
using vgc::testing::finish;
using vgc::testing::run_child;
using vgc::testing::self_path;
using vgc::testing::Stdout;
using vgc::testing::tmp_path;

using EdgeList = std::vector<std::pair<VertexId, VertexId>>;
using Lines = std::vector<std::pair<std::string, std::string>>;

static const std::string BENCH =
    self_path().substr(0, self_path().rfind('/') + 1) + "bench";
// Every implementation, in the order of --list.
static const char* const IMPLS[] = {"seq",      "seq-prefetch",   "reach-seq",
                                    "frontier", "reach-frontier", "reach-vgc",
                                    "bfs-vgc",  "bfs-vgc-edges"};
// Those that take neither --tau nor --depth.
static const char* const PLAIN_IMPLS[] = {"seq", "seq-prefetch", "reach-seq",
                                          "frontier", "reach-frontier"};
// The names --impl lists in its error messages.
static const std::string IMPL_NAMES =
    "seq, seq-prefetch, reach-seq, frontier, reach-frontier, reach-vgc, "
    "bfs-vgc, bfs-vgc-edges";

// True for an implementation that returns reachability flags.
static bool is_reach(const std::string& impl) {
  return impl.starts_with("reach-");
}

// True for a sequential implementation (bench warns with several workers).
static bool is_sequential(const std::string& impl) {
  return impl == "seq" || impl == "seq-prefetch" || impl == "reach-seq";
}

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
  return g;
}

// What bench should print about a BFS from s, computed sequentially.
struct Expected {
  VertexId source = 0;
  std::vector<Dist> dist;
  size_t reached = 0;
  Dist levels = 0;
  EdgeId edges = 0;
  size_t max_frontier = 0; // most vertices at one distance
};

static VertexId max_degree_vertex(const Graph& g) {
  VertexId best = 0;
  for (VertexId v = 1; v < g.n; v++)
    if (g.degree(v) > g.degree(best))
      best = v;
  return best;
}

static Expected expected(const Graph& g, VertexId s) {
  Expected e;
  e.source = s;
  e.dist.assign(g.n, UNREACHED);
  e.dist[s] = 0;
  std::vector<VertexId> queue = {s};
  for (size_t i = 0; i < queue.size(); i++)
    for (VertexId v : g.neighbors(queue[i]))
      if (e.dist[v] == UNREACHED) {
        e.dist[v] = e.dist[queue[i]] + 1;
        queue.push_back(v);
      }
  e.reached = queue.size();
  e.levels = e.dist[queue.back()] + 1;
  std::vector<size_t> at(static_cast<size_t>(e.levels), 0);
  for (VertexId v : queue) {
    e.edges += g.degree(v);
    e.max_frontier = std::max(e.max_frontier, ++at[e.dist[v]]);
  }
  return e;
}

// The lines of out split at the first space; empty lines are dropped.
static Lines parse(const std::string& out) {
  Lines lines;
  for (size_t i = 0; i < out.size();) {
    size_t j = std::min(out.find('\n', i), out.size());
    std::string line = out.substr(i, j - i);
    size_t sp = line.find(' ');
    if (!line.empty())
      lines.emplace_back(line.substr(0, sp),
                         sp == std::string::npos ? "" : line.substr(sp + 1));
    i = j + 1;
  }
  return lines;
}

static size_t count(const Lines& lines, const std::string& key) {
  return static_cast<size_t>(
      std::count_if(lines.begin(), lines.end(),
                    [&](const auto& kv) { return kv.first == key; }));
}

// The value of the only line with key, or "<missing>" / "<repeated>".
static std::string value(const Lines& lines, const std::string& key) {
  size_t k = count(lines, key);
  if (k != 1)
    return k == 0 ? "<missing>" : "<repeated>";
  return std::find_if(lines.begin(), lines.end(),
                      [&](const auto& kv) { return kv.first == key; })
      ->second;
}

static std::vector<std::string> keys(const Lines& lines) {
  std::vector<std::string> k;
  for (const auto& kv : lines)
    if (k.empty() || k.back() != kv.first)
      k.push_back(kv.first);
  return k;
}

// A time such as "0.001234s".
static bool is_seconds(const std::string& v) {
  char* end = nullptr;
  double t = strtod(v.c_str(), &end);
  return !v.empty() && end == v.c_str() + v.size() - 1 && *end == 's' && t >= 0;
}

// The command line, with the temporary directory shown as $TMP.
static std::string show(const std::vector<std::string>& args) {
  const std::string& tmp = vgc::testing::tmp_dir();
  std::string s = "bench";
  for (const std::string& a : args)
    s += " " + (a.starts_with(tmp) ? "$TMP" + a.substr(tmp.size()) : a);
  return s;
}

// Runs bench with args, expects exit 0 with nothing on stderr, and returns
// its output lines (none if it failed).
static Lines run_ok(const std::vector<std::string>& args) {
  auto c = run_child(BENCH, args);
  if (c.status != 0 || !c.err.empty()) {
    fail("%s: exit %d, stderr: %s", show(args).c_str(), c.status,
         c.err.c_str());
    return {};
  }
  return parse(c.out);
}

static std::string num(uint64_t x) { return std::to_string(x); }

// Every value bench prints about the graph, the source and the result, for
// an implementation that returns distances, or reachability flags (reach),
// which have no levels.
static void expect_output(const Lines& out, const std::string& path,
                          const Graph& g, const Expected& e, bool given,
                          bool reach = false) {
  EXPECT(value(out, "graph") == path);
  EXPECT(value(out, "n") == num(g.n));
  EXPECT(value(out, "m") == num(g.m));
  EXPECT(is_seconds(value(out, "load_time")));
  EXPECT(value(out, "source") == num(e.source));
  EXPECT(value(out, "source_degree") == num(g.degree(e.source)));
  EXPECT(value(out, "source_rule") == (given ? "given" : "max-degree"));
  EXPECT(value(out, "timer_slack_ns") == "1");
  EXPECT(value(out, "threads") == "1");
  EXPECT(value(out, "reached") == num(e.reached));
  if (reach)
    EXPECT(count(out, "levels") == 0);
  else
    EXPECT(value(out, "levels") == num(static_cast<uint64_t>(e.levels)));
  EXPECT(value(out, "edges_traversed") == num(e.edges));
  EXPECT(value(out, "check") == "ok");
  EXPECT(is_seconds(value(out, "check_time")));
}

struct Case {
  std::string name;
  Graph g;
  std::vector<VertexId> sources; // given with -s, besides the default rule
};

static std::vector<Case> cases() {
  std::vector<Case> cs;
  cs.push_back({"chain", vgc::chain(50), {0, 49, 17}});
  cs.push_back({"grid", vgc::grid(7, 9), {0, 62}});
  cs.push_back({"grid_directed", vgc::grid(4, 5, true), {15, 19}});
  // 0 - 1 - 2 - 3, a star with center 7 and leaves 4, 5, 6, 8, and the
  // isolated vertex 9.
  EdgeList es;
  for (auto [u, v] :
       EdgeList{{0, 1}, {1, 2}, {2, 3}, {7, 4}, {7, 5}, {7, 6}, {7, 8}}) {
    es.push_back({u, v});
    es.push_back({v, u});
  }
  cs.push_back({"components", from_edges(10, es), {0, 9, 4}});
  // Directed: 3 -> 0 -> 1 -> 2 and 3 -> 4; 3 has the highest out-degree but
  // nothing reaches it.
  cs.push_back(
      {"directed", from_edges(5, {{0, 1}, {1, 2}, {3, 0}, {3, 4}}), {0, 2}});
  return cs;
}

static void test_outputs(const std::vector<Case>& cs) {
  for (const Case& c : cs) {
    std::string path = tmp_path(c.name + ".bin");
    std::vector<std::pair<VertexId, bool>> runs = {
        {max_degree_vertex(c.g), false}};
    for (VertexId s : c.sources)
      runs.push_back({s, true});
    for (auto [s, given] : runs) {
      Expected e = expected(c.g, s);
      for (const char* impl : PLAIN_IMPLS) {
        std::vector<std::string> args = {"-i", path, "--impl", impl};
        if (given)
          args.insert(args.end(), {"-s", std::to_string(s)});
        Lines out = run_ok(args);
        if (out.empty())
          continue;
        bool reach = is_reach(impl);
        printf("  %-14s %-15s source %-3s %-10s reached %s levels %s\n",
               c.name.c_str(), impl, value(out, "source").c_str(),
               value(out, "source_rule").c_str(), value(out, "reached").c_str(),
               reach ? "-" : value(out, "levels").c_str());
        expect_output(out, path, c.g, e, given, reach);
        EXPECT(value(out, "impl") == impl);
        EXPECT(count(out, "tau") == 0 && count(out, "depth") == 0 &&
               count(out, "heavy_degree") == 0 && count(out, "task_cap") == 0);
        // reach-frontier reports the statistics of frontier: one round per
        // BFS level.
        if (std::string(impl) == "frontier" ||
            std::string(impl) == "reach-frontier") {
          EXPECT(value(out, "rounds") == num(static_cast<uint64_t>(e.levels)));
          EXPECT(value(out, "max_frontier") == num(e.max_frontier));
          EXPECT(value(out, "edges_examined") == num(e.edges));
        } else {
          EXPECT(count(out, "rounds") == 0);
        }
      }
    }
  }
}

// bfs-vgc (bfs_vgc): checked answers from every source with the defaults,
// --tau and --depth reach it, and with --tau 1 every round is one BFS level,
// so its statistics are those of frontier.
static void test_vgc(const std::vector<Case>& cs) {
  for (const Case& c : cs) {
    std::string path = tmp_path(c.name + ".bin");
    for (VertexId s : c.sources) {
      Expected e = expected(c.g, s);
      std::string src = std::to_string(s);
      Lines out = run_ok({"-i", path, "--impl", "bfs-vgc", "-s", src});
      if (out.empty())
        continue;
      expect_output(out, path, c.g, e, true);
      EXPECT(value(out, "tau") == "512" && value(out, "depth") == "32");
      EXPECT(value(out, "rounds") != "" && value(out, "decreases") != "");
      out = run_ok({"-i", path, "--impl", "bfs-vgc", "-s", src, "--tau", "1",
                    "--depth", "2147483647", "--repeat", "2"});
      if (out.empty())
        continue;
      expect_output(out, path, c.g, e, true);
      EXPECT(value(out, "tau") == "1" && value(out, "depth") == "2147483647");
      EXPECT(value(out, "rounds") == num(static_cast<uint64_t>(e.levels)));
      EXPECT(value(out, "max_frontier") == num(e.max_frontier));
      EXPECT(value(out, "edges_examined") == num(e.edges));
      EXPECT(value(out, "expansions") == num(e.reached));
      EXPECT(value(out, "decreases") == "0" && value(out, "capped") == "0" &&
             value(out, "stale") == "0");
    }
  }

  // The keys, in order: tau and depth after impl, the statistics between
  // the timing and the result lines.
  const std::vector<std::string> want = {"graph",
                                         "n",
                                         "m",
                                         "load_time",
                                         "source",
                                         "source_degree",
                                         "source_rule",
                                         "impl",
                                         "tau",
                                         "depth",
                                         "timer_slack_ns",
                                         "threads",
                                         "warmup",
                                         "repeat",
                                         "time",
                                         "average",
                                         "minimum",
                                         "maximum",
                                         "std",
                                         "rounds",
                                         "max_frontier",
                                         "edges_examined",
                                         "expansions",
                                         "decreases",
                                         "capped",
                                         "deferred",
                                         "stale",
                                         "reached",
                                         "levels",
                                         "edges_traversed",
                                         "check",
                                         "check_time"};
  std::string grid = tmp_path("grid.bin");
  setenv("PARLAY_NUM_THREADS", "2", 1);
  Lines out = run_ok({"-i", grid, "--impl", "bfs-vgc", "--tau", "3", "--depth",
                      "2", "--repeat", "3"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  EXPECT(keys(out) == want);
  EXPECT(value(out, "tau") == "3" && value(out, "depth") == "2");
  EXPECT(value(out, "threads") == "2" && count(out, "warning") == 0);
  EXPECT(value(out, "check") == "ok");
}

// bfs-vgc-edges (bfs_vgc_edges) likewise: its own default tau (2048 edges),
// --heavy-degree reaches it, and --tau 1 gives the statistics of frontier,
// with every lower heavy threshold too (heavy_expansions is then the number
// of reached vertices of out-degree above it).
static void test_vgc_edges(const std::vector<Case>& cs) {
  for (const Case& c : cs) {
    std::string path = tmp_path(c.name + ".bin");
    for (VertexId s : c.sources) {
      Expected e = expected(c.g, s);
      std::string src = std::to_string(s);
      Lines out = run_ok({"-i", path, "--impl", "bfs-vgc-edges", "-s", src});
      if (out.empty())
        continue;
      expect_output(out, path, c.g, e, true);
      EXPECT(value(out, "tau") == "2048" && value(out, "depth") == "32" &&
             value(out, "heavy_degree") == "1024");
      EXPECT(count(out, "task_cap") == 0); // no cap by default
      EXPECT(value(out, "heavy_expansions") == "0");
      // --task-cap 0 at the default tau: only forced pops, one BFS level per
      // round, frontier's statistics, so the cap reaches the search.
      out = run_ok({"-i", path, "--impl", "bfs-vgc-edges", "-s", src,
                    "--task-cap", "0", "--repeat", "2"});
      if (!out.empty()) {
        expect_output(out, path, c.g, e, true);
        EXPECT(value(out, "tau") == "2048" && value(out, "task_cap") == "0");
        EXPECT(value(out, "rounds") == num(static_cast<uint64_t>(e.levels)));
        EXPECT(value(out, "max_frontier") == num(e.max_frontier));
        EXPECT(value(out, "edges_examined") == num(e.edges));
        EXPECT(value(out, "expansions") == num(e.reached));
        EXPECT(value(out, "decreases") == "0" && value(out, "stale") == "0");
      }
      for (const char* heavy : {"0", "1", "1024"}) {
        out = run_ok({"-i", path, "--impl", "bfs-vgc-edges", "-s", src, "--tau",
                      "1", "--heavy-degree", heavy, "--repeat", "2"});
        if (out.empty())
          continue;
        expect_output(out, path, c.g, e, true);
        uint64_t h = std::stoull(heavy), above = 0;
        for (VertexId v = 0; v < c.g.n; v++)
          above += e.dist[v] != UNREACHED && c.g.degree(v) > h;
        EXPECT(value(out, "tau") == "1" && value(out, "heavy_degree") == heavy);
        EXPECT(value(out, "rounds") == num(static_cast<uint64_t>(e.levels)));
        EXPECT(value(out, "max_frontier") == num(e.max_frontier));
        EXPECT(value(out, "edges_examined") == num(e.edges));
        EXPECT(value(out, "expansions") == num(e.reached));
        EXPECT(value(out, "heavy_expansions") == num(above));
        EXPECT(value(out, "decreases") == "0" && value(out, "capped") == "0" &&
               value(out, "stale") == "0");
      }
    }
  }

  // The keys, in order: heavy_degree after depth, task_cap after it when
  // given, and three statistics more than bfs-vgc.
  const std::vector<std::string> want = {"graph",
                                         "n",
                                         "m",
                                         "load_time",
                                         "source",
                                         "source_degree",
                                         "source_rule",
                                         "impl",
                                         "tau",
                                         "depth",
                                         "heavy_degree",
                                         "task_cap",
                                         "timer_slack_ns",
                                         "threads",
                                         "warmup",
                                         "repeat",
                                         "time",
                                         "average",
                                         "minimum",
                                         "maximum",
                                         "std",
                                         "rounds",
                                         "max_frontier",
                                         "edges_examined",
                                         "expansions",
                                         "decreases",
                                         "capped",
                                         "deferred",
                                         "stale",
                                         "heavy_expansions",
                                         "max_search_edges",
                                         "max_search_seeds",
                                         "reached",
                                         "levels",
                                         "edges_traversed",
                                         "check",
                                         "check_time"};
  std::string grid = tmp_path("grid.bin");
  setenv("PARLAY_NUM_THREADS", "2", 1);
  Lines out = run_ok({"-i", grid, "--impl", "bfs-vgc-edges", "--tau", "3",
                      "--depth", "2", "--heavy-degree", "2", "--task-cap",
                      "100", "--repeat", "3"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  EXPECT(keys(out) == want);
  EXPECT(value(out, "tau") == "3" && value(out, "depth") == "2" &&
         value(out, "heavy_degree") == "2" && value(out, "task_cap") == "100");
  EXPECT(value(out, "threads") == "2" && count(out, "warning") == 0);
  EXPECT(value(out, "check") == "ok");
  // The grid's inner vertices have out-degree 4 > 2.
  EXPECT(value(out, "heavy_expansions") != "0");
}

// The default rule on graphs whose answer is known: ties go to the smallest
// id, and the source need not reach every vertex.
static void test_default_source(const std::vector<Case>& cs) {
  const std::pair<const char*, const char*> want[] = {
      {"chain", "1"},         // 0 and 49 have degree 1, the rest 2
      {"grid", "10"},         // (1, 1) is the first vertex of degree 4
      {"grid_directed", "0"}, // degree 2 everywhere but the last row/column
      {"components", "7"},    // the star's center
      {"directed", "3"}};
  for (const Case& c : cs)
    for (auto [name, source] : want)
      if (c.name == name) {
        Lines out = run_ok({"-i", tmp_path(c.name + ".bin"), "--impl", "seq"});
        EXPECT(value(out, "source") == source);
        EXPECT(std::to_string(max_degree_vertex(c.g)) == source);
      }
}

// The keys bench prints, in order, and the timing lines of run().
static void test_format() {
  std::string path = tmp_path("chain.bin");
  Lines out = run_ok({"-i", path, "--impl", "seq"});
  const std::vector<std::string> want = {"graph",
                                         "n",
                                         "m",
                                         "load_time",
                                         "source",
                                         "source_degree",
                                         "source_rule",
                                         "impl",
                                         "timer_slack_ns",
                                         "threads",
                                         "warmup",
                                         "repeat",
                                         "time",
                                         "average",
                                         "minimum",
                                         "maximum",
                                         "std",
                                         "reached",
                                         "levels",
                                         "edges_traversed",
                                         "check",
                                         "check_time"};
  EXPECT(keys(out) == want);

  // frontier's statistics come between the timing and the result lines.
  std::vector<std::string> want_frontier = want;
  want_frontier.insert(
      std::find(want_frontier.begin(), want_frontier.end(), "reached"),
      {"rounds", "max_frontier", "edges_examined"});
  out = run_ok({"-i", path, "--impl", "frontier"});
  EXPECT(keys(out) == want_frontier);
  // The reachability baselines print the same keys but levels.
  auto without_levels = [](std::vector<std::string> k) {
    k.erase(std::find(k.begin(), k.end(), "levels"));
    return k;
  };
  out = run_ok({"-i", path, "--impl", "reach-seq"});
  EXPECT(keys(out) == without_levels(want));
  out = run_ok({"-i", path, "--impl", "reach-frontier"});
  EXPECT(keys(out) == without_levels(want_frontier));

  out = run_ok({"--repeat", "3", "-i", path, "--impl", "seq-prefetch"});
  EXPECT(count(out, "time") == 3);
  EXPECT(value(out, "repeat") == "3");
  EXPECT(count(out, "warmup_run") == 0);
  out = run_ok(
      {"-i", path, "--impl", "seq", "--warmup", "0.05", "--repeat", "2"});
  EXPECT(count(out, "time") == 2);
  EXPECT(count(out, "warmup_run") >= 1);

  out = run_ok({"-i", path, "--impl", "seq", "--no-check"});
  EXPECT(value(out, "check") == "skipped");
  EXPECT(count(out, "check_time") == 0);
  EXPECT(value(out, "reached") == "50");

  // Several workers: a sequential implementation gets a warning, a parallel
  // one does not; with one worker, neither does.
  for (const char* impl : IMPLS) {
    setenv("PARLAY_NUM_THREADS", "2", 1);
    Lines par = run_ok({"-i", path, "--impl", impl, "-s", "0"});
    setenv("PARLAY_NUM_THREADS", "1", 1);
    Lines one = run_ok({"-i", path, "--impl", impl, "-s", "0"});
    EXPECT(value(par, "threads") == "2" && value(par, "check") == "ok");
    if (is_sequential(impl))
      EXPECT(value(par, "warning").find("PARLAY_NUM_THREADS=1") !=
             std::string::npos);
    else
      EXPECT(count(par, "warning") == 0);
    EXPECT(value(one, "threads") == "1" && count(one, "warning") == 0);
  }
  setenv("PARLAY_NUM_THREADS", "2", 1);
  Lines par =
      run_ok({"-i", path, "--impl", "frontier", "-s", "0", "--repeat", "3"});
  Lines rpar = run_ok(
      {"-i", path, "--impl", "reach-frontier", "-s", "0", "--repeat", "3"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  EXPECT(value(par, "check") == "ok" && value(par, "rounds") == "50");
  EXPECT(value(rpar, "check") == "ok" && value(rpar, "rounds") == "50");
  EXPECT(value(rpar, "reached") == "50");
}

static void test_list() {
  auto c = run_child(BENCH, {"--list"});
  EXPECT(c.status == 0 && c.err.empty());
  Lines out = parse(c.out);
  std::vector<std::string> names(std::begin(IMPLS), std::end(IMPLS));
  EXPECT(keys(out) == names);
  EXPECT(c.out.find("test-") == std::string::npos);
}

// --version prints the commit bench was built from: 40 hex digits, with
// -dirty if tracked files had changes then, or unknown without git.
static void test_version() {
  auto c = run_child(BENCH, {"--version"});
  EXPECT(c.status == 0 && c.err.empty());
  Lines out = parse(c.out);
  EXPECT(out.size() == 1 && out[0].first == "build_rev");
  std::string rev = out.empty() ? "" : out[0].second;
  if (rev.ends_with("-dirty"))
    rev.resize(rev.size() - 6);
  bool hex = rev.size() == 40 &&
             rev.find_first_not_of("0123456789abcdef") == std::string::npos;
  EXPECT(hex || rev == "unknown");
  printf("  bench --version: %s\n", c.out.substr(0, c.out.find('\n')).c_str());
}

// Expects bench args to exit 1 with an "ERROR: " message containing want.
// Argument errors come before any output; a failing check after.
static void expect_fail(const std::vector<std::string>& args,
                        const std::string& want,
                        Stdout rule = Stdout::MustBeEmpty) {
  expect_died(run_child(BENCH, args), show(args), 52, want, rule);
}

static void test_errors() {
  std::string chain = tmp_path("chain.bin");
  std::string missing = tmp_path("missing.bin");
  std::string empty = tmp_path("empty.bin");
  std::string corrupt = tmp_path("corrupt.bin");
  vgc::write_bin(vgc::chain(0), empty);
  vgc::write_bin(vgc::chain(10), corrupt);
  if (truncate(corrupt.c_str(), 40) != 0)
    fail("cannot truncate %s", corrupt.c_str());

  const std::string usage = "\nusage: bench -i <graph.bin> --impl <name>";
  expect_fail({}, "missing -i" + usage);
  expect_fail({"--impl", "seq"}, "missing -i" + usage);
  expect_fail({"-i", chain},
              "missing --impl (one of: " + IMPL_NAMES + ")" + usage);
  expect_fail({"-i", chain, "--impl", "bfs"},
              "unknown --impl 'bfs'; valid names: " + IMPL_NAMES + usage);
  expect_fail({"-i", chain, "--impl", "seq", "--threads", "4"},
              "unknown option '--threads'" + usage);
  expect_fail({"-i", chain, "-impl", "seq"}, "unknown option '-impl'" + usage);
  expect_fail({"--i", chain, "--impl", "seq"}, "unknown option '--i'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-no-check"},
              "unknown option '-no-check'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-repeat", "2"},
              "unknown option '-repeat'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-os-timer-slack"},
              "unknown option '-os-timer-slack'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "--os-timer-slack", "1"},
              "unexpected argument '1'" + usage);
  // --tau only for an implementation that takes it, and at least 1.
  for (const char* impl : PLAIN_IMPLS)
    expect_fail({"-i", chain, "--impl", impl, "--tau", "512"},
                "--impl " + std::string(impl) + " does not take --tau" + usage);
  // --depth likewise, from 1 to the largest Dist.
  for (const char* impl : PLAIN_IMPLS)
    expect_fail({"-i", chain, "--impl", impl, "--depth", "32"},
                "--impl " + std::string(impl) + " does not take --depth" +
                    usage);
  expect_fail({"-i", chain, "--impl", "test-reach", "--depth", "32"},
              "--impl test-reach does not take --depth" + usage);
  expect_fail({"-i", chain, "--impl", "reach-vgc", "--depth", "5"},
              "--impl reach-vgc does not take --depth" + usage);
  // --heavy-degree only for bfs-vgc-edges, from 0 up.
  for (const char* impl : IMPLS)
    if (std::string(impl) != "bfs-vgc-edges")
      expect_fail({"-i", chain, "--impl", impl, "--heavy-degree", "8"},
                  "--impl " + std::string(impl) +
                      " does not take --heavy-degree" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--heavy-degree", "-1"},
              "--heavy-degree: invalid value '-1'" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--heavy-degree"},
              "missing value for --heavy-degree" + usage);
  // --task-cap likewise only for bfs-vgc-edges, from 0 up.
  for (const char* impl : IMPLS)
    if (std::string(impl) != "bfs-vgc-edges")
      expect_fail({"-i", chain, "--impl", impl, "--task-cap", "1000"},
                  "--impl " + std::string(impl) + " does not take --task-cap" +
                      usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--task-cap", "-1"},
              "--task-cap: invalid value '-1'" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--task-cap"},
              "missing value for --task-cap" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--tau", "0"},
              "--tau must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc-edges", "--depth", "0"},
              "--depth must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc", "--depth", "0"},
              "--depth must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc", "--depth", "-1"},
              "--depth must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc", "--depth", "2147483648"},
              "--depth: invalid value '2147483648'" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc", "--depth"},
              "missing value for --depth" + usage);
  expect_fail({"-i", chain, "--impl", "bfs-vgc", "--tau", "0"},
              "--tau must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "test-reach", "--tau", "0"},
              "--tau must be at least 1" + usage);
  expect_fail({"-i", chain, "--impl", "test-reach", "--tau", "-1"},
              "--tau: invalid value '-1'" + usage);
  expect_fail({"-i", chain, "--impl", "test-reach", "--tau", "8x"},
              "--tau: invalid value '8x'" + usage);
  expect_fail({"-i", chain, "--impl", "test-reach", "--tau"},
              "missing value for --tau" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "extra"},
              "unexpected argument 'extra'" + usage);
  expect_fail({"-i", chain, "--impl"}, "missing value for --impl" + usage);
  expect_fail({"-i", "--impl", "seq"}, "missing value for -i" + usage);
  expect_fail({"--list", "-i", chain}, "--list takes no other options" + usage);
  expect_fail({"--version", "-i", chain},
              "--version takes no other options" + usage);
  expect_fail({"--version", "1"}, "unexpected argument '1'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-s", "50"},
              "-s 50 is not a vertex: n = 50" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-s", "-1"},
              "-s: invalid value '-1'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-s", "4294967296"},
              "-s: invalid value '4294967296'" + usage);
  // Errors in the file name its path and need no usage text.
  expect_fail({"-i", missing, "--impl", "seq"},
              "cannot open " + missing + ": No such file or directory");
  expect_fail({"-i", corrupt, "--impl", "seq"},
              corrupt + ": file size is 40 bytes");
  expect_fail({"-i", empty, "--impl", "seq"},
              empty + ": the graph has no vertices");
  // run() checks its own options once the graph is loaded.
  expect_fail({"-i", chain, "--impl", "seq", "--repeat", "0"},
              "--repeat must be at least 1" + usage, Stdout::Allowed);
}

// A wrong answer must fail the check: exit 1 with the checker's message.
// What test-wrong-answer returns for a BFS from s: the right distances with 1
// added to that of the largest reached vertex, which is stored in v.
static parlay::sequence<Dist> wrong_dist(const Expected& e, size_t& v) {
  auto wrong = parlay::sequence<Dist>(e.dist.begin(), e.dist.end());
  v = wrong.size() - 1;
  while (wrong[v] == UNREACHED)
    v--;
  wrong[v]++;
  return wrong;
}

// Expects bench args to fail the check of timed run k with message msg.
static void expect_check_failed(const std::vector<std::string>& args, int k,
                                const std::string& msg) {
  auto child = run_child(BENCH, args);
  expect_died(child, show(args), 52,
              "ERROR: check failed: timed run " + std::to_string(k) + ": " +
                  msg,
              Stdout::Allowed);
  Lines out = parse(child.out);
  EXPECT(value(out, "check") == "failed");
  EXPECT(count(out, "time") == static_cast<size_t>(k));
  EXPECT(count(out, "check_time") == 0 && count(out, "average") == 0);
}

// A wrong answer must fail the check: exit 1 with the checker's message.
static void test_wrong_answer(const std::vector<Case>& cs) {
  for (const Case& c : cs) {
    if (c.name != "chain" && c.name != "components")
      continue;
    std::string path = tmp_path(c.name + ".bin");
    for (VertexId s :
         {max_degree_vertex(c.g), c.sources.back(), c.sources[1]}) {
      size_t v = 0;
      parlay::sequence<Dist> wrong = wrong_dist(expected(c.g, s), v);
      std::string msg = vgc::bfs_error(c.g, s, wrong);
      EXPECT(!msg.empty());
      expect_check_failed({"-i", path, "--impl", "test-wrong-answer", "-s",
                           std::to_string(s), "--repeat", "3"},
                          1, msg);
    }
  }

  // Unchecked, it runs to the end and prints its two statistics, in order,
  // between the timing and the result lines.
  std::string chain = tmp_path("chain.bin");
  Lines out = run_ok({"-i", chain, "--impl", "test-wrong-answer", "--no-check",
                      "--repeat", "2"});
  EXPECT(value(out, "check") == "skipped");
  EXPECT(value(out, "wrong_vertex") == "49");
  EXPECT(value(out, "test_zero") == "0");
  std::vector<std::string> k = keys(out);
  auto at = std::find(k.begin(), k.end(), "std");
  EXPECT(k.end() - at > 3 && at[1] == "wrong_vertex" && at[2] == "test_zero" &&
         at[3] == "reached");
}

// Every timed run is checked, not only the last: an implementation that is
// wrong on one call fails at that call.
static void test_wrong_once(const std::vector<Case>& cs) {
  const Case& c = cs[0]; // chain: default source 1
  std::string path = tmp_path(c.name + ".bin");
  Expected e = expected(c.g, 1);
  size_t v = 0;
  parlay::sequence<Dist> wrong = wrong_dist(e, v);
  auto right = parlay::sequence<Dist>(e.dist.begin(), e.dist.end());
  const std::string first = vgc::bfs_error(c.g, 1, wrong);
  const std::string later = "differs from timed run 1, which passed: " +
                            vgc::dist_mismatch(wrong, right);
  for (int call = 1; call <= 3; call++) {
    std::string impl = "test-wrong-call-" + std::to_string(call);
    expect_check_failed({"-i", path, "--impl", impl, "--repeat", "3"}, call,
                        call == 1 ? first : later);
  }
  // A wrong call that is not timed is not seen.
  Lines out = run_ok({"-i", path, "--impl", "test-wrong-call-2"});
  EXPECT(value(out, "check") == "ok");
  out = run_ok({"-i", path, "--impl", "test-wrong-call-2", "--repeat", "3",
                "--no-check"});
  EXPECT(value(out, "check") == "skipped" && count(out, "time") == 3);
}

// Statistics are cleared before every call: one set by an earlier call (timed
// or warm-up) is not printed as the last run's.
static void test_stats_reset() {
  std::string chain = tmp_path("chain.bin");
  Lines out = run_ok({"-i", chain, "--impl", "test-stat-first-call"});
  EXPECT(value(out, "first_call") == "1");
  out =
      run_ok({"-i", chain, "--impl", "test-stat-first-call", "--repeat", "2"});
  EXPECT(count(out, "first_call") == 0);
  out = run_ok(
      {"-i", chain, "--impl", "test-stat-first-call", "--warmup", "0.01"});
  EXPECT(count(out, "warmup_run") >= 1 && count(out, "first_call") == 0);
}

// Bugs in an implementation's output or statistics end the run, also with
// --no-check, and never print a check line.
static void test_broken_impls() {
  std::string chain = tmp_path("chain.bin");
  const std::pair<const char*, const char*> shorts[] = {
      {"test-short-output", "49 distances"},
      {"test-reach-short", "49 reachability flags"}};
  for (auto [impl, what] : shorts)
    for (bool no_check : {false, true}) {
      std::vector<std::string> args = {"-i", chain, "--impl", impl};
      if (no_check)
        args.push_back("--no-check");
      auto child = run_child(BENCH, args);
      expect_died(child, show(args), 52,
                  std::string(impl) + " returned " + what + ", expected n = 50",
                  Stdout::Allowed);
      EXPECT(count(parse(child.out), "check") == 0);
    }
  const std::pair<const char*, const char*> stats[] = {
      {"test-stat-bench-key", "statistic 'time', a key that bench prints"},
      {"test-stat-twice", "statistic 'test_zero', more than once"},
      {"test-stat-bad-key", "statistic 'a b', which is not a lower_case word"}};
  for (auto [impl, want] : stats) {
    std::vector<std::string> args = {"-i", chain, "--impl", impl};
    auto child = run_child(BENCH, args);
    expect_died(child, show(args), 52,
                std::string("programming error: implementation ") + impl +
                    " reports a " + want,
                Stdout::Allowed);
    EXPECT(count(parse(child.out), "check") == 0);
  }
}

// Reachability output (test-reach*: bfs_seq's flags, optionally wrong): every
// timed run is checked against bfs_seq, the result lines have no levels, and
// --tau reaches the implementation.
static void test_reach(const std::vector<Case>& cs) {
  for (const Case& c : cs) {
    std::string path = tmp_path(c.name + ".bin");
    for (VertexId s : {max_degree_vertex(c.g), c.sources[0]}) {
      Expected e = expected(c.g, s);
      Lines out = run_ok({"-i", path, "--impl", "test-reach", "-s",
                          std::to_string(s), "--repeat", "2"});
      if (out.empty())
        continue;
      expect_output(out, path, c.g, e, true, true);
      EXPECT(value(out, "tau") == "512" && value(out, "test_tau") == "512");

      // The flags with reach[n - 1] flipped.
      parlay::sequence<Dist> dist(e.dist.begin(), e.dist.end());
      auto wrong = parlay::map(dist, [](Dist d) { return Reach{d >= 0}; });
      wrong[c.g.n - 1] ^= 1;
      std::string msg = vgc::reach_mismatch(wrong, dist);
      EXPECT(!msg.empty());
      expect_check_failed({"-i", path, "--impl", "test-reach-wrong", "-s",
                           std::to_string(s), "--repeat", "3"},
                          1, msg);
      for (int call : {2, 3})
        expect_check_failed({"-i", path, "--impl",
                             "test-reach-wrong-call-" + std::to_string(call),
                             "-s", std::to_string(s), "--repeat", "3"},
                            call, msg);
    }
  }

  std::string chain = tmp_path("chain.bin");
  const std::vector<std::string> want = {
      "graph",          "n",         "m",
      "load_time",      "source",    "source_degree",
      "source_rule",    "impl",      "tau",
      "timer_slack_ns", "threads",   "warmup",
      "repeat",         "time",      "average",
      "minimum",        "maximum",   "std",
      "test_tau",       "reached",   "edges_traversed",
      "check",          "check_time"};
  Lines out = run_ok({"-i", chain, "--impl", "test-reach", "--tau", "7"});
  EXPECT(keys(out) == want);
  EXPECT(value(out, "tau") == "7" && value(out, "test_tau") == "7");
  // Unchecked, a wrong answer is not seen; the result lines count its flags.
  out = run_ok({"-i", chain, "--impl", "test-reach-wrong", "-s", "0",
                "--no-check", "--tau", "18446744073709551615"});
  EXPECT(value(out, "check") == "skipped");
  EXPECT(value(out, "tau") == "18446744073709551615");
  EXPECT(value(out, "reached") == "49" &&
         value(out, "edges_traversed") == "97");
}

// reach-vgc, the real reachability implementation, on every graph from the
// default and the given sources with several values of --tau: the common
// output lines, then its statistics. edges_examined is the same for every
// tau; with --tau 1 the frontiers are the BFS levels. Also its key order, and
// a run with several workers.
static void test_reach_vgc(const std::vector<Case>& cs) {
  const char* const taus[] = {nullptr, "1", "7", "18446744073709551615"};
  for (const Case& c : cs) {
    std::string path = tmp_path(c.name + ".bin");
    std::vector<std::pair<VertexId, bool>> runs = {
        {max_degree_vertex(c.g), false}};
    for (VertexId s : c.sources)
      runs.push_back({s, true});
    for (auto [s, given] : runs) {
      Expected e = expected(c.g, s);
      for (const char* tau : taus) {
        std::vector<std::string> args = {"-i",        path,       "--impl",
                                         "reach-vgc", "--repeat", "2"};
        if (given)
          args.insert(args.end(), {"-s", std::to_string(s)});
        if (tau != nullptr)
          args.insert(args.end(), {"--tau", tau});
        Lines out = run_ok(args);
        if (out.empty())
          continue;
        expect_output(out, path, c.g, e, given, true);
        EXPECT(value(out, "impl") == "reach-vgc");
        EXPECT(value(out, "tau") == (tau == nullptr ? "512" : tau));
        EXPECT(value(out, "edges_examined") == num(e.edges));
        uint64_t rounds = std::stoull(value(out, "rounds"));
        EXPECT(rounds >= 1 && rounds <= static_cast<uint64_t>(e.levels));
        if (tau != nullptr && std::string(tau) == "1") {
          EXPECT(value(out, "rounds") == num(static_cast<uint64_t>(e.levels)));
          EXPECT(value(out, "max_frontier") == num(e.max_frontier));
          EXPECT(value(out, "frontier_total") == num(e.reached));
        }
      }
    }
  }

  std::string chain = tmp_path("chain.bin");
  const std::vector<std::string> want = {"graph",
                                         "n",
                                         "m",
                                         "load_time",
                                         "source",
                                         "source_degree",
                                         "source_rule",
                                         "impl",
                                         "tau",
                                         "timer_slack_ns",
                                         "threads",
                                         "warmup",
                                         "repeat",
                                         "time",
                                         "average",
                                         "minimum",
                                         "maximum",
                                         "std",
                                         "rounds",
                                         "max_frontier",
                                         "frontier_total",
                                         "edges_examined",
                                         "budget_stops",
                                         "max_search_edges",
                                         "reached",
                                         "edges_traversed",
                                         "check",
                                         "check_time"};
  // From vertex 0 of the 50-vertex chain, each search walks tau hops.
  Lines out =
      run_ok({"-i", chain, "--impl", "reach-vgc", "-s", "0", "--tau", "7"});
  EXPECT(keys(out) == want);
  EXPECT(value(out, "rounds") == "8" && value(out, "max_frontier") == "1");

  setenv("PARLAY_NUM_THREADS", "2", 1);
  Lines par = run_ok({"-i", tmp_path("grid.bin"), "--impl", "reach-vgc",
                      "--tau", "2", "--repeat", "3"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  EXPECT(value(par, "threads") == "2" && count(par, "warning") == 0);
  EXPECT(value(par, "check") == "ok" && value(par, "reached") == "63");
}

// bench sets a timer slack of 1 ns before ParlayLib starts its workers, so
// that they have it too; --os-timer-slack keeps the one bench inherits from
// this process. test-worker-slack reports the slack seen in the workers. This
// process first sets its own slack to a value that is neither 1 nor a common
// default, so that bench inherits a slack it must change.
static void test_timer_slack() {
  std::string chain = tmp_path("chain.bin");
  const unsigned long inherited_ns = 77777;
  if (prctl(PR_SET_TIMERSLACK, inherited_ns, 0UL, 0UL, 0UL) != 0 ||
      prctl(PR_GET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL) != 77777) {
    fail("cannot set the timer slack of the test process to 77777 ns");
    return;
  }
  const std::string inherited = "77777";
  setenv("PARLAY_NUM_THREADS", "4", 1);
  Lines set = run_ok({"-i", chain, "--impl", "test-worker-slack"});
  Lines os =
      run_ok({"-i", chain, "--impl", "test-worker-slack", "--os-timer-slack"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  printf(
      "  timer slack: set %s, workers %s..%s; --os-timer-slack %s, "
      "workers %s..%s (%s of 4 workers seen)\n",
      value(set, "timer_slack_ns").c_str(),
      value(set, "test_slack_min").c_str(),
      value(set, "test_slack_max").c_str(), value(os, "timer_slack_ns").c_str(),
      value(os, "test_slack_min").c_str(), value(os, "test_slack_max").c_str(),
      value(os, "test_workers").c_str());
  EXPECT(value(set, "timer_slack_ns") == "1");
  EXPECT(value(set, "test_slack_min") == "1");
  EXPECT(value(set, "test_slack_max") == "1");
  EXPECT(value(os, "timer_slack_ns") == inherited);
  EXPECT(value(os, "test_slack_min") == inherited);
  EXPECT(value(os, "test_slack_max") == inherited);
  // At least one worker besides the main thread ran a task, else the check
  // says nothing about the threads ParlayLib created.
  for (const Lines* out : {&set, &os}) {
    EXPECT(value(*out, "threads") == "4");
    EXPECT(std::atoi(value(*out, "test_workers").c_str()) >= 2);
    EXPECT(value(*out, "check") == "ok");
  }
}

// PARLAY_NUM_THREADS must be a positive integer; ParlayLib itself would hang
// on 0 and throw on a non-number.
static void test_num_threads() {
  std::string chain = tmp_path("chain.bin");
  for (const char* bad :
       {"0", "abc", "", "-1", "+2", "4x", " 4", "2147483648"}) {
    setenv("PARLAY_NUM_THREADS", bad, 1);
    std::vector<std::string> args = {"-i", chain, "--impl", "seq"};
    auto child = run_child(BENCH, args);
    expect_died(child, "PARLAY_NUM_THREADS='" + std::string(bad) + "'", 52,
                "PARLAY_NUM_THREADS='" + std::string(bad) +
                    "' is not a positive integer");
  }
  setenv("PARLAY_NUM_THREADS", "1", 1);
}

int main() {
  setenv("PARLAY_NUM_THREADS", "1", 1); // inherited by every child

  if (access(BENCH.c_str(), X_OK) != 0) {
    fail("cannot run %s (build all targets)", BENCH.c_str());
    return finish();
  }
  std::vector<Case> cs = cases();
  for (const Case& c : cs)
    vgc::write_bin(c.g, tmp_path(c.name + ".bin"));

  printf("outputs:\n");
  test_outputs(cs);
  test_default_source(cs);
  test_vgc(cs);
  test_vgc_edges(cs);
  test_format();
  test_list();
  test_version();
  printf("expected failures:\n");
  test_errors();
  test_wrong_answer(cs);
  test_wrong_once(cs);
  test_broken_impls();
  test_stats_reset();
  test_reach(cs);
  test_reach_vgc(cs);
  test_timer_slack();
  test_num_threads();
  return finish();
}
