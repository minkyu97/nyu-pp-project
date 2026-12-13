// bfs_vgc.h
//
// BFS with vertical granularity control (VGC), proposal item (c): exact BFS
// distances, where a sequential local search may assign tentative distances
// that are corrected later.
//
// ---- Algorithm -------------------------------------------------------------
//
// dist[v] holds a tentative distance: the length of some path from s to v,
// with UNREACHED counting as infinity. It only ever decreases, by write_min (a
// compare-and-swap loop). An entry (v, d) means "the out-edges of v still have
// to be relaxed with distance d". An entry is live while dist[v] == d and
// stale once dist[v] < d (v was lowered later, and the entry of that lower
// value is in charge of v). The run proceeds in rounds. Round k takes the
// frontier F_k, a sequence of live entries; m_k is its smallest distance and
// limit = m_k + depth (the depth cap). The round has two parallel passes:
//
// 1. Local searches. F_k is cut into tasks of consecutive entries (seeds):
//    TASKS_PER_WORKER per worker, or fewer, so that each has MIN_SEEDS seeds.
//    Each task runs one sequential multi-source search: it pops entries in
//    nondecreasing order of distance, merging its sorted seeds with a private
//    FIFO queue (whose distances are nondecreasing, as each is one more than a
//    popped one). For a popped entry (x, dx) it
//      - drops it if it is stale;
//      - passes it to F_{k+1} if dx >= limit (the cap);
//      - hands it to the heavy pass if x has more than HEAVY_DEGREE out-edges,
//        so that no task scans a huge adjacency list alone;
//      - else expands x: for each out-edge (x, y), write_min(dist[y], dx + 1),
//        and if that lowered dist[y], appends (y, dx + 1) to the queue.
//    Expansions and heavy hand-offs use up a budget of tau per seed; when it
//    runs out, the unpopped seeds and queue entries go to F_{k+1}. So a task
//    grows a BFS wave from its seeds, at most `depth` levels beyond m_k and
//    about tau vertices per seed, and leaves the rest for the next round.
//    Searches of different tasks race on the same vertices; whichever
//    write_min lands the smaller value wins, and the others stop there.
// 2. Heavy pass. The live heavy entries (x, dx) are expanded with a parallel
//    loop over their out-edges; every lowered out-neighbor y becomes the
//    entry (y, dx + 1) of F_{k+1}.
//
// Entries are written to per-worker buffers; F_{k+1} is their concatenation
// without the stale entries. The run ends when F_{k+1} is empty.
//
// ---- Why dist ends exact ---------------------------------------------------
//
// Let h(v) be the hop distance from s to v. Invariants:
//
// (I1) dist[v] is UNREACHED or the length of a path from s to v, so
//      dist[v] >= h(v). True at the start (dist[s] = 0, the rest UNREACHED);
//      the write_min of dx + 1 through the edge (x, y) is done only for an
//      entry (x, dx) that was live when popped, so dx is the length of a path
//      to x, and dx + 1 that of a path to y.
// (I2) Ownership: every successful write_min (and dist[s] = 0 at the start)
//      creates exactly one entry with the value written, which moves from a
//      queue to a heavy or output buffer to a frontier, and is either
//      expanded or dropped as stale. Values of a vertex strictly decrease, so
//      no two entries have the same (v, d): there are no duplicate entries to
//      remove, only stale ones.
// (I3) An entry (v, d) is dropped without being expanded only if
//      dist[v] < d at that time.
//
// Termination: entries come only from successful write_mins, and dist[v] can
// be lowered only finitely often (from UNREACHED, then strictly down, never
// below h(v) >= 0 by I1), so finitely many entries exist. Each round consumes
// its whole frontier (every entry is dropped, expanded, or replaced by an
// entry in F_{k+1} with m_{k+1} > m_k, see below), so the run ends.
//
// Exactness: let d* be the final dist[v] of a vertex v that was ever written.
// The write of d* created an entry (v, d*) (I2), which is never dropped
// because dist[v] never goes below d* (I3), so it is expanded with d*: every
// out-edge (v, y) gets write_min(dist[y], d* + 1). So at the end, every edge
// (u, v) with u reached has dist[v] <= dist[u] + 1, and dist[s] = 0. By
// induction along a shortest path, dist[v] <= h(v) for every reachable v; with
// I1, dist[v] = h(v). Unreachable vertices are never written (I1). These are
// the conditions that checker.h's bfs_error certifies. No step of the run
// relies on a distance being final; the order of expansions affects only the
// work.
//
// ---- Rounds ----------------------------------------------------------------
//
// At the start of round k, every vertex v with h(v) <= m_k is final
// (dist[v] = h(v)). Otherwise take a shortest path s .. v and its first vertex
// y with dist[y] > h(y); its predecessor p has dist[p] = h(p), and the entry
// (p, h(p)) has not been expanded yet (else dist[y] <= h(p) + 1 = h(y)), so it
// is live in F_k (I2, I3) with h(p) < h(v) <= m_k: a contradiction.
// Hence round k only lowers vertices with h(v) > m_k, i.e. every entry it
// creates has a value above m_k. A task pops its seeds with d = m_k before
// any other entry, and its budget (tau per seed) lasts for all of them, so
// each is expanded or handed to the heavy pass in round k; what goes to
// F_{k+1} unexpanded has d > m_k. So m_{k+1} > m_k. And m_k <= e, the
// eccentricity of s: if m_k > e, every entry (v, d) of F_k would have
// d >= m_k > e >= h(v), so v would be final with dist[v] = h(v) < d, and the
// entry stale; but collect puts only live entries into F_k. With m_0 = 0, there
// are at most e + 1 rounds, the number bfs_frontier takes.
//
// tau = 1: if all of F_k has the distance m_k and is exact, the budget allows
// exactly the seeds' expansions, which create exactly the vertices at
// distance m_k + 1. By induction, every round is one BFS level, as in
// bfs_frontier, with no decreases.
//
// ---- Extra work ------------------------------------------------------------
//
// Extra work comes from vertices whose first tentative distance was too
// large: a search reaches x by a longer path than another search (or a later
// round) does, and x, with what was expanded behind it, is expanded again.
// The depth cap bounds this. A vertex x that is lowered in round k has
// h(x) > m_k, and every value written in round k is at most limit = m_k +
// depth (an expanded dx is below limit). So the first value of x is below
// h(x) + depth, and as the values strictly decrease to h(x), x is expanded at
// most depth times: expansions <= depth * reached and edges_examined <= depth
// * m. With depth = 1 every round expands one BFS level. The bound is loose:
// races occur only where the waves of different tasks meet, so on road graphs
// and grids the extra work is a small fraction (see the stats).
//
// ---- Variant: an edge budget (bfs_vgc_edges) -------------------------------
//
// The budget above counts vertices, so the edges one task scans depend on the
// degrees it meets: every vertex of out-degree up to HEAVY_DEGREE stays in
// the search, and a task with c seeds may scan up to c * tau * HEAVY_DEGREE
// edges alone (on soc-LiveJournal1, average out-degree 14, millions), while
// the other workers wait for the round to end. bfs_vgc_edges counts the
// budget in edges instead, and also takes the heavy threshold H (default
// HEAVY_DEGREE) as a parameter; bfs_vgc is the same code with a vertex budget
// and H = HEAVY_DEGREE. In the variant:
//   - a task with c seeds gets a budget of c * tau edges;
//   - expanding x in the search costs max(1, deg(x)) (deg(x) <= H, since
//     heavier vertices leave the search), a heavy hand-off costs 1, stale and
//     capped entries cost nothing; a cost larger than what is left takes all
//     of it (the budget never goes below 0);
//   - the search pops while budget is left, and also, with no budget left,
//     pops the seeds whose d is m_k, the round's smallest distance (forced
//     pops).
// Exactness does not depend on the budget: (I1)-(I3) and the argument above
// hold for any rule that decides when a search stops, since a search that
// stops passes its unpopped entries on to F_{k+1} unchanged. The forced pops
// keep the rounds argument: a task's seeds with d = m_k come first in its pop
// order (queue entries have d > m_k), and each is expanded, handed off, or
// dropped as stale in round k whatever the budget, so again m_{k+1} > m_k,
// with at most e + 1 rounds. The depth cap's bound on extra work is
// unchanged.
//
// Edges per search: a pop that is not forced happens only while the costs so
// far add up to less than c * tau, and every cost is at most max(1, H). The
// forced pops come first, cost at most max(1, H) each, and are at most c. So
// one search scans at most max(c * max(1, H), c * tau + max(1, H) - 1)
// edges; with tau >= H that is c * tau + H - 1, against c * tau * H with the
// vertex budget.
//
// tau = 1 in the variant is again one BFS level per round: if all of F_k has
// the distance m_k and is exact, every seed is a forced pop or costs at least
// 1 of the budget c, which is gone once the seeds are done, so the search
// stops before its first queue entry (all at m_k + 1).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "die.h"
#include "graph.h"

namespace vgc {

// Default local search budget per seed.
inline constexpr size_t VGC_TAU = 512;

// Default budget per seed of bfs_vgc_edges, in edges: about VGC_TAU vertices
// of out-degree 4, so that on road graphs and grids (average out-degree 2-3)
// it allows at least as much as VGC_TAU, where the depth cap binds first.
inline constexpr size_t VGC_TAU_EDGES = 2048;

// Default depth cap: a round expands vertices less than this many levels
// beyond the frontier's smallest distance.
inline constexpr Dist VGC_DEPTH = 32;

// A depth that never caps.
inline constexpr Dist VGC_UNCAPPED = std::numeric_limits<Dist>::max();

// What a bfs_vgc run did. The counts of work include repeated work: a vertex
// whose distance is lowered after it was expanded is expanded again.
struct BfsVgcStats {
  size_t rounds = 0;
  size_t max_frontier = 0;     // entries of the largest frontier
  size_t frontier_total = 0;   // sum of the frontier sizes
  EdgeId edges_examined = 0;   // out-edges scanned, by every expansion
  size_t expansions = 0;       // vertices expanded, re-expansions included
  size_t heavy_expansions = 0; // of those, by the heavy pass
  size_t decreases = 0; // write_mins that lowered an already reached vertex
  size_t stale = 0;     // entries dropped because their vertex was lowered
  size_t capped = 0;    // entries passed on by the depth cap
  size_t deferred = 0;  // entries passed on because the budget ran out
  EdgeId max_search_edges = 0; // most out-edges one local search scanned
  size_t max_search_seeds = 0; // most seeds of one local search
  bool keep_sizes = false;     // set by the caller to fill the vectors
  // Per round, filled only with keep_sizes: the frontier size; the smallest
  // distance m_k in the frontier; and the largest d - m_k of an entry (v, d)
  // expanded in the round (always in [0, depth), see the top of the file).
  std::vector<size_t> frontier_sizes;
  std::vector<Dist> frontier_low;
  std::vector<Dist> max_ahead;
};

namespace detail {

// Vertices of larger out-degree are expanded by the heavy pass, with a
// parallel loop over their out-edges, never inside a local search (bfs_vgc;
// the default of bfs_vgc_edges).
inline constexpr EdgeId HEAVY_DEGREE = 1024;

// Out-edges per task in the heavy pass.
inline constexpr size_t HEAVY_GRAIN = 1024;

// A round has at most TASKS_PER_WORKER * workers local-search tasks, and
// tasks of at least MIN_SEEDS seeds where the frontier allows. More tasks
// balance the load better, but every task boundary is a place where waves of
// different tasks race, which costs re-expansions.
inline constexpr size_t TASKS_PER_WORKER = 2;
inline constexpr size_t MIN_SEEDS = 32;

// Entries per task when a frontier is copied together.
inline constexpr long PACK_GRAIN = 4096;

// "Relax the out-edges of v with distance d."
struct VgcEntry {
  VertexId v;
  Dist d;
};

// True if a is a smaller distance than b, UNREACHED being infinity.
inline bool vgc_less(Dist a, Dist b) {
  return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
}

// While a round runs, every access to a distance goes through dist_load() or
// write_min(), which use std::atomic_ref: a plain read racing with an atomic
// write is a data race. The orderings are relaxed, as in bfs_frontier.
static_assert(std::atomic_ref<Dist>::is_always_lock_free &&
              alignof(Dist) >= std::atomic_ref<Dist>::required_alignment);

// *p, read atomically. std::atomic_ref of a const type is C++26, hence the
// const_cast; a relaxed load does not write to *p.
inline Dist dist_load(const Dist* p) {
  return std::atomic_ref<Dist>(*const_cast<Dist*>(p))
      .load(std::memory_order_relaxed);
}

// Lowers *p to d if d is smaller, UNREACHED being infinity. Returns whether
// it did; then old is the value it replaced.
inline bool write_min(Dist* p, Dist d, Dist& old) {
  std::atomic_ref<Dist> a(*p);
  old = a.load(std::memory_order_relaxed);
  while (vgc_less(d, old))
    if (a.compare_exchange_weak(old, d, std::memory_order_relaxed))
      return true;
  return false;
}

// Scratch buffers and counters of one worker. A local search and a block of
// the heavy pass run on one worker from start to end without forking, so one
// task at a time uses a slot.
struct alignas(64) VgcWorker {
  std::vector<VgcEntry> queue; // the running search's FIFO
  std::vector<VgcEntry> next;  // entries for the next frontier
  std::vector<VgcEntry> heavy; // entries for this round's heavy pass
  Dist low = UNREACHED;        // smallest d in next, set by collect
  Dist max_d = -1;             // largest d expanded this round
  EdgeId edges = 0;
  size_t expansions = 0;
  size_t heavy_expansions = 0;
  size_t decreases = 0;
  size_t stale = 0;
  size_t capped = 0;
  size_t deferred = 0;
  EdgeId max_search_edges = 0;
  size_t max_search_seeds = 0;
};

// What a local search's budget counts: expanded vertices and heavy hand-offs
// (bfs_vgc), or scanned edges (bfs_vgc_edges); see the top of the file.
enum class VgcBudget { Vertices, Edges };

struct VgcParams {
  size_t tau;
  Dist depth;
  size_t tasks_per_worker = TASKS_PER_WORKER;
  size_t min_seeds = MIN_SEEDS;
  VgcBudget budget = VgcBudget::Vertices;
  EdgeId heavy_degree = HEAVY_DEGREE;
};

// What a round's local searches read. Vertices of out-degree above heavy go
// to the heavy pass.
struct VgcGraph {
  const EdgeId* off;
  const VertexId* adj;
  Dist* d;
  EdgeId heavy = HEAVY_DEGREE;
};

// Removes the stale entries of every worker's buffer `member`, and returns
// their concatenation, leaving the buffers empty; *low is set to the smallest
// distance in it (UNREACHED if it is empty).
inline parlay::sequence<VgcEntry>
collect(std::vector<VgcWorker>& ws, std::vector<VgcEntry> VgcWorker::* member,
        const Dist* d, Dist* low) {
  const size_t p = ws.size();
  parlay::parallel_for(
      0, p,
      [&](size_t i) {
        std::vector<VgcEntry>& b = ws[i].*member;
        size_t k = 0;
        Dist lo = UNREACHED;
        for (VgcEntry e : b)
          if (dist_load(d + e.v) == e.d) {
            b[k++] = e;
            lo = vgc_less(e.d, lo) ? e.d : lo;
          }
        ws[i].stale += b.size() - k;
        b.resize(k);
        ws[i].low = lo;
      },
      1);
  std::vector<size_t> start(p + 1, 0);
  Dist lo = UNREACHED;
  for (size_t i = 0; i < p; i++) {
    start[i + 1] = start[i] + (ws[i].*member).size();
    lo = vgc_less(ws[i].low, lo) ? ws[i].low : lo;
  }
  if (low != nullptr)
    *low = lo;
  auto all = parlay::sequence<VgcEntry>::uninitialized(start[p]);
  parlay::parallel_for(
      0, p,
      [&](size_t i) {
        const std::vector<VgcEntry>& b = ws[i].*member;
        VgcEntry* out = all.data() + start[i];
        parlay::parallel_for(
            0, b.size(), [&](size_t j) { out[j] = b[j]; }, PACK_GRAIN);
      },
      1);
  for (VgcWorker& w : ws)
    (w.*member).clear();
  return all;
}

// One local search from the seeds [seeds, seeds + ns), on worker slot w; see
// the comment at the top of the file. It may expand or hand off budget
// entries (B = Vertices), or scan about budget edges (B = Edges; then it also
// pops the seeds with d = low, the round's smallest distance, after the
// budget ran out), and expands only distances below limit. It sorts the seeds
// in place: the range is this task's own part of the frontier.
template <VgcBudget B = VgcBudget::Vertices>
inline void vgc_search(const VgcGraph& g, VgcWorker& w, VgcEntry* seeds,
                       size_t ns, size_t budget, Dist limit, Dist low) {
  const EdgeId* off = g.off;
  const VertexId* adj = g.adj;
  Dist* d = g.d;
  std::vector<VgcEntry>& q = w.queue;
  std::sort(seeds, seeds + ns,
            [](VgcEntry a, VgcEntry b) { return a.d < b.d; });
  q.clear();

  // Prefetches for the entry i + a few of p, in stages as in
  // bfs_seq_prefetch. The merge makes the pop order only roughly that.
  constexpr size_t far = 2 * QUEUE_AHEAD, mid = QUEUE_AHEAD,
                   near = QUEUE_AHEAD / 2;
  auto ahead = [off, adj, d](const VgcEntry* p, size_t i, size_t len) {
    if (i + far < len)
      prefetch(off + p[i + far].v);
    if (i + mid < len) {
      VertexId u = p[i + mid].v;
      prefetch(d + u);
      prefetch(adj + off[u]);
    }
    if (i + near < len) {
      VertexId u = p[i + near].v;
      for (EdgeId e = off[u], end = std::min(e + EDGE_AHEAD, off[u + 1]);
           e < end; e++)
        prefetch(d + adj[e]);
    }
  };

  // Whether to pop another entry, if there is one. With an edge budget, the
  // next seed may be a forced pop; it is popped before any queue entry, as
  // their distances are above low.
  auto go_on = [&](size_t si) {
    if constexpr (B == VgcBudget::Edges)
      return budget > 0 || (si < ns && seeds[si].d == low);
    else
      return budget > 0;
  };
  const EdgeId edges_before = w.edges;
  size_t head = 0, si = 0;
  while (go_on(si) && (head < q.size() || si < ns)) {
    VgcEntry e;
    if (si < ns && (head == q.size() || seeds[si].d <= q[head].d)) {
      ahead(seeds, si, ns);
      e = seeds[si++];
    } else {
      ahead(q.data(), head, q.size());
      e = q[head++];
    }
    if (vgc_less(dist_load(d + e.v), e.d)) {
      w.stale++;
      continue;
    }
    if (e.d >= limit) {
      w.capped++;
      w.next.push_back(e);
      continue;
    }
    EdgeId end = off[e.v + 1];
    const bool heavy = end - off[e.v] > g.heavy;
    if constexpr (B == VgcBudget::Edges) {
      size_t cost = heavy ? 1 : std::max<size_t>(1, end - off[e.v]);
      budget -= std::min(budget, cost);
    } else {
      budget--;
    }
    if (heavy) {
      w.heavy.push_back(e);
      continue;
    }
    w.expansions++;
    w.max_d = std::max(w.max_d, e.d);
    w.edges += end - off[e.v];
    Dist dy = e.d + 1;
    for (EdgeId k = off[e.v]; k < end; k++) {
      VertexId y = adj[k];
      Dist old;
      if (write_min(d + y, dy, old)) {
        w.decreases += old != UNREACHED;
        q.push_back(VgcEntry{y, dy});
      }
    }
  }
  w.max_search_edges = std::max(w.max_search_edges, w.edges - edges_before);
  w.max_search_seeds = std::max(w.max_search_seeds, ns);
  // The budget ran out: the rest goes to the next round.
  w.deferred += (q.size() - head) + (ns - si);
  w.next.insert(w.next.end(), q.data() + head, q.data() + q.size());
  w.next.insert(w.next.end(), seeds + si, seeds + ns);
}

inline parlay::sequence<Dist> bfs_vgc_run(const Graph& g, VertexId s,
                                          VgcParams prm, BfsVgcStats* stats) {
  check_bfs_args(g, s, "bfs_vgc");
  if (prm.tau == 0)
    die("bfs_vgc: tau must be at least 1");
  if (prm.depth < 1)
    die("bfs_vgc: depth must be at least 1");
  parlay::sequence<Dist> dist(g.n, UNREACHED);
  dist[s] = 0;
  const VgcGraph vg{g.offsets.data(), g.edges.data(), dist.data(),
                    prm.heavy_degree};

  std::vector<VgcWorker> ws(parlay::num_workers());
  const size_t max_tasks = std::max<size_t>(
      1, ws.size() * std::max<size_t>(1, prm.tasks_per_worker));

  BfsVgcStats st;
  st.keep_sizes = stats != nullptr && stats->keep_sizes;
  parlay::sequence<VgcEntry> frontier(1, VgcEntry{s, 0});
  Dist low = 0;
  while (!frontier.empty()) {
    const Dist limit =
        low > VGC_UNCAPPED - prm.depth ? VGC_UNCAPPED : low + prm.depth;
    const size_t f = frontier.size();
    const size_t tasks = std::clamp<size_t>(
        f / std::max<size_t>(1, prm.min_seeds), 1, max_tasks);
    parlay::parallel_for(
        0, tasks,
        [&](size_t t) {
          size_t lo = t * f / tasks, hi = (t + 1) * f / tasks;
          size_t c = hi - lo;
          size_t budget = c > SIZE_MAX / prm.tau ? SIZE_MAX : c * prm.tau;
          VgcWorker& w = ws[parlay::worker_id()];
          if (prm.budget == VgcBudget::Edges)
            vgc_search<VgcBudget::Edges>(vg, w, frontier.data() + lo, c, budget,
                                         limit, low);
          else
            vgc_search(vg, w, frontier.data() + lo, c, budget, limit, low);
        },
        1);

    // The heavy pass, unless no task handed off an entry (most rounds on
    // sparse graphs), which saves collect's two parallel loops.
    bool any_heavy = std::any_of(ws.begin(), ws.end(), [](const VgcWorker& w) {
      return !w.heavy.empty();
    });
    auto heavy = any_heavy ? collect(ws, &VgcWorker::heavy, vg.d, nullptr)
                           : parlay::sequence<VgcEntry>();
    parlay::parallel_for(
        0, heavy.size(),
        [&](size_t i) {
          VgcEntry h = heavy[i];
          VgcWorker& w = ws[parlay::worker_id()];
          w.expansions++;
          w.heavy_expansions++;
          w.max_d = std::max(w.max_d, h.d);
          const VertexId* a = vg.adj + vg.off[h.v];
          Dist dy = h.d + 1;
          parlay::blocked_for(0, vg.off[h.v + 1] - vg.off[h.v], HEAVY_GRAIN,
                              [&](size_t, size_t lo, size_t hi) {
                                // Blocks of one vertex may run on different
                                // workers.
                                VgcWorker& wb = ws[parlay::worker_id()];
                                wb.edges += hi - lo;
                                for (size_t j = lo; j < hi; j++) {
                                  Dist old;
                                  if (write_min(vg.d + a[j], dy, old)) {
                                    wb.decreases += old != UNREACHED;
                                    wb.next.push_back(VgcEntry{a[j], dy});
                                  }
                                }
                              });
        },
        1);

    st.rounds++;
    st.max_frontier = std::max(st.max_frontier, f);
    st.frontier_total += f;
    // max_d is per round: reset it every round, recorded or not.
    Dist max_d = -1;
    for (VgcWorker& w : ws)
      max_d = std::max(max_d, std::exchange(w.max_d, -1));
    if (st.keep_sizes) {
      st.frontier_sizes.push_back(f);
      st.frontier_low.push_back(low);
      st.max_ahead.push_back(max_d < 0 ? -1 : max_d - low);
    }
    frontier = collect(ws, &VgcWorker::next, vg.d, &low);
  }

  if (stats != nullptr) {
    for (const VgcWorker& w : ws) {
      st.edges_examined += w.edges;
      st.expansions += w.expansions;
      st.heavy_expansions += w.heavy_expansions;
      st.decreases += w.decreases;
      st.stale += w.stale;
      st.capped += w.capped;
      st.deferred += w.deferred;
      st.max_search_edges = std::max(st.max_search_edges, w.max_search_edges);
      st.max_search_seeds = std::max(st.max_search_seeds, w.max_search_seeds);
    }
    *stats = std::move(st);
  }
  return dist;
}

} // namespace detail

// Parallel BFS from s with vertical granularity control, with the same result
// as bfs_seq; see the comment at the top of this file.
// - tau >= 1: each frontier entry gives its task a budget of tau vertices to
//   expand (tau = 1: one BFS level per round, like bfs_frontier).
// - depth >= 1: a round expands only vertices whose tentative distance is less
//   than depth levels beyond the smallest distance in its frontier
//   (VGC_UNCAPPED: no cap; depth = 1: one BFS level per round).
// If stats is not null, *stats is overwritten with the statistics of the run,
// keeping keep_sizes.
inline parlay::sequence<Dist> bfs_vgc(const Graph& g, VertexId s, size_t tau,
                                      BfsVgcStats* stats = nullptr,
                                      Dist depth = VGC_DEPTH) {
  return detail::bfs_vgc_run(g, s, {tau, depth}, stats);
}

// bfs_vgc with the budget counted in edges (the variant at the top of this
// file): each frontier entry gives its task a budget of tau_edges out-edges to
// scan (tau_edges = 1: one BFS level per round), and vertices of out-degree
// above heavy_degree (any value; 0: every vertex with an out-edge) go to the
// heavy pass. depth and stats as in bfs_vgc.
inline parlay::sequence<Dist>
bfs_vgc_edges(const Graph& g, VertexId s, size_t tau_edges,
              BfsVgcStats* stats = nullptr, Dist depth = VGC_DEPTH,
              EdgeId heavy_degree = detail::HEAVY_DEGREE) {
  detail::VgcParams prm{tau_edges, depth};
  prm.budget = detail::VgcBudget::Edges;
  prm.heavy_degree = heavy_degree;
  return detail::bfs_vgc_run(g, s, prm, stats);
}

} // namespace vgc
