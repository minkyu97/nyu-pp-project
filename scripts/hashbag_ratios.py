# /// script
# requires-python = ">=3.9"
# ///
"""Hash-bag over existing time ratios from hashbag_sweep.sh CSVs.

Usage: uv run scripts/hashbag_ratios.py [--workers 1,16,48,64] <sweep.csv>...

For each pair (reach-vgc-hashbag / reach-vgc, bfs-vgc-hashbag / bfs-vgc),
graph and worker count, the ratio of the two settings' times: below 1 means
the hash bag is faster. A setting is reduced to one row as plot_sweep.py
does: the fastest process (minimum of its timed runs) among those with
other_cpus <= 2 if there are any, else among all. Each ratio shows the
other_cpus of the two rows it divides. A ratio is marked
  N  if either row is NOISY (other_cpus > 2), and
  !  if their other_cpus differ by more than 4 CPUs, i.e. the two sides ran
     under clearly different load, so the ratio says more about the load
     than about the container.
The CSVs must come from one host (one experiment per machine); the script
refuses several hosts. It also lists every hash-bag row that spilled.
"""

import argparse
import csv
import math
import sys

PAIRS = [("reach-vgc", "reach-vgc-hashbag"), ("bfs-vgc", "bfs-vgc-hashbag")]
GRAPHS = [
    "roadNet-CA_sym",
    "soc-LiveJournal1",
    "africa_sym",
    "north-america_sym",
    "grid_1000_100000",
]
NOISY = 2.0
LOAD_GAP = 4.0


def stat(row, key):
    for kv in row["impl_stats"].split(";"):
        k, _, v = kv.partition("=")
        if k == key:
            return int(v)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--workers", default="1,16,48,64")
    ap.add_argument("csvs", nargs="+")
    args = ap.parse_args()
    workers = [int(w) for w in args.workers.split(",")]

    rows = []
    for path in args.csvs:
        with open(path, newline="") as f:
            rows += list(csv.DictReader(f))
    hosts = {r["host"] for r in rows}
    if len(hosts) != 1:
        sys.exit(f"hashbag_ratios.py: rows of several hosts: {sorted(hosts)}")

    settings = {}
    for r in rows:
        settings.setdefault((r["impl"], r["graph"], int(r["threads"])), []).append(r)

    def pick(key):
        rs = settings.get(key)
        if not rs:
            return None
        clean = [r for r in rs if float(r["other_cpus"]) <= NOISY]
        return min(clean or rs, key=lambda r: float(r["minimum_s"]))

    print(
        f"host {hosts.pop()}; ratio = hash-bag time / existing time (< 1: hash bag faster)"
    )
    print(f"N: a row is NOISY (other_cpus > {NOISY:g}); !: the two rows' other_cpus")
    print(
        f"differ by more than {LOAD_GAP:g} CPUs; (a/b): other_cpus of existing/hash bag"
    )
    for base, bag in PAIRS:
        print(f"\n{bag} / {base}")
        print(f"  {'graph':<18}" + "".join(f"{str(w) + 'w':>22}" for w in workers))
        logs = []
        for g in GRAPHS:
            cells = []
            for w in workers:
                a, b = pick((base, g, w)), pick((bag, g, w))
                if a is None or b is None:
                    cells.append(f"{'-':>22}")
                    continue
                oa, ob = float(a["other_cpus"]), float(b["other_cpus"])
                ratio = float(b["minimum_s"]) / float(a["minimum_s"])
                mark = ("N" if max(oa, ob) > NOISY else " ") + (
                    "!" if abs(oa - ob) > LOAD_GAP else " "
                )
                if abs(oa - ob) <= LOAD_GAP:
                    logs.append(math.log(ratio))
                cells.append(f"{ratio:>6.2f}{mark} ({oa:4.1f}/{ob:4.1f})")
            print(f"  {g:<18}" + "".join(f"{c:>22}" for c in cells))
        if logs:
            gm = math.exp(sum(logs) / len(logs))
            faster = sum(x < 0 for x in logs)
            print(
                f"  over the {len(logs)} ratios without '!': geometric mean {gm:.2f}, "
                f"hash bag faster in {faster}"
            )

    spilled = [
        (r["impl"], r["graph"], r["threads"], stat(r, "spilled"))
        for r in rows
        if "hashbag" in r["impl"] and (stat(r, "spilled") or 0) > 0
    ]
    print()
    if spilled:
        print("hash-bag rows that spilled:")
        for impl, graph, threads, k in spilled:
            print(f"  {impl} {graph} {threads} workers: spilled {k}")
    else:
        n = sum("hashbag" in r["impl"] for r in rows)
        print(f"no hash-bag row spilled ({n} rows, spilled=0 in each)")


if __name__ == "__main__":
    main()
