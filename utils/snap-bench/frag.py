#!/usr/bin/env python3
"""Fragmentation side effect of the two arenas: small values, then 30% of them
converted into big ones (pairs: APPEND one past the cap, DEL the other), then
active defrag. Prints INFO memory at each step."""
import os, sys, time, random, subprocess, redis

binary, port, label = sys.argv[1], int(sys.argv[2]), sys.argv[3]
extra = sys.argv[4:]
NKEYS, VSIZE, FRAC = 300000, 3000, 0.30
SP = os.path.dirname(os.path.abspath(__file__))
log = f"{SP}/frag-{label}.server.log"
args = [binary, '--port', str(port), '--save', '', '--appendonly', 'no', '--logfile', log,
        '--activedefrag', 'no', '--active-defrag-ignore-bytes', '1', '--active-defrag-threshold-lower', '1',
        '--active-defrag-cycle-min', '25', '--active-defrag-cycle-max', '75', '--enable-debug-command', 'yes'] + extra
srv = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
r = redis.Redis(port=port)
for _ in range(100):
    try:
        r.ping(); break
    except Exception:
        time.sleep(0.1)

FIELDS = ['used_memory', 'used_memory_rss', 'allocator_allocated', 'allocator_active', 'allocator_resident',
          'allocator_frag_ratio', 'allocator_frag_bytes', 'allocator_rss_ratio', 'mem_fragmentation_ratio',
          'mem_fragmentation_bytes']
def snap(step, settle=12):
    time.sleep(settle)   # let jemalloc's decay purge what it will
    m = r.info('memory')
    row = {k: m.get(k) for k in FIELDS}
    extra_keys = sorted(k for k in m if ('hybrid_arena' in k or 'snap' in k) and isinstance(m[k], (int, float)))
    mb = lambda v: f"{v/1048576:8.1f}" if isinstance(v, (int, float)) and abs(v) > 100 else f"{v}"
    print(f"\n[{label}] {step}  dbsize={r.dbsize()}")
    print("  " + "  ".join(f"{k}={mb(row[k]) if 'ratio' not in k else row[k]}" for k in FIELDS))
    if extra_keys:
        print("  " + "  ".join(f"{k}={mb(m[k])}" for k in extra_keys))
    return m

MODE = os.environ.get('CONVERT', 'set')   # set: SET a 2x value (exact allocation in both binaries); append: APPEND (sds greedy growth in stock)
val = os.urandom(VSIZE)
big = os.urandom(2 * VSIZE)
pipe = r.pipeline(transaction=False)
for i in range(NKEYS):
    pipe.set(f"k:{i}", val)
    if i % 2000 == 1999: pipe.execute()
pipe.execute()
base = snap("A: populated, all values under the cap")

random.seed(42)
sample = random.sample(range(NKEYS), int(NKEYS * FRAC))
pairs = list(zip(sample[0::2], sample[1::2]))
pipe = r.pipeline(transaction=False)
for n, (a, b) in enumerate(pairs):
    if MODE == 'append': pipe.append(f"k:{a}", val)   # 3 KB -> 6 KB: crosses the 4 KB cap, moves to the default arena
    else: pipe.set(f"k:{a}", big)                       # same crossing, exact-size allocation in both binaries
    pipe.delete(f"k:{b}")
    if n % 1000 == 999: pipe.execute()
pipe.execute()
conv = snap(f"B: {len(pairs)} pairs converted ({MODE.upper()} one to 2x, DEL the other), same data bytes")
r.execute_command('MEMORY', 'PURGE')
snap("B': after MEMORY PURGE", settle=2)

r.config_set('activedefrag', 'yes')
t0 = time.time(); last = None; stable = 0
while time.time() - t0 < 300:
    time.sleep(5)
    st = r.info('stats'); m = r.info('memory')
    cur = (m['allocator_frag_bytes'], st.get('active_defrag_running'))
    if cur == last: stable += 1
    else: stable = 0
    last = cur
    if stable >= 3 and not st.get('active_defrag_running'): break
print(f"  defrag ran {time.time()-t0:.0f} s, hits={st.get('active_defrag_hits')} misses={st.get('active_defrag_misses')} key_hits={st.get('active_defrag_key_hits')}")
defr = snap("C: after active defrag settled")
r.execute_command('MEMORY', 'PURGE')
snap("C': after MEMORY PURGE", settle=2)
r.config_set('activedefrag', 'no')

def pct(a, b): return f"{(b/a-1)*100:+.1f}%"
print(f"\n[{label}] RSS: A {base['used_memory_rss']/1048576:.0f} MB -> B {conv['used_memory_rss']/1048576:.0f} MB ({pct(base['used_memory_rss'], conv['used_memory_rss'])}) -> C {defr['used_memory_rss']/1048576:.0f} MB ({pct(base['used_memory_rss'], defr['used_memory_rss'])});"
      f" used_memory A {base['used_memory']/1048576:.0f} -> B {conv['used_memory']/1048576:.0f} -> C {defr['used_memory']/1048576:.0f} MB")
r.shutdown(nosave=True)
srv.wait(timeout=30)
