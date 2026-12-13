#!/usr/bin/env bash
# Runs the store-claim measurement (nyu-pp-project-ckpt.14) on THIS host,
# through scripts/run_sweep.sh: two passes over
#   reach-seq at 1 worker,
#   reach-vgc and reach-vgc-store (bench's default tau, 512) at
#   1 2 4 8 16 32 48 64 workers,
# on the five checkpoint graphs, --warmup 2 --repeat 5, with bench's 1 ns
# timer slack. Pass 2 reverses the order of graphs, impls and worker counts.
# reach-vgc runs again next to reach-vgc-store so that the two are compared
# within one session on one host.
#
# Usage: scripts/reach_store_sweep.sh [--graphs "<names>"]
#            [--threads "<counts>"] [--warmup <s>] [--repeat <n>]
#            [--prefix <name>] [--bench <path>] [--data <dir>] [--lock <file>]
#
# Every option defaults to the plan above; change them only for a smoke test
# (the script then says the run is not the planned sweep). --graphs, --data,
# --bench and --lock are passed to run_sweep.sh as they are; without --lock it
# takes this host's lock (VGC_BENCH_LOCK, else /scratch/ml10160/vgc-bench.lock
# on the crunchy hosts, else /var/lock/vgc-bench.lock), held around each bench
# process. Writes results/<prefix>-p1-<host>.{csv,log} and -p2-; prefix
# defaults to reach-store. At the end it prints the load and, per graph and
# worker count, the duplicate work of reach-vgc-store (expansions - reached,
# edges_examined - edges_traversed) in its last timed run of each pass.
#
# Rules as for scripts/reach_baselines_sweep.sh (bd memories
# measurement-hygiene, bench-locks, crunchy-hosts): one host per experiment;
# other users' load is not waited out and NOISY settings are not re-measured;
# never run it while one of our builds runs on the host. It refuses a checkout
# with uncommitted changes to tracked files and a bench whose --version is not
# HEAD's commit.
set -euo pipefail

die() {
  echo "reach_store_sweep.sh: error: $*" >&2
  exit 1
}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
plan_graphs="roadNet-CA_sym soc-LiveJournal1 africa_sym north-america_sym grid_1000_100000"
plan_threads="1 2 4 8 16 32 48 64"
plan_warmup=2
plan_repeat=5
graphs=$plan_graphs threads=$plan_threads warmup=$plan_warmup repeat=$plan_repeat
prefix=reach-store
bench=$root/build/release/bench
pass_through=()

while [[ $# -gt 0 ]]; do
  case $1 in
    -h | --help)
      sed -n '2,31p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    --graphs | --threads | --warmup | --repeat | --prefix | --bench | --data | --lock)
      [[ $# -ge 2 ]] || die "$1 needs a value"
      case $1 in
        --graphs) graphs=$2 ;;
        --threads) threads=$2 ;;
        --warmup) warmup=$2 ;;
        --repeat) repeat=$2 ;;
        --prefix) prefix=$2 ;;
        --bench)
          bench=$2
          pass_through+=("$1" "$2")
          ;;
        *) pass_through+=("$1" "$2") ;;
      esac
      shift 2
      ;;
    *) die "unknown argument '$1' (see --help)" ;;
  esac
done

git -C "$root" rev-parse --git-dir >/dev/null 2>&1 ||
  die "$root is not a git checkout; run from a clone so that the revision is known"
if [[ -n $(git -C "$root" status --porcelain --untracked-files=no) ]]; then
  git -C "$root" status --short --untracked-files=no >&2
  die "the checkout has uncommitted changes (above); commit or discard them first"
fi
[[ -z ${VGC_REV:-} ]] || die "VGC_REV is set; this script takes the revision from git"
head=$(git -C "$root" rev-parse HEAD)
[[ -x $bench ]] || die "bench not found or not executable: $bench"
built=$("$bench" --version 2>/dev/null | awk '$1 == "build_rev" { print $2 }') || true
[[ $built == "$head" ]] ||
  die "$bench was built from '${built:-?}' (bench --version), but HEAD is $head; rebuild it (cmake --build build/release) from this clean checkout"

reverse() { # the words of $1 in reverse order
  local out=() w
  for w in $1; do out=("$w" ${out[@]+"${out[@]}"}); done
  echo "${out[*]}"
}

impls="reach-seq reach-vgc reach-vgc-store"
host=$(hostname -s)
echo "reach_store_sweep.sh: host $host, rev $(git -C "$root" rev-parse --short HEAD)"
echo "  impls: $impls"
echo "  graphs: $graphs"
echo "  threads: $threads  warmup $warmup  repeat $repeat  passes 2 (pass 2 reversed)"
if [[ $graphs != "$plan_graphs" || $threads != "$plan_threads" ||
  $warmup != "$plan_warmup" || $repeat != "$plan_repeat" ]]; then
  echo "  NOTE: options differ from the plan: not the planned sweep (smoke test)"
fi
echo "  uptime: $(uptime)"

# As in reach_baselines_sweep.sh: run_sweep.sh runs in the background and is
# waited for, so that a signal reaches the trap at once; the trap sends TERM
# to run_sweep.sh, which stops the running bench and its flock.
sweep_pid=""
on_signal() {
  trap - INT TERM HUP
  if [[ -n $sweep_pid ]]; then
    kill -TERM "$sweep_pid" 2>/dev/null || true
    wait "$sweep_pid" 2>/dev/null || true
  fi
  echo "reach_store_sweep.sh: interrupted by SIG$1; the sweep was stopped" >&2
  exit $((128 + $2))
}
trap 'on_signal INT 2' INT
trap 'on_signal TERM 15' TERM
trap 'on_signal HUP 1' HUP

csvs=()
for pass in 1 2; do
  name=$prefix-p$pass-$host
  if [[ $pass == 1 ]]; then
    g=$graphs i=$impls t=$threads
  else
    g=$(reverse "$graphs") i=$(reverse "$impls") t=$(reverse "$threads")
  fi
  echo
  echo "==== pass $pass: results/$name.csv"
  "$root/scripts/run_sweep.sh" --name "$name" --impls "$i" --graphs "$g" \
    --threads "$t" --warmup "$warmup" --repeat "$repeat" \
    ${pass_through[@]+"${pass_through[@]}"} &
  sweep_pid=$!
  status=0
  wait "$sweep_pid" || status=$?
  sweep_pid=""
  [[ $status -eq 0 ]] || die "pass $pass failed (run_sweep.sh exit $status)"
  csvs+=("$root/results/$name.csv")
done

# shellcheck disable=SC2016 # awk program
cols='FNR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }'
bad=$(awk -F, "$cols"'
  $col["timer_slack_ns"] != 1 { print FILENAME ": " $col["impl"] " " $col["graph"] " " $col["threads"] ": timer_slack_ns " $col["timer_slack_ns"] }
  $col["impl"] ~ /^reach-vgc/ && $col["tau"] != 512 { print FILENAME ": " $col["impl"] " " $col["graph"] " " $col["threads"] ": tau " $col["tau"] }' "${csvs[@]}")
[[ -z $bad ]] || die "rows that differ from the plan:"$'\n'"$bad"

echo
echo "==== load (other_cpus per bench process; NOISY above 2)"
awk -F, "$cols"'{ print $col["other_cpus"], $col["load1"] }' "${csvs[@]}" |
  sort -g | awk '
    { v[++n] = $1; if ($1 > 2) noisy++
      if (n == 1 || $2 < lo) lo = $2; if (n == 1 || $2 > hi) hi = $2 }
    END {
      med = n % 2 ? v[(n + 1) / 2] : (v[n / 2] + v[n / 2 + 1]) / 2
      printf "  %d processes: other_cpus median %.2f, max %.2f, %d above 2; load1 %.2f..%.2f\n",
        n, med, v[n], noisy, lo, hi
    }'

# Duplicate work of reach-vgc-store: expansions is in impl_stats
# (key=value;...); with one worker both differences must be 0. A row without
# expansions (a bench that does not report it) is printed as MISSING, and the
# script then dies, as it does on a wrong tau or slack.
echo
echo "==== reach-vgc-store duplicates (last timed run of each process)"
echo "  pass graph threads dup_expansions dup_edges dup_edges_pct"
awk -F, "$cols"'
  $col["impl"] == "reach-vgc-store" {
    ex = ""
    n = split($col["impl_stats"], kv, ";")
    for (k = 1; k <= n; k++) if (kv[k] ~ /^expansions=[0-9]+$/) ex = substr(kv[k], 12)
    pass = FILENAME; sub(/.*-p/, "", pass); sub(/-.*/, "", pass)
    if (ex == "") {
      printf "  %s %s %s MISSING expansions in impl_stats\n", pass, $col["graph"], $col["threads"]
      missing = 1
      next
    }
    de = ex - $col["reached"]; dd = $col["edges_examined"] - $col["edges_traversed"]
    printf "  %s %s %s %d %d %.4f%s\n", pass, $col["graph"], $col["threads"], de, dd,
      100 * dd / ($col["edges_traversed"] > 0 ? $col["edges_traversed"] : 1),
      ($col["threads"] == 1 && (de != 0 || dd != 0)) ? "  UNEXPECTED at 1 worker" : ""
  }
  END { exit missing }' "${csvs[@]}" ||
  die "reach-vgc-store rows without expansions in impl_stats (MISSING above); was bench built from this branch?"

echo
echo "Table and plots (settings without a clean process are marked NOISY):"
echo "  uv run scripts/plot_sweep.py --host $host --out results/$prefix-$host \\"
echo "    results/$prefix-p1-$host.csv results/$prefix-p2-$host.csv"
