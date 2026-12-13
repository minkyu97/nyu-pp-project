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

## Profiling with scheduler augmentation (ckpt.24, 2026-12-13; C++20)

`profile/profile-crunchy5-20261213T140754Z/` is one run of
`scripts/profile_sweep.py run` with its defaults: frontier, bfs-vgc and
reach-vgc on grid_1000_100000, africa_sym and soc-LiveJournal1 at 1, 16 and
64 workers, one `vgc_profile` process each (2 s warmup, one unprofiled run,
one profiled run, output checked), every process under
`/scratch/ml10160/vgc-bench.lock`. See README.md, section Profiling, for what
`vgc_profile` measures.

- Host crunchy5 (4x AMD Opteron 6272, 64 cores, 8 NUMA nodes), GCC 11.5,
  `cmake -DCMAKE_BUILD_TYPE=Release -DVGC_PROFILE=ON -DVGC_WERROR=ON`
  (ctest 14/14 there); rev 47c949a (PR #22), `external/schedaug` at e89af55.
  On the same host, `scripts/check_timed_code.sh 61b9efa g++` found bench's
  disassembly identical to main's (581 functions, binaries byte-identical).
- 2026-12-13 14:07:56 to 14:13:57 UTC, 27 processes, all `check ok`.
- Load: other_cpus (CPUs busy with anything else during a process) median
  0.47, max 1.53; 0 of 27 runs NOISY (other_cpus > 2). Load average 1.47 at
  the start (the build and tests had just ended), 13.03 at the end; the
  per-run load1 (1.41-23.60) is mostly our own 64-worker runs.

Files: `summary.csv` (one row per process), `profile.log` (commands, full
output, uptime and top at the start and the end), `<graph>.<impl>.<P>.rounds.csv`
and `.grain.csv` (`vgc_profile --rounds-out` and `--grain-out`), and from
`uv run scripts/profile_sweep.py plot --fork-cost-ns 50 <dir>`:
`profile-table.txt`, `rounds-64w.pdf` (each round at its work and W/S) and
`grain-64w.pdf` (pardo sub-dags at w and w/f; the dashed line is 50 ns, the
cost of a fork the paper measured on its machine, not measured here). The
three per-round CSVs of frontier on the grid (59,049 rows, 2.6 MB each) are
over the repository's 500 KB file limit and not in git (`profile/.gitignore`);
they are on crunchy5 in
`/scratch/ml10160/vgc-work/profiling/results/profile/` and on the laptop.
The committed table and plots were made with them.

At 64 workers (T: wall time; W, S: work and span; per round: median over
rounds 0 to R-1; idle: (P*T - W) / (P*T)):

| Graph | Impl | Rounds | W | S | W/S | W/S per round | S per round | W / fork | idle |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| grid | frontier | 59,049 | 61.6 s | 3.97 s | 15.5 | 15.7 | 64 us | 9.0 us | 89% |
| grid | reach-vgc | 1,684 | 17.2 s | 0.34 s | 51 | 56 | 179 us | 9.0 us | 53% |
| grid | bfs-vgc | 1,846 | 20.2 s | 0.56 s | 36 | 37 | 288 us | 51 us | 56% |
| africa | frontier | 3,312 | 29.1 s | 0.50 s | 58 | 68 | 111 us | 3.6 us | 70% |
| africa | reach-vgc | 117 | 16.0 s | 0.15 s | 111 | 197 | 503 us | 19 us | 27% |
| africa | bfs-vgc | 104 | 14.0 s | 0.38 s | 37 | 41 | 2.9 ms | 289 us | 50% |
| LiveJournal | frontier | 14 | 8.6 s | 64 ms | 135 | 46 | 407 us | 32 us | 23% |
| LiveJournal | reach-vgc | 4 | 4.2 s | 39 ms | 108 | 85 | 6.6 ms | 104 us | 8% |
| LiveJournal | bfs-vgc | 3 | 9.0 s | 222 ms | 40 | 15 | 36 ms | 1.9 ms | 39% |

What it shows:

- On the grid, frontier's span is its round count: 59,049 rounds of about
  64 us of span each (the scan, the edge loop and the filter of a round, each
  a fork tree, one after the other) give S = 3.97 s. Each round has W/S of
  only about 16, so 64 workers are idle most of the time (89% of P*T is idle
  or scheduler time). VGC cuts the rounds 32-35x and S 7-12x, and its rounds
  carry about 10x more work each (median 10 ms vs 1 ms), with W/S 37-56.
- On africa, frontier rounds already have W/S about 68, so per-round
  parallelism is not the limit; the 3,312 round barriers and the work growth
  are (W grows 3.9x from 1 to 64 workers). reach-vgc cuts S 3.5x with
  117 rounds; bfs-vgc only 1.3x, since its local searches are long
  sequential chains (2.9 ms of span per round).
- On LiveJournal (14 BFS levels), VGC does not help: bfs-vgc's span is 3.5x
  frontier's, its 3 rounds being few long sequential searches (W/fork
  1.9 ms).
- Granularity: no pardo sub-dag has work per fork near the cost of a fork;
  the bulk of the work sits at w/f of 1-10 us (frontier) and 10 us-1 ms
  (VGC), so fork overhead is not what limits any of them.

Caveats:

- `vgc_profile` times are not bench times: it runs the fork's scheduler with
  the strand timers on. Use bench (results of ckpt.21) for every time and
  speedup; use these files only for W, S, rounds and granularity.
- P*T - W is idle time and scheduler overhead (spawning, stealing, waiting at
  joins, sleeping) together; they are not measured apart.
- W is strand wall time, so it includes cache-miss and memory stalls: W grows
  with P (grid frontier 12.8 s at 1 worker, 61.6 s at 64) because of memory
  contention across the 8 NUMA nodes, not only extra operations.
- The dag depends on P: ParlayLib's default parallel_for grain is
  (n / (128 P)), and bfs-vgc runs 2 tasks per worker per round. So W/S at one
  worker is not the parallelism available to 64 (bfs-vgc at 1 worker has
  W/S 1.8 by construction); compare W/S at the same P.
- One process per setting, as planned; not repeated.
