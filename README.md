# vgc_bfs

Vertical granularity control for parallel reachability and BFS on
large-diameter graphs, in C++17 with ParlayLib (NYU CSCI-GA.3033-121 project).

## Development

Requirements: CMake 3.25+, GCC 11+ (for floating-point `std::from_chars`), and
the ParlayLib submodule:

    git submodule update --init --recursive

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
pre-commit hooks, build and test with `-DVGC_WERROR=ON` (Release, Debug with
ASan, Debug with UBSan), and `scripts/lint.sh`.
