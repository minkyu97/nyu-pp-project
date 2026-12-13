// test_profile_vertex.cpp
//
// Built like vgc_profile: against external/schedaug, with profile_vertex.h
// included ahead of this file (-include).
// Runs fork-join computations whose dags are known, made of strands that spin
// for given times, and checks the work, span and fork count that
// profile_vertex.h measures, its granularity histogram and its round markers.
// Times are in units of U ms. A strand spins at least its time, and longer
// for the hooks and the scheduler, and much longer if the OS deschedules it
// (strand timers are wall-clock; seen: +3.7 ms on a loaded 2-core CI runner
// under ASan). So a measured time must be at least the expected one, and
// work - span, the time of the strands off the longest chain, at least its
// expected value whatever the delays (a delay on the chain adds to both):
// these lower bounds tell the max of a join from a sum. The upper bound,
// LOOSE times the expected time plus SLACK_MS, only catches gross errors
// (a unit mix-up, a timer never stopped); it is that loose so that a loaded
// machine does not fail it.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "parlay/parallel.h"

#include "profile_hooks.h"
#include "profile_vertex.h" // already included, by -include
#include "testing.h"

using vgc::prof::Vertex;
using vgc::testing::fail;
using vgc::testing::finish;

namespace {

constexpr double U = 2.0; // ms
constexpr double LOOSE = 3.0;
constexpr double SLACK_MS = 50.0;

void spin(double ms) {
  auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - t0)
             .count() < ms) {
  }
}

double ms(uint64_t ns) { return static_cast<double>(ns) * 1e-6; }

// Spins for units * U ms.
void spin_u(double units) { spin(units * U); }

void expect_ms(const char* what, uint64_t got_ns, double want_units) {
  double got = ms(got_ns), want = want_units * U;
  if (got < want || got > LOOSE * want + SLACK_MS)
    fail("%s: %.3f ms, expected %.3f ms (at most %.3f)", what, got, want,
         LOOSE * want + SLACK_MS);
}

// work - span of a dag, at least the expected time off the longest chain.
void expect_off_chain(const char* what, uint64_t work, uint64_t span,
                      double want_units) {
  double got = ms(work) - ms(span), want = want_units * U;
  if (got < want)
    fail("%s: work - span %.3f ms, expected at least %.3f ms", what, got, want);
}

uint64_t grain_count() {
  uint64_t k = 0;
  for (const auto& b : vgc::prof::grain_recorder().total().bins)
    k += b.count;
  return k;
}

// Spin 2 U, then 4 U and 1 U in parallel, then 3 U: work 10, span 9.
void one_pardo() {
  vgc::prof::grain_recorder().clear();
  Vertex v = parlay::augment(Vertex{}, [] {
    spin_u(2);
    parlay::par_do([] { spin_u(4); }, [] { spin_u(1); });
    spin_u(3);
  });
  expect_ms("one_pardo work", v.work, 10);
  expect_ms("one_pardo span", v.span, 9);
  expect_off_chain("one_pardo", v.work, v.span, 1);
  EXPECT(v.forks == 1);
  EXPECT(grain_count() == 1);
}

// 8 iterations of 1 U, one per leaf: 7 pardos, work 8, span 1.
void parallel_for_leaves() {
  vgc::prof::grain_recorder().clear();
  Vertex v = parlay::augment(Vertex{}, [] {
    parlay::parallel_for(0, 8, [](size_t) { spin_u(1); }, 1);
  });
  expect_ms("parallel_for work", v.work, 8);
  expect_ms("parallel_for span", v.span, 1);
  expect_off_chain("parallel_for", v.work, v.span, 7);
  EXPECT(v.forks == 7);
  EXPECT(grain_count() == 7);
  // The root pardo holds all the work but the root strand's few
  // nanoseconds, over all 7 forks: its bins are those of v.work and
  // v.work / 7, or one below (where a branch may be too).
  using vgc::prof::GRAIN_BINS;
  using vgc::prof::log2_bin;
  auto h = vgc::prof::grain_recorder().total();
  uint64_t top = 0;
  for (size_t wb = log2_bin(v.work) - 1; wb <= log2_bin(v.work); wb++)
    for (size_t fb = log2_bin(v.work / 7) - 1; fb <= log2_bin(v.work / 7); fb++)
      top += h.bins[wb * GRAIN_BINS + fb].count;
  EXPECT(top >= 1);
}

// Nested: (1 U || 1 U) || 3 U: work 5, span 3, 2 pardos.
void nested() {
  Vertex v = parlay::augment(Vertex{}, [] {
    parlay::par_do([] { parlay::par_do([] { spin_u(1); }, [] { spin_u(1); }); },
                   [] { spin_u(3); });
  });
  expect_ms("nested work", v.work, 5);
  expect_ms("nested span", v.span, 3);
  expect_off_chain("nested", v.work, v.span, 2);
  EXPECT(v.forks == 2);
}

// Markers between the phases record the totals so far; outside an
// augmented region they record nothing.
void round_markers() {
  auto& marks = vgc::prof::round_marks();
  marks.clear();
  VGC_PROFILE_ROUND(7);
  EXPECT(marks.empty());
  EXPECT(parlay::current_vertex<Vertex>() == nullptr);
  Vertex v = parlay::augment(Vertex{}, [] {
    spin_u(1);
    VGC_PROFILE_ROUND(0);
    parlay::par_do([] { spin_u(2); }, [] { spin_u(2); });
    VGC_PROFILE_ROUND(1);
    spin_u(1);
  });
  if (marks.size() != 2) {
    fail("round_markers: %zu marks, expected 2", marks.size());
    return;
  }
  EXPECT(marks[0].round == 0 && marks[1].round == 1);
  expect_ms("mark 0 work", marks[0].work, 1);
  expect_ms("mark 1 work", marks[1].work, 5);
  expect_ms("mark 1 span", marks[1].span, 3);
  EXPECT(marks[0].forks == 0 && marks[1].forks == 1);
  EXPECT(marks[0].time <= marks[1].time);
  // Round 1, between the marks: work 4, span 2.
  expect_ms("round 1 work", marks[1].work - marks[0].work, 4);
  expect_ms("round 1 span", marks[1].span - marks[0].span, 2);
  expect_off_chain("round 1", marks[1].work - marks[0].work,
                   marks[1].span - marks[0].span, 2);
  expect_ms("total work", v.work, 6);
  expect_ms("total span", v.span, 4);
  expect_off_chain("total", v.work, v.span, 2);
}

} // namespace

int main() {
  static_assert(vgc::PROFILE_BUILD && parlay::augmentation_enabled);
  printf("workers %zu\n", parlay::num_workers());
  one_pardo();
  parallel_for_leaves();
  nested();
  round_markers();
  return finish();
}
