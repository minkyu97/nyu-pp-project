// checker.h
//
// Checks of BFS and reachability outputs, independent of the code that
// computes them. Each returns "" if the output is correct, else a description
// of the first problem found, like graph_error(). The O(n + m) passes run in
// parallel.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "parlay/monoid.h"
#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "first_bad.h"
#include "graph.h"

namespace vgc {

namespace detail {

// Edges per task in the edge pass of bfs_error.
inline constexpr EdgeId CHECK_BLOCK = 4096;

// The vertex u with off[u] <= e < off[u + 1], for CSR offsets off of n
// vertices and an edge e < off[n].
inline size_t edge_source(const EdgeId* off, size_t n, EdgeId e) {
  return static_cast<size_t>(std::upper_bound(off, off + n + 1, e) - off) - 1;
}

inline std::string show_dist(Dist d) {
  return d == UNREACHED ? "UNREACHED" : std::to_string(d);
}

} // namespace detail

// "" if got and want have the same length and entries, else the first
// difference.
inline std::string dist_mismatch(const parlay::sequence<Dist>& got,
                                 const parlay::sequence<Dist>& want) {
  auto s = [](uint64_t x) { return std::to_string(x); };
  size_t n = want.size();
  if (got.size() != n)
    return "dist has length " + s(got.size()) + ", expected " + s(n);
  size_t v = detail::first_bad(n, [&](size_t i) { return got[i] != want[i]; });
  if (v < n)
    return "dist[" + s(v) + "] = " + detail::show_dist(got[v]) + ", expected " +
           detail::show_dist(want[v]);
  return "";
}

// "" if reach has the length of dist and reach[v] is 1 where dist[v] !=
// UNREACHED and 0 elsewhere, else the first difference; a value other than 0
// and 1 is a difference too. dist is a BFS output that is known to be
// correct, from the same source.
inline std::string reach_mismatch(const parlay::sequence<Reach>& reach,
                                  const parlay::sequence<Dist>& dist) {
  auto s = [](uint64_t x) { return std::to_string(x); };
  size_t n = dist.size();
  if (reach.size() != n)
    return "reach has length " + s(reach.size()) + ", expected " + s(n) +
           " (the length of dist)";
  size_t v = detail::first_bad(n, [&](size_t i) {
    return reach[i] != static_cast<Reach>(dist[i] != UNREACHED);
  });
  if (v == n)
    return "";
  std::string at = "reach[" + s(v) + "] = " + s(reach[v]);
  if (reach[v] > 1)
    return at + " is neither 0 nor 1";
  return at + ", but dist[" + s(v) + "] = " + detail::show_dist(dist[v]);
}

// "" iff dist is the BFS distance array of g from s, checked without a BFS.
// g must be a valid graph (graph_error(g) is ""). Write h(v) for the number
// of hops from s to v and r(v) for dist[v] >= 0. The checks, in the order in
// which a failure is reported (within one, the smallest vertex or edge index):
//   (0) s < n and dist has length n;
//   (1) no entry is below UNREACHED, and dist[v] == 0 iff v == s;
//   (2) every edge (u, v) with r(u) has r(v) and dist[v] <= dist[u] + 1;
//   (3) every v != s with r(v) has an in-edge (u, v) with
//       dist[u] == dist[v] - 1.
// The BFS distances satisfy them: (2) is the triangle inequality, and the
// last edge of a shortest path to v gives (3). Conversely, if they hold:
//   - every reachable v has r(v) and dist[v] <= h(v), by induction along a
//     shortest path s = v0, .., vk: dist[v0] = 0 by (1), and (2) on the edge
//     (vi, vi+1) carries r(vi) and dist[vi] <= i over to vi+1;
//   - every v with r(v) is reachable with h(v) <= dist[v], by induction on
//     d = dist[v]: for d = 0, v = s by (1); for d > 0, v != s by (1), and (3)
//     gives an in-edge (u, v) with dist[u] = d - 1 >= 0, so h(u) <= d - 1.
// So r(v) iff v is reachable, and then dist[v] = h(v); by (1), every other
// entry is UNREACHED. (3) is checked in the same parallel pass over the edges
// as (2), by marking the target of every edge (u, v) with dist[u] + 1 ==
// dist[v]; the marks are relaxed atomic stores, so marks of one vertex from
// several tasks do not race.
inline std::string bfs_error(const Graph& g, VertexId s,
                             const parlay::sequence<Dist>& dist) {
  auto str = [](uint64_t x) { return std::to_string(x); };
  const size_t n = g.n;
  const EdgeId m = g.m;
  if (s >= n)
    return "source " + str(s) + " is not < n = " + str(n);
  if (dist.size() != n)
    return "dist has length " + str(dist.size()) + ", expected n = " + str(n);
  auto at = [&](size_t v) {
    return "dist[" + str(v) + "] = " + detail::show_dist(dist[v]);
  };

  size_t v = detail::first_bad(n, [&](size_t i) {
    return dist[i] < UNREACHED || (dist[i] == 0) != (i == s);
  });
  if (v < n) {
    if (dist[v] < UNREACHED)
      return at(v) + " is below UNREACHED = " + std::to_string(UNREACHED);
    if (v == s)
      return at(v) + " at the source, expected 0";
    return at(v) + ", but " + str(v) + " is not the source " + str(s);
  }

  // Blocks of edges rather than of vertices, so that the edges of a vertex of
  // large degree are split among tasks.
  parlay::sequence<std::atomic<bool>> has_parent(n);
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  const size_t blocks = (m + detail::CHECK_BLOCK - 1) / detail::CHECK_BLOCK;
  auto first_in_block = parlay::sequence<EdgeId>::uninitialized(blocks);
  parlay::parallel_for(
      0, blocks,
      [&](size_t b) {
        EdgeId lo = b * detail::CHECK_BLOCK;
        EdgeId hi = std::min(m, lo + detail::CHECK_BLOCK);
        first_in_block[b] = m;
        size_t u = detail::edge_source(off, n, lo);
        for (EdgeId e = lo; e < hi; u++) {
          int64_t du = dist[u];
          for (EdgeId end = std::min(hi, off[u + 1]); e < end; e++) {
            VertexId w = adj[e];
            int64_t dw = dist[w];
            if (du >= 0 && (dw < 0 || dw > du + 1)) {
              first_in_block[b] = e;
              return;
            }
            if (du + 1 == dw && !has_parent[w].load(std::memory_order_relaxed))
              has_parent[w].store(true, std::memory_order_relaxed);
          }
        }
      },
      1);
  EdgeId e = parlay::reduce(first_in_block, parlay::minimum<EdgeId>());
  if (e < m) {
    size_t u = detail::edge_source(off, n, e);
    VertexId w = adj[e];
    std::string edge =
        "edge " + str(e) + " (" + str(u) + " -> " + str(w) + "): ";
    if (dist[w] < 0)
      return edge + at(u) + ", but " + at(w);
    return edge + at(w) + " > dist[" + str(u) +
           "] + 1 = " + std::to_string(int64_t{dist[u]} + 1);
  }

  v = detail::first_bad(n, [&](size_t i) {
    return i != s && dist[i] >= 0 &&
           !has_parent[i].load(std::memory_order_relaxed);
  });
  if (v < n)
    return at(v) + ", but no in-edge of " + str(v) +
           " comes from a vertex at distance " +
           std::to_string(int64_t{dist[v]} - 1);
  return "";
}

} // namespace vgc
