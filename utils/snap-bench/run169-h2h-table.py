#!/usr/bin/env python3
"""run169-h2h-table.py <csv>...: Run 169's head-to-head tables (stock, hybrid, Valkey forkless), one row per
(dataset, rate, hot, config), means over the repetitions. Prints a line for every row that is not 'ok', and for
every Valkey row whose save was not forkless (forkless-policy prefer-forkless may fall back to fork)."""
import csv, sys, statistics as st
from collections import defaultdict

NAME = {"up": "stock", "valkey-forkless": "Valkey forkless"}
ORDER = {"stock": 0, "hybrid": 1, "Valkey forkless": 2}
g = defaultdict(list)
for f in sys.argv[1:]:
    for r in csv.DictReader(open(f)):
        r["_s"] = dict(kv.split("=", 1) for kv in (r.get("impl_stats") or "").split() if "=" in kv)
        name = NAME.get(r["name"], "hybrid" if r["name"].startswith("hybrid") else r["name"])
        if r["status"] != "ok": print("# not ok:", f, r["name"], r["dataset"], r["rate"], r["status"])
        if name == "Valkey forkless" and r["_s"].get("rdb_last_bgsave_type") != "forkless":
            print("# not forkless:", f, r["dataset"], r["rate"], r["_s"].get("rdb_last_bgsave_type"))
        g[(r["dataset"], int(float(r["rate"])), r.get("hot", "1.0"), name)].append(r)

def vals(rs, c): return [float(r[c]) for r in rs if r.get(c) not in ("", "None", None)]
def f(rs, c, nd=2):
    v = vals(rs, c); return f"{st.fmean(v):.{nd}f}" if v else "-"
def rg(rs, c, nd=2):
    v = vals(rs, c); return f"{st.fmean(v):.{nd}f} ({min(v):.{nd}f}-{max(v):.{nd}f})" if v else "-"
def worst(rs, c, nd=1):
    v = vals(rs, c); return f"{st.fmean(v):.{nd}f} ({max(v):.{nd}f})" if v else "-"
def rate(rs, target):
    v = vals(rs, "ops")
    return f"{st.fmean(v):.0f} ({100 * st.fmean(v) / target:.0f}%)" if v and target else "-"

print("| dataset | rate | config | n | save s (range) | fork ms | extra memory MB, mean (max) | main CPU s | threads CPU s | child CPU s "
      "| PING p99 ms | PING max ms, mean (worst) | load p99 ms (range) | load p99.9 ms | load max ms, mean (worst) | achieved writes/s | stalled s |")
print("|" + "---|" * 17)
for k in sorted(g, key=lambda k: (k[0], k[2] != "1.0", k[1], ORDER.get(k[3], 9))):
    rs = g[k]; ds, rt, hot, name = k
    label = ds if hot == "1.0" else f"{ds}, {float(hot) * 100:.0f}% hot keys"
    print(f"| {label} | {rt:,} | {name} | {len(rs)} | {rg(rs, 'save_sec', 1)} | {f(rs, 'fork_ms', 1)} | {worst(rs, 'extra_mem_peak_mb', 0)} | "
          f"{f(rs, 'cpu_main_s', 1)} | {f(rs, 'cpu_threads_s', 1)} | {f(rs, 'cpu_child_s', 1)} | {f(rs, 'ping_p99_ms')} | {worst(rs, 'ping_max_ms')} | "
          f"{rg(rs, 'load_p99_ms')} | {f(rs, 'load_p999_ms')} | {worst(rs, 'load_max_ms')} | {rate(rs, rt)} | {f(rs, 'stall_s', 1)} |")
