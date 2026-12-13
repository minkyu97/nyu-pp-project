// source.h
#pragma once

#include <cstdint>
#include <utility>

#include "parlay/monoid.h"
#include "parlay/primitives.h"

#include "graph.h"

namespace vgc {

// The default source of vgc_profile, the rule of bench (max_degree_vertex in
// apps/bench.cpp, which keeps its own copy so that this file does not change
// bench's code): the vertex of highest out-degree, the smallest id among those
// of equal degree. g.n > 0.
inline VertexId max_degree_vertex(const Graph& g) {
  using Pair = std::pair<EdgeId, VertexId>; // (degree, vertex)
  auto better = [](Pair a, Pair b) {
    return a.first != b.first ? (a.first > b.first ? a : b)
                              : (a.second < b.second ? a : b);
  };
  auto pairs = parlay::delayed_tabulate(g.n, [&](size_t v) {
    return Pair{g.degree(static_cast<VertexId>(v)), static_cast<VertexId>(v)};
  });
  return parlay::reduce(pairs, parlay::make_monoid(better, Pair{0, UINT32_MAX}))
      .second;
}

} // namespace vgc
