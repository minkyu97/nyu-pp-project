// graph_testing.h
//
// Test helpers for vgc::Graph, apart from testing.h so that tests without
// graphs do not include ParlayLib.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#include "graph.h"

namespace vgc::testing {

// True if got and want have the same n, m, offsets and edges. Otherwise prints
// the first difference, as a note to the check that fails.
inline bool same_graph(const Graph& got, const Graph& want,
                       const std::string& what) {
  auto s = [](uint64_t x) { return std::to_string(x); };
  auto first_diff = [&](const auto& a, const auto& b, const char* name) {
    if (a.size() != b.size())
      return std::string(name) + " has length " + s(a.size()) + ", expected " +
             s(b.size());
    auto [p, q] = std::mismatch(a.begin(), a.end(), b.begin());
    if (p == a.end())
      return std::string();
    return std::string(name) + "[" + s(static_cast<uint64_t>(p - a.begin())) +
           "] = " + s(*p) + ", expected " + s(*q);
  };
  std::string diff;
  if (got.n != want.n)
    diff = "n = " + s(got.n) + ", expected " + s(want.n);
  else if (got.m != want.m)
    diff = "m = " + s(got.m) + ", expected " + s(want.m);
  else
    diff = first_diff(got.offsets, want.offsets, "offsets");
  if (diff.empty())
    diff = first_diff(got.edges, want.edges, "edges");
  if (diff.empty())
    return true;
  fflush(stdout);
  fprintf(stderr, "  %s: graphs differ: %s\n", what.c_str(), diff.c_str());
  return false;
}

} // namespace vgc::testing
