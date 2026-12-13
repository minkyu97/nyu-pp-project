# Measurement results

CSV and log files written by `scripts/run_sweep.sh` (one CSV row per bench
process; the log has each run's full output), and PDFs made from them by
`scripts/plot_sweep.py`. All but `hashbag/` were measured on crunchy2 (AMD
Opteron 6272, 64 cores, 8 NUMA nodes); see bd memory `crunchy2`.

## Hash-bag frontier (ckpt.11, 2026-12-13; C++20, crunchy1)

`hashbag/`: `scripts/hashbag_sweep.sh` as written, on **crunchy1** only
(identical hardware to crunchy2, but a different host: never divide these
numbers by crunchy2's).

- **Setup:** rev f5a12c0 (PR #27 head), a fresh clone under
  `/scratch/ml10160/vgc-work/hashbag`, Release `-DVGC_WERROR=ON`, GCC 11.5,
  ctest 13/13, `bench --version` = f5a12c0 (clean). Graphs from
  `/scratch/ml10160/vgc-data`. 2 passes (pass 2 reversed), `--warmup 2
  --repeat 5`, timer slack 1 ns, every bench process under
  `/scratch/ml10160/vgc-bench.lock`. Impls: `seq` and `reach-seq` at 1
  worker; `reach-vgc`, `reach-vgc-hashbag`, `bfs-vgc`, `bfs-vgc-hashbag` (tau
  512, depth 32) at 1 2 4 8 16 32 48 64 workers; the five checkpoint graphs.
  340 processes, 2026-12-13 15:12 to 18:19 UTC, all `check ok`.
- **Load: heavy, from another user.** other_cpus median 10.70, max 62.84;
  332 of 340 processes above 2; 1-minute load average 4.21 to 125.76. **163
  of 170 settings are NOISY** (no process with other_cpus <= 2). Per the
  measurement rules the load was not waited out and nothing was re-measured,
  so these numbers are noisy throughout and must be quoted as such.
- **Spills: none.** Every one of the 160 hash-bag rows has `spilled=0`.
- **Files:** `hashbag-p{1,2}-crunchy1.{csv,log}` (run_sweep.sh output),
  `hashbag-sweep-crunchy1.out` (the driver's output),
  `table.txt` and `speedup-*.pdf` (`plot_sweep.py --host crunchy1`),
  `ratios.txt` and `ratios-all-workers.txt`
  (`scripts/hashbag_ratios.py`: hash-bag time / existing time per graph and
  worker count, with both sides' other_cpus; `!` marks pairs whose
  other_cpus differ by more than 4 CPUs, which mostly measure the load),
  `bfs-work.txt` (the driver's summary: the fastest bfs run per setting,
  with expansions, decreases, stale, capped, deferred).

Reading them:

- `reach-vgc-hashbag` is slower than `reach-vgc` in 10 of the 11 comparable
  pairs (both sides under similar load, no `!`) at any worker count: ratios
  1.12 to 2.63, geometric mean 1.43; the exception is africa at 64 workers
  (0.94). The gap grows with the worker count on roadNet and LiveJournal
  (1.4 to 2.6 at 16 to 64 workers). north-america has no comparable pair:
  at 1 to 32 workers the hash bag ran under far more load (other_cpus 13 to
  62 vs 5 to 7) and still came out even (0.85 to 1.05), while at 48 and 64
  workers `reach-vgc` did (44 to 49 vs 6 to 16), giving 0.15 and 0.22; so
  north-america is inconclusive, and the small ratios there are load. The
  grid's 0.56 at 64 workers is also a `!` pair. The frontier order does not
  change reach's work much, so this is mostly the container's cost: CAS
  inserts into a shared array and the scan of the chunks in use, against
  appends to per-worker buffers.
- `bfs-vgc-hashbag` against `bfs-vgc` mixes the container's cost with the
  hash-ordered frontier's effect on the searches' work (main README,
  Hash-bag frontier). On the road graphs (africa, north-america, roadNet)
  the hash order costs work: 14 to 30% more expansions, 1.6 to 8x the
  decreases and 1.5 to 5.6x the stale entries, and the hash bag is 5 to 39%
  slower where the load is comparable. On soc-LiveJournal1 it does less
  work from 16 workers on (6 to 12% fewer expansions, about 0.5 to 0.65x the
  decreases) and is faster: 0.86, 0.79, 0.73 at 16, 48, 64 workers. On the
  grid, work is within a few percent from 16 workers on and the hash bag is
  12 to 25% slower. Over the 26 pairs at any worker count without `!`, the
  geometric mean is 1.02, faster in 10.
- With this much load, differences of 10 to 20% between single settings
  are within the noise; the direction of the reach result and of the
  LiveJournal and road-graph BFS results holds across worker counts.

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
