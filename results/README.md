# Measurement results

CSV and log files written by `scripts/run_sweep.sh` (one CSV row per bench
process; the log has each run's full output), and PDFs made from them by
`scripts/plot_sweep.py`. All were measured on crunchy2 (AMD Opteron 6272,
64 cores, 8 NUMA nodes); see bd memory `crunchy2`.

**Every file listed below is a C++17 build and is superseded.** On
2026-12-12 the project moved to C++20 (PR #18), which changes ParlayLib's
idle-worker wake path (`std::atomic_wait`), so all experiments are re-run on
main under C++20 (nyu-pp-project-ckpt.21). These C++17 files are kept for
reference only; the report and slides must not quote them.

Every speedup of reach-vgc (b) in these files divides by seq, a BFS that
writes 4-byte distances, while reach-vgc writes 1-byte flags; that comparison
favours (b). The fair baselines are reach-seq and reach-frontier (README,
section Implementations), measured with `scripts/reach_baselines_sweep.sh`
(nyu-pp-project-ckpt.23). Given reach-seq rows, `plot_sweep.py` divides the
reachability impls by reach-seq only.

## Preliminary files (2026-12-12; not report numbers)

These come from earlier versions of `run_sweep.sh`, so their headers differ
from the one it writes now: none has the `depth` column, and
`baseline-seq-crunchy2.csv` has no `bench_args` either. `plot_sweep.py`
reads them by column name, so the missing columns are just empty. Each file
was measured with one bench build (the `rev` column) and one timer slack:

| File | rev | Timer slack | What | Rows with `other_cpus` > 2 |
|---|---|---|---|---|
| `baseline-seq-crunchy2` | c516594 | 50 us, inherited (bench did not set it yet) | seq, seq-prefetch, 1 worker, 5 graphs | 0 of 10 |
| `seq-frontier-crunchy2` | f80131c | 1 ns, set by bench | seq, seq-prefetch, frontier (a) at 1..64 workers, 5 graphs | 43 of 50 |
| `slack-1ns-crunchy2{,-r2,-r3}` | f80131c | 1 ns | frontier at 64 workers, africa and grid, `--repeat 10` | 5 of 6 |
| `slack-os-crunchy2{,-r2,-r3}` | f80131c | 50 us (`--os-timer-slack`) | the same | 5 of 6 |

Most rows were measured while other work ran (`other_cpus` > 2: our own
agents' unlocked builds and another user's jobs), so the values are
preliminary. The slack comparison was inconclusive at that noise level
(follow-up: nyu-pp-project-ckpt.16).

The PDFs (`speedup-vs-seq.pdf`, `speedup-vs-seq-prefetch.pdf`,
`speedup-at-max-workers.pdf`, `speedup-at-48-workers.pdf`) are made from
`seq-frontier-crunchy2.csv` alone, so every speedup divides by a baseline of
the same rev:

    uv run scripts/plot_sweep.py results/seq-frontier-crunchy2.csv
    uv run scripts/plot_sweep.py --bar-workers 48 results/seq-frontier-crunchy2.csv

`baseline-seq-crunchy2.csv` is a different build with a different slack.
`plot_sweep.py` keeps it apart (os-slack, `rev=c516594`), and never divides
f80131c runs by it.

## Final sweep (ckpt.5, 2026-12-12; C++17, superseded)

bench rev ca5a206 (branch `vgc-all`), 1 ns timer slack, `--warmup 2
--repeat 5`. Implementations: seq and seq-prefetch at 1 worker; frontier (a),
reach-vgc (b, reachability only, tau 512) and bfs-vgc (c, tau 512, depth 32)
at 1, 2, 4, 8, 16, 32, 48 and 64 workers. Graphs: the five checkpoint graphs.
130 settings.

| Files | What |
|---|---|
| `final-p1-crunchy2` | pass 1 over all settings (graph, impl, workers ascending) |
| `final-p2-crunchy2` | pass 2 in reverse order (graphs, impls, workers descending) |
| `final-retry1-*-crunchy2` | the 14 settings that had no row with `other_cpus` <= 2 after both passes, rerun on a quiet machine |
| `final/table.txt`, `final/*.pdf` | `uv run scripts/plot_sweep.py --out results/final results/final-*.csv` |

Every setting has at least one clean row (`other_cpus` <= 2), so the table
has no NOISY entry. The value is the minimum over two clean processes for 33
settings and over one for the other 97 (the other process was noisy, mostly
another user's jobs during pass 1).

## Tau and depth study (ckpt.6, 2026-12-12; C++17, superseded)

Same build and slack as the final sweep (ca5a206, 1 ns), `--warmup 2
--repeat 3`, one process per setting, parameter values in shuffled order.
Graphs: roadNet-CA, africa, north-america and grid_1000_100000, at 1 and 64
workers.

| Files | What |
|---|---|
| `study-bfsvgc-tau<T>-crunchy2` | bfs-vgc, tau = 2^4 .. 2^14, depth 32 |
| `study-bfsvgc-depth<D>-crunchy2` | bfs-vgc, depth 1 .. 256 and uncapped (2147483647), tau 512 |
| `study-reach-tau<T>-crunchy2` | reach-vgc, tau = 2^4 .. 2^14 |
| `study-retry1-*-crunchy2` | the 3 roadNet settings at 64 workers whose first run had `other_cpus` > 2 |
| `study/*.pdf`, `study/*.txt` | the commands below |

    S="results/study-*.csv results/final-*.csv"
    uv run scripts/plot_sweep.py --out results/study --tau-study bfs-vgc --param tau --workers 1,64 $S
    uv run scripts/plot_sweep.py --out results/study --tau-study bfs-vgc --param depth --workers 1,64 $S
    uv run scripts/plot_sweep.py --out results/study --tau-study reach-vgc --param tau --workers 1,64 $S

Every setting has a clean row; the tables have no NOISY entry. The default
settings (tau 512, depth 32) also take their final-sweep rows, so they are a
minimum over up to 5 processes while the other values are over 1.

Caveat: at 64 workers, clean processes of the same setting differ by up to
about 1.5x on africa, north-america and the grid (for example bfs-vgc on
africa at the defaults: 0.390, 0.434 and 0.608 s), while the repeats within a
process agree to a few percent. Differences smaller than that between
single-process points on those graphs are not significant. roadNet-CA and all
1-worker runs are stable to a few percent.

## Edge budget: bfs-vgc vs bfs-vgc-edges (ckpt.20, 2026-12-13; C++20)

Host crunchy2 only. bench rev 46a92fd (PR #25 head, a clean clone under
`/scratch/ml10160/vgc-work/bfs-vgc-edges`; `bench --version` 46a92fd, not
dirty). GCC 11.5, Release, `-DVGC_WERROR=ON`; ctest 12/12 on the host before
the sweep. `scripts/bfs_vgc_edges_sweep.sh` as written: 1 ns timer slack,
`--warmup 2 --repeat 5`, 2 passes (pass 2 reverses graphs, impls and worker
counts), every bench process under `/scratch/ml10160/vgc-bench.lock`. seq at
1 worker; frontier, bfs-vgc (tau 512, depth 32) and bfs-vgc-edges (tau 2048
edges, depth 32, heavy degree 1024) at 1, 2, 4, 8, 16, 32, 48 and 64
workers; soc-LiveJournal1, africa_sym and grid_1000_100000. 2 x 75
processes, 2026-12-13 13:47-14:35 UTC, all `check ok`.

| Files | What |
|---|---|
| `bfs-vgc-edges-p1-crunchy2`, `bfs-vgc-edges-p2-crunchy2` | pass 1 and pass 2 (CSV and log) |
| `bfs-vgc-edges/sweep-crunchy2.out` | the driver's output: plan, uptime and top per pass, load summary |
| `bfs-vgc-edges/table.txt`, `bfs-vgc-edges/*.pdf` | the commands below |

    S="results/bfs-vgc-edges-p1-crunchy2.csv results/bfs-vgc-edges-p2-crunchy2.csv"
    uv run scripts/plot_sweep.py --host crunchy2 --out results/bfs-vgc-edges $S
    uv run scripts/plot_sweep.py --host crunchy2 --out results/bfs-vgc-edges --bar-workers 48 $S

Load: `other_cpus` median 0.48, max 1.72 over the 150 processes, none above
2, so no setting is NOISY. Every value is the best of 2 clean processes. The
1-minute load average ranged 1.56-41.04; the high end is our own 64-worker
bench (other_cpus, which excludes it, stayed below 2).

The "vs bfs-vgc" column of the table is bfs-vgc's time over bfs-vgc-edges's
at the same worker count (best of 2 each):

| Graph | 1 | 16 | 48 | 64 workers |
|---|---|---|---|---|
| soc-LiveJournal1 | 0.78x | 1.56x | 1.24x | 0.86x |
| africa_sym | 1.12x | 1.10x | 1.05x | 1.23x |
| grid_1000_100000 | 1.05x | 1.02x | 1.00x | 0.96x |

How to read it:
- **africa and grid: the budget changes nothing.** Rounds are equal (104 and
  1846) and `edges_examined` is within 0.2%; the largest search scans 0.1-1.2M
  edges (africa) and 7-119K (grid) with many seeds, so the budget does not
  bind. The 5-12% edge of bfs-vgc-edges at 1 worker, the same in both passes,
  is then most likely compiled code (the variant is its own translation unit,
  inlined differently), not the budget; this is an inference from equal work,
  not measured (the asm comparison covers only bfs-vgc's code). At 48-64 workers on africa the two passes of each impl differ
  by up to 25% (e.g. bfs-vgc at 64: 0.445 and 0.568 s), so ratios there are
  within noise.
- **LiveJournal: the budget binds in the first local-search round**, whose
  seeds are the source's 20,292 neighbours. With the vertex budget a task
  covers almost everything reachable (3 rounds, `deferred` 0 at 1 worker);
  with the edge budget a task stops at seeds x 2048 edges and defers the rest
  (`deferred` 1.4-2.5M, 4 rounds, `max_frontier` 1.4-1.8M instead of
  20K-890K). That spreads the work over more parallel tasks: 1.15-1.61x at
  4-48 workers. At 1-2 workers it costs one more round and about 15% more
  edges, hence 0.78-0.89x.
- **LiveJournal at 64 workers: no gain (0.86x; passes 1.01x and 0.86x).** In
  the large round the budget does not bind: the largest search has 14-15K
  seeds, a budget of about 29M edges, and scans 2.0-2.2M (`max_search_edges`;
  2.6-2.7M at 48 workers, 4.5-5.6M at 16), against 86M edges in the whole
  run, i.e. 675K per task on average over 128 tasks.

## Per-task cap: bfs-vgc-edges --task-cap (ckpt.20, 2026-12-13; C++20)

Host crunchy2 only. bench rev 6fa1ccb (PR #25 head, a fresh Release build in
the clone under `/scratch/ml10160/vgc-work/bfs-vgc-edges`; `bench --version`
6fa1ccb, not dirty). GCC 11.5, `-DVGC_WERROR=ON`; ctest 12/12 on the host
before the sweep. `scripts/bfs_vgc_edges_cap_sweep.sh` as written: 1 ns timer
slack, `--warmup 2 --repeat 5`, 2 passes (pass 2 reverses the groups and,
within each, graphs, impls and worker counts), every bench process under
`/scratch/ml10160/vgc-bench.lock`; 2 x 45 processes, 2026-12-13
15:49-16:18 UTC, all `check ok`, plan check passed.
- References from the same build: seq (1 worker), bfs-vgc (tau 512, depth
  32) and bfs-vgc-edges without a cap (tau 2048, depth 32, heavy 1024) on
  soc-LiveJournal1 at 1, 16, 32, 48, 64 workers, and on africa_sym and
  grid_1000_100000 at 1 and 64.
- bfs-vgc-edges with `--task-cap` B = 131072, 262144, 524288 (2^17, 2^18,
  2^19) on soc-LiveJournal1 at 16, 32, 48, 64 workers, and on africa and grid
  at 1 and 64 (controls).

| Files | What |
|---|---|
| `bfs-vgc-edges-cap-p<pass>-<group>-crunchy2` | one CSV and log per pass and group: `ref`, `ref-ctl`, `cap<B>`, `cap<B>-ctl` |
| `bfs-vgc-edges-cap/sweep-crunchy2.out` | the driver's output: plan, uptime and top per group, load summary |
| `bfs-vgc-edges-cap/table.txt`, `bfs-vgc-edges-cap/*.pdf` | the commands below |

    S=$(ls results/bfs-vgc-edges-cap-p[12]-*-crunchy2.csv)
    uv run scripts/plot_sweep.py --host crunchy2 --out results/bfs-vgc-edges-cap $S
    uv run scripts/plot_sweep.py --host crunchy2 --out results/bfs-vgc-edges-cap --bar-workers 48 $S

Load: `other_cpus` median 0.77, max 2.06 over the 90 processes; 1 above 2
(the cap 2^18 run on LiveJournal at 48 workers in pass 1), so its setting
takes the clean pass-2 process; no setting is NOISY. 1-minute load average
0.67-20.16 (the high end is our own 64-worker bench).

LiveJournal, speedup of each cap over bfs-vgc / over uncapped bfs-vgc-edges
(best of 2 processes each, same session):

| Cap B | 16 | 32 | 48 | 64 workers |
|---|---|---|---|---|
| none (bfs-vgc-edges) | 1.33x / 1 | 1.29x / 1 | 1.20x / 1 | 1.19x / 1 |
| 2^17 | 1.59x / 1.19x | 1.56x / 1.20x | 1.31x / 1.09x | 1.26x / 1.06x |
| 2^18 | 1.49x / 1.12x | 1.44x / 1.11x | 0.87x / 0.73x | 1.14x / 0.96x |
| 2^19 | 1.41x / 1.06x | 1.37x / 1.06x | 1.24x / 1.03x | 1.32x / 1.11x |

`max_search_edges` on LiveJournal (the two passes): uncapped 4.1-4.7M at 16
workers, 3.0-3.2M at 32, 2.1-2.8M at 48, 1.8M at 64; with 2^17 1.7M, 1.1-1.2M,
0.78-0.88M, 0.58-0.62M; with 2^19 1.9-2.0M, 0.84-0.87M, 0.52M, 0.52M.

How to read it:
- **The cap binds on LiveJournal, and 2^17 is the best cap at 16 and 32
  workers** (1.19-1.20x over the uncapped edge budget, 1.56-1.59x over
  bfs-vgc; both passes agree within 3-6%). It takes 6-7 rounds instead of 4,
  but examines fewer edges (69-77M instead of 85-86M), because smaller
  searches leave fewer vertices to be re-relaxed later.
- **The largest search does not shrink to B.** With B = 2^17 it is still
  0.6-1.7M edges: seeds at the round's smallest distance are popped whatever
  the budget, and a task of the big round has thousands of them (the bound is
  max(c * H, B + H - 1)). The forced pops, not the budget, are now the floor,
  as the stats-only `--tau 1` probe predicted (about 0.5M).
- **At 48-64 workers the gain is within noise.** The two processes of one
  setting differ by up to 35% there (e.g. 2^19 at 64 workers: 0.182 and
  0.134 s; 2^18 at 48: 0.131 s in the noisy pass-1 process, 0.200 s in the
  clean pass-2 one, which is why that cell reads 0.87x). Uncapped
  bfs-vgc-edges over bfs-vgc at 64 workers was 0.86x in the first sweep and
  is 1.19x here. Read 1.03-1.11x over the uncapped edge budget at 48-64 as
  "no clear change".
- **Controls.** grid: unchanged (the largest search is 119K edges at 1 worker
  and 6-8K at 64, below every cap; rounds and edges equal; 0.97-1.00x).
  africa at 64 workers: unchanged rounds (104) and searches below the cap;
  0.97x. africa at 1 worker: the cap binds there (one task holds the whole
  frontier; the largest search is 1.2M edges uncapped), so rounds go from 104
  to 116-325 and time is 2-4% slower (0.96-0.98x).
