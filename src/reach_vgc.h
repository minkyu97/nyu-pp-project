// reach_vgc.h
//
// Single-source reachability with vertical granularity control (VGC): a
// round-synchronous search in which every frontier vertex starts a sequential
// local search that may claim up to tau vertices over several hops, so that a
// large-diameter graph needs far fewer rounds than its BFS depth.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"
#include "parlay/slice.h"

#include "bfs_common.h"
#include "die.h"
#include "graph.h"

namespace vgc {

// What a reach_vgc or reach_vgc_store run did. In reach_vgc every reached
// vertex is expanded (its out-edges scanned) exactly once, so edges_examined
// is the sum of the out-degrees of the reached vertices for every tau and
// schedule; the other counts depend on the schedule, except with tau = 1,
// where the frontiers are the BFS levels. reach_vgc_store may expand a vertex
// more than once (at most once per worker), so there edges_examined is at
// least that sum, and equal to it with one worker; expansions counts the
// expansions, so expansions - reached is the number of duplicate ones.
struct ReachStats {
  size_t rounds = 0;
  size_t max_frontier = 0;
  size_t frontier_total = 0; // sum of the frontier sizes
  EdgeId edges_examined = 0; // edge visits, including those to reached vertices
  // Local searches: one per light frontier vertex plus one per edge chunk of
  // a heavy one.
  size_t searches = 0;
  size_t budget_stops = 0; // searches that used up tau with vertices left over
  size_t heavy_vertices = 0;   // frontier vertices expanded in edge chunks
  EdgeId max_search_edges = 0; // most edges examined by one local search
  // Vertex expansions, the source's included; a heavy vertex expanded in
  // chunks counts once. Counted by reach_vgc_store only (one per claim, plus
  // the source); reach_vgc leaves it 0, since there it always equals the
  // number of reached vertices.
  size_t expansions = 0;
  bool keep_sizes = false; // set by the caller to fill frontier_sizes
  std::vector<size_t> frontier_sizes; // frontier size of each round
};

namespace detail {

// How a local search claims a vertex: Cas with reach_claim (one claimer per
// vertex), Store with reach_mark (no locked instruction, but up to one
// claimer per worker).
enum class ClaimMode { Cas, Store };

template <ClaimMode M> inline bool claim(Reach* r) {
  if constexpr (M == ClaimMode::Cas)
    return reach_claim(r);
  else
    return reach_mark(r);
}

// Out-degree above which a vertex is not expanded inside a local search. Such
// a vertex goes to the next frontier, and there its out-edges are split into
// chunks of this many, each the start of a local search of its own, so that
// one hub does not make a round sequential. Also bounds the edges that one
// expansion adds to a sequential search.
inline constexpr EdgeId VGC_HEAVY_DEGREE = 1024;

// Scratch space and counters of one ParlayLib worker. A local search never
// forks, so it runs start to finish on one worker and is the only user of
// that worker's state; tasks that fork (the edge chunks of a heavy vertex)
// touch none of it while their children run. The main thread reads it after
// the round's parallel_for has joined.
struct alignas(64) ReachWorker {
  std::vector<VertexId> queue; // FIFO queue of the current local search
  std::vector<VertexId> next;  // this worker's part of the next frontier
  EdgeId edges = 0;
  size_t searches = 0;
  size_t budget_stops = 0;
  size_t heavy_vertices = 0;
  EdgeId max_search_edges = 0;
  size_t claims = 0; // ClaimMode::Store only
};

// Claims the unreached targets of adj[lo, hi) and appends them to q. Returns
// how many it claimed.
template <ClaimMode M>
inline size_t claim_targets(Reach* reach, const VertexId* adj, EdgeId lo,
                            EdgeId hi, std::vector<VertexId>& q) {
  size_t claimed = 0;
  for (EdgeId e = lo; e < hi; e++) {
    VertexId v = adj[e];
    if (claim<M>(reach + v)) {
      q.push_back(v);
      claimed++;
    }
  }
  return claimed;
}

// One local search, which starts by expanding the out-edges adj[lo, hi) of a
// frontier vertex (all of them, or one chunk of a heavy vertex's) and then
// expands the vertices it claimed in FIFO order until it has claimed tau
// vertices. Every vertex it claimed but did not expand goes to the next
// frontier: those left in the queue when the budget runs out, and heavy ones,
// which it never expands.
//
// Not inlined: GCC 11 and 13 kept the non-template local_search of reach_vgc
// out of line in bench, and without the attribute GCC 11 inlines the
// template into reach_vgc's loops once bench also instantiates the Store
// variant, which would change the code that the reach_vgc measurements ran.
template <ClaimMode M>
[[gnu::noinline]] inline void
local_search(const EdgeId* off, const VertexId* adj, Reach* reach, size_t tau,
             EdgeId lo, EdgeId hi, ReachWorker& w) {
  std::vector<VertexId>& q = w.queue;
  q.clear();
  size_t claimed = claim_targets<M>(reach, adj, lo, hi, q);
  EdgeId edges = hi - lo;
  size_t head = 0;
  while (head < q.size() && claimed < tau) {
    VertexId x = q[head++];
    EdgeId b = off[x], e = off[x + 1];
    if (e - b > VGC_HEAVY_DEGREE) {
      w.next.push_back(x);
      continue;
    }
    edges += e - b;
    claimed += claim_targets<M>(reach, adj, b, e, q);
  }
  if (head < q.size()) {
    w.budget_stops++;
    w.next.insert(w.next.end(), q.begin() + static_cast<long>(head), q.end());
  }
  w.edges += edges;
  w.searches++;
  w.max_search_edges = std::max(w.max_search_edges, edges);
  if constexpr (M == ClaimMode::Store)
    w.claims += claimed;
}

// reach_vgc (M = Cas) and reach_vgc_store (M = Store); who names the function
// in error messages.
template <ClaimMode M>
inline parlay::sequence<Reach> reach_vgc_with(const Graph& g, VertexId s,
                                              size_t tau, ReachStats* stats,
                                              const char* who) {
  if (s >= g.n)
    die(std::string(who) + ": source " + std::to_string(s) +
        " is not < n = " + std::to_string(g.n));
  if (tau == 0)
    die(std::string(who) + ": tau must be at least 1");
  parlay::sequence<Reach> reach(g.n, Reach{0});
  reach[s] = 1;
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  Reach* r = reach.data();

  std::vector<ReachWorker> workers(parlay::num_workers());
  ReachWorker* ws = workers.data();
  ReachStats st;
  st.keep_sizes = stats != nullptr && stats->keep_sizes;
  if constexpr (M == ClaimMode::Store)
    st.expansions = 1; // the source
  parlay::sequence<VertexId> frontier(1, s);
  while (!frontier.empty()) {
    const VertexId* f = frontier.data();
    parlay::parallel_for(0, frontier.size(), [=](size_t i) {
      EdgeId lo = off[f[i]], hi = off[f[i] + 1];
      if (hi - lo <= VGC_HEAVY_DEGREE) {
        local_search<M>(off, adj, r, tau, lo, hi, ws[parlay::worker_id()]);
        return;
      }
      ws[parlay::worker_id()].heavy_vertices++;
      constexpr EdgeId chunk = VGC_HEAVY_DEGREE;
      parlay::parallel_for(
          0, (hi - lo + chunk - 1) / chunk,
          [=](size_t c) {
            EdgeId b = lo + c * chunk;
            local_search<M>(off, adj, r, tau, b, std::min(hi, b + chunk),
                            ws[parlay::worker_id()]);
          },
          1);
    });

    st.rounds++;
    st.max_frontier = std::max(st.max_frontier, frontier.size());
    st.frontier_total += frontier.size();
    if (st.keep_sizes)
      st.frontier_sizes.push_back(frontier.size());
    for (ReachWorker& w : workers) {
      st.edges_examined += w.edges;
      st.searches += w.searches;
      st.budget_stops += w.budget_stops;
      st.heavy_vertices += w.heavy_vertices;
      st.max_search_edges = std::max(st.max_search_edges, w.max_search_edges);
      w.edges = w.searches = w.budget_stops = w.heavy_vertices = 0;
      if constexpr (M == ClaimMode::Store) {
        st.expansions += w.claims;
        w.claims = 0;
      }
    }
    frontier = parlay::flatten(parlay::tabulate(workers.size(), [&](size_t i) {
      return parlay::make_slice(workers[i].next);
    }));
    for (ReachWorker& w : workers)
      w.next.clear();
  }
  if (stats != nullptr)
    *stats = std::move(st);
  return reach;
}

} // namespace detail

// The vertices reachable from s in g: reach[v] is 1 if v is reachable and 0
// if not. Round-synchronous like bfs_frontier, but each frontier vertex
// starts a sequential local search (detail::local_search) that claims up to
// about tau vertices (reach_claim, so each vertex has exactly one claimer)
// instead of only its out-neighbors; whatever a search claimed but could not
// expand within its budget is the next frontier, gathered from per-worker
// buffers. tau = 1 gives the BFS levels as frontiers; a huge tau gives one
// sequential search, apart from the vertices of degree above
// detail::VGC_HEAVY_DEGREE. Dies if s is not a vertex or tau is 0. If stats is
// not null, *stats is overwritten with the statistics of the run, keeping
// keep_sizes.
//
// Correctness: a vertex is claimed only through an edge from a claimed
// vertex, starting at s, so only reachable vertices are set. Conversely, a
// claimed vertex is never lost: its claimer either expands it (scans all its
// out-edges, possibly in chunks) in the same round or puts it in the next
// frontier, and every frontier vertex is expanded in the following round,
// whatever the budget. When the frontier is empty, every claimed vertex has
// been expanded, so the claimed set contains s and is closed under out-edges:
// it contains every reachable vertex.
inline parlay::sequence<Reach> reach_vgc(const Graph& g, VertexId s, size_t tau,
                                         ReachStats* stats = nullptr) {
  return detail::reach_vgc_with<detail::ClaimMode::Cas>(g, s, tau, stats,
                                                        "reach_vgc");
}

// reach_vgc with reach_mark in place of reach_claim: a vertex is claimed by
// a relaxed load that reads 0 and a relaxed store of 1, with no locked
// instruction, so two searches that reach an unset vertex at the same time
// may both claim it and both expand it (or put it in the next frontier).
// Same output, arguments, deaths and statistics as reach_vgc, except that
// edges_examined, frontier sizes and searches may count such duplicates, and
// stats->expansions is filled. With one worker it does exactly what
// reach_vgc does.
//
// Correctness: as for reach_vgc, with "claimed" read as "some reach_mark
// returned true for it". (1) Only reachable vertices are set: apart from
// reach[s] = 1, before the first round, only a reach_mark that returns true
// stores, and it does so while expanding a vertex u with an edge (u, v); u
// is s or was claimed by an earlier reach_mark that happens before this
// expansion (in the same search, or in the round before). Following these
// claims back along happens-before, a strict partial order, ends at s and
// gives a path from s to v. (2) Every claimed
// vertex is expanded at least once: its claimer expands it or puts it in the
// next frontier, exactly as in reach_vgc; the budget and heavy-vertex rules
// look only at the claimer's own queue. (3) Every reachable vertex is set
// and expanded: when an expansion of u examines (u, v), either its
// reach_mark(v) returns true (v is claimed, hence expanded by (2)), or it
// reads 1, written by a claimer of v or by the initial reach[s] = 1, so v is
// s or claimed and is expanded. So, once the frontier is empty, the expanded
// set contains s and is closed under out-edges, and the set entries are
// exactly the reachable vertices. (4) It terminates: see the bound below.
//
// Duplicates: a thread claims a vertex at most once (reach_mark), so with P
// workers a vertex is claimed, and expanded, at most P times; s is expanded
// exactly once, since its entry is set before the first round. All claims of
// a vertex fall in the round in which it is first set: the round's
// parallel_for joins before the next one starts, so every later reach_mark
// of it happens after a store of 1 and returns false. Hence, with reached and
// degree sum those of the reached vertices, reached <= expansions <= P *
// reached and degree sum <= edges_examined <= P * degree sum, all equal at
// P = 1. A duplicate needs a second search to load the entry in the few
// instructions between another search's load and store of it; an earlier
// prototype on crunchy2 saw at most 0.16% duplicate edge visits on roads.
inline parlay::sequence<Reach> reach_vgc_store(const Graph& g, VertexId s,
                                               size_t tau,
                                               ReachStats* stats = nullptr) {
  return detail::reach_vgc_with<detail::ClaimMode::Store>(g, s, tau, stats,
                                                          "reach_vgc_store");
}

} // namespace vgc
