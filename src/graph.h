// graph.h
#pragma once

#include <cstddef>
#include <cstdint>

#include "parlay/sequence.h"

namespace vgc {

using VertexId = uint32_t;
using EdgeId = uint64_t;

// Directed graph in CSR form: the out-neighbors of v are
// edges[offsets[v] .. offsets[v + 1]). Move-only; use clone() to copy.
struct Graph {
  size_t n = 0;
  size_t m = 0;
  parlay::sequence<EdgeId> offsets = {0};
  parlay::sequence<VertexId> edges;

  Graph() = default;
  Graph(const Graph&) = delete;
  Graph& operator=(const Graph&) = delete;
  Graph(Graph&&) noexcept = default;
  Graph& operator=(Graph&&) noexcept = default;

  Graph clone() const {
    Graph g;
    g.n = n;
    g.m = m;
    g.offsets = offsets;
    g.edges = edges;
    return g;
  }

  EdgeId degree(VertexId v) const { return offsets[v + 1] - offsets[v]; }

  auto neighbors(VertexId v) const {
    return edges.cut(offsets[v], offsets[v + 1]);
  }
};

} // namespace vgc
