# vgc_bfs

Vertical granularity control for parallel reachability and BFS on
large-diameter graphs, in C++20 with ParlayLib (NYU CSCI-GA.3033-121 project).

## Development

Requirements: CMake 3.25+, GCC 11+ (for floating-point `std::from_chars`), and
the ParlayLib submodule:

    git submodule update --init external/parlaylib

The profiling build (see [Profiling](#profiling)) also needs
`external/schedaug`: `git submodule update --init external/schedaug` (not
`--recursive`: its own submodules are not used).

### Build and test

    cmake -S . -B build/release
    cmake --build build/release -j
    ctest --test-dir build/release --output-on-failure

Sanitizer build (`address`, `undefined` or `thread`):

    cmake -S . -B build/asan -DCMAKE_BUILD_TYPE=Debug -DVGC_SANITIZE=address
    cmake --build build/asan -j
    ctest --test-dir build/asan --output-on-failure

Sanitizer builds define `PARLAY_USE_STD_ALLOC`: parlay sequences then allocate
through `std::allocator` rather than parlay's pooled power-of-two blocks, so
the sanitizer sees overruns past their end.

Other options: `-DVGC_WERROR=ON` turns compiler warnings into errors (CI uses
it); `-DVGC_NATIVE=OFF` drops `-march=native`.

### Writing tests

A test is a program `tests/test_<name>.cpp` using `tests/testing.h` (and
`tests/graph_testing.h` for graphs), registered by one line in `CMakeLists.txt`,
`vgc_add_executable(test_<name> tests/test_<name>.cpp)`:

    #include "testing.h"

    static void test_sum() { EXPECT(1 + 1 == 2); } // if not: FAIL file:line

    int main() {
      test_sum();
      return vgc::testing::finish(); // summary line; exit status 1 on failure
    }

Code that calls `exit()` runs in a child: `run_child(self_path(), args)`
re-runs the test binary and `expect_died` checks its exit status and message.

### Synthetic graphs

`gen` writes a chain or grid graph in `.bin` format:

    build/release/gen --type chain -n <n> [--directed] -o <out.bin>
    build/release/gen --type grid --rows <rows> --cols <cols> [--directed] -o <out.bin>

### Datasets

Real graphs come from the dataset of the PASGAL paper,
https://pasgal-bs.cs.ucr.edu/bin/, already in the `.bin` format above.
`scripts/download_data.sh` (bash and curl) fetches a named set:

    scripts/download_data.sh [small|checkpoint|all] [data_dir]

into `data_dir`, else `$VGC_DATA_DIR`, else `data/`. `data/` and `*.bin` are
gitignored, and a pre-commit hook rejects them. A `.bin` header records the
file's size, so the script reads each file's 24-byte header from the server
with a range request and prints the set's total size and the free disk space
before it starts. It skips files that already have their full size, resumes
interrupted downloads (`<name>.part`), retries failed ones, and checks each
file's header before giving it its final name. If the server is down,
`VGC_DATA_URL` points it at a mirror.

| Set | Files | Total |
|---|---|---|
| `small` | `roadNet-CA_sym.bin` (36 MiB) | 36 MiB |
| `checkpoint` (default) | `small`, `soc-LiveJournal1.bin` (300 MiB), `africa_sym.bin` (595 MiB), `north-america_sym.bin` (1.5 GiB), `grid_1000_100000.bin` (1.9 GiB) | 4.2 GiB |
| `all` | `checkpoint`, `Germany_sym.bin` (217 MiB), `RoadUSA_sym.bin` (403 MiB), `com-orkut_sym.bin` (917 MiB), `asia_sym.bin` (1.6 GiB), `europe_sym.bin` (2.2 GiB), `twitter_sym.bin` (9.3 GiB) | 18.8 GiB |

Files named `*_sym.bin` are symmetric: every edge has its reverse. The others
are directed. The `checkpoint` files all pass `read_bin`'s full validation.
Their neighbor lists are sorted and have no duplicate edges:

| File | Kind | n | m | Out-degree avg / max |
|---|---|--:|--:|--:|
| `roadNet-CA_sym` | road, symmetric | 1,965,206 | 5,533,214 | 2.8 / 12 |
| `africa_sym` | road, symmetric | 33,493,259 | 88,929,770 | 2.7 / 14 |
| `north-america_sym` | road, symmetric | 86,951,513 | 220,285,922 | 2.5 / 26 |
| `grid_1000_100000` | grid, directed | 100,000,000 | 297,418,030 | 3.0 / 4 |
| `soc-LiveJournal1` | social, directed | 4,847,571 | 68,993,773 | 14.2 / 20,293 |

`soc-LiveJournal1` is the small-diameter control. It has 518,382 self-loops,
and 11% of its vertices have no out-edges. `grid_1000_100000` is a
1000 x 100,000 grid that wraps around in both directions. Of its 4 * 10^8
directed edges, it keeps 297,418,030. For chains and grids of any other size,
use `gen` (above). Its grids do not wrap around, and with `--directed` it keeps
only the edges u -> v with u < v.

### Formatting and pre-commit

C++ code follows `.clang-format` (LLVM style with `int* p` and `const T& x`,
clang-format 20).
`.pre-commit-config.yaml` runs clang-format 20.1.8 and basic file checks
(trailing whitespace, final newline, line endings, YAML, merge conflicts,
files over 500 KB, graph data under `data/` or named `*.bin`). One-time setup
per clone:

    uv tool install pre-commit && pre-commit install
    # or: pip install pre-commit && pre-commit install

To check every file: `pre-commit run --all-files`.

`.clang-format-ignore` keeps clang-format away from `external/` and `build/`.
Editors need care there: when an ignored file comes in through stdin
(`clang-format --assume-filename=...`), clang-format 20 prints nothing and
exits 0, so an integration that replaces the buffer with that output would
empty the file; clangd does not read `.clang-format-ignore` at all and
reformats files under `external/` in ParlayLib's own style.

### Lint

    scripts/lint.sh               # configures and uses build/lint

Runs clang-tidy 20 with the checks in `.clang-tidy` on every `.cpp` and `.h`
under `apps/`, `src/` and `tests/`, and fails on any finding except naming
(`readability-identifier-naming`), which is only printed as a warning. It uses
`$CLANG_TIDY` if set, else `clang-tidy-20` or `clang-tidy` from `PATH` if it is
version 20, else `uvx --from clang-tidy==20.1.0 clang-tidy`. On Ubuntu 24.04,
`sudo apt install clang-tidy-20` gives the same 20.1.2 build CI uses.

### CI

`.github/workflows/ci.yml` runs on pull requests and on pushes to `main`: the
pre-commit hooks, build and test with `-DVGC_WERROR=ON -DVGC_PROFILE=ON`
(Release, Debug with ASan, Debug with UBSan), and `scripts/lint.sh`.

## Benchmarks

`bench` times one BFS or reachability implementation on one graph, then checks
the answer and prints statistics about it. It is the program behind every measurement:

    PARLAY_NUM_THREADS=1 build/release/bench -i <graph.bin> --impl seq --warmup 2 --repeat 3
    build/release/bench -i <graph.bin> --impl <name> [-s <source>] [--tau <n>] [--depth <n>] [--warmup <seconds>] [--repeat <n>] [--no-check] [--os-timer-slack]
    build/release/bench --list    # the names for --impl, with descriptions
    build/release/bench --version # build_rev <commit>: the git commit it was built from

`--version` prints the commit of the source tree when `bench` was built, with
`-dirty` if tracked files had uncommitted changes then, or `unknown` without
git. Every build refreshes it (`cmake/build_rev.cmake`), so a stale binary
shows an older commit; `scripts/reach_baselines_sweep.sh` refuses to time a
`bench` whose `--version` is not the checkout's `HEAD`.

| Option | Meaning |
|---|---|
| `-i <graph.bin>` | the graph, in `.bin` format (required) |
| `--impl <name>` | the implementation to time (required), as `--list` orders them: `seq`, `seq-prefetch`, `reach-seq`, `frontier`, `reach-frontier`, `reach-vgc`, `bfs-vgc` (see [Implementations](#implementations)); the `reach-*` ones return reachability flags, the others BFS distances |
| `-s <source>` | source vertex; default: the vertex of highest out-degree, the smallest id on ties |
| `--tau <n>` | granularity parameter of the VGC implementations, at least 1 (default 512); an error for an implementation that does not take it (all but `reach-vgc` and `bfs-vgc`) |
| `--depth <n>` | depth cap of `bfs-vgc`: a round expands no vertex `n` or more levels beyond the frontier's smallest distance; 1 to 2147483647 (default 32; 2147483647 means no cap); an error for the other implementations, `reach-vgc` included |
| `--warmup <seconds>` | untimed runs, repeated until this much time has passed (default 0) |
| `--repeat <n>` | timed runs (default 1) |
| `--no-check` | do not verify the answer (for very large runs) |
| `--os-timer-slack` | keep the timer slack `bench` inherits (Linux default 50 us) instead of setting it to 1 ns |

The number of worker threads is set only by the environment variable
`PARLAY_NUM_THREADS`, a positive integer (default: all hardware threads); there
is no option for it and no CPU pinning.

An implementation returns either BFS distances or reachability flags (1 for a
reached vertex, else 0). Unless `--no-check` is given, the output of every
timed run is verified, right after its `time` line and outside the timed
region. Distances: the first with `bfs_error` from `src/checker.h` (a
certificate check, not a second BFS), each later one by comparing it with a
copy of the first. Flags: each with `reach_mismatch` against the distances of
`bfs_seq`, computed once before timing (its time counts in `check_time`).
Since that reference is a BFS, a checked run of any implementation, the
reachability ones included, needs n to fit in `Dist` (n < 2^31; `bfs_seq`
dies otherwise), although `reach_seq`, `reach_frontier` and `reach_vgc`
themselves have no such limit; with `--no-check` no reference is computed. A
wrong answer prints `check failed`, then on stderr which timed run failed and
the checker's message, and exits with status 1. A script that uses `bench` must therefore:

- capture the whole output (stdout and stderr) of each run;
- use a time only if the exit status is 0 **and** stdout has the line
  `check ok`. `--no-check` exits with status 0 after `check skipped`: nothing
  was verified;
- treat a run with a `warning` line as not a valid baseline (a sequential
  implementation timed with more than one worker).

Every error (command line, file, wrong answer, a broken implementation) exits
with status 1 and an `ERROR:` line on stderr.

Output is one `key value` per line, in this order; the key is the first word.
Times are in seconds with an `s` suffix. Apart from `time` and `warmup_run`
(one line per run), every key appears at most once, so `grep '^key '` or
`awk '$1 == "key" {print $2}'` picks out a value. The keys are stable; scripts
rely on them.

| Key | Value |
|---|---|
| `graph` | the path given to `-i` |
| `n`, `m` | number of vertices and of (directed) edges |
| `load_time` | reading and validating the file |
| `source` | the source vertex |
| `source_degree` | its out-degree |
| `source_rule` | `max-degree` (the default rule) or `given` (`-s`) |
| `impl` | the implementation |
| `tau` | the value of `--tau`; only for an implementation that takes it |
| `depth` | the value of `--depth`; only for an implementation that takes it |
| `timer_slack_ns` | timer slack of the main thread in nanoseconds, which ParlayLib's workers inherit: 1, or the inherited one with `--os-timer-slack` |
| `warning` | only for a sequential implementation run with more than one worker |
| `threads` | number of ParlayLib workers |
| `warmup`, `repeat` | the values of `--warmup` and `--repeat` |
| `warmup_run` | one per warm-up run, between the lines `====== WARMUP ======` and `==== END WARMUP ====` |
| `time` | one per timed run |
| `average`, `minimum`, `maximum`, `std dev` | over the `time` lines (`std dev` is two words) |
| implementation keys | statistics an implementation reports about its last timed run (`frontier` and `reach-frontier`: `rounds`, `max_frontier`, `edges_examined`; `reach-vgc`: `rounds`, `max_frontier`, `frontier_total`, `edges_examined`, `budget_stops` (local searches that used up tau with vertices left over), `max_search_edges` (most edges one local search examined); `bfs-vgc`: those of `frontier` and `expansions`, `decreases`, `capped`, `deferred`, `stale`, see `BfsVgcStats` in `src/bfs_vgc.h`; cleared before every call, so a key set only by an earlier run is not printed); lower_case words, never one of the other keys |
| `reached` | vertices with a distance (or a flag of 1), the source included |
| `levels` | BFS levels: the largest distance + 1; not printed for reachability flags |
| `edges_traversed` | sum of the out-degrees of the reached vertices |
| `check` | `ok` (every timed run verified), `skipped` (`--no-check`) or `failed` (right after the `time` line of the failing run; exit status 1) |
| `check_time` | total time of the checks of all timed runs; only after `check ok` |

Example (roadNet-CA, symmetrized):

    $ PARLAY_NUM_THREADS=1 build/release/bench -i roadNet-CA_sym.bin --impl seq-prefetch --warmup 0.2 --repeat 3
    graph roadNet-CA_sym.bin
    n 1965206
    m 5533214
    load_time 0.022047s
    source 560701
    source_degree 12
    source_rule max-degree
    impl seq-prefetch
    timer_slack_ns 1
    threads 1
    warmup 0.200000
    repeat 3
    ====== WARMUP ======
    warmup_run 0.046148s
    warmup_run 0.038296s
    warmup_run 0.038051s
    warmup_run 0.037808s
    warmup_run 0.038109s
    warmup_run 0.045017s
    ==== END WARMUP ====
    time 0.039274s
    time 0.038252s
    time 0.037857s

    average 0.038461s
    minimum 0.037857s
    maximum 0.039274s
    std dev 0.000732s
    reached 1957027
    levels 727
    edges_traversed 5520776
    check ok
    check_time 0.049210s

Measurement rules:

- Timed is exactly one call of the implementation per `time` line, including
  the allocation of its output and work arrays, plus clearing its four
  statistic slots before the call (64 bytes). Not timed: loading, choosing
  the source, the check of each run's output (between runs), freeing the
  previous run's output (`benchmark::run` frees it before starting the
  clock), and the statistics. The copy of the first output that later runs
  are compared with (distances), or the reference distances of `bfs_seq`
  (reachability flags), lives in a buffer allocated before timing starts, so
  each run's output still goes back to ParlayLib's pool for the next run.
- Warm up (`--warmup 2` or more) and report the `minimum` or `average` of
  `--repeat 3` or more. The first call is slower: it takes the page faults of
  fresh output and work arrays, which ParlayLib's allocator then keeps and
  hands to later calls.
- `bench` sets the timer slack to 1 ns before ParlayLib starts its workers,
  which inherit it. With Linux's default 50 us, the short sleeps with which
  ParlayLib's workers back off between join attempts last much longer than
  asked, which slows down round-synchronous BFS on graphs with many rounds.
  `--os-timer-slack` keeps the slack `bench` inherits (normally that
  default), to measure that effect.
- Time sequential implementations (`seq`, `seq-prefetch`, `reach-seq`) with
  `PARLAY_NUM_THREADS=1`; `bench` prints a `warning` line otherwise. Extra workers cannot help them
  and can only hurt. With ParlayLib's default elastic scheduler an idle worker
  goes to sleep after 10 ms without finding work, and on this project's
  laptop (Ryzen AI 9 HX 370, one NUMA node) 24 workers left `seq` and
  `seq-prefetch` within noise of 1 worker on africa and north-america (`user`
  CPU time about equal to wall time), apart from about 3 ms more in the first
  run of a 50 ms BFS (roadNet-CA), which warm-up discards. But a build with
  `-DPARLAY_ELASTIC_PARALLELISM=OFF`, whose idle workers keep trying to steal,
  made `seq` 1.8-2x slower with 24 workers, and on a machine with several
  NUMA nodes the parallel loader can spread the graph over them (not measured).
- Other load on the machine matters far more: `seq` on africa took 2.2 s per
  run on a quiet machine and 4-8 s while other jobs ran, with either number
  of workers. Check `uptime` before measuring and repeat runs that look off.

### Implementations

| `--impl` | Function | Output | Parallel | Statistics | Compare with |
|---|---|---|---|---|---|
| `seq` | `bfs_seq` (`src/bfs_seq.h`) | distances | no | none | (the BFS baseline) |
| `seq-prefetch` | `bfs_seq_prefetch` (`src/bfs_seq.h`) | distances | no | none | (a faster BFS baseline) |
| `reach-seq` | `reach_seq` (`src/reach_seq.h`) | flags | no | none | (the reachability baseline) |
| `frontier` | `bfs_frontier` (`src/bfs_frontier.h`), (a) | distances | yes | `rounds`, `max_frontier`, `edges_examined` | `seq`, `seq-prefetch` |
| `reach-frontier` | `reach_frontier` (`src/reach_frontier.h`) | flags | yes | as `frontier` | `reach-seq` |
| `reach-vgc` | `reach_vgc` (`src/reach_vgc.h`), (b) | flags | yes | see the keys below | `reach-seq` |
| `bfs-vgc` | `bfs_vgc` (`src/bfs_vgc.h`), (c) | distances | yes | see the keys below | `seq`, `seq-prefetch` |

A speedup divides only by a baseline with the same output. A BFS writes a
4-byte distance per vertex (and `bfs_seq` loads `dist[u]` for every vertex it
expands), a reachability search a 1-byte flag, so a reachability search has
less memory traffic, and dividing `reach-vgc` (b) by `seq` would credit (b)
with that difference. Hence the two reachability baselines:

- `reach-seq` is `bfs_seq` with a byte flag in place of the distance: the
  same queue, the same order of visits. There is no prefetching variant of
  it (`bfs_seq_prefetch` is the only one), so reachability has no
  counterpart of `seq-prefetch`.
- `reach-frontier` is `bfs_frontier` with the distance compare-and-swap
  replaced by a byte claim (`reach_claim`); the prefix sum, the nested loops
  with the same grain and the filter are the same. Its frontiers are the BFS
  levels, so it reports exactly the statistics of `frontier` from the same
  source: `rounds` = `levels`, `max_frontier` the largest level, and
  `edges_examined` = `edges_traversed`, the sum of the out-degrees of the
  reached vertices.

So compare reachability with reachability and BFS with BFS: `reach-vgc` (b)
and `reach-frontier` against `reach-seq`; `bfs-vgc` (c) and `frontier` (a)
against `seq` (and `seq-prefetch`). `reach-frontier` against `frontier`, and
`reach-seq` against `seq`, show what computing distances costs. Neither
reachability baseline takes `--tau` or `--depth`. `scripts/plot_sweep.py`
divides that way (see its docstring), and `scripts/reach_baselines_sweep.sh`
runs the measurement for it.

## Profiling

`vgc_profile` measures the work, span and task granularity of one run of a
parallel implementation (`frontier`, `reach-frontier`, `reach-vgc`, `bfs-vgc`)
with scheduler augmentation (Westrick, Kumar, Jung, *Scheduler Augmentation: A
Lightweight, Customizable, Low-Cost Profiling Technique for Fork-Join Parallel
Programs*, SPAA 2026). It is built only with `-DVGC_PROFILE=ON`, against the
authors' fork of ParlayLib, the submodule `external/schedaug`
(<https://github.com/nyu-parcour/scheduler-augmentation>, MIT, pinned to
`e89af55`; based on the same ParlayLib commit `5101769` as
`external/parlaylib`):

    git submodule update --init external/schedaug
    cmake -S . -B build/profile -DVGC_PROFILE=ON
    cmake --build build/profile -j
    PARLAY_NUM_THREADS=16 build/profile/vgc_profile -i data/africa_sym.bin \
        --impl frontier --rounds-out rounds.csv --grain-out grain.csv

How it measures: the fork's scheduler calls the hooks of a *vertex* at every
strand start and stop, fork and join; `src/profile_vertex.h` times the strands
and folds the times at the joins into the work W (their sum) and the span S
(the longest chain). Time in the scheduler (spawning, stealing, waiting at a
join, sleeping) is in no strand, so with P workers and wall time T, `P*T - W`
is idle and scheduler time. The algorithms mark their rounds with
`VGC_PROFILE_ROUND(r)` (`src/profile_hooks.h`), which records the totals at the
start of each round; that splits W and S by round. Granularity follows the
paper's section 3: every pardo's sub-dag (its two branches) goes into a
histogram by its work w and its work per fork w/f; a w/f near the cost of one
fork means the tasks are too fine.

The timed code does not change: outside `vgc_profile`, `VGC_PROFILE_ROUND`
expands to an unevaluated `sizeof`, so bench, gen and the tests build against
the unmodified ParlayLib exactly as before. `scripts/check_timed_code.sh
<base-commit>` builds bench from the base commit and from the working tree
(g++-13 and g++-11 by default) and compares their disassembly with addresses
normalised away. `src/profile_hooks.h` fails the build of any other target
that defines the marker or is compiled against the fork, and bench also
`static_assert`s it is not the profiling build.

`vgc_profile` prints `key value` lines: the graph and source (the same
max-degree rule as bench), then, after a `--warmup` (default 1 s) and one
unprofiled run (`time_plain`), the profiled run:

| Key | Meaning |
|---|---|
| `time_plain` | wall time of an unprofiled run (same binary, hooks idle) |
| `time` | wall time T of the profiled run |
| `work`, `span` | W and S (seconds of strand time) |
| `parallelism` | W / S |
| `forks`, `work_per_fork` | pardos, and W / forks |
| `other` | P * T - W: idle and scheduler time |
| `rounds` | rounds of the algorithm |
| `check` | `ok` if the output is right (bfs_error, or reach vs bfs_seq) |

`--rounds-out` writes `round,time,work,span,forks` per stretch between two
markers (round -1 is the setup, R the part after the last round); the
stretches' work, span and forks add up to the run's. `--grain-out` writes
`work_bin,wpf_bin,count,work`: bin b holds [2^(b-1), 2^b) ns.

These times are not benchmark results: the fork's scheduler and the hooks
change them. Use bench for speed and `vgc_profile` for W, S and granularity.
`scripts/profile_sweep.py run` sweeps graphs x impls x worker counts (each
process under the bench lock) and `scripts/profile_sweep.py plot <dir>` writes
a table, per-round W and W/S (`rounds-<P>w.pdf`) and the granularity scatter
(`grain-<P>w.pdf`); see its docstring.
