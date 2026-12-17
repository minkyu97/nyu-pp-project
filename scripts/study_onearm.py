#!/usr/bin/env python3
"""One-arm bfs-vgc studies (ckpt.28): tau alone with the depth cap off, and
the cap alone with tau off, each next to the old two-knob curve.

Usage: scripts/study_onearm.py ARM CSV...

ARM is tau-only or cap-only. CSVs: the arm's run_sweep.sh files
(results/cxx20-tauonly-* or cxx20-caponly-*) and, for reference, the old
study's bfs-vgc files (results/cxx20-study-bfsvgc-*-crunchy5.csv, d65f463).
Rows are told apart by their sweep name. Each arm runs the anchor (tau 512,
depth 32) in its own passes on its own host; every ratio divides by the
anchor of the same arm, host and graph, and the old curve divides by the old
study's own default. Nothing divides across hosts or revs.

Per graph and setting: 1-worker rounds, edges_examined / m, capped and
deferred (one process; the 1-worker values are deterministic), each also as a
ratio to the anchor; 64-worker time over the anchor as in the report (MEAN of
each side's processes, scripts/study_norm.py) and as best / best (each side
the minimum over its clean processes, other_cpus <= 2, or over all of them if
none is clean; '*': no clean process on that side).

Match rule, fixed before the data (nyu-pp-project-ckpt.28 notes): a setting
matches cap 32 if its 1-worker edges/m is within 10% of the anchor's, its
1-worker rounds within a factor 1.25 of the anchor's, and its 64-worker
best / best time ratio is at most 1.5.
"""

import argparse
import statistics as st
import sys

from study_norm import DEFAULT_DEPTH, DEFAULT_TAU, arg, number, read

OFF = 2147483647
EDGES_TOL = 0.10
ROUNDS_TOL = 1.25
TIME_TOL = 1.5
NOISE = 2.0


def knobs(r):
    tau = number(r.get("tau")) or arg(r, "tau", DEFAULT_TAU)
    depth = number(r.get("depth")) or arg(r, "depth", DEFAULT_DEPTH)
    return tau, depth


def stats(r):
    return dict(
        kv.split("=") for kv in (r.get("impl_stats") or "").split(";") if "=" in kv
    )


def label(v):
    return "inf" if v >= OFF else str(v)


def best(rows):
    """(time, noisy): minimum over clean processes, else over all."""
    clean = [r for r in rows if float(r["other_cpus"]) <= NOISE]
    use = clean or rows
    return min(float(r["minimum_s"]) for r in use), not clean


def mean(rows):
    return st.mean(float(r["minimum_s"]) for r in rows)


def one(rows):
    """The 1-worker values of a setting (one process, deterministic)."""
    r = rows[0]
    s = stats(r)
    return {
        "rounds": int(r["rounds"]),
        "edges_m": int(r["edges_examined"]) / int(r["m"]),
        "capped": s.get("capped", "-"),
        "deferred": s.get("deferred", "-"),
    }


def group(rows, graph, workers, keep):
    """{knob value: [rows]} for one graph and worker count; keep(tau, depth)
    returns the knob value or None to drop the row."""
    out = {}
    for r in rows:
        if (
            r["impl"] != "bfs-vgc"
            or r["graph"] != graph
            or int(r["threads"]) != workers
        ):
            continue
        v = keep(*knobs(r))
        if v is not None:
            out.setdefault(v, []).append(r)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("arm", choices=("tau-only", "cap-only"))
    ap.add_argument("csv", nargs="+")
    a = ap.parse_args()
    rows = read(a.csv)
    prefix = "cxx20-tauonly-" if a.arm == "tau-only" else "cxx20-caponly-"
    new = [r for r in rows if r["sweep"].startswith(prefix)]
    old = [r for r in rows if r["sweep"].startswith("cxx20-study-bfsvgc-")]
    seq = [r for r in rows if r["sweep"].startswith("cxx20-onearm-seq-")]
    speedups = {}
    if not new:
        sys.exit(f"no {prefix}* rows")
    param = "tau" if a.arm == "tau-only" else "depth"
    if a.arm == "tau-only":

        def arm_keep(t, d):
            return t if d == OFF else None

        def old_keep(t, d):
            return t if d == DEFAULT_DEPTH else None

        title = "tau alone, depth cap off (--depth 2147483647)"
        old_title = "old curve: tau at depth 32"
    else:

        def arm_keep(t, d):
            return d if t == OFF else None

        def old_keep(t, d):
            return d if t == DEFAULT_TAU else None

        title = "depth cap alone, tau off (--tau 2147483647)"
        old_title = "old curve: depth cap at tau 512"

    def anchor_keep(t, d):
        return 0 if (t, d) == (DEFAULT_TAU, DEFAULT_DEPTH) else None

    hosts = sorted({r["host"] for r in new})
    revs = sorted({r["rev"] for r in new})
    old_revs = sorted({r["rev"] for r in old})
    graphs = list(dict.fromkeys(r["graph"] for r in new))
    print(f"bfs-vgc, {title}; host(s) {', '.join(hosts)}, rev {', '.join(revs)}")
    print(
        f"ratios over the same-host anchor (tau {DEFAULT_TAU}, depth {DEFAULT_DEPTH}) run in this arm's passes;"
    )
    print(
        f"{old_title}, rev {', '.join(old_revs) or '-'} on crunchy5, over its own default (tau 512, depth 32)"
    )
    print(
        "1w: 1 worker, one process. 64w mean: mean / mean as in the report;"
        " 64w best: best / best, clean processes (other_cpus <= 2) first; '*': no clean process"
    )
    print(
        f"match: edges/m within {EDGES_TOL:.0%} and rounds within x{ROUNDS_TOL} of the anchor at 1w,"
        f" and 64w best <= {TIME_TOL}"
    )
    matches = {}
    coords = {}
    one_level = []
    deferred_nonzero = []
    for g in graphs:
        a1 = group(new, g, 1, anchor_keep).get(0)
        a64 = group(new, g, 64, anchor_keep).get(0)
        if not a1 or not a64:
            print(f"\n{g}: anchor missing, skipped")
            continue
        h = a1[0]["host"]
        av = one(a1)
        am, (ab, an) = mean(a64), best(a64)
        print(
            f"\n{g} ({h}); anchor 1w: rounds {av['rounds']}, edges/m {av['edges_m']:.3f},"
            f" capped {av['capped']}, deferred {av['deferred']};"
            f" 64w: mean {am:.4f}s, best {ab:.4f}s{'*' if an else ''} (n={len(a64)})"
        )
        sq = [
            r for r in seq if r["graph"] == g and r["host"] == h and r["impl"] == "seq"
        ]
        if sq:
            sb, sn = best(sq)
            speedups[g] = {
                "seq": (sb, sn, len(sq), max(float(r["other_cpus"]) for r in sq))
            }
            speedups[g]["anchor"] = sb / ab
        s1, s64 = group(new, g, 1, arm_keep), group(new, g, 64, arm_keep)
        o1, o64 = group(old, g, 1, old_keep), group(old, g, 64, old_keep)
        od = group(old, g, 64, anchor_keep).get(0)
        om = mean(od) if od else None
        print(
            f"  {param:>6s} | {'rounds':>7s} {'/anc':>5s} {'edges/m':>7s} {'/anc':>5s}"
            f" {'capped':>8s} {'deferred':>8s} | {'64w mean':>8s} {'64w best':>8s} n | match"
            f" || old: {'rounds':>6s} {'edges/m':>7s} {'64w mean':>8s}"
        )
        matches[g] = []
        for v in sorted(set(s1) | set(s64)):
            c1 = one(s1[v]) if v in s1 else None
            cells = []
            if c1:
                rr, er = c1["rounds"] / av["rounds"], c1["edges_m"] / av["edges_m"]
                cells.append(
                    f"{c1['rounds']:7d} {rr:5.2f} {c1['edges_m']:7.3f} {er:5.2f}"
                    f" {c1['capped']:>8s} {c1['deferred']:>8s}"
                )
                if a.arm == "cap-only" and c1["deferred"] != "0":
                    deferred_nonzero.append((g, v, 1, c1["deferred"]))
            else:
                rr = er = None
                cells.append(
                    f"{'-':>7s} {'-':>5s} {'-':>7s} {'-':>5s} {'-':>8s} {'-':>8s}"
                )
            if v in s64:
                b, bn = best(s64[v])
                tm, tb = mean(s64[v]) / am, b / ab
                coords.setdefault(g, []).append((v, tm, tb))
                if g in speedups:
                    speedups[g].setdefault("pts", []).append(
                        (v, speedups[g]["seq"][0] / b)
                    )
                if a.arm == "tau-only" and v == 1:
                    for r in s64[v]:
                        one_level.append((g, int(r["rounds"]), int(r["levels"])))
                star = "*" if bn or an else ""
                cells.append(f"{tm:8.2f} {tb:7.2f}{star or ' '} {len(s64[v])}")
                if a.arm == "cap-only":
                    for r in s64[v]:
                        if stats(r).get("deferred") != "0":
                            deferred_nonzero.append(
                                (g, v, 64, stats(r).get("deferred"))
                            )
            else:
                tb = None
                cells.append(f"{'-':>8s} {'-':>8s} -")
            ok = (
                rr is not None
                and tb is not None
                and abs(er - 1) <= EDGES_TOL
                and 1 / ROUNDS_TOL <= rr <= ROUNDS_TOL
                and tb <= TIME_TOL
            )
            if ok:
                matches[g].append(v)
            ref = []
            if v in o1:
                ov = one(o1[v])
                ref.append(f"{ov['rounds']:6d} {ov['edges_m']:7.3f}")
            else:
                ref.append(f"{'-':>6s} {'-':>7s}")
            if v in o64 and om:
                onoisy = any(float(r["other_cpus"]) > NOISE for r in o64[v])
                ref.append(f"{mean(o64[v]) / om:7.2f}{'*' if onoisy else ' '}")
            else:
                ref.append(f"{'-':>8s}")
            print(
                f"  {label(v):>6s} | {cells[0]} | {cells[1]} | {'yes' if ok else 'no':>5s} || {' '.join(ref)}"
            )
    for i, name in ((1, "mean / anchor mean"), (2, "best / anchor best")):
        print(f"\npgfplots coordinates, 64w {name}:")
        for g, cs in coords.items():
            print(f"  {g:18s} " + " ".join(f"({label(c[0])},{c[i]:.3f})" for c in cs))
    if speedups:
        print(
            "\npgfplots coordinates, 64w speedup over bfs_seq (seq) of the same host:"
            " best seq process / best process of the setting"
        )
        for g, sp in speedups.items():
            sb, sn, n, oc = sp["seq"]
            print(
                f"  {g:18s} seq best {sb:.4f}s{'*' if sn else ''} (n={n}, other_cpus max {oc:.2f});"
                f" anchor {sp['anchor']:.3f}"
            )
            print(
                "    " + " ".join(f"({label(v)},{x:.3f})" for v, x in sp.get("pts", []))
            )
    if one_level:
        print(
            "tau 1, 64 workers: rounds vs BFS levels of the source (one level per round)"
        )
        for g, rounds, levels in one_level:
            print(f"  {g:18s} rounds {rounds}  levels {levels}")
    print(f"\nsettings matching cap 32 ({param}):")
    for g, vs in matches.items():
        print(f"  {g:18s} {', '.join(label(v) for v in vs) or 'none'}")
    common = set.intersection(*(set(v) for v in matches.values())) if matches else set()
    print(f"  on every graph: {', '.join(label(v) for v in sorted(common)) or 'none'}")
    if a.arm == "cap-only":
        if deferred_nonzero:
            print("deferred != 0 in the cap-only arm:", deferred_nonzero)
        else:
            print("deferred = 0 in every cap-only process (1 and 64 workers)")


if __name__ == "__main__":
    main()
