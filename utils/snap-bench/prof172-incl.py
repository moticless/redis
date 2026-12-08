#!/usr/bin/env python3
"""prof172-incl.py <dir> [min cycles]: inclusive cost per request (the function and everything it calls) of SET
100 B from the call-graph reports of prof172.sh (<cfg>-cg-children.txt for up, on, m; 10M requests each).
perf lists a function's inlined copies and its out-of-line body (and .part/.lto_priv pieces) as separate
rows, often for the same samples: each kind is summed and the larger one is shown, never both added."""
import re, sys
from collections import defaultdict
d = sys.argv[1]; lim = float(sys.argv[2]) if len(sys.argv) > 2 else 12
CFGS = ("up", "on", "m")
def norm(sym): return re.sub(r"\.(lto_priv|part|constprop|isra|cold)(\.\d+)?", "", sym).replace(" (inlined)", "")
tot = {}; kinds = {c: defaultdict(lambda: [0.0, 0.0]) for c in CFGS}; selfc = {c: defaultdict(float) for c in CFGS}
for c in CFGS:
    for line in open(f"{d}/{c}-cg-children.txt"):
        m = re.match(r"# Event count \(approx\.\): (\d+)", line)
        if m: tot[c] = float(m.group(1)) / 10e6
        m = re.match(r"\s+([\d.]+)%\s+([\d.]+)%\s+\[(.)\]\s+(.+?)\s+-\s+-", line)
        if m:
            s = norm(m.group(4)); kinds[c][s]["(inlined)" in m.group(4)] += float(m.group(1)) / 100 * tot[c]
            selfc[c][s] += float(m.group(2)) / 100 * tot[c]
incl = {c: defaultdict(float, {s: max(v) for s, v in kinds[c].items()}) for c in CFGS}
print("cycles per request: " + ", ".join(f"{c} {tot[c]:.0f}" for c in CFGS))
syms = [s for s in set().union(*[set(incl[c]) for c in CFGS]) if max(incl[c][s] for c in CFGS) >= lim and not s.startswith("0xffff")]
print("\n| function (inclusive) | up | on | m | m - up | self: up / on / m |\n|---|---|---|---|---|---|")
for s in sorted(syms, key=lambda s: -incl["m"][s]):
    print(f"| {s} | {incl['up'][s]:.0f} | {incl['on'][s]:.0f} | {incl['m'][s]:.0f} | {incl['m'][s] - incl['up'][s]:+.0f} | {selfc['up'][s]:.0f} / {selfc['on'][s]:.0f} / {selfc['m'][s]:.0f} |")
