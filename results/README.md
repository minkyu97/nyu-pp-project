# Measurement results

CSV and log files written by `scripts/run_sweep.sh` (one CSV row per bench
process; the log has each run's full output), and PDFs made from them by
`scripts/plot_sweep.py`.

## Store claim vs CAS (crunchy6, ckpt.14, 2026-12-13; C++20)

Bench rev a4123ef (PR #26: `reach-vgc-store`, `reach_vgc` claiming with a
relaxed load + store instead of a CAS), Release, `-std=c++20`,
`-DVGC_WERROR=ON`, GCC 11.5, built in its own clone
(`/scratch/ml10160/vgc-work/reach-store`), ctest 12/12 on crunchy6,
`bench --version` a4123ef without `-dirty`. `scripts/reach_store_sweep.sh` as
written, with `VGC_DATA_DIR=/scratch/ml10160/vgc-data`: reach-seq at 1
worker, reach-vgc and reach-vgc-store (tau 512) at 1, 2, 4, 8, 16, 32, 48 and
64 workers, the five checkpoint graphs, `--warmup 2 --repeat 5`, 1 ns slack;
two passes (pass 2 reverses graphs, impls and workers), every bench process
under `/scratch/ml10160/vgc-bench.lock`. 85 settings, 170 processes, all
`check ok`; no other timing ran on crunchy6 meanwhile.

| Files | What |
|---|---|
| `reach-store-p1-crunchy6` | pass 1 |
| `reach-store-p2-crunchy6` | pass 2 (reversed) |
| `reach-store-crunchy6.out` | the driver's output: plan, load and duplicate summaries |
| `reach-store/table.txt`, `reach-store/speedup-*.pdf` | `uv run scripts/plot_sweep.py --host crunchy6 --out results/reach-store results/reach-store-p1-crunchy6.csv results/reach-store-p2-crunchy6.csv` |
| `reach-store/compare.txt`, `store-vs-cas.pdf`, `duplicates.pdf` | `uv run scripts/reach_store_compare.py --out results/reach-store --ref results/reach-baselines-p1-crunchy5.csv results/reach-baselines-p2-crunchy5.csv -- results/reach-store-p1-crunchy6.csv results/reach-store-p2-crunchy6.csv` |
| `reach-baselines-p{1,2}-crunchy5` | the crunchy5 reachability-baselines sweep (rev 61b9efa; copied unchanged from branch `cxx20-results`), the reference of the agreement check |

Load: **every setting is NOISY.** Another user's three `julia` jobs (nice
10, about 9 CPUs) ran throughout: `other_cpus` median 9.27, max 9.95, 170 of
170 processes above 2 (by workers: median 9.2-9.4 up to 48 workers, 8.2 at
64); 1-minute load 12.4 before pass 1 and 20.9 before pass 2, 10.2-32.6 at
run starts. As decided, the load was not waited out and nothing was
re-measured: each value is the faster of 2 noisy processes. The two
processes of a setting differ by a median of 2-9% (by worker count) and at
most 24%. Up to 48 workers the other jobs left at least 7 cores idle;
at 64 workers our workers share cores with them, so 64-worker numbers are
the least reliable.

Store over CAS (`compare.txt`, reach-vgc time / reach-vgc-store time):

| Graph | 1 | 16 | 48 | 64 workers |
|---|--:|--:|--:|--:|
| roadNet-CA | 1.12x | 1.16x | 1.20x | 1.27x |
| LiveJournal | 1.09x | 1.21x | 1.36x | 0.85x |
| africa | 1.46x | 1.28x | 1.22x | 1.01x |
| north-america | 1.57x | 1.40x | 1.10x | 1.05x |
| grid | 1.18x | 1.09x | 0.98x | 1.02x |

On the large road graphs the store claim is 1.43-1.65x faster at 1-8
workers and 1.28-1.40x at 16, well outside the process spread; at 32-64 workers the
ratio scatters around 1 (0.81-1.22x), within the noise of this load. At 1
worker the store claim lifts reach-vgc from 0.46-0.48x to 0.70-0.72x of
reach-seq on africa and north-america: the CAS is 60-67% of reach-vgc's time
above reach-seq's there (africa 6.67 s CAS, 4.59 s store, 3.20 s
reach-seq; north-america 19.97, 12.71, 9.17 s). The duplicate work stays small: duplicate edge visits
at most 0.137% of `edges_traversed` (LiveJournal, 64 workers; roadNet-CA
0.13%, grid 0.079%, africa 0.003%, north-america 0.001%) and duplicate
expansions at most 0.113% of the reached vertices (roadNet-CA, 64 workers);
both are 0 at 1 worker in every process, and grow with the worker count.

Agreement with crunchy5 (`compare.txt`, crunchy6 / crunchy5 times, a check
across hosts and builds, not a speedup): at 1 worker reach-seq, whose code is
the same in both builds, gives 1.005-1.045 and reach-vgc 1.012-1.050; per
graph the two differ by at most 2.3 points (roadNet-CA 1.046 vs 1.023). So
the GCC 11 encoding change in reach-vgc's claim loop (the constant 1 of
`cmpxchg` in `%cl` instead of `%r15b`, see PR #26) does not show beyond the
host difference, which is inside the 1-7% agreement seen between crunchy5
and crunchy2. At 2-16 workers reach-vgc gives 0.91-1.09 (crunchy5 /
crunchy2 earlier: 0.93-1.06), at 32-64 workers 0.80-1.50, which is this
sweep's load (crunchy5 was quiet).

## C++17 files (crunchy2; superseded)

The files in the sections below were measured on crunchy2 (AMD Opteron 6272,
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

### Preliminary files (2026-12-12; not report numbers)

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

### Final sweep (ckpt.5, 2026-12-12; C++17, superseded)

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

### Tau and depth study (ckpt.6, 2026-12-12; C++17, superseded)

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
