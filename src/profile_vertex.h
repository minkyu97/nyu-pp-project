// profile_vertex.h
//
// The vertex type of the profiling build (vgc_profile, apps/profile.cpp),
// for the scheduler-augmentation fork of ParlayLib in external/schedaug
// (Westrick, Kumar, Jung, SPAA 2026). The fork's scheduler calls the hooks of
// the vertex of every strand: start() and stop() when the strand resumes and
// pauses, fork() and join() at its pardos (see external/schedaug/include/
// parlay/vertex.h). Vertex uses them to measure, with wall-clock timers on
// the strands:
//   work   the total time of all strands (the sum over the dag),
//   span   the time of the longest chain of strands (the dag's critical path),
//   forks  the number of pardos;
// and, for the granularity analysis, the work w and the forks f of the
// sub-dag of every pardo (its two branches), counted in a histogram of
// (log2 w, log2 w / f). Time spent in the scheduler (spawning, waiting at a
// join, stealing, sleeping) is in no strand, so it is not work: with P
// workers busy for a wall time T, P * T - work is that time plus the idle
// time.
//
// The round markers of the algorithms (VGC_PROFILE_ROUND, profile_hooks.h)
// record the work, span and forks so far at the start of every round.
//
// This header must come before every ParlayLib header, since it selects the
// scheduler's vertex type (PARLAY_VERTEX_TYPE): CMake includes it ahead of
// every source file of the profiling targets (-include in
// vgc_profile_options). It is for them only: every other target is built
// against the unmodified ParlayLib, and profile_hooks.h stops them from
// switching the markers on.
#pragma once

#ifdef PARLAY_PARALLEL_H_
#error "profile_vertex.h must be included before any ParlayLib header"
#endif
#ifdef PARLAY_VERTEX_TYPE
#error "PARLAY_VERTEX_TYPE is already defined"
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace vgc::prof {

// Nanoseconds of the steady clock (vDSO clock_gettime: about 20 ns with the
// TSC clock source, as on the laptop and the crunchy hosts).
inline uint64_t now_ns() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

// floor(log2 x) + 1 for x >= 1, and 0 for x = 0: bin b >= 1 holds
// [2^(b-1), 2^b).
inline size_t log2_bin(uint64_t x) { return std::bit_width(x); }

inline constexpr size_t GRAIN_BINS = 65;

// Pardo sub-dags by bin of their work w (ns) and bin of w / f: how many, and
// their total work.
struct GrainHistogram {
  struct Bin {
    uint64_t count = 0;
    uint64_t work = 0;
  };
  std::array<Bin, GRAIN_BINS * GRAIN_BINS> bins{};

  void add(uint64_t w, uint64_t f) {
    Bin& b = bins[log2_bin(w) * GRAIN_BINS + log2_bin(w / f)];
    b.count++;
    b.work += w;
  }
};

// The histograms of all threads, one per thread so that recording takes no
// lock. Read and cleared only while no parallel work runs (between runs).
class GrainRecorder {
public:
  // The calling thread's histogram, registered on its first call.
  GrainHistogram& local() {
    thread_local GrainHistogram* mine = nullptr;
    if (mine == nullptr) {
      std::lock_guard<std::mutex> lock(mu);
      hists.push_back(std::make_unique<GrainHistogram>());
      mine = hists.back().get();
    }
    return *mine;
  }

  void clear() {
    std::lock_guard<std::mutex> lock(mu);
    for (auto& h : hists)
      h->bins = {};
  }

  GrainHistogram total() {
    std::lock_guard<std::mutex> lock(mu);
    GrainHistogram sum;
    for (auto& h : hists)
      for (size_t i = 0; i < sum.bins.size(); i++) {
        sum.bins[i].count += h->bins[i].count;
        sum.bins[i].work += h->bins[i].work;
      }
    return sum;
  }

private:
  std::mutex mu;
  std::vector<std::unique_ptr<GrainHistogram>> hists;
};

inline GrainRecorder& grain_recorder() {
  static GrainRecorder r;
  return r;
}

// The vertex of one strand. A fresh vertex (a branch of a pardo) starts at
// zero; at a join, the parent's totals and its two branches' combine into the
// vertex of the strand that continues after the join, so the vertex of the
// root strand holds the totals of the whole computation so far.
struct Vertex {
  // The fork's vertex concept names it so.
  // NOLINTNEXTLINE(readability-identifier-naming)
  static constexpr bool enabled = true;

  uint64_t work = 0;  // ns
  uint64_t span = 0;  // ns
  uint64_t forks = 0; // pardos
  uint64_t t0 = 0;    // when the strand last resumed

  void start() { t0 = now_ns(); }

  void stop() {
    uint64_t t = now_ns() - t0;
    work += t;
    span += t;
  }

  void fork(Vertex*, Vertex*) { forks++; }

  void join(const Vertex* left, const Vertex* right, Vertex* after) const {
    uint64_t w = left->work + right->work;
    after->work = work + w;
    after->span = span + std::max(left->span, right->span);
    after->forks = forks + left->forks + right->forks;
    // The sub-dag of this pardo: its branches, and the pardo itself.
    grain_recorder().local().add(w, 1 + left->forks + right->forks);
  }
};

// The totals at a round marker, and its wall-clock time.
struct RoundMark {
  int64_t round = 0;
  uint64_t time = 0; // ns, now_ns()
  uint64_t work = 0;
  uint64_t span = 0;
  uint64_t forks = 0;
};

// The round markers of the current run, in order. Only the root strand of a
// run (the thread that called the algorithm) adds to it.
inline std::vector<RoundMark>& round_marks() {
  static std::vector<RoundMark> marks;
  return marks;
}

// VGC_PROFILE_ROUND(r) in the profiling build: v is the vertex of the calling
// strand, null outside an augmented region (the warmup and the unprofiled
// run), where it does nothing. Stops v's timer while it records.
inline void mark_round(Vertex* v, int64_t round) {
  if (v == nullptr)
    return;
  v->stop();
  round_marks().push_back({round, now_ns(), v->work, v->span, v->forks});
  v->start();
}

} // namespace vgc::prof

#define PARLAY_VERTEX_TYPE ::vgc::prof::Vertex
#define VGC_PROFILE_BUILD 1
#define VGC_PROFILE_ROUND(r)                                                   \
  ::vgc::prof::mark_round(::parlay::current_vertex<::vgc::prof::Vertex>(),     \
                          static_cast<int64_t>(r))
