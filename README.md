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
