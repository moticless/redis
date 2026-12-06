# To fork or not to fork? The answer is yes.

*Hybrid snapshot - fork the big values, keep the small ones out of the child*

## 1. Background: the brilliance and the bill of fork()

Redis has always taken point-in-time snapshots the simplest possible way: it calls `fork()`.
The child gets a frozen, consistent copy of the whole dataset for free, courtesy of the kernel's
copy-on-write pages, and writes it to disk while the parent keeps serving clients. No locks, no
versioning, no per-type snapshot code: every data structure, encoding and module type is
snapshotted by the same mechanism, because the mechanism is the address space itself.

The bill arrives in two forms, both proportional to how much memory the process maps.

**Copy-on-write memory.** Every 4 KB page the parent writes while the child is alive is
duplicated, and a 50-byte SET dirties a full page, as does the hash-table bucket that points at
it. Under write traffic a save can come close to doubling resident memory, and operators size
for it.

**The fork stall.** `fork()` copies the page tables, roughly 2 MB per gigabyte of resident
memory, with the event loop stopped. The pause lands on whichever command was in flight. The
dataset keeps growing, and so does the pause.

## 2. The alternative: forkless, and what it costs

The obvious escape is to not fork at all: walk the keyspace, serialize each key, and
make sure a key about to be modified is serialized first. Valkey recently landed a forkless
BGSAVE on this idea, and when values are small the headline is real: a save under writes adds almost
no memory, where a fork-based save adds a large share of the dataset.

But once the kernel stops doing the snapshotting, every guarantee it gave for free has to be
re-earned in user space:

- **Stalled writes behind large keys**: Serializing a large value can take seconds or more, 
  blocking both writers to that key and clients waiting for other keys queued behind it. One   
  large key will therefore delay every write that follows and depends on the snapshot thread’s 
  progress, reducing the server’s ability to keep up with incoming writes.
- **Blocked writes even to small collections**: Valkey’s cloning shortcut covers only eligible 
  strings whose combined key and value size is at most 512 bytes, within a 1 MB pool. Writes 
  to other values still pending serialization can block—even small hashes, lists, and sets.
- **Write latency tied to slow disks and replicas**: Anything that stalls the save thread also 
  stalls writers waiting behind it: disk writes or incremental syncing on slow storage, or a 
  replica that stops reading during full sync, potentially until repl-timeout. A fork child 
  encounters the same output delays without making writers wait for it to release their keys.
- **Entire transactions held up by pending keys**: Before executing MULTI/EXEC, Valkey checks 
  the transaction’s write keys and may block the client until the required serialization completes. 
  A dependency on one large or delayed key holds up the whole transaction.
- **Server-wide stalls during scripts**: If a running script writes a key that still requires 
  serialization—for example, an undeclared key or one accessed after switching databases—Valkey 
  may synchronously wait on the main thread until the snapshot thread releases it. 
  Unrelated clients cannot execute commands during that wait.
- **Less command capacity and longer saves**: Scanning the keyspace, copying values before writes, 
  feeding the background thread, and managing blocked clients consume CPU on the 
  same thread that serves application requests. That coordination adds overhead and can increase 
  both write latency and save duration.
- **Module changes required to avoid falling back to fork**: Module value serializers run on the 
  background thread while other module commands continue executing, so they must be thread-safe. 
  Modules must also handle write-mode key opens returning NULL when the saver holds a key. 
  Every loaded module must opt in; one that has not sends saves back to fork().
- **Large module indexes can defeat forkless saving**: Auxiliary module data is serialized on the 
  main thread before keyspace serialization begins. Large indexes saved through these callbacks 
  can therefore cause prolonged server pauses. The forkless contract requires auxiliary output to 
  stay small; moving per-key serializers to a background thread does not solve this problem.

Most of the bullets follow from the decision to snapshot inside the live address space, 
not from the rough edges of a first release.

## 3. Hybrid snapshot: cut where the data already wants to be cut

Forkless is the right answer for small values and the wrong one for big ones, and a typical
dataset has both: millions of small keys and a handful of big, busy ones. There is a third
option: keep `fork()` for exactly the values it is good at, and keep it away from everything else.

The *bytes* of a Redis process are dominated by a few big values; the *pages* are dominated by
millions of tiny things: key headers, short strings, listpacks, dict entries, hash-table buckets.
Those are also exactly the things that are cheap to serialize atomically: a listpack is one
allocation, and serializing it is one `memcpy`. The hybrid splits the dataset along that line:

- **Small.** Every key header, the keyspace hash tables, and every single-allocation value up to
  a size cap (4 KB by default): strings, and the listpack or intset encodings of lists, sets,
  zsets and hashes. They live in a dedicated jemalloc arena marked `MADV_DONTFORK`: the kernel
  does not map them into the child at all, and a scan thread in the parent serializes them.
- **Big.** Everything else: hash tables, skiplists, quicklists, streams, module types, anything
  above the cap. They stay in the normal arena and the forked child serializes them exactly as
  today, from its copy-on-write snapshot.

The child is still the single writer of the output. The scan thread sends it buffers of
pre-encoded small records on one pipe; for a big key it sends a copy of the key's header on a
second pipe, and the child follows the value pointer into its own snapshot. The output is an
ordinary RDB file.

**Consistency without blocked clients.** The scan thread walks the hash tables bucket by bucket
and publishes the window of buckets it is reading. What a write does depends on where its bucket
is:

- **Behind the window:** already saved. Just a write.
- **Ahead of it:** the main thread first serializes that one key (a bounded memcpy, or a header
  copy for a big value) and stamps it with the save's epoch so the scan skips it, then writes in
  place.
- **Inside it:** the main thread pulls the end of the window back to that bucket, which puts the
  bucket ahead. Only when the scan thread has already claimed that bucket does the write wait,
  and then only until the thread finishes the bucket it is reading.

No client is ever blocked. The most a write waits for is one bucket: its small values, each at
most the size cap, and a header copy per big key. In our 4 GB runs a save had 1 to 12 such waits,
the longest 30 microseconds; under a stress of maximum-rate SETs on 4 KB values the longest was
341 microseconds. The stamp is a 4-byte epoch at the end of the key object, which mostly fits in
allocator slack: about 1% more memory on our 4 GB datasets.

![One hybrid save in flight](../../docs/images/hybrid-snapshot-flow.png)

*Figure 1. One hybrid save in flight. Blue memory is the DONTFORK arena, never mapped in the
child; pink is forkable. Behind the window writes go in place. Inside it the scan reads the
fork-instant keys: small values are serialized by the scan thread onto the small pipe, big values
travel as header copies on the big pipe and the child serializes them from its own snapshot.
Ahead of the window the main thread emits kv9 and stamps it with the save's epoch before writing
in place. Keys deleted during the save still reach the file: the snapshot is the fork instant.
The figure predates the removal of the bucket overlay and still draws one ("dup", "tomb") for
writes inside the window; such a write now pulls the window back to its bucket or waits for that
one bucket.*

**What it buys.**

- **Against fork():** the stall shrinks to the page tables of the big values (1.6 ms instead of
  31-32 ms on 4 GB of small values), and copy-on-write for the small class is gone, since its
  pages are not in the child: 7 MB instead of 3.3 GB in the same save. What remains is fork's
  cost on big values actually written during the save.
- **Against forkless:** no blocked clients. A write waits at most for one bucket of small values,
  never for a big key to be serialized. No atomic-serialization requirement on hash tables or
  streams, and a runtime switch in both directions. The copy-before-write line sits where the
  encodings put it, not at 512-byte strings.
- **Against both:** module save callbacks still run in a child, single-threaded (section 5).

**Why the cut is natural, and why it can move.** Redis already switches encoding at a size
threshold: a hash is a listpack until it grows, then a hash table. The hybrid line follows that
transition, so no encoding had to change. And it is a knob: whenever a type gains a
snapshot-friendly encoding, that class moves to the arena side and its copy-on-write goes to
zero.

## 4. The keyspace itself stays out of the child

The pages a fork child copies most are not values. They are the key headers (every EXPIRE and
overwrite rewrites one, and a page holds dozens) and the keyspace hash tables (every insert,
delete and rehash step). That copy-on-write scales with the number of keys, not their size.

In the hybrid both live in the arena for every key, big or small. Share of allocated memory that
is never in the child, after loading each dataset:

| dataset | keys | allocated | in the arena | share |
|---|---|---|---|---|
| small values | 1.4 M | 302 MB | 299 MB | 99% |
| mixed | 1.2 M | 250 MB | 127 MB | 51% |
| big values | 24 | 255 MB | 0 MB | 0% |

The benefit tracks the number of keys: millions of keys with a few large values get most of it
even when most bytes are in the large values. Client reply buffers and a large replication
backlog are also rewritten during every save and read by no child; moving them into the arena is
planned and not yet measured.

## 5. What it asks of modules

Module values are always big-value class, so the forked child serializes them through `rdb_save`
exactly as today, single-threaded, with every module allocation mapped. Module commands keep
writing through WRITE-mode key handles; the handle lookup is what protects the key first.

The one new rule for save callbacks: the child has no keyspace, so they must serialize only the
value they are given and module-owned memory. A module with a data type, key metadata or a
persistence hook declares that with one option bit, `REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT`;
until it does, saves take the stock fork path and INFO names the module. In the child the
keyspace APIs refuse and log rather than fault. On the command side there are two corner rules:
do not keep reading a key through a READ handle after opening it for write, and do not hold a key
open across releasing the GIL.

The forkless contract asks more: a thread-safe `rdb_save` and a NULL-handle branch on every key
open, audited across the whole module. A module type could later opt in to the hybrid's
small-value class on the same terms, as a per-type choice rather than the price of admission.

## 6. Replication: the same child, a different socket

Full sync is the fork nobody schedules: it runs on the largest primaries, under live writes, and
is the usual source of the "memory doubled during sync" incident. Nothing in the hybrid is
specific to files. The child owns an output stream, so disk-based sync, diskless sync and Redis
8's rdb-channel sync all run through it. The snapshot is point in time at the fork instant, so
the replication offset and the wire protocol are untouched and any replica version can sync from
a hybrid primary.

Atomic slot migration uses the same machinery: its slot snapshot is a hybrid save over the
migrating slots only, and writes to every other slot are plain writes.

Fresh replica loading over the rdb channel while the primary takes 20k writes/s, 4 GB datasets
(stock Redis, the hybrid, Valkey's default fork-based sync):

| dataset | primary extra memory | fork stall | replica up after |
|---|---|---|---|
| small | stock 1.13-1.16 GB, hybrid 0.12 GB, Valkey 2.1 GB | 31 ms, 2 ms, 28 ms | 10-11 s, 10-11 s, 30 s |
| mixed | stock 1.24-1.27 GB, hybrid 0.62 GB, Valkey 2.2 GB | 33, 17, 30 | 13 s, 13-14 s, 31-33 s |
| mixed1m | stock 1.40-1.44 GB, hybrid 0.80 GB, Valkey 2.4-2.5 GB | 29, 14, 29 | 17 s, 17 s, 38-39 s |

Sync time is the replica's load time and the hybrid matches stock on it; what changes is what the
primary pays while it runs. Valkey's forkless full sync (from its open pull request) does hold
the primary to 1-13 MB, by splicing replicated commands into the RDB stream; it takes 36-50 s per
sync, needs a new capability on every replica, and delivers 92% of the offered writes on the
million-field hashes with a worst write near one second.

## 7. Benchmark

EC2 c7i.4xlarge, server on 4 physical cores, load generator on the other 4, dumps on tmpfs.
Datasets of about 4 GB, loaded from the same RDB for every configuration. Writes are uniform over
the keyspace and run before, during and after the save; two repeats per cell. "Extra" is peak
memory (parent RSS plus the child's private dirty pages) minus the parent's RSS before the save.

### Small values (4.1 GB, 18.9 M keys: 100-byte strings and 10-field listpack hashes)

| writes/s | config | save s | fork stall ms | extra MB | main CPU s | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|
| 20k | Redis (fork) | 34.8 | 31 | 2366 | 7.4 | 0.52 | 32.1 |
| 20k | hybrid | 32.1 | 1.6 | 8 | 6.7 | 0.54 | 2.3 |
| 20k | Valkey forkless | 45.8 | 0 | 8 | 17.5 | 3.48 | 6.9 |
| 50k | Redis (fork) | 35.4 | 32 | 3300 | 15.0 | 0.37 | 34.1 |
| 50k | hybrid | 30.8 | 1.6 | 7 | 12.9 | 0.38 | 3.9 |
| 50k | Valkey forkless | 43.8 | 0 | 21 | 27.3 | 1.36 | 5.2 |

To save 4 GB under 50k writes/s, stock Redis copies 3.3 GB and its fork stall is the worst write
of the run. The hybrid needs 7 MB more than it had, stalls for 1.6 ms, and finishes sooner.
Forkless also holds memory, but its save is 40% longer, its main thread burns twice the CPU, and
writes are 3-6x slower at p99.

### Mixed (4.0 GB, 19.5 M keys: 45% of bytes in small values, 55% in 9 KB hash-table hashes)

| writes/s | config | save s | fork stall ms | extra MB | main CPU s | achieved/s | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|---|
| 20k | Redis (fork) | 36.5 | 34 | 2341 | 8.6 | 19996 | 0.52 | 34.6 |
| 20k | hybrid | 20.1 | 17 | 770 | 5.4 | 20000 | 0.56 | 19.2 |
| 20k | Valkey forkless | 43.8 | 0 | 7 | 17.0 | 18842 (94%) | 7.67 | 14.8 |
| 50k | Redis (fork) | 38.8 | 36 | 3172 | 14.6 | 49986 | 0.42 | 37.2 |
| 50k | hybrid | 20.2 | 18 | 1346 | 9.3 | 49995 | 0.43 | 20.8 |
| 50k | Valkey forkless | 47.1 | 0 | 16 | 25.3 | 46132 (92%) | 13.19 | 18.3 |

This is where the trade-off is visible. The 9 KB hashes are hash tables, so they are fork-class
and pay copy-on-write when written: 0.8-1.3 GB for the hybrid against 2.3-3.2 GB for stock, with
the stall halved and the save half of stock's, because the scan thread and the child work in
parallel. Forkless pays nothing in memory for them, but its write p99 is 7.7-13 ms against
0.4-0.6 and it is the only configuration that cannot keep up. Keeping such hashes
listpack-encoded, or admitting small hash tables to the arena, would move this dataset toward the
small one's numbers; neither is measured yet.

### Hashes of a million fields (mixed1m: 19.2 M small keys plus 24 hashes of 1M fields)

| writes/s | config | save s | fork stall ms | extra MB | achieved/s | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|
| 20k | Redis (fork) | 44.4-46.0 | 29-30 | 2532-2573 | 19997 | 0.52 | 30-31 |
| 20k | hybrid | 21.9-25.2 | 15 | 875-939 | 19999 | 0.54 | 16 |
| 20k | Valkey forkless | 44.9-49.6 | 0 | 3 | 15269-15530 (77%) | 1.57 | 20,665-22,597 |
| 50k | Redis (fork) | 43.6-45.0 | 31 | 3256-3271 | 49990 | 0.34-0.60 | 32-33 |
| 50k | hybrid | 25.1-25.5 | 15 | 1552-1572 | 49998 | 0.46-0.63 | 18 |
| 50k | Valkey forkless | 45.3-49.5 | 0 | 8 | 37340-38458 (76%) | 1.41 | 22,335-23,892 |

The hybrid pays copy-on-write for the hashes alone, with half the stall and half the save time.
And forkless meets the value it cannot serialize atomically: a write that lands on the hash being
saved waits until the whole 90 MB hash is written, 20 to 24 seconds at worst. The p99 column hides it,
since the blocked writes are few; the achieved rate and the maximum do not. This is not a tuning
problem. It is what "serialize each key atomically" means when a key is a million fields.

On a dataset of only such big values (big1m) the hybrid and stock are the same save on every
column, as designed: nothing eligible, nothing gained, nothing lost. Forkless delivers 41-43% of
the offered rate there, with a worst write of 34 seconds.

**One core.** With the server pinned to a single vCPU the scan thread and the child take turns,
so the hybrid's save-time win is gone and write p99 pays one to two milliseconds for sharing the
core. Memory and the stall are still half of stock's, because neither depends on core count.
Forkless delivers 88-89% of the offered rate and stalls writers for more than half the save.

**Steady state.** With the feature on and no save running, the instruction count per SET is
+0.01% and per GET +0.9% (callgrind).

## 8. Turning it on

```
redis-server --hybrid-snapshot yes      # or "hybrid-snapshot yes" in redis.conf
redis-cli BGSAVE
redis-cli INFO persistence | grep hybrid_snapshot_
redis-cli INFO memory | grep allocator_allocated_hybrid_arena
```

One switch, turned on at startup, so every header and small value is placed for it from the
first key. `CONFIG SET hybrid-snapshot no` turns it off at runtime (refused only while a child is
running): the next save is an ordinary fork save, and it stays off until restart.
`rdb_bgsave_in_progress`, `rdb_last_bgsave_status` and `stop-writes-on-bgsave-error` behave as
before, since a child still writes the RDB. Three knobs:

- `hybrid-snapshot-small-max-bytes` (4 KB): the size line within the eligible encodings.
- `hybrid-snapshot-max-retained-bytes` (256 MB): bounds the records the main thread has
  serialized ahead of the scan and still holds for the child. Past it the hybrid save is aborted
  and a save to a file runs once more as a stock fork save.
- `hybrid-snapshot-max-queued-bytes` (100 MB): bounds the records queued while the child is busy
  with a large value; past it the scan thread waits.

`allocator_allocated_hybrid_arena` tells you, before any save, how much of your dataset the child
will never see.

## 9. Where it stands

A proof of concept on a branch, measured at 4 GB on one host type. Before extrapolating:

- **Platform.** The arena needs 64-bit Linux with jemalloc; elsewhere `hybrid-snapshot yes` is
  refused.
- **Covered.** BGSAVE, AOF rewrite in both base-file formats, disk-based and diskless full sync,
  and the slot snapshot of an atomic slot migration all run through the hybrid, in standalone and
  cluster mode. Functions-only transfers still fork the stock child.
- **Flushes.** FLUSHALL ends a hybrid save, as stock kills its child there. FLUSHDB and SWAPDB
  keep it running: the save finishes with the fork-instant data.
- **Long scripts.** The scan waits while a script or EXEC that touches the keyspace runs, so the
  save ends about one script-length later, and the script serializes every not-yet-saved key it
  writes (11-25% slower for a script writing millions of keys).
- **Modules.** The opt-in flag is implemented and the bundled modules declare it; JSON and Search
  have not been rebuilt with it yet, so a server loading them saves through the stock child.
- **Untuned.** The 4 KB cap and the encoding thresholds that feed it; the per-key epoch costs
  about 1% of memory. Slot migration is not yet measured at scale.

## 10. Conclusion

Fork-based snapshots are the right tool for large values, module types and every encoding that
was never designed to be read while written. Their cost is applying the same mechanism to
millions of tiny objects where it is pure overhead. Forkless fixes that overhead by moving the
work to the main thread, and inherits blocked clients, big-value stalls and a heavier module
contract in return. It also fixes it for the RDB save alone: AOF rewrite and slot migration still
fork the same dataset.

The hybrid takes the split Redis's own encodings already suggest. Small values and all the
metadata around them stay out of the child and stream from a scan thread with no blocked clients;
everything else forks as before. On small-value data the copy-on-write and the stall are gone; on
mixed data they are halved; on big-value data nothing changes.

| | fork() | Valkey forkless | hybrid |
|---|---|---|---|
| Peak memory during a save | up to 2x: 7.3 GB to save 4 GB at 50k writes/s | baseline | baseline plus copy-on-write on written big values: 4.0 GB for the same save |
| Main-thread pause at start | page-table copy: 29-36 ms on 4 GB | none | page tables of big values only: 1.6 ms on 4 GB of small values |
| Writes during a save | a page fault per first-written page | first writer of a non-string key blocked until the save thread returns it; 20-35 s on 1M-field hashes | microseconds per first write to a key; no blocked clients, at most a wait for one bucket |
| Main-thread CPU during a save | none | the whole coordination: 1.6-2.7x | written keys only: at or below fork |
| Big values | copy-on-write per page | client blocked | as fork |
| A slow disk or replica stalls | the child | the save thread and every client blocked behind it | the child |
| Modules | transparent | opt in; thread-safe serializers; NULL-handle branches | opt in; save callbacks must not read the keyspace |
| Full sync | copy-on-write plus the stream buffer | commands spliced into the RDB; new capability on every replica | stock protocol: 0.1-0.8 GB extra against stock's 1.1-1.4 GB, same sync time |
| AOF rewrite, slot migration | fork | fork, full copy-on-write | hybrid for both |
| Per-key state | none | an 8-byte field, fixed at startup | a 4-byte epoch, mostly in allocator slack |
| Switching | n/a | per-key field at startup; method at runtime | runtime |
