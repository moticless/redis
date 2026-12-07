#!/usr/bin/env python3
"""run167-table.py <csv>...: per (dataset, rate, hot, config) means of the latency columns and the window-wait counters."""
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
def sv(rs, k):
    return [float(r["_s"].get(P + k, r["_s"].get(k, 0)) or 0) for r in rs]

print("| dataset | rate | hot | config | n | save s | scan done s | main CPU s | load p99 ms, mean (range) | load p99.9 ms | load max ms, mean (worst) "
      "| ping p99 ms | pullbacks | waits | wait mean us | wait max us | waits <1us/<10us/<100us/<1ms/>=1ms | overlay buckets | thread stalls (ms) |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
for key in sorted(rows):
    rs = rows[key]; ds, rate, hot, name = key
    waits = sum(sv(rs, "window_waits")); wus = sum(sv(rs, "window_wait_us"))
    hist = "/".join(str(int(sum(sv(rs, "window_waits_" + h)))) for h in ("lt_1us", "lt_10us", "lt_100us", "lt_1ms", "ge_1ms"))
    mx = vals(rs, "load_max_ms")
    print(f"| {ds} | {rate} | {hot} | {name} | {len(rs)} | {m(rs, 'save_sec')} | {st.fmean(sv(rs, 'scan_done_s')):.2f} | {m(rs, 'cpu_main_s')} | {rng(rs, 'load_p99_ms')} | {m(rs, 'load_p999_ms')} | "
          f"{st.fmean(mx):.1f} ({max(mx):.1f}) | {m(rs, 'ping_p99_ms')} | {st.fmean(sv(rs, 'window_pullbacks')):.0f} | {st.fmean(sv(rs, 'window_waits')):.1f} | "
          f"{(wus / waits if waits else 0):.1f} | {max(sv(rs, 'window_wait_max_us')):.0f} | {hist} | {st.fmean(sv(rs, 'overlay_buckets')):.0f} | "
          f"{st.fmean(sv(rs, 'scan_stalls')):.0f} ({st.fmean(sv(rs, 'scan_stall_ms')):.0f}) |")
