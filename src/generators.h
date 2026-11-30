// generators.h
//
// Graphs with an exactly known diameter, for BFS on large-diameter inputs.
// Neighbor lists are sorted ascending, without duplicates or self-loops.
// directed = true keeps only the edges u -> v with u < v.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "parlay/parallel.h"
#include "parlay/sequence.h"

#include "die.h"
#include "graph.h"

namespace vgc {

namespace detail {

constexpr size_t max_vertices = std::numeric_limits<vertex_id>::max();

// Sum of the out-degrees of vertices 0 .. i - 1 of the path 0 - 1 - ... -
// (len - 1), where 1 <= len and i <= len.
inline uint64_t path_prefix(uint64_t i, uint64_t len, bool directed) {
  uint64_t fwd = std::min(i, len - 1);
  return directed ? fwd : fwd + (i > 0 ? i - 1 : 0);
}

// rows * cols <= max_vertices, without overflow.
inline bool grid_fits(size_t rows, size_t cols) {
  return rows == 0 || cols <= max_vertices / rows;
}

// Number of edges of a nonempty grid that fits.
inline edge_id grid_edges(size_t rows, size_t cols, bool directed) {
  return rows * path_prefix(cols, cols, directed) +
         cols * path_prefix(rows, rows, directed);
}

// Index of the first out-edge of vertex (r, c), r < rows and c < cols.
// Horizontal and vertical edges each form disjoint paths, so the edges before
// (r, c) are those of r full rows, the vertical edges of the first r vertices
// of every column, and those of (r, 0) .. (r, c - 1).
inline edge_id grid_offset(size_t r, size_t c, size_t rows, size_t cols,
                           bool directed) {
  auto prefix = [&](size_t i, size_t len) {
    return path_prefix(i, len, directed);
  };
  edge_id vdeg = prefix(r + 1, rows) - prefix(r, rows);
  return r * prefix(cols, cols) + cols * prefix(r, rows) + prefix(c, cols) +
         c * vdeg;
}

} // namespace detail

// rows x cols grid, vertex r * cols + c, 4-neighborhood. Directed keeps only
// the edges to the right and down. The eccentricity of vertex 0 is
// rows + cols - 2, which is also the diameter of the symmetric grid.
inline graph grid(size_t rows, size_t cols, bool directed = false) {
  if (!detail::grid_fits(rows, cols))
    die("grid: " + std::to_string(rows) + " x " + std::to_string(cols) +
        " vertices exceed the 32-bit vertex id range");
  graph g;
  g.n = rows * cols;
  if (g.n == 0)
    return g;
  g.m = detail::grid_edges(rows, cols, directed);
  g.offsets = parlay::sequence<edge_id>::uninitialized(g.n + 1);
  g.edges = parlay::sequence<vertex_id>::uninitialized(g.m);
  g.offsets[g.n] = g.m;
  parlay::parallel_for(0, g.n, [&](size_t v) {
    size_t r = v / cols, c = v % cols;
    edge_id e = detail::grid_offset(r, c, rows, cols, directed);
    g.offsets[v] = e;
    auto put = [&](size_t u) { g.edges[e++] = static_cast<vertex_id>(u); };
    if (!directed && r > 0)
      put(v - cols);
    if (!directed && c > 0)
      put(v - 1);
    if (c + 1 < cols)
      put(v + 1);
    if (r + 1 < rows)
      put(v + cols);
  });
  return g;
}

// Path 0 - 1 - ... - (n - 1), i.e. the 1 x n grid. Directed keeps only the
// edges i -> i + 1. Diameter n - 1.
inline graph chain(size_t n, bool directed = false) {
  if (!detail::grid_fits(1, n))
    die("chain: n = " + std::to_string(n) +
        " exceeds the 32-bit vertex id range");
  return grid(1, n, directed);
}

} // namespace vgc
