// test_profile_vertex.cpp
//
// Built like vgc_profile: against external/schedaug, with profile_vertex.h
// included ahead of this file (-include).
// Runs fork-join computations whose dags are known, made of strands that spin
// for given times, and checks the work, span and fork count that
// profile_vertex.h measures, its granularity histogram and its round markers.
// A strand spins at least its time, and a little longer for the hooks and the
// scheduler, more under load, so a measured time must be at least the
// expected one and at most LOOSE times it plus SLACK_MS.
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

constexpr double LOOSE = 1.5;
constexpr double SLACK_MS = 3.0;

void spin(double ms) {
  auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - t0)
             .count() < ms) {
  }
}

double ms(uint64_t ns) { return static_cast<double>(ns) * 1e-6; }

void expect_ms(const char* what, uint64_t got_ns, double want_ms) {
  double got = ms(got_ns);
  if (got < want_ms || got > LOOSE * want_ms + SLACK_MS)
    fail("%s: %.3f ms, expected %.3f ms (at most %.3f)", what, got, want_ms,
         LOOSE * want_ms + SLACK_MS);
}

uint64_t grain_count() {
  uint64_t k = 0;
  for (const auto& b : vgc::prof::grain_recorder().total().bins)
    k += b.count;
  return k;
}

// Spin 2 ms, then 4 ms and 1 ms in parallel, then 3 ms: work 10, span 9.
void one_pardo() {
  vgc::prof::grain_recorder().clear();
  Vertex v = parlay::augment(Vertex{}, [] {
    spin(2);
    parlay::par_do([] { spin(4); }, [] { spin(1); });
    spin(3);
  });
  expect_ms("one_pardo work", v.work, 10);
  expect_ms("one_pardo span", v.span, 9);
  EXPECT(v.forks == 1);
  EXPECT(grain_count() == 1);
}

// 8 iterations of 1 ms, one per leaf: 7 pardos, work 8, span 1.
void parallel_for_leaves() {
  vgc::prof::grain_recorder().clear();
  Vertex v = parlay::augment(
      Vertex{}, [] { parlay::parallel_for(0, 8, [](size_t) { spin(1); }, 1); });
  expect_ms("parallel_for work", v.work, 8);
  expect_ms("parallel_for span", v.span, 1);
  EXPECT(v.forks == 7);
  EXPECT(grain_count() == 7);
  // The root pardo has w = 8 to 15 ms (with the slack) and f = 7: w in
  // [2^22, 2^24) ns (bins 23, 24) and w / f in [2^20, 2^22) ns (bins 21, 22).
  // The other 6 have w below 2^23 ns.
  auto h = vgc::prof::grain_recorder().total();
  uint64_t top = 0;
  for (size_t wb = 23; wb <= 24; wb++)
    for (size_t fb = 21; fb <= 22; fb++)
      top += h.bins[wb * vgc::prof::GRAIN_BINS + fb].count;
  EXPECT(top >= 1);
}

// Nested: (1 ms || 1 ms) || 3 ms: work 5, span 3, 2 pardos.
void nested() {
  Vertex v = parlay::augment(Vertex{}, [] {
    parlay::par_do([] { parlay::par_do([] { spin(1); }, [] { spin(1); }); },
                   [] { spin(3); });
  });
  expect_ms("nested work", v.work, 5);
  expect_ms("nested span", v.span, 3);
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
    spin(1);
    VGC_PROFILE_ROUND(0);
    parlay::par_do([] { spin(2); }, [] { spin(2); });
    VGC_PROFILE_ROUND(1);
    spin(1);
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
  expect_ms("total work", v.work, 6);
  expect_ms("total span", v.span, 4);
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
