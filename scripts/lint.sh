#!/usr/bin/env bash
# Runs clang-tidy over the project with the checks in .clang-tidy, failing on
# any finding. Lints every .cpp and .h under apps/, src/ and tests/; headers are
# linted on their own too, since a header need not be included by any .cpp yet.
#
# Usage: scripts/lint.sh        (configures and uses build/lint)
#
# Needs clang-tidy 18. Uses $CLANG_TIDY if set, else clang-tidy-18 or
# clang-tidy from PATH if it is version 18, else `uvx clang-tidy==18.1.8`.
set -euo pipefail

if [[ $# -ne 0 ]]; then
  echo "usage: scripts/lint.sh (takes no arguments)" >&2
  exit 2
fi

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build=$root/build/lint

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

dirs=()
for d in apps src tests; do
  if [[ -d $root/$d ]]; then dirs+=("$root/$d"); fi
done
mapfile -d '' files < <(
  find "${dirs[@]}" \( -name '*.cpp' -o -name '*.h' \) -print0 | sort -z
)

# clang-tidy falls back to its default checks if .clang-tidy does not parse,
# so treat anything it prints while loading the config (for a header) as fatal.
probe=${files[0]}
for f in "${files[@]}"; do
  if [[ $f == *.h ]]; then probe=$f && break; fi
done
if ! config_errors=$("${tidy[@]}" --dump-config "$probe" -- 2>&1 >/dev/null); then
  config_errors=${config_errors:-"clang-tidy --dump-config failed"}
fi
if [[ -n $config_errors ]]; then
  printf '%s\n' "$config_errors" >&2
  echo "lint.sh: cannot load .clang-tidy" >&2
  exit 2
fi

# Debug keeps assert() visible to the analyzer; no -march=native, so results
# do not depend on the CPU of the machine running the lint.
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DVGC_NATIVE=OFF \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null

# Use the standard library of the compiler CMake builds with, not whichever
# GCC installation clang-tidy would pick (usually the newest one).
cxx=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$build/CMakeCache.txt")
gcc_dir=$(dirname "$("$cxx" -print-libgcc-file-name 2>/dev/null)")
extra=()
if [[ -f $gcc_dir/crtbegin.o ]]; then
  extra=(--extra-arg="--gcc-install-dir=$gcc_dir")
else
  gcc_dir="clang-tidy default"
fi

echo "$("${tidy[@]}" --version | grep -o 'LLVM version [0-9.]*')," \
  "GCC install dir $gcc_dir: ${#files[@]} files"

# One clang-tidy per file, in parallel, each into its own log.
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
max_jobs=$(nproc)
for i in "${!files[@]}"; do
  while (($(jobs -rp | wc -l) >= max_jobs)); do wait -n; done
  {
    "${tidy[@]}" -p "$build" --quiet "${extra[@]}" "${files[i]}" \
      >"$tmp/$i.log" 2>&1 || touch "$tmp/failed"
  } &
done
wait

# A finding in a header shows up once per file that includes it: print each
# diagnostic block (a warning/error line plus its notes) once, and drop the
# "N warnings generated." counts that --quiet does not suppress.
for i in "${!files[@]}"; do cat "$tmp/$i.log"; done | awk '
  function flush() {
    if (block != "" && !(block in seen)) { seen[block] = 1; printf "%s", block }
    block = ""
  }
  /^[0-9]+ (warning|error)s? .*generated\.$/ { next }
  /: (error|warning): / { flush() }
  { block = block $0 "\n" }
  END { flush() }'

if [[ -e $tmp/failed ]]; then
  echo "lint.sh: clang-tidy reported problems" >&2
  exit 1
fi
echo "lint.sh: clean"
