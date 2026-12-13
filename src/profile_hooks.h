// profile_hooks.h
//
// Round markers for the profiling build. The round-synchronous algorithms call
// VGC_PROFILE_ROUND(r) at the start of round r and VGC_PROFILE_ROUND(rounds)
// after their last round, so that the profiler can split the work and span of
// a run by round.
//
// Every target except vgc_profile (bench, gen, the tests) is built against the
// unmodified ParlayLib in external/parlaylib, and there the macro expands to
// a discarded constant: its argument is not evaluated and no code is
// generated (scripts/check_timed_code.sh compares the disassembly of bench
// with and without the markers). Only the profiling targets (vgc_profile and
// test_profile_vertex), built against the scheduler-augmentation fork in
// external/schedaug, get profile_vertex.h ahead of every source file (CMake's
// -include), which defines VGC_PROFILE_BUILD and the real macro.
#pragma once

#ifdef VGC_PROFILE_BUILD
#ifndef VGC_PROFILE_ROUND
#error "VGC_PROFILE_BUILD without VGC_PROFILE_ROUND: see profile_vertex.h"
#endif
#else
// Outside the profiling build, nothing may switch the markers on, and the
// code must not be built against the fork: it has parlay/vertex.h, stock
// ParlayLib does not.
#ifdef VGC_PROFILE_ROUND
#error "VGC_PROFILE_ROUND is defined outside the profiling build (vgc_profile)"
#endif
#if __has_include("parlay/vertex.h")
#error "built against the scheduler-augmentation fork outside vgc_profile"
#endif
#define VGC_PROFILE_ROUND(r) static_cast<void>(sizeof(r))
#endif

namespace vgc {

// True only in vgc_profile, so that a target can static_assert that it is
// not the profiling build.
#ifdef VGC_PROFILE_BUILD
inline constexpr bool PROFILE_BUILD = true;
#else
inline constexpr bool PROFILE_BUILD = false;
#endif

} // namespace vgc
