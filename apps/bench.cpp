// bench.cpp
//
// Times one BFS implementation on a graph, then checks its output and prints
// statistics about it, one `key value` line each (keys in README.md):
//   bench -i <graph.bin> --impl <name> [-s <source>] [--warmup <seconds>]
//         [--repeat <n>] [--no-check]
//   bench --list
// Only the calls of the implementation are timed; loading, source selection,
// statistics and the check run outside the timed region, the check after the
// last timed run.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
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
  // One BFS from s. It may assign stats; those of the last timed run are
  // printed. Keys must differ from the keys bench prints itself.
  parlay::sequence<Dist> (*run)(const Graph& g, VertexId s, ImplStats& stats);
  bool test_only = false; // not in --list or in the names of an error message
};

// TEST ONLY: bfs_seq's output with one distance made wrong, to exercise the
// failing check. 1 is added to dist[v] for the largest reached v, which is
// then either the source (not 0) or above dist[parent] + 1. Reports v, which
// exercises ImplStats.
static parlay::sequence<Dist> wrong_answer(const Graph& g, VertexId s,
                                           ImplStats& stats) {
  parlay::sequence<Dist> dist = vgc::bfs_seq(g, s);
  size_t v = dist.size() - 1;
  while (dist[v] == UNREACHED)
    v--;
  dist[v]++;
  stats = {{{"wrong_vertex", v}}};
  return dist;
}

static const Impl IMPLS[] = {
    {"seq", "single-threaded queue BFS (bfs_seq), the baseline", true,
     [](const Graph& g, VertexId s, ImplStats&) { return vgc::bfs_seq(g, s); }},
    {"seq-prefetch", "bfs_seq with software prefetching (bfs_seq_prefetch)",
     true,
     [](const Graph& g, VertexId s, ImplStats&) {
       return vgc::bfs_seq_prefetch(g, s);
     }},
    {"test-wrong-answer", "TEST ONLY: bfs_seq with one wrong distance", true,
     wrong_answer, true},
};

static void list_impls() {
  for (const Impl& impl : IMPLS)
    if (!impl.test_only)
      printf("%-14s %s\n", impl.name, impl.description);
}

static const Impl& find_impl(const std::string& name) {
  std::string names;
  for (const Impl& impl : IMPLS) {
    if (impl.name == name)
      return impl;
    if (!impl.test_only)
      names += std::string(names.empty() ? "" : ", ") + impl.name;
  }
  benchmark::usage_error(name.empty() ? "missing --impl (one of: " + names + ")"
                                      : "unknown --impl '" + name +
                                            "'; valid names: " + names);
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

int main(int argc, char** argv) {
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
  parlay::sequence<Dist> dist =
      benchmark::run([&] { return impl.run(g, source, impl_stats); });
  for (const ImplStat& st : impl_stats)
    if (st.key)
      printf("%s %llu\n", st.key, static_cast<unsigned long long>(st.value));

  if (dist.size() != g.n)
    benchmark::die(std::string(impl.name) + " returned " +
                   std::to_string(dist.size()) +
                   " distances, expected n = " + std::to_string(g.n));
  ResultStats r = result_stats(g, dist);
  printf("reached %zu\n", r.reached);
  printf("levels %lld\n", static_cast<long long>(r.levels));
  printf("edges_traversed %llu\n", static_cast<unsigned long long>(r.edges));

  if (!check) {
    printf("check skipped\n");
    return 0;
  }
  t0 = benchmark::Clock::now();
  std::string err = vgc::bfs_error(g, source, dist);
  double check_time = benchmark::seconds_since(t0);
  if (!err.empty()) {
    printf("check failed\n");
    fflush(stdout);
    benchmark::die("check failed: " + err);
  }
  printf("check ok\n");
  printf("check_time %.6fs\n", check_time);
  return 0;
}
