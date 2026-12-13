// bench_hashbag.cpp
//
// The hash-bag variants for bench (apps/bench.cpp), in a translation unit of
// their own; see the declarations in bench.cpp for why.
#include <cstddef>

#include "parlay/sequence.h"

#include "bfs_common.h"
#include "bfs_vgc.h"
#include "bfs_vgc_hashbag.h"
#include "graph.h"
#include "hash_bag.h"
#include "reach_vgc.h"
#include "reach_vgc_hashbag.h"

using vgc::Dist;
using vgc::Graph;
using vgc::Reach;
using vgc::VertexId;

parlay::sequence<Reach> bench_reach_vgc_hashbag(const Graph& g, VertexId s,
                                                size_t tau,
                                                vgc::ReachStats* stats,
                                                vgc::HashBagStats* bag_stats) {
  return vgc::reach_vgc_hashbag(g, s, tau, stats, bag_stats);
}

parlay::sequence<Dist> bench_bfs_vgc_hashbag(const Graph& g, VertexId s,
                                             size_t tau, Dist depth,
                                             vgc::BfsVgcStats* stats,
                                             vgc::HashBagStats* bag_stats) {
  return vgc::bfs_vgc_hashbag(g, s, tau, stats, depth, bag_stats);
}
