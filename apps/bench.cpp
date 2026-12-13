// bench.cpp
//
// Times one BFS or reachability implementation on a graph, checks the output
// of every timed run and prints statistics about it, one `key value` line each
// (keys in README.md):
//   bench -i <graph.bin> --impl <name> [-s <source>] [--tau <n>] [--depth <n>]
//         [--heavy-degree <n>] [--task-cap <edges>] [--warmup <seconds>]
//         [--repeat <n>] [--no-check] [--os-timer-slack]
//   bench --list
//   bench --version
// Only the calls of the implementation are timed; loading, source selection,
// the checks and the statistics run outside the timed region.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <functional>
#include <string>
#include <sys/prctl.h>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "parlay/monoid.h"
#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "benchmark.h"
#include "bfs_common.h"
#include "bfs_frontier.h"
#include "bfs_seq.h"
#include "bfs_vgc.h"
#include "bfs_vgc_edges.h"
#include "checker.h"
#include "graph.h"
#include "graph_io.h"
#include "reach_frontier.h"
#include "reach_seq.h"
#include "reach_vgc.h"
#include "vgc_build_rev.h"

using vgc::Dist;
using vgc::EdgeId;
using vgc::Graph;
using vgc::Reach;
using vgc::UNREACHED;
using vgc::VertexId;

static const char* usage =
    "usage: bench -i <graph.bin> --impl <name> [-s <source>] [--tau <n>]"
    " [--depth <n>] [--heavy-degree <n>] [--task-cap <edges>]"
    " [--warmup <seconds>] [--repeat <n>] [--no-check] [--os-timer-slack]\n"
    "       bench --list    (the names for --impl)\n"
    "       bench --version (the git commit bench was built from)\n"
    "-s defaults to the vertex of highest out-degree, smallest id on ties.\n"
    "--tau (default 512; bfs-vgc-edges: 2048 edges), --depth (default 32;\n"
    "2147483647: no cap), --heavy-degree (default 1024; bfs-vgc-edges) and\n"
    "--task-cap (default: no cap; bfs-vgc-edges) are only for\n"
    "implementations that take them.\n"
    "--os-timer-slack keeps the inherited timer slack instead of 1 ns.\n"
    "The number of workers is PARLAY_NUM_THREADS (default: all hardware\n"
    "threads); time sequential implementations with PARLAY_NUM_THREADS=1.";

// Every key bench prints itself (with run()); an implementation's statistics
// must use other keys. Keep in sync with the printf calls and README.md.
static const char* const BENCH_KEYS[] = {"graph",
                                         "n",
                                         "m",
                                         "load_time",
                                         "source",
                                         "source_degree",
                                         "source_rule",
                                         "impl",
                                         "warning",
                                         "threads",
                                         "warmup",
                                         "repeat",
                                         "warmup_run",
                                         "time",
                                         "average",
                                         "minimum",
                                         "maximum",
                                         "std",
                                         "reached",
                                         "levels",
                                         "edges_traversed",
                                         "check",
                                         "check_time",
                                         "tau",
                                         "depth",
                                         "timer_slack_ns",
                                         "heavy_degree",
                                         "task_cap"};

static constexpr size_t DEFAULT_TAU = 512;

// A statistic that an implementation reports about its run, printed as
// `key value` after timing. A plain number, so that setting it costs nothing
// in the timed region.
struct ImplStat {
  const char* key = nullptr; // nullptr: unused entry
  uint64_t value = 0;
};
using ImplStats = std::array<ImplStat, 12>;

// The command-line parameters of an implementation, the same for every call.
struct ImplParams {
  // --tau; read only by implementations with takes_tau.
  size_t tau = DEFAULT_TAU;
  // --depth, the depth cap of bfs_vgc; read only by implementations with
  // takes_depth.
  Dist depth = vgc::VGC_DEPTH;
  // --heavy-degree, the heavy threshold of bfs_vgc_edges; read only by
  // implementations with takes_heavy.
  EdgeId heavy_degree = vgc::detail::HEAVY_DEGREE;
  // --task-cap, the per-task edge-budget cap of bfs_vgc_edges; read only by
  // implementations with takes_task_cap.
  size_t task_cap = vgc::VGC_NO_TASK_CAP;
};

// One run from s: a BFS returns distances (Dist, UNREACHED if not reached), a
// reachability search returns flags (Reach: 1 if reached, else 0). It may set
// entries of stats, which bench clears before every call; those of the last
// timed run are printed. Keys are lower_case words, distinct, and not in
// BENCH_KEYS.
template <typename T>
using RunFn = parlay::sequence<T> (*)(const Graph& g, VertexId s,
                                      const ImplParams& params,
                                      ImplStats& stats);

// What only some implementations need; a separate struct keeps Impl free of
// excess padding (clang-analyzer-optin.performance.Padding).
struct ImplExtras {
  size_t default_tau = DEFAULT_TAU; // params.tau without --tau
  bool takes_heavy = false;         // reads params.heavy_degree; likewise
  bool takes_task_cap = false;      // reads params.task_cap; likewise
};

struct Impl {
  const char* name;
  const char* description;
  bool sequential;  // single-threaded: warn when it runs with several workers
  bool takes_tau;   // reads params.tau; --tau is an error for the others
  bool takes_depth; // reads params.depth; likewise
  // Exactly one is set (find_impl checks). The output decides
  // the check: distances with bfs_error, flags against bfs_seq.
  RunFn<Dist> dist;
  RunFn<Reach> reach;
  ImplExtras extras = {};
};

static constexpr Impl IMPLS[] = {
    {"seq", "single-threaded queue BFS (bfs_seq), the baseline", true, false,
     false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats&) {
       return vgc::bfs_seq(g, s);
     },
     nullptr},
    {"seq-prefetch", "bfs_seq with software prefetching (bfs_seq_prefetch)",
     true, false, false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats&) {
       return vgc::bfs_seq_prefetch(g, s);
     },
     nullptr},
    {"reach-seq",
     "single-threaded queue reachability (reach_seq), the reachability "
     "baseline",
     true, false, false, nullptr,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats&) {
       return vgc::reach_seq(g, s);
     }},
    {"frontier", "round-synchronous parallel BFS (bfs_frontier)", false, false,
     false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
       vgc::BfsStats st;
       parlay::sequence<Dist> dist = vgc::bfs_frontier(g, s, &st);
       stats = {{{"rounds", st.rounds},
                 {"max_frontier", st.max_frontier},
                 {"edges_examined", st.edges_examined}}};
       return dist;
     },
     nullptr},
    {"reach-frontier",
     "round-synchronous parallel reachability (reach_frontier)", false, false,
     false, nullptr,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
       vgc::BfsStats st;
       parlay::sequence<Reach> reach = vgc::reach_frontier(g, s, &st);
       stats = {{{"rounds", st.rounds},
                 {"max_frontier", st.max_frontier},
                 {"edges_examined", st.edges_examined}}};
       return reach;
     }},
    {"reach-vgc", "reachability with VGC local search (reach_vgc); takes --tau",
     false, true, false, nullptr,
     [](const Graph& g, VertexId s, const ImplParams& params,
        ImplStats& stats) {
       vgc::ReachStats st;
       parlay::sequence<Reach> reach = vgc::reach_vgc(g, s, params.tau, &st);
       stats = {{{"rounds", st.rounds},
                 {"max_frontier", st.max_frontier},
                 {"frontier_total", st.frontier_total},
                 {"edges_examined", st.edges_examined},
                 {"budget_stops", st.budget_stops},
                 {"max_search_edges", st.max_search_edges}}};
       return reach;
     }},
    {"bfs-vgc", "BFS with VGC local searches and re-relaxation (bfs_vgc)",
     false, true, true,
     [](const Graph& g, VertexId s, const ImplParams& params,
        ImplStats& stats) {
       vgc::BfsVgcStats st;
       parlay::sequence<Dist> dist =
           vgc::bfs_vgc(g, s, params.tau, &st, params.depth);
       stats = {{{"rounds", st.rounds},
                 {"max_frontier", st.max_frontier},
                 {"edges_examined", st.edges_examined},
                 {"expansions", st.expansions},
                 {"decreases", st.decreases},
                 {"capped", st.capped},
                 {"deferred", st.deferred},
                 {"stale", st.stale}}};
       return dist;
     },
     nullptr},
    {"bfs-vgc-edges",
     "bfs_vgc with the budget in edges (bfs_vgc_edges); takes --heavy-degree"
     " and --task-cap",
     false,
     true,
     true,
     [](const Graph& g, VertexId s, const ImplParams& params,
        ImplStats& stats) {
       vgc::BfsVgcEdgesStats st;
       parlay::sequence<Dist> dist =
           vgc::bfs_vgc_edges(g, s, params.tau, &st, params.depth,
                              params.heavy_degree, params.task_cap);
       stats = {{{"rounds", st.rounds},
                 {"max_frontier", st.max_frontier},
                 {"edges_examined", st.edges_examined},
                 {"expansions", st.expansions},
                 {"decreases", st.decreases},
                 {"capped", st.capped},
                 {"deferred", st.deferred},
                 {"stale", st.stale},
                 {"heavy_expansions", st.heavy_expansions},
                 {"max_search_edges", st.max_search_edges},
                 {"max_search_seeds", st.max_search_seeds}}};
       return dist;
     },
     nullptr,
     {vgc::VGC_TAU_EDGES, true, true}},
};

// ---- TEST ONLY: broken implementations for tests/test_bench.cpp ----

// bfs_seq's output with 1 added to dist[v] for the largest reached v, which is
// then either the source (not 0) or above dist[parent] + 1. Reports v and a
// statistic that is 0.
static parlay::sequence<Dist>
wrong_answer(const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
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
                                              const ImplParams&,
                                              ImplStats& stats) {
  static int calls = 0;
  if (++calls == 1)
    stats[0] = {"first_call", 1};
  return vgc::bfs_seq(g, s);
}

// Wrong only on the k-th call of the process.
template <int K>
static parlay::sequence<Dist> wrong_on_call(const Graph& g, VertexId s,
                                            const ImplParams& params,
                                            ImplStats& stats) {
  static int calls = 0;
  return ++calls == K ? wrong_answer(g, s, params, stats) : vgc::bfs_seq(g, s);
}

static parlay::sequence<Dist> short_output(const Graph& g, VertexId s,
                                           const ImplParams&, ImplStats&) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  return parlay::sequence<Dist>(dist.begin(), dist.end() - 1);
}

// Reachability from bfs_seq. Takes --tau and reports it as test_tau.
static parlay::sequence<Reach> reach_right(const Graph& g, VertexId s,
                                           const ImplParams& params,
                                           ImplStats& stats) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  stats[0] = {"test_tau", params.tau};
  return parlay::map(dist, [](Dist d) { return Reach{d != UNREACHED}; });
}

// reach_right with the flag of the last vertex, n - 1, flipped.
static parlay::sequence<Reach> reach_wrong(const Graph& g, VertexId s,
                                           const ImplParams& params,
                                           ImplStats& stats) {
  parlay::sequence<Reach> reach = reach_right(g, s, params, stats);
  reach[g.n - 1] ^= 1;
  return reach;
}

// Wrong only on the k-th call of the process.
template <int K>
static parlay::sequence<Reach> reach_wrong_on_call(const Graph& g, VertexId s,
                                                   const ImplParams& params,
                                                   ImplStats& stats) {
  static int calls = 0;
  return ++calls == K ? reach_wrong(g, s, params, stats)
                      : reach_right(g, s, params, stats);
}

// bfs_seq, reporting the timer slack of the threads of ParlayLib's workers
// that ran one task each of a parallel loop (test_slack_min, test_slack_max)
// and their number (test_workers). Each task waits, up to 2 s, until every
// worker has taken one, so that idle workers wake up and steal the rest.
static parlay::sequence<Dist>
worker_slack(const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
  const size_t p = parlay::num_workers();
  std::atomic<size_t> started{0};
  parlay::sequence<uint64_t> slack(p, 0); // by worker id; 0: did not run
  parlay::parallel_for(
      0, p,
      [&](size_t) {
        slack[parlay::worker_id()] =
            static_cast<uint64_t>(prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0));
        started++;
        auto t0 = std::chrono::steady_clock::now();
        while (started.load() < p &&
               std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2))
          ;
      },
      1);
  auto ran = parlay::filter(slack, [](uint64_t x) { return x != 0; });
  stats = {
      {{"test_slack_min", parlay::reduce(ran, parlay::minimum<uint64_t>())},
       {"test_slack_max", parlay::reduce(ran, parlay::maximum<uint64_t>())},
       {"test_workers", ran.size()}}};
  return vgc::bfs_seq(g, s);
}

static constexpr Impl TEST_IMPLS[] = {
    {"test-wrong-answer", "wrong on every call", true, false, false,
     wrong_answer, nullptr},
    {"test-wrong-call-1", "wrong on the 1st call only", true, false, false,
     wrong_on_call<1>, nullptr},
    {"test-wrong-call-2", "wrong on the 2nd call only", true, false, false,
     wrong_on_call<2>, nullptr},
    {"test-wrong-call-3", "wrong on the 3rd call only", true, false, false,
     wrong_on_call<3>, nullptr},
    {"test-short-output", "returns n - 1 distances", true, false, false,
     short_output, nullptr},
    {"test-stat-first-call", "reports a statistic on the 1st call only", true,
     false, false, stat_first_call, nullptr},
    {"test-stat-bench-key", "reports a statistic named time", true, false,
     false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
       stats = {{{"time", 2}}};
       return vgc::bfs_seq(g, s);
     },
     nullptr},
    {"test-stat-twice", "reports one statistic twice", true, false, false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
       stats = {{{"test_zero", 0}, {"test_zero", 0}}};
       return vgc::bfs_seq(g, s);
     },
     nullptr},
    {"test-stat-bad-key", "reports a statistic named 'a b'", true, false, false,
     [](const Graph& g, VertexId s, const ImplParams&, ImplStats& stats) {
       stats = {{{"a b", 1}}};
       return vgc::bfs_seq(g, s);
     },
     nullptr},
    {"test-reach", "right reachability flags; takes --tau", true, true, false,
     nullptr, reach_right},
    {"test-reach-wrong", "reachability with reach[n - 1] flipped", true, true,
     false, nullptr, reach_wrong},
    {"test-reach-wrong-call-2", "reachability wrong on the 2nd call only", true,
     true, false, nullptr, reach_wrong_on_call<2>},
    {"test-reach-wrong-call-3", "reachability wrong on the 3rd call only", true,
     true, false, nullptr, reach_wrong_on_call<3>},
    {"test-reach-short", "returns n - 1 reachability flags", true, true, false,
     nullptr,
     [](const Graph& g, VertexId s, const ImplParams& params,
        ImplStats& stats) {
       parlay::sequence<Reach> reach = reach_right(g, s, params, stats);
       return parlay::sequence<Reach>(reach.begin(), reach.end() - 1);
     }},
    {"test-worker-slack", "reports the timer slack of the workers", false,
     false, false, worker_slack, nullptr},
};

// ---- end of TEST ONLY ----

static void list_impls() {
  for (const Impl& impl : IMPLS)
    printf("%-14s %s\n", impl.name, impl.description);
}

// The entry of IMPLS or TEST_IMPLS called name; dies with the valid names if
// there is none.
static const Impl& find_impl(const std::string& name) {
  // Not a static_assert: GCC's -fsanitize=undefined does not treat the
  // address of a function template instance as a constant.
  auto check_outputs = [](const auto& impls) {
    for (const Impl& impl : impls)
      if ((impl.dist == nullptr) == (impl.reach == nullptr))
        benchmark::die(std::string("programming error: implementation ") +
                       impl.name + " must set exactly one of dist and reach");
  };
  check_outputs(IMPLS);
  check_outputs(TEST_IMPLS);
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
  int64_t levels = 0; // largest distance + 1; only for distances
  EdgeId edges = 0;   // sum of the out-degrees of the reached vertices
};

// For distances (T = Dist) or reachability flags (T = Reach).
template <typename T>
static ResultStats result_stats(const Graph& g,
                                const parlay::sequence<T>& out) {
  auto is_reached = [&](size_t v) {
    if constexpr (std::is_same_v<T, Dist>)
      return out[v] != UNREACHED;
    else
      return out[v] != 0;
  };
  ResultStats r;
  auto reached = parlay::delayed_tabulate(
      g.n, [&](size_t v) -> size_t { return is_reached(v); });
  r.reached = parlay::reduce(reached);
  if constexpr (std::is_same_v<T, Dist>)
    r.levels = int64_t{parlay::reduce(out, parlay::maximum<Dist>())} + 1;
  auto edges = parlay::delayed_tabulate(g.n, [&](size_t v) -> EdgeId {
    return is_reached(v) ? g.degree(static_cast<VertexId>(v)) : 0;
  });
  r.edges = parlay::reduce(edges);
  return r;
}

// Checks the result of every timed run, between runs. Distances (T = Dist):
// the first with bfs_error, every later one against a copy of the first.
// Reachability flags (T = Reach): every one with reach_mismatch against
// bfs_seq's distances, computed once before timing starts (counted in
// seconds); so a checked run needs n to fit in Dist, even for an
// implementation that returns flags. The copy and the reference go into buffers
// allocated before timing starts, so that each run's output goes back to
// ParlayLib's pool and the next run reuses it rather than taking fresh pages in
// the timed region. Wrong-length output is a bug that ends the run even with
// check = false.
template <typename T> struct Verifier {
  const Graph& g;
  VertexId source;
  const Impl& impl;
  bool check;
  parlay::sequence<Dist> reference; // empty unless check
  int runs = 0;                     // timed runs seen so far
  double seconds = 0;               // time spent checking

  Verifier(const Graph& g, VertexId source, const Impl& impl, bool check)
      : g(g), source(source), impl(impl), check(check) {
    if (!check)
      return;
    if constexpr (std::is_same_v<T, Dist>) {
      reference = parlay::sequence<Dist>::uninitialized(g.n);
    } else {
      auto t0 = benchmark::Clock::now();
      reference = vgc::bfs_seq(g, source);
      seconds += benchmark::seconds_since(t0);
    }
  }

  void operator()(const parlay::sequence<T>& out) {
    runs++;
    if (out.size() != g.n)
      benchmark::die(
          std::string(impl.name) + " returned " + std::to_string(out.size()) +
          (std::is_same_v<T, Dist> ? " distances" : " reachability flags") +
          ", expected n = " + std::to_string(g.n));
    if (!check)
      return;
    auto t0 = benchmark::Clock::now();
    std::string err;
    if constexpr (std::is_same_v<T, Reach>) {
      err = vgc::reach_mismatch(out, reference);
    } else if (runs == 1) {
      err = vgc::bfs_error(g, source, out);
      if (err.empty())
        parlay::copy(out, reference);
    } else {
      err = vgc::dist_mismatch(out, reference);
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

// Times run (impl.dist or impl.reach) and prints everything from the timing
// lines on.
template <typename T>
static void time_and_check(const Graph& g, VertexId source, const Impl& impl,
                           RunFn<T> run, const ImplParams& params, bool check) {
  ImplStats impl_stats{};
  Verifier<T> verify(g, source, impl, check);
  parlay::sequence<T> out = benchmark::run(
      [&] {
        impl_stats = {};
        return run(g, source, params, impl_stats);
      },
      std::ref(verify));
  check_stat_keys(impl, impl_stats);
  for (const ImplStat& st : impl_stats)
    if (st.key)
      printf("%s %llu\n", st.key, static_cast<unsigned long long>(st.value));

  ResultStats r = result_stats(g, out);
  printf("reached %zu\n", r.reached);
  if constexpr (std::is_same_v<T, Dist>)
    printf("levels %lld\n", static_cast<long long>(r.levels));
  printf("edges_traversed %llu\n", static_cast<unsigned long long>(r.edges));
  if (!check) {
    printf("check skipped\n");
    return;
  }
  printf("check ok\n");
  printf("check_time %.6fs\n", verify.seconds);
}

// Number of threads of this process: the entries of /proc/self/task.
static size_t thread_count() {
  DIR* dir = opendir("/proc/self/task");
  if (!dir)
    benchmark::die("cannot open /proc/self/task to count threads");
  size_t k = 0;
  while (const dirent* e = readdir(dir))
    if (e->d_name[0] != '.')
      k++;
  closedir(dir);
  return k;
}

// Sets the timer slack of the calling thread to 1 ns, the smallest Linux
// accepts, unless os_slack (--os-timer-slack), which keeps the inherited one
// (Linux default 50 us). The slack lets the kernel end a timed sleep that
// much later; ParlayLib's workers back off with short sleeps between join
// attempts, and the default slack stretches those sleeps enough to slow
// round-synchronous BFS down on graphs with many rounds.
//
// The slack is per thread, and a new thread starts with its creator's, so it
// must be set before ParlayLib creates its workers. ParlayLib creates them
// all, with its scheduler, on the first call that needs one (num_workers,
// parallel_for, ...; internal::get_current_scheduler), never at static
// initialization; main calls this before any ParlayLib function, after only
// argument parsing, and to make sure, this dies if the process already has
// a second thread.
static void set_timer_slack(bool os_slack) {
  if (thread_count() != 1)
    benchmark::die("programming error: the timer slack must be set before "
                   "any other thread exists, but there are " +
                   std::to_string(thread_count()) + " threads");
  if (!os_slack && prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL) != 0)
    benchmark::die("prctl(PR_SET_TIMERSLACK, 1) failed");
}

int main(int argc, char** argv) {
  check_num_threads();
  benchmark::init(argc, argv);
  benchmark::set_usage(usage);
  std::vector<std::string> value_keys = {
      "i", "impl", "s", "tau", "depth", "heavy-degree", "task-cap"};
  value_keys.insert(value_keys.end(), benchmark::RUN_VALUE_KEYS.begin(),
                    benchmark::RUN_VALUE_KEYS.end());
  benchmark::check_args(value_keys,
                        {"no-check", "list", "os-timer-slack", "version"});
  if (benchmark::has_flag("list")) {
    if (argc != 2)
      benchmark::usage_error("--list takes no other options");
    list_impls();
    return 0;
  }
  // The commit of the source tree at build time (cmake/build_rev.cmake), with
  // -dirty if tracked files had changes, or unknown without git.
  if (benchmark::has_flag("version")) {
    if (argc != 2)
      benchmark::usage_error("--version takes no other options");
    printf("build_rev %s\n", VGC_BUILD_REV);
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
  // --tau for an implementation that ignores it would label a run with a
  // parameter that had no effect, so it is an error rather than ignored.
  if (benchmark::find_value("tau") && !impl.takes_tau)
    benchmark::usage_error("--impl " + impl_name + " does not take --tau");
  ImplParams params;
  params.tau = benchmark::parse<size_t>("tau", impl.extras.default_tau);
  if (params.tau < 1)
    benchmark::usage_error("--tau must be at least 1");
  if (benchmark::find_value("depth") && !impl.takes_depth)
    benchmark::usage_error("--impl " + impl_name + " does not take --depth");
  params.depth = benchmark::parse<Dist>("depth", vgc::VGC_DEPTH);
  if (params.depth < 1)
    benchmark::usage_error("--depth must be at least 1");
  if (benchmark::find_value("heavy-degree") && !impl.extras.takes_heavy)
    benchmark::usage_error("--impl " + impl_name +
                           " does not take --heavy-degree");
  params.heavy_degree =
      benchmark::parse<EdgeId>("heavy-degree", vgc::detail::HEAVY_DEGREE);
  const bool given_task_cap = benchmark::find_value("task-cap").has_value();
  if (given_task_cap && !impl.extras.takes_task_cap)
    benchmark::usage_error("--impl " + impl_name + " does not take --task-cap");
  params.task_cap = benchmark::parse<size_t>("task-cap", vgc::VGC_NO_TASK_CAP);
  set_timer_slack(benchmark::has_flag("os-timer-slack"));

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
  if (impl.takes_tau)
    printf("tau %zu\n", params.tau);
  if (impl.takes_depth)
    printf("depth %d\n", params.depth);
  if (impl.extras.takes_heavy)
    printf("heavy_degree %llu\n",
           static_cast<unsigned long long>(params.heavy_degree));
  if (given_task_cap)
    printf("task_cap %zu\n", params.task_cap);
  printf("timer_slack_ns %d\n", prctl(PR_GET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL));
  if (impl.sequential && parlay::num_workers() > 1)
    printf("warning sequential implementation timed with %zu workers; "
           "set PARLAY_NUM_THREADS=1 for a baseline\n",
           parlay::num_workers());

  if (impl.dist)
    time_and_check(g, source, impl, impl.dist, params, check);
  else
    time_and_check(g, source, impl, impl.reach, params, check);
  return 0;
}
