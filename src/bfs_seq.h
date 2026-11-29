// bfs_seq.h
#pragma once

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "die.h"
#include "graph.h"

namespace vgc {

namespace detail {

// bfs_seq_prefetch look-ahead; tuned on one laptop (Ryzen AI 9 HX 370) only.
inline constexpr size_t queue_ahead = 12; // queue entries
inline constexpr edge_id edge_ahead = 16; // edges

inline void prefetch(const void *p) {
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(p);
#else
  (void)p;
#endif
}

struct bfs_arrays {
  parlay::sequence<dist_t> dist;
  parlay::sequence<vertex_id> queue;
};

// Checks the arguments of a BFS from s and returns its arrays: dist is
// unreached except dist[s] = 0, and the queue has room for n vertices and
// holds s at the front.
inline bfs_arrays bfs_init(const graph &g, vertex_id s, const char *who) {
  if (s >= g.n)
    die(std::string(who) + ": source " + std::to_string(s) +
        " is not < n = " + std::to_string(g.n));
  if (g.n > static_cast<size_t>(std::numeric_limits<dist_t>::max()))
    die(std::string(who) + ": n = " + std::to_string(g.n) +
        " is too large for dist_t");

  // sequence(n, x) would fill in parallel; the baseline stays sequential.
  bfs_arrays a{parlay::sequence<dist_t>::uninitialized(g.n),
               parlay::sequence<vertex_id>::uninitialized(g.n)};
  std::fill(a.dist.begin(), a.dist.end(), unreached);
  a.dist[s] = 0;
  a.queue[0] = s;
  return a;
}

} // namespace detail

// Single-threaded queue-based BFS from s; the baseline for every parallel
// variant. Returns dist of length g.n: dist[v] is the number of hops on a
// shortest path from s to v, or unreached.
inline parlay::sequence<dist_t> bfs_seq(const graph &g, vertex_id s) {
  detail::bfs_arrays a = detail::bfs_init(g, s, "bfs_seq");
  const edge_id *off = g.offsets.data();
  const vertex_id *adj = g.edges.data();
  dist_t *d = a.dist.data();
  vertex_id *q = a.queue.data();

  for (size_t head = 0, tail = 1; head < tail;) {
    vertex_id u = q[head++];
    dist_t du = d[u] + 1;
    for (edge_id e = off[u], end = off[u + 1]; e < end; e++) {
      vertex_id v = adj[e];
      if (d[v] == unreached) {
        d[v] = du;
        q[tail++] = v;
      }
    }
  }
  return std::move(a.dist);
}

// Same result as bfs_seq, but prefetches what the vertices a few queue
// entries ahead will need, so that the cache misses bfs_seq takes one after
// another (offsets, then adjacency, then dist) overlap. A queued vertex
// gets its offsets entry prefetched at distance 2 * queue_ahead from the
// head, its dist entry and first adjacency line at queue_ahead, and the dist
// entries of its first edge_ahead neighbors at queue_ahead / 2; a stage is
// skipped while the queue is shorter than its distance. The edge loop
// prefetches the dist entries of the remaining neighbors edge_ahead edges
// ahead.
inline parlay::sequence<dist_t> bfs_seq_prefetch(const graph &g,
                                                 vertex_id s) {
  using detail::edge_ahead;
  using detail::prefetch;
  constexpr size_t far = 2 * detail::queue_ahead, mid = detail::queue_ahead,
                   near = detail::queue_ahead / 2;
  detail::bfs_arrays a = detail::bfs_init(g, s, "bfs_seq_prefetch");
  const edge_id *off = g.offsets.data();
  const vertex_id *adj = g.edges.data();
  dist_t *d = a.dist.data();
  vertex_id *q = a.queue.data();

  for (size_t head = 0, tail = 1; head < tail; head++) {
    if (head + far < tail)
      prefetch(off + q[head + far]);
    if (head + mid < tail) {
      vertex_id w = q[head + mid];
      prefetch(d + w);
      prefetch(adj + off[w]);
    }
    if (head + near < tail) {
      vertex_id w = q[head + near];
      for (edge_id e = off[w], end = std::min(e + edge_ahead, off[w + 1]);
           e < end; e++)
        prefetch(d + adj[e]);
    }

    vertex_id u = q[head];
    dist_t du = d[u] + 1;
    for (edge_id e = off[u], end = off[u + 1]; e < end; e++) {
      if (e + edge_ahead < end)
        prefetch(d + adj[e + edge_ahead]);
      vertex_id v = adj[e];
      if (d[v] == unreached) {
        d[v] = du;
        q[tail++] = v;
      }
    }
  }
  return std::move(a.dist);
}

} // namespace vgc
