// test_bench.cpp
//
// Runs the bench program from this binary's directory on small graphs written
// to the temporary directory, and checks its `key value` output against a
// reference BFS and source rule computed here, and its argument errors. The
// test-only implementations of bench (TEST_IMPLS in apps/bench.cpp) check that
// a wrong answer in any timed run fails the check, and that wrong-length
// output and bad statistic keys end the run. Children run with
// PARLAY_NUM_THREADS=1 unless a case sets it.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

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
static const char* const IMPLS[] = {"seq", "seq-prefetch"};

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
  for (VertexId v : queue)
    e.edges += g.degree(v);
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
    s += " " + (a.rfind(tmp, 0) == 0 ? "$TMP" + a.substr(tmp.size()) : a);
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

// Every value bench prints about the graph, the source and the result.
static void expect_output(const Lines& out, const std::string& path,
                          const Graph& g, const Expected& e, bool given) {
  auto num = [](uint64_t x) { return std::to_string(x); };
  EXPECT(value(out, "graph") == path);
  EXPECT(value(out, "n") == num(g.n));
  EXPECT(value(out, "m") == num(g.m));
  EXPECT(is_seconds(value(out, "load_time")));
  EXPECT(value(out, "source") == num(e.source));
  EXPECT(value(out, "source_degree") == num(g.degree(e.source)));
  EXPECT(value(out, "source_rule") == (given ? "given" : "max-degree"));
  EXPECT(value(out, "threads") == "1");
  EXPECT(value(out, "reached") == num(e.reached));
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
      for (const char* impl : IMPLS) {
        std::vector<std::string> args = {"-i", path, "--impl", impl};
        if (given)
          args.insert(args.end(), {"-s", std::to_string(s)});
        Lines out = run_ok(args);
        if (out.empty())
          continue;
        printf("  %-14s %-13s source %-3s %-10s reached %s levels %s\n",
               c.name.c_str(), impl, value(out, "source").c_str(),
               value(out, "source_rule").c_str(), value(out, "reached").c_str(),
               value(out, "levels").c_str());
        expect_output(out, path, c.g, e, given);
        EXPECT(value(out, "impl") == impl);
      }
    }
  }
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
  const std::vector<std::string> want = {
      "graph",         "n",           "m",       "load_time",       "source",
      "source_degree", "source_rule", "impl",    "threads",         "warmup",
      "repeat",        "time",        "average", "minimum",         "maximum",
      "std",           "reached",     "levels",  "edges_traversed", "check",
      "check_time"};
  EXPECT(keys(out) == want);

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

  // Several workers: a sequential implementation gets a warning.
  setenv("PARLAY_NUM_THREADS", "2", 1);
  out = run_ok({"-i", path, "--impl", "seq"});
  setenv("PARLAY_NUM_THREADS", "1", 1);
  EXPECT(value(out, "threads") == "2");
  EXPECT(value(out, "warning").find("PARLAY_NUM_THREADS=1") !=
         std::string::npos);
  EXPECT(value(out, "check") == "ok");
}

static void test_list() {
  auto c = run_child(BENCH, {"--list"});
  EXPECT(c.status == 0 && c.err.empty());
  Lines out = parse(c.out);
  EXPECT(keys(out) ==
         std::vector<std::string>(std::begin(IMPLS), std::end(IMPLS)));
  EXPECT(c.out.find("test-") == std::string::npos);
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
              "missing --impl (one of: seq, seq-prefetch)" + usage);
  expect_fail({"-i", chain, "--impl", "bfs"},
              "unknown --impl 'bfs'; valid names: seq, seq-prefetch" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "--threads", "4"},
              "unknown option '--threads'" + usage);
  expect_fail({"-i", chain, "-impl", "seq"}, "unknown option '-impl'" + usage);
  expect_fail({"--i", chain, "--impl", "seq"}, "unknown option '--i'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-no-check"},
              "unknown option '-no-check'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "-repeat", "2"},
              "unknown option '-repeat'" + usage);
  expect_fail({"-i", chain, "--impl", "seq", "extra"},
              "unexpected argument 'extra'" + usage);
  expect_fail({"-i", chain, "--impl"}, "missing value for --impl" + usage);
  expect_fail({"-i", "--impl", "seq"}, "missing value for -i" + usage);
  expect_fail({"--list", "-i", chain}, "--list takes no other options" + usage);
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
  for (bool no_check : {false, true}) {
    std::vector<std::string> args = {"-i", chain, "--impl",
                                     "test-short-output"};
    if (no_check)
      args.push_back("--no-check");
    auto child = run_child(BENCH, args);
    expect_died(child, show(args), 52,
                "test-short-output returned 49 distances, expected n = 50",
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
  test_format();
  test_list();
  printf("expected failures:\n");
  test_errors();
  test_wrong_answer(cs);
  test_wrong_once(cs);
  test_broken_impls();
  test_stats_reset();
  test_num_threads();
  return finish();
}
