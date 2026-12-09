#!/usr/bin/env python3
"""run169-stress-table.py <file>...: waitstress.sh runs named s<1|2>-w<W>b<B> (stress169.sh), the runs of one
name pooled into one row. Save time is not shown: the server reports it in whole seconds."""
import re, sys
from collections import defaultdict

def kv(line): return {k: v for k, v in re.findall(r"(\S+?)[:=](\S+)", line)}

runs = defaultdict(lambda: {"saves": [], "calls": 0, "lat": [], "n": 0}); cur = None
for f in sys.argv[1:]:
    for line in open(f):
        m = re.match(r"# (\S+) keys=", line)
        if m: cur = runs[m.group(1)]; cur["n"] += 1
        elif cur is None: continue
        elif line.startswith("save="): cur["saves"].append(kv(line))
        elif line.startswith("# cmdstat"):
            m = re.search(r"cmdstat_set:calls=(\d+)", line)
            if m: cur["calls"] += int(m.group(1))
        elif line.startswith("# latencystats"):
            m = re.search(r"latency_percentiles_usec_set:(\S+)", line)
            if m: cur["lat"].append(dict(x.split("=") for x in m.group(1).split(",")))

def key(name):
    m = re.match(r"s(\d)-w(\d+)(?:b(\d+))?", name); return int(m.group(1)), int(m.group(2)), int(m.group(3) or 0)   # no b<B>: a build without a batch
def span(vals):
    lo, hi = min(vals), max(vals); return f"{lo:.0f}" if round(lo) == round(hi) else f"{lo:.0f}-{hi:.0f}"

print("| dataset | window | batch | runs | saves ok | SETs/s k | pullbacks/save | waits/save | waits per M SETs | wait mean us | wait total ms/save "
      "| wait max us | waits 0.1-1 ms | waits >=1 ms | thread stalls/save | stall ms/save | SET p99 / p99.9 / p99.99 us | retained peak KB, mean (max) |")
print("|" + "---|" * 18)
for name in sorted(runs, key=key):
    r = runs[name]; saves = r["saves"]; n = len(saves); d, w, b = key(name)
    S = lambda k: sum(float(s.get(k, 0)) for s in saves)
    ok = sum(1 for s in saves if s.get("rdb_last_bgsave_status") == "ok")
    waits = S("window_waits")
    stall_ms = S("scan_stall_us") / 1000 / n if any("scan_stall_us" in s for s in saves) else S("scan_stall_ms") / n
    lat = " / ".join(span([float(l[p]) for l in r["lat"]]) for p in ("p99", "p99.9", "p99.99"))
    ret = [float(s["hybrid_snapshot_last_save_retained_peak"]) / 1024 for s in saves if "hybrid_snapshot_last_save_retained_peak" in s]   # serverCron samples; recorded since Run 174
    ret = f"{sum(ret) / len(ret):.0f} ({max(ret):.0f})" if ret else "-"
    print(f"| {'1M keys x 64 B' if d == 1 else '500k keys x 4000 B'} | {w} | {b or 'none'} | {r['n']} | {ok}/{n} | {S('instantaneous_ops_per_sec') / n / 1000:.0f} | "
          f"{S('window_pullbacks') / n:.0f} | {waits / n:.0f} | {waits / (r['calls'] / 1e6):.0f} | {S('window_wait_us') / waits:.1f} | "
          f"{S('window_wait_us') / 1000 / n:.1f} | {max(float(s.get('window_wait_max_us', 0)) for s in saves):.0f} | {S('window_waits_lt_1ms'):.0f} | "
          f"{S('window_waits_ge_1ms'):.0f} | {S('scan_stalls') / n:.0f} | {stall_ms:.0f} | {lat} | {ret} |")
