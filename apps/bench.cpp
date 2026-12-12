// bench.cpp
//
// Times one BFS implementation on a graph, checks the output of every timed
// run and prints statistics about it, one `key value` line each (keys in
// README.md):
//   bench -i <graph.bin> --impl <name> [-s <source>] [--warmup <seconds>]
//         [--repeat <n>] [--no-check]
//   bench --list
// Only the calls of the implementation are timed; loading, source selection,
// the checks and the statistics run outside the timed region.
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "parlay/monoid.h"
#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "benchmark.h"
#include "bfs_common.h"
#include "bfs_seq.h"
#include "checker.h"
#include "graph.h"
#include "graph_io.h"

using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::UNREACHED;
using vgc::VertexId;

static const char* usage =
    "usage: bench -i <graph.bin> --impl <name> [-s <source>]"
    " [--warmup <seconds>] [--repeat <n>] [--no-check]\n"
    "       bench --list    (the names for --impl)\n"
    "-s defaults to the vertex of highest out-degree, smallest id on ties.\n"
    "The number of workers is PARLAY_NUM_THREADS (default: all hardware\n"
    "threads); time sequential implementations with PARLAY_NUM_THREADS=1.";

// Every key bench prints itself (with run()); an implementation's statistics
// must use other keys. Keep in sync with the printf calls and README.md.
static const char* const BENCH_KEYS[] = {
    "graph",           "n",           "m",          "load_time", "source",
    "source_degree",   "source_rule", "impl",       "warning",   "threads",
    "warmup",          "repeat",      "warmup_run", "time",      "average",
    "minimum",         "maximum",     "std",        "reached",   "levels",
    "edges_traversed", "check",       "check_time"};

// A statistic that an implementation reports about its run, printed as
// `key value` after timing. A plain number, so that setting it costs nothing
// in the timed region.
struct ImplStat {
  const char* key = nullptr; // nullptr: unused entry
  uint64_t value = 0;
};
using ImplStats = std::array<ImplStat, 4>;

struct Impl {
  const char* name;
  const char* description;
  bool sequential; // single-threaded: warn when it runs with several workers
  // One BFS from s. It may set entries of stats, which bench clears before
  // every call; those of the last timed run are printed. Keys are lower_case
  // words, distinct, and not in BENCH_KEYS.
  parlay::sequence<Dist> (*run)(const Graph& g, VertexId s, ImplStats& stats);
};

static constexpr Impl IMPLS[] = {
    {"seq", "single-threaded queue BFS (bfs_seq), the baseline", true,
     [](const Graph& g, VertexId s, ImplStats&) { return vgc::bfs_seq(g, s); }},
    {"seq-prefetch", "bfs_seq with software prefetching (bfs_seq_prefetch)",
     true,
     [](const Graph& g, VertexId s, ImplStats&) {
       return vgc::bfs_seq_prefetch(g, s);
     }},
};

// ---- TEST ONLY: broken implementations for tests/test_bench.cpp ----

// bfs_seq's output with 1 added to dist[v] for the largest reached v, which is
// then either the source (not 0) or above dist[parent] + 1. Reports v and a
// statistic that is 0.
static parlay::sequence<Dist> wrong_answer(const Graph& g, VertexId s,
                                           ImplStats& stats) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  size_t v = dist.size() - 1;
  while (dist[v] == UNREACHED)
    v--;
  dist[v]++;
  stats = {{{"wrong_vertex", v}, {"test_zero", 0}}};
  return dist;
}

// Sets a statistic on the first call of the process only.
static parlay::sequence<Dist> stat_first_call(const Graph& g, VertexId s,
                                              ImplStats& stats) {
  static int calls = 0;
  if (++calls == 1)
    stats[0] = {"first_call", 1};
  return vgc::bfs_seq(g, s);
}

// Wrong only on the k-th call of the process.
template <int K>
static parlay::sequence<Dist> wrong_on_call(const Graph& g, VertexId s,
                                            ImplStats& stats) {
  static int calls = 0;
  return ++calls == K ? wrong_answer(g, s, stats) : vgc::bfs_seq(g, s);
}

static parlay::sequence<Dist> short_output(const Graph& g, VertexId s,
                                           ImplStats&) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  return parlay::sequence<Dist>(dist.begin(), dist.end() - 1);
}

static constexpr Impl TEST_IMPLS[] = {
    {"test-wrong-answer", "wrong on every call", true, wrong_answer},
    {"test-wrong-call-1", "wrong on the 1st call only", true, wrong_on_call<1>},
    {"test-wrong-call-2", "wrong on the 2nd call only", true, wrong_on_call<2>},
    {"test-wrong-call-3", "wrong on the 3rd call only", true, wrong_on_call<3>},
    {"test-short-output", "returns n - 1 distances", true, short_output},
    {"test-stat-first-call", "reports a statistic on the 1st call only", true,
     stat_first_call},
    {"test-stat-bench-key", "reports a statistic named time", true,
     [](const Graph& g, VertexId s, ImplStats& stats) {
       stats = {{{"time", 2}}};
       return vgc::bfs_seq(g, s);
     }},
    {"test-stat-twice", "reports one statistic twice", true,
     [](const Graph& g, VertexId s, ImplStats& stats) {
       stats = {{{"test_zero", 0}, {"test_zero", 0}}};
       return vgc::bfs_seq(g, s);
     }},
    {"test-stat-bad-key", "reports a statistic named 'a b'", true,
     [](const Graph& g, VertexId s, ImplStats& stats) {
       stats = {{{"a b", 1}}};
       return vgc::bfs_seq(g, s);
     }},
};

// ---- end of TEST ONLY ----

static void list_impls() {
  for (const Impl& impl : IMPLS)
    printf("%-14s %s\n", impl.name, impl.description);
}

static const Impl& find_impl(const std::string& name) {
  std::string names;
  for (const Impl& impl : IMPLS) {
    if (impl.name == name)
      return impl;
    names += std::string(names.empty() ? "" : ", ") + impl.name;
  }
  for (const Impl& impl : TEST_IMPLS)
    if (impl.name == name)
      return impl;
  benchmark::usage_error(name.empty() ? "missing --impl (one of: " + names + ")"
                                      : "unknown --impl '" + name +
                                            "'; valid names: " + names);
}

// ParlayLib reads PARLAY_NUM_THREADS with std::stoi when it starts: 0 would
// hang and a non-number would throw. Call before any ParlayLib call.
static void check_num_threads() {
  const char* env = std::getenv("PARLAY_NUM_THREADS");
  if (!env)
    return;
  const std::string s = env;
  int x = 0;
  auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), x);
  if (s.empty() || ec != std::errc{} || p != s.data() + s.size() || x < 1)
    benchmark::die("PARLAY_NUM_THREADS='" + s +
                   "' is not a positive integer; unset it for all hardware "
                   "threads");
}

// Dies (a bug in the implementation, not in its input) unless the keys of
// stats are lower_case words, distinct, and not in BENCH_KEYS.
static void check_stat_keys(const Impl& impl, const ImplStats& stats) {
  auto bad = [&](const std::string& key, const char* why) {
    benchmark::die(std::string("programming error: implementation ") +
                   impl.name + " reports a statistic '" + key + "', " + why);
  };
  for (size_t i = 0; i < stats.size(); i++) {
    if (!stats[i].key)
      continue;
    std::string key = stats[i].key;
    if (key.empty() ||
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
            std::string::npos)
      bad(key, "which is not a lower_case word");
    for (const char* k : BENCH_KEYS)
      if (key == k)
        bad(key, "a key that bench prints itself");
    for (size_t j = 0; j < i; j++)
      if (stats[j].key && key == stats[j].key)
        bad(key, "more than once");
  }
}

// The vertex of highest out-degree, the smallest id among those of equal
// degree. g.n > 0.
static VertexId max_degree_vertex(const Graph& g) {
  using Pair = std::pair<EdgeId, VertexId>; // (degree, vertex)
  auto better = [](Pair a, Pair b) {
    return a.first != b.first ? (a.first > b.first ? a : b)
                              : (a.second < b.second ? a : b);
  };
  auto pairs = parlay::delayed_tabulate(g.n, [&](size_t v) {
    return Pair{g.degree(static_cast<VertexId>(v)), static_cast<VertexId>(v)};
  });
  return parlay::reduce(pairs, parlay::make_monoid(better, Pair{0, UINT32_MAX}))
      .second;
}

struct ResultStats {
  size_t reached = 0;
  int64_t levels = 0; // largest distance + 1
  EdgeId edges = 0;   // sum of the out-degrees of the reached vertices
};

static ResultStats result_stats(const Graph& g,
                                const parlay::sequence<Dist>& dist) {
  ResultStats r;
  auto reached = parlay::delayed_tabulate(
      g.n, [&](size_t v) -> size_t { return dist[v] != UNREACHED; });
  r.reached = parlay::reduce(reached);
  r.levels = int64_t{parlay::reduce(dist, parlay::maximum<Dist>())} + 1;
  auto edges = parlay::delayed_tabulate(g.n, [&](size_t v) -> EdgeId {
    return dist[v] == UNREACHED ? 0 : g.degree(static_cast<VertexId>(v));
  });
  r.edges = parlay::reduce(edges);
  return r;
}

// Checks the result of every timed run, between runs: the first with
// bfs_error, every later one against a copy of the first. The copy goes into
// a buffer allocated before timing starts, so that each run's output goes
// back to ParlayLib's pool and the next run reuses it rather than taking
// fresh pages in the timed region. Wrong-length output is a bug that ends the
// run even with check = false.
struct Verifier {
  const Graph& g;
  VertexId source;
  const Impl& impl;
  bool check;
  parlay::sequence<Dist> reference; // empty unless check
  int runs = 0;                     // timed runs seen so far
  double seconds = 0;               // time spent checking

  Verifier(const Graph& g, VertexId source, const Impl& impl, bool check)
      : g(g), source(source), impl(impl), check(check) {
    if (check)
      reference = parlay::sequence<Dist>::uninitialized(g.n);
  }

  void operator()(const parlay::sequence<Dist>& dist) {
    runs++;
    if (dist.size() != g.n)
      benchmark::die(std::string(impl.name) + " returned " +
                     std::to_string(dist.size()) +
                     " distances, expected n = " + std::to_string(g.n));
    if (!check)
      return;
    auto t0 = benchmark::Clock::now();
    std::string err;
    if (runs == 1) {
      err = vgc::bfs_error(g, source, dist);
      if (err.empty())
        parlay::copy(dist, reference);
    } else {
      err = vgc::dist_mismatch(dist, reference);
      if (!err.empty())
        err = "differs from timed run 1, which passed: " + err;
    }
    seconds += benchmark::seconds_since(t0);
    if (!err.empty()) {
      printf("check failed\n");
      fflush(stdout);
      benchmark::die("check failed: timed run " + std::to_string(runs) + ": " +
                     err);
    }
  }
};

int main(int argc, char** argv) {
  check_num_threads();
  benchmark::init(argc, argv);
  benchmark::set_usage(usage);
  std::vector<std::string> value_keys = {"i", "impl", "s"};
  value_keys.insert(value_keys.end(), benchmark::RUN_VALUE_KEYS.begin(),
                    benchmark::RUN_VALUE_KEYS.end());
  benchmark::check_args(value_keys, {"no-check", "list"});
  if (benchmark::has_flag("list")) {
    if (argc != 2)
      benchmark::usage_error("--list takes no other options");
    list_impls();
    return 0;
  }
  std::string path = benchmark::parse<std::string>("i", "");
  if (path.empty())
    benchmark::usage_error("missing -i");
  const std::string impl_name = benchmark::parse<std::string>("impl", "");
  const Impl& impl = find_impl(impl_name);
  const bool given_source = benchmark::find_value("s").has_value();
  const auto source_opt = benchmark::parse<VertexId>("s", 0);
  const bool check = !benchmark::has_flag("no-check");

  auto t0 = benchmark::Clock::now();
  Graph g = vgc::read_bin(path);
  double load_time = benchmark::seconds_since(t0);
  if (g.n == 0)
    benchmark::die(path + ": the graph has no vertices");
  if (given_source && source_opt >= g.n)
    benchmark::usage_error("-s " + std::to_string(source_opt) +
                           " is not a vertex: n = " + std::to_string(g.n));
  const VertexId source = given_source ? source_opt : max_degree_vertex(g);
  printf("graph %s\n", path.c_str());
  printf("n %zu\n", g.n);
  printf("m %zu\n", g.m);
  printf("load_time %.6fs\n", load_time);
  printf("source %u\n", source);
  printf("source_degree %llu\n",
         static_cast<unsigned long long>(g.degree(source)));
  printf("source_rule %s\n", given_source ? "given" : "max-degree");
  printf("impl %s\n", impl.name);
  if (impl.sequential && parlay::num_workers() > 1)
    printf("warning sequential implementation timed with %zu workers; "
           "set PARLAY_NUM_THREADS=1 for a baseline\n",
           parlay::num_workers());

  ImplStats impl_stats{};
  Verifier verify(g, source, impl, check);
  parlay::sequence<Dist> dist = benchmark::run(
      [&] {
        impl_stats = {};
        return impl.run(g, source, impl_stats);
      },
      std::ref(verify));
  check_stat_keys(impl, impl_stats);
  for (const ImplStat& st : impl_stats)
    if (st.key)
      printf("%s %llu\n", st.key, static_cast<unsigned long long>(st.value));

  ResultStats r = result_stats(g, dist);
  printf("reached %zu\n", r.reached);
  printf("levels %lld\n", static_cast<long long>(r.levels));
  printf("edges_traversed %llu\n", static_cast<unsigned long long>(r.edges));
  if (!check) {
    printf("check skipped\n");
    return 0;
  }
  printf("check ok\n");
  printf("check_time %.6fs\n", verify.seconds);
  return 0;
}
