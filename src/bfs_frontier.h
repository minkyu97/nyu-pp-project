// bfs_frontier.h
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "graph.h"

namespace vgc {

// What a bfs_frontier run did. Round r expands the frontier of the vertices
// at distance r, so rounds is the largest distance plus one, the frontier
// sizes add up to the number of vertices reached, and edges_examined is the
// sum of their out-degrees.
struct BfsStats {
  size_t rounds = 0;
  size_t max_frontier = 0;
  size_t frontier_total = 0; // sum of the frontier sizes
  EdgeId edges_examined = 0; // sum of the frontier out-degrees
  bool keep_sizes = false;   // set by the caller to fill frontier_sizes
  std::vector<size_t> frontier_sizes; // frontier size of each round
};

namespace detail {

// Marks the slots of the edge buffer whose neighbor was not claimed. Never a
// vertex, since check_bfs_args bounds n by the largest Dist.
inline constexpr VertexId NO_VERTEX = std::numeric_limits<VertexId>::max();

// Out-edges of one frontier vertex that one task scans sequentially. With
// ParlayLib's default (0), parallel_for times its first iterations, which
// costs more than the 2 to 4 out-edges of a road network vertex: 2.7x slower
// on roadNet-CA at 1 thread. 64 to 4096 measured the same.
inline constexpr long EDGE_GRAIN = 1024;

// Exclusive prefix sum of the out-degrees of the frontier vertices, i.e. where
// each one's out-edges start in the round's edge buffer, and its total.
inline std::pair<parlay::sequence<EdgeId>, EdgeId>
frontier_offsets(const Graph& g, const parlay::sequence<VertexId>& frontier) {
  auto pos = parlay::tabulate(frontier.size(),
                              [&](size_t i) { return g.degree(frontier[i]); });
  EdgeId total = parlay::scan_inplace(pos);
  return {std::move(pos), total};
}

} // namespace detail

// Round-synchronous parallel BFS from s, with the same result as bfs_seq. In
// round r, every out-edge (u, v) of the frontier is examined in parallel; v
// joins the next frontier if this edge is the one that changes dist[v] from
// UNREACHED to r + 1 (compare-and-swap), and the next frontier is packed from
// an edge buffer laid out by a prefix sum of the frontier's out-degrees.
// If stats is not null, *stats is overwritten with the statistics of the run,
// keeping keep_sizes.
inline parlay::sequence<Dist> bfs_frontier(const Graph& g, VertexId s,
                                           BfsStats* stats = nullptr) {
  using detail::NO_VERTEX;
  detail::check_bfs_args(g, s, "bfs_frontier");
  parlay::sequence<Dist> dist(g.n, UNREACHED);
  dist[s] = 0;
  // In place of C++20's std::atomic_ref.
  static_assert(sizeof(std::atomic<Dist>) == sizeof(Dist) &&
                alignof(std::atomic<Dist>) == alignof(Dist) &&
                std::atomic<Dist>::is_always_lock_free);
  auto* d = reinterpret_cast<std::atomic<Dist>*>(dist.data());
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();

  BfsStats st;
  st.keep_sizes = stats != nullptr && stats->keep_sizes;
  parlay::sequence<VertexId> frontier(1, s);
  for (Dist r = 0; !frontier.empty(); r++) {
    auto [pos, total] = detail::frontier_offsets(g, frontier);
    auto slots = parlay::sequence<VertexId>::uninitialized(total);
    const VertexId* f = frontier.data();
    const EdgeId* p = pos.data();
    VertexId* out = slots.data();
    Dist next = r + 1;
    // Captures by value: with [&], each CAS reloads them through references.
    parlay::parallel_for(
        0, frontier.size(), [off, f, p, adj, out, d, next](size_t i) {
          EdgeId first = off[f[i]];
          const VertexId* a = adj + first;
          VertexId* o = out + p[i];
          parlay::parallel_for(
              0, off[f[i] + 1] - first,
              [a, o, d, next](size_t j) {
                VertexId v = a[j];
                Dist old = UNREACHED;
                bool won = d[v].load(std::memory_order_relaxed) == UNREACHED &&
                           d[v].compare_exchange_strong(
                               old, next, std::memory_order_relaxed);
                o[j] = won ? v : NO_VERTEX;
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
  if (stats != nullptr)
    *stats = std::move(st);
  return dist;
}

} // namespace vgc
