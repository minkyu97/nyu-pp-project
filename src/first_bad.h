// first_bad.h
#pragma once

#include <algorithm>
#include <cstddef>

#include "parlay/monoid.h"
#include "parlay/primitives.h"

namespace vgc::detail {

// Smallest i < n with bad(i), or n if there is none. Evaluates bad(i) for
// every i, in parallel.
template <typename F> size_t first_bad(size_t n, const F& bad) {
  auto idx =
      parlay::delayed_tabulate(n, [&](size_t i) { return bad(i) ? i : n; });
  return std::min(n, parlay::reduce(idx, parlay::minimum<size_t>()));
}

} // namespace vgc::detail
