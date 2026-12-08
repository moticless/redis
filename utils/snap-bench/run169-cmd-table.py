#!/usr/bin/env python3
"""run169-cmd-table.py <cmd.csv> [<cmd-mem.csv>]: Run 169 part D, the cost of plain commands with no save running.
One row per (test, pipeline): the median over the repetitions for stock (up), our build with the feature off and with
it on, each as a ratio to stock (the ratio of medians), plus the spread (min-max) of stock's repetitions."""
import csv, sys, statistics as st
from collections import defaultdict

g = defaultdict(list)
for r in csv.DictReader(open(sys.argv[1])):
    try: r["rps"] = float(r["rps"])
    except ValueError: print("# bad row:", r); continue
    g[(r["test"], int(r["pipeline"]), r["cfg"])].append(r)
tests = sorted({(k[1], k[0]) for k in g}, key=lambda t: (t[0], ["get100", "set100", "get8k", "set8k", "hget_small", "hset_small", "hget_big", "hset_big"].index(t[1])))

def med(rs, c):
    v = [float(r[c]) for r in rs if r.get(c) not in ("", None)]
    return st.median(v) if v else None
def per_req(rs, c):
    v = [float(r[c]) / float(r["requests"]) for r in rs if r.get(c) not in ("", None)]
    return st.median(v) if v else None
def pct(a, b): return f"{100 * (a / b - 1):+.1f}%" if a and b else "-"
def spread(rs):
    v = [r["rps"] for r in rs]
    return f"{100 * (max(v) - min(v)) / st.median(v):.1f}%" if v else "-"

print("| test | pipeline | n | stock k req/s (spread) | off vs stock | on vs stock | spread off / on | stock p50 / p99 ms | off p50 / p99 | on p50 / p99 "
      "| stock instr/req | off vs stock | on vs stock | stock cycles/req | off vs stock | on vs stock |")
print("|" + "---|" * 16)
for P, t in tests:
    up, off, on = (g.get((t, P, c), []) for c in ("up", "off", "on"))
    lat = lambda rs: f"{med(rs, 'p50_ms'):.3f} / {med(rs, 'p99_ms'):.3f}" if rs else "-"
    iu, io, ion = (per_req(rs, "instructions") for rs in (up, off, on))
    cu, co, con = (per_req(rs, "cycles") for rs in (up, off, on))
    print(f"| {t} | {P} | {len(up)}/{len(off)}/{len(on)} | {med(up, 'rps') / 1e3:.0f} ({spread(up)}) | {pct(med(off, 'rps'), med(up, 'rps'))} | "
          f"{pct(med(on, 'rps'), med(up, 'rps'))} | {spread(off)} / {spread(on)} | {lat(up)} | {lat(off)} | {lat(on)} | "
          f"{iu:.0f} | {pct(io, iu)} | {pct(ion, iu)} | {cu:.0f} | {pct(co, cu)} | {pct(con, cu)} |" if iu else
          f"| {t} | {P} | {len(up)}/{len(off)}/{len(on)} | {med(up, 'rps') / 1e3:.0f} ({spread(up)}) | {pct(med(off, 'rps'), med(up, 'rps'))} | "
          f"{pct(med(on, 'rps'), med(up, 'rps'))} | {spread(off)} / {spread(on)} | {lat(up)} | {lat(off)} | {lat(on)} | - | - | - | - | - | - |")

if len(sys.argv) > 2:
    m = defaultdict(list)
    for r in csv.DictReader(open(sys.argv[2])): m[r["cfg"]].append(r)
    print("\n| config | n | keys | used_memory MB | RSS MB | allocator frag MB | allocator rss MB |")
    print("|---|---|---|---|---|---|---|")
    for c in ("up", "off", "on"):
        rs = m.get(c, [])
        if not rs: continue
        f = lambda col: f"{st.median(float(r[col]) for r in rs) / 2**20:.0f}"
        print(f"| {c} | {len(rs)} | {rs[0]['dbsize']} | {f('used_memory')} | {f('used_memory_rss')} | {f('allocator_frag_bytes')} | {f('allocator_rss_bytes')} |")
