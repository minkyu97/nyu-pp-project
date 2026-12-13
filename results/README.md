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
