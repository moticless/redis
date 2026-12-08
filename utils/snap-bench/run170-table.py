#!/usr/bin/env python3
"""run170-table.py <cmd.csv> <base cfg> <cfg>...: cmdbench medians of each config against a base config.
One row per (test, pipeline): the base's throughput (and the spread of its repetitions), instructions and cycles
per request, then per config the change in throughput / instructions per request / cycles per request."""
import csv, sys, statistics as st
from collections import defaultdict

ORDER = ["get100", "set100", "set1k", "get8k", "set8k", "hget_small", "hset_small", "hget_big", "hset_big"]
g = defaultdict(list)
for r in csv.DictReader(open(sys.argv[1])):
    try: r["rps"] = float(r["rps"])
    except ValueError: print("# bad row:", r); continue
    g[(r["test"], int(r["pipeline"]), r["cfg"])].append(r)
base, cfgs = sys.argv[2], sys.argv[3:]
tests = sorted({(k[1], k[0]) for k in g}, key=lambda t: (t[0], ORDER.index(t[1])))

def med(rs, c): return st.median(float(r[c]) for r in rs) if rs else None
def per_req(rs, c):
    v = [float(r[c]) / float(r["requests"]) for r in rs if r.get(c) not in ("", None)]
    return st.median(v) if v else None
def pct(a, b): return f"{100 * (a / b - 1):+.1f}%" if a and b else "-"
def spread(rs):
    v = [r["rps"] for r in rs]
    return f"{100 * (max(v) - min(v)) / st.median(v):.1f}%" if v else "-"

print(f"| test | pipeline | n | {base} k req/s (spread) | {base} instr/req | {base} cycles/req | "
      + " | ".join(f"{c}: req/s, instr, cycles (spread)" for c in cfgs) + " |")
print("|" + "---|" * (6 + len(cfgs)))
for P, t in tests:
    b = g.get((t, P, base), [])
    if not b: continue
    bi, bc = per_req(b, "instructions"), per_req(b, "cycles")
    cells = []
    for c in cfgs:
        rs = g.get((t, P, c), [])
        cells.append(f"{pct(med(rs, 'rps'), med(b, 'rps'))}, {pct(per_req(rs, 'instructions'), bi)}, "
                     f"{pct(per_req(rs, 'cycles'), bc)} ({spread(rs)})" if rs else "-")
    n = "/".join(str(len(g.get((t, P, c), []))) for c in [base] + cfgs)
    print(f"| {t} | {P} | {n} | {med(b, 'rps') / 1e3:.0f} ({spread(b)}) | {bi:.0f} | {bc:.0f} | " + " | ".join(cells) + " |")
