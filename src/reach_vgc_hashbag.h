// reach_vgc_hashbag.h
//
// reach_vgc (reach_vgc.h) with the next frontier in a hash bag (hash_bag.h)
// instead of per-worker buffers: the proposal's stretch goal. The rounds and
// local searches are reach_vgc's own code (detail::reach_vgc_run and
// detail::local_search), instantiated with the frontier policy ReachHashBag.
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "parlay/primitives.h"
#include "parlay/sequence.h"
#include "parlay/slice.h"

#include "bfs_common.h"
#include "die.h"
#include "graph.h"
#include "hash_bag.h"
#include "reach_vgc.h"

namespace vgc {

namespace detail {

// What local_search's w.next.push_back(x) and w.next.insert(w.next.end(),
// first, last) do in a ReachBagWorker: insert into the bag, and append to the
// spill buffer whatever the bag refuses, counting it in `refused`.
class ReachBagNext {
public:
  struct End {}; // the position of insert; there is only the end
  HashBag<VertexId>* bag = nullptr;
  std::vector<VertexId>* spill = nullptr;
  size_t refused = 0;

  void push_back(VertexId x) {
    if (!bag->insert(x)) {
      spill->push_back(x);
      refused++;
    }
  }
  End end() const { return {}; }
  template <typename It> void insert(End, It first, It last) {
    for (; first != last; ++first)
      push_back(*first);
  }
};

// A worker of reach_vgc_hashbag: ReachWorker, whose next is the spill buffer,
// with a `next` that local_search fills, hiding ReachWorker::next.
//
// Code that reaches a ReachBagWorker as a ReachWorker& (reach_vgc_run's
// loops over workers do, for other members) and writes w.next there would
// bypass the bag and write the spill buffer. That cannot go wrong silently:
// take() returns the spill buffers too, so the frontier stays right, and it
// dies if a spill buffer holds more than its sink's `refused`.
struct ReachBagWorker : ReachWorker {
  ReachBagNext next;
};

// The frontier policy of reach_vgc_run (see ReachBuffers) with a hash bag.
// The bag's capacity is n by default: every vertex but s is claimed once in
// the whole run (reach_claim) and put into the next frontier at most once,
// so at most n - 1 vertices go into the bag in a round, and the bag
// practically never refuses one (hash_bag.h: below capacity() keys, only a
// run of LAST_PROBES full slots in the last chunk, at load about 1/2, makes
// it refuse). Tests set a smaller capacity, and first_chunk, to make it
// refuse and grow. The vertices it refuses go to the worker's spill buffer
// (ReachWorker::next), so take() returns every vertex added, each once,
// whatever the capacity: the bag's and the spill buffers' contents. A
// refusal costs time, never exactness.
struct ReachHashBag {
  using Worker = ReachBagWorker;
  static constexpr const char* SOURCE_ERROR = "reach_vgc_hashbag: source ";
  static constexpr const char* TAU_ERROR =
      "reach_vgc_hashbag: tau must be at least 1";
  size_t capacity = 0; // 0: n
  size_t first_chunk = HashBag<VertexId>::FIRST_CHUNK;
  HashBagStats stats;
  std::unique_ptr<HashBag<VertexId>> bag;

  void init(const Graph& g, std::vector<Worker>& workers) {
    bag = std::make_unique<HashBag<VertexId>>(capacity == 0 ? g.n : capacity,
                                              first_chunk);
    for (Worker& w : workers)
      w.next = {bag.get(), &w.ReachWorker::next};
  }

  parlay::sequence<VertexId> take(std::vector<Worker>& workers) {
    stats.slots_scanned += bag->slots_in_use();
    parlay::sequence<VertexId> next = bag->extract();
    size_t spilled = 0;
    for (Worker& w : workers) {
      if (w.ReachWorker::next.size() != w.next.refused)
        die("reach_vgc_hashbag: a spill buffer holds " +
            std::to_string(w.ReachWorker::next.size()) + " vertices, not the " +
            std::to_string(w.next.refused) +
            " the bag refused: code wrote ReachWorker::next directly");
      spilled += w.next.refused;
      w.next.refused = 0;
    }
    if (spilled == 0)
      return next;
    stats.spilled += spilled;
    auto parts = parlay::tabulate(workers.size() + 1, [&](size_t i) {
      const VertexId* p = next.data();
      size_t k = next.size();
      if (i > 0) {
        p = workers[i - 1].ReachWorker::next.data();
        k = workers[i - 1].ReachWorker::next.size();
      }
      return parlay::make_slice(p, p + k);
    });
    parlay::sequence<VertexId> all = parlay::flatten(parts);
    for (Worker& w : workers)
      w.ReachWorker::next.clear();
    return all;
  }
};

} // namespace detail

// reach_vgc (same arguments, result and statistics) with the next frontier
// in a hash bag: the local searches insert the vertices they hand on into one
// HashBag, which is packed into the frontier after each round. Dies, as
// "reach_vgc_hashbag: ...", if s is not a vertex or tau is 0. If bag_stats is
// not null, *bag_stats is set to what the bag did.
//
// Correctness: reach_vgc's argument (reach_vgc.h) holds unchanged, since it
// uses only that the container returns, after each round, every vertex put
// into it during the round (detail::ReachHashBag). The frontier's order is
// the bag's slot order, not the order of the workers' buffers; the order of
// a frontier affects the schedule and the statistics, never the result. As
// in reach_vgc, tau = 1 gives the BFS levels as frontiers.
inline parlay::sequence<Reach>
reach_vgc_hashbag(const Graph& g, VertexId s, size_t tau,
                  ReachStats* stats = nullptr,
                  HashBagStats* bag_stats = nullptr) {
  detail::ReachHashBag fr;
  parlay::sequence<Reach> reach = detail::reach_vgc_run(g, s, tau, stats, fr);
  if (bag_stats != nullptr)
    *bag_stats = fr.stats;
  return reach;
}

} // namespace vgc
