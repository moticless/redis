#!/usr/bin/env python3
"""run169-sweep-table.py window|batch <csv>...: Run 169's sweep tables, one row per (cell, window, batch),
means over the repetitions. Config names are hybrid-w<W>b<B> (run.sh)."""
import csv, sys, statistics as st
from collections import defaultdict

P = "hybrid_snapshot_"
CELL = {("small", 0): "small, idle", ("small", 200000): "small, 200k", ("mixed", 50000): "mixed, 50k, 20% hot keys"}
order_by_batch = sys.argv[1] == "batch"
g = defaultdict(list)
for f in sys.argv[2:]:
    for r in csv.DictReader(open(f)):
        assert r["status"] == "ok", r
        r["_s"] = dict(kv.split("=", 1) for kv in r["impl_stats"].split() if "=" in kv)
        g[(r["dataset"], int(r["rate"]), r["name"])].append(r)

def vals(rs, c): return [float(r[c]) for r in rs if r.get(c) not in ("", "None", None)]
def f(rs, c, nd=2):
    v = vals(rs, c); return f"{st.fmean(v):.{nd}f}" if v else "-"
def rg(rs, c, nd=2):
    v = vals(rs, c); return f"{st.fmean(v):.{nd}f} ({min(v):.{nd}f}-{max(v):.{nd}f})" if v else "-"
def s(rs, k, nd=0, agg=st.fmean): return f"{agg([float(r['_s'].get(P + k, 0) or 0) for r in rs]):.{nd}f}"
def wb(name):
    w, b = name[len("hybrid-w"):].split("b"); return int(w), int(b)

print("| cell | window | batch | n | save s (range) | main CPU s | scan CPU s | load p99 ms (range) | load p99.9 ms | PING p99 ms "
      "| pullbacks | waits | wait mean us | wait max us | thread stalls | retained peak KB | extra memory MB |")
print("|" + "---|" * 17)
for k in sorted(g, key=lambda k: (k[0] != "small", k[1], wb(k[2])[::-1] if order_by_batch else wb(k[2]))):
    rs = g[k]; w, b = wb(k[2])
    waits = sum(float(r["_s"].get(P + "save_window_waits", 0)) for r in rs)
    wus = sum(float(r["_s"].get(P + "save_window_wait_us", 0)) for r in rs)
    retained = st.fmean(float(r["_s"].get(P + "last_save_retained_peak", 0)) / 1024 for r in rs)
    print(f"| {CELL[k[:2]]} | {w} | {b} | {len(rs)} | {rg(rs, 'save_sec')} | {f(rs, 'cpu_main_s')} | {f(rs, 'cpu_threads_s')} | "
          f"{rg(rs, 'load_p99_ms')} | {f(rs, 'load_p999_ms')} | {f(rs, 'ping_p99_ms')} | {s(rs, 'save_window_pullbacks')} | "
          f"{s(rs, 'save_window_waits', 1)} | {(wus / waits if waits else 0):.1f} | {s(rs, 'save_window_wait_max_us', 0, max)} | "
          f"{s(rs, 'save_scan_stalls', 1)} | {retained:.0f} | {f(rs, 'extra_mem_peak_mb', 0)} |")
