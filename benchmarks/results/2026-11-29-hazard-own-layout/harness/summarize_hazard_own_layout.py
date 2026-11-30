#!/usr/bin/env python3
"""Summary of the #75 layout leg (leg_hazard_own_layout.py), after
summarize_hazard_own.py of the 29 Nov hazard-own leg.

    summarize_hazard_own_layout.py <leg-dir> [--gate 0.10]   writes SUMMARY.md and summary.csv there

Arms: old (83270b5), main (333ce3c), main-aa (main's binaries again, the
A/A), fix (d0125c2), fix-jcc and main-jcc (-mbranches-within-32B-boundaries),
fix-al and main-al (-falign-loops=64), vb (fix without always_inline on
pop_one and push_one_in). Per cell and arm: median throughput (Mops/s; W11:
M tasks/s) over the repetitions with a bootstrap 95% interval of the median,
min-max, n and the coefficient of variation (* above 3%). Ratios of medians
with a bootstrap 95% interval (each arm resampled on its own, 2000 draws,
seed 1), every arm to main and to old, as in summarize_hazard_own.py. A
ratio is marked moved when it is more than 3% from 1, its interval excludes
1 and it is further from 1 than the cell's A/A. For W9 split shim_mpsc 1:1
the runs of each arm are counted in the upper and the lower mode (split at
MODE_SPLIT Mops/s). The controls, the drift check and the disturbance gate
are summarize_hazard_own.py's.
"""
import csv, json, random, statistics as st, sys
from collections import defaultdict

DIR = sys.argv[1].rstrip("/")
rows = [json.loads(l) for l in open(f"{DIR}/runs.jsonl")]
MODE = next((r["mode"] for r in rows), "untimed")
GATE = float(sys.argv[sys.argv.index("--gate") + 1]) if "--gate" in sys.argv else (0.10 if MODE == "timed" else 9.9)
ARMS = ["old", "main", "main-aa", "fix", "fix-jcc", "main-jcc", "fix-al", "main-al", "vb"]
MODE_CELL, MODE_SPLIT = "W9 split shim_mpsc 1:1", 14.6
random.seed(1)
out = []
p = out.append


def med(x): return st.median(x)
def ci(x, n=2000):
    if len(x) < 3: return (min(x), max(x))
    m = sorted(med(random.choices(x, k=len(x))) for _ in range(n))
    return m[int(0.025 * n)], m[int(0.975 * n) - 1]
def ratio_ci(a, b, n=2000):
    if len(a) < 3 or len(b) < 3: return (float("nan"), float("nan"))
    m = sorted(med(random.choices(a, k=len(a))) / med(random.choices(b, k=len(b))) for _ in range(n))
    return m[int(0.025 * n)], m[int(0.975 * n) - 1]
def cv(x): return st.pstdev(x) / st.mean(x) if len(x) > 1 and st.mean(x) else 0.0
def val(r): return r["result"]["mops"]


meas = [r for r in rows if r["tag"] in ("timed", "untimed")]
bad = [r for r in meas if r["rc"] != 0 or not r["result"]]
retired = [r for r in meas if r in bad or r["busy_out_mean"] > GATE]
ok = [r for r in meas if r not in retired]
p(f"# hazard-own-layout {DIR.split('/')[-1]} ({MODE})\n")
p(f"runs {len(meas)} measured, {len(retired)} retired (rc != 0 or no result: {len(bad)}; gate {GATE} mean busy outside the set)")
bo = [r["busy_out_mean"] for r in meas]
p(f"busy outside the set per run: median {med(bo):.4f}, max {max(bo):.4f}; max single processor {max(r['busy_out_max'] for r in meas):.3f}")
p(f"runs with a single processor outside the set above 0.10: {sum(r['busy_out_max'] > 0.10 for r in meas)}")
fr = sorted(set(r["freq_khz"] for r in rows))
p(f"scaling_cur_freq of the set's first processor seen: {', '.join(fr[:6])}{' ...' if len(fr) > 6 else ''}")
fb = sorted(set(str(r["result"].get(k)) for r in rows if r["result"] for k in ("freq_before_khz", "freq_after_khz")))
p(f"frequency the binaries read before and after each run (kHz): {', '.join(fb[:6])}{' ...' if len(fb) > 6 else ''}")
for r in retired[:40]:
    p(f"  retired: rep {r['rep']} {r['key']} {r['arm']} busy {r['busy_out_mean']} rc {r['rc']}")

s = [val(r) for r in rows if r["tag"] == "control-start" and r["result"]]
e = [val(r) for r in rows if r["tag"] == "control-end" and r["result"]]
if s and e:
    d = med(e) / med(s) - 1
    p(f"\ncontrols (W1 shim_generic E64, old, Mops/s): start median {med(s):.3f} {[round(x, 2) for x in s]}, "
      f"end median {med(e):.3f} {[round(x, 2) for x in e]}: {100 * d:+.1f}%{'  DRIFT > 5%' if abs(d) > 0.05 else ''}")

g = defaultdict(list)
for r in ok: g[(r["key"], r["arm"])].append(r)
first, last = [], []
for k, rs in g.items():
    rs = sorted(rs, key=lambda r: r["rep"])
    if len(rs) < 3: continue
    base = val(rs[0]); n = max(1, len(rs) // 3)
    first += [val(r) / base for r in rs[:n]]; last += [val(r) / base for r in rs[-n:]]
if first:
    p(f"drift: configurations normalised to their first repetition, median of the first third {med(first):.3f}, of the last third {med(last):.3f}")

V = {k: [val(r) for r in sorted(v, key=lambda r: r["rep"])] for k, v in g.items()}
keys = []
for r in meas:
    if r["key"] not in keys: keys.append(r["key"])


def fmt(v):
    if not v: return ""
    lo, hi = ci(v)
    return f"{med(v):.3f} [{lo:.3f}-{hi:.3f}] ({min(v):.3f}-{max(v):.3f}) n{len(v)}{'*' if cv(v) > 0.03 else ''}"


p("\n## Arms, Mops/s (W11: M tasks/s): median [95% CI of the median] (min-max), n; * = CV > 3%\n")
p("| cell | arm | median [CI] (min-max) n |")
p("|---|---|---|")
for k in keys:
    for a in ARMS:
        if V.get((k, a)): p(f"| {k} | {a} | {fmt(V[(k, a)])} |")

if any(V.get((MODE_CELL, a)) for a in ARMS):
    p(f"\n## {MODE_CELL}: runs in the upper (>= {MODE_SPLIT}) and lower mode, Mops/s\n")
    p("| arm | upper | lower | min | max |")
    p("|---|---|---|---|---|")
    for a in ARMS:
        v = V.get((MODE_CELL, a), [])
        if v: p(f"| {a} | {sum(x >= MODE_SPLIT for x in v)} | {sum(x < MODE_SPLIT for x in v)} | {min(v):.2f} | {max(v):.2f} |")

csvrows, flags = [], []
for base in ("main", "old"):
    p(f"\n## Ratios to {base}: ratio of medians [bootstrap 95% CI]; ** = moved (> 3% from 1, CI excludes 1, beyond the A/A)\n")
    others = [a for a in ARMS if a != base]
    p("| cell | " + " | ".join(f"{a}/{base}" for a in others) + " |")
    p("|---|" + "---|" * len(others))
    for k in keys:
        m, a_ = V.get((k, "main"), []), V.get((k, "main-aa"), [])
        ra = med(a_) / med(m) if a_ and m else float("nan")
        Y = V.get((k, base), [])
        cells = []
        for x in others:
            X = V.get((k, x), [])
            if not X or not Y: cells.append(""); continue
            r_ = med(X) / med(Y); lo, hi = ratio_ci(X, Y)
            aa = (x, base) == ("main-aa", "main")
            flag = not aa and lo == lo and abs(r_ - 1) > 0.03 and not (lo <= 1 <= hi) and (ra != ra or abs(r_ - 1) > abs(ra - 1))
            if flag: flags.append((k, f"{x}/{base}", r_, lo, hi, ra))
            cells.append(f"{r_:.3f} [{lo:.3f}-{hi:.3f}]{' **' if flag else ''}")
            csvrows.append(dict(cell=k, num=x, den=base, ratio=r_, lo=lo, hi=hi, moved=flag, aa=ra,
                                med_num=med(X), med_den=med(Y), cv_num=cv(X), n_num=len(X), n_den=len(Y)))
        p(f"| {k} | " + " | ".join(cells) + " |")
SAME = [("fix", "main"), ("fix-jcc", "main-jcc"), ("fix-al", "main-al"), ("vb", "fix"), ("fix-jcc", "fix"),
        ("fix-al", "fix"), ("main-jcc", "main"), ("main-al", "main")]
p("\n## Same build flags, and each code against itself under other flags: ratio of medians [bootstrap 95% CI]\n")
p("| cell | " + " | ".join(f"{x}/{y}" for x, y in SAME) + " |")
p("|---|" + "---|" * len(SAME))
for k in keys:
    cells = []
    for x, y in SAME:
        X, Y = V.get((k, x), []), V.get((k, y), [])
        if not X or not Y: cells.append(""); continue
        lo, hi = ratio_ci(X, Y)
        cells.append(f"{med(X) / med(Y):.3f} [{lo:.3f}-{hi:.3f}]")
        csvrows.append(dict(cell=k, num=x, den=y, ratio=med(X) / med(Y), lo=lo, hi=hi, moved="", aa="",
                            med_num=med(X), med_den=med(Y), cv_num=cv(X), n_num=len(X), n_den=len(Y)))
    p(f"| {k} | " + " | ".join(cells) + " |")
p("")
if flags:
    p("Moved:\n")
    for k, w, r_, lo, hi, ra in flags:
        p(f"- {k}: {w} {r_:.3f} [{lo:.3f}-{hi:.3f}], A/A {ra:.3f}")
else:
    p("No ratio moved by more than 3% beyond its interval and its A/A.")

open(f"{DIR}/SUMMARY.md", "w").write("\n".join(out) + "\n")
with open(f"{DIR}/summary.csv", "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=list(csvrows[0])); w.writeheader(); w.writerows(csvrows)
print("\n".join(out))
