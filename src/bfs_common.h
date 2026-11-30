// bfs_common.h
#pragma once

#include <cstdint>

namespace vgc {

using Dist = int32_t;
inline constexpr Dist UNREACHED = -1;

// Entry type of a reachability output, parlay::sequence<Reach>: reach[v] is
// true iff v is reachable from the source. A plain one-byte bool; parallel
// code that sets entries concurrently must use atomic operations on it, such
// as the GCC __atomic builtins (C++17 has no std::atomic_ref).
using Reach = bool;

} // namespace vgc
