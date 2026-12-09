#!/usr/bin/env python3
"""probe174.py <saves>: during each BGSAVE sample every 50 ms how much CPU the main thread, the scan thread and
the child got (schedstat: ms on CPU / ms runnable but waiting) and the save's live counters."""
import os, subprocess, sys, time, redis
N = int(sys.argv[1]); r = redis.Redis(port=7700)
pid = r.info("server")["process_id"]
def sched(p):
    try:
        a = open(p).read().split(); return int(a[0]) / 1e6, int(a[1]) / 1e6
    except (OSError, IndexError, ValueError): return None
def scan_tid():
    for t in os.listdir(f"/proc/{pid}/task"):
        try:
            if open(f"/proc/{pid}/task/{t}/comm").read().strip() == "hybsnap_scan": return t
        except OSError: pass
def child_pid():
    out = subprocess.run(["pgrep", "-P", str(pid)], capture_output=True, text=True).stdout.split()
    return out[0] if out else None
def dbg():
    raw = r.execute_command("debug", "hybrid-snapshot", "stats")
    if isinstance(raw, bytes): raw = raw.decode()
    return dict(l.split(":", 1) for l in raw.split("\r\n") if ":" in l)
def d(cur, prev):
    if cur is None or prev is None: return "   -/-  "
    return "%4.0f/%-4.0f" % (cur[0] - prev[0], cur[1] - prev[1])
P = "hybrid_snapshot_save_"
for s in range(1, N + 1):
    a0 = r.info("persistence")["hybrid_snapshot_retained_limit_aborts"]
    r.bgsave(); t0 = time.time(); prev = {}; child = None; tid = None
    print(f"== save {s}   t_ms | on-CPU/waiting ms: main  scan  child | mailbox+queue MB | sent MB | main keys | keys nofork | stalls stall_ms pauses sections", flush=True)
    while time.time() - t0 < 12:
        time.sleep(0.05)
        p = r.info("persistence"); x = dbg()
        if not p.get("hybrid_snapshot_save_in_progress"): break
        tid = tid or scan_tid(); child = child or child_pid()
        cur = {"m": sched(f"/proc/{pid}/task/{pid}/schedstat"),
               "s": sched(f"/proc/{pid}/task/{tid}/schedstat") if tid else None,
               "c": sched(f"/proc/{child}/schedstat") if child else None}
        print("%6.0f | %s %s %s | %7.1f | %7.1f | %7s | %7s | %s %s %s %s" % (
            (time.time() - t0) * 1000, d(cur["m"], prev.get("m")), d(cur["s"], prev.get("s")), d(cur["c"], prev.get("c")),
            p["hybrid_snapshot_save_queued_bytes"] / 2**20, int(x.get(P + "bytes_sent", 0)) / 2**20,
            x.get(P + "main_keys"), p.get("hybrid_snapshot_save_keys_nofork"),
            x.get(P + "scan_stalls"), x.get(P + "scan_stall_ms"), x.get(P + "scan_pauses"), x.get(P + "sections")), flush=True)
        prev = cur
    p = r.info("persistence")
    print(f"   ended after {time.time() - t0:.1f} s; aborted at the limit: {p['hybrid_snapshot_retained_limit_aborts'] - a0}; last retained peak {p['hybrid_snapshot_last_save_retained_peak'] / 2**20:.1f} MB", flush=True)
    quiet = 0
    while quiet < 5:   # a classic fallback may follow
        time.sleep(0.2); quiet = quiet + 1 if not r.info("persistence")["rdb_bgsave_in_progress"] else 0
