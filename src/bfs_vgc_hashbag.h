// bfs_vgc_hashbag.h
//
// bfs_vgc (bfs_vgc.h) with the next frontier in a hash bag (hash_bag.h)
// instead of per-worker buffers. The rounds, local searches and heavy pass
// are bfs_vgc's own code (detail::bfs_vgc_with, detail::vgc_search),
// instantiated with the frontier policy VgcHashBag. The heavy hand-offs
// within a round stay in per-worker buffers (VgcWorker::heavy), as in
// bfs_vgc.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "parlay/monoid.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"
#include "parlay/slice.h"

#include "bfs_common.h"
#include "bfs_vgc.h"
#include "die.h"
#include "graph.h"
#include "hash_bag.h"

namespace vgc {

namespace detail {

// An entry (v, d) as a bag key: v in the high half, d in the low half. Never
// HashBag's NONE (all ones), since d >= 0.
inline uint64_t vgc_key(VgcEntry e) {
  return (uint64_t{e.v} << 32) | static_cast<uint32_t>(e.d);
}
inline VgcEntry vgc_entry(uint64_t k) {
  return {static_cast<VertexId>(k >> 32), static_cast<Dist>(k & 0xffffffffU)};
}

// What vgc_search's and the heavy pass's w.next.push_back(e) and
// w.next.insert(w.next.end(), first, last) do in a VgcBagWorker: insert into
// the bag, and append to the spill buffer whatever the bag refuses, counting
// it in `refused`.
class VgcBagNext {
public:
  struct End {}; // the position of insert; there is only the end
  HashBag<uint64_t>* bag = nullptr;
  std::vector<VgcEntry>* spill = nullptr;
  size_t refused = 0;

  void push_back(VgcEntry e) {
    if (!bag->insert(vgc_key(e))) {
      spill->push_back(e);
      refused++;
    }
  }
  End end() const { return {}; }
  template <typename It> void insert(End, It first, It last) {
    for (; first != last; ++first)
      push_back(*first);
  }
};

// A worker of bfs_vgc_hashbag: VgcWorker, whose next is the spill buffer,
// with a `next` that vgc_search and the heavy pass fill, hiding
// VgcWorker::next.
//
// Code that reaches a VgcBagWorker as a VgcWorker& (bfs_vgc_with's loops over
// workers do, for other members) and writes w.next there would bypass the
// bag and write the spill buffer. That cannot go wrong silently: take()
// returns the spill buffers too, so the frontier stays right, and it dies if
// a spill buffer holds more than its sink's `refused`.
struct VgcBagWorker : VgcWorker {
  VgcBagNext next;
};

// The frontier policy of bfs_vgc_with (see VgcBuffers) with a hash bag of
// capacity n by default. Unlike in reach_vgc_hashbag, n does not bound the
// entries of a round: a vertex lowered several times in a round may leave
// several entries (the older ones stale). The bag refuses every entry once
// its last chunk holds capacity() >= n of them, and practically never before
// (hash_bag.h: only a run of LAST_PROBES full slots in the last chunk, at
// load about 1/2, makes it refuse). Refused entries go to the worker's spill
// buffer (VgcWorker::next), so take() returns every live entry added, each
// once, whatever the capacity: a refusal costs time, never exactness. Tests
// set a small capacity, and first_chunk, to make the bag refuse and grow.
struct VgcHashBag {
  using Worker = VgcBagWorker;
  static constexpr const char* NAME = "bfs_vgc_hashbag";
  static constexpr const char* TAU_ERROR =
      "bfs_vgc_hashbag: tau must be at least 1";
  static constexpr const char* DEPTH_ERROR =
      "bfs_vgc_hashbag: depth must be at least 1";
  size_t capacity = 0; // 0: n
  size_t first_chunk = HashBag<uint64_t>::FIRST_CHUNK;
  HashBagStats stats;
  std::unique_ptr<HashBag<uint64_t>> bag;

  void init(const Graph& g, std::vector<Worker>& ws) {
    bag = std::make_unique<HashBag<uint64_t>>(capacity == 0 ? g.n : capacity,
                                              first_chunk);
    for (Worker& w : ws)
      w.next = {bag.get(), &w.VgcWorker::next};
  }

  // The live entries of the bag and the spill buffers; the stale ones, as in
  // collect, are dropped and counted.
  parlay::sequence<VgcEntry> take(std::vector<Worker>& ws, const Dist* d,
                                  Dist* low) {
    stats.slots_scanned += bag->slots_in_use();
    size_t dropped = 0;
    parlay::sequence<VgcEntry> next = bag->extract<VgcEntry>(
        [d](uint64_t k) {
          VgcEntry e = vgc_entry(k);
          return dist_load(d + e.v) == e.d;
        },
        vgc_entry, &dropped);
    ws[0].stale += dropped;
    Dist lo = UNREACHED;
    if (!next.empty())
      lo = parlay::reduce(parlay::delayed_tabulate(
                              next.size(), [&](size_t i) { return next[i].d; }),
                          parlay::minimum<Dist>());
    size_t spilled = 0;
    for (Worker& w : ws) {
      if (w.VgcWorker::next.size() != w.next.refused)
        die("bfs_vgc_hashbag: a spill buffer holds " +
            std::to_string(w.VgcWorker::next.size()) + " entries, not the " +
            std::to_string(w.next.refused) +
            " the bag refused: code wrote VgcWorker::next directly");
      spilled += w.next.refused;
      w.next.refused = 0;
    }
    if (spilled == 0) {
      *low = lo;
      return next;
    }
    stats.spilled += spilled;
    Dist spill_low = UNREACHED;
    parlay::sequence<VgcEntry> rest =
        collect(ws, &VgcWorker::next, d, &spill_low);
    *low = vgc_less(spill_low, lo) ? spill_low : lo;
    parlay::sequence<VgcEntry> all =
        parlay::sequence<VgcEntry>::uninitialized(next.size() + rest.size());
    parlay::copy(next, all.cut(0, next.size()));
    parlay::copy(rest, all.cut(next.size(), all.size()));
    return all;
  }
};

} // namespace detail

// bfs_vgc (same arguments, result and statistics) with the next frontier in
// a hash bag: vgc_search and the heavy pass insert the entries they hand on
// into one HashBag, which is packed, without the stale entries, into the
// frontier after each round. Dies, as "bfs_vgc_hashbag: ...", on the
// arguments bfs_vgc dies on. If bag_stats is not null, *bag_stats is set to
// what the bag did.
//
// Correctness: bfs_vgc's argument (bfs_vgc.h) holds unchanged. It needs of
// the container only that F_{k+1} is the set of live entries handed on in
// round k (I2: every entry is expanded, dropped as stale, or moved on), and
// take() returns exactly those: the bag refuses nothing silently, and it
// drops an entry only if dist[v] != d, i.e. dist[v] < d (I3). The frontier's
// order is the bag's slot order, which is hash order rather than the order
// in which a worker's searches handed entries on, so a task's seeds are
// scattered over the graph instead of coming from one wave. That changes
// where the waves of different tasks meet, hence the extra work and the
// statistics, never the result. With tau = 1 or depth = 1, each round is one
// BFS level, as in bfs_vgc.
inline parlay::sequence<Dist>
bfs_vgc_hashbag(const Graph& g, VertexId s, size_t tau,
                BfsVgcStats* stats = nullptr, Dist depth = VGC_DEPTH,
                HashBagStats* bag_stats = nullptr) {
  detail::VgcHashBag fr;
  parlay::sequence<Dist> dist =
      detail::bfs_vgc_with(g, s, {tau, depth}, stats, fr);
  if (bag_stats != nullptr)
    *bag_stats = fr.stats;
  return dist;
}

} // namespace vgc
