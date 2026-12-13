// profile.cpp
//
// vgc_profile: measures the work, span and task granularity of one parallel
// BFS or reachability run with scheduler augmentation (profile_vertex.h,
// built against the fork in external/schedaug), and prints them as
// `key value` lines (README.md, "Profiling"):
//   vgc_profile -i <graph.bin> --impl <name> [-s <source>] [--tau <n>]
//               [--depth <n>] [--warmup <seconds>] [--rounds-out <file.csv>]
//               [--grain-out <file.csv>] [--no-check]
// After the warmup, it times one unprofiled run (time_plain, the same binary
// with the hooks idle) and then one profiled run (time, work, span, ...).
// The times are not bench times: the profiling build runs another scheduler
// (the fork's) and its hooks cost time, so use bench for speed.
//
// CMake includes profile_vertex.h ahead of this file (-include): it selects
// the scheduler's vertex type, so it must come before any ParlayLib header.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/prctl.h>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/sequence.h"

#include "benchmark.h"
#include "bfs_common.h"
#include "bfs_frontier.h"
#include "bfs_seq.h"
#include "bfs_vgc.h"
#include "checker.h"
#include "graph.h"
#include "graph_io.h"
#include "profile_hooks.h"
#include "profile_vertex.h" // already included, by -include
#include "reach_frontier.h"
#include "reach_vgc.h"
#include "source.h"

using vgc::Dist;
using vgc::Graph;
using vgc::Reach;
using vgc::VertexId;

static_assert(vgc::PROFILE_BUILD && parlay::augmentation_enabled,
              "vgc_profile must be built against external/schedaug with "
              "profile_vertex.h");

static const char* usage =
    "usage: vgc_profile -i <graph.bin> --impl <name> [-s <source>] "
    "[--tau <n>] [--depth <n>] [--warmup <seconds>] [--rounds-out <file>] "
    "[--grain-out <file>] [--no-check]\n"
    "--impl: frontier, reach-frontier, reach-vgc (takes --tau) or bfs-vgc "
    "(takes --tau and --depth).\n"
    "-s defaults to the vertex of highest out-degree, smallest id on ties.\n"
    "--warmup (default 1) runs it unprofiled for that many seconds, at least "
    "once.\n"
    "--rounds-out writes the work and span of every round, --grain-out the "
    "granularity histogram of the pardos, as CSV.\n"
    "The number of workers is PARLAY_NUM_THREADS (default: all hardware "
    "threads).";

namespace {

constexpr size_t DEFAULT_TAU = 512;

struct Params {
  size_t tau = DEFAULT_TAU;
  Dist depth = vgc::VGC_DEPTH;
};

// One run; sets rounds to the number of rounds of the algorithm.
template <typename T>
using RunFn = parlay::sequence<T> (*)(const Graph& g, VertexId s,
                                      const Params& params, size_t& rounds);

struct Impl {
  const char* name;
  bool takes_tau;
  bool takes_depth;
  RunFn<Dist> dist; // exactly one of dist and reach is set
  RunFn<Reach> reach;
};

// The parallel implementations of bench, under the same names.
constexpr Impl IMPLS[] = {
    {"frontier", false, false,
     [](const Graph& g, VertexId s, const Params&, size_t& rounds) {
       vgc::BfsStats st;
       auto out = vgc::bfs_frontier(g, s, &st);
       rounds = st.rounds;
       return out;
     },
     nullptr},
    {"reach-frontier", false, false, nullptr,
     [](const Graph& g, VertexId s, const Params&, size_t& rounds) {
       vgc::BfsStats st;
       auto out = vgc::reach_frontier(g, s, &st);
       rounds = st.rounds;
       return out;
     }},
    {"reach-vgc", true, false, nullptr,
     [](const Graph& g, VertexId s, const Params& p, size_t& rounds) {
       vgc::ReachStats st;
       auto out = vgc::reach_vgc(g, s, p.tau, &st);
       rounds = st.rounds;
       return out;
     }},
    {"bfs-vgc", true, true,
     [](const Graph& g, VertexId s, const Params& p, size_t& rounds) {
       vgc::BfsVgcStats st;
       auto out = vgc::bfs_vgc(g, s, p.tau, &st, p.depth);
       rounds = st.rounds;
       return out;
     },
     nullptr},
};

const Impl& find_impl(const std::string& name) {
  std::string names;
  for (const Impl& impl : IMPLS) {
    if (impl.name == name)
      return impl;
    names += std::string(names.empty() ? "" : ", ") + impl.name;
  }
  benchmark::usage_error(name.empty() ? "missing --impl (one of: " + names + ")"
                                      : "unknown --impl '" + name +
                                            "' (one of: " + names + ")");
}

double seconds(uint64_t ns) { return static_cast<double>(ns) * 1e-9; }

FILE* open_out(const std::string& path) {
  FILE* f = fopen(path.c_str(), "w");
  if (f == nullptr)
    benchmark::die("cannot write " + path);
  return f;
}

// The rounds of the profiled run, one CSV row per stretch between two
// markers: round -1 is the setup before the first round, rounds 0 to R - 1
// the rounds, and round R what follows the last one. time is wall-clock;
// work, span and forks are those of the stretch (the root strand's totals
// at its end minus those at its start; the stretches run one after the
// other, so their spans add up to the span of the run).
void write_rounds(const std::string& path, uint64_t t0, uint64_t t1,
                  const vgc::prof::Vertex& end_totals) {
  using vgc::prof::RoundMark;
  std::vector<RoundMark> marks = vgc::prof::round_marks();
  RoundMark start{-1, t0, 0, 0, 0};
  marks.push_back({0, t1, end_totals.work, end_totals.span, end_totals.forks});
  FILE* f = open_out(path);
  fprintf(f, "round,time,work,span,forks\n");
  for (const RoundMark& m : marks) {
    fprintf(f, "%lld,%.9f,%.9f,%.9f,%llu\n",
            static_cast<long long>(start.round), seconds(m.time - start.time),
            seconds(m.work - start.work), seconds(m.span - start.span),
            static_cast<unsigned long long>(m.forks - start.forks));
    start = m;
  }
  fclose(f);
}

// The pardo sub-dags, one CSV row per nonempty bin: work_bin b holds sub-dags
// of work w in [2^(b-1), 2^b) ns (b = 0: w = 0), wpf_bin likewise the work
// per fork w / f, count how many there were and work their total work in
// seconds.
void write_grain(const std::string& path) {
  using vgc::prof::GRAIN_BINS;
  vgc::prof::GrainHistogram h = vgc::prof::grain_recorder().total();
  FILE* f = open_out(path);
  fprintf(f, "work_bin,wpf_bin,count,work\n");
  for (size_t i = 0; i < h.bins.size(); i++)
    if (h.bins[i].count > 0)
      fprintf(f, "%zu,%zu,%llu,%.9f\n", i / GRAIN_BINS, i % GRAIN_BINS,
              static_cast<unsigned long long>(h.bins[i].count),
              seconds(h.bins[i].work));
  fclose(f);
}

void check_num_threads() {
  const char* env = std::getenv("PARLAY_NUM_THREADS");
  if (env == nullptr)
    return;
  char* end = nullptr;
  long x = std::strtol(env, &end, 10);
  if (*env == '\0' || *end != '\0' || x < 1)
    benchmark::die(std::string("PARLAY_NUM_THREADS='") + env +
                   "' is not a positive integer; unset it for all hardware "
                   "threads");
}

// "" if out is right for the run from s, else what is wrong.
std::string check_output(const Graph& g, VertexId s,
                         const parlay::sequence<Dist>& out) {
  return vgc::bfs_error(g, s, out);
}
std::string check_output(const Graph& g, VertexId s,
                         const parlay::sequence<Reach>& out) {
  return vgc::reach_mismatch(out, vgc::bfs_seq(g, s));
}

template <typename T>
void profile(const Graph& g, VertexId s, const Impl& impl, RunFn<T> run,
             const Params& params, double warmup, bool check,
             const std::string& rounds_out, const std::string& grain_out) {
  size_t rounds = 0;
  // Warmup: the first calls pay for page faults and the pool allocator.
  auto w0 = benchmark::Clock::now();
  do {
    auto out = run(g, s, params, rounds);
    benchmark::do_not_optimize(out);
  } while (benchmark::seconds_since(w0) < warmup);

  auto p0 = benchmark::Clock::now();
  {
    auto out = run(g, s, params, rounds);
    benchmark::do_not_optimize(out);
  }
  double time_plain = benchmark::seconds_since(p0);

  vgc::prof::round_marks().clear();
  vgc::prof::grain_recorder().clear();
  parlay::sequence<T> out;
  const uint64_t t0 = vgc::prof::now_ns();
  vgc::prof::Vertex v = parlay::augment(
      vgc::prof::Vertex{}, [&] { out = run(g, s, params, rounds); });
  const uint64_t t1 = vgc::prof::now_ns();

  const double p = static_cast<double>(parlay::num_workers());
  const double time = seconds(t1 - t0), work = seconds(v.work),
               span = seconds(v.span);
  printf("time_plain %.6fs\n", time_plain);
  printf("time %.9fs\n", time);
  printf("work %.9fs\n", work);
  printf("span %.9fs\n", span);
  printf("parallelism %.6f\n", span > 0 ? work / span : 0.0);
  printf("forks %llu\n", static_cast<unsigned long long>(v.forks));
  printf("work_per_fork %.9fs\n",
         v.forks > 0 ? work / static_cast<double>(v.forks) : 0.0);
  printf("other %.9fs\n", p * time - work);
  printf("rounds %zu\n", rounds);
  if (!rounds_out.empty())
    write_rounds(rounds_out, t0, t1, v);
  if (!grain_out.empty())
    write_grain(grain_out);

  if (!check) {
    printf("check skipped\n");
    return;
  }
  std::string err = check_output(g, s, out);
  if (!err.empty())
    benchmark::die(std::string(impl.name) + ": wrong output: " + err);
  printf("check ok\n");
}

} // namespace

int main(int argc, char** argv) {
  check_num_threads();
  benchmark::init(argc, argv);
  benchmark::set_usage(usage);
  benchmark::check_args(
      {"i", "impl", "s", "tau", "depth", "warmup", "rounds-out", "grain-out"},
      {"no-check"});
  std::string path = benchmark::parse<std::string>("i", "");
  if (path.empty())
    benchmark::usage_error("missing -i");
  const std::string impl_name = benchmark::parse<std::string>("impl", "");
  const Impl& impl = find_impl(impl_name);
  if (benchmark::find_value("tau") && !impl.takes_tau)
    benchmark::usage_error("--impl " + impl_name + " does not take --tau");
  if (benchmark::find_value("depth") && !impl.takes_depth)
    benchmark::usage_error("--impl " + impl_name + " does not take --depth");
  Params params;
  params.tau = benchmark::parse<size_t>("tau", DEFAULT_TAU);
  if (params.tau < 1)
    benchmark::usage_error("--tau must be at least 1");
  params.depth = benchmark::parse<Dist>("depth", vgc::VGC_DEPTH);
  if (params.depth < 1)
    benchmark::usage_error("--depth must be at least 1");
  const double warmup = benchmark::parse<double>("warmup", 1.0);
  if (!(warmup >= 0))
    benchmark::usage_error("--warmup must be at least 0");
  const bool given_source = benchmark::find_value("s").has_value();
  const auto source_opt = benchmark::parse<VertexId>("s", 0);
  const std::string rounds_out =
      benchmark::parse<std::string>("rounds-out", "");
  const std::string grain_out = benchmark::parse<std::string>("grain-out", "");
  const bool check = !benchmark::has_flag("no-check");

  // As in bench: 1 ns timer slack for ParlayLib's short sleeps, set before
  // the scheduler creates its workers (they inherit it).
  if (prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL) != 0)
    benchmark::die("prctl(PR_SET_TIMERSLACK, 1) failed");

  Graph g = vgc::read_bin(path);
  if (g.n == 0)
    benchmark::die(path + ": the graph has no vertices");
  if (given_source && source_opt >= g.n)
    benchmark::usage_error("-s " + std::to_string(source_opt) +
                           " is not a vertex: n = " + std::to_string(g.n));
  const VertexId source = given_source ? source_opt : vgc::max_degree_vertex(g);
  printf("graph %s\n", path.c_str());
  printf("n %zu\n", g.n);
  printf("m %zu\n", g.m);
  printf("source %u\n", source);
  printf("impl %s\n", impl.name);
  if (impl.takes_tau)
    printf("tau %zu\n", params.tau);
  if (impl.takes_depth)
    printf("depth %d\n", params.depth);
  printf("threads %zu\n", parlay::num_workers());

  if (impl.dist)
    profile(g, source, impl, impl.dist, params, warmup, check, rounds_out,
            grain_out);
  else
    profile(g, source, impl, impl.reach, params, warmup, check, rounds_out,
            grain_out);
  return 0;
}
