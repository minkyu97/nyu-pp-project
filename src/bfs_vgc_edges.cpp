// bfs_vgc_edges.cpp
//
// The code of bfs_vgc_edges.h: copies of vgc_search and bfs_vgc_run from
// bfs_vgc.h with an edge budget, the lines that differ marked "edge budget".
// Compiled on its own, so that bfs_vgc's code elsewhere stays as it was (see
// the end of the comment in bfs_vgc_edges.h).
#include "bfs_vgc_edges.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "parlay/parallel.h"
#include "parlay/primitives.h"
#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_seq.h"
#include "bfs_vgc.h"
#include "die.h"
#include "graph.h"

namespace vgc::detail {

// vgc_search with an edge budget: expanding x costs max(1, deg(x)), a heavy
// hand-off (out-degree above heavy) costs 1, the budget stops at 0, and
// seeds with d = low, the round's smallest distance, are popped even after
// the budget ran out. Records the search's edges and seeds in x.
void vgc_search_edges(const VgcGraph& g, EdgeId heavy, VgcWorker& w,
                      VgcSearchMax& x, VgcEntry* seeds, size_t ns,
                      size_t budget, Dist limit, Dist low) {
  const EdgeId* off = g.off;
  const VertexId* adj = g.adj;
  Dist* d = g.d;
  std::vector<VgcEntry>& q = w.queue;
  std::sort(seeds, seeds + ns,
            [](VgcEntry a, VgcEntry b) { return a.d < b.d; });
  q.clear();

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

  const EdgeId edges_before = w.edges;
  size_t head = 0, si = 0;
  // Edge budget: a seed with d = low is popped whatever the budget; it comes
  // before any queue entry, whose distance is above low.
  while ((budget > 0 || (si < ns && seeds[si].d == low)) &&
         (head < q.size() || si < ns)) {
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
    // Edge budget: the cost of the entry, and the heavy threshold.
    const bool is_heavy = end - off[e.v] > heavy;
    size_t cost = is_heavy ? 1 : std::max<size_t>(1, end - off[e.v]);
    budget -= std::min(budget, cost);
    if (is_heavy) {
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
  // Edge budget: the per-search statistics.
  x.edges = std::max(x.edges, w.edges - edges_before);
  x.seeds = std::max(x.seeds, ns);
  // The budget ran out: the rest goes to the next round.
  w.deferred += (q.size() - head) + (ns - si);
  w.next.insert(w.next.end(), q.data() + head, q.data() + q.size());
  w.next.insert(w.next.end(), seeds + si, seeds + ns);
}

// bfs_vgc_run with vgc_search_edges, the heavy threshold heavy and the
// per-task cap task_cap.
parlay::sequence<Dist> bfs_vgc_edges_run(const Graph& g, VertexId s,
                                         VgcParams prm, EdgeId heavy,
                                         size_t task_cap,
                                         BfsVgcEdgesStats* stats) {
  check_bfs_args(g, s, "bfs_vgc_edges");
  if (prm.tau == 0)
    die("bfs_vgc_edges: tau must be at least 1");
  if (prm.depth < 1)
    die("bfs_vgc_edges: depth must be at least 1");
  parlay::sequence<Dist> dist(g.n, UNREACHED);
  dist[s] = 0;
  const VgcGraph vg{g.offsets.data(), g.edges.data(), dist.data()};

  std::vector<VgcWorker> ws(parlay::num_workers());
  std::vector<VgcSearchMax> xs(ws.size()); // edge budget
  const size_t max_tasks = std::max<size_t>(
      1, ws.size() * std::max<size_t>(1, prm.tasks_per_worker));

  BfsVgcEdgesStats st;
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
          budget = std::min(budget, task_cap); // edge budget: per-task cap
          size_t i = parlay::worker_id();
          vgc_search_edges(vg, heavy, ws[i], xs[i], frontier.data() + lo, c,
                           budget, limit, low); // edge budget
        },
        1);

    bool any_heavy = std::any_of(ws.begin(), ws.end(), [](const VgcWorker& w) {
      return !w.heavy.empty();
    });
    auto heavy_entries = any_heavy
                             ? collect(ws, &VgcWorker::heavy, vg.d, nullptr)
                             : parlay::sequence<VgcEntry>();
    parlay::parallel_for(
        0, heavy_entries.size(),
        [&](size_t i) {
          VgcEntry h = heavy_entries[i];
          VgcWorker& w = ws[parlay::worker_id()];
          w.expansions++;
          w.heavy_expansions++;
          w.max_d = std::max(w.max_d, h.d);
          const VertexId* a = vg.adj + vg.off[h.v];
          Dist dy = h.d + 1;
          parlay::blocked_for(0, vg.off[h.v + 1] - vg.off[h.v], HEAVY_GRAIN,
                              [&](size_t, size_t lo, size_t hi) {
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
    }
    for (const VgcSearchMax& x : xs) { // edge budget
      st.max_search_edges = std::max(st.max_search_edges, x.edges);
      st.max_search_seeds = std::max(st.max_search_seeds, x.seeds);
    }
    *stats = std::move(st);
  }
  return dist;
}

} // namespace vgc::detail
