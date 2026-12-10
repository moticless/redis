#!/usr/bin/env python3
"""run176-table.py <csv>...: Run 176's cells as a markdown table, one row per (configuration, rate)."""
import csv, statistics as st, sys

def num(x):
    try: return float(x)
    except (TypeError, ValueError): return None

rows = [r for p in sys.argv[1:] for r in csv.DictReader(open(p))]
keys = sorted({(r["name"], int(r["rate"])) for r in rows}, key=lambda k: (k[1], ["hybrid", "hybrid-r256", "hybrid-off"].index(k[0])))
def agg(g, c, f=st.fmean):
    v = [num(r[c]) for r in g if num(r[c]) is not None]
    return f(v) if v else None
def fmt(x, d=1): return "-" if x is None else f"{x:.{d}f}"
print("| writes/s | configuration | n | hybrid saves aborted | save s | aborted after s | retained peak MB, mean (max) | extra memory MB, mean (max) | parent MB | child MB | load p99 ms | load p99.9 ms | load max ms, mean (worst) | PING max ms, mean (worst) | writes/s served |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
for name, rate in keys:
    g = [r for r in rows if r["name"] == name and int(r["rate"]) == rate]
    ab = sum(1 for r in g if r.get("limit_aborted") == "1")
    label = {"hybrid": "hybrid, 64 MB", "hybrid-r256": "hybrid, 256 MB", "hybrid-off": "classic"}[name]
    print(f"| {rate:,} | {label} | {len(g)} | {'-' if name == 'hybrid-off' else ab} | {fmt(agg(g, 'save_sec'), 2)} | {fmt(agg(g, 'abort_sec'), 2)} | "
          f"{'-' if name == 'hybrid-off' else fmt(agg(g, 'snap_retained_peak_mb')) + ' (' + fmt(agg(g, 'snap_retained_peak_mb', max)) + ')'} | "
          f"{fmt(agg(g, 'extra_mem_peak_mb'), 0)} ({fmt(agg(g, 'extra_mem_peak_mb', max), 0)}) | {fmt(agg(g, 'parent_growth_peak_mb'), 0)} | {fmt(agg(g, 'child_pd_peak_mb'), 0)} | "
          f"{fmt(agg(g, 'load_p99_ms'), 2)} | {fmt(agg(g, 'load_p999_ms'), 2)} | {fmt(agg(g, 'load_max_ms'))} ({fmt(agg(g, 'load_max_ms', max))}) | "
          f"{fmt(agg(g, 'ping_max_ms'))} ({fmt(agg(g, 'ping_max_ms', max))}) | {fmt(agg(g, 'ops'), 0)} |")
