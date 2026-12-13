// bfs_seq.h
#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "graph.h"

namespace vgc {

namespace detail {

// bfs_seq_prefetch look-ahead; tuned on one laptop (Ryzen AI 9 HX 370) only.
inline constexpr size_t QUEUE_AHEAD = 12; // queue entries
inline constexpr EdgeId EDGE_AHEAD = 16;  // edges

inline void prefetch(const void* p) {
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p);
#else
  (void)p;
#endif
}

struct BfsArrays {
  parlay::sequence<Dist> dist;
  parlay::sequence<VertexId> queue;
};

// Checks the arguments of a BFS from s and returns its arrays: dist is
// UNREACHED except dist[s] = 0, and the queue has room for n vertices and
// holds s at the front.
inline BfsArrays bfs_init(const Graph& g, VertexId s, const char* who) {
  check_bfs_args(g, s, who);

  // sequence(n, x) would fill in parallel; the baseline stays sequential.
  BfsArrays a{parlay::sequence<Dist>::uninitialized(g.n),
              parlay::sequence<VertexId>::uninitialized(g.n)};
  std::fill(a.dist.begin(), a.dist.end(), UNREACHED);
  a.dist[s] = 0;
  a.queue[0] = s;
  return a;
}

} // namespace detail

// Single-threaded queue-based BFS from s; the baseline for every parallel
// variant. Returns dist of length g.n: dist[v] is the number of hops on a
// shortest path from s to v, or UNREACHED.
inline parlay::sequence<Dist> bfs_seq(const Graph& g, VertexId s) {
  detail::BfsArrays a = detail::bfs_init(g, s, "bfs_seq");
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  Dist* d = a.dist.data();
  VertexId* q = a.queue.data();

  for (size_t head = 0, tail = 1; head < tail;) {
    VertexId u = q[head++];
    Dist du = d[u] + 1;
    for (EdgeId e = off[u], end = off[u + 1]; e < end; e++) {
      VertexId v = adj[e];
      if (d[v] == UNREACHED) {
        d[v] = du;
        q[tail++] = v;
      }
    }
  }
  return std::move(a.dist);
}

// The vertices reachable from s: reach[v] is 1 if v is reachable from s and 0
// if not. The sequential baseline of the reachability implementations
// (reach_frontier, reach_vgc): bfs_seq with a byte flag in place of the
// distance, the same queue and the same order of visits, so that the two
// differ only in their output. There is no prefetching variant. Dies if s is
// not a vertex; unlike bfs_seq, n need not fit in Dist.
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

// Same result as bfs_seq, but prefetches what the vertices a few queue
// entries ahead will need, so that the cache misses bfs_seq takes one after
// another (offsets, then adjacency, then dist) overlap. A queued vertex
// gets its offsets entry prefetched at distance 2 * QUEUE_AHEAD from the
// head, its dist entry and first adjacency line at QUEUE_AHEAD, and the dist
// entries of its first EDGE_AHEAD neighbors at QUEUE_AHEAD / 2; a stage is
// skipped while the queue is shorter than its distance. The edge loop
// prefetches the dist entries of the remaining neighbors EDGE_AHEAD edges
// ahead.
inline parlay::sequence<Dist> bfs_seq_prefetch(const Graph& g, VertexId s) {
  using detail::EDGE_AHEAD;
  using detail::prefetch;
  constexpr size_t far = 2 * detail::QUEUE_AHEAD, mid = detail::QUEUE_AHEAD,
                   near = detail::QUEUE_AHEAD / 2;
  detail::BfsArrays a = detail::bfs_init(g, s, "bfs_seq_prefetch");
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  Dist* d = a.dist.data();
  VertexId* q = a.queue.data();

  for (size_t head = 0, tail = 1; head < tail; head++) {
    if (head + far < tail)
      prefetch(off + q[head + far]);
    if (head + mid < tail) {
      VertexId w = q[head + mid];
      prefetch(d + w);
      prefetch(adj + off[w]);
    }
    if (head + near < tail) {
      VertexId w = q[head + near];
      for (EdgeId e = off[w], end = std::min(e + EDGE_AHEAD, off[w + 1]);
           e < end; e++)
        prefetch(d + adj[e]);
    }

    VertexId u = q[head];
    Dist du = d[u] + 1;
    for (EdgeId e = off[u], end = off[u + 1]; e < end; e++) {
      if (e + EDGE_AHEAD < end)
        prefetch(d + adj[e + EDGE_AHEAD]);
      VertexId v = adj[e];
      if (d[v] == UNREACHED) {
        d[v] = du;
        q[tail++] = v;
      }
    }
  }
  return std::move(a.dist);
}

} // namespace vgc
