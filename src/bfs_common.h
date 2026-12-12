// bfs_common.h
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "die.h"
#include "graph.h"

namespace vgc {

using Dist = int32_t;
inline constexpr Dist UNREACHED = -1;

namespace detail {

// Dies unless s is a vertex of g and every distance fits in Dist. who names
// the BFS function in the message.
inline void check_bfs_args(const Graph& g, VertexId s, const char* who) {
  if (s >= g.n)
    die(std::string(who) + ": source " + std::to_string(s) +
        " is not < n = " + std::to_string(g.n));
  if (g.n > static_cast<size_t>(std::numeric_limits<Dist>::max()))
    die(std::string(who) + ": n = " + std::to_string(g.n) +
        " is too large for Dist");
}

} // namespace detail

} // namespace vgc
