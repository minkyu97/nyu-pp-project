#!/usr/bin/env bash
# Runs bench over implementations x graphs x worker counts and writes one CSV
# row per bench process, plus a log with each run's full output.
#
# Usage: scripts/run_sweep.sh [--impls "<names>"] [--graphs "<names>"]
#            [--threads "<counts>"] [--repeat <n>] [--warmup <seconds>]
#            [--name <sweep>] [--bench <path>] [--data <dir>] [--lock <file>]
#            [--bench-args "<args>"]
#
#   --impls    bench --impl names (default: "seq seq-prefetch")
#   --graphs   graph names, read as <data>/<name>.bin, or paths to .bin files
#              (default: the checkpoint set of scripts/download_data.sh)
#   --threads  PARLAY_NUM_THREADS values (default: "1 2 4 8 16 32 48 64")
#   --repeat   timed runs per bench process (default 5)
#   --warmup   untimed warm-up seconds per bench process, > 0 (default 2)
#   --name     sweep name (default: sweep-<host>-<UTC timestamp>)
#   --bench    the bench binary (default: build/release/bench)
#   --data     graph directory (default: $VGC_DATA_DIR, else data/)
#   --lock     lock file held around each timed process (default:
#              $VGC_BENCH_LOCK, else /scratch/ml10160/vgc-bench.lock if
#              /scratch/ml10160 exists (crunchy2), else /var/lock/vgc-bench.lock;
#              see bd memory bench-locks)
#   --bench-args  more bench options for every run, e.g. "--os-timer-slack"
#              or "--tau 512" (default: none); recorded in the bench_args column
#
# Writes results/<name>.csv and results/<name>.log; both must not exist yet.
# The rev column is the git revision of this checkout (with -dirty if tracked
# files changed), or $VGC_REV if set (for a copy without .git).
#
# Each (impl, graph, thread count) is one bench process, since ParlayLib fixes
# its worker count at startup. Parallelism varies only through
# PARLAY_NUM_THREADS: no taskset or numactl. Sequential implementations
# (seq, seq-prefetch, reach-seq: names starting with "seq" or "reach-seq") run
# only with 1 worker. Every process is run as
#   flock <lock> env PARLAY_NUM_THREADS=<t> <bench> -i <graph> --impl <impl>
#       --warmup <w> --repeat <r> <bench-args>
# so timed runs of different sweeps and agents never overlap. A run counts only
# if bench exits 0, prints nothing on stderr, stdout has the line "check ok"
# and no "warning" line, and bench reports the requested worker count;
# otherwise the script prints the run's output and exits 1, keeping the rows
# written so far. On SIGINT, SIGTERM or SIGHUP it kills the running bench (by
# PID) before exiting, so the lock is never left held.
#
# CSV columns: sweep, host, rev, impl, graph, n, m, source, threads, warmup,
# repeat, average_s, minimum_s, maximum_s, std_dev_s, times_s (the timed runs,
# ';'-separated), timer_slack_ns, timer_slack_from ("bench" if bench printed
# timer_slack_ns, else "inherited": the slack of this script's shell, which
# bench then runs with), tau, depth (blank unless bench prints them), rounds,
# max_frontier, edges_examined,
# impl_stats (every implementation statistic as key=value, ';'-separated),
# reached, levels, edges_traversed, load_time_s, check_time_s, start (UTC,
# when the lock was taken),
# wall_s (the whole process: loading, warm-up, timed runs and checks),
# bench_cpu_s (its user + sys time), other_cpus (average number of CPUs busy
# with anything else during the process, from /proc/stat: other users, and
# builds or tests of other agents, which do not take the lock; near 0 on a
# quiet machine), load1 (1-minute load average when the lock was taken),
# running (runnable tasks then, from /proc/loadavg, the reader included),
# bench_args (--bench-args).
set -euo pipefail

usage() {
  sed -n '5,8p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  echo "See the comment at the top of scripts/run_sweep.sh for details."
}

die() {
  echo "run_sweep.sh: error: $*" >&2
  exit 1
}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
impls="seq seq-prefetch"
graphs="roadNet-CA_sym soc-LiveJournal1 africa_sym north-america_sym grid_1000_100000"
threads="1 2 4 8 16 32 48 64"
repeat=5
warmup=2
name=""
bench=$root/build/release/bench
data=${VGC_DATA_DIR:-$root/data}
if [[ -n ${VGC_BENCH_LOCK:-} ]]; then
  lock=$VGC_BENCH_LOCK
elif [[ -d /scratch/ml10160 ]]; then
  lock=/scratch/ml10160/vgc-bench.lock
else
  lock=/var/lock/vgc-bench.lock
fi
bench_args=""

while [[ $# -gt 0 ]]; do
  case $1 in
    -h | --help)
      usage
      exit 0
      ;;
    --impls | --graphs | --threads | --repeat | --warmup | --name | --bench | --data | --lock | --bench-args)
      [[ $# -ge 2 ]] || die "$1 needs a value"
      case $1 in
        --impls) impls=$2 ;;
        --graphs) graphs=$2 ;;
        --threads) threads=$2 ;;
        --repeat) repeat=$2 ;;
        --warmup) warmup=$2 ;;
        --name) name=$2 ;;
        --bench) bench=$2 ;;
        --data) data=$2 ;;
        --lock) lock=$2 ;;
        --bench-args) bench_args=$2 ;;
      esac
      shift 2
      ;;
    *)
      usage >&2
      die "unknown argument '$1'"
      ;;
  esac
done

# True for a sequential implementation, which runs only with 1 worker.
sequential() {
  [[ $1 == seq* || $1 == reach-seq* ]]
}

read -r -a impl_list <<<"$impls"
read -r -a graph_list <<<"$graphs"
read -r -a thread_list <<<"$threads"
read -r -a extra_args <<<"$bench_args"
[[ $bench_args != *,* ]] || die "--bench-args must not contain a comma"
[[ ${#impl_list[@]} -gt 0 ]] || die "--impls is empty"
[[ ${#graph_list[@]} -gt 0 ]] || die "--graphs is empty"
[[ ${#thread_list[@]} -gt 0 ]] || die "--threads is empty"
for t in "${thread_list[@]}"; do
  [[ $t =~ ^[1-9][0-9]*$ ]] || die "--threads: '$t' is not a positive integer"
done
[[ $repeat =~ ^[1-9][0-9]*$ ]] || die "--repeat: '$repeat' is not a positive integer"
if ! [[ $warmup =~ ^[0-9]+(\.[0-9]+)?$ ]] || ! awk -v w="$warmup" 'BEGIN { exit !(w > 0) }'; then
  die "--warmup: '$warmup' is not a positive number of seconds (the first call pays page faults)"
fi
[[ -x $bench ]] || die "bench not found or not executable: $bench"
command -v flock >/dev/null || die "flock not found"

# Check every name before the first run, so a typo fails fast.
known_impls=$("$bench" --list | awk '{print $1}')
for impl in "${impl_list[@]}"; do
  grep -qxF -- "$impl" <<<"$known_impls" || die "bench has no impl '$impl' (see $bench --list)"
done
graph_paths=()
for g in "${graph_list[@]}"; do
  if [[ $g == *.bin ]]; then path=$g; else path=$data/$g.bin; fi
  [[ -r $path ]] || die "graph not readable: $path"
  graph_paths+=("$path")
done

host=$(hostname -s)
[[ -n $name ]] || name=sweep-$host-$(date -u +%Y%m%dT%H%M%SZ)
[[ $name =~ ^[A-Za-z0-9._-]+$ ]] || die "--name: use only letters, digits, '.', '_' and '-'"
mkdir -p "$root/results"
csv=$root/results/$name.csv
log=$root/results/$name.log
[[ ! -e $csv && ! -e $log ]] || die "results/$name.csv or .log already exists"
if [[ -n ${VGC_REV:-} ]]; then
  rev=$VGC_REV
else
  rev=$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)
  if [[ -n $(git -C "$root" status --porcelain --untracked-files=no 2>/dev/null) ]]; then
    rev+=-dirty
  fi
fi
[[ $rev != *,* ]] || die "VGC_REV must not contain a comma"
inherited_slack=$(cat /proc/self/timerslack_ns 2>/dev/null || echo "")

# The runs, in order: graph, then impl, then worker count.
plan=()
for graph_path in "${graph_paths[@]}"; do
  for impl in "${impl_list[@]}"; do
    for t in "${thread_list[@]}"; do
      if sequential "$impl" && [[ $t != 1 ]]; then continue; fi
      plan+=("$impl|$graph_path|$t")
    done
  done
done
[[ ${#plan[@]} -gt 0 ]] ||
  die "no runs: sequential impls run only with 1 worker, and --threads has no 1"
if [[ " ${thread_list[*]} " != *" 1 "* ]]; then
  for impl in "${impl_list[@]}"; do
    if sequential "$impl"; then
      echo "run_sweep.sh: warning: skipping $impl: sequential impls run only with 1 worker, and --threads has no 1" >&2
    fi
  done
fi

tmp=$(mktemp -d)
flock_pid=""
# On a signal, stop bench by PID, with its process group (setsid makes it a
# group leader, so children it may start go too), then the shell and flock
# above it, so that no process keeps the lock open; then remove $tmp.
# bench.pid is setsid's PID: setsid normally becomes bench (it execs without
# forking, being no group leader), but if it ever forks, bench is its child
# and leads its own group, so the children of bench.pid are stopped too.
on_signal() {
  trap - INT TERM HUP
  local pid
  if [[ -s $tmp/bench.pid ]] && read -r pid <"$tmp/bench.pid"; then
    local child
    for child in $(pgrep -P "$pid" 2>/dev/null); do
      kill -TERM -- "-$child" 2>/dev/null || kill -TERM "$child" 2>/dev/null || true
    done
    kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
  fi
  if [[ -s $tmp/inner.pid ]] && read -r pid <"$tmp/inner.pid"; then
    kill -TERM "$pid" 2>/dev/null || true
  fi
  if [[ -n $flock_pid ]]; then
    kill -TERM "$flock_pid" 2>/dev/null || true
    wait "$flock_pid" 2>/dev/null || true
  fi
  echo "run_sweep.sh: interrupted by SIG$1; $runs_done runs written to $csv" >&2
  [[ -n ${log:-} && -e $log ]] && echo "# interrupted by SIG$1 at $(date -u +%Y-%m-%dT%H:%M:%SZ)" >>"$log"
  rm -rf "$tmp"
  exit $((128 + $2))
}
runs_done=0
trap 'rm -rf "$tmp"' EXIT
trap 'on_signal INT 2' INT
trap 'on_signal TERM 15' TERM
trap 'on_signal HUP 1' HUP

# ---- Sweep header: what ran where, and how busy the machine was -------------

{
  echo "# sweep $name"
  echo "# host $(hostname)  rev $rev  bench $bench"
  echo "# started $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "# impls: ${impl_list[*]}"
  echo "# graphs: ${graph_paths[*]}"
  echo "# threads: ${thread_list[*]}  warmup $warmup  repeat $repeat  lock $lock"
  echo "# bench args: ${extra_args[*]:-(none)}"
  echo "# runs: ${#plan[@]}"
  echo "# inherited timer slack: ${inherited_slack:-unknown} ns"
  echo "# cpu: $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ *//')," \
    "$(nproc) online, $(lscpu 2>/dev/null | awk -F: '/^NUMA node\(s\)/ {gsub(/ /, "", $2); print $2}') NUMA nodes"
  echo "# uptime: $(uptime)"
  echo "# busiest processes now (top, %CPU over 1 s):"
  top -b -n 2 -d 1 -o %CPU -w 120 2>/dev/null | awk '/^top -/ { n++ } n == 2' |
    sed -n '7,13p' | sed 's/^/#   /' || echo "#   (top failed; no process list)"
} >"$log"
sed -n 's/^# //p' "$log"
load1=$(cut -d' ' -f1 /proc/loadavg)
if awk -v l="$load1" 'BEGIN { exit !(l >= 1.0) }'; then
  msg="NOTE: 1-minute load average is $load1 before the sweep; others may be running jobs (see other_cpus per run)"
  echo "# $msg" >>"$log"
  echo "$msg" >&2
fi

# ---- One bench process ------------------------------------------------------

echo "sweep,host,rev,impl,graph,n,m,source,threads,warmup,repeat,average_s,minimum_s,maximum_s,std_dev_s,times_s,timer_slack_ns,timer_slack_from,tau,depth,rounds,max_frontier,edges_examined,impl_stats,reached,levels,edges_traversed,load_time_s,check_time_s,start,wall_s,bench_cpu_s,other_cpus,load1,running,bench_args" >"$csv"

# Keys bench prints itself; any other `key value` line is an implementation
# statistic. bench's heavy_degree and task_cap (bfs-vgc-edges) are left out
# on purpose, so that they are kept in impl_stats.
bench_keys=" graph n m load_time source source_degree source_rule impl tau depth timer_slack_ns warning threads warmup repeat warmup_run time average minimum maximum std reached levels edges_traversed check check_time "

# Runs under the lock: records the load and the CPU time of the whole machine
# (/proc/stat) and of this shell's children (times) around the bench process.
# shellcheck disable=SC2016 # expanded by the inner bash
measured='
dir=$1
shift
echo $$ >"$dir/inner.pid"
date -u +%Y-%m-%dT%H:%M:%SZ >"$dir/start"
cat /proc/loadavg >"$dir/loadavg"
head -n 1 /proc/stat >"$dir/stat0"
times >"$dir/times0"
date +%s.%N >"$dir/t0"
# bench in a new session (its own process group); --wait keeps setsid until
# bench exits even if setsid forks, so the lock is held for all of bench.
setsid --wait "$@" &
echo $! >"$dir/bench.pid"
wait $!
status=$?
date +%s.%N >"$dir/t1"
head -n 1 /proc/stat >"$dir/stat1"
times >"$dir/times1"
exit $status'

clk_tck=$(getconf CLK_TCK)
fail() {
  {
    echo "run_sweep.sh: FAILED: $1"
    echo "---- stdout ----"
    cat "$tmp/out"
    echo "---- stderr ----"
    cat "$tmp/err"
  } | tee -a "$log" >&2
  echo "run_sweep.sh: $runs_done runs written to $csv before the failure" >&2
  exit 1
}

run_one() {
  local impl=$1 graph_path=$2 t=$3
  local graph start
  graph=$(basename "$graph_path" .bin)
  local cmd=(env PARLAY_NUM_THREADS="$t" "$bench" -i "$graph_path" --impl "$impl"
    --warmup "$warmup" --repeat "$repeat" ${extra_args[@]+"${extra_args[@]}"})
  printf '%-14s %-20s threads %-3s ' "$impl" "$graph" "$t"

  rm -f "$tmp"/{start,inner.pid,bench.pid,loadavg,stat0,stat1,times0,times1,t0,t1}
  # In the background and waited for, so that a signal reaches on_signal at
  # once.
  local status=0
  flock "$lock" bash -c "$measured" _ "$tmp" "${cmd[@]}" >"$tmp/out" 2>"$tmp/err" &
  flock_pid=$!
  wait "$flock_pid" || status=$?
  flock_pid=""
  start=$(cat "$tmp/start" 2>/dev/null || echo "")

  {
    echo
    echo "==== run: impl $impl graph $graph threads $t start $start exit $status"
    echo "==== command: PARLAY_NUM_THREADS=$t $bench -i $graph_path --impl $impl --warmup $warmup --repeat $repeat${extra_args[*]:+ ${extra_args[*]}}"
    echo "==== loadavg when the lock was taken: $(cat "$tmp/loadavg" 2>/dev/null)"
    cat "$tmp/out"
    if [[ -s $tmp/err ]]; then
      echo "==== stderr:"
      cat "$tmp/err"
    fi
  } >>"$log"

  local where="impl $impl, graph $graph, threads $t"
  [[ -s $tmp/start ]] || fail "$where: flock could not take the lock $lock (exit $status)"
  [[ $status -eq 0 ]] || fail "$where: bench exited with status $status"
  [[ ! -s $tmp/err ]] || fail "$where: bench wrote to stderr"
  grep -qx 'check ok' "$tmp/out" || fail "$where: no 'check ok' line"
  ! grep -q '^warning' "$tmp/out" || fail "$where: bench printed a warning"
  local got_threads
  got_threads=$(awk '$1 == "threads" {print $2}' "$tmp/out")
  [[ $got_threads == "$t" ]] || fail "$where: bench ran with '$got_threads' workers"

  # bench's values (times without the 's' suffix), comma-separated.
  local row
  row=$(awk -v bench_keys="$bench_keys" '
    function strip(v) { sub(/s$/, "", v); return v }
    $1 == "time" { times = times (times == "" ? "" : ";") strip($2); next }
    $1 == "std" && $2 == "dev" { v["std_dev"] = strip($3); next }
    NF == 2 && $1 ~ /^[a-z0-9_]+$/ {
      if (index(bench_keys, " " $1 " ")) v[$1] = strip($2)
      else { stats = stats (stats == "" ? "" : ";") $1 "=" $2; v[$1] = $2 }
    }
    END {
      printf "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s",
        v["n"], v["m"], v["source"], v["warmup"], v["repeat"],
        v["average"], v["minimum"], v["maximum"], v["std_dev"], times,
        v["timer_slack_ns"], v["tau"], v["depth"], v["rounds"], v["max_frontier"],
        v["edges_examined"], stats, v["reached"], v["levels"],
        v["edges_traversed"], v["load_time"]
      printf ",%s", v["check_time"]
    }' "$tmp/out")
  local n m source w r avg min max sd times slack tau depth rounds maxf edges stats reached levels trav lt ct
  IFS=, read -r n m source w r avg min max sd times slack tau depth rounds maxf edges stats reached levels trav lt ct <<<"$row"
  local slack_from=bench
  if [[ -z $slack ]]; then
    slack=$inherited_slack
    slack_from=inherited
  fi

  # Wall time of the process, its CPU time (user + sys of the children of the
  # inner shell), and the CPUs that everything else used meanwhile: busy
  # jiffies of the machine (user nice system irq softirq steal) minus ours.
  local usage wall cpu others
  usage=$(awk -v tck="$clk_tck" '
    function secs(x) { split(x, p, "m"); sub(/s$/, "", p[2]); return p[1] * 60 + p[2] }
    FILENAME ~ /\/t0$/ { t0 = $1 }
    FILENAME ~ /\/t1$/ { t1 = $1 }
    FILENAME ~ /\/stat0$/ { b0 = $2 + $3 + $4 + $7 + $8 + $9 }
    FILENAME ~ /\/stat1$/ { b1 = $2 + $3 + $4 + $7 + $8 + $9 }
    FILENAME ~ /\/times0$/ && FNR == 2 { c0 = secs($1) + secs($2) }
    FILENAME ~ /\/times1$/ && FNR == 2 { c1 = secs($1) + secs($2) }
    END {
      wall = t1 - t0; cpu = c1 - c0
      others = wall > 0 ? ((b1 - b0) / tck - cpu) / wall : 0
      if (others < 0) others = 0
      printf "%.3f %.2f %.2f", wall, cpu, others
    }' "$tmp"/t0 "$tmp"/t1 "$tmp"/stat0 "$tmp"/stat1 "$tmp"/times0 "$tmp"/times1)
  read -r wall cpu others <<<"$usage"
  local la1 running
  read -r la1 _ _ running _ <"$tmp/loadavg"
  running=${running%%/*}
  echo "==== wall ${wall}s  bench cpu ${cpu}s  other cpus ${others}" >>"$log"

  echo "$name,$host,$rev,$impl,$graph,$n,$m,$source,$t,$w,$r,$avg,$min,$max,$sd,$times,$slack,$slack_from,$tau,$depth,$rounds,$maxf,$edges,$stats,$reached,$levels,$trav,$lt,$ct,$start,$wall,$cpu,$others,$la1,$running,${extra_args[*]:-}" >>"$csv"
  runs_done=$((runs_done + 1))
  echo "min ${min}s  avg ${avg}s  other_cpus $others  check ok"
}

for run in "${plan[@]}"; do
  IFS='|' read -r impl graph_path t <<<"$run"
  run_one "$impl" "$graph_path" "$t"
done

echo "# finished $(date -u +%Y-%m-%dT%H:%M:%SZ)  uptime: $(uptime)" >>"$log"
echo "run_sweep.sh: $runs_done runs, all check ok"
echo "  $csv"
echo "  $log"
