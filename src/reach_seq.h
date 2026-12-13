// reach_seq.h
//
// The sequential reachability baseline, reach_seq: bfs_seq (bfs_seq.h) with a
// byte flag in place of the distance.
#pragma once

#include <algorithm>
#include <cstddef>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "graph.h"

namespace vgc {

// The vertices reachable from s: reach[v] is 1 if v is reachable from s and 0
// if not. The sequential baseline of the reachability implementations
// (reach_frontier, reach_vgc): bfs_seq (bfs_seq.h) with a byte flag in place
// of the distance, the same queue and the same order of visits, so that the
// two differ only in their output; keep them in step. There is no prefetching
// variant. Dies if s is not a vertex; unlike bfs_seq, n need not fit in Dist.
inline parlay::sequence<Reach> reach_seq(const Graph& g, VertexId s) {
  detail::check_source(g, s, "reach_seq");
  // sequence(n, x) would fill in parallel; the baseline stays sequential.
  auto reach = parlay::sequence<Reach>::uninitialized(g.n);
  auto queue = parlay::sequence<VertexId>::uninitialized(g.n);
  std::fill(reach.begin(), reach.end(), Reach{0});
  reach[s] = 1;
  queue[0] = s;
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  Reach* r = reach.data();
  VertexId* q = queue.data();

  for (size_t head = 0, tail = 1; head < tail;) {
    VertexId u = q[head++];
    for (EdgeId e = off[u], end = off[u + 1]; e < end; e++) {
      VertexId v = adj[e];
      if (r[v] == 0) {
        r[v] = 1;
        q[tail++] = v;
      }
    }
  }
  return reach;
}

} // namespace vgc
