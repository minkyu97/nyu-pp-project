# /// script
# requires-python = ">=3.9"
# dependencies = ["matplotlib>=3.5"]
# ///
"""Profiling sweep with vgc_profile (scheduler augmentation), and its plots.

Usage:
  python3 scripts/profile_sweep.py run [--impls "<names>"] [--graphs "<names>"]
      [--threads "<counts>"] [--warmup <seconds>] [--name <sweep>]
      [--profile <path>] [--data <dir>] [--lock <file>] [--out <dir>]
  uv run scripts/profile_sweep.py plot [--threads <n>] [--fork-cost-ns <ns>]
      <sweep dir>

run: one vgc_profile process per (graph, impl, worker count), in that order,
each holding the lock (flock, as scripts/run_sweep.sh) so that it never
overlaps a timed run. Defaults: impls "frontier bfs-vgc reach-vgc", graphs
"grid_1000_100000 africa_sym soc-LiveJournal1" (<data>/<name>.bin, or paths),
threads "1 16 64", warmup 2 s, profile build/profile/vgc_profile, data
$VGC_DATA_DIR else data/, lock $VGC_BENCH_LOCK else
/scratch/ml10160/vgc-bench.lock if /scratch/ml10160 exists else
/var/lock/vgc-bench.lock, out results/profile. Writes into <out>/<name>/
(must not exist; name defaults to profile-<host>-<UTC timestamp>):
  summary.csv            one row per process (columns: SUMMARY_COLUMNS);
                         other_cpus is the number of CPUs that everything
                         else kept busy during the process (from /proc/stat,
                         as run_sweep.sh; above 2: NOISY), load1 the load
                         average when the lock was taken
  <graph>.<impl>.<t>.rounds.csv, .grain.csv   vgc_profile --rounds-out and
                         --grain-out of that process
  profile.log            uptime and top at the start and the end, and every
                         process's command, load and full output
A process counts only if it exits 0, prints nothing on stderr and prints
"check ok"; otherwise the run stops (exit 1), keeping what it wrote. Only
the standard library is needed for run (python3 on the crunchy hosts).

The numbers are work, span and granularity, not speed: vgc_profile runs the
fork's scheduler with the hooks, so time and time_plain are not bench times.

plot: from a sweep dir, writes into it
  profile-table.txt  per graph, impl and worker count: time T, work W, span
      S, parallelism W/S, forks, work per fork, P*T - W (idle and scheduler
      time), rounds, and per round (rounds 0 to R-1): median work, median
      span, median W/S, and the share of the span in rounds with W/S < 2
  rounds-<t>w.pdf    per graph (columns), every round of the --threads run
      (default: the largest worker count) as a point at (round work,
      round W/S), one color per impl (log-log)
  grain-<t>w.pdf     the granularity analysis of Westrick et al. (SPAA'26,
      section 3): per graph (columns) and impl (rows), every bin of pardo
      sub-dags at (work w, work per fork w/f), area by the bin's share of the
      total sub-dag work; --fork-cost-ns draws w/f = that cost (the cost of
      one fork) as a dashed line
"""

import argparse
import csv
import fcntl
import os
import resource
import signal
import socket
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SUMMARY_COLUMNS = [
    "sweep", "host", "rev", "graph", "n", "m", "source", "impl", "tau",
    "depth", "threads", "warmup", "start", "wall_s", "cpu_s", "other_cpus",
    "load1", "time_plain_s", "time_s",
    "work_s", "span_s", "parallelism", "forks", "work_per_fork_s", "other_s",
    "rounds", "rounds_csv", "grain_csv",
]  # fmt: skip
KEYS = {  # summary column: vgc_profile key
    "n": "n", "m": "m", "source": "source", "tau": "tau", "depth": "depth",
    "time_plain_s": "time_plain", "time_s": "time", "work_s": "work",
    "span_s": "span", "parallelism": "parallelism", "forks": "forks",
    "work_per_fork_s": "work_per_fork", "other_s": "other", "rounds": "rounds",
}  # fmt: skip

# The colors and markers of scripts/plot_sweep.py, so an impl looks the same
# in every figure.
SLOTS = {
    "frontier": ("#257de0", "o"),
    "reach-frontier": ("#b03ab8", "P"),
    "reach-vgc": ("#f47230", "s"),
    "bfs-vgc": ("#00b894", "^"),
}
OTHER_SLOT = ("#ee7fac", "v")
IMPL_ORDER = ["frontier", "reach-frontier", "reach-vgc", "bfs-vgc"]
SHORT = {
    "roadNet-CA_sym": "roadNet-CA",
    "soc-LiveJournal1": "LiveJournal",
    "africa_sym": "africa",
    "north-america_sym": "north-america",
    "grid_1000_100000": "grid 1000x100000",
}
TEXT = "#191919"
TEXT_2 = "#666666"
GRID = "#e5e5e5"
LOW_PARALLELISM = 2.0  # a round with W/S below this is nearly sequential


# ---- run --------------------------------------------------------------------


class Stop(Exception):
    pass


def on_signal(signum, _frame):
    raise Stop(f"signal {signum}")


def git_rev():
    if os.environ.get("VGC_REV"):
        return os.environ["VGC_REV"]
    try:
        rev = subprocess.run(
            ["git", "-C", ROOT, "rev-parse", "HEAD"],
            capture_output=True, text=True, check=True,
        ).stdout.strip()  # fmt: skip
        dirty = subprocess.run(
            ["git", "-C", ROOT, "status", "--porcelain", "--untracked-files=no"],
            capture_output=True, text=True, check=True,
        ).stdout.strip()  # fmt: skip
        return rev + ("-dirty" if dirty else "")
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def default_lock():
    if os.environ.get("VGC_BENCH_LOCK"):
        return os.environ["VGC_BENCH_LOCK"]
    if os.path.isdir("/scratch/ml10160"):
        return "/scratch/ml10160/vgc-bench.lock"
    return "/var/lock/vgc-bench.lock"


NOISY = 2.0  # other_cpus above this: the machine was not quiet (as plot_sweep.py)


def busy_ticks():
    """CPU ticks the whole machine has spent busy (user, nice, system, irq,
    softirq, steal: the first line of /proc/stat), as run_sweep.sh."""
    with open("/proc/stat") as f:
        v = [int(x) for x in f.readline().split()[1:]]
    return v[0] + v[1] + v[2] + v[5] + v[6] + v[7]


def children_cpu():
    r = resource.getrusage(resource.RUSAGE_CHILDREN)
    return r.ru_utime + r.ru_stime


def machine_state():
    """uptime and the top processes, for the log."""
    out = []
    for cmd in (["uptime"], ["top", "-b", "-n", "1", "-w", "200"]):
        try:
            text = subprocess.run(cmd, capture_output=True, text=True, check=False).stdout
        except OSError:
            continue
        out.append("\n".join(text.splitlines()[:20]))
    return "\n".join(out)


def parse_output(text):
    kv = {}
    for line in text.splitlines():
        key, _, value = line.partition(" ")
        kv[key] = value
    return kv


def seconds(value):
    return value.removesuffix("s")


def run(args):
    profile = os.path.abspath(args.profile)
    if not os.access(profile, os.X_OK):
        sys.exit(f"profile_sweep.py: no vgc_profile at {profile} "
                 "(cmake -S . -B build/profile -DVGC_PROFILE=ON)")  # fmt: skip
    data = args.data or os.environ.get("VGC_DATA_DIR") or os.path.join(ROOT, "data")
    graphs = []
    for g in args.graphs.split():
        path = g if g.endswith(".bin") else os.path.join(data, g + ".bin")
        if not os.path.isfile(path):
            sys.exit(f"profile_sweep.py: no graph {path}")
        graphs.append((os.path.basename(path)[: -len(".bin")], path))
    threads = [int(t) for t in args.threads.split()]
    host = socket.gethostname().split(".")[0]
    name = args.name or "profile-{}-{}".format(
        host, time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()))
    out = os.path.join(args.out, name)
    os.makedirs(out)  # fails if it exists
    rev = git_rev()
    lock_path = args.lock or default_lock()
    for s in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(s, on_signal)

    total = len(graphs) * len(args.impls.split()) * len(threads)
    k = 0
    tck = os.sysconf("SC_CLK_TCK")
    with open(os.path.join(out, "summary.csv"), "w", newline="") as f, open(
        os.path.join(out, "profile.log"), "w"
    ) as log:
        log.write(f"# sweep {name} host {host} rev {rev} lock {lock_path}\n"
                  f"# started {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}\n"
                  f"{machine_state()}\n\n")  # fmt: skip
        w = csv.DictWriter(f, fieldnames=SUMMARY_COLUMNS, lineterminator="\n")
        w.writeheader()
        for graph, path in graphs:
            for impl in args.impls.split():
                for t in threads:
                    k += 1
                    stem = f"{graph}.{impl}.{t}"
                    rounds_csv, grain_csv = stem + ".rounds.csv", stem + ".grain.csv"
                    cmd = [profile, "-i", path, "--impl", impl, "--warmup",
                           str(args.warmup), "--rounds-out",
                           os.path.join(out, rounds_csv), "--grain-out",
                           os.path.join(out, grain_csv)]  # fmt: skip
                    env = dict(os.environ, PARLAY_NUM_THREADS=str(t))
                    print(f"[{k}/{total}] {graph} {impl} threads={t}", flush=True)
                    try:
                        with open(lock_path, "a") as lock:
                            fcntl.flock(lock, fcntl.LOCK_EX)
                            start = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
                            load1 = os.getloadavg()[0]
                            b0, c0, t0 = busy_ticks(), children_cpu(), time.monotonic()
                            p = subprocess.run(cmd, env=env, capture_output=True,
                                               text=True, check=False)  # fmt: skip
                            b1, c1, t1 = busy_ticks(), children_cpu(), time.monotonic()
                    except (Stop, KeyboardInterrupt) as e:
                        sys.exit(f"profile_sweep.py: stopped ({e or 'interrupt'})")
                    # The CPUs everything else kept busy during the process:
                    # other users, and our unlocked builds (near 0 if quiet).
                    wall, cpu = t1 - t0, c1 - c0
                    others = max(0.0, ((b1 - b0) / tck - cpu) / wall) if wall > 0 else 0.0
                    log.write(f"$ PARLAY_NUM_THREADS={t} {' '.join(cmd)}\n"
                              f"start {start} load1 {load1:.2f} wall {wall:.3f}s "
                              f"cpu {cpu:.2f}s other_cpus {others:.2f}\n"
                              f"{p.stdout}{p.stderr}\n")  # fmt: skip
                    log.flush()
                    kv = parse_output(p.stdout)
                    if p.returncode != 0 or p.stderr or kv.get("check") != "ok":
                        print(p.stdout + p.stderr, file=sys.stderr)
                        sys.exit(f"profile_sweep.py: {stem} failed (exit {p.returncode})")
                    if kv.get("threads") != str(t):
                        sys.exit(f"profile_sweep.py: {stem} ran with "
                                 f"{kv.get('threads')} workers, not {t}")  # fmt: skip
                    row = {"sweep": name, "host": host, "rev": rev, "graph": graph,
                           "impl": impl, "threads": t, "warmup": args.warmup,
                           "start": start, "wall_s": f"{wall:.3f}",
                           "cpu_s": f"{cpu:.2f}", "other_cpus": f"{others:.2f}",
                           "load1": f"{load1:.2f}", "rounds_csv": rounds_csv,
                           "grain_csv": grain_csv}  # fmt: skip
                    for col, key in KEYS.items():
                        row[col] = seconds(kv.get(key, ""))
                    w.writerow(row)
                    f.flush()
                    print(f"  W/S {kv.get('parallelism')}  other_cpus {others:.2f}"
                          f"{'  NOISY' if others > NOISY else ''}", flush=True)  # fmt: skip
        log.write(f"# finished {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}\n"
                  f"{machine_state()}\n")  # fmt: skip
    print(f"wrote {out}")


# ---- plot -------------------------------------------------------------------


def read_rows(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def read_rounds(path):
    """The rounds 0 to R-1 of a --rounds-out file: (work, span) in seconds."""
    # Row -1 is the setup and the last row what follows the last round.
    rows = [r for r in read_rows(path) if int(r["round"]) >= 0][:-1]
    return [(float(r["work"]), float(r["span"])) for r in rows]


def read_grain(path):
    return [
        (int(r["work_bin"]), int(r["wpf_bin"]), int(r["count"]), float(r["work"]))
        for r in read_rows(path)
    ]


def bin_center_ns(b):
    """The geometric middle of bin b, [2^(b-1), 2^b) ns; bin 0 is 0 ns."""
    return 0.0 if b == 0 else 2.0 ** (b - 0.5)


def impl_order(impls):
    return sorted(impls, key=lambda i: (IMPL_ORDER.index(i) if i in IMPL_ORDER else 99, i))


def graph_order(rows):
    seen = []
    for r in rows:
        if r["graph"] not in seen:
            seen.append(r["graph"])
    return seen


def fmt_s(x):
    """Seconds with a unit that keeps 3 significant digits."""
    for unit, scale in (("s", 1), ("ms", 1e-3), ("us", 1e-6), ("ns", 1e-9)):
        if x >= scale or unit == "ns":
            return f"{x / scale:.3g}{unit}"
    return f"{x:g}s"


def round_summary(rounds):
    if not rounds:
        return {"med_w": 0, "med_s": 0, "med_par": 0, "low_share": 0}
    par = [w / s if s > 0 else 1.0 for w, s in rounds]
    span = sum(s for _, s in rounds)
    low = sum(s for (w, s), p in zip(rounds, par) if p < LOW_PARALLELISM)
    return {
        "med_w": statistics.median(w for w, _ in rounds),
        "med_s": statistics.median(s for _, s in rounds),
        "med_par": statistics.median(par),
        "low_share": low / span if span > 0 else 0,
    }


def other_cpus_cell(r):
    if not r.get("other_cpus"):
        return "-"
    x = float(r["other_cpus"])
    return f"{x:.2f}" + (" NOISY" if x > NOISY else "")


def write_table(rows, sweep_dir):
    header = ["graph", "impl", "P", "T", "W", "S", "W/S", "forks", "W/fork",
              "P*T-W", "rounds", "med W/rd", "med S/rd", "med W/S/rd",
              "S share W/S<2", "other_cpus"]  # fmt: skip
    lines = []
    for g in graph_order(rows):
        for impl in impl_order({r["impl"] for r in rows if r["graph"] == g}):
            for r in sorted((r for r in rows if r["graph"] == g and r["impl"] == impl),
                            key=lambda r: int(r["threads"])):  # fmt: skip
                rs = round_summary(read_rounds(os.path.join(sweep_dir, r["rounds_csv"])))
                lines.append([
                    SHORT.get(g, g), impl, r["threads"], fmt_s(float(r["time_s"])),
                    fmt_s(float(r["work_s"])), fmt_s(float(r["span_s"])),
                    f"{float(r['parallelism']):.3g}", r["forks"],
                    fmt_s(float(r["work_per_fork_s"])), fmt_s(float(r["other_s"])),
                    r["rounds"], fmt_s(rs["med_w"]), fmt_s(rs["med_s"]),
                    f"{rs['med_par']:.3g}", f"{100 * rs['low_share']:.0f}%",
                    other_cpus_cell(r),
                ])  # fmt: skip
    widths = [max(len(str(x)) for x in col) for col in zip(header, *lines)]
    text = "\n".join(
        "  ".join(str(x).rjust(wd) for x, wd in zip(line, widths))
        for line in [header] + lines
    )
    hosts = sorted({r["host"] for r in rows})
    revs = sorted({r["rev"] for r in rows})
    loads = [float(r["load1"]) for r in rows]
    others = [float(r["other_cpus"]) for r in rows if r.get("other_cpus")]
    load_note = ""
    if others:
        noisy = sum(x > NOISY for x in others)
        load_note = (f", other_cpus median {statistics.median(others):.2f} max "
                     f"{max(others):.2f}, {noisy} of {len(others)} runs NOISY "
                     f"(other_cpus > {NOISY:g})")  # fmt: skip
    note = (f"host {', '.join(hosts)}, rev {', '.join(revs)}, load1 "
            f"{min(loads):.2f}-{max(loads):.2f}{load_note}. "
            "T: wall time of the profiled run "
            "(fork scheduler with hooks, not a bench time); W, S: work and span "
            "from strand timers; P*T-W: idle and scheduler time; per round: "
            "rounds 0..R-1.")  # fmt: skip
    with open(os.path.join(sweep_dir, "profile-table.txt"), "w") as f:
        f.write(text + "\n\n" + note + "\n")
    print(text)
    print()
    print(note)


def style_axes(ax):
    ax.grid(True, color=GRID, lw=0.6, zorder=0)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.tick_params(colors=TEXT_2, labelsize=8)


def pick_threads(rows, threads):
    counts = sorted({int(r["threads"]) for r in rows})
    if threads is None:
        return counts[-1]
    if threads not in counts:
        sys.exit(f"profile_sweep.py: no runs with {threads} workers (have {counts})")
    return threads


def plot_rounds(plt, rows, sweep_dir, t):
    graphs = graph_order(rows)
    fig, axes = plt.subplots(1, len(graphs), figsize=(3.2 * len(graphs), 3.0),
                             squeeze=False)  # fmt: skip
    handles = {}
    for ax, g in zip(axes[0], graphs):
        for r in rows:
            if r["graph"] != g or int(r["threads"]) != t:
                continue
            rounds = read_rounds(os.path.join(sweep_dir, r["rounds_csv"]))
            pts = [(w, w / s) for w, s in rounds if w > 0 and s > 0]
            if not pts:
                continue
            color, marker = SLOTS.get(r["impl"], OTHER_SLOT)
            h = ax.scatter([p[0] for p in pts], [p[1] for p in pts], s=8,
                           marker=marker, color=color, alpha=0.35 if len(pts) > 500 else 0.8,
                           linewidths=0, rasterized=len(pts) > 2000, zorder=3)  # fmt: skip
            handles[r["impl"]] = h
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.axhline(1, color=TEXT_2, lw=0.8, ls=":", zorder=2)
        ax.set_title(SHORT.get(g, g), fontsize=9, color=TEXT)
        ax.set_xlabel("work of the round (s)", fontsize=8, color=TEXT_2)
        style_axes(ax)
    axes[0][0].set_ylabel("parallelism W/S of the round", fontsize=8, color=TEXT_2)
    order = impl_order(handles)
    fig.legend([handles[i] for i in order], order, loc="upper center", ncol=len(order),
               frameon=False, fontsize=8, markerscale=1.5)  # fmt: skip
    fig.tight_layout(rect=(0, 0, 1, 0.9))
    path = os.path.join(sweep_dir, f"rounds-{t}w.pdf")
    fig.savefig(path, dpi=200)
    plt.close(fig)
    print(f"wrote {path}")


def plot_grain(plt, rows, sweep_dir, t, fork_cost_ns):
    graphs = graph_order(rows)
    impls = impl_order({r["impl"] for r in rows})
    fig, axes = plt.subplots(len(impls), len(graphs),
                             figsize=(3.0 * len(graphs), 2.4 * len(impls)),
                             squeeze=False, sharex=True, sharey=True)  # fmt: skip
    for j, g in enumerate(graphs):
        for i, impl in enumerate(impls):
            ax = axes[i][j]
            style_axes(ax)
            ax.set_xscale("log")
            ax.set_yscale("log")
            run_rows = [r for r in rows if r["graph"] == g and r["impl"] == impl
                        and int(r["threads"]) == t]  # fmt: skip
            if i == 0:
                ax.set_title(SHORT.get(g, g), fontsize=9, color=TEXT)
            if j == 0:
                ax.set_ylabel(f"{impl}\nwork per fork w/f (ns)", fontsize=8, color=TEXT_2)
            if i == len(impls) - 1:
                ax.set_xlabel("sub-dag work w (ns)", fontsize=8, color=TEXT_2)
            if fork_cost_ns:
                ax.axhline(fork_cost_ns, color=TEXT_2, lw=0.8, ls="--", zorder=2)
            if not run_rows:
                continue
            bins = [b for b in read_grain(os.path.join(sweep_dir, run_rows[0]["grain_csv"]))
                    if b[0] > 0 and b[1] > 0]  # fmt: skip
            total = sum(b[3] for b in bins) or 1.0
            color, marker = SLOTS.get(impl, OTHER_SLOT)
            ax.scatter([bin_center_ns(b[0]) for b in bins],
                       [bin_center_ns(b[1]) for b in bins],
                       s=[4 + 300 * b[3] / total for b in bins], marker=marker,
                       color=color, alpha=0.6, linewidths=0, zorder=3)  # fmt: skip
    fig.suptitle(f"pardo sub-dags at {t} workers (area: share of sub-dag work)",
                 fontsize=9, color=TEXT)  # fmt: skip
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    path = os.path.join(sweep_dir, f"grain-{t}w.pdf")
    fig.savefig(path)
    plt.close(fig)
    print(f"wrote {path}")


def plot(args):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    rows = read_rows(os.path.join(args.sweep, "summary.csv"))
    if not rows:
        sys.exit("profile_sweep.py: empty summary.csv")
    write_table(rows, args.sweep)
    t = pick_threads(rows, args.threads)
    plot_rounds(plt, rows, args.sweep, t)
    plot_grain(plt, rows, args.sweep, t, args.fork_cost_ns)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--impls", default="frontier bfs-vgc reach-vgc")
    r.add_argument("--graphs", default="grid_1000_100000 africa_sym soc-LiveJournal1")
    r.add_argument("--threads", default="1 16 64")
    r.add_argument("--warmup", type=float, default=2.0)
    r.add_argument("--name")
    r.add_argument("--profile", default=os.path.join(ROOT, "build/profile/vgc_profile"))
    r.add_argument("--data")
    r.add_argument("--lock")
    r.add_argument("--out", default=os.path.join(ROOT, "results/profile"))
    p = sub.add_parser("plot")
    p.add_argument("--threads", type=int)
    p.add_argument("--fork-cost-ns", type=float)
    p.add_argument("sweep")
    args = ap.parse_args()
    if args.cmd == "run":
        run(args)
    else:
        plot(args)


if __name__ == "__main__":
    main()
