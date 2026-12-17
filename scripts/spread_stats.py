#!/usr/bin/env python3
"""Spread of bench times over separate processes, and its correlation with
other users' load and NUMA placement.

Usage: scripts/spread_stats.py [--numa SAMPLES] CSV...

For each setting (impl, graph, workers) in the run_sweep.sh CSVs: the number of
clean processes (other_cpus <= 2), min / median / max of the per-process time
(minimum of its timed runs) over all processes and over the clean ones, and the
speedup over bfs_seq using the best value (clean rows first, else the best noisy
one, marked *; also marked when the bfs_seq baseline is noisy).

--numa reads the lines a sampler wrote for each bench process with >= 48
workers during its warmup (see results/README.md): the CPU of the main thread
when first seen, the CPU of every thread, and the per-node memory (numastat -p).
Each sample is joined to its CSV row by impl, graph, workers and start time, and
the script prints per process its time relative to the setting's median, its
other_cpus and memory placement, then Spearman correlations of that relative
time with other_cpus and with the largest node's share of memory.
"""

import argparse
import csv
import re
import statistics as st
from datetime import datetime
from pathlib import Path

# CPU -> NUMA node on the crunchy hosts (lscpu -p=cpu,node; identical on all).
NODE_CPUS = {
    0: range(8),
    1: range(8, 16),
    6: range(16, 24),
    7: range(24, 32),
    2: range(32, 40),
    3: range(40, 48),
    4: range(48, 56),
    5: range(56, 64),
}
NODE = {cpu: node for node, cpus in NODE_CPUS.items() for cpu in cpus}
IMPLS = ["seq", "seq-prefetch", "frontier", "reach-vgc", "bfs-vgc"]
SAMPLE = re.compile(
    r"(\S+) pid=(\d+) threads=(\d+) cpu0=(\d+) cmd=\[(.*?)\] "
    r"taskcpus=\[(.*?)\] node_mb=\[(.*?)\]"
)


def timestamp(text):
    return datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ").timestamp()


def clean(row):
    return float(row["other_cpus"]) <= 2


def read_samples(path):
    samples, seen = [], set()
    with Path(path).open() as f:
        for line in f:
            m = SAMPLE.match(line)
            if not m:
                continue
            t0, pid, workers, cpu0, cmd, task_cpus, node_mb = m.groups()
            mb = [float(x) for x in node_mb.split()][:8]
            # Overlapping samplers: keep the first sample; skip a sample whose
            # process ended before numastat read it.
            if pid in seen or len(mb) < 8 or sum(mb) == 0:
                continue
            seen.add(pid)
            samples.append(
                {
                    "t": timestamp(t0),
                    "workers": int(workers),
                    "node0": NODE[int(cpu0)],
                    "graph": re.search(r"/([^/ ]+)\.bin", cmd).group(1),
                    "impl": re.search(r"--impl (\S+)", cmd).group(1),
                    "share": max(mb) / sum(mb),
                    "top_node": mb.index(max(mb)),
                    "total_mb": sum(mb),
                    "per_node": [
                        [NODE[int(c)] for c in task_cpus.split()].count(n)
                        for n in range(8)
                    ],
                }
            )
    return samples


def rank(values):
    """Ranks 1..n; tied values share the average of the ranks they span."""
    order = sorted(range(len(values)), key=lambda i: values[i])
    ranks = [0.0] * len(values)
    start = 0
    while start < len(order):
        end = start
        while end + 1 < len(order) and values[order[end + 1]] == values[order[start]]:
            end += 1
        for k in range(start, end + 1):
            ranks[order[k]] = (start + end) / 2 + 1
        start = end + 1
    return ranks


def spearman(a, b):
    return st.correlation(rank(a), rank(b))


def setting_table(rows):
    graphs = list(dict.fromkeys(r["graph"] for r in rows))
    print(
        "setting                               clean | all processes: min     median  max     max/min other_cpus"
        " | clean: min  median  max     | best    vs bfs_seq"
    )
    base = {}
    for g in graphs:
        for impl in IMPLS:
            for t in sorted(
                {
                    int(r["threads"])
                    for r in rows
                    if r["impl"] == impl and r["graph"] == g
                }
            ):
                rs = [
                    r
                    for r in rows
                    if r["impl"] == impl and r["graph"] == g and int(r["threads"]) == t
                ]
                times = [float(r["minimum_s"]) for r in rs]
                clean_times = [float(r["minimum_s"]) for r in rs if clean(r)]
                oc = [float(r["other_cpus"]) for r in rs]
                best = min(clean_times or times)
                if impl == "seq":
                    base[g] = (best, not clean_times)
                if clean_times:
                    c = f"{min(clean_times):7.4f} {st.median(clean_times):7.4f} {max(clean_times):7.4f}"
                else:
                    c = "      -       -       -"
                speedup = ""
                if g in base:
                    mark = "*" if not clean_times or base[g][1] else ""
                    speedup = f"{base[g][0] / best:6.2f}x{mark}"
                print(
                    f"{impl:12s} {g:18s} {t:2d}  {len(clean_times)}/{len(rs)} | {min(times):7.4f} {st.median(times):7.4f}"
                    f" {max(times):7.4f}  {max(times) / min(times):5.2f}  {min(oc):.2f}-{max(oc):.2f}"
                    f" | {c} | {best:7.4f} {speedup}"
                )


def numa_join(rows, samples):
    joined = []
    for r in rows:
        if int(r["threads"]) < 48:
            continue
        t = timestamp(r["start"])
        cand = [
            s
            for s in samples
            if s["impl"] == r["impl"]
            and s["graph"] == r["graph"]
            and s["workers"] == int(r["threads"])
            and abs(s["t"] - t) <= 3
        ]
        if len(cand) == 1:
            joined.append((r, cand[0]))
    print(
        f"\nNUMA samples joined to {len(joined)} of {sum(int(r['threads']) >= 48 for r in rows)} processes"
        " with >= 48 workers. Per process: time / setting median, other_cpus, NUMA node of the main"
        " thread when first seen, largest node's share of memory, threads per node during warmup"
    )
    points = []
    keys = list(
        dict.fromkeys((r["impl"], r["graph"], int(r["threads"])) for r, _ in joined)
    )
    for impl, g, t in keys:
        js = [
            (r, s)
            for r, s in joined
            if (r["impl"], r["graph"], int(r["threads"])) == (impl, g, t)
        ]
        med = st.median(float(r["minimum_s"]) for r, _ in js)
        print(f"{impl} {g} {t}:")
        for r, s in sorted(js, key=lambda x: float(x[0]["minimum_s"])):
            rel = float(r["minimum_s"]) / med
            points.append((t, impl, rel, float(r["other_cpus"]), s["share"]))
            print(
                f"   {rel:5.2f}  other_cpus {float(r['other_cpus']):.2f}  main node {s['node0']}"
                f"  largest share {s['share']:4.2f} (node {s['top_node']})  {s['total_mb']:5.0f} MB"
                f"  threads/node {s['per_node']}"
            )
    print(
        "\nSpearman correlation of time / setting median with other_cpus and with the largest node's share:"
    )
    for label, sel in [
        ("48 and 64 workers", lambda p: True),
        ("64 workers", lambda p: p[0] == 64),
        ("48 workers", lambda p: p[0] == 48),
    ]:
        q = [p for p in points if sel(p)]
        if len(q) > 2:
            rel = [p[2] for p in q]
            print(
                f"  {label:18s} n={len(q):3d}  other_cpus {spearman(rel, [p[3] for p in q]):+.3f}"
                f"  memory share {spearman(rel, [p[4] for p in q]):+.3f}"
            )


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--numa", help="sampler output (one line per bench process)")
    ap.add_argument("csv", nargs="+")
    args = ap.parse_args()
    rows = []
    for p in args.csv:
        with Path(p).open() as f:
            rows += list(csv.DictReader(f))
    setting_table(rows)
    if args.numa:
        numa_join(rows, read_samples(args.numa))


if __name__ == "__main__":
    main()
