#!/usr/bin/env python3
"""prof172-table.py <dir> [event] [requests]: per-symbol cost per request of SET 100 B from the flat perf
reports of prof172.sh (<cfg>-flat-<event>.txt for up, on, m), and the same grouped by area. Cost per request =
share of the samples x the event count / the requests of the recording (20M)."""
import re, sys
from collections import defaultdict
d = sys.argv[1]; ev = sys.argv[2] if len(sys.argv) > 2 else "cycles"; nreq = float(sys.argv[3]) if len(sys.argv) > 3 else 20e6
CFGS = ("up", "on", "m")

def norm(sym): return re.sub(r"\.(lto_priv|part|constprop|isra|cold)(\.\d+)?", "", sym)
def area(dso, sym):
    if dso.startswith("[") or sym.startswith("0xffffffff"): return "kernel (socket read and write)"
    if sym.startswith("hybsnap") or sym.startswith("_hybsnap"): return "hybrid snapshot code"
    if sym.startswith("je_") or sym.startswith(("zmalloc", "zfree", "zrealloc", "ztry", "zcalloc", "hybridArena")): return "allocator (jemalloc and zmalloc)"
    if dso.startswith("libc"): return "libc (memcpy, memcmp, ...)"
    if sym in ("prefetchCommands", "dictPrefetchNext") or "refetch" in sym: return "prefetch of the batch's keys"
    if sym.startswith(("processInputBuffer", "processMultibulk", "readQueryFromClient", "createStringObject", "createObject", "createEmbedded",
                       "createRawString", "lookupCommand", "preprocessCommand", "sdsnewlen", "_sdsnewlen", "string2ll", "getKeysFromCommand", "getNodeByQuery")): return "parse (arguments, command lookup)"
    if sym.startswith(("processCommand", "call", "ACL", "getMonotonicUs", "resetClient", "afterCommand", "propagate", "alsoPropagate", "commandlog", "slowlog",
                       "latency", "updateCachedTime", "freeClientArgv", "freeClientOriginalArgv", "processPendingCommand", "commandProcessed", "ustime", "mstime", "trackingHandle")): return "dispatch (processCommand, call, ACL, clock)"
    if sym.startswith(("addReply", "_addReply", "writeToClient", "handleClientsWith", "connSocket", "ae", "beforeSleep", "sendReplyToClient", "_writeToClient",
                       "putClientInPendingWriteQueue", "prepareClientToWrite", "clientInstallWriteHandler", "_clientHasPendingReplies", "updateClientMemUsage", "clientsCron")): return "reply and event loop"
    return "the command (SET, keyspace, dict, object)"

tot = {}; cost = {c: defaultdict(float) for c in CFGS}; dsos = {}
for c in CFGS:
    for line in open(f"{d}/{c}-flat-{ev}.txt"):
        m = re.match(r"# Event count \(approx\.\): (\d+)", line)
        if m: tot[c] = float(m.group(1)) / nreq
        m = re.match(r"\s+([\d.]+)%\s+(\S+)\s+\[(.)\]\s+(\S+)", line)
        if m:
            sym = norm(m.group(4)); cost[c][sym] += float(m.group(1)) / 100 * tot[c]; dsos[sym] = m.group(2)
print(f"{ev} per request: " + ", ".join(f"{c} {tot[c]:.0f}" for c in CFGS) + f"; listed symbols cover " + ", ".join(f"{c} {100 * sum(cost[c].values()) / tot[c]:.0f}%" for c in CFGS))
areas = defaultdict(lambda: defaultdict(float))
for c in CFGS:
    for sym, v in cost[c].items(): areas[area(dsos[sym], sym)][c] += v
    areas["below the report's 0.1% cut"][c] = tot[c] - sum(cost[c].values())
print(f"\n| area | up | on | m | on - up | m - up |\n|---|---|---|---|---|---|")
for a, v in sorted(areas.items(), key=lambda kv: -(kv[1]["m"] - kv[1]["up"])):
    print(f"| {a} | {v['up']:.0f} | {v['on']:.0f} | {v['m']:.0f} | {v['on'] - v['up']:+.0f} | {v['m'] - v['up']:+.0f} |")
print(f"| total | {tot['up']:.0f} | {tot['on']:.0f} | {tot['m']:.0f} | {tot['on'] - tot['up']:+.0f} | {tot['m'] - tot['up']:+.0f} |")
syms = sorted(set().union(*[set(cost[c]) for c in CFGS]), key=lambda s: -abs(cost["m"][s] - cost["up"][s]))
print(f"\n| symbol | area | up | on | m | m - up |\n|---|---|---|---|---|---|")
for s in syms[:int(sys.argv[4]) if len(sys.argv) > 4 else 28]:
    print(f"| {s} | {area(dsos[s], s).split(' (')[0]} | {cost['up'][s]:.0f} | {cost['on'][s]:.0f} | {cost['m'][s]:.0f} | {cost['m'][s] - cost['up'][s]:+.0f} |")
