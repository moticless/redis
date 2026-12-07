#!/usr/bin/env python3
"""run167-stress-table.py <file>...: one row per waitstress.sh run (sums over its saves).
A file may hold several runs one after the other (run167-stress.txt): each starts with its '# <name> keys=' line."""
import re, sys

def kv(line):
    return {k: v for k, v in re.findall(r"(\S+?)[:=](\S+)", line)}

def runs(files):
    cur = None
    for f in files:
        for line in open(f):
            m = re.match(r"# (\S+) keys=", line)
            if m:
                if cur: yield cur
                cur = {"name": m.group(1), "saves": [], "done": False}
            elif cur is None:
                continue
            elif line.startswith("save="):
                cur["saves"].append(kv(line))
            elif line.startswith("# cmdstat"):
                m = re.search(r"cmdstat_set:calls=(\d+)", line)
                if m: cur["calls"] = int(m.group(1))
            elif line.startswith("# latencystats"):
                m = re.search(r"latency_percentiles_usec_set:(\S+)", line)
                if m:
                    d = dict(x.split("=") for x in m.group(1).split(","))
                    cur["lat"] = "/".join(f"{float(d[k]):.0f}" for k in ("p50", "p99", "p99.9", "p99.99", "p100") if k in d)
            elif line.startswith("WS_DONE"):
                cur["done"] = True
    if cur: yield cur

print("| run | saves ok | SETs M | ops/s k | pullbacks/save | waits/save (to ahead) | waits per M SETs | wait mean us | wait max us "
      "| <1us/<10us/<100us/<1ms/>=1ms | thread stalls/save (ms) | pauses (all saves) | queue over max B | overlay buckets/save | SET p50/p99/p99.9/p99.99/max us |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
for r in runs(sys.argv[1:]):
    saves = r["saves"]; n = len(saves)
    if not n: print(f"| {r['name']} | no saves |"); continue
    S = lambda k: sum(float(s.get(k, 0)) for s in saves)
    M = lambda k: max(float(s.get(k, 0)) for s in saves)
    ok = sum(1 for s in saves if s.get("rdb_last_bgsave_status") == "ok")
    waits = S("window_waits"); calls = r.get("calls", 0)
    hist = "/".join(f"{S('window_waits_' + h):.0f}" for h in ("lt_1us", "lt_10us", "lt_100us", "lt_1ms", "ge_1ms"))
    name = r["name"] + ("" if r["done"] else " (partial)")
    print(f"| {name} | {ok}/{n} | {calls / 1e6:.1f} | {S('instantaneous_ops_per_sec') / n / 1000:.0f} | {S('window_pullbacks') / n:.0f} | "
          f"{waits / n:.1f} ({S('window_waits_ahead') / n:.1f}) | {(waits / (calls / 1e6) if calls else 0):.1f} | "
          f"{(S('window_wait_us') / waits if waits else 0):.1f} | {M('window_wait_max_us'):.0f} | {hist} | "
          f"{S('scan_stalls') / n:.0f} ({S('scan_stall_ms') / n:.0f}) | {S('scan_pauses'):.0f} | {M('scan_queue_over_max'):.0f} | "
          f"{S('overlay_buckets') / n:.0f} | {r.get('lat', '')} |")
