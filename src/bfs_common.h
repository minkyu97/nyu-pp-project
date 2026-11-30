// bfs_common.h
#pragma once

#include <cstdint>

namespace vgc {

using Dist = int32_t;
inline constexpr Dist UNREACHED = -1;

// Entry type of a reachability output, parlay::sequence<Reach>: reach[v] is 1
// if v is reachable from the source and 0 if not; any other value is wrong.
// While tasks may write entries concurrently, EVERY access to an entry, reads
// included, must go through reach_load() and reach_claim(): a plain read that
// races with an atomic write is a data race. Plain accesses are fine before
// the parallel phase starts and after it has joined.
using Reach = uint8_t;
static_assert(sizeof(Reach) == 1);

// The orderings are relaxed: they order accesses to the entry itself, which
// is all a reached flag needs. Code that publishes other data through a claim
// (writes it before the claim, reads it after seeing the entry set) needs
// release and acquire instead.

// True if *r is set.
inline bool reach_load(const Reach* r) {
  return __atomic_load_n(r, __ATOMIC_RELAXED) != 0;
}

// Sets *r from 0 to 1. Returns true for exactly one caller per entry, the one
// that set it; false if it was already set.
inline bool reach_claim(Reach* r) {
  Reach expected = 0;
  return __atomic_load_n(r, __ATOMIC_RELAXED) == 0 &&
         __atomic_compare_exchange_n(r, &expected, Reach{1}, false,
                                     __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

} // namespace vgc
