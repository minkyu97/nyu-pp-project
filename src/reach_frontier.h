// reach_frontier.h
//
// Round-synchronous parallel reachability: bfs_frontier with a byte claim
// (reach_claim) in place of the distance claim, so that it differs from
// bfs_frontier only in its output, as reach_seq differs from bfs_seq. It is
// the frontier baseline that reach_vgc is compared with.
#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_frontier.h"
#include "graph.h"
#include "profile_hooks.h"

namespace vgc {

// The vertices reachable from s in g: reach[v] is 1 if v is reachable and 0
// if not. In round r, every out-edge (u, v) of the frontier is examined in
// parallel; v joins the next frontier if this edge is the one that sets
// reach[v] from 0 to 1 (reach_claim: one winner per vertex), and the next
// frontier is packed from an edge buffer laid out by a prefix sum of the
// frontier's out-degrees, exactly as in bfs_frontier. The frontier of round
// r is the set of vertices at distance r, so the statistics are those of
// bfs_frontier from the same source: rounds is the number of BFS levels and
// edges_examined the sum of the out-degrees of the reached vertices. Dies if
// s is not a vertex; unlike bfs_frontier, n need not fit in Dist. If stats is
// not null, *stats is overwritten with the statistics of the run, keeping
// keep_sizes.
inline parlay::sequence<Reach> reach_frontier(const Graph& g, VertexId s,
                                              BfsStats* stats = nullptr) {
  // Never a vertex: a valid graph has n <= UINT32_MAX (graph_error), so its
  // vertices are below UINT32_MAX = NO_VERTEX.
  using detail::NO_VERTEX;
  detail::check_source(g, s, "reach_frontier");
  parlay::sequence<Reach> reach(g.n, Reach{0});
  reach[s] = 1;
  Reach* r = reach.data();
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();

  BfsStats st;
  st.keep_sizes = stats != nullptr && stats->keep_sizes;
  parlay::sequence<VertexId> frontier(1, s);
  while (!frontier.empty()) {
    VGC_PROFILE_ROUND(st.rounds);
    auto [pos, total] = detail::frontier_offsets(g, frontier);
    auto slots = parlay::sequence<VertexId>::uninitialized(total);
    const VertexId* f = frontier.data();
    const EdgeId* p = pos.data();
    VertexId* out = slots.data();
    // Captures by value, as in bfs_frontier.
    parlay::parallel_for(0, frontier.size(),
                         [off, f, p, adj, out, r](size_t i) {
                           EdgeId first = off[f[i]];
                           const VertexId* a = adj + first;
                           VertexId* o = out + p[i];
                           parlay::parallel_for(
                               0, off[f[i] + 1] - first,
                               [a, o, r](size_t j) {
                                 VertexId v = a[j];
                                 o[j] = reach_claim(r + v) ? v : NO_VERTEX;
                               },
                               detail::EDGE_GRAIN);
                         });

    st.rounds++;
    st.max_frontier = std::max(st.max_frontier, frontier.size());
    st.frontier_total += frontier.size();
    st.edges_examined += total;
    if (st.keep_sizes)
      st.frontier_sizes.push_back(frontier.size());
    frontier = parlay::filter(slots, [](VertexId v) { return v != NO_VERTEX; });
  }
  VGC_PROFILE_ROUND(st.rounds);
  if (stats != nullptr)
    *stats = std::move(st);
  return reach;
}

} // namespace vgc
