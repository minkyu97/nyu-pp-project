#!/usr/bin/env python3
"""Compare reach-vgc-store with reach-vgc from scripts/reach_store_sweep.sh CSVs.

Usage: reach_store_compare.py --out <dir> [--host <h>] [--ref <csv> ...] <csv> ...

Reads the CSVs of one host the way scripts/plot_sweep.py does (one setting =
impl, variant, graph, workers; its value is the fastest clean process, else
the fastest noisy one, marked NOISY / '*'), and writes into --out:
  compare.txt        per graph and worker count: reach-vgc and reach-vgc-store
                     times, store speedup over CAS (reach-vgc time /
                     reach-vgc-store time), both divided by reach-seq (1
                     worker, same host), and the duplicate work of
                     reach-vgc-store: duplicate expansions (expansions -
                     reached) as % of reached, and duplicate edge visits
                     (edges_examined - edges_traversed) as % of
                     edges_traversed, for the chosen process and the largest
                     over all its processes. With --ref (CSVs of another
                     host, e.g. the crunchy5 reach-baselines sweep), also the
                     ratio this host / ref host of the reach-seq and
                     reach-vgc times: an agreement check between builds and
                     hosts, never a speedup.
  store-vs-cas.pdf   one panel per graph: store speedup over CAS by workers.
  duplicates.pdf     one panel per graph: duplicate expansions (% of reached)
                     and duplicate edge visits (% of edges_traversed) by
                     workers, log scale; 0 (always the case at 1 worker) is
                     left out and noted in the panel.

Plotting and tables only; Python is not used for any implementation.
"""

import argparse
import os
import sys

import matplotlib.pyplot as plt
from matplotlib.lines import Line2D

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import plot_sweep as ps

CAS, STORE, SEQ = "reach-vgc", "reach-vgc-store", "reach-seq"


def expansions(row):
    for kv in (row.get("impl_stats") or "").split(";"):
        k, _, v = kv.partition("=")
        if k == "expansions" and v.isdigit():
            return int(v)
    sys.exit(f"reach_store_compare.py: a {STORE} row without expansions: {row}")


def dup_rates(row):
    """(duplicate expansions % of reached, duplicate edges % of traversed)."""
    reached, trav = int(row["reached"]), int(row["edges_traversed"])
    de = expansions(row) - reached
    dd = int(row["edges_examined"]) - trav
    return 100 * de / max(reached, 1), 100 * dd / max(trav, 1), de, dd


def all_rows(paths, host):
    rows = []
    for p in paths:
        with open(p, newline="") as f:
            rows += [r for r in ps.csv.DictReader(f) if r["host"] == host]
    return rows


def index(points):
    """(impl, graph, workers) -> Point; one variant per impl expected."""
    out, variants = {}, {}
    for (impl, variant, g, t), p in points.items():
        if variants.setdefault(impl, variant) != variant:
            sys.exit(f"reach_store_compare.py: {impl} has several variants")
        out[(impl, g, t)] = p
    return out


def mark(p):
    return "*" if p.noisy else " "


def fmt_ratio(x):
    return f"{x:5.2f}x"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("csv", nargs="+")
    ap.add_argument("--out", required=True)
    ap.add_argument("--host")
    ap.add_argument("--ref", nargs="*", default=[], help="CSVs of another host")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    host, points, _ = ps.read_points(args.csv, "minimum", args.host, False)
    pt = index(points)
    graphs = list(dict.fromkeys(g for (_, g, _) in pt))
    workers = sorted({t for (i, _, t) in pt if i == STORE})
    rows = all_rows(args.csv, host)

    lines = []
    say = lines.append
    say(f"host {host}; time = minimum of the timed runs (s) of the fastest")
    say("process of a setting (clean ones preferred); '*': NOISY (other_cpus > 2)")
    say("store/cas = reach-vgc time / reach-vgc-store time (> 1: store faster);")
    say("vs seq = reach-seq time (1 worker, this host) / impl time;")
    say("dup exp = (expansions - reached) / reached, dup edges = (edges_examined")
    say("- edges_traversed) / edges_traversed, in the last timed run of the chosen")
    say("store process; max = the largest over all store processes of the setting")
    say("")
    hdr = (
        f"  {'graph':18} {'workers':>7} {'reach-vgc':>10} {'store':>10} {'store/cas':>9}"
        f" {'cas vs seq':>10} {'store vs seq':>12} {'dup exp %':>10} {'max':>8}"
        f" {'dup edges %':>11} {'max':>8}"
    )
    speed, dups = {}, {}
    for g in graphs:
        if not any((STORE, g, t) in pt and (CAS, g, t) in pt for t in workers):
            continue
        say(g)
        say(hdr)
        seq = pt.get((SEQ, g, 1))
        for t in workers:
            c, s = pt.get((CAS, g, t)), pt.get((STORE, g, t))
            if not (c and s):
                continue
            ratio = c.time / s.time
            speed[(g, t)] = (ratio, c.noisy or s.noisy)
            de, dd, _, _ = dup_rates(s.row)
            procs = [
                r
                for r in rows
                if r["impl"] == STORE and r["graph"] == g and int(r["threads"]) == t
            ]
            mde = max(dup_rates(r)[0] for r in procs)
            mdd = max(dup_rates(r)[1] for r in procs)
            dups[(g, t)] = (de, dd)
            vs = (
                (fmt_ratio(seq.time / c.time), fmt_ratio(seq.time / s.time))
                if seq
                else ("-", "-")
            )
            say(
                f"  {g:18} {t:7d} {c.time:9.4f}{mark(c)} {s.time:9.4f}{mark(s)}"
                f" {ratio:8.3f}x {vs[0]:>10} {vs[1]:>12} {de:10.4f} {mde:8.4f}"
                f" {dd:11.4f} {mdd:8.4f}"
            )
        say("")

    if args.ref:
        rhost, rpoints, _ = ps.read_points(args.ref, "minimum", None, False)
        rpt = index(rpoints)
        say(f"Agreement with {rhost} (--ref): time on {host} / time on {rhost}")
        say("(different hosts and builds: a check, not a speedup)")
        say(f"  {'graph':18} {'workers':>7} {'reach-seq':>10} {'reach-vgc':>10}")
        for g in graphs:
            a, b = pt.get((SEQ, g, 1)), rpt.get((SEQ, g, 1))
            seq_r = (
                f"{a.time / b.time:9.3f}{'*' if a.noisy or b.noisy else ' '}"
                if a and b
                else "-"
            )
            for t in workers:
                a, b = pt.get((CAS, g, t)), rpt.get((CAS, g, t))
                if not (a and b):
                    continue
                m = "*" if a.noisy or b.noisy else " "
                say(
                    f"  {g:18} {t:7d} {seq_r if t == 1 else '':>10} {a.time / b.time:9.3f}{m}"
                )
        say("")

    text = "\n".join(lines).rstrip("\n") + "\n"
    with open(os.path.join(args.out, "compare.txt"), "w") as f:
        f.write(text)
    print(text, end="")

    plt.rcParams.update(
        {
            "font.size": 8,
            "axes.edgecolor": ps.TEXT_2,
            "axes.labelcolor": ps.TEXT,
            "xtick.color": ps.TEXT_2,
            "ytick.color": ps.TEXT_2,
            "text.color": ps.TEXT,
            "pdf.fonttype": 42,
        }
    )
    color, marker = ps.slot(STORE)
    n = len(graphs)

    # Store speedup over CAS.
    fig, axes = plt.subplots(1, n, figsize=(2.3 * n, 2.6), sharey=True, squeeze=False)
    ys = [r for r, _ in speed.values()]
    lo, hi = min(ys + [1.0]) / 1.05, max(ys + [1.0]) * 1.05
    for ax, g in zip(axes[0], graphs):
        ts = [t for t in workers if (g, t) in speed]
        ax.axhline(1, color=ps.TEXT_2, lw=0.8, ls="--")
        ax.plot(ts, [speed[(g, t)][0] for t in ts], color=color, lw=2)
        for t in ts:
            r, noisy = speed[(g, t)]
            ax.plot(
                [t],
                [r],
                ls="",
                marker=marker,
                ms=6,
                color=color,
                markerfacecolor="white" if noisy else color,
                markeredgecolor=color if noisy else "white",
            )
        ax.set_xscale("log", base=2)
        ax.set_xticks(ts, [str(t) for t in ts], fontsize=6)
        ax.set_ylim(lo, hi)
        ax.set_title(ps.SHORT.get(g, g), fontsize=8)
        ax.set_xlabel("workers")
        ps.style_axes(ax)
    axes[0][0].set_ylabel("reach-vgc time / reach-vgc-store time")
    fig.suptitle(
        f"{host}: speedup of reach-vgc-store (no CAS) over reach-vgc (CAS), tau 512"
        " (hollow: NOISY)",
        fontsize=9,
    )
    fig.tight_layout()
    fig.savefig(os.path.join(args.out, "store-vs-cas.pdf"))
    plt.close(fig)
    print(f"wrote {os.path.join(args.out, 'store-vs-cas.pdf')}")

    # Duplicate work.
    fig, axes = plt.subplots(1, n, figsize=(2.3 * n, 2.6), sharey=True, squeeze=False)
    vals = [v for d in dups.values() for v in d if v > 0]
    lo, hi = (min(vals) / 2, max(vals) * 2) if vals else (1e-4, 1)
    styles = [
        ("duplicate expansions, % of reached", "-", 0, marker),
        ("duplicate edge visits, % of edges_traversed", ":", 1, "o"),
    ]
    for ax, g in zip(axes[0], graphs):
        ts = [t for t in workers if (g, t) in dups]
        zero = []
        for _, ls, k, mk in styles:
            pts = [(t, dups[(g, t)][k]) for t in ts if dups[(g, t)][k] > 0]
            zero += [t for t in ts if dups[(g, t)][k] == 0 and t not in zero]
            if pts:
                ax.plot(*zip(*pts), color=color, ls=ls, lw=2, marker=mk, ms=5)
        ax.set_xscale("log", base=2)
        ax.set_yscale("log")
        ax.set_xticks(ts, [str(t) for t in ts], fontsize=6)
        ax.set_ylim(lo, hi)
        title = ps.SHORT.get(g, g)
        if zero:
            title += "\n(0 at " + ", ".join(map(str, sorted(zero))) + " workers)"
        ax.set_title(title, fontsize=8)
        ax.set_xlabel("workers")
        ps.style_axes(ax)
    axes[0][0].set_ylabel("% (log)")
    handles = [
        Line2D([], [], color=color, ls=ls, lw=2, marker=mk, ms=5)
        for _, ls, _, mk in styles
    ]
    fig.legend(
        handles,
        [s[0] for s in styles],
        loc="upper center",
        ncol=2,
        frameon=False,
        fontsize=7,
    )
    fig.suptitle(
        f"{host}: duplicate work of reach-vgc-store (chosen process), tau 512",
        fontsize=9,
        y=0.88,
    )
    fig.tight_layout(rect=(0, 0, 1, 0.84))
    fig.savefig(os.path.join(args.out, "duplicates.pdf"))
    plt.close(fig)
    print(f"wrote {os.path.join(args.out, 'duplicates.pdf')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
