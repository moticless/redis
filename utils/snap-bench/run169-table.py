#!/usr/bin/env python3
"""run169-table.py <csv>...: per (dataset, rate, hot, config) means over the repetitions: save time, CPU,
client latency and the window counters. Idle cells (no load columns) are fine."""
import csv, sys, statistics as st
from collections import defaultdict

P = "hybrid_snapshot_save_"
rows = defaultdict(list)
for f in sys.argv[1:]:
    for r in csv.DictReader(open(f)):
        if r.get("status") not in ("ok", None, ""):
            print("# not ok:", f, r.get("name"), r.get("dataset"), r.get("rate"), r.get("status"))
        r["_s"] = dict(kv.split("=", 1) for kv in (r.get("impl_stats") or "").split() if "=" in kv)
        rows[(r["dataset"], int(float(r["rate"])), r.get("hot", ""), r["name"])].append(r)

def vals(rs, col):
    return [float(r[col]) for r in rs if r.get(col) not in (None, "", "None")]
def m(rs, col, nd=2):
    v = vals(rs, col)
    return f"{st.fmean(v):.{nd}f}" if v else "-"
def rng(rs, col, nd=2):
    v = vals(rs, col)
    return f"{st.fmean(v):.{nd}f} ({min(v):.{nd}f}-{max(v):.{nd}f})" if v else "-"
def worst(rs, col, nd=1):
    v = vals(rs, col)
    return f"{st.fmean(v):.{nd}f} ({max(v):.{nd}f})" if v else "-"
def sv(rs, k):
    return [float(r["_s"].get(P + k, r["_s"].get(k, 0)) or 0) for r in rs]
def order(name):   # hybrid-w<W>b<B> sorts by W then B
    if name.startswith("hybrid-w") and "b" in name[8:]:
        w, b = name[8:].split("b"); return (1, int(w), int(b))
    return (0, 0, 0)

print("| dataset | rate | hot | config | n | save s, mean (range) | main CPU s | scan CPU s | child CPU s | load p99 ms, mean (range) | load p99.9 ms | load max ms, mean (worst) "
      "| ping p99 ms | pullbacks | waits | wait mean us | wait max us | waits >=1ms | thread stalls (ms) | missed target |")
print("|" + "---|" * 20)
for key in sorted(rows, key=lambda k: (k[0], k[1], k[2], order(k[3]), k[3])):
    rs = rows[key]; ds, rate, hot, name = key
    waits = sum(sv(rs, "window_waits")); wus = sum(sv(rs, "window_wait_us"))
    missed = sum(1 for r in rs if r.get("target_missed") == "True")
    print(f"| {ds} | {rate} | {hot} | {name} | {len(rs)} | {rng(rs, 'save_sec')} | {m(rs, 'cpu_main_s')} | {m(rs, 'cpu_threads_s')} | {m(rs, 'cpu_child_s')} | "
          f"{rng(rs, 'load_p99_ms')} | {m(rs, 'load_p999_ms')} | {worst(rs, 'load_max_ms')} | {m(rs, 'ping_p99_ms')} | "
          f"{st.fmean(sv(rs, 'window_pullbacks')):.0f} | {st.fmean(sv(rs, 'window_waits')):.1f} | {(wus / waits if waits else 0):.1f} | "
          f"{max(sv(rs, 'window_wait_max_us')):.0f} | {int(sum(sv(rs, 'window_waits_ge_1ms')))} | "
          f"{st.fmean(sv(rs, 'scan_stalls')):.0f} ({st.fmean(sv(rs, 'scan_stall_ms')):.0f}) | {missed} |")
