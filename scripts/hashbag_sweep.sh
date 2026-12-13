#!/usr/bin/env bash
# Runs the hash-bag frontier measurement (nyu-pp-project-ckpt.11) on THIS
# host, through scripts/run_sweep.sh: two passes over
#   seq and reach-seq at 1 worker (the baselines),
#   reach-vgc and reach-vgc-hashbag, bfs-vgc and bfs-vgc-hashbag (bench's
#   defaults: tau 512, depth 32) at 1 2 4 8 16 32 48 64 workers,
# on the five checkpoint graphs, --warmup 2 --repeat 5, with bench's 1 ns
# timer slack. Pass 2 reverses the order of graphs, impls and worker counts.
# Each hash-bag variant runs next to the impl it varies (the same code with
# per-worker buffers as the frontier container) in the same session, on the
# same host. For reach-vgc the ratio compares the frontier containers; for
# bfs-vgc it also includes the effect of the hash-ordered frontier on the
# local searches' work, so the summary at the end puts expansions,
# decreases, stale, capped and deferred next to the BFS times.
#
# Usage: scripts/hashbag_sweep.sh [--graphs "<names>"]
#            [--threads "<counts>"] [--warmup <s>] [--repeat <n>]
#            [--prefix <name>] [--bench <path>] [--data <dir>] [--lock <file>]
#
# Every option defaults to the plan above; change them only for a smoke test
# (the script then says the run is not the planned sweep). --graphs, --data,
# --bench and --lock are passed to run_sweep.sh as they are; without --lock it
# takes this host's lock (VGC_BENCH_LOCK, else /scratch/ml10160/vgc-bench.lock
# on the crunchy hosts, else /var/lock/vgc-bench.lock), held around each bench
# process. Writes results/<prefix>-p1-<host>.{csv,log} and -p2-; prefix
# defaults to hashbag.
#
# Rules (bd memories measurement-hygiene, bench-locks, crunchy-hosts): one
# host per experiment; other users' load is not waited out and NOISY settings
# are not re-measured: each pass runs once, and the load is recorded
# (other_cpus per run, uptime and top in each log, a summary at the end).
# Never run it while one of our builds runs on the host. Build bench from the
# same commit first (cmake --build build/release): the script refuses a
# checkout with uncommitted changes to tracked files, and a bench whose
# --version is not HEAD's commit, so that the rev column names the code that
# ran.
set -euo pipefail

die() {
  echo "hashbag_sweep.sh: error: $*" >&2
  exit 1
}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
plan_graphs="roadNet-CA_sym soc-LiveJournal1 africa_sym north-america_sym grid_1000_100000"
plan_threads="1 2 4 8 16 32 48 64"
plan_warmup=2
plan_repeat=5
graphs=$plan_graphs
threads=$plan_threads
warmup=$plan_warmup
repeat=$plan_repeat
prefix=hashbag
bench=$root/build/release/bench
pass_through=()

while [[ $# -gt 0 ]]; do
  case $1 in
    -h | --help)
      sed -n '2,36p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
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

# The rev column must name the code that ran: no uncommitted changes to
# tracked files (untracked files, such as earlier results, do not matter).
git -C "$root" rev-parse --git-dir >/dev/null 2>&1 ||
  die "$root is not a git checkout; run from a clone so that the revision is known"
if [[ -n $(git -C "$root" status --porcelain --untracked-files=no) ]]; then
  git -C "$root" status --short --untracked-files=no >&2
  die "the checkout has uncommitted changes (above); commit or discard them first"
fi
[[ -z ${VGC_REV:-} ]] || die "VGC_REV is set; this script takes the revision from git"

# The binary must be built from HEAD: bench --version prints the commit of the
# source tree when it was built (cmake/build_rev.cmake, refreshed on every
# build), with -dirty if tracked files had changes. Comparing commits rather
# than file times survives checkouts, rsync and touched files.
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

impls="seq reach-seq reach-vgc reach-vgc-hashbag bfs-vgc bfs-vgc-hashbag"
host=$(hostname -s)
planned=yes
if [[ $graphs != "$plan_graphs" || $threads != "$plan_threads" ||
  $warmup != "$plan_warmup" || $repeat != "$plan_repeat" ]]; then
  planned=no
fi

echo "hashbag_sweep.sh: host $host, rev $(git -C "$root" rev-parse --short HEAD)"
echo "  impls: $impls"
echo "  graphs: $graphs"
echo "  threads: $threads  warmup $warmup  repeat $repeat  passes 2 (pass 2 reversed)"
[[ $planned == yes ]] || echo "  NOTE: options differ from the plan: not the planned sweep (smoke test)"
echo "  uptime: $(uptime)"

# run_sweep.sh runs in the background and is waited for, so that a signal to
# this script (kill by PID, timeout, Ctrl-C, hang-up) reaches the trap at once.
# The trap sends TERM to run_sweep.sh, whose own handler stops the running
# bench and its flock, so no bench keeps taking the lock; then it waits for
# run_sweep.sh and exits. TERM in every case: a background job of a
# non-interactive shell ignores SIGINT and cannot trap it.
sweep_pid=""
on_signal() {
  trap - INT TERM HUP
  if [[ -n $sweep_pid ]]; then
    kill -TERM "$sweep_pid" 2>/dev/null || true
    wait "$sweep_pid" 2>/dev/null || true
  fi
  echo "hashbag_sweep.sh: interrupted by SIG$1; the sweep was stopped" >&2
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

# Check what ran against the plan: 1 ns slack everywhere, the VGC impls at
# tau 512, the BFS ones at depth 32.
# shellcheck disable=SC2016 # awk program
cols='FNR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }'
bad=$(awk -F, "$cols"'
  { where = FILENAME ": " $col["impl"] " " $col["graph"] " " $col["threads"] ": " }
  $col["timer_slack_ns"] != 1 { print where "timer_slack_ns " $col["timer_slack_ns"] }
  $col["impl"] ~ /vgc/ && $col["tau"] != 512 { print where "tau " $col["tau"] }
  $col["impl"] ~ /^bfs-vgc/ && $col["depth"] != 32 { print where "depth " $col["depth"] }' "${csvs[@]}")
[[ -z $bad ]] || die "rows that differ from the plan:"$'\n'"$bad"

# The hash bags' capacity (n) should never fill up on these graphs; say so if
# one refused keys (spilled), which the results then include.
spills=$(awk -F, "$cols"'
  $col["impl"] ~ /hashbag/ && match($col["impl_stats"], /spilled=[0-9]+/) {
    k = substr($col["impl_stats"], RSTART + 8, RLENGTH - 8)
    if (k + 0 > 0) print FILENAME ": " $col["impl"] " " $col["graph"] " " $col["threads"] ": spilled " k
  }' "${csvs[@]}")
if [[ -n $spills ]]; then
  echo "NOTE: hash bags that refused keys into the spill buffers:"
  echo "$spills"
fi

# The hash-bag variant of bfs-vgc changes two things: the container's cost and
# the frontier's order (hash order scatters the seeds a task takes), which
# changes the work the local searches do. Put that work next to the times:
# for each graph and worker count, the fastest run of each BFS impl over both
# passes, with that run's statistics.
echo
echo "==== bfs-vgc vs bfs-vgc-hashbag: fastest run, and its work"
printf '  %-22s %7s %-16s %10s %12s %10s %10s %8s %8s\n' graph threads impl \
  min_s expansions decreases stale capped deferred
awk -F, "$cols"'
  function stat(k,   r) {
    r = ";" $col["impl_stats"] ";"
    if (match(r, ";" k "=[0-9]+;")) return substr(r, RSTART + length(k) + 2, RLENGTH - length(k) - 3)
    return "-"
  }
  $col["impl"] ~ /^bfs-vgc/ {
    key = $col["graph"] " " $col["threads"] " " $col["impl"]
    if (!(key in best) || $col["minimum_s"] + 0 < best[key] + 0) {
      best[key] = $col["minimum_s"]
      line[key] = sprintf("  %-22s %7d %-16s %10.6f %12s %10s %10s %8s %8s",
        $col["graph"], $col["threads"], $col["impl"], $col["minimum_s"],
        stat("expansions"), stat("decreases"), stat("stale"), stat("capped"),
        stat("deferred"))
    }
  }
  END { for (k in line) print line[k] }' "${csvs[@]}" | sort -k1,1 -k2,2n -k3,3

# The load to state with the results: other_cpus over all processes (median,
# max, how many above 2) and the range of the 1-minute load average.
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
echo
echo "Table and plots (settings without a clean process are marked NOISY):"
echo "  uv run scripts/plot_sweep.py --host $host --out results/$prefix-$host \\"
echo "    results/$prefix-p1-$host.csv results/$prefix-p2-$host.csv"
