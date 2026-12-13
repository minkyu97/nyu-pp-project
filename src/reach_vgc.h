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

// What a reach_vgc run did. Every reached vertex is expanded (its out-edges
// scanned) exactly once, so edges_examined is the sum of the out-degrees of
// the reached vertices for every tau and schedule; the other counts depend on
// the schedule, except with tau = 1, where the frontiers are the BFS levels.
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
  bool keep_sizes = false;     // set by the caller to fill frontier_sizes
  std::vector<size_t> frontier_sizes; // frontier size of each round
};

namespace detail {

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
};

// Claims the unreached targets of adj[lo, hi) and appends them to q. Returns
// how many it claimed.
inline size_t claim_targets(Reach* reach, const VertexId* adj, EdgeId lo,
                            EdgeId hi, std::vector<VertexId>& q) {
  size_t claimed = 0;
  for (EdgeId e = lo; e < hi; e++) {
    VertexId v = adj[e];
    if (reach_claim(reach + v)) {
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
// which it never expands. W is ReachWorker, or a type derived from it whose
// own member `next` takes them (reach_vgc_hashbag.h).
template <typename W>
inline void local_search(const EdgeId* off, const VertexId* adj, Reach* reach,
                         size_t tau, EdgeId lo, EdgeId hi, W& w) {
  std::vector<VertexId>& q = w.queue;
  q.clear();
  size_t claimed = claim_targets(reach, adj, lo, hi, q);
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
    claimed += claim_targets(reach, adj, b, e, q);
  }
  if (head < q.size()) {
    w.budget_stops++;
    w.next.insert(w.next.end(), q.begin() + static_cast<long>(head), q.end());
  }
  w.edges += edges;
  w.searches++;
  w.max_search_edges = std::max(w.max_search_edges, edges);
}

// The frontier container of reach_vgc: per-worker buffers (ReachWorker::next),
// concatenated after each round. A frontier policy F of reach_vgc_run has
//  - F::Worker, ReachWorker or a type derived from it: during a round,
//    local_search puts the vertices for the next frontier into w.next with
//    push_back(x) and insert(w.next.end(), first, last). A derived worker may
//    declare its own `next` of another type with these two operations
//    (reach_vgc_hashbag.h); ReachWorker::next is then free for other uses.
//    (local_search's text is the same as before the policy existed, so that
//    reach_vgc compiles to the same machine code.)
//  - SOURCE_ERROR and TAU_ERROR, the messages for a bad s or tau, which name
//    the public function;
//  - init(g, workers), called once before the first round;
//  - take(workers), called after each round, which returns every vertex
//    added since the last call, each once, and empties the container.
// reach_vgc_hashbag.h has the other one, ReachHashBag.
struct ReachBuffers {
  using Worker = ReachWorker;
  static constexpr const char* SOURCE_ERROR = "reach_vgc: source ";
  static constexpr const char* TAU_ERROR = "reach_vgc: tau must be at least 1";
  void init(const Graph&, std::vector<Worker>&) {}
  parlay::sequence<VertexId> take(std::vector<Worker>& workers) {
    auto next = parlay::flatten(parlay::tabulate(workers.size(), [&](size_t i) {
      return parlay::make_slice(workers[i].next);
    }));
    for (ReachWorker& w : workers)
      w.next.clear();
    return next;
  }
};

// reach_vgc with the next frontier built by fr (see ReachBuffers). Not
// inlined, as reach_vgc was not before it became this template, so that the
// callers' code stays as it was.
template <typename Frontier>
[[gnu::noinline]] inline parlay::sequence<Reach>
reach_vgc_run(const Graph& g, VertexId s, size_t tau, ReachStats* stats,
              Frontier& fr) {
  using Worker = typename Frontier::Worker;
  if (s >= g.n)
    die(Frontier::SOURCE_ERROR + std::to_string(s) +
        " is not < n = " + std::to_string(g.n));
  if (tau == 0)
    die(Frontier::TAU_ERROR);
  parlay::sequence<Reach> reach(g.n, Reach{0});
  reach[s] = 1;
  const EdgeId* off = g.offsets.data();
  const VertexId* adj = g.edges.data();
  Reach* r = reach.data();

  std::vector<Worker> workers(parlay::num_workers());
  fr.init(g, workers);
  Worker* ws = workers.data();
  ReachStats st;
  st.keep_sizes = stats != nullptr && stats->keep_sizes;
  parlay::sequence<VertexId> frontier(1, s);
  while (!frontier.empty()) {
    const VertexId* f = frontier.data();
    parlay::parallel_for(0, frontier.size(), [=](size_t i) {
      EdgeId lo = off[f[i]], hi = off[f[i] + 1];
      if (hi - lo <= VGC_HEAVY_DEGREE) {
        local_search(off, adj, r, tau, lo, hi, ws[parlay::worker_id()]);
        return;
      }
      ws[parlay::worker_id()].heavy_vertices++;
      // static: GCC captures a constexpr local in the lambda below when this
      // is a template (it did not when reach_vgc was a plain function).
      static constexpr EdgeId CHUNK = VGC_HEAVY_DEGREE;
      parlay::parallel_for(
          0, (hi - lo + CHUNK - 1) / CHUNK,
          [=](size_t c) {
            EdgeId b = lo + c * CHUNK;
            local_search(off, adj, r, tau, b, std::min(hi, b + CHUNK),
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
    }
    frontier = fr.take(workers);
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
// buffers (detail::ReachBuffers). tau = 1 gives the BFS levels as frontiers;
// a huge tau gives one sequential search, apart from the vertices of degree
// above detail::VGC_HEAVY_DEGREE. Dies if s is not a vertex or tau is 0. If
// stats is not null, *stats is overwritten with the statistics of the run,
// keeping keep_sizes.
//
// Correctness: a vertex is claimed only through an edge from a claimed
// vertex, starting at s, so only reachable vertices are set. Conversely, a
// claimed vertex is never lost: its claimer either expands it (scans all its
// out-edges, possibly in chunks) in the same round or puts it in the next
// frontier, and every frontier vertex is expanded in the following round,
// whatever the budget. When the frontier is empty, every claimed vertex has
// been expanded, so the claimed set contains s and is closed under out-edges:
// it contains every reachable vertex. Of the frontier container this uses
// only that take() returns, after each round, every vertex put into it during
// the round; reach_vgc_hashbag (reach_vgc_hashbag.h) relies on the same.
inline parlay::sequence<Reach> reach_vgc(const Graph& g, VertexId s, size_t tau,
                                         ReachStats* stats = nullptr) {
  detail::ReachBuffers fr;
  return detail::reach_vgc_run(g, s, tau, stats, fr);
}

} // namespace vgc
