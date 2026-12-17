# Measurement results

CSV and log files written by `scripts/run_sweep.sh` (one CSV row per bench
process; the log has each run's full output, with `uptime` and `top` before
each pass), and tables and PDFs made from them by `scripts/plot_sweep.py`.

## C++20 results (ckpt.21, 2026-12-12): the report numbers

Bench rev d65f463 (main with #14-#18: C++20, `std::atomic_ref`), Release,
`-std=c++20`, built and ctest-passed (10/10) on each host. `--warmup 2
--repeat 5`, 1 ns timer slack (bench default) unless stated, defaults tau 512
and depth 32; only `PARLAY_NUM_THREADS` varies. Files are named
`cxx20-<experiment>-*-<host>`.

One experiment per machine: the four hosts (crunchy1, crunchy2, crunchy5,
crunchy6) are identical (4x AMD Opteron 6272, 64 cores, 8 NUMA nodes,
251 GB, GCC 11.5), and each experiment measures its own seq and seq-prefetch
baselines on its own host, so a speedup never divides numbers from two
machines.

Load: the hosts are shared with other users, and their load was not waited
out. Each experiment ran exactly its planned processes; NOISY settings
(no process with `other_cpus` <= 2) were not re-measured. A setting's value
is the best over its processes: the fastest clean one, else the fastest noisy
one, marked NOISY in the tables and `*` in the plots. `other_cpus` is the CPUs
others used during a run; the 1-minute load average logged before a pass
includes our own previous 64-worker runs, so it overstates others' load.

Every speedup of reach-vgc (b) in the final sweep, the spread check and the
C++17 files divides by seq, a BFS that writes 4-byte distances, while
reach-vgc writes 1-byte flags; that comparison favours (b). The fair
baselines are reach-seq and reach-frontier (README, section
Implementations), measured with `scripts/reach_baselines_sweep.sh`
(nyu-pp-project-ckpt.23, below). Given reach-seq rows, `plot_sweep.py`
divides the reachability impls by reach-seq only.

Graphs covered by each experiment (R = roadNet-CA_sym, L = soc-LiveJournal1,
O = com-orkut_sym, A = africa_sym, N = north-america_sym, G =
grid_1000_100000; L and O are the small-diameter controls, the others have
large diameters):

| Experiment | Host | Rev | Graphs |
|---|---|---|---|
| Final thread sweep | crunchy2 | d65f463 | R L A N G |
| com-orkut thread sweep | crunchy2 | 0a62711 | O |
| Tau and depth study | crunchy5 | d65f463 | R A N G |
| Tau and depth study, controls | crunchy5 | 0a62711 | L O |
| Spread check | crunchy6 | d65f463 | A N G |
| Timer slack | crunchy1 | d65f463 | A G |
| Reachability baselines | crunchy5 | 61b9efa | R L A N G |
| One-arm study: tau only, cap only | crunchy1, crunchy5, crunchy6 | 0a62711 | R A N G |

### Final thread sweep (crunchy2)

seq and seq-prefetch at 1 worker; frontier (a), reach-vgc (b, reachability
only) and bfs-vgc (c) at 1, 2, 4, 8, 16, 32, 48 and 64 workers; the five
checkpoint graphs: 130 settings, two passes in opposite orders (pass 2
reverses graphs, impls and workers), 260 processes, all `check ok`.

| Files | What |
|---|---|
| `cxx20-final-p1-crunchy2` | pass 1 (graph, impl, workers ascending) |
| `cxx20-final-p2-crunchy2` | pass 2 (all three orders reversed) |
| `final/table.txt`, `final/*.pdf` | `uv run scripts/plot_sweep.py --host crunchy2 --out results/final results/cxx20-final-*-crunchy2.csv` |

Load: `other_cpus` median 0.82, max 9.18; 77 of 260 processes above 2 (root
jobs such as a `find` over the file system, and other users); the 1-minute
load was 3.4 before pass 1. No setting is NOISY: each has a clean process,
53 settings are the best of 2 clean processes and 77 rest on one clean
process (the other was noisy).

At 48 and 64 workers a single process can be up to about 1.5x slower than
another of the same setting (spread check below), so a value that rests on one
or two processes is uncertain by that much there; below 32 workers processes
agree within a few percent.

### com-orkut thread sweep (crunchy2, ckpt.25, 2026-12-13)

com-orkut_sym (n 3,072,627, m 234,370,166, symmetric; 7 BFS levels from the
default source) as a second small-diameter control. Bench rev 0a62711 (main
after #20 and #21; the impls' hot loops are unchanged since d65f463),
Release with `-DVGC_WERROR=ON`, GCC 11.5, `-std=c++20`, ctest 12/12,
`bench --version` 0a62711 without `-dirty`. Every bench impl: seq,
seq-prefetch and reach-seq at 1 worker; frontier (a), reach-frontier,
reach-vgc (b) and bfs-vgc (c) at 1, 2, 4, 8, 16, 32, 48 and 64 workers;
`--warmup 2 --repeat 5`, tau 512, depth 32. Two passes, the second with
impls and workers reversed: 35 settings, 70 processes, all `check ok`.
Every ratio divides by this sweep's own baselines: BFS impls by seq and
seq-prefetch, reachability impls by reach-seq.

| Files | What |
|---|---|
| `cxx20-orkut-p{1,2}-crunchy2` | the two passes |
| `orkut/table.txt`, `orkut/*.pdf` | `uv run scripts/plot_sweep.py --host crunchy2 --out results/orkut results/cxx20-orkut-p*-crunchy2.csv` |
| `final/table-with-orkut.txt` | the same command with `results/cxx20-final-*-crunchy2.csv` added (each rev its own setting with its own baselines; its PDFs are not kept, their legend would double) |

Load: heavy. Another user's `lean` builds took 1-2 CPUs and more
throughout: `other_cpus` median 3.05, max 18.19; 69 of 70 processes above 2;
the 1-minute load was 18.9 before pass 1. 34 of the 35 settings are NOISY,
including all three baselines (seq 4.81, seq-prefetch 17.82, reach-seq 5.64
in their best processes); only reach-frontier at 1 worker has a clean
process. So every ratio is marked `*`; noise inflates times, mostly at 64
workers.

Rounds: frontier and reach-frontier 7, reach-vgc and bfs-vgc 4; bfs-vgc
examines 1.19x the edges at 64 workers (279.8M of 234.4M). reach-seq takes
0.68 of seq's time.

### Tau and depth study (crunchy5)

bfs-vgc with tau = 2^4 .. 2^14 (depth 32) and with depth 1, 2, 4, ..., 256
and uncapped (2147483647) at tau 512; reach-vgc with tau = 2^4 .. 2^14; on
roadNet-CA_sym, africa_sym, north-america_sym and grid_1000_100000 at 1 and
64 workers: one `run_sweep.sh` pass per parameter value, values in shuffled
order, `--repeat 5`. Its own seq and seq-prefetch baselines (1 worker) were
measured before and after (2 processes each). 272 processes, all `check ok`.
bfs-vgc at tau 512, depth 32 is both a tau and a depth point, so it is the
best of 2 processes; every other setting is one process.

| Files | What |
|---|---|
| `cxx20-study-bfsvgc-tau<T>-crunchy5` | bfs-vgc by tau |
| `cxx20-study-bfsvgc-depth<D>-crunchy5` | bfs-vgc by depth |
| `cxx20-study-reach-tau<T>-crunchy5` | reach-vgc by tau |
| `cxx20-study-seq{1,2}-crunchy5` | the baselines |
| `study/*.pdf`, `study/*.txt` | the commands below |

    S="results/cxx20-study-*-crunchy5.csv"
    uv run scripts/plot_sweep.py --host crunchy5 --out results/study --tau-study bfs-vgc --param tau --workers 1,64 $S
    uv run scripts/plot_sweep.py --host crunchy5 --out results/study --tau-study bfs-vgc --param depth --workers 1,64 $S
    uv run scripts/plot_sweep.py --host crunchy5 --out results/study --tau-study reach-vgc --param tau --workers 1,64 $S

(each with its table on stdout, saved as the `.txt` of the same name).

Load: another user's Julia jobs ran throughout: `other_cpus` median 3.00,
max 7.64; 213 of 272 processes above 2; the 1-minute load was 4.8 before
the first run. NOISY settings: 84 of 88 in the bfs-vgc tau study, 34 of 80
in the depth study, 81 of 88 in the reach-vgc tau study, and 2 of the 8
baseline settings (seq on grid_1000_100000, seq-prefetch on roadNet-CA_sym). Single-process
points at 64 workers can be off by up to about 1.5x (spread check), so only
trends larger than that, or consistent over several parameter values, are
meaningful there; 1-worker points agree within a few percent.

Findings (the same as with C++17):
- bfs-vgc by tau: at 1 worker the time is flat within 7% (edges examined /
  m 0.93-1.10); rounds fall about 2x from tau 16 to about 256 and then stay
  flat. At 64 workers tau 512 is the best or within the noise.
- bfs-vgc by depth: depth matters. Depth 1 is the slowest everywhere (1.4-1.6x
  at 1 worker, 3.8-10x at 64 workers, up to 59,049 rounds on the grid);
  uncapped depth cuts rounds to 4-169 but examines up to 6.3x the edges at 64
  workers. The best depth is 8-64; depth 32 is within 11% of the best in
  every case.
- reach-vgc by tau: edges examined / m stays at 0.92-1.0; larger tau is
  faster on the road maps and, at 64 workers, on the grid, where tau 16384
  takes 0.41 s against 1.06 s at tau 512 (a steady fall over the whole range,
  so beyond the noise).

### Tau and depth study on the controls (crunchy5, ckpt.26, 2026-12-13)

The plan of the study above on the two small-diameter controls,
soc-LiveJournal1 and com-orkut_sym: bfs-vgc with tau = 2^4 .. 2^14 (depth
32), bfs-vgc with depth 1, 2, 4, ..., 256 and uncapped at tau 512, reach-vgc
with tau = 2^4 .. 2^14, each at 1 and 64 workers, one pass per value in the
same shuffled order. Baseline rounds before and after (`base1`, `base2`):
seq and seq-prefetch at 1 worker, and, added to the plan, frontier at 1 and
64 workers, so that bfs-vgc can be compared with frontier on the same host.
Bench rev 0a62711, built as for the com-orkut sweep (`-DVGC_WERROR=ON`,
ctest 12/12). 144 processes, all `check ok`.

| Files | What |
|---|---|
| `cxx20-ctrl-study-bfsvgc-tau<T>-crunchy5` | bfs-vgc by tau |
| `cxx20-ctrl-study-bfsvgc-depth<D>-crunchy5` | bfs-vgc by depth |
| `cxx20-ctrl-study-reach-tau<T>-crunchy5` | reach-vgc by tau |
| `cxx20-ctrl-study-base{1,2}-crunchy5` | seq, seq-prefetch, frontier |
| `study-controls/*.pdf`, `study-controls/*-study-*.txt` | the commands of the study above with `--out results/study-controls` and `S="results/cxx20-ctrl-study-*-crunchy5.csv"` |
| `study-controls/normalized-{64,1}-workers.txt` | `scripts/study_norm.py --workers <w> $S`: each point over the mean of the default's 2 processes, as in the report, and frontier vs bfs-vgc |

Load: heavy. Another user's jobs (`main`) ran throughout: `other_cpus`
median 2.87, max 6.12; 140 of 144 processes above 2; the 1-minute load was
2.6 before the first run. NOISY settings: 42 of 44 in the bfs-vgc tau study,
40 of 40 in the depth study, 42 of 44 in the reach-vgc tau study, and all 8
baseline settings (seq, seq-prefetch, frontier at 1 and 64 workers). Points
at 64 workers scatter between 0.59 and 1.26 of the default without a trend,
inside the 1.5x process spread, so only the 1-worker points and the round
and edge counts (which do not depend on load) support conclusions.

Findings:
- The depth cap stops mattering from about 8 levels: with 7 (com-orkut)
  and 14 (LiveJournal) BFS levels, bfs-vgc takes 4 and 3 rounds from depth
  8-16 up, the same as uncapped, and examines 1.17-1.21x (com-orkut) and
  1.22-1.31x (LiveJournal) the edges. Depth 1 is round-synchronous BFS
  (7 and 14 rounds, 1.0x the edges) and is the slowest point at 1 worker
  (1.30-1.33 of the default).
- At 1 worker most tau values and depths from 4 up are within 0.9-1.1 of
  the default; the exceptions are single points without a trend, up to 1.36
  (com-orkut: bfs-vgc tau 32 1.23, depth 64 1.21, reach-vgc tau 2048 1.18;
  LiveJournal: bfs-vgc depth 256 1.16, reach-vgc tau 32 1.36). The best
  points are 0.91-0.98 of the default.
- At 64 workers no setting is distinguishable from the default.
- frontier vs bfs-vgc at 64 workers (frontier's best of 2 over bfs-vgc):
  LiveJournal 0.78 at the default (frontier faster, as on crunchy2) and 1.29
  at the fastest single bfs-vgc point (tau 32); com-orkut 1.04 at the
  default and 1.25 at the fastest (tau 16384). Those fastest points are the
  minimum of about 30 noisy single processes, inside the spread, so no
  setting reliably makes bfs-vgc beat frontier on LiveJournal.

### Spread check (crunchy6)

5 rounds of frontier, reach-vgc and bfs-vgc at 48 and 64 workers on
africa_sym, north-america_sym and grid_1000_100000 (impl, worker and graph
order rotated per round), plus 3 rounds of seq and seq-prefetch: 5 processes
per parallel setting, 3 per baseline, 108 processes, all `check ok`.

| Files | What |
|---|---|
| `cxx20-spread-r{1..5}-crunchy6` | the parallel rounds |
| `cxx20-spread-seq{1..3}-crunchy6` | the baseline rounds |
| `spread/cxx20-spread-numa-crunchy6.txt` | NUMA samples, one per 48/64-worker process |
| `spread/table.txt`, `spread/*.pdf` | `uv run scripts/plot_sweep.py --host crunchy6 --out results/spread results/cxx20-spread-*-crunchy6.csv` |
| `spread/spread-stats.txt` | `scripts/spread_stats.py --numa results/spread/cxx20-spread-numa-crunchy6.txt results/cxx20-spread-*-crunchy6.csv` |

Load: `other_cpus` median 2.28, max 4.83; 81 of 108 processes above 2.
Another user's Julia job (one CPU at 100%, nice 10) and root daemons
(about 0.3 CPU) ran throughout; the 1-minute load was 2.9 before our first
run. 10 of 24 settings are NOISY (all 6 bfs-vgc settings, 4 of 6 frontier
settings): their best value has `other_cpus` 2.1-3.1.

Spread over the 5 processes of a setting (max/min of the per-process time):
1.05-1.48 at 64 workers, 1.05-1.34 at 48 workers, 1.01-1.06 for the
baselines. `spread_stats.py` joins each process to its NUMA sample (taken
during the warmup, after the graph load; the sampler only reads `/proc` and
`numastat`): frontier and bfs-vgc spread their memory evenly over the 8 nodes
(largest node about 17%), reach-vgc places up to 67% on one node. Across
processes at 64 workers, the time relative to its setting's median
correlates with `other_cpus` (Spearman +0.41) more than with the largest
node's memory share (+0.24); at 48 workers neither correlates (+0.03,
-0.02). Tied values get their average rank.
So the 64-worker spread is mostly other users' load (with 64 workers on 64
cores, any other process takes a core from a worker), not NUMA placement.

### Timer slack (crunchy1, ckpt.16)

5 alternating pairs of passes (1 ns first in odd pairs, OS default first in
even pairs), each pass frontier and bfs-vgc at 16 and 48 workers on
africa_sym and grid_1000_100000: 5 processes per setting and slack, 80
processes, all `check ok`. `timer_slack_ns` is 1 (bench default) or 50000
(`--os-timer-slack`).

| Files | What |
|---|---|
| `cxx20-slack-{1ns,os}-p{1..5}-crunchy1` | the passes |
| `slack/slack-compare.txt` | `scripts/slack_compare.py results/cxx20-slack-*-crunchy1.csv` |

Load: heavy. Another user's builds (`lean`, `lake`) ran throughout:
`other_cpus` median 4.73, max 10.94; 76 of 80 processes above 2; the
1-minute load was 5.2 before our first run. 13 of the 16 (setting, slack)
cells are NOISY by the `other_cpus` > 2 rule; the 3 with a clean process are
all OS-slack cells (frontier on africa at 16 and 48 workers, bfs-vgc on
africa at 16 workers). The load was also uneven between the two sides: the
median `other_cpus` of the 1 ns processes is higher than that of the OS
processes in 7 of the 8 settings (by up to 4.7 CPUs, `slack-compare.txt`), so
the comparison is biased against 1 ns.

Result: no slack effect beyond the noise (the bias above would favour OS slack, which still shows no gain). OS / 1 ns is 0.94-1.02 on the best
of 5 processes and 0.95-1.04 on the medians; single pairs range 0.82-1.20.
ParlayLib's steal loop still sleeps with `sleep_for` (100 ns per worker) under
C++20, so slack could matter on a quiet machine (the laptop showed 1.8x on the
grid at 16 workers with C++17); under this load it is not measurable.

### Reachability baselines (crunchy5, ckpt.23, 2026-12-13)

Bench rev 61b9efa (main with #20: reach-seq and reach-frontier), Release,
`-std=c++20`, ctest 12/12 on crunchy5, `bench --version` 61b9efa without
`-dirty`. `scripts/reach_baselines_sweep.sh` as written: seq and reach-seq at
1 worker, reach-frontier and reach-vgc (tau 512) at 1, 2, 4, 8, 16, 32, 48
and 64 workers, the five checkpoint graphs, `--warmup 2 --repeat 5`, 1 ns
slack; two passes (pass 2 reverses graphs, impls and workers). 90 settings,
180 processes, all `check ok`. Run with
`VGC_DATA_DIR=/scratch/ml10160/vgc-data`.

| Files | What |
|---|---|
| `reach-baselines-p1-crunchy5` | pass 1 |
| `reach-baselines-p2-crunchy5` | pass 2 (reversed) |
| `reach-baselines/table.txt`, `reach-baselines/*.pdf` | `uv run scripts/plot_sweep.py --host crunchy5 --out results/reach-baselines results/reach-baselines-p1-crunchy5.csv results/reach-baselines-p2-crunchy5.csv` |

Load: a quiet machine. `other_cpus` median 0.34, max 1.31; no process above
2, so no setting is NOISY and every value is the best of 2 clean processes.
The 1-minute load was 2.4 before pass 1 (1.1-44 at run start, the high
values right after our own 64-worker runs).

reach-seq takes 0.82 (LiveJournal) to 0.92 of seq's time. The reachability
impls divide by reach-seq in `table.txt` and the PDFs (`speedup-vs-seq.pdf`
holds those panels despite its name). reach-vgc's times agree with the
crunchy2 final sweep's within 1% at 1 worker and within about 7% at 2-16
workers (largest: north-america at 2 and 4 workers, LiveJournal at 2 and 8,
africa at 16, crunchy5 / crunchy2 0.93-1.06); at 32-64 workers they differ by
up to 1.4x in either direction (single processes, see the spread check).

### One-arm study, tau only (crunchy1, crunchy5, crunchy6; ckpt.28, 2026-12-13)

The old tau study varied tau at depth 32, where the cap pre-empts tau from
tau 64 up (deferred about 0, capped about 10^6), so its flat tau curve is
built in. This arm varies tau alone, with the depth cap off: bfs-vgc
`--depth 2147483647`, tau 1, 2, 4, ..., 16384, plus the anchor `--tau 512
--depth 32` in the same runs. One graph per host, run in parallel under each
host's lock: north-america on crunchy1, grid_1000_100000 on crunchy5,
africa_sym then roadNet-CA_sym on crunchy6. Fresh clone of main at 0a62711
on each host (`-DVGC_WERROR=ON`, GCC 11.5, ctest 12/12, every unit
`-std=c++20`, `bench --version` 0a62711 without `-dirty`). 1 worker: one
process per setting; 64 workers: two (tau 1: 64 workers only). The plan was
two passes in opposite orders; it was re-prioritized during the run to go
from small to large tau, so after the first pass most settings' two
64-worker processes ran back to back. Beyond tau 256 a host stopped once the
64-worker time of tau changed by less than 1.5x from tau/2 without two steps
of 10% improvement in a row: the grid stopped after 512 (1024, 4096 and
16384 have one 64-worker process from the first pass); north-america's
second processes beyond 256 were still running at this commit. 170 processes, all `check ok`.

| Files | What |
|---|---|
| `cxx20-tauonly-<graph>-tau<T>-p{1,2}-<host>` | bfs-vgc, tau T, cap off |
| `cxx20-tauonly-<graph>-anchor-p{1,2}-<host>` | the anchor, tau 512, depth 32 |
| `study-onearm/tau-only.txt` | `scripts/study_onearm.py tau-only results/cxx20-tauonly-*.csv results/cxx20-study-bfsvgc-*-crunchy5.csv` |

The table divides every point by the anchor of the same host and graph: 64
workers as in the report (mean over mean of the processes) and best over
best; the old curve (d65f463, crunchy5) divides by its own default. The
1-worker rounds and edges are deterministic: the anchor reproduces the old
study's default point exactly, and tau 512 with the cap off reproduces its
uncapped point. With tau 1 every round is one BFS level: rounds equal the
source's BFS levels on all four graphs (africa 3312, grid 59049,
north-america 4054, roadNet 727).

Load: heavy on crunchy5 and crunchy6. `other_cpus` median / max: crunchy1
4.00 / 8.64 (87% of processes above 2), crunchy5 3.24 / 38.47 (79%),
crunchy6 18.39 / 26.32 (100%); 1-minute load at run starts 4.8-50.9,
3.9-71.5 and 23.3-62.3. Every 64-worker setting is NOISY (no clean
process). On the grid the anchor's two 64-worker processes took 5.17 s
(other_cpus 34, load 70) and 0.87 s, so its mean is inflated and the grid's
mean / mean ratios are understated about 3.5x; use best / best there.

Decision rule, fixed before the data (issue notes): a setting matches cap 32
if at 1 worker its edges/m is within 10% and its rounds within 1.25x of the
anchor's, and at 64 workers best / best <= 1.5.
- tau 32 with the cap off reproduces cap 32 at 1 worker on three graphs:
  rounds 1.00, 0.95, 1.00 and edges/m 1.00, 0.99, 1.01 of the anchor on
  africa, north-america and roadNet. It meets the rule on north-america
  (64 workers 1.36 best / best, 1.40 mean / mean); on africa and roadNet it
  misses only the noisy time criterion (1.55 and 1.51 best / best).
- The grid has no matching tau: with the cap off every tau from 4 up
  examines 1.28-1.69x the anchor's edges at 1 worker (tau 32: 1.60x at 0.98x
  the rounds); tau 2 examines 0.90x but takes 15.7x the rounds.
- No tau matches on all four graphs, so the claim that one cap value fits
  every graph stands; tau alone can stand in for the cap only on the road
  maps, and only at about tau 32.

### One-arm study, cap only, and bfs_seq (crunchy1, crunchy5, crunchy6; ckpt.28, 2026-12-13)

The mirror arm: the depth cap alone with tau off, bfs-vgc `--tau
2147483647` at caps 1, 2, 4, ..., 256 (the per-task budget seeds * tau
saturates at SIZE_MAX, src/bfs_vgc.h, so a huge tau cannot overflow; cap
infinity with tau off is one unbounded search, not a VGC point, and is left
out), plus its own anchor (tau 512, depth 32). Same hosts, graphs, build and
process counts as the tau-only arm, run after it under the same lock.
crunchy6 ran it in two passes in opposite orders; crunchy1 and crunchy5 ran
each cap's processes back to back from cap 1 up, and were stopped once
(after cap 1 on north-america and cap 2 on the grid, the bench then running
killed and its partial files removed) so bfs_seq could be measured first,
then resumed. 120 processes, all `check ok`.

bfs_seq (impl `seq`) at 1 worker: 2 processes per graph on each host, same
build, lock, warmup and repeat, so the speedups divide by seq of the same
host. Best of 2 `minimum_s`: north-america 9.8876 s (crunchy1), grid 5.1225
s (crunchy5), africa 3.5967 s and roadNet 0.0901 s (crunchy6), within 1-9%
of the old study's seq on crunchy5 (`cxx20-study-seq{1,2}-crunchy5`).

| Files | What |
|---|---|
| `cxx20-caponly-<graph>-depth<D>-p{1,2}-<host>` | bfs-vgc, cap D, tau off |
| `cxx20-caponly-<graph>-anchor-p{1,2}-<host>` | the anchor of this arm |
| `cxx20-onearm-seq-p{1,2}-<host>` | bfs_seq, 1 worker |
| `study-onearm/cap-only.txt` | `scripts/study_onearm.py cap-only results/cxx20-caponly-*.csv results/cxx20-onearm-seq-*.csv results/cxx20-study-bfsvgc-*-crunchy5.csv` |
| `study-onearm/tau-only.txt` | the same with `tau-only` and `cxx20-tauonly-*.csv` |

Both tables also give pgfplots coordinates: 64 workers mean / anchor mean,
best / anchor best, and speedup over the same host's seq (best seq process
over the best process of the setting).

Load: `other_cpus` median / max, cap-only: crunchy1 7.10 / 17.61 (97% of
processes above 2), crunchy5 3.05 / 3.71 (87%), crunchy6 16.93 / 23.22
(100%); seq: crunchy1 2.47 / 2.92, crunchy5 2.08 / 2.13, crunchy6 21.59 /
22.05 (all above 2). 1-minute load at run starts 5.4-53.6, 3.5-48.0 and
24.8-61.9. Every setting is NOISY.

Findings:
- `deferred` is 0 in every cap-only process, at 1 and 64 workers: with tau
  off only the cap ends a search. Cap 1 takes one round per BFS level (the
  same rounds as tau 1).
- At 1 worker, rounds halve with each doubling of the cap and edges/m
  rises from 0.90-0.98 of the anchor at cap 1 to 1.10-1.19 at cap 256. Cap
  32 with tau off matches the anchor (rounds 0.96-1.00, edges/m 1.00) on all
  four graphs: at tau 512 the cap, not tau, ends almost every search.
- At 64 workers the cap-only curve follows the old cap curve at tau 512.
  Speedup over seq peaks at cap 32 on africa (6.05) and north-america
  (6.78), cap 64 on the grid (7.19), cap 8 on roadNet (2.57); the anchor
  gets 5.90, 7.86, 6.84 and 2.78.

## C++17 results (superseded)

All files below were measured on crunchy2 with a C++17 build. **They are
superseded.** On 2026-12-12 the project moved to C++20 (PR #18), which
changes ParlayLib's idle-worker wake path (`std::atomic_wait`), so all
experiments were re-run on main under C++20 (above). These C++17 files are
kept for reference only; the report and slides must not quote them.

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
| (`final/`) | now holds the C++20 outputs; the C++17 table and PDFs are in git history (commit d65f463) |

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
| (`study/`) | now holds the C++20 outputs; the C++17 tables and PDFs (made by the commands below) are in git history (commit d65f463) |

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
