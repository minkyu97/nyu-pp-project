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

Other options: `-DVGC_WERROR=ON` turns compiler warnings into errors (CI uses
it); `-DVGC_NATIVE=OFF` drops `-march=native`.

### Formatting and pre-commit

C++ code follows `.clang-format` (LLVM style, clang-format 18).
`.pre-commit-config.yaml` runs clang-format 18.1.8 and basic file checks
(trailing whitespace, final newline, line endings, YAML, merge conflicts,
files over 500 KB). One-time setup per clone:

    pre-commit install            # or: uvx pre-commit install

To check every file: `pre-commit run --all-files`.

### Lint

    scripts/lint.sh [build-dir]   # default build dir: build/lint

Runs clang-tidy 18 with the checks in `.clang-tidy` on every `.cpp` and `.h`
under `apps/`, `src/` and `tests/`, and fails on any finding. It uses
`$CLANG_TIDY` if set, else `clang-tidy-18` or `clang-tidy` from `PATH` if it is
version 18, else `uvx --from clang-tidy==18.1.8 clang-tidy`.

### CI

`.github/workflows/ci.yml` runs on pull requests and on pushes to `main`: the
pre-commit hooks, build and test with `-DVGC_WERROR=ON` (Release, Debug with
ASan, Debug with UBSan), and `scripts/lint.sh`.
