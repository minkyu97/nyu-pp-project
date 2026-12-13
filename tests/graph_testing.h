// graph_testing.h
//
// Test helpers for vgc::Graph, apart from testing.h so that tests without
// graphs do not include ParlayLib.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "graph.h"
#include "graph_io.h"
#include "testing.h"

namespace vgc::testing {

using EdgeList = std::vector<std::pair<VertexId, VertexId>>;

// CSR graph with the edges of es; each vertex keeps its out-edges in the
// order they appear in es.
inline Graph from_edges(size_t n, const EdgeList& es) {
  Graph g;
  g.n = n;
  g.m = es.size();
  g.offsets = parlay::sequence<EdgeId>(n + 1, 0);
  for (auto [u, v] : es)
    g.offsets[u + 1]++;
  for (size_t v = 0; v < n; v++)
    g.offsets[v + 1] += g.offsets[v];
  g.edges = parlay::sequence<VertexId>(es.size());
  std::vector<EdgeId> pos(g.offsets.begin(), g.offsets.end() - 1);
  for (auto [u, v] : es)
    g.edges[pos[u]++] = v;
  std::string err = graph_error(g);
  if (!err.empty()) {
    fprintf(stderr, "test bug: invalid graph: %s\n", err.c_str());
    std::exit(2);
  }
  return g;
}

// es with every edge (u, v) followed by (v, u).
inline EdgeList symmetric(const EdgeList& es) {
  EdgeList out;
  for (auto [u, v] : es) {
    out.push_back({u, v});
    out.push_back({v, u});
  }
  return out;
}

// a followed by b.
inline EdgeList concat(EdgeList a, const EdgeList& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// m edges with endpoints drawn uniformly from [0, n).
inline EdgeList random_edges(std::mt19937_64& rng, size_t n, size_t m) {
  EdgeList es;
  for (size_t i = 0; i < m; i++)
    es.push_back(
        {static_cast<VertexId>(rng() % n), static_cast<VertexId>(rng() % n)});
  return es;
}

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

// True if got and want have the same length and entries. Otherwise reports
// the first difference as a failure, "<what>: dist[v] = x, expected y".
inline bool same_dist(const parlay::sequence<Dist>& got,
                      const parlay::sequence<Dist>& want,
                      const std::string& what) {
  if (got.size() != want.size())
    return fail("%s: dist has length %zu, expected %zu", what.c_str(),
                got.size(), want.size());
  for (size_t v = 0; v < want.size(); v++)
    if (got[v] != want[v])
      return fail("%s: dist[%zu] = %d, expected %d", what.c_str(), v, got[v],
                  want[v]);
  return true;
}

// Runs this test program with args (a child mode of its main) and expects
// exit status 1 with an "ERROR: " message containing want; the printed label,
// the args, is padded to label_width.
inline void expect_fail(const std::vector<std::string>& args,
                        const std::string& want, int label_width = 26) {
  std::string shown;
  for (const std::string& a : args)
    shown += (shown.empty() ? "" : " ") + a;
  expect_died(run_child(self_path(), args), shown, label_width, want);
}

} // namespace vgc::testing
