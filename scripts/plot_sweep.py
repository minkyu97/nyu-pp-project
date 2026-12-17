# /// script
# requires-python = ">=3.9"
# dependencies = ["matplotlib>=3.5"]
# ///
"""Plots (PDF) and a text table from run_sweep.sh CSVs.

Usage: uv run scripts/plot_sweep.py [--stat minimum|average] [--out <dir>]
           [--host <host>] [--drop-noisy] [--bar-workers <n>]
           [--tau-study <impl> [--param tau|depth] [--workers <n,...>]]
           <sweep.csv>...

Rows: every CSV row is one bench process. Rows of the same setting, i.e. the
same (host, impl, variant, graph, threads), are reduced to one: among the
rows whose other_cpus is at most 2 (a quiet machine) if there are any, else
among all, the fastest (--stat of its timed runs). The table prints of how
many processes it is the minimum ("best of") and flags NOISY when its
other_cpus is above 2. --drop-noisy drops rows above 2 instead. The variant
comes from the CSV columns, not the raw options, so a default-tau run and an
explicit --tau 512 run are the same setting: tau=<tau column>, depth=<depth
column or depth statistic>, os-slack (bench kept the OS timer slack), then
any other bench_args. Any timer slack but 1 ns counts as os-slack, also the
inherited slack of an older bench. Rows of different hosts never mix (with
several hosts, pick one with --host), nor rows of different bench builds:
with several revs in the CSVs, rev=<rev> is part of every variant. A speedup
divides by the baseline (1 worker) of the same rev, slack and other options,
ignoring tau and depth; a NOISY baseline is marked with '*' in the table, in
the panel title and on the bar.

Baselines by output: speedups never divide a reachability impl by a BFS
baseline or the other way round. Distance impls (frontier, bfs-vgc,
bfs-vgc-edges) divide by seq (and seq-prefetch); reachability impls
(reach-frontier, reach-vgc) divide by reach-seq. Without any reach-seq row in
the CSVs, the reachability impls fall back to the old behaviour, divided by
seq and seq-prefetch, and their labels say "vs BFS seq (no reach-seq run)".
With reach-seq rows, they are left out of the seq-prefetch figure (there is no
prefetching reach-seq), and the table shows each reach-seq time divided by the
seq time of the same graph (reach-seq/seq: what distances cost sequentially).
A series with no baseline of its rev and slack on a graph (e.g. reach-vgc rows
of an older sweep next to new reach-seq rows) is left out of that panel or
bar, and a "note:" line on stdout says so. The table also gives bfs-vgc-edges
a "vs bfs-vgc" column: bfs-vgc's time over its own at the same worker count,
graph, depth, rev and slack (tau, the heavy threshold and the task cap differ
by design; of several bfs-vgc series, the one of the default tau 512), '*' if
either is NOISY, '-' if that series has no run there. --heavy-degree <n> and
--task-cap <n> are variant parts heavy=<n> and task_cap=<n>, which the
baselines ignore like tau and depth.

Writes into --out (default: the first CSV's directory; created if missing):
  speedup-vs-<baseline>.pdf   for baseline seq and seq-prefetch (1 worker):
      one panel per graph, worker count on x, speedup = baseline time / impl
      time on y (both log), one line per parallel impl and variant (color by
      impl, line style by variant; hollow markers: other_cpus > 2); with the
      seq baseline, seq-prefetch is a dotted horizontal line. In the seq
      figure, reachability impls divide by reach-seq (see above).
  speedup-at-max-workers.pdf  for slides: per graph, one bar per parallel impl
      and variant (hatch by variant) at the largest worker count, plus
      seq-prefetch; speedup over seq (reach-seq for reachability impls), log
      axis, bars grow up or down from 1x.
      With --bar-workers <n>: speedup-at-<n>-workers.pdf at n workers.
  tau-study-<impl>.pdf        only with --tau-study <impl> (depth-study-<impl>.pdf
      with --param depth): that impl at the --workers counts (comma-separated;
      default: the largest it ran with), x = tau or depth (log2; an uncapped
      depth, >= 2^30, sits one doubling past the largest finite one), one
      column per graph, rows: time (the baseline as a dashed line: reach-seq
      for a reachability impl if there is one, else seq), rounds,
      edges_examined / m; one line style per worker count and per setting of
      the other parameters, skipping settings with only one value.

Plotting only; Python is not used for any implementation.
"""

import argparse
import csv
import math
import os
import re
import sys
from collections import defaultdict

import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.ticker import FixedLocator, NullLocator

NOISY = 2.0  # other_cpus above this: the machine was not quiet
DEFAULT_HEAVY = "1024"  # bench's --heavy-degree default (HEAVY_DEGREE)
NO_TASK_CAP = str(2**64 - 1)  # bench's --task-cap default: no cap (SIZE_MAX)
BASELINES = ["seq", "seq-prefetch"]  # BFS baselines (1 worker), one figure each
REACH_BASELINE = "reach-seq"  # the baseline of the reachability impls
SEQUENTIAL = ("seq", "seq-prefetch", "reach-seq")  # run with 1 worker only
# Base impls in legend order.
IMPL_ORDER = [
    "frontier",
    "reach-frontier",
    "reach-vgc",
    "bfs-vgc",
    "bfs-vgc-edges",
    "seq-prefetch",
]
LABELS = {
    "frontier": "frontier (a): BFS",
    "reach-frontier": "reach-frontier: reachability only",
    "reach-vgc": "reach-vgc (b): reachability only",
    "bfs-vgc": "bfs-vgc (c): BFS",
    "bfs-vgc-edges": "bfs-vgc-edges: BFS, edge budget",
    "seq-prefetch": "seq-prefetch (1 worker)",
    "reach-seq": "reach-seq (1 worker): reachability only",
}
# Fixed color and marker of each base impl in every figure; other impls share
# OTHER_SLOT. Every impl has its own marker as well, since frontier's blue and
# reach-frontier's purple are close for deuteranopes (CVD delta E 7.3).
SLOTS = {
    "frontier": ("#257de0", "o"),
    "reach-frontier": ("#b03ab8", "P"),
    "reach-vgc": ("#f47230", "s"),
    "bfs-vgc": ("#00b894", "^"),
    "bfs-vgc-edges": ("#8a6d00", "X"),
    "seq-prefetch": ("#008a17", "D"),
}
OTHER_SLOT = ("#ee7fac", "v")
LINESTYLES = ["-", "--", ":", "-."]  # by variant, within an impl
HATCHES = ["", "//", "..", "xx", "\\\\"]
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


# ---- Reading and reducing rows ----------------------------------------------


def number(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def depth_of(row):
    if row.get("depth"):
        return row["depth"]
    for kv in (row.get("impl_stats") or "").split(";"):
        k, _, v = kv.partition("=")
        if k == "depth":
            return v
    args = (row.get("bench_args") or "").split()
    if "--depth" in args and args.index("--depth") + 1 < len(args):
        return args[args.index("--depth") + 1]
    return ""


def variant_of(row):
    """The setting beyond impl, graph and threads, from the columns."""
    parts = []
    if row.get("tau"):
        parts.append("tau=" + row["tau"])
    depth = depth_of(row)
    if depth:
        parts.append("depth=" + depth)
    # Any slack but 1 ns, whether bench kept the OS default or an older bench
    # simply inherited it (timer_slack_from "inherited").
    if (row.get("timer_slack_ns") or "1") != "1":
        parts.append("os-slack")
    args = (row.get("bench_args") or "").split()
    rest, i = [], 0
    heavy = cap = None
    while i < len(args):
        if args[i] in ("--tau", "--depth"):
            i += 2
            continue
        if args[i] == "--heavy-degree" and i + 1 < len(args):
            heavy = args[i + 1]
            i += 2
            continue
        if args[i] == "--task-cap" and i + 1 < len(args):
            cap = args[i + 1]
            i += 2
            continue
        if args[i] != "--os-timer-slack":
            rest.append(args[i])
        i += 1
    # bench's defaults given explicitly are the default setting, not a series
    # of their own.
    if heavy is not None and heavy != DEFAULT_HEAVY:
        parts.append("heavy=" + heavy)
    if cap is not None and cap != NO_TASK_CAP:
        parts.append("task_cap=" + cap)
    if rest:
        parts.append(" ".join(rest))
    return tuple(parts)


PARALLEL_PARTS = ("tau=", "depth=", "heavy=", "task_cap=")


def seq_part(variant):
    """The parts of a variant that also apply to sequential code (rev, slack,
    other options): a baseline must match these, while tau, depth, the heavy
    threshold and the task cap only concern the parallel impls."""
    return tuple(p for p in variant if not p.startswith(PARALLEL_PARTS))


def baseline(points, b, variant, g):
    """The baseline b (1 worker) for a run of the given variant on graph g:
    same host (all points are), same rev and slack; None if there is none."""
    return points.get((b, seq_part(variant), g, 1))


# Impls with a "vs <peer>" table column: the peer's time over theirs at the
# same worker count, graph, rev and slack (one host and build, as everywhere).
PEERS = {"bfs-vgc-edges": "bfs-vgc"}
PEER_TAU = {"bfs-vgc": "512"}  # the peer's default tau, preferred among several


def peer(points, impl, variant, g, t):
    """The point of PEERS[impl] that impl's run (variant, g, t) is compared
    with, or None. The peer series is chosen once for the whole series, not
    per point: among the peer's variants with the same parts but tau, the
    heavy threshold and the task cap (the same depth, rev, slack and other
    options), the only one, else the one with the peer's default tau; then its
    run at (g, t)."""

    def key(v):
        return tuple(x for x in v if not x.startswith(("tau=", "heavy=", "task_cap=")))

    p_impl = PEERS[impl]
    vs = {v for (i, v, _, _) in points if i == p_impl and key(v) == key(variant)}
    if len(vs) > 1:
        vs = {v for v in vs if "tau=" + PEER_TAU.get(p_impl, "") in v}
    return points.get((p_impl, vs.pop(), g, t)) if len(vs) == 1 else None


def sequential(impl):
    return impl in SEQUENTIAL


def reachability(impl):
    """True for an impl that returns reachability flags, not distances."""
    return impl.startswith("reach-")


def has_reach_seq(points):
    return any(k[0] == REACH_BASELINE for k in points)


def divisor(points, impl, b):
    """The baseline that impl's speedups in the figure of BFS baseline b
    divide by: b for a distance impl; reach-seq for a reachability impl in
    the seq figure and None (left out) in the seq-prefetch figure, or b if
    the CSVs have no reach-seq row at all (the old behaviour)."""
    if reachability(impl) and has_reach_seq(points):
        return REACH_BASELINE if b == "seq" else None
    return b


def vs_label(points, impl, b):
    """What a series' label says about its baseline: nothing for a distance
    impl, else which baseline a reachability impl divides by."""
    if not reachability(impl) or sequential(impl):
        return ""
    if has_reach_seq(points):
        return ", vs reach-seq"
    return f", vs BFS {b} (no reach-seq run)"


def names(baselines, fn=False):
    """The baselines in a fixed order, joined with " / "; with fn, as the
    function names (bfs_seq, reach_seq)."""
    order = BASELINES + [REACH_BASELINE]
    out = sorted(baselines, key=lambda b: order.index(b) if b in order else 99)
    if fn:
        out = [{"seq": "bfs_seq", REACH_BASELINE: "reach_seq"}.get(b, b) for b in out]
    return " / ".join(out)


def note_left_out(figure, missing):
    """Prints which series a figure leaves out for want of a baseline of the
    same rev and slack: missing maps (impl, variant, baseline) to graphs."""
    for (impl, variant, d), gs in missing.items():
        print(
            f"note: {figure}: {series_label(impl, variant)} has no {d} baseline"
            f" of the same rev and slack on {', '.join(gs)}: left out there"
        )


class Point:
    """The chosen row of one setting."""

    def __init__(self, row, time, pool, total, skipped):
        self.row = row
        self.time = time
        self.pool = pool  # rows it is the minimum of
        self.total = total  # rows of this setting in the CSVs
        self.skipped = skipped  # noisy rows set aside
        self.other_cpus = number(row.get("other_cpus"))
        self.noisy = self.other_cpus is not None and self.other_cpus > NOISY

    def best_of(self):
        skipped = f" ({self.skipped} noisy skipped)" if self.skipped else ""
        return f"{self.pool}{skipped}"


def read_points(paths, stat, host, drop_noisy):
    rows_all = []
    for path in paths:
        with open(path, newline="") as f:
            rows_all += list(csv.DictReader(f))
    hosts = sorted({r["host"] for r in rows_all})
    if host is None:
        if len(hosts) > 1:
            sys.exit(f"plot_sweep.py: rows of hosts {hosts}: pick one with --host")
        host = hosts[0] if hosts else ""
    rows_all = [r for r in rows_all if r["host"] == host]
    # Different bench builds never mix: with more than one rev, the rev is part
    # of every variant, so a speedup only divides runs of the same build.
    revs = sorted({r.get("rev", "") for r in rows_all})
    if len(revs) > 1:
        print(f"note: rows of revs {revs}: each rev is its own setting")
    groups = defaultdict(list)
    for row in rows_all:
        variant = variant_of(row)
        if len(revs) > 1:
            variant += ("rev=" + row.get("rev", ""),)
        key = (host, row["impl"], variant, row["graph"], int(row["threads"]))
        groups[key].append(row)
    col = stat + "_s"
    points, dropped = {}, 0
    for key, rows in groups.items():
        clean = [r for r in rows if (number(r.get("other_cpus")) or 0) <= NOISY]
        if drop_noisy:
            dropped += len(rows) - len(clean)
            pool = clean
        else:
            pool = clean or rows
        if not pool:
            continue
        best = min(pool, key=lambda r: float(r[col]))
        skipped = len(rows) - len(pool)
        points[key[1:]] = Point(best, float(best[col]), len(pool), len(rows), skipped)
    return host, points, dropped


# ---- Naming and styling series ----------------------------------------------


def slot(impl):
    return SLOTS.get(impl, OTHER_SLOT)


def series_label(impl, variant):
    base = LABELS.get(impl, impl)
    return base + (f" [{', '.join(variant)}]" if variant else "")


def natural(text):
    """Sort key in which tau=64 comes before tau=512."""
    return [
        (0, int(x), "") if x.isdigit() else (1, 0, x) for x in re.split(r"(\d+)", text)
    ]


def series_order(series):
    def key(s):
        impl, variant = s
        k = IMPL_ORDER.index(impl) if impl in IMPL_ORDER else len(IMPL_ORDER)
        return (k, impl, len(variant) > 0, [natural(part) for part in variant])

    return sorted(series, key=key)


def variant_index(series):
    """Index of each series' variant among the variants of its impl."""
    out, per_impl = {}, defaultdict(list)
    for impl, variant in series_order(series):
        per_impl[impl].append(variant)
        out[(impl, variant)] = len(per_impl[impl]) - 1
    return out


def legend_on_top(fig, handles, labels, fontsize, title=None, ncol_max=3):
    """Legend rows (below an optional title) above the axes, centered, with as
    many columns (at most ncol_max) as fit the figure's width; returns the top
    of the area left for the axes."""
    # Column width: the longest label (about 0.55 em per character) plus
    # handle and spacing, in inches.
    col_w = (max(map(len, labels)) * 0.55 + 4.5) * fontsize / 72
    fit = int(fig.get_figwidth() * 0.96 // col_w)
    ncol = max(1, min(len(labels), ncol_max, fit))
    rows = math.ceil(len(labels) / ncol)
    h = fig.get_figheight()
    line = fontsize * 1.9 / 72  # inches per legend row
    title_h = fontsize * 2.2 / 72 if title else 0
    # A legend taller than 40% of the figure (few panels, many series) gets
    # room of its own: the figure grows by the legend's height.
    legend_h = 0.16 + title_h + rows * line
    if legend_h > 0.4 * h:
        h += legend_h
        fig.set_figheight(h)
    if title:
        fig.suptitle(title, y=1 - 0.08 / h, va="top", fontsize=fontsize * 1.2)
    fig.legend(
        handles,
        labels,
        loc="upper center",
        bbox_to_anchor=(0.5, 1 - (0.08 + title_h) / h),
        ncol=ncol,
        frameon=False,
        fontsize=fontsize,
        handlelength=2.6,
        columnspacing=1.4,
    )
    return 1 - (0.16 + title_h + rows * line) / h


def style_axes(ax):
    ax.grid(True, color=GRID, lw=0.6, zorder=0)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)


def set_log_y(ax, lo, hi, suffix=""):
    """Log y axis from lo to hi with plain 1-2-5 tick labels."""
    ax.set_yscale("log")
    vals = [m * 10.0**e for e in range(-5, 8) for m in (1, 2, 5)]
    ticks = [v for v in vals if lo / 1.5 <= v <= hi * 1.5]
    if len(ticks) > 7:  # wide range: powers of ten only
        ticks = [v for v in ticks if f"{v:g}".lstrip("0.").startswith("1")]
    ax.yaxis.set_major_locator(FixedLocator(ticks))
    ax.yaxis.set_minor_locator(NullLocator())
    ax.set_yticklabels([f"{v:g}{suffix}" for v in ticks])
    ax.set_ylim(lo / 1.4, hi * 1.4)


# ---- Table ------------------------------------------------------------------


def table_columns(points, impl, baselines):
    """The ratio columns of impl's table: (header, baseline, ratio) with
    ratio "speedup" (baseline time / time), "time" (time / baseline time) or
    "peer" (the peer impl's time / time at the same worker count)."""
    if impl == REACH_BASELINE:
        return [("reach-seq/seq", "seq", "time")]
    if reachability(impl) and has_reach_seq(points):
        return [("vs reach-seq", REACH_BASELINE, "speedup")]
    if reachability(impl):  # no reach-seq run: BFS baselines, marked
        return [(f"vs {b} (BFS)", b, "speedup") for b in baselines]
    cols = [(f"vs {b}", b, "speedup") for b in baselines]
    if impl in PEERS:
        cols.append((f"vs {PEERS[impl]}", PEERS[impl], "peer"))
    return cols


def print_table(host, points, graphs, stat, baselines, dropped):
    print(f"host {host}; time = {stat} of the timed runs (s); best of n: the")
    print(f"fastest of n processes; NOISY: other_cpus > {NOISY:g}; speedups divide")
    print("by the baseline of the same rev and slack; '*': that baseline is NOISY;")
    if has_reach_seq(points):
        print("reachability impls divide by reach-seq, distance impls by seq and")
        print("seq-prefetch; reach-seq/seq: reach-seq time / seq time")
    else:
        print("no reach-seq rows: reachability impls divide by the BFS baselines")
        print("(the '(BFS)' columns), which favours them")
    for impl, other in PEERS.items():
        if any(k[0] == impl for k in points):
            print(f"vs {other} ({impl}): {other} time / {impl} time at the same")
            print("workers, graph, depth, rev and slack; '*': either is NOISY")
    if dropped:
        print(f"--drop-noisy: dropped {dropped} rows")
    for impl, variant in series_order({(i, v) for i, v, _, _ in points}):
        cols = table_columns(points, impl, baselines)
        print(f"\n{series_label(impl, variant)}")
        print(
            f"  {'graph':<20} {'workers':>7} {'time':>10} {'best of':>22}"
            f" {'other_cpus':>10}  "
            + "  ".join(f"{h:>{max(16, len(h))}}" for h, _, _ in cols)
        )
        mine = sorted(
            (graphs.index(k[2]), k[3], p)
            for k, p in points.items()
            if k[:2] == (impl, variant)
        )
        for gi, t, p in mine:
            g = graphs[gi]
            sp = []
            for h, b, ratio in cols:
                w = max(16, len(h))  # column width
                if ratio == "peer":
                    base = peer(points, impl, variant, g, t)
                else:
                    base = baseline(points, b, variant, g)
                if base is None:
                    sp.append(f"{'-':>{w}}")
                elif ratio == "time":
                    mark = "*" if base.noisy or p.noisy else " "
                    sp.append(f"{p.time / base.time:{w - 1}.3f}{mark}")
                elif ratio == "peer":
                    mark = "*" if base.noisy or p.noisy else " "
                    sp.append(f"{base.time / p.time:{w - 2}.2f}x{mark}")
                else:
                    mark = "*" if base.noisy else " "
                    sp.append(f"{base.time / p.time:{w - 2}.2f}x{mark}")
            oc = f"{p.other_cpus:.2f}" if p.other_cpus is not None else "-"
            print(
                f"  {g:<20} {t:>7} {p.time:10.4f} {p.best_of():>22} {oc:>10}  "
                + "  ".join(sp)
                + ("  NOISY" if p.noisy else "")
            )


# ---- Figures ----------------------------------------------------------------


def speedup_panels(points, graphs, b, out):
    parallel = series_order(
        {
            (i, v)
            for i, v, _, _ in points
            if not sequential(i) and divisor(points, i, b) is not None
        }
    )
    if not parallel:
        print(f"no parallel impls to divide by {b}: no speedup-vs-{b}.pdf")
        return
    vidx = variant_index(parallel)
    all_threads = sorted({t for i, v, _, t in points if (i, v) in parallel})
    ncols = min(3, len(graphs))
    nrows = math.ceil(len(graphs) / ncols)
    fig, axes = plt.subplots(
        nrows, ncols, figsize=(max(2.4 * ncols, 5.6), 2.1 * nrows + 0.3), squeeze=False
    )
    handles = {}
    any_noisy = False
    used = set()  # baselines that some series divides by
    noisy_bases = set()  # those of them that are NOISY in some panel
    missing = defaultdict(list)  # series left out of a panel: no baseline
    for ax, g in zip(axes.flat, graphs):
        ax.axhline(1, color=TEXT, lw=1, zorder=2)
        ys = [1.0]
        # Each series is divided by the baseline of its own output (seq or
        # reach-seq), rev and slack.
        bases = {}
        for impl, variant in parallel:
            d = divisor(points, impl, b)
            base = baseline(points, d, variant, g)
            if base is not None:
                bases[(d, seq_part(variant))] = base
        if not bases:
            ax.text(0.5, 0.5, f"no {b} run", transform=ax.transAxes, ha="center")
        used |= {d for d, _ in bases}
        noisy_here = {d for (d, _), base in bases.items() if base.noisy}
        noisy_bases |= noisy_here
        if noisy_here:
            ax.set_title(
                f"{g} (noisy {names(noisy_here).replace(' / ', '*, ')}*)",
                fontsize=8,
                color=TEXT,
            )
        else:
            ax.set_title(g, fontsize=8, color=TEXT)
        for (d, part), base in bases.items():
            pf = points.get(("seq-prefetch", part, g, 1))
            if b != "seq" or d != "seq" or pf is None:
                continue
            sp = base.time / pf.time
            ys.append(sp)
            color, _ = slot("seq-prefetch")
            line = ax.axhline(sp, color=color, lw=1.5, ls=(0, (1, 1.5)), zorder=2)
            handles.setdefault(series_label("seq-prefetch", part), line)
        for impl, variant in parallel:
            base = bases.get((divisor(points, impl, b), seq_part(variant)))
            pts = sorted(
                (k[3], p) for k, p in points.items() if k[:3] == (impl, variant, g)
            )
            if pts and base is None:
                missing[(impl, variant, divisor(points, impl, b))].append(g)
            if base is None or not pts:
                continue
            xs = [t for t, _ in pts]
            sp = [base.time / p.time for _, p in pts]
            ys += sp
            color, marker = slot(impl)
            ls = LINESTYLES[vidx[(impl, variant)] % len(LINESTYLES)]
            ax.plot(xs, sp, color=color, lw=2, ls=ls, zorder=3)
            for (_, p), x, y in zip(pts, xs, sp):
                any_noisy |= p.noisy
                ax.plot(
                    x,
                    y,
                    marker=marker,
                    ms=4.5,
                    color=color,
                    markerfacecolor="white" if p.noisy else color,
                    markeredgecolor=color if p.noisy else "white",
                    markeredgewidth=1 if p.noisy else 0.8,
                    zorder=4,
                )
            handles.setdefault(
                series_label(impl, variant) + vs_label(points, impl, b),
                Line2D(
                    [],
                    [],
                    color=color,
                    lw=2,
                    ls=ls,
                    marker=marker,
                    ms=4.5,
                    markeredgecolor="white",
                ),
            )
        ax.set_xscale("log", base=2)
        ax.xaxis.set_major_locator(FixedLocator(all_threads))
        ax.xaxis.set_minor_locator(NullLocator())
        # Label powers of two only (48 next to 64 would collide).
        ax.set_xticklabels(
            [str(t) if t & (t - 1) == 0 else "" for t in all_threads], fontsize=6
        )
        set_log_y(ax, min(ys), max(ys))
        style_axes(ax)
    for ax in axes.flat[len(graphs) :]:
        ax.set_visible(False)
    for k, ax in enumerate(axes.flat[: len(graphs)]):
        if k + ncols >= len(graphs):  # nothing below it
            ax.set_xlabel("workers (PARLAY_NUM_THREADS)")
    for ax in axes[:, 0]:
        ax.set_ylabel(f"speedup over {names(used or {b})}")
    if any_noisy:
        handles[f"hollow marker: other_cpus > {NOISY:g}"] = Line2D(
            [], [], ls="", marker="o", ms=4.5, color=TEXT_2, markerfacecolor="white"
        )
    for d in names(noisy_bases).split(" / ") if noisy_bases else []:
        handles[f"{d}*: baseline run with other_cpus > {NOISY:g}"] = Line2D(
            [], [], ls=""
        )
    top = legend_on_top(fig, list(handles.values()), list(handles.keys()), 7)
    fig.tight_layout(rect=(0, 0, 1, top))
    path = os.path.join(out, f"speedup-vs-{b}.pdf")
    note_left_out(f"speedup-vs-{b}.pdf", missing)
    fig.savefig(path)
    plt.close(fig)
    print(f"wrote {path}")


def speedup_bars(host, points, graphs, stat, out, workers):
    parallel = series_order({(i, v) for i, v, _, _ in points if not sequential(i)})
    tmax = workers or max(t for i, v, _, t in points if (i, v) in parallel)

    def base_of(impl, variant, g):
        return baseline(points, divisor(points, impl, "seq"), variant, g)

    def has(impl, variant, g, t):
        return (impl, variant, g, t) in points and base_of(impl, variant, g)

    missing = defaultdict(list)  # bars left out: no baseline
    for impl, variant in parallel:
        for g in graphs:
            if (impl, variant, g, tmax) in points and not base_of(impl, variant, g):
                missing[(impl, variant, divisor(points, impl, "seq"))].append(g)
    note_left_out(f"bar chart at {tmax} workers", missing)
    graphs = [g for g in graphs if any(has(*s, g, tmax) for s in parallel)]
    bars = [s for s in parallel if any(has(*s, g, tmax) for g in graphs)]
    for part in dict.fromkeys(seq_part(v) for _, v in bars):
        if any(has("seq-prefetch", part, g, 1) for g in graphs):
            bars.append(("seq-prefetch", part))
    if not graphs or not bars:
        print(f"no runs at {tmax} workers with a seq baseline: no bar chart")
        return
    vidx = variant_index(bars)
    nb = len(bars)
    width = 0.84 / nb
    vertical = nb > 3  # value labels turned, so that neighbours never overlap
    fig, ax = plt.subplots(figsize=(10, 5.8))
    handles = {}
    values = []
    noisy = False
    used = set()  # baselines that some bar divides by
    noisy_bases = set()  # those of them that are NOISY for some bar
    for k, (impl, variant) in enumerate(bars):
        color, _ = slot(impl)
        hatch = HATCHES[vidx[(impl, variant)] % len(HATCHES)]
        t = 1 if impl == "seq-prefetch" else tmax
        for j, g in enumerate(graphs):
            p = points.get((impl, variant, g, t))
            base = base_of(impl, variant, g)
            if p is None or base is None:
                continue
            flag = p.noisy or base.noisy
            noisy |= flag
            d = divisor(points, impl, "seq")
            used.add(d)
            if base.noisy:
                noisy_bases.add(d)
            sp = base.time / p.time
            values.append(sp)
            x = j + (k - (nb - 1) / 2) * width
            ax.bar(
                x,
                sp - 1,
                bottom=1,
                width=width * 0.9,
                color=color,
                hatch=hatch,
                edgecolor="white",
                linewidth=0.8,
                zorder=3,
            )
            up = sp >= 1
            ax.annotate(
                (f"{sp:.1f}x" if sp < 10 else f"{sp:.0f}x") + ("*" if flag else ""),
                (x, sp),
                xytext=(0, 3 if up else -3),
                textcoords="offset points",
                ha="center",
                va="bottom" if up else "top",
                rotation=90 if vertical else 0,
                fontsize=9 if vertical else 11,
                color=TEXT,
            )
        handles[series_label(impl, variant) + vs_label(points, impl, "seq")] = Patch(
            facecolor=color, hatch=hatch, edgecolor="white"
        )
    hi = max(values + [1.0]) * (1.4 if vertical else 1)
    lo = min(values + [1.0]) / (1.4 if vertical else 1)
    set_log_y(ax, lo, hi, "x")
    ax.axhline(1, color=TEXT, lw=1.2, zorder=4)
    ax.set_xticks(range(len(graphs)))
    ax.set_xticklabels([SHORT.get(g, g) for g in graphs], fontsize=13)
    ax.tick_params(axis="x", length=0)
    ax.tick_params(axis="y", labelsize=12)
    ax.set_ylabel(f"speedup over {names(used, fn=True)} (1 worker)", fontsize=13)
    ax.grid(True, axis="y", color=GRID, lw=0.8, zorder=0)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    if noisy:
        which = (
            f" (noisy {names(noisy_bases).replace(' / ', '*, ')}*)"
            if noisy_bases
            else ""
        )
        ax.text(
            1.0,
            -0.13,
            f"* other_cpus > {NOISY:g} (machine not quiet) in this run or its"
            f" {names(used)} baseline{which}",
            transform=ax.transAxes,
            ha="right",
            va="top",
            fontsize=10,
            color=TEXT_2,
        )
    kinds = {"seq": "BFS", REACH_BASELINE: "reachability"}
    what = "sequential " + " / ".join(
        dict.fromkeys(kinds.get(d, d) for d in names(used).split(" / "))
    )
    title = f"{tmax} workers vs {what} ({host}, {stat} time)"
    top = legend_on_top(
        fig, list(handles.values()), list(handles.keys()), 12, title=title
    )
    fig.tight_layout(rect=(0, 0, 1, top))
    name = "speedup-at-max-workers" if workers is None else f"speedup-at-{tmax}-workers"
    path = os.path.join(out, name + ".pdf")
    fig.savefig(path)
    plt.close(fig)
    print(f"wrote {path}")


def edges_per_m(p):
    e, m = number(p.row.get("edges_examined")), number(p.row.get("m"))
    return e / m if e is not None and m else None


UNCAPPED = 2**30  # a depth at least this large means no cap


def param_study(points, graphs, impl, param, workers, out):
    mine = [(k, p) for k, p in points.items() if k[0] == impl]
    if not mine:
        sys.exit(f"plot_sweep.py: no rows of impl {impl}")
    workers = workers or [max(k[3] for k, _ in mine)]

    def split(variant):  # (value of param, the rest of the variant)
        val, rest = None, []
        for part in variant:
            if part.startswith(param + "="):
                val = int(part.split("=", 1)[1])
            else:
                rest.append(part)
        return val, tuple(rest)

    # (graph, (rest of the variant, workers)) -> [(value, point)]
    lines = defaultdict(list)
    for (_, v, g, t), p in mine:
        val, rest = split(v)
        if t in workers and val is not None:
            lines[(g, (rest, t))].append((val, p))
    # A group with one value is another study's point (e.g. the depth study's
    # rows in the tau study): no line to draw.
    lines = {k: v for k, v in lines.items() if len(v) > 1}
    if not lines:
        sys.exit(f"plot_sweep.py: no {impl} rows varying {param} at {workers} workers")
    series = sorted({s for _, s in lines}, key=lambda s: (s[1], s[0]))
    graphs = [g for g in graphs if any(gg == g for gg, _ in lines)]
    values = sorted({x for v in lines.values() for x, _ in v})
    finite = [x for x in values if x < UNCAPPED]
    # Uncapped depth sits one doubling past the largest finite value.
    pos = {x: (x if x < UNCAPPED else 2 * max(finite or [1])) for x in values}
    tick_labels = [str(x) if x < UNCAPPED else "uncapped" for x in values]
    color, marker = slot(impl)
    metrics = [
        ("time (s)", lambda p: p.time, True),
        ("rounds", lambda p: number(p.row.get("rounds")), True),
        ("edges_examined / m", edges_per_m, False),
    ]
    fig, axes = plt.subplots(
        3, len(graphs), figsize=(2.3 * len(graphs) + 0.4, 6.6), squeeze=False
    )
    handles = {}
    print(f"{impl} by {param} at {workers} workers: time, rounds, edges_examined / m")
    for c, g in enumerate(graphs):
        axes[0, c].set_title(g, fontsize=8, color=TEXT)
        for rest, t in series:
            for x, p in sorted(lines.get((g, (rest, t)), [])):
                e = edges_per_m(p)
                label = ", ".join(rest + (f"{param}={tick_labels[values.index(x)]}",))
                print(
                    f"  {g:<20} {t:>2} workers  {label:<28}"
                    f" {p.time:9.4f}s  best of {p.best_of()}"
                    f"  rounds {p.row.get('rounds') or '-':>7}"
                    f"  edges/m {f'{e:.3f}' if e is not None else '-':>7}"
                    + ("  NOISY" if p.noisy else "")
                )
        for r, (name, get, log) in enumerate(metrics):
            ax = axes[r, c]
            ys = []
            for k, (rest, t) in enumerate(series):
                xy = [
                    (pos[x], get(p))
                    for x, p in sorted(lines.get((g, (rest, t)), []))
                    if get(p) is not None
                ]
                if not xy:
                    continue
                xs, vals = zip(*xy)
                ys += vals
                ls = LINESTYLES[k % len(LINESTYLES)]
                noisy = [p.noisy for x, p in sorted(lines[(g, (rest, t))])]
                ax.plot(xs, vals, color=color, ls=ls, lw=2, zorder=3)
                for x, y, n in zip(xs, vals, noisy):
                    ax.plot(
                        x,
                        y,
                        marker=marker,
                        ms=5,
                        color=color,
                        markerfacecolor="white" if n else color,
                        markeredgecolor=color if n else "white",
                        zorder=4,
                    )
                handles.setdefault(
                    series_label(impl, rest) + f", {t} worker{'s' if t > 1 else ''}",
                    Line2D([], [], color=color, ls=ls, lw=2, marker=marker, ms=5),
                )
            d = divisor(points, impl, "seq")
            seq_base = [baseline(points, d, rest, g) for rest, _ in series]
            seq_base = next((x for x in seq_base if x is not None), None)
            if r == 0 and seq_base is not None:
                ys.append(seq_base.time)
                line = ax.axhline(seq_base.time, color=TEXT_2, lw=1, ls="--", zorder=2)
                fn = "reach_seq" if d == REACH_BASELINE else "bfs_seq"
                handles.setdefault(f"{fn}, 1 worker", line)
            ax.set_xscale("log", base=2)
            ax.xaxis.set_major_locator(FixedLocator([pos[x] for x in values]))
            ax.xaxis.set_minor_locator(NullLocator())
            # Every other label when crowded.
            step = 2 if len(values) > 6 else 1
            ax.set_xticklabels(
                [
                    lab if i % step == 0 or i == len(values) - 1 else ""
                    for i, lab in enumerate(tick_labels)
                ],
                rotation=45 if len(values) > 6 else 0,
            )
            if ys and log:
                set_log_y(ax, min(ys), max(ys))
            elif ys:
                ax.set_ylim(0, max(ys) * 1.15)
            ax.tick_params(labelsize=6)
            style_axes(ax)
            if c == 0:
                ax.set_ylabel(name, fontsize=8)
            if r == 2:
                ax.set_xlabel(param, fontsize=8)
    top = legend_on_top(fig, list(handles.values()), list(handles.keys()), 7)
    fig.tight_layout(rect=(0, 0, 1, top))
    path = os.path.join(out, f"{param}-study-{impl}.pdf")
    fig.savefig(path)
    plt.close(fig)
    print(f"wrote {path}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("csv", nargs="+")
    ap.add_argument("--stat", choices=["minimum", "average"], default="minimum")
    ap.add_argument("--out")
    ap.add_argument("--host", help="host whose rows to use (needed with several)")
    ap.add_argument(
        "--drop-noisy",
        action="store_true",
        help=f"drop rows with other_cpus > {NOISY:g} instead of preferring clean ones",
    )
    ap.add_argument(
        "--bar-workers",
        type=int,
        help="worker count of the bar chart (default: the largest in the CSVs)",
    )
    ap.add_argument("--tau-study", metavar="IMPL", help="plot the tau/depth study")
    ap.add_argument("--param", choices=["tau", "depth"], default="tau")
    ap.add_argument(
        "--workers",
        type=lambda v: [int(x) for x in v.split(",")],
        help="worker counts of the tau study, e.g. 1,64 (default: the largest)",
    )
    args = ap.parse_args()
    out = args.out or os.path.dirname(os.path.abspath(args.csv[0]))
    os.makedirs(out, exist_ok=True)
    host, points, dropped = read_points(args.csv, args.stat, args.host, args.drop_noisy)
    graphs = list(dict.fromkeys(g for _, _, g, _ in points))
    baselines = [b for b in BASELINES if any(k[0] == b for k in points)]
    plt.rcParams.update(
        {
            "font.size": 8,
            "axes.edgecolor": TEXT_2,
            "axes.labelcolor": TEXT,
            "xtick.color": TEXT_2,
            "ytick.color": TEXT_2,
            "text.color": TEXT,
            "hatch.color": "white",
            "pdf.fonttype": 42,
        }
    )
    if args.tau_study:
        param_study(points, graphs, args.tau_study, args.param, args.workers, out)
        return 0
    print_table(host, points, graphs, args.stat, baselines, dropped)
    if not any(not sequential(i) for i, _, _, _ in points):
        print("\nno parallel impls in the CSVs: no plots")
        return 0
    print()
    # The seq figure also holds the reachability impls divided by reach-seq.
    figures = baselines
    if has_reach_seq(points) and "seq" not in figures:
        figures = ["seq"] + figures
    for b in figures:
        speedup_panels(points, graphs, b, out)
    if "seq" in figures:
        speedup_bars(host, points, graphs, args.stat, out, args.bar_workers)
    return 0


if __name__ == "__main__":
    sys.exit(main())
