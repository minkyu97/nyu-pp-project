#!/usr/bin/env bash
# Runs clang-tidy over the project with the checks in .clang-tidy, failing on
# any finding. Lints every .cpp and .h under apps/, src/ and tests/; headers are
# linted on their own too, since a header need not be included by any .cpp yet.
#
# Usage: scripts/lint.sh [build-dir]        (default: build/lint)
#
# Needs clang-tidy 18. Uses $CLANG_TIDY if set, else clang-tidy-18 or
# clang-tidy from PATH if it is version 18, else `uvx clang-tidy==18.1.8`.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build=${1:-$root/build/lint}

is_v18() { "$@" --version 2>/dev/null | grep -q 'LLVM version 18\.'; }

if [[ -n ${CLANG_TIDY:-} ]]; then
  read -r -a tidy <<<"$CLANG_TIDY"
elif is_v18 clang-tidy-18; then
  tidy=(clang-tidy-18)
elif is_v18 clang-tidy; then
  tidy=(clang-tidy)
elif command -v uvx >/dev/null; then
  tidy=(uvx --quiet --from clang-tidy==18.1.8 clang-tidy)
else
  echo "lint.sh: clang-tidy 18 not found; set CLANG_TIDY or install uv" >&2
  exit 2
fi
if ! is_v18 "${tidy[@]}"; then
  echo "lint.sh: '${tidy[*]}' is not clang-tidy 18" >&2
  exit 2
fi

# Debug keeps assert() visible to the analyzer; no -march=native, so results
# do not depend on the CPU of the machine running the lint.
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DVGC_NATIVE=OFF \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null

dirs=()
for d in apps src tests; do
  if [[ -d $root/$d ]]; then dirs+=("$root/$d"); fi
done
mapfile -d '' files < <(
  find "${dirs[@]}" \( -name '*.cpp' -o -name '*.h' \) -print0 | sort -z
)
echo "$("${tidy[@]}" --version | grep -o 'LLVM version [0-9.]*'):" \
  "${#files[@]} files"

# One clang-tidy per file, in parallel; each prints its findings in one block
# (minus the "N warnings generated." count that --quiet does not suppress).
status=0
# shellcheck disable=SC2016 # the single-quoted script is expanded by sh
printf '%s\0' "${files[@]}" |
  xargs -0 -n 1 -P "$(nproc)" sh -c '
    out=$("$@" 2>&1); rc=$?
    out=$(printf "%s\n" "$out" | grep -Ev "^[0-9]+ (warning|error)s? .*generated\.$")
    [ -z "$out" ] || printf "%s\n" "$out"
    exit $rc' sh "${tidy[@]}" -p "$build" --quiet || status=1

if [[ $status -ne 0 ]]; then
  echo "lint.sh: clang-tidy reported problems" >&2
else
  echo "lint.sh: clean"
fi
exit $status
