#!/usr/bin/env python3
"""run167-pairs.py <csv>...: wait minus overlay within each repetition (the two rows run back to back),
per cell and pooled over all cells: mean difference, its standard error, and how many pairs have wait higher.
Env PAIR="<A> <B>" names the two configurations (A minus B) when they are not Run 167's."""
import csv, os, sys, statistics as st
from collections import defaultdict

COLS = [("save_sec", "save s", True), ("scan_done_s", "scan done s", True), ("cpu_threads_s", "threads CPU s", True),
        ("cpu_child_s", "child CPU s", True), ("cpu_main_s", "main CPU s", True),
        ("load_p99_ms", "load p99 ms", False), ("load_p999_ms", "load p99.9 ms", False), ("load_max_ms", "load max ms", False),
        ("ping_p99_ms", "ping p99 ms", False), ("ops", "load ops/s", True), ("load_avg_ms", "load avg ms", True)]
cells = defaultdict(list)
for f in sys.argv[1:]:
    for r in csv.DictReader(open(f)):
        r["scan_done_s"] = dict(kv.split("=", 1) for kv in (r.get("impl_stats") or "").split() if "=" in kv).get("scan_done_s", "")
        cells[(r["dataset"], int(float(r["rate"])), r.get("hot", ""))].append(r)

A, B = os.environ.get("PAIR", "hybrid-wait hybrid-overlay").split()
pairs = defaultdict(list)   # cell -> [(A row, B row)]
for key, rs in cells.items():
    for a, b in zip(rs[0::2], rs[1::2]):
        if {a["name"], b["name"]} != {A, B}:
            print("# unpaired rows in", key); continue
        pairs[key].append((a, b) if a["name"] == A else (b, a))

def diffs(ps, col, rel):
    out = []
    for w, o in ps:
        try: x, y = float(w[col]), float(o[col])
        except (ValueError, KeyError): continue
        out.append((x - y) / y * 100 if rel else x - y)
    return out
def fmt(d, rel):
    if len(d) < 2: return "-"
    se = st.stdev(d) / len(d) ** 0.5
    u = "%" if rel else ""
    return f"{st.fmean(d):+.2f}{u} +-{se:.2f} ({sum(1 for x in d if x > 0)}/{len(d)})"

print("| cell | pairs | " + " | ".join(n + (" %" if rel else "") for _, n, rel in COLS) + " |")
print("|---|---|" + "---|" * len(COLS))
for key in sorted(pairs):
    ps = pairs[key]
    print(f"| {key[0]} {key[1]} hot={key[2]} | {len(ps)} | " + " | ".join(fmt(diffs(ps, c, rel), rel) for c, _, rel in COLS) + " |")
allp = [p for key in pairs for p in pairs[key]]
print(f"| all cells | {len(allp)} | " + " | ".join(fmt(diffs(allp, c, True), True) for c, _, _ in COLS) + " |")
print(f"\n{A} minus {B}: mean +- standard error (pairs with {A} higher / pairs); the last row is in percent for every column.")
