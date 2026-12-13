#!/usr/bin/env bash
# Checks that the working tree generates the same machine code for bench as a
# base commit: builds bench (CMake Release: -O3, plus -march=native) from both
# with each compiler and compares their disassembly (objdump -d
# --no-show-raw-insn -C) with the addresses normalised away. Used to show that
# the round markers (src/profile_hooks.h) leave the timed code unchanged.
#
# Usage: scripts/check_timed_code.sh <base-commit> [compiler ...]
#   compilers default to g++-13 g++-11. Prints, per compiler, the number of
#   functions, those of the algorithms, whether the disassembly is identical
#   and whether the binaries are byte-identical too; exits 1 if any
#   disassembly differs (the diff is left in the work dir).
# Environment: VGC_CMP_DIR (work dir, default a new mktemp -d; kept),
#   JOBS (build jobs, default 6). Builds run under nice -n 19.
#
# Both trees are built outside git (git archive of the base commit, a copy of
# the working tree), so bench's build_rev is "unknown" in both; the working
# tree and the base must have the same external/parlaylib commit.
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "usage: scripts/check_timed_code.sh <base-commit> [compiler ...]" >&2
  exit 2
fi
base=$1
shift
compilers=("$@")
if [[ ${#compilers[@]} -eq 0 ]]; then compilers=(g++-13 g++-11); fi
jobs=${JOBS:-6}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
work=${VGC_CMP_DIR:-$(mktemp -d /tmp/vgc-check-timed.XXXXXX)}
mkdir -p "$work"

base_rev=$(git -C "$root" rev-parse --verify "$base^{commit}")
parlay_base=$(git -C "$root" rev-parse "$base_rev:external/parlaylib")
parlay_now=$(git -C "$root/external/parlaylib" rev-parse HEAD)
if [[ $parlay_base != "$parlay_now" ]]; then
  echo "check_timed_code.sh: external/parlaylib is $parlay_now here but" \
    "$parlay_base at $base" >&2
  exit 2
fi

# before: the base commit; after: the working tree (tracked and new files,
# without builds, data or the fork, which bench does not use).
rm -rf "$work/before" "$work/after"
mkdir -p "$work/before" "$work/after"
git -C "$root" archive "$base_rev" | tar -x -C "$work/before"
rsync -a --exclude=/build/ --exclude=/data --exclude=.git --exclude=/.beads/ \
  --exclude=/results/ --exclude=/external/ "$root/" "$work/after/"
for t in before after; do
  mkdir -p "$work/$t/external/parlaylib"
  git -C "$root/external/parlaylib" archive "$parlay_now" |
    tar -x -C "$work/$t/external/parlaylib"
done

# Addresses and rip-relative offsets differ when anything moves; the
# instructions, their operands otherwise, and the symbols must not.
normalise() {
  objdump -d --no-show-raw-insn -C "$1" | sed -E \
    -e '1,/^Disassembly/d' \
    -e 's/^[0-9a-f]+ </</' \
    -e 's/^ *[0-9a-f]+:\t//' \
    -e 's/\b[0-9a-f]+ </</g' \
    -e 's/-?0x[0-9a-f]+\(%rip\)/REL(%rip)/g' \
    -e 's/# [0-9a-f]+$/# ADDR/'
}

# The functions of the algorithms: their own (if not inlined) and every
# template instantiation for one of their lambdas.
algo='bfs_frontier|reach_frontier|reach_vgc|bfs_vgc|vgc_search|local_search|claim_targets|VgcWorker|ReachWorker'

status=0
for cc in "${compilers[@]}"; do
  for t in before after; do
    b=$work/$t/build-$cc
    cmake -S "$work/$t" -B "$b" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER="$cc" >/dev/null
    nice -n 19 cmake --build "$b" -j "$jobs" --target bench >/dev/null
    normalise "$b/bench" >"$work/$cc-$t.s"
  done
  funcs=$(grep -c '^<.*>:$' "$work/$cc-after.s")
  algo_funcs=$(grep '^<.*>:$' "$work/$cc-after.s" | grep -cE "$algo" || true)
  insns=$(grep -cv '^<\|^$' "$work/$cc-after.s")
  version=$("$cc" -dumpfullversion)
  if diff -q "$work/$cc-before.s" "$work/$cc-after.s" >/dev/null; then
    bytes="binaries differ only in addresses"
    if cmp -s "$work/before/build-$cc/bench" "$work/after/build-$cc/bench"; then
      bytes="binaries byte-identical"
    fi
    echo "$cc $version: bench disassembly identical: $funcs functions" \
      "($algo_funcs of the algorithms), $insns instructions; $bytes"
  else
    diff "$work/$cc-before.s" "$work/$cc-after.s" >"$work/$cc.diff" || true
    echo "$cc $version: bench DIFFERS ($(grep -c '^[<>]' "$work/$cc.diff")" \
      "lines, $work/$cc.diff)"
    status=1
  fi
done
echo "work dir: $work"
exit $status
