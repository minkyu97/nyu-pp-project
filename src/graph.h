// graph.h
#pragma once

#include <cstddef>
#include <cstdint>

#include "parlay/sequence.h"

namespace vgc {

using vertex_id = uint32_t;
using edge_id = uint64_t;

// Directed graph in CSR form: the out-neighbors of v are
// edges[offsets[v] .. offsets[v + 1]). Move-only; use clone() to copy.
struct graph {
  size_t n = 0;
  size_t m = 0;
  parlay::sequence<edge_id> offsets = {0};
  parlay::sequence<vertex_id> edges;

  graph() = default;
  graph(const graph &) = delete;
  graph &operator=(const graph &) = delete;
  graph(graph &&) noexcept = default;
  graph &operator=(graph &&) noexcept = default;

  graph clone() const {
    graph g;
    g.n = n;
    g.m = m;
    g.offsets = offsets;
    g.edges = edges;
    return g;
  }

  edge_id degree(vertex_id v) const { return offsets[v + 1] - offsets[v]; }

  auto neighbors(vertex_id v) const {
    return edges.cut(offsets[v], offsets[v + 1]);
  }
};

} // namespace vgc
