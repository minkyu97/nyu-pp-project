// bfs_common.h
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "die.h"
#include "graph.h"

namespace vgc {

using Dist = int32_t;
inline constexpr Dist UNREACHED = -1;

namespace detail {

// Dies unless s is a vertex of g. who names the function in the message.
inline void check_source(const Graph& g, VertexId s, const char* who) {
  if (s >= g.n)
    die(std::string(who) + ": source " + std::to_string(s) +
        " is not < n = " + std::to_string(g.n));
}

// Dies unless s is a vertex of g and every distance fits in Dist. who names
// the BFS function in the message.
inline void check_bfs_args(const Graph& g, VertexId s, const char* who) {
  check_source(g, s, who);
  if (g.n > static_cast<size_t>(std::numeric_limits<Dist>::max()))
    die(std::string(who) + ": n = " + std::to_string(g.n) +
        " is too large for Dist");
}

} // namespace detail

// Entry type of a reachability output, parlay::sequence<Reach>: reach[v] is 1
// if v is reachable from the source and 0 if not; any other value is wrong.
// While tasks may write entries concurrently, EVERY access to an entry, reads
// included, must go through reach_load(), reach_claim() or reach_mark(),
// which access it through std::atomic_ref: a plain read that races with an
// atomic write is a data race, i.e. undefined behavior. Plain accesses are
// fine before the parallel phase starts and after it has joined, while no
// atomic_ref to the entry exists.
using Reach = uint8_t;
static_assert(sizeof(Reach) == 1);
static_assert(std::atomic_ref<Reach>::is_always_lock_free &&
              alignof(Reach) >= std::atomic_ref<Reach>::required_alignment);

// The orderings are relaxed: they order accesses to the entry itself, which
// is all a reached flag needs. Code that publishes other data through a claim
// (writes it before the claim, reads it after seeing the entry set) needs
// release and acquire instead.

// True if *r is set. std::atomic_ref of a const type is C++26, hence the
// const_cast; a relaxed load does not write to *r.
inline bool reach_load(const Reach* r) {
  return std::atomic_ref<Reach>(*const_cast<Reach*>(r))
             .load(std::memory_order_relaxed) != 0;
}

// Sets *r from 0 to 1. Returns true for exactly one caller per entry, the one
// that set it; false if it was already set. The relaxed load first skips the
// locked compare-and-swap when the entry is already set.
inline bool reach_claim(Reach* r) {
  std::atomic_ref<Reach> e(*r);
  Reach expected = 0;
  return e.load(std::memory_order_relaxed) == 0 &&
         e.compare_exchange_strong(expected, Reach{1},
                                   std::memory_order_relaxed);
}

// Sets *r to 1 if it reads 0, like reach_claim but without a locked
// instruction: a relaxed load, then a relaxed store, not a read-modify-write.
// Returns true if it stored, false if *r was already set. MAY DOUBLE-CLAIM:
// callers that race on an unset entry can all read 0, and then all of them
// store 1 and return true. Use it only where claiming an entry twice is
// harmless (reach_vgc_store expands such a vertex twice). What does hold:
// - true only after reading 0, and every true return has stored 1; nothing
//   stores 0, so once set, an entry stays set;
// - one thread gets true at most once per entry: its loads after its own
//   store read 1 (read-after-write coherence of the entry), so with P threads
//   an entry has at most P claimers;
// - a call ordered after (happens-after) any store of 1 to *r returns false.
inline bool reach_mark(Reach* r) {
  std::atomic_ref<Reach> e(*r);
  if (e.load(std::memory_order_relaxed) != 0)
    return false;
  e.store(Reach{1}, std::memory_order_relaxed);
  return true;
}

} // namespace vgc
