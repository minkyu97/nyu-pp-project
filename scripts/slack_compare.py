#!/usr/bin/env python3
"""Compare 1 ns timer slack (bench default) with the OS default slack
(--os-timer-slack) from alternating pairs of run_sweep.sh passes.

Usage: scripts/slack_compare.py CSV...

The CSV names must contain -p<pair>- (e.g. cxx20-slack-os-p3-crunchy1.csv); a
row's slack comes from its timer_slack_ns column. For each setting (impl,
graph, workers): min and median of the per-process time for each slack, their
ratios (OS / 1 ns), the ratio within each pair, and the median other_cpus of
each side.
"""

import csv
import re
import statistics as st
import sys
from pathlib import Path


def main():
    rows = []
    for p in sys.argv[1:]:
        pair = int(re.search(r"-p(\d+)-", Path(p).name).group(1))
        with Path(p).open() as f:
            for r in csv.DictReader(f):
                r["pair"] = pair
                rows.append(r)
    print(
        "setting                         1 ns: min  median   OS: min  median   OS/1ns: min  median"
        "   per pair                          other_cpus 1ns | OS"
    )
    keys = list(dict.fromkeys((r["impl"], r["graph"], int(r["threads"])) for r in rows))
    for impl, g, t in keys:
        sel = [
            r
            for r in rows
            if (r["impl"], r["graph"], int(r["threads"])) == (impl, g, t)
        ]
        one = {r["pair"]: r for r in sel if r["timer_slack_ns"] == "1"}
        os_ = {r["pair"]: r for r in sel if r["timer_slack_ns"] != "1"}
        t1 = [float(r["minimum_s"]) for r in one.values()]
        t2 = [float(r["minimum_s"]) for r in os_.values()]
        pairs = [
            float(os_[p]["minimum_s"]) / float(one[p]["minimum_s"])
            for p in sorted(one)
            if p in os_
        ]
        o1 = st.median(float(r["other_cpus"]) for r in one.values())
        o2 = st.median(float(r["other_cpus"]) for r in os_.values())
        print(
            f"{impl:9s} {g:16s} {t:2d}w   {min(t1):7.4f} {st.median(t1):7.4f}   {min(t2):7.4f} {st.median(t2):7.4f}"
            f"   {min(t2) / min(t1):5.2f}  {st.median(t2) / st.median(t1):5.2f}"
            f"   {' '.join(f'{x:.2f}' for x in pairs):32s}  {o1:.1f} | {o2:.1f}"
        )
    slacks = sorted({r["timer_slack_ns"] for r in rows}, key=int)
    print(f"timer_slack_ns values: {', '.join(slacks)}; {len(rows)} processes")


if __name__ == "__main__":
    main()
