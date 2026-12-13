// bfs_vgc_edges.h
//
// A variant of bfs_vgc (bfs_vgc.h, whose comment has the algorithm and the
// correctness argument) with the local-search budget counted in edges
// scanned instead of vertices expanded.
//
// The budget above counts vertices, so the edges one task scans depend on the
// degrees it meets: every vertex of out-degree up to HEAVY_DEGREE stays in
// the search, and a task with c seeds may scan up to c * tau * HEAVY_DEGREE
// edges alone (on soc-LiveJournal1, average out-degree 14, millions), while
// the other workers wait for the round to end. bfs_vgc_edges counts the
// budget in edges instead, and also takes the heavy threshold H (default
// HEAVY_DEGREE) as a parameter. In the variant:
//   - a task with c seeds gets a budget of c * tau edges;
//   - expanding x in the search costs max(1, deg(x)) (deg(x) <= H, since
//     heavier vertices leave the search), a heavy hand-off costs 1, stale and
//     capped entries cost nothing; a cost larger than what is left takes all
//     of it (the budget never goes below 0);
//   - the search pops while budget is left, and also, with no budget left,
//     pops the seeds whose d is m_k, the round's smallest distance (forced
//     pops).
// Exactness does not depend on the budget: (I1)-(I3) and the argument of
// bfs_vgc.h
// hold for any rule that decides when a search stops, since a search that
// stops passes its unpopped entries on to F_{k+1} unchanged. The forced pops
// keep the rounds argument: a task's seeds with d = m_k come first in its pop
// order (queue entries have d > m_k), and each is expanded, handed off, or
// dropped as stale in round k whatever the budget, so again m_{k+1} > m_k,
// with at most e + 1 rounds. The depth cap's bound on extra work is
// unchanged.
//
// Edges per search: a pop that is not forced happens only while the costs so
// far add up to less than the budget c * tau, and every cost is at most max(1,
// H). The forced pops come first, cost at most max(1, H) each, and are at most
// c. So one search scans at most max(c * max(1, H), c * tau + max(1, H) - 1)
// edges; with tau >= H that is c * tau + H - 1, against c * tau * H with the
// vertex budget.
//
// Per-task cap (optional, off by default): a task's budget is
// b = min(c * tau, B) for a cap B >= 0. With many seeds per task (a large
// frontier is split into 2 tasks per worker), c * tau can be far more than
// the edges a task meets before its search runs dry, so the budget does not
// bind and one task scans millions of edges while the others wait; the cap
// bounds that. Nothing above depends on how b is chosen: the forced pops
// still pop every seed with d = m_k, so m_{k+1} > m_k and there are at most
// e + 1 rounds, and exactness is unchanged. The per-search bound below holds
// with b in place of c * tau, by the same argument. With B = 0 a search makes
// only forced pops, which is again one BFS level per round, as with tau = 1.
//
// tau = 1 in the variant is again one BFS level per round: if all of F_k has
// the distance m_k and is exact, every seed is a forced pop or costs at least
// 1 of the budget c, which is gone once the seeds are done, so the search
// stops before its first queue entry (all at m_k + 1).
//
// ---- Code ------------------------------------------------------------------
//
// bfs_vgc_edges.cpp has its own copies of vgc_search and bfs_vgc_run
// (vgc_search_edges, bfs_vgc_edges_run), the lines that differ marked "edge
// budget", and is compiled on its own (library vgc_edges). So bfs_vgc.h is
// unchanged, and a program that includes this header gets the same code for
// bfs_vgc as one that does not: with the variant's code in the same
// translation unit, GCC inlines bfs_vgc_run's helpers differently (they have
// two callers instead of one), and bfs_vgc would no longer be the code that
// was measured.
#pragma once

#include <cstddef>
#include <cstdint>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_vgc.h"
#include "graph.h"

namespace vgc {

// Default budget per seed of bfs_vgc_edges, in edges: about VGC_TAU vertices
// of out-degree 4, so that on road graphs and grids (average out-degree 2-3)
// it allows at least as much as VGC_TAU, where the depth cap binds first.
inline constexpr size_t VGC_TAU_EDGES = 2048;

// The per-task cap of bfs_vgc_edges when there is none (the default).
inline constexpr size_t VGC_NO_TASK_CAP = SIZE_MAX;

// What a bfs_vgc_edges run did: BfsVgcStats, and the largest local search.
struct BfsVgcEdgesStats : BfsVgcStats {
  EdgeId max_search_edges = 0; // most out-edges one local search scanned
  size_t max_search_seeds = 0; // most seeds of one local search
};

namespace detail {

// The largest local search of one worker.
struct alignas(64) VgcSearchMax {
  EdgeId edges = 0;
  size_t seeds = 0;
};

// vgc_search with an edge budget: expanding x costs max(1, deg(x)), a heavy
// hand-off (out-degree above heavy) costs 1, the budget stops at 0, and
// seeds with d = low, the round's smallest distance, are popped even after
// the budget ran out. Records the search's edges and seeds in x.
void vgc_search_edges(const VgcGraph& g, EdgeId heavy, VgcWorker& w,
                      VgcSearchMax& x, VgcEntry* seeds, size_t ns,
                      size_t budget, Dist limit, Dist low);

// bfs_vgc_run with vgc_search_edges, the heavy threshold heavy and the
// per-task cap task_cap (VGC_NO_TASK_CAP: none).
parlay::sequence<Dist> bfs_vgc_edges_run(const Graph& g, VertexId s,
                                         VgcParams prm, EdgeId heavy,
                                         size_t task_cap,
                                         BfsVgcEdgesStats* stats);

} // namespace detail

// bfs_vgc with the budget counted in edges (see the top of this file): each
// frontier entry gives its task a budget of tau_edges out-edges to scan
// (tau_edges = 1: one BFS level per round), and vertices of out-degree above
// heavy_degree (any value; 0: every vertex with an out-edge) go to the heavy
// pass. A task's budget is at most task_cap edges (any value; 0: only the
// forced pops; VGC_NO_TASK_CAP, the default: no cap). depth as in bfs_vgc;
// stats as in bfs_vgc, plus the largest local search. Dies as bfs_vgc does
// on bad arguments.
inline parlay::sequence<Dist>
bfs_vgc_edges(const Graph& g, VertexId s, size_t tau_edges,
              BfsVgcEdgesStats* stats = nullptr, Dist depth = VGC_DEPTH,
              EdgeId heavy_degree = detail::HEAVY_DEGREE,
              size_t task_cap = VGC_NO_TASK_CAP) {
  return detail::bfs_vgc_edges_run(g, s, {tau_edges, depth}, heavy_degree,
                                   task_cap, stats);
}

} // namespace vgc
