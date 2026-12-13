#!/usr/bin/env bash
# Runs the per-task cap measurement of bfs-vgc-edges (nyu-pp-project-ckpt.20)
# on THIS host, through scripts/run_sweep.sh: two passes, each of 8 groups
# (one run_sweep.sh call and CSV each):
#   ref       seq, bfs-vgc (bench defaults: tau 512, depth 32) and
#             bfs-vgc-edges (defaults: tau 2048 edges, depth 32, heavy degree
#             1024, no cap) on soc-LiveJournal1 at 1 16 32 48 64 workers (seq
#             at 1 only; bench runs it only there);
#   ref-ctl   the same on africa_sym and grid_1000_100000 at 1 and 64 workers;
#   cap<B>    bfs-vgc-edges --task-cap <B> on soc-LiveJournal1 at 16 32 48 64;
#   cap<B>-ctl  the same on africa_sym and grid_1000_100000 at 1 and 64;
# for B = 131072 262144 524288 (2^17, 2^18, 2^19), --warmup 2 --repeat 5,
# bench's 1 ns timer slack. Pass 2 reverses the order of the groups and,
# within each, of graphs, impls and worker counts. 2 x 45 bench processes.
# The references run in the same session, so that every speedup and every
# ratio divides numbers measured together on one host by one build.
#
# Usage: scripts/bfs_vgc_edges_cap_sweep.sh [--caps "<edges>"]
#            [--threads "<counts>"] [--ctl-threads "<counts>"]
#            [--warmup <s>] [--repeat <n>] [--prefix <name>] [--bench <path>]
#            [--data <dir>] [--lock <file>]
#
# Every option defaults to the plan above; change them only for a smoke test
# (the script then says the run is not the planned sweep). --threads are the
# LiveJournal worker counts of the cap groups (the ref group adds 1 for seq),
# --ctl-threads those of the control groups. --data, --bench and --lock are
# passed to run_sweep.sh as they are; without --lock it takes this host's lock
# (VGC_BENCH_LOCK, else /scratch/ml10160/vgc-bench.lock on the crunchy hosts,
# else /var/lock/vgc-bench.lock), held around each bench process. Writes
# results/<prefix>-p<pass>-<group>-<host>.{csv,log}; prefix defaults to
# bfs-vgc-edges-cap.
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
  echo "bfs_vgc_edges_cap_sweep.sh: error: $*" >&2
  exit 1
}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
lj=soc-LiveJournal1
ctl="africa_sym grid_1000_100000"
plan_caps="131072 262144 524288"
plan_threads="16 32 48 64"
plan_ctl_threads="1 64"
plan_warmup=2
plan_repeat=5
caps=$plan_caps
threads=$plan_threads
ctl_threads=$plan_ctl_threads
warmup=$plan_warmup
repeat=$plan_repeat
prefix=bfs-vgc-edges-cap
bench=$root/build/release/bench
pass_through=()

while [[ $# -gt 0 ]]; do
  case $1 in
    -h | --help)
      sed -n '2,41p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    --caps | --threads | --ctl-threads | --warmup | --repeat | --prefix | --bench | --data | --lock)
      [[ $# -ge 2 ]] || die "$1 needs a value"
      case $1 in
        --caps) caps=$2 ;;
        --threads) threads=$2 ;;
        --ctl-threads) ctl_threads=$2 ;;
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
for b in $caps; do
  [[ $b =~ ^[0-9]+$ ]] || die "--caps: '$b' is not a number of edges"
done
[[ -n $caps ]] || die "--caps is empty"

# The rev column must name the code that ran: no uncommitted changes to
# tracked files (untracked files, such as earlier results, do not matter).
git -C "$root" rev-parse --git-dir >/dev/null 2>&1 ||
  die "$root is not a git checkout; run from a clone so that the revision is known"
[[ -z ${VGC_REV:-} ]] || die "VGC_REV is set; this script takes the revision from git"

# The binary must be built from HEAD (bench --version; see
# bfs_vgc_edges_sweep.sh), checked again before each group, since
# run_sweep.sh takes the rev column from git.
head=$(git -C "$root" rev-parse HEAD)
check_checkout() {
  if [[ -n $(git -C "$root" status --porcelain --untracked-files=no) ]]; then
    git -C "$root" status --short --untracked-files=no >&2
    die "the checkout has uncommitted changes (above); commit or discard them first"
  fi
  local now
  now=$(git -C "$root" rev-parse HEAD)
  [[ $now == "$head" ]] || die "HEAD moved from $head to $now during the sweep"
  [[ -x $bench ]] || die "bench not found or not executable: $bench"
  local built
  built=$("$bench" --version 2>/dev/null | awk '$1 == "build_rev" { print $2 }') || true
  [[ $built == "$head" ]] ||
    die "$bench was built from '${built:-?}' (bench --version), but HEAD is $head; rebuild it (cmake --build build/release) from this clean checkout"
}
check_checkout
"$bench" --list | awk '$1 == "bfs-vgc-edges" && /--task-cap/ { found = 1 } END { exit !found }' ||
  die "$bench has no bfs-vgc-edges with --task-cap"

reverse() { # the words of $1 in reverse order
  local out=() w
  for w in $1; do out=("$w" ${out[@]+"${out[@]}"}); done
  echo "${out[*]}"
}

host=$(hostname -s)
planned=yes
if [[ $caps != "$plan_caps" || $threads != "$plan_threads" ||
  $ctl_threads != "$plan_ctl_threads" || $warmup != "$plan_warmup" ||
  $repeat != "$plan_repeat" ]]; then
  planned=no
fi

# The groups of a pass: name|impls|graphs|threads|bench args|expected task
# cap (empty: none), which the plan check below compares with the rows.
groups=(
  "ref|seq bfs-vgc bfs-vgc-edges|$lj|1 $threads||"
  "ref-ctl|seq bfs-vgc bfs-vgc-edges|$ctl|$ctl_threads||"
)
for b in $caps; do
  groups+=("cap$b|bfs-vgc-edges|$lj|$threads|--task-cap $b|$b")
  groups+=("cap$b-ctl|bfs-vgc-edges|$ctl|$ctl_threads|--task-cap $b|$b")
done

echo "bfs_vgc_edges_cap_sweep.sh: host $host, rev $(git -C "$root" rev-parse --short HEAD)"
echo "  caps: $caps"
echo "  $lj: threads $threads (ref also 1); controls $ctl: threads $ctl_threads"
echo "  warmup $warmup  repeat $repeat  passes 2 (pass 2 reversed)  groups ${#groups[@]}"
[[ $planned == yes ]] || echo "  NOTE: options differ from the plan: not the planned sweep (smoke test)"
echo "  uptime: $(uptime)"

# run_sweep.sh runs in the background and is waited for, so that a signal to
# this script reaches the trap at once; the trap sends TERM to run_sweep.sh,
# whose own handler stops the running bench and its flock (see
# bfs_vgc_edges_sweep.sh).
sweep_pid=""
on_signal() {
  trap - INT TERM HUP
  if [[ -n $sweep_pid ]]; then
    kill -TERM "$sweep_pid" 2>/dev/null || true
    wait "$sweep_pid" 2>/dev/null || true
  fi
  echo "bfs_vgc_edges_cap_sweep.sh: interrupted by SIG$1; the sweep was stopped" >&2
  exit $((128 + $2))
}
trap 'on_signal INT 2' INT
trap 'on_signal TERM 15' TERM
trap 'on_signal HUP 1' HUP

csvs=() wants=() # each CSV and the task cap its group expects
for pass in 1 2; do
  order=("${groups[@]}")
  if [[ $pass == 2 ]]; then
    order=()
    for ((j = ${#groups[@]} - 1; j >= 0; j--)); do order+=("${groups[j]}"); done
  fi
  for grp in "${order[@]}"; do
    IFS='|' read -r gname i g t args cap <<<"$grp"
    if [[ $pass == 2 ]]; then
      i=$(reverse "$i") g=$(reverse "$g") t=$(reverse "$t")
    fi
    check_checkout
    name=$prefix-p$pass-$gname-$host
    echo
    echo "==== pass $pass, $gname: results/$name.csv"
    "$root/scripts/run_sweep.sh" --name "$name" --impls "$i" --graphs "$g" \
      --threads "$t" --warmup "$warmup" --repeat "$repeat" \
      ${args:+--bench-args "$args"} \
      ${pass_through[@]+"${pass_through[@]}"} &
    sweep_pid=$!
    status=0
    wait "$sweep_pid" || status=$?
    sweep_pid=""
    [[ $status -eq 0 ]] || die "pass $pass, $gname failed (run_sweep.sh exit $status)"
    csvs+=("$root/results/$name.csv")
    wants+=("$cap")
  done
done

# Check what ran against the plan: 1 ns slack everywhere, bfs-vgc at tau 512
# and depth 32, bfs-vgc-edges at tau 2048, depth 32 and heavy degree 1024,
# with task_cap=<B> in impl_stats exactly in the cap<B> groups (bench prints
# heavy_degree and task_cap; run_sweep.sh keeps them in impl_stats). Each CSV
# is checked against the cap of its group (wants), not one parsed from its
# file name, which also holds the host name.
# shellcheck disable=SC2016 # awk program
cols='FNR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }'
bad=""
for j in "${!csvs[@]}"; do
  bad+=$(awk -F, -v want="${wants[j]}" "$cols"'
  { at = FILENAME ": " $col["impl"] " " $col["graph"] " " $col["threads"] ": "
    stats = ";" $col["impl_stats"] ";" }
  $col["timer_slack_ns"] != 1 { print at "timer_slack_ns " $col["timer_slack_ns"] }
  $col["impl"] == "bfs-vgc" && ($col["tau"] != 512 || $col["depth"] != 32) {
    print at "tau " $col["tau"] ", depth " $col["depth"] }
  $col["impl"] == "bfs-vgc-edges" && ($col["tau"] != 2048 || $col["depth"] != 32 ||
      stats !~ /;heavy_degree=1024;/) {
    print at "tau " $col["tau"] ", depth " $col["depth"] ", " $col["impl_stats"] }
  want != "" && ($col["impl"] != "bfs-vgc-edges" || stats !~ (";task_cap=" want ";")) {
    print at "want bfs-vgc-edges with task_cap " want ": " $col["impl_stats"] }
  want == "" && stats ~ /;task_cap=/ { print at "a task cap in a ref group" }' "${csvs[j]}")
  [[ -z $bad || $bad == *$'\n' ]] || bad+=$'\n'
done
[[ -z $bad ]] || die "rows that differ from the plan:"$'\n'"$bad"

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
echo "    results/$prefix-p[12]-*-$host.csv"
