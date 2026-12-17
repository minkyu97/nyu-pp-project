#!/usr/bin/env python3
"""Tau and depth study, normalized as in the report: each point's time over
the mean time of the default point's processes.

Usage: scripts/study_norm.py [--workers 64] CSV...

Reads run_sweep.sh CSVs of a study (bfs-vgc by tau at depth 32, bfs-vgc by
depth at tau 512, reach-vgc by tau; see results/README.md). A process's time
is the minimum of its timed runs. For each impl, graph and parameter, the
default point (tau 512, depth 32) usually has several processes (bfs-vgc's
default belongs to both its tau and its depth pass); every other point is one
process, or the mean over its processes if there are more. Prints per graph
the time / default ratio for every parameter value (the default's time is
the MEAN over its processes, as in the report), the best value, and, if the
CSVs have frontier rows at the same worker count, frontier's time over the
bfs-vgc default and over the best bfs-vgc point (above 1: bfs-vgc wins); in
that comparison every side is the BEST (minimum) over its processes.
Points from a process with other_cpus > 2 are marked *.
"""

import argparse
import csv
import re
import statistics as st
from pathlib import Path

DEFAULT_TAU = 512
DEFAULT_DEPTH = 32
UNCAPPED = 2**30


def number(text):
    return int(text) if text not in ("", None) else None


def read(paths):
    rows = []
    for p in paths:
        with Path(p).open() as f:
            rows += list(csv.DictReader(f))
    return rows


def arg(row, name, default):
    m = re.search(rf"--{name} (\d+)", row.get("bench_args") or "")
    return int(m.group(1)) if m else default


def label(param, value):
    return "uncapped" if param == "depth" and value >= UNCAPPED else str(value)


def series(rows, impl, param, graph, workers):
    """{value: [rows]} of one study: bfs-vgc by tau keeps depth 32, by depth
    keeps tau 512; reach-vgc has only tau."""
    out = {}
    for r in rows:
        if r["impl"] != impl or r["graph"] != graph or int(r["threads"]) != workers:
            continue
        tau = number(r.get("tau")) or arg(r, "tau", DEFAULT_TAU)
        depth = number(r.get("depth")) or arg(r, "depth", DEFAULT_DEPTH)
        if impl == "bfs-vgc" and param == "tau" and depth != DEFAULT_DEPTH:
            continue
        if impl == "bfs-vgc" and param == "depth" and tau != DEFAULT_TAU:
            continue
        out.setdefault(tau if param == "tau" else depth, []).append(r)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--workers", type=int, default=64)
    ap.add_argument("csv", nargs="+")
    args = ap.parse_args()
    rows = read(args.csv)
    graphs = list(
        dict.fromkeys(r["graph"] for r in rows if r["impl"] in ("bfs-vgc", "reach-vgc"))
    )
    w = args.workers
    print(
        f"time / mean of the default's processes (tau {DEFAULT_TAU}, depth {DEFAULT_DEPTH}), {w} workers;"
    )
    print("'*': a process with other_cpus > 2; n: processes of the default")
    for impl, param in (("bfs-vgc", "tau"), ("bfs-vgc", "depth"), ("reach-vgc", "tau")):
        default = DEFAULT_TAU if param == "tau" else DEFAULT_DEPTH
        print(
            f"\n{impl} by {param}"
            + (
                f" (depth {DEFAULT_DEPTH})"
                if impl == "bfs-vgc" and param == "tau"
                else ""
            )
            + (f" (tau {DEFAULT_TAU})" if param == "depth" else "")
        )
        for g in graphs:
            s = series(rows, impl, param, g, w)
            if default not in s:
                continue
            base = st.mean(float(r["minimum_s"]) for r in s[default])
            cells, ratios = [], {}
            for v in sorted(s):
                t = st.mean(float(r["minimum_s"]) for r in s[v])
                noisy = any(float(r["other_cpus"]) > 2 for r in s[v])
                ratios[v] = t / base
                cells.append(f"{label(param, v)}:{t / base:.2f}{'*' if noisy else ''}")
            best = min(ratios, key=ratios.get)
            print(
                f"  {g:18s} default {base:.4f}s (n={len(s[default])})  best {param} {label(param, best)}"
                f" at {ratios[best]:.2f} of the default"
            )
            print("    " + "  ".join(cells))
    fr = [r for r in rows if r["impl"] == "frontier" and int(r["threads"]) == w]
    if fr:
        print(
            f"\nfrontier vs bfs-vgc at {w} workers (time ratio frontier / bfs-vgc; above 1: bfs-vgc faster;"
            " each side the best (minimum) over its processes, not the mean used above)"
        )
        for g in graphs:
            ft = [float(r["minimum_s"]) for r in fr if r["graph"] == g]
            if not ft:
                continue
            pts = {}
            for param in ("tau", "depth"):
                for v, rs in series(rows, "bfs-vgc", param, g, w).items():
                    pts[(param, v)] = min(float(r["minimum_s"]) for r in rs)
            dflt = pts.get(("tau", DEFAULT_TAU))
            n_dflt = len(series(rows, "bfs-vgc", "tau", g, w).get(DEFAULT_TAU, []))
            bk = min(pts, key=pts.get)
            print(
                f"  {g:18s} frontier best of {len(ft)} {min(ft):.4f}s;"
                f" bfs-vgc default (best of {n_dflt}) {dflt:.4f}s -> {min(ft) / dflt:.2f};"
                f" best bfs-vgc {bk[0]} {label(bk[0], bk[1])} {pts[bk]:.4f}s -> {min(ft) / pts[bk]:.2f}"
            )


if __name__ == "__main__":
    main()
