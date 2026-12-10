# Hybrid snapshot benchmarks: save time, peak memory, idle vs traffic, item size (runs 4-5 vs 0c1c74706; run 6 vs upstream 0d6266f2d and Valkey; run 7 vs the teammate's forkless-hybrid POC; run 8 = run 7 on a single core; run 9 = new traffic generator, hot set, vs the teammate's hybrid; run 10 = the same on a c7i.4xlarge with interleaved configurations; run 11 = mixed, our hybrid vs Valkey forkless on the c7i.4xlarge)

Date: 2026-09-21. Tool: `utils/snap-bench/bench.py` driven by `run.sh` (this directory).

## Setup

| | |
|---|---|
| stock | `0c1c74706` (merge base of this branch, upstream unstable), plain build, `/tmp/redis-base` worktree |
| hybrid | branch `snapshot-hybrid-bgsave` (commit with the benchmark), plain build, `--hybrid-snapshot yes` |
| common flags | `save "" appendonly no activedefrag no disable-thp yes io-threads 1 latency-monitor-threshold 5 jemalloc-bg-thread yes`, dump dir on tmpfs (`/dev/shm`) so save time does not measure disk writeback |
| host | i7-1260P (4P+8E, 16 threads), 31 GB RAM, kernel 6.8, governor powersave, THP madvise, 2 GB swap partly in use; server pinned to CPUs 0-7, memtier and harness to 8-15 |
| reps | 2 per cell, medians reported with [min-max] |

Datasets (each about 250-300 MB `used_memory`, under the 400 MB budget):

| name | contents | class under hybrid |
|---|---|---|
| small | 1.2 M strings x 100 B, 200 k listpack hashes (10 x 40 B) | all SNAP_NOFORK (arena) |
| mixed | 800 k strings x 50 B, 200 k 1-element lists, 200 k 1-element sets, 16 k hashtable hashes (64 x 96 B, about 9 KB) | 45% of bytes NOFORK, 55% in 1.3% big keys (FORK) |
| big | 22 hashtable hashes x 100 k fields x 64 B (about 10 MB each), 2 zsets x 300 k | all SNAP_FORK |
| big-grow | same data as big; the traffic inserts random fields/members instead of overwriting one field | all SNAP_FORK |

Traffic: memtier same-size in-place writes (SET / HSET f0 / LSET 0 / SADD / ZADD existing member) at 20k and 50k ops/s total, spread over the dataset's key classes by the bytes each class occupies, started 3 s before BGSAVE and kept running past its end; a 5 ms PING probe runs throughout.

Metrics: `save s` = BGSAVE issued until `rdb_bgsave_in_progress` and `snap_save_in_progress` are 0. `extra mem peak` = max over 100 ms samples of (server RssAnon+VmSwap growth since just before the save) + (fork child Private_Dirty). `abs peak` = server RssAnon + child Private_Dirty. `rdb_last_cow` = the child's own CoW report. CPU seconds from /proc for the main thread, the other threads (the hybrid scan thread) and the child. Latency events from `LATENCY LATEST`.

## Results

Raw: `results.csv` (baseline rows from run 4, hybrid rows from run 5, both on tmpfs with plain builds). Medians of 2 reps, [min-max].

| dataset | rate | config | n | save s | fork ms | extra mem peak MB | parent growth MB | child dirty MB | abs peak MB | rdb_last_cow MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load ops/s | load p99 ms | load max ms | stall s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| big | 0 | base | 2 | 1.46 [1.41-1.51] | 5.585 [5.22-5.95] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 262 [262-262] | 1 [1-1] | 0.06 [0.06-0.06] | 0.005 [0-0.01] | 1.38 [1.36-1.4] | 0.528 [0.429-0.627] | 3.9905 [1.533-6.448] | - | - | - | - |
| big | 0 | hybrid | 2 | 1.44 [1.43-1.45] | 5.895 [5.28-6.51] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 289 [289-289] | 1 [1-1] | 0.055 [0.05-0.06] | 0.01 [0-0.02] | 1.36 [1.35-1.37] | 0.7095 [0.522-0.897] | 5.223 [4.003-6.443] | - | - | - | - |
| big | 20000 | base | 2 | 1.495 [1.47-1.52] | 5.235 [5.14-5.33] | 1.5 [1-2] | 0 [0-0] | 1.5 [1-2] | 258.5 [254-263] | 1.5 [1-2] | 0.445 [0.44-0.45] | 0.01 [0.01-0.01] | 1.4 [1.39-1.41] | 0.3815 [0.356-0.407] | 2.3745 [1.076-3.673] | 19746.5 [19697-19796] | 0.459 [0.455-0.463] | 5.727 [5.695-5.759] | 0 [0-0] |
| big | 20000 | hybrid | 2 | 1.48 [1.41-1.55] | 5.455 [5.16-5.75] | 1.5 [1-2] | 0 [0-0] | 2 [2-2] | 285.5 [281-290] | 2 [2-2] | 0.47 [0.47-0.47] | -0.005 [-0.02-0.01] | 1.375 [1.29-1.46] | 0.3985 [0.373-0.424] | 3.5535 [0.783-6.324] | 19746 [19698-19794] | 0.475 [0.471-0.479] | 6.047 [5.727-6.367] | 0 [0-0] |
| big | 50000 | base | 2 | 1.57 [1.51-1.63] | 3.44 [2.78-4.1] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 251 [251-251] | 1 [1-1] | 0.68 [0.67-0.69] | 0 [0-0] | 1.485 [1.4-1.57] | 0.336 [0.313-0.359] | 0.4225 [0.377-0.468] | 49391 [49389-49393] | 0.215 [0.191-0.239] | 3.751 [3.087-4.415] | 0 [0-0] |
| big | 50000 | hybrid | 2 | 1.47 [1.45-1.49] | 3.875 [3.75-4] | 2 [2-2] | 0 [0-0] | 2 [2-2] | 279 [279-279] | 2 [2-2] | 0.685 [0.67-0.7] | 0.005 [0-0.01] | 1.385 [1.38-1.39] | 0.3375 [0.332-0.343] | 3.51 [2.671-4.349] | 49392 [49391-49393] | 0.227 [0.207-0.247] | 3.703 [3.023-4.383] | 0 [0-0] |
| big-grow | 0 | base | 2 | 1.465 [1.42-1.51] | 4.595 [4.09-5.1] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 262 [262-262] | 1 [1-1] | 0.06 [0.06-0.06] | -0.01 [-0.01--0.01] | 1.39 [1.38-1.4] | 0.542 [0.465-0.619] | 3.947 [3.718-4.176] | - | - | - | - |
| big-grow | 0 | hybrid | 2 | 1.47 [1.43-1.51] | 5.77 [5.05-6.49] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 289 [289-289] | 1 [1-1] | 0.065 [0.06-0.07] | 0 [0-0] | 1.385 [1.37-1.4] | 0.7965 [0.528-1.065] | 4.554 [2.409-6.699] | - | - | - | - |
| big-grow | 20000 | base | 2 | 1.515 [1.45-1.58] | 5.305 [4.41-6.2] | 12 [12-12] | 1 [1-1] | 12 [12-12] | 272.5 [270-275] | 4 [4-4] | 0.485 [0.47-0.5] | -0.005 [-0.01-0] | 1.435 [1.39-1.48] | 0.3895 [0.356-0.423] | 3.1115 [0.594-5.629] | 19749.5 [19704-19795] | 0.451 [0.447-0.455] | 5.455 [4.639-6.271] | 0 [0-0] |
| big-grow | 20000 | hybrid | 2 | 1.605 [1.53-1.68] | 3.975 [3.66-4.29] | 10.5 [9-12] | 0.5 [0-1] | 13 [12-14] | 300 [298-302] | 4.5 [4-5] | 0.5 [0.49-0.51] | 0 [0-0] | 1.48 [1.41-1.55] | 0.411 [0.36-0.462] | 0.6875 [0.383-0.992] | 19710 [19697-19723] | 0.415 [0.367-0.463] | 4.295 [3.983-4.607] | 0 [0-0] |
| big-grow | 50000 | base | 2 | 1.735 [1.72-1.75] | 3.52 [3.18-3.86] | 15 [15-15] | 1 [1-1] | 15 [15-15] | 280.5 [278-283] | 6 [6-6] | 0.765 [0.75-0.78] | 0 [-0.01-0.01] | 1.675 [1.65-1.7] | 0.3755 [0.37-0.381] | 0.5195 [0.447-0.592] | 49148 [49096-49200] | 0.235 [0.231-0.239] | 3.359 [3.247-3.471] | 0 [0-0] |
| big-grow | 50000 | hybrid | 2 | 1.88 [1.84-1.92] | 4.855 [4.37-5.34] | 15.5 [15-16] | 1 [1-1] | 15 [15-15] | 308 [305-311] | 6 [6-6] | 0.855 [0.79-0.92] | -0.01 [-0.01--0.01] | 1.77 [1.75-1.79] | 0.346 [0.334-0.358] | 3.778 [3.054-4.502] | 49228 [49094-49362] | 0.199 [0.175-0.223] | 4.439 [2.991-5.887] | 0 [0-0] |
| mixed | 0 | base | 2 | 1.635 [1.62-1.65] | 4.34 [3.02-5.66] | 2 [2-2] | 0 [0-0] | 5 [2-8] | 263 [260-266] | 5 [2-8] | 0.06 [0.06-0.06] | 0.02 [0.02-0.02] | 1.515 [1.48-1.55] | 1.0015 [0.986-1.017] | 2.03 [1.811-2.249] | - | - | - | - |
| mixed | 0 | hybrid | 2 | 1.01 [0.99-1.03] | 3.27 [3.26-3.28] | 2 [2-2] | 1 [1-1] | 1 [1-1] | 279 [276-282] | 1 [1-1] | 0.06 [0.06-0.06] | 0.915 [0.91-0.92] | 0.795 [0.78-0.81] | 0.945 [0.888-1.002] | 3.8025 [3.678-3.927] | - | - | - | - |
| mixed | 20000 | base | 2 | 1.69 [1.68-1.7] | 4.695 [4-5.39] | 99.5 [98-101] | 0 [0-0] | 99.5 [98-101] | 350.5 [349-352] | 102 [101-103] | 0.565 [0.56-0.57] | 0.005 [0-0.01] | 1.58 [1.56-1.6] | 0.326 [0.295-0.357] | 3.093 [1.531-4.655] | 19709.5 [19709-19710] | 0.267 [0.263-0.271] | 4.607 [3.391-5.823] | 0 [0-0] |
| mixed | 20000 | hybrid | 2 | 1.055 [1.03-1.08] | 2.57 [2.47-2.67] | 35.5 [35-36] | 0.5 [0-1] | 35 [35-35] | 303 [303-303] | 37 [36-38] | 0.475 [0.46-0.49] | 0.965 [0.94-0.99] | 0.875 [0.87-0.88] | 0.4455 [0.371-0.52] | 7.585 [7.29-7.88] | 19709 [19709-19709] | 0.295 [0.295-0.295] | 5.951 [3.903-7.999] | 0 [0-0] |
| mixed | 50000 | base | 2 | 1.715 [1.69-1.74] | 3.9 [3.16-4.64] | 141.5 [141-142] | 0 [0-0] | 141.5 [141-142] | 393 [392-394] | 142 [142-142] | 0.91 [0.87-0.95] | 0 [-0.01-0.01] | 1.62 [1.6-1.64] | 0.313 [0.272-0.354] | 2.971 [2.721-3.221] | 49301.5 [49299-49304] | 0.255 [0.175-0.335] | 4.247 [3.407-5.087] | 0 [0-0] |
| mixed | 50000 | hybrid | 2 | 1.075 [1.06-1.09] | 2.545 [2.18-2.91] | 57 [56-58] | 2 [2-2] | 55 [54-56] | 325.5 [324-327] | 56.5 [56-57] | 0.715 [0.69-0.74] | 0.985 [0.96-1.01] | 0.85 [0.83-0.87] | 0.2935 [0.288-0.299] | 12.355 [11.164-13.546] | 49298.5 [49292-49305] | 0.275 [0.223-0.327] | 15.455 [12.991-17.919] | 0 [0-0] |
| small | 0 | base | 2 | 1.655 [1.63-1.68] | 6.025 [5.91-6.14] | 2 [2-2] | 0 [0-0] | 4 [2-6] | 307 [301-313] | 4 [2-6] | 0.055 [0.05-0.06] | 0 [0-0] | 1.54 [1.52-1.56] | 0.7235 [0.641-0.806] | 4.503 [3.575-5.431] | - | - | - | - |
| small | 0 | hybrid | 2 | 1.475 [1.44-1.51] | 0.785 [0.78-0.79] | 1.5 [1-2] | 0.5 [0-1] | 1 [1-1] | 311 [309-313] | 1 [1-1] | 0.055 [0.04-0.07] | 1.38 [1.36-1.4] | 0.23 [0.23-0.23] | 0.788 [0.559-1.017] | 1.289 [1.166-1.412] | - | - | - | - |
| small | 20000 | base | 2 | 1.61 [1.52-1.7] | 5.46 [4.78-6.14] | 128 [125-131] | 0 [0-0] | 128 [125-131] | 427 [424-430] | 132 [129-135] | 0.55 [0.5-0.6] | 0 [-0.01-0.01] | 1.53 [1.47-1.59] | 0.382 [0.282-0.482] | 1.4765 [1.283-1.67] | 19747 [19745-19749] | 0.351 [0.351-0.351] | 4.679 [2.735-6.623] | 0 [0-0] |
| small | 20000 | hybrid | 2 | 1.48 [1.45-1.51] | 0.58 [0.49-0.67] | 9 [7-11] | 4.5 [1-8] | 4.5 [3-6] | 312.5 [311-314] | 6 [6-6] | 0.5 [0.48-0.52] | 1.41 [1.41-1.41] | 0.23 [0.22-0.24] | 0.407 [0.384-0.43] | 13.683 [11.695-15.671] | 19746.5 [19746-19747] | 0.379 [0.375-0.383] | 4.535 [4.015-5.055] | 0 [0-0] |
| small | 50000 | base | 2 | 1.625 [1.59-1.66] | 5.12 [5.03-5.21] | 209.5 [207-212] | 0 [0-0] | 209.5 [207-212] | 508.5 [506-511] | 209.5 [207-212] | 0.865 [0.83-0.9] | 0 [0-0] | 1.545 [1.5-1.59] | 0.2915 [0.29-0.293] | 2.9265 [2.558-3.295] | 49393 [49393-49393] | 0.243 [0.231-0.255] | 4.535 [3.631-5.439] | 0 [0-0] |
| small | 50000 | hybrid | 2 | 1.515 [1.5-1.53] | 0.62 [0.5-0.74] | 13.5 [7-20] | 9 [1-17] | 4.5 [3-6] | 324.5 [323-326] | 6 [6-6] | 0.805 [0.79-0.82] | 1.43 [1.41-1.45] | 0.235 [0.23-0.24] | 0.3305 [0.329-0.332] | 31.1455 [30.982-31.309] | 49317 [49314-49320] | 0.243 [0.231-0.255] | 30.143 [29.951-30.335] | 0 [0-0] |

### (1) Time to BGSAVE

| dataset | stock idle | hybrid idle | stock @50k writes/s | hybrid @50k |
|---|---|---|---|---|
| small | 1.66 s | 1.48 s (-11%) | 1.63 s | 1.52 s |
| mixed | 1.64 s | 1.01 s (-38%) | 1.72 s | 1.08 s |
| big | 1.46 s | 1.44 s | 1.57 s | 1.47 s |
| big-grow | 1.47 s | 1.47 s | 1.74 s | 1.88 s (+8%) |

The hybrid save is never slower than stock except big-grow at 50k inserts/s (+8%, within the
spread of that cell). On mixed it is 38% faster because serialization is split between the scan
thread (small keys, about 0.95 s CPU) and the child (big hashes, about 0.85 s CPU) and the two run
concurrently; stock does all 1.6 s in one child. On small the scan thread does all the work
(1.4 s CPU) and the child only writes (0.23 s); the gain is the missing page-table copy and the
child's own startup cost. On big everything goes through the child, as in stock.

Fork stall (`latest_fork_usec`): small 6.0 ms -> 0.6-0.8 ms (the child inherits no keyspace
tables and no small values), mixed 4.3 -> 2.6-3.3 ms, big unchanged (4-6 ms: the page tables of
the big values dominate).

### (2) Maximum memory consumed during BGSAVE

`extra mem peak` = parent RSS growth + child private (copy-on-write) pages, sampled every 100 ms.

| dataset, write rate | stock | hybrid | ratio |
|---|---|---|---|
| small, idle | 2 MB | 1.5 MB | - |
| small, 20k/s | 128 MB | 9 MB | 14x |
| small, 50k/s | 210 MB | 13.5 MB | 15x |
| mixed, 20k/s | 100 MB | 36 MB | 2.8x |
| mixed, 50k/s | 142 MB | 57 MB | 2.5x |
| big, any rate | 1-2 MB | 1-2 MB | 1x |
| big-grow, 20k/s | 12 MB | 10.5 MB | 1x |
| big-grow, 50k/s | 15 MB | 15.5 MB | 1x |

Absolute peak (server RSS + child private pages) on small at 50k writes/s: 509 MB stock vs
325 MB hybrid on a 299 MB dataset. The hybrid's remaining extra memory is split between the parent
(overlay clones of the keys written during the save, 4-9 MB, bounded by
`hybrid-snapshot-max-retained-bytes`) and the child (4-6 MB of its own pages). On mixed the residual
35-55 MB is the hashtable hashes, which stay SNAP_FORK and CoW in the child exactly as in stock:
the design removes small-value, header and table CoW, not big-value CoW.

At rest the hybrid server's RSS is a few MB higher (arena metadata: about 5 MB in a fresh
process) and, after a workload shift from a small-key dataset to a big-key dataset in the same
process, 17-27 MB higher (memory freed in the arena is not reusable for values of the other class
and its dirty pages decay slowly). Two contributors were fixed during this benchmark (see below).

### (3) Traffic vs idle

Stock's extra memory grows with the write rate (small: 2 -> 128 -> 210 MB at 0 / 20k / 50k
writes/s); hybrid stays nearly flat (1.5 -> 9 -> 13.5 MB). Save time does not change with traffic
for either. Throughput: both sustain the offered 20k and 50k ops/s with no stalled seconds.

Latency: stock's worst PING during a save is the fork (5-6 ms). Hybrid removes that on small
datasets (0.6 ms) but adds one main-thread event, the overlay merge when a slot's scan completes:
`hybrid-merge` 12-16 ms (small, 20k/s), 31-35 ms (small, 50k/s), 8 ms and 12-18 ms (mixed). It is
proportional to the number of keys written during the save (standalone has one slot per db, so
one merge of the whole write set) and does not occur on big datasets. p99 latencies are equal.

### (4) Small vs mixed vs big items

| | small (all SNAP_NOFORK) | mixed (45% bytes NOFORK) | big (all SNAP_FORK) |
|---|---|---|---|
| save time | -11% | -38% | equal |
| extra memory under writes | 14-15x lower | 2.5-2.8x lower | equal |
| fork stall | 8-10x lower | 1.3-1.7x lower | equal |
| worst PING | 13-31 ms merge vs 5 ms fork | 8-18 ms merge vs 5 ms fork | equal (fork 5 ms) |
| CPU | moved from child to scan thread, total equal | split thread/child, total equal | equal |

The benefit scales with the share of writes (not bytes) that hit SNAP_NOFORK keys; a big-item-only
dataset behaves exactly like stock.

## Anomalies found while benchmarking, and what was done

1. The hybrid binary was first built with `-DDEBUG_ASSERTIONS -DREDIS_TEST` (the test build): that
   made HSET inserts into 100k-field hashes 3x more expensive on the main thread (7.6 s save under
   50k inserts/s vs 1.9 s). Rebuilt with plain flags; every number above is from plain builds.
2. Save times had 6-12 s outliers on both binaries when the dump went to disk (writeback of the
   previous 250-300 MB dump). Dump directory moved to tmpfs.
3. The hybrid child did not `dismissObject` values after writing them, so parent inserts into big
   hashes left it 27 MB of private pages vs 12 MB for stock. Fixed in `snapSaveChildWrite`; now equal.
4. After FLUSHALL the hybrid server kept 30 MB more resident than stock: about 1 MB of regions in the
   main thread's explicit arena tcache pinned 30 MB of slabs that `arena.purge` cannot release.
   `jemalloc_purge()` now flushes that tcache first; resident memory after FLUSHALL matches stock.

## Caveats

Laptop-class host (governor powersave, turbo on), 2 reps, datasets of 250-300 MB so saves last
1-2 s; the memory ratios are robust across reps, the save-time differences below 10% are not.
Traffic is same-size in-place writes (or inserts for big-grow) with uniform key choice; skewed
workloads concentrate CoW on fewer pages and favour stock less than this. Production-shaped data
(as in the sibling branch's t083 measurements) is the next step.

## Addendum: per-key scan generation (kvBits.save_gen), 2026-09-21

With the 3-bit generation mark, a write to a key the scan thread has already
serialized is applied in place instead of being cloned into the overlay. Hybrid
cells rerun on tmpfs with the plain build (`/tmp/snap-bench6.csv`), medians of 2;
the "before" column is the clone-everything hybrid from the main table.

| dataset, rate | save s | extra mem MB | parent growth MB | retained peak MB | worst PING ms (merge) |
|---|---|---|---|---|---|
| small, 20k/s | 1.48 -> 1.58 | 9.0 -> 6.0 | 4.5 -> 2.0 | 7.6 -> 4.0 | 13.7 -> 6.7 |
| small, 50k/s | 1.52 -> 1.52 | 13.5 -> 9.0 | 9.0 -> 4.5 | 18.5 -> 10.0 | 31.1 -> 19.0 |
| mixed, 20k/s | 1.06 -> 1.08 | 35.5 -> 38.0 | 0.5 -> 1.5 | 0.9 -> 0.5 | 7.6 -> 3.1 |
| mixed, 50k/s | 1.08 -> 1.10 | 57.0 -> 58.5 | 2.0 -> 2.0 | 2.0 -> 1.2 | 12.4 -> 12.1 |

As expected for uniform writes during a linear scan, about half of the writes
now bypass the overlay: retained bytes, parent growth and the merge spike all
drop by roughly half on the small dataset. The mixed dataset's extra memory is
dominated by the SNAP_FORK hashes' CoW in the child, which the marks do not
touch. The remaining merge spike is proportional to the keys written before the
scan reached them; bounding it needs an incremental merge.


## Run 6 (2026-09-22): serialize-before-write hybrid vs upstream vs Valkey fork and forkless

Branch commit `3da2cd28a` (bucket window + main-thread emission, spec 11.z; the
frozen-dict overlay only holds keys written while their bucket was inside the
scan thread's window). Same tool, same host, same flags and datasets as above,
tmpfs, plain builds, medians of 2 reps with [min-max]. Raw rows appended to
`results.csv` (ts 2026-09-22).

| config | binary |
|---|---|
| up | redis upstream `0d6266f2d` (the branch's merge base), `/tmp/redis-up` |
| hybrid | this branch at `3da2cd28a`, `--hybrid-snapshot yes` |
| valkey-fork | `~/git/valkey` unstable `06d35aca6`, default fork-based BGSAVE |
| valkey-forkless | same binary, `--forkless-infrastructure-enabled yes --bgsave-default-method forkless` (Valkey serializes on the main thread, no child) |

Valkey's `used_memory` for the same datasets is about 10% lower (270 vs 299 MB
on small, 220 vs 254 MB on big), so its save time is for slightly less data.

| dataset | rate | config | n | save s | fork ms | extra mem peak MB | parent growth MB | child dirty MB | abs peak MB | rdb_last_cow MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load ops/s | load p99 ms | load max ms | stall s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| big | 0 | hybrid | 2 | 1.45 [1.43-1.47] | 6.005 [5.54-6.47] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 273 [273-273] | 1 [1-1] | 0.065 [0.06-0.07] | -0.005 [-0.01-0] | 1.33 [1.33-1.33] | 0.815 [0.695-0.935] | 4.3845 [4.11-4.659] | - | - | - | - |
| big | 0 | up | 2 | 1.465 [1.42-1.51] | 5.805 [5.21-6.4] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 262 [262-262] | 1 [1-1] | 0.065 [0.06-0.07] | -0.01 [-0.01--0.01] | 1.38 [1.37-1.39] | 0.514 [0.416-0.612] | 4.971 [4.67-5.272] | - | - | - | - |
| big | 0 | valkey-fork | 2 | 1.46 [1.43-1.49] | 5.85 [5.66-6.04] | 2.5 [1-4] | 0 [0-0] | 13 [1-25] | 250 [238-262] | 13 [1-25] | 0.065 [0.06-0.07] | 0.005 [0-0.01] | 1.35 [1.31-1.39] | 0.8445 [0.69-0.999] | 6.4995 [4.608-8.391] | - | - | - | - |
| big | 0 | valkey-forkless | 2 | 1.57 [1.55-1.59] | 0 [0-0] | 0.5 [0-1] | 0.5 [0-1] | 0 [0-0] | 242.5 [238-247] | 0 [0-0] | 0.07 [0.07-0.07] | 1.365 [1.35-1.38] | 0 [0-0] | 1.125 [1.012-1.238] | 1.2525 [1.148-1.357] | - | - | - | - |
| big | 20000 | hybrid | 2 | 1.495 [1.48-1.51] | 4.53 [3.62-5.44] | 2 [2-2] | 0 [0-0] | 2 [2-2] | 269.5 [265-274] | 2 [2-2] | 0.44 [0.42-0.46] | 0.005 [0-0.01] | 1.425 [1.4-1.45] | 0.349 [0.293-0.405] | 4.41 [4.114-4.706] | 19660 [19623-19697] | 0.371 [0.327-0.415] | 5.135 [4.255-6.015] | 0 [0-0] |
| big | 20000 | up | 2 | 1.45 [1.43-1.47] | 4.445 [3.64-5.25] | 1.5 [1-2] | 0 [0-0] | 1.5 [1-2] | 259 [255-263] | 1.5 [1-2] | 0.455 [0.45-0.46] | 0.005 [0-0.01] | 1.385 [1.38-1.39] | 0.3655 [0.314-0.417] | 4.342 [3.26-5.424] | 19659.5 [19623-19696] | 0.383 [0.311-0.455] | 4.783 [3.935-5.631] | 0 [0-0] |
| big | 20000 | valkey-fork | 2 | 1.535 [1.53-1.54] | 3.995 [3.34-4.65] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 235 [235-235] | 1 [1-1] | 0.475 [0.46-0.49] | 0.005 [0-0.01] | 1.435 [1.43-1.44] | 0.363 [0.347-0.379] | 1.902 [1.897-1.907] | 19707 [19706-19708] | 0.323 [0.279-0.367] | 4.007 [2.927-5.087] | 0 [0-0] |
| big | 20000 | valkey-forkless | 2 | 1.53 [1.52-1.54] | 0 [0-0] | 0.5 [0-1] | 0.5 [0-1] | 0 [0-0] | 235 [235-235] | 0 [0-0] | 0.35 [0.35-0.35] | 1.33 [1.33-1.33] | 0 [0-0] | 0.419 [0.416-0.422] | 0.5995 [0.577-0.622] | 17779 [17778-17780] | 0.387 [0.383-0.391] | 1257.47 [1196.03-1318.91] | 1 [1-1] |
| big | 50000 | hybrid | 2 | 1.47 [1.45-1.49] | 3.785 [3.65-3.92] | 2 [2-2] | 0 [0-0] | 2 [2-2] | 263 [263-263] | 2 [2-2] | 0.68 [0.67-0.69] | -0.01 [-0.01--0.01] | 1.39 [1.39-1.39] | 0.3555 [0.339-0.372] | 1.8905 [1.076-2.705] | 49286 [49278-49294] | 0.231 [0.223-0.239] | 5.263 [4.415-6.111] | 0 [0-0] |
| big | 50000 | up | 2 | 1.56 [1.49-1.63] | 3.855 [3.82-3.89] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 251 [251-251] | 1 [1-1] | 0.75 [0.69-0.81] | 0 [0-0] | 1.47 [1.39-1.55] | 0.304 [0.292-0.316] | 0.3625 [0.358-0.367] | 49294.5 [49294-49295] | 0.243 [0.239-0.247] | 4.223 [4.191-4.255] | 0 [0-0] |
| big | 50000 | valkey-fork | 2 | 1.42 [1.41-1.43] | 3.75 [3.6-3.9] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 235 [235-235] | 1 [1-1] | 0.67 [0.65-0.69] | 0 [-0.01-0.01] | 1.36 [1.33-1.39] | 0.36 [0.359-0.361] | 2.566 [1.767-3.365] | 49099.5 [49098-49101] | 0.287 [0.287-0.287] | 3.447 [2.975-3.919] | 0 [0-0] |
| big | 50000 | valkey-forkless | 2 | 1.595 [1.55-1.64] | 0 [0-0] | 0.5 [0-1] | 0.5 [0-1] | 0 [0-0] | 235 [235-235] | 0 [0-0] | 0.41 [0.41-0.41] | 1.39 [1.35-1.43] | 0 [0-0] | 0.4165 [0.387-0.446] | 1.741 [0.407-3.075] | 44068.5 [43919-44218] | 0.287 [0.287-0.287] | 1318.91 [1277.95-1359.87] | 1 [1-1] |
| big-grow | 0 | hybrid | 2 | 1.52 [1.51-1.53] | 5.8 [5.37-6.23] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 273 [273-273] | 1 [1-1] | 0.065 [0.06-0.07] | -0.005 [-0.01-0] | 1.41 [1.39-1.43] | 0.688 [0.547-0.829] | 2.782 [1.281-4.283] | - | - | - | - |
| big-grow | 0 | up | 2 | 1.52 [1.51-1.53] | 5.71 [5.24-6.18] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 262 [262-262] | 1 [1-1] | 0.06 [0.06-0.06] | 0.005 [0-0.01] | 1.41 [1.39-1.43] | 0.82 [0.798-0.842] | 4.1355 [1.532-6.739] | - | - | - | - |
| big-grow | 0 | valkey-fork | 2 | 1.45 [1.43-1.47] | 5.52 [5.03-6.01] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 232 [232-232] | 1 [1-1] | 0.065 [0.06-0.07] | 0 [0-0] | 1.35 [1.32-1.38] | 0.6705 [0.519-0.822] | 4.711 [3.622-5.8] | - | - | - | - |
| big-grow | 0 | valkey-forkless | 2 | 1.59 [1.59-1.59] | 0 [0-0] | 0.5 [0-1] | 0.5 [0-1] | 0 [0-0] | 231 [231-231] | 0 [0-0] | 0.075 [0.07-0.08] | 1.385 [1.37-1.4] | 0 [0-0] | 1.099 [1.07-1.128] | 2.8975 [2.871-2.924] | - | - | - | - |
| big-grow | 20000 | hybrid | 2 | 1.58 [1.56-1.6] | 5.1 [4.21-5.99] | 12.5 [12-13] | 0.5 [0-1] | 12 [12-12] | 284 [282-286] | 3 [3-3] | 0.515 [0.51-0.52] | 0 [-0.01-0.01] | 1.495 [1.49-1.5] | 0.459 [0.394-0.524] | 4.606 [2.648-6.564] | 19747.5 [19699-19796] | 0.463 [0.463-0.463] | 5.663 [4.639-6.687] | 0 [0-0] |
| big-grow | 20000 | up | 2 | 1.59 [1.55-1.63] | 4.53 [4.51-4.55] | 13.5 [13-14] | 1 [1-1] | 13.5 [13-14] | 278 [276-280] | 5 [5-5] | 0.485 [0.46-0.51] | 0 [0-0] | 1.515 [1.5-1.53] | 0.398 [0.386-0.41] | 1.6815 [0.502-2.861] | 19746.5 [19697-19796] | 0.459 [0.455-0.463] | 4.527 [3.999-5.055] | 0 [0-0] |
| big-grow | 20000 | valkey-fork | 2 | 1.53 [1.52-1.54] | 3.97 [3.5-4.44] | 18 [18-18] | 1 [1-1] | 17 [17-17] | 252.5 [250-255] | 10.5 [10-11] | 0.49 [0.48-0.5] | 0 [-0.01-0.01] | 1.455 [1.42-1.49] | 0.351 [0.339-0.363] | 0.922 [0.425-1.419] | 19725 [19707-19743] | 0.371 [0.367-0.375] | 2.943 [2.783-3.103] | 0 [0-0] |
| big-grow | 20000 | valkey-forkless | 2 | 1.62 [1.58-1.66] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 235.5 [233-238] | 0 [0-0] | 0.36 [0.35-0.37] | 1.415 [1.37-1.46] | 0 [0-0] | 0.4215 [0.385-0.458] | 0.4615 [0.411-0.512] | 17666 [17610-17722] | 0.375 [0.375-0.375] | 1122.3 [1105.92-1138.69] | 1 [1-1] |
| big-grow | 50000 | hybrid | 2 | 1.73 [1.66-1.8] | 4.645 [3.96-5.33] | 15 [15-15] | 1 [1-1] | 14.5 [14-15] | 291 [288-294] | 4 [4-4] | 0.785 [0.78-0.79] | 0 [0-0] | 1.645 [1.59-1.7] | 0.358 [0.326-0.39] | 3.255 [0.684-5.826] | 49146.5 [49099-49194] | 0.215 [0.199-0.231] | 3.415 [3.167-3.663] | 0 [0-0] |
| big-grow | 50000 | up | 2 | 1.81 [1.7-1.92] | 4.615 [4.24-4.99] | 14.5 [14-15] | 0.5 [0-1] | 14.5 [14-15] | 280 [277-283] | 6.5 [6-7] | 0.83 [0.76-0.9] | 0 [0-0] | 1.7 [1.59-1.81] | 0.39 [0.366-0.414] | 1.5435 [1.335-1.752] | 49149.5 [49104-49195] | 0.215 [0.199-0.231] | 3.071 [3.039-3.103] | 0 [0-0] |
| big-grow | 50000 | valkey-fork | 2 | 1.765 [1.71-1.82] | 4.16 [3.81-4.51] | 19.5 [19-20] | 8 [0-16] | 19.5 [19-20] | 277 [263-291] | 11 [8-14] | 0.9 [0.89-0.91] | -0.005 [-0.01-0] | 1.65 [1.6-1.7] | 0.311 [0.301-0.321] | 3.5195 [2.862-4.177] | 49292.5 [49193-49392] | 0.267 [0.255-0.279] | 3.711 [3.039-4.383] | 0 [0-0] |
| big-grow | 50000 | valkey-forkless | 2 | 1.72 [1.71-1.73] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 257.5 [244-271] | 0 [0-0] | 0.415 [0.4-0.43] | 1.51 [1.49-1.53] | 0 [0-0] | 0.4185 [0.38-0.457] | 0.4995 [0.471-0.528] | 43816.5 [43803-43830] | 0.271 [0.263-0.279] | 1359.87 [1310.72-1409.02] | 1 [1-1] |
| mixed | 0 | hybrid | 2 | 1.165 [1.09-1.24] | 3.225 [2.98-3.47] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 264 [264-264] | 1 [1-1] | 0.065 [0.06-0.07] | 0.825 [0.82-0.83] | 0.78 [0.75-0.81] | 0.6715 [0.447-0.896] | 0.9175 [0.655-1.18] | - | - | - | - |
| mixed | 0 | up | 2 | 1.56 [1.53-1.59] | 5.83 [5.31-6.35] | 2 [2-2] | 0 [0-0] | 2 [2-2] | 263 [260-266] | 2 [2-2] | 0.07 [0.07-0.07] | -0.01 [-0.01--0.01] | 1.49 [1.49-1.49] | 0.479 [0.429-0.529] | 3.7405 [2.947-4.534] | - | - | - | - |
| mixed | 0 | valkey-fork | 2 | 1.44 [1.43-1.45] | 6.595 [6.04-7.15] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 256 [256-256] | 1 [1-1] | 0.06 [0.06-0.06] | 0 [0-0] | 1.37 [1.36-1.38] | 0.5005 [0.473-0.528] | 5.692 [4.415-6.969] | - | - | - | - |
| mixed | 0 | valkey-forkless | 2 | 1.85 [1.85-1.85] | 0 [0-0] | 0 [0-0] | 0 [0-0] | 0 [0-0] | 256 [256-256] | 0 [0-0] | 0.46 [0.45-0.47] | 1.535 [1.52-1.55] | 0 [0-0] | 1.153 [1.115-1.191] | 2.691 [2.279-3.103] | - | - | - | - |
| mixed | 20000 | hybrid | 2 | 1.055 [1.02-1.09] | 2.07 [1.85-2.29] | 33.5 [33-34] | 1 [1-1] | 32.5 [32-33] | 292.5 [288-297] | 34.5 [34-35] | 0.48 [0.47-0.49] | 0.855 [0.85-0.86] | 0.85 [0.84-0.86] | 0.3215 [0.244-0.399] | 0.4375 [0.269-0.606] | 19682.5 [19682-19683] | 0.423 [0.383-0.463] | 3.423 [3.007-3.839] | 0 [0-0] |
| mixed | 20000 | up | 2 | 1.635 [1.57-1.7] | 4.515 [4.12-4.91] | 100.5 [98-103] | 0.5 [0-1] | 100 [98-102] | 351 [349-353] | 101.5 [101-102] | 0.53 [0.52-0.54] | -0.005 [-0.01-0] | 1.54 [1.49-1.59] | 0.3315 [0.304-0.359] | 4.7805 [4.384-5.177] | 19683.5 [19683-19684] | 0.443 [0.439-0.447] | 4.591 [3.967-5.215] | 0 [0-0] |
| mixed | 20000 | valkey-fork | 2 | 1.465 [1.43-1.5] | 4.865 [4.56-5.17] | 92 [90-94] | 0 [0-0] | 92 [90-94] | 342.5 [337-348] | 93.5 [93-94] | 0.52 [0.51-0.53] | 0.005 [0-0.01] | 1.385 [1.37-1.4] | 0.352 [0.333-0.371] | 2.6305 [1.917-3.344] | 19692 [19687-19697] | 0.391 [0.311-0.471] | 2.927 [2.895-2.959] | 0 [0-0] |
| mixed | 20000 | valkey-forkless | 2 | 2.24 [2.22-2.26] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 252 [248-256] | 0 [0-0] | 1.015 [1-1.03] | 1.63 [1.63-1.63] | 0 [0-0] | 1.08 [1.078-1.082] | 2.289 [1.411-3.167] | 19459 [19440-19478] | 0.947 [0.927-0.967] | 5.455 [5.087-5.823] | 0.5 [0-1] |
| mixed | 50000 | hybrid | 2 | 1.325 [1.26-1.39] | 2.445 [2.39-2.5] | 58.5 [58-59] | 2.5 [2-3] | 56 [56-56] | 314 [314-314] | 56.5 [56-57] | 0.795 [0.79-0.8] | 0.87 [0.87-0.87] | 0.87 [0.85-0.89] | 0.2925 [0.288-0.297] | 0.6315 [0.342-0.921] | 49255 [49253-49257] | 0.251 [0.239-0.263] | 3.359 [3.343-3.375] | 0 [0-0] |
| mixed | 50000 | up | 2 | 1.685 [1.65-1.72] | 4.395 [4.32-4.47] | 140.5 [140-141] | 0 [0-0] | 140.5 [140-141] | 392 [392-392] | 141 [141-141] | 0.875 [0.86-0.89] | -0.005 [-0.01-0] | 1.595 [1.58-1.61] | 0.289 [0.282-0.296] | 2.4875 [1.994-2.981] | 49252 [49252-49252] | 0.275 [0.271-0.279] | 4.863 [4.863-4.863] | 0 [0-0] |
| mixed | 50000 | valkey-fork | 2 | 1.45 [1.43-1.47] | 4.03 [3.28-4.78] | 136 [136-136] | 0 [0-0] | 136 [136-136] | 383 [383-383] | 137.5 [137-138] | 0.795 [0.79-0.8] | -0.01 [-0.01--0.01] | 1.37 [1.35-1.39] | 0.282 [0.261-0.303] | 2.2785 [1.564-2.993] | 49610.5 [49588-49633] | 0.267 [0.255-0.279] | 4.367 [3.647-5.087] | 0 [0-0] |
| mixed | 50000 | valkey-forkless | 2 | 2.45 [2.44-2.46] | 0 [0-0] | 1.5 [1-2] | 1.5 [1-2] | 0 [0-0] | 249.5 [249-250] | 0 [0-0] | 1.435 [1.42-1.45] | 1.705 [1.7-1.71] | 0 [0-0] | 1.305 [1.255-1.355] | 1.527 [1.499-1.555] | 48296 [48143-48449] | 2.415 [2.367-2.463] | 6.751 [6.751-6.751] | 0 [0-0] |
| small | 0 | hybrid | 2 | 1.32 [1.3-1.34] | 0.66 [0.62-0.7] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 311 [309-313] | 1 [1-1] | 0.055 [0.05-0.06] | 1.255 [1.24-1.27] | 0.2 [0.19-0.21] | 0.6075 [0.59-0.625] | 0.7875 [0.777-0.798] | - | - | - | - |
| small | 0 | up | 2 | 1.56 [1.53-1.59] | 6.665 [6.3-7.03] | 2 [2-2] | 0 [0-0] | 2 [2-2] | 309 [309-309] | 2 [2-2] | 0.06 [0.05-0.07] | 0.005 [0-0.01] | 1.495 [1.49-1.5] | 0.485 [0.477-0.493] | 2.9525 [1.477-4.428] | - | - | - | - |
| small | 0 | valkey-fork | 2 | 1.315 [1.22-1.41] | 5.585 [5.55-5.62] | 1 [1-1] | 0 [0-0] | 1 [1-1] | 281 [281-281] | 1 [1-1] | 0.07 [0.07-0.07] | 0 [0-0] | 1.23 [1.17-1.29] | 0.6905 [0.614-0.767] | 2.4755 [1.591-3.36] | - | - | - | - |
| small | 0 | valkey-forkless | 2 | 1.685 [1.68-1.69] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 281 [281-281] | 0 [0-0] | 0.5 [0.5-0.5] | 1.42 [1.41-1.43] | 0 [0-0] | 1.556 [1.505-1.607] | 2.765 [1.756-3.774] | - | - | - | - |
| small | 20000 | hybrid | 2 | 1.38 [1.35-1.41] | 0.725 [0.71-0.74] | 3 [3-3] | 2 [2-2] | 1 [1-1] | 303 [303-303] | 1 [1-1] | 0.49 [0.49-0.49] | 1.28 [1.26-1.3] | 0.23 [0.23-0.23] | 0.3975 [0.356-0.439] | 0.6615 [0.602-0.721] | 19697.5 [19697-19698] | 0.391 [0.391-0.391] | 2.983 [2.975-2.991] | 0 [0-0] |
| small | 20000 | up | 2 | 1.585 [1.52-1.65] | 5.38 [4.83-5.93] | 127.5 [125-130] | 0 [0-0] | 127.5 [125-130] | 426.5 [424-429] | 130 [129-131] | 0.52 [0.49-0.55] | 0 [0-0] | 1.465 [1.39-1.54] | 0.437 [0.385-0.489] | 3.232 [2.84-3.624] | 19697.5 [19697-19698] | 0.331 [0.327-0.335] | 5.647 [5.055-6.239] | 0 [0-0] |
| small | 20000 | valkey-fork | 2 | 1.36 [1.33-1.39] | 5.625 [5.28-5.97] | 101.5 [101-102] | 0 [0-0] | 101.5 [101-102] | 381.5 [381-382] | 104 [103-105] | 0.52 [0.52-0.52] | 0 [0-0] | 1.25 [1.23-1.27] | 0.487 [0.409-0.565] | 1.4445 [1.135-1.754] | 19746.5 [19746-19747] | 0.383 [0.375-0.391] | 5.951 [5.599-6.303] | 0 [0-0] |
| small | 20000 | valkey-forkless | 2 | 1.855 [1.84-1.87] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 281 [281-281] | 0 [0-0] | 1.005 [1-1.01] | 1.495 [1.48-1.51] | 0 [0-0] | 1.1875 [1.138-1.237] | 1.4975 [1.343-1.652] | 19735.5 [19732-19739] | 0.411 [0.407-0.415] | 4.055 [3.855-4.255] | 0 [0-0] |
| small | 50000 | hybrid | 2 | 1.31 [1.28-1.34] | 0.695 [0.65-0.74] | 3.5 [3-4] | 2 [2-2] | 1.5 [1-2] | 303.5 [303-304] | 1.5 [1-2] | 0.745 [0.74-0.75] | 1.245 [1.23-1.26] | 0.215 [0.21-0.22] | 0.307 [0.288-0.326] | 0.387 [0.298-0.476] | 49195.5 [49195-49196] | 0.251 [0.247-0.255] | 3.111 [3.023-3.199] | 0 [0-0] |
| small | 50000 | up | 2 | 1.6 [1.58-1.62] | 5.665 [5.24-6.09] | 207 [207-207] | 0 [0-0] | 207 [207-207] | 506 [506-506] | 207.5 [207-208] | 0.86 [0.86-0.86] | 0.01 [0.01-0.01] | 1.49 [1.49-1.49] | 0.3315 [0.32-0.343] | 4.097 [3.921-4.273] | 49195.5 [49195-49196] | 0.247 [0.239-0.255] | 6.207 [5.727-6.687] | 0 [0-0] |
| small | 50000 | valkey-fork | 2 | 1.25 [1.23-1.27] | 4.735 [4.67-4.8] | 176.5 [176-177] | 0 [0-0] | 176.5 [176-177] | 456.5 [456-457] | 176 [176-176] | 0.735 [0.72-0.75] | 0 [-0.01-0.01] | 1.15 [1.1-1.2] | 0.283 [0.249-0.317] | 3.0665 [2.226-3.907] | 49391.5 [49391-49392] | 0.251 [0.247-0.255] | 5.087 [4.991-5.183] | 0 [0-0] |
| small | 50000 | valkey-forkless | 2 | 1.965 [1.96-1.97] | 0 [0-0] | 1 [1-1] | 1 [1-1] | 0 [0-0] | 281 [281-281] | 0 [0-0] | 1.405 [1.39-1.42] | 1.535 [1.53-1.54] | 0 [0-0] | 1.0285 [0.975-1.082] | 2.509 [1.446-3.572] | 49389.5 [49389-49390] | 0.299 [0.287-0.311] | 3.719 [3.695-3.743] | 0 [0-0] |

### Reading the run

- **Fork stall.** hybrid 0.6-0.7 ms on small (headers, small values and tables
  are DONTFORK) versus 5-6 ms for up and valkey-fork; forkless has no fork.
  On big and mixed the hybrid still forks the big values (3-6 ms).
- **Extra memory under traffic.** small 50k writes/s: up 207 MB, valkey-fork
  177 MB, hybrid 3.5 MB (parent +2 MB, child +2 MB), forkless 1 MB. mixed 50k:
  up 140, valkey-fork 136, hybrid 58 (the child's CoW on the 55% of bytes in
  big values), forkless 1.5. big-grow 50k (inserts into 10 MB hashes): up 14.5,
  valkey-fork 19.5, hybrid 15, forkless 1. Emission on the main thread replaced
  the overlay's retained clones: parent growth is 2 MB instead of 4.5-17 MB in
  run 5.
- **Main-thread latency.** The `hybrid-merge` spike of run 5 (13-31 ms worst
  PING on small at 50k) is gone: worst PING during the save is 0.3-0.7 ms on
  small and 0.6-0.9 ms on mixed, against 3-4 ms for up (the fork) and 1.4-3 ms
  for valkey-fork. Valkey forkless keeps PING p99 at 1.0-1.5 ms for the whole
  save on small/mixed (serialization shares the main thread) and stalls for
  1.1-1.4 s on big and big-grow (one 10 MB hash serialized in one go: `stall 1`,
  load max 1.1-1.4 s, load ops/s down to 44k of 50k). The hybrid hands big
  values to the child and shows no stall.
- **Save time.** small: hybrid 1.31-1.44 s, up 1.56-1.60, valkey-fork
  1.25-1.36, forkless 1.69-1.97. mixed: hybrid 1.07-1.33, up 1.56-1.69,
  valkey-fork 1.44-1.47, forkless 1.85-2.45 (its main-thread share competes with
  the traffic). big and big-grow: all within 1.4-1.8 s, the child does the same
  work everywhere (forkless 1.5-1.7 on its smaller dataset).
- **CPU.** Main-thread CPU during the save is unchanged for the hybrid (small
  50k: 0.80 s vs 0.86 s for up), the emission cost is inside the noise; the scan
  thread adds 1.3-1.4 s on small (it serializes everything), 0.9 s on mixed, 0
  on big. Valkey forkless spends 1.0-1.4 s of main-thread CPU per save on
  small/mixed under traffic plus 1.4-1.7 s on its background thread.
- **Correctness of the hybrid run.** All 24 hybrid saves reported `ok`; the
  reload equivalence is covered by the tcl harness, not by this tool.


## Run 7 (2026-09-25): head to head with the teammate's forkless-hybrid POC

Raw: `run7.csv`. Same host, same flags and datasets as run 6, medians of 2 reps, [min-max].

| config | binary | save path |
|---|---|---|
| up | upstream unstable 0d6266f2d, plain build | stock fork |
| hybrid | this branch 20aa93d06, plain build (`/tmp/redis-hyb` worktree), `--hybrid-snapshot yes` | our hybrid: scan thread serializes arena values, child serializes big values |
| yinon-fork | `yinon/forkless-hybrid` 1204d0970 (on dce0c76d4, 15 commits behind our base), plain build, `--bgsave-mode fork` | stock fork of the teammate's tree |
| yinon-hybrid | same binary, `--bgsave-mode hybrid --forkless-string-max 4096` | child walks its CoW dict and serializes big values, parent helper thread serializes retained small values |
| yinon-forkless | same binary, `--bgsave-mode forkless --forkless-string-max 4096` | no child: main thread cuts the snapshot and copies, helper serializes |

Parity: the small-value cap is 4096 B on both POCs. Retained-memory budgets are at each POC's default (ours 256 MB hard mark,
theirs unlimited); neither budget was hit (`snap_hard_mark_aborts=0`, `forkless_limit_aborts=0` in every row). The teammate's
config leaves keyspace and kvobj headers in forkable memory; ours keeps them in the no-fork arena.

### Small (300 MB: 1.2 M strings x 100 B, 200 k listpack hashes), all values eligible for the small path on both POCs

| rate | config | save s | fork ms | extra mem peak MB | parent / child MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load max ms |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 1.80 | 3.3 | 2 | 0 / 2 | 0.06 | 0 | 1.72 | 0.57 | 1.8 | - |
| 0 | yinon-fork | 1.50 | 6.3 | 1 | 0 / 1 | 0.07 | 0 | 1.43 | 0.66 | 3.0 | - |
| 0 | yinon-hybrid | 1.35 | 1.2 | 1.5 | 0.5 / 1 | 0.07 | 1.31 | 0.52 | 0.51 | 9.4 | - |
| 0 | yinon-forkless | 1.68 | 0 | 0.5 | 0.5 / 0 | 1.58 | 1.67 | 0 | 0.38 | 10.7 | - |
| 0 | hybrid | 1.33 | 0.66 | 1 | 0 / 1 | 0.05 | 1.25 | 0.20 | 0.75 | 1.2 | - |
| 20k | up | 1.75 | 4.2 | 135 | 0 / 135 | 0.56 | 0 | 1.68 | 0.42 | 2.8 | 4.8 |
| 20k | yinon-fork | 1.57 | 3.8 | 150 | 0 / 150 | 0.59 | 0 | 1.45 | 0.38 | 1.6 | 3.1 |
| 20k | yinon-hybrid | 1.50 | 1.1 | 32.5 | 6.5 / 26 | 0.58 | 1.46 | 0.55 | 0.38 | 12.3 | 5.8 |
| 20k | yinon-forkless | 1.54 | 0 | 0.5 | 0.5 / 0 | 1.73 | 1.51 | 0 | 0.30 | 9.8 | 8.7 |
| 20k | hybrid | 1.35 | 0.65 | 3 | 2 / 1 | 0.51 | 1.29 | 0.22 | 0.34 | 0.6 | 3.2 |
| 50k | up | 1.88 | 4.5 | 220 | 0 / 220 | 1.34 | 0 | 1.80 | 0.53 | 2.6 | 7.9 |
| 50k | yinon-fork | 1.64 | 5.3 | 232 | 0 / 232 | 0.98 | 0 | 1.53 | 0.45 | 3.0 | 5.8 |
| 50k | yinon-hybrid | 1.47 | 1.0 | 34.5 | 8.5 / 26 | 0.96 | 1.40 | 0.55 | 0.36 | 9.2 | 7.2 |
| 50k | yinon-forkless | 1.90 | 0 | 1 | 1 / 0 | 2.15 | 1.62 | 0 | 0.37 | 9.2 | 11.9 |
| 50k | hybrid | 1.31 | 0.52 | 3 | 2 / 1 | 0.79 | 1.25 | 0.21 | 0.28 | 0.33 | 4.1 |

### Mixed (260 MB: 45% of bytes in small values, 55% in 16 k hashtable hashes of about 9 KB)

| rate | config | save s | fork ms | extra mem peak MB | parent / child MB | rdb_last_cow MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load max ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 2.53 [1.71-3.35] | 4.6 | 2 | 0 / 2 | 2 | 0.10 | 0 | 2.42 | 1.49 | 3.4 | - |
| 0 | yinon-fork | 1.62 | 5.6 | 1.5 | 0 / 1.5 | 1.5 | 0.07 | 0 | 1.51 | 0.48 | 5.0 | - |
| 0 | yinon-hybrid | 1.34 | 4.0 | 2.5 | 0.5 / 2 | 2 | 0.08 | 0.61 | 1.10 | 1.22 | 13.4 | - |
| 0 | yinon-forkless | 1.59 | 0 | 0 | 0 / 0 | 0 | 1.27 | 1.59 | 0 | 0.48 | 4.0 | - |
| 0 | hybrid | 1.12 | 2.6 | 1 | 0 / 1 | 1 | 0.06 | 0.82 | 0.78 | 0.52 | 2.0 | - |
| 20k | up | 1.75 | 4.0 | 102 | 0 / 102 | 104 | 0.59 | 0 | 1.66 | 0.37 | 2.0 | 4.5 |
| 20k | yinon-fork | 1.69 | 4.3 | 124 | 0.5 / 123.5 | 109.5 | 0.61 | 0 | 1.58 | 0.33 | 3.6 | 3.4 |
| 20k | yinon-hybrid | 1.36 | 2.4 | 76.5 | 3.5 / 73 | 66.5 | 0.56 | 0.65 | 1.19 | 0.36 | 8.8 | 7.0 |
| 20k | yinon-forkless | 1.49 | 0 | 2 | 2 / 0 | 0 | 1.45 | 1.45 | 0 | 0.30 | 7.2 | 7.2 |
| 20k | hybrid | 1.11 | 1.7 | 34.5 | 1.5 / 33 | 35 | 0.51 | 0.90 | 0.88 | 0.35 | 2.3 | 3.3 |
| 50k | up | 1.79 | 3.3 | 141.5 | 0 / 141.5 | 142 | 1.07 | 0 | 1.72 | 0.33 | 1.5 | 6.7 |
| 50k | yinon-fork | 1.79 | 4.0 | 166.5 | 0 / 166.5 | 151 | 1.03 | 0 | 1.71 | 0.37 | 0.7 | 4.7 |
| 50k | yinon-hybrid | 1.29 | 2.8 | 103 | 4.5 / 98.5 | 94 | 0.86 | 0.67 | 1.12 | 0.40 | 7.9 | 7.6 |
| 50k | yinon-forkless | 1.75 | 0 | 8 | 8 / 0 | 0 | 1.84 | 1.52 | 0 | 0.39 | 5.9 | 5.4 |
| 50k | hybrid | 1.37 | 2.0 | 58 | 2 / 56 | 56 | 0.86 | 0.89 | 0.87 | 0.32 | 2.0 | 4.9 |

### Big (260 MB: 22 hashtable hashes of about 10 MB, 2 zsets), nothing eligible for the small path

| rate | config | save s | fork ms | extra mem peak MB | parent / child MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load max ms |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 1.77 | 4.4 | 1 | 0 / 1 | 0.05 | 0 | 1.64 | 0.57 | 2.4 | - |
| 0 | yinon-fork | 1.52 | 3.7 | 1 | 0 / 1 | 0.06 | 0 | 1.40 | 0.57 | 2.5 | - |
| 0 | yinon-hybrid | 1.45 | 3.6 | 1 | 0 / 1 | 0.07 | 0 | 1.36 | 0.57 | 5.4 | - |
| 0 | yinon-forkless | 1.29 | 0 | 146.5 | 146.5 / 0 | 0.52 | 1.31 | 0 | 64.9 | 87.3 | - |
| 0 | hybrid | 1.47 | 4.5 | 1 | 0 / 1 | 0.04 | 0 | 1.38 | 0.50 | 1.8 | - |
| 20k | up | 1.55 | 3.9 | 2 | 0 / 2 | 0.49 | 0 | 1.44 | 0.36 | 0.5 | 4.5 |
| 20k | yinon-fork | 1.51 | 3.4 | 2 | 0 / 2 | 0.50 | 0 | 1.44 | 0.37 | 1.2 | 3.8 |
| 20k | yinon-hybrid | 1.60 | 3.4 | 2.5 | 0 / 2.5 | 0.54 | 0 | 1.49 | 0.40 | 9.7 | 12.1 |
| 20k | yinon-forkless | 1.31 | 0 | 146.5 | 146.5 / 0 | 0.89 | 1.30 | 0 | 64.3 | 159.5 | 170.5 |
| 20k | hybrid | 1.55 | 3.3 | 2 | 0 / 2 | 0.48 | 0 | 1.48 | 0.37 | 1.7 | 3.7 |
| 50k | up | 1.51 | 3.7 | 1 | 0 / 1 | 0.77 | 0 | 1.41 | 0.35 | 3.4 | 3.9 |
| 50k | yinon-fork | 1.53 | 3.7 | 2 | 0 / 2 | 0.82 | 0 | 1.43 | 0.33 | 0.6 | 4.1 |
| 50k | yinon-hybrid | 1.54 | 3.0 | 2 | 0 / 2 | 0.78 | 0 | 1.45 | 0.36 | 5.1 | 8.8 |
| 50k | yinon-forkless | 1.31 | 0 | 140.5 | 140.5 / 0 | 1.06 | 1.34 | 0 | 67.7 | 190.8 | 228.9 |
| 50k | hybrid | 1.46 | 4.0 | 2 | 0 / 2 | 0.73 | 0.01 | 1.39 | 0.37 | 2.5 | 4.2 |

### Reading the run

- **Small, under writes: both hybrids remove most of the fork's cost; ours removes the rest.** Stock CoW is 135-232 MB at 20-50k
  writes/s. The teammate's hybrid brings it to 32-35 MB, of which 26 MB is the child's copy-on-write of the dict and kvobj headers
  it walks (they stay in forkable memory), plus 6-8 MB of retained values in the parent. Ours is 3 MB (2 MB of temp-dict clones,
  1 MB in the child). Fork stall: 1.0-1.2 ms theirs, 0.5-0.7 ms ours, 3.3-6.3 ms for the two stock forks.
- **Worst-case latency during the save is the largest difference.** The teammate's hybrid has a PING max of 9-13 ms in every
  small and mixed cell and 5-10 ms on big; forkless 9-11 ms on small. Ours is 0.3-1.2 ms on small and 2.0-2.5 ms on mixed and big,
  i.e. the fork itself. We did not profile their spike; candidates are the per-save arena madvise flip and the snapshot cut on the
  main thread. Their p99 is fine (0.3-0.5 ms), so it is a few events per save, not a steady cost.
- **Main-thread CPU.** Ours matches stock in every cell (0.05 / 0.5 / 0.8 s idle / 20k / 50k on small), because the serialization
  runs on the scan thread and the main thread only clones inside the window. The teammate's hybrid also matches stock; their
  forkless mode moves the whole small-value copy to the main thread (1.6 s idle, 2.2 s at 50k, three times stock).
- **Save time.** Ours is the fastest on small and mixed (1.1-1.4 s), because two threads serialize (scan thread the arena values,
  child the big ones) and the scan thread's serialization is not slowed by CoW. Theirs is 1.3-1.5 s; the two stock forks 1.5-1.9 s.
  On big, everything is the child's work and all fork-based configs are within noise (1.45-1.6 s); forkless is faster (1.3 s) but
  pays for it below.
- **Forkless on big values is not usable as measured**: 140-147 MB of parent growth (full copies of the 10 MB hashes being
  written), PING p99 of 65 ms and PING max of 87-190 ms, load max of 170-230 ms. The same configuration on small/mixed is the
  best memory number of the run (0-8 MB) with p99 in line with the others. This matches the Valkey forkless result of run 6.
- **Mixed: the big-value CoW remains for both hybrids and is smaller for ours.** Extra memory at 50k: stock 142-167 MB,
  teammate 103 MB, ours 58 MB. Both children copy the pages of 9 KB hashes as they are written; ours finishes sooner (0.87 s child
  CPU versus 1.12 s), so fewer writes land while it runs.
- **The two stock baselines agree.** `up` and `yinon-fork` are within noise of each other in every cell except idle mixed, where one
  `up` rep took 3.35 s (the other 1.71 s; a laptop scheduling artifact, not reproduced elsewhere).

### What the run found in our code

The first pass of `hybrid` used the repository binary, which was built with `-DDEBUG_ASSERTIONS` (unlike every other binary
in the run; run 6's hybrid rows had the same handicap). At small / 50k it hit `db.c:618`: the debug check
`snapDebugAssertNotFrozenOriginal` reported a frozen chain as owed. Root cause: within one write section the prepare hook saw
a bucket ahead, emitted it and set its bit; the scan thread then published the next window over that bucket and waited for the
section to close; the check re-read the position, found the bucket inside the window and consulted the bit only for the ahead
position. In a plain build the same path only caused an unnecessary clone. Fixed in 20aa93d06 (`snapBucketOwed`: behind or
emitted is never owed; unit test reproduces the window move inside a section; spec 11.z.2). The 4 hybrid rows of the first pass
were dropped and the config rerun with a plain build of the fixed commit about 35 minutes after the other configs.

Harness note: `snap_save_main_keys` / `snap_save_main_buckets` are live counters of the running save and read 0 once it is
done, so the `impl_stats` column carries no main-thread emission count for our rows; `snap_last_save_retained_peak` does
carry (4.4-10.9 MB on small at 20-50k, 0.6-2 MB on mixed, 0 on big).

### Caveats specific to this run

- The teammate's tree is 15 commits behind our base; compare each hybrid to the stock fork of its own tree (`yinon-hybrid` vs
  `yinon-fork`, `hybrid` vs `up`) before comparing the hybrids to each other.
- One laptop, 2 reps, medians; differences under about 10% in save time and 1 ms in latency are noise here.
- `--forkless-string-max 4096` puts the teammate's cap at our default; their default is 500 KB. Their retained budget is
  unlimited, ours 256 MB; neither triggered.
- The hybrid rows were measured later than the other four configs (same boot, same idle machine).


## Run 8 (2026-09-25): run 7 repeated with the server confined to one CPU

Raw: `run8-cpu1.csv`. Same binaries, flags, datasets and rates as run 7; the only change is `SERVER_CPUS=0` in `run.sh`:
the server, its threads (our scan thread, the teammate's helper) and its fork child all inherit the affinity to CPU 0 (a P-core;
its SMT sibling CPU 1 is idle). memtier and the probes stay on CPUs 8-15. This is the shape of the teammate's `cpu1` profile
(his spec uses a one-CPU cgroup). Medians of 2 reps, [min-max] where it matters.

### Small (300 MB, all small values)

| rate | config | save s | fork ms | extra mem peak MB | parent / child MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load ops/s | load max ms | stall s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 1.56 | 5.4 | 2 | 0 / 2 | 0.06 | 0 | 1.47 | 1.33 | 3.6 | - | - | - |
| 0 | yinon-fork | 1.60 | 6.5 | 1 | 0 / 1 | 0.06 | 0 | 1.47 | 1.81 | 6.0 | - | - | - |
| 0 | yinon-hybrid | 1.75 | 0.8 | 2 | 1 / 1 | 0.06 | 1.22 | 0.41 | 0.77 | 10.9 | - | - | - |
| 0 | yinon-forkless | 2.71 [2.43-2.99] | 0 | 1 | 1 / 0 | 1.26 | 1.46 | 0 | 0.83 | 8.4 | - | - | - |
| 0 | hybrid | 1.42 | 0.47 | 1 | 1 / 0 | 0.05 | 1.19 | 0.12 | 1.01 | 2.1 | - | - | - |
| 20k | up | 1.89 | 4.0 | 142.5 | 0 / 142.5 | 0.55 | 0 | 1.51 | 3.28 | 3.6 | 19697 | 5.4 | 0 |
| 20k | yinon-fork | 1.90 | 4.7 | 164 | 0 / 164 | 0.61 | 0 | 1.46 | 4.03 | 5.4 | 19696 | 5.3 | 0 |
| 20k | yinon-hybrid | 2.06 | 1.0 | 32 | 7 / 25 | 0.59 | 1.26 | 0.41 | 2.87 | 9.1 | 19699 | 5.4 | 0 |
| 20k | yinon-forkless | 4.36 [2.78-5.94] | 0 | 1 | 1 / 0 | 2.48 | 2.05 | 0 | 1.32 | 10.9 | 19665 | 12.3 | 0 |
| 20k | hybrid | 1.56 | 0.6 | 2.5 | 1.5 / 1 | 0.48 | 1.15 | 0.12 | 2.83 | 3.7 | 19695 | 5.6 | 0 |
| 50k | up | 2.38 | 4.9 | 236.5 | 0 / 236.5 | 1.10 | 0 | 1.50 | 4.67 | 6.2 | 49182 | 6.4 | 0 |
| 50k | yinon-fork | 2.46 | 4.4 | 261 | 0 / 261 | 1.20 | 0 | 1.51 | 5.44 | 9.4 | 49131 | 12.1 | 0 |
| 50k | yinon-hybrid | 2.63 | 0.8 | 39 | 12.5 / 26.5 | 1.18 | 1.30 | 0.40 | 4.61 | 11.9 | 49148 | 14.9 | 0 |
| 50k | yinon-forkless | 12.14 | 0 | 1 | 1 / 0 | 7.72 | 4.36 | 0 | 2.44 | 14.9 | 36913 (target missed) | 8.2 | 12 |
| 50k | hybrid | 1.94 | 0.32 | 3 | 2 / 1 | 0.92 | 1.14 | 0.12 | 3.95 | 7.4 | 49127 | 11.7 | 0 |

### Mixed (260 MB, 55% of bytes in 9 KB hashtable hashes)

| rate | config | save s | fork ms | extra mem peak MB | parent / child MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load ops/s | load max ms | stall s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 1.62 | 4.9 | 2 | 0 / 2 | 0.05 | 0 | 1.53 | 1.28 | 4.4 | - | - | - |
| 0 | yinon-fork | 1.61 | 5.6 | 1 | 0 / 1 | 0.06 | 0 | 1.51 | 2.08 | 3.5 | - | - | - |
| 0 | yinon-hybrid | 1.78 | 4.1 | 2 | 1 / 4 | 0.06 | 0.57 | 1.09 | 1.92 | 13.2 | - | - | - |
| 0 | yinon-forkless | 4.26 | 0 | 4.5 | 4.5 / 0 | 1.86 | 2.39 | 0 | 1.28 | 11.6 | - | - | - |
| 0 | hybrid | 1.68 | 2.2 | 2 | 1 / 1 | 0.06 | 0.81 | 0.77 | 2.98 | 3.3 | - | - | - |
| 20k | up | 1.96 | 3.2 | 112 | 0 / 112 | 0.59 | 0 | 1.57 | 2.91 | 3.8 | 19685 | 4.6 | 0 |
| 20k | yinon-fork | 2.08 | 3.8 | 135 | 0 / 135 | 0.65 | 0 | 1.59 | 3.13 | 6.8 | 19674 | 7.1 | 0 |
| 20k | yinon-hybrid | 2.10 | 2.7 | 91 | 3.5 / 87.5 | 0.63 | 0.58 | 1.07 | 3.54 | 7.3 | 19681 | 11.0 | 0 |
| 20k | yinon-forkless | 5.43 | 0 | 3 | 3 / 0 | 3.09 | 2.52 | 0 | 4.33 | 11.1 | 19575 | 12.6 | 0.5 |
| 20k | hybrid | 1.91 | 2.2 | 49.5 | 1.5 / 48 | 0.57 | 0.77 | 0.74 | 4.53 | 5.2 | 19682 | 7.5 | 0 |
| 50k | up | 2.38 | 4.2 | 149.5 | 0 / 149.5 | 1.08 | 0 | 1.55 | 3.78 | 6.8 | 49247 | 7.1 | 0 |
| 50k | yinon-fork | 2.53 | 3.0 | 172.5 | 0 / 172.5 | 1.15 | 0 | 1.60 | 3.84 | 8.9 | 49230 | 12.8 | 0 |
| 50k | yinon-hybrid | 2.49 | 2.5 | 113 | 5 / 108 | 1.10 | 0.59 | 1.04 | 6.08 | 8.4 | 49238 | 10.7 | 0 |
| 50k | yinon-forkless | 13.76 | 0 | 25.5 | 25.5 / 0 | 8.98 | 4.72 | 0 | 2.15 | 16.4 | 39613 (target missed) | 13.7 | 12.5 |
| 50k | hybrid | 2.45 | 1.6 | 65 | 2.5 / 63 | 1.12 | 0.78 | 0.79 | 5.23 | 8.8 | 49225 | 10.1 | 0 |

### Big (260 MB, 10 MB hashes)

| rate | config | save s | fork ms | extra mem peak MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | load ops/s | load max ms | stall s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 1.52 | 5.4 | 1 | 0.06 | 0 | 1.39 | 1.64 | 5.2 | - | - | - |
| 0 | yinon-fork | 1.57 | 4.5 | 1 | 0.05 | 0 | 1.47 | 2.47 | 5.2 | - | - | - |
| 0 | yinon-hybrid | 1.56 | 4.8 | 1 | 0.07 | 0 | 1.45 | 2.94 | 11.6 | - | - | - |
| 0 | yinon-forkless | 3.05 | 0 | 143 | 0.85 | 2.20 | 0 | 213.8 | 312.4 | - | - | - |
| 0 | hybrid | 1.51 | 4.8 | 1 | 0.05 | 0 | 1.38 | 1.96 | 3.2 | - | - | - |
| 20k | up | 1.72 | 3.7 | 1.5 | 0.49 | 0 | 1.42 | 2.75 | 3.5 | 19661 | 4.7 | 0 |
| 20k | yinon-fork | 1.69 | 3.6 | 1.5 | 0.48 | 0 | 1.39 | 3.07 | 4.8 | 19657 | 7.0 | 0 |
| 20k | yinon-hybrid | 1.70 | 3.5 | 1.5 | 0.51 | 0 | 1.38 | 3.31 | 7.0 | 19661 | 8.1 | 0 |
| 20k | yinon-forkless | 3.31 | 0 | 147.5 | 1.33 | 2.16 | 0 | 207.1 | 657.3 | 17701 (target missed) | 661.5 | 1 |
| 20k | hybrid | 1.84 | 3.3 | 1.5 | 0.49 | 0 | 1.50 | 2.93 | 3.9 | 19660 | 5.1 | 0 |
| 50k | up | 2.04 | 3.0 | 1 | 0.85 | 0 | 1.45 | 4.67 | 8.1 | 49263 | 9.2 | 0 |
| 50k | yinon-fork | 2.05 | 3.8 | 1 | 0.85 | 0 | 1.41 | 4.43 | 7.4 | 49265 | 7.7 | 0 |
| 50k | yinon-hybrid | 2.08 | 3.3 | 1 | 0.89 | 0 | 1.44 | 4.61 | 6.8 | 49286 | 7.2 | 0 |
| 50k | yinon-forkless | 2.11 | 0 | 170 | 1.10 | 1.29 | 0 | 135.7 | 456.9 | 45989 (target missed) | 486.4 | 1 |
| 50k | hybrid | 2.01 | 3.0 | 2 | 0.82 | 0 | 1.40 | 4.14 | 8.1 | 49266 | 11.5 | 0 |

### Reading the run

- **On one core every fork-based configuration pays the same latency price: the child competes with the main thread.** PING p99
  during the save goes from 0.3-0.5 ms (run 7) to 3-5 ms at 50k writes/s for stock and for both hybrids alike. Our extra thread
  costs nothing on top: at small/50k our p99 (3.95 ms) is below stock (4.67) and the teammate's hybrid (4.61), and total CPU for
  the save is lower (0.92 main + 1.14 scan + 0.12 child = 2.2 s, versus 1.1 + 1.5 = 2.6 s stock, whose child also pays the kernel's
  copy-on-write work). Serializing from a thread instead of a CoW child is cheaper CPU-wise, not just memory-wise.
- **Save time.** Ours is still the fastest on small (1.42 / 1.56 / 1.94 s idle / 20k / 50k against 1.56 / 1.89 / 2.38 stock and
  1.75 / 2.06 / 2.63 for the teammate's hybrid, whose helper thread now slows the save instead of speeding it up). On mixed and
  big all fork-based configs are within noise of each other; the single core is the bottleneck for everyone.
- **Memory is unchanged from run 7**, as expected: ours 3 MB, teammate's hybrid 32-39 MB, stock 143-261 MB on small at 20-50k.
- **Worst-case latency.** Ours: 2.1-7.4 ms on small, 3.3-8.8 on mixed, 3.2-8.1 on big, the same band as stock (3.6-6.2 / 3.8-6.8 /
  3.5-8.1). The teammate's hybrid keeps its 7-13 ms PING max in the small and mixed cells and 7-12 on big. The load's max
  latency at 50k is 10-15 ms for every fork-based config, single-core scheduling noise dominates it.
- **Forkless does not survive one core.** The main thread owns the copy and the cut: saves take 2.7-4.4 s idle, 12-14 s at 50k
  writes/s on small and mixed, with the offered load unmet (37-40k of 50k ops/s achieved, 12 s of stall). On big it is what run
  7 showed, worse: PING p99 136-214 ms, PING max 312-657 ms, load max 486-661 ms. This is the same shape as the Valkey forkless
  result of run 6 and is the strongest argument in these runs for keeping a child for big values.
- Note on the counters: the teammate's `forkless_*` INFO fields are lifetime maxima / cumulative (e.g. `forkless_retained_peak`
  stays at its earlier high-water mark, `forkless_copied_values` grows across saves), ours are per last save; do not compare
  them cell by cell.

### Caveats specific to this run

- One P-core with its SMT sibling idle is a generous "one CPU": a one-CPU cgroup on a busy host would be tighter. The relative
  picture (fork child versus threads versus main thread all sharing one core) is what the run tests.
- Same 2-rep laptop caveats as run 7; the teammate's forkless idle/20k small cells vary 2.4-5.9 s between reps.


## Verification pass (2026-09-25, commit 20aa93d06 and later)

Run after the owed-bucket fix, to close TASK-1.21.5 on standalone.

| check | build | result |
|---|---|---|
| `./runtest --single unit/snapshot --accurate` (randomized writers race the save, 100 iterations, plus eviction lru/lfu, module metadata, templated hashes, FLUSHALL, hard mark, killed child, SHUTDOWN, cluster-mode harness) | repo build, `-DREDIS_TEST -DDEBUG_ASSERTIONS` | 32/32 passed; the 100-iteration race took 500 s, every iteration byte-identical to the fork instant |
| `./runtest --single unit/snapshot` | `SANITIZER=address MALLOC=libc` worktree (arena-free mode) | 26/26 passed, no sanitizer report |
| `./src/redis-server test snapshot` | repo build | 160/160 (5 new checks for the window move inside a section) |
| full stock suite with `--config hybrid-snapshot yes`, minus AOF / replication / cluster / fork-dependent units | repo build | 1433 tests passed; 5 failed, all replica-based (MASTERAUTH x2, bind-source-addr, pubsubshard setup, maxmemory slave buffers): with the arena on, a replica full sync is refused by design until TASK-1.22; the run then aborted on an untagged BGREWRITEAOF (same refusal). The feature-on suite is not runnable end to end before TASK-1.22 |
| full stock suite, feature off (default config), `./runtest --clients 8` | repo build | all passed (6265 tests), no regression from the window layer being compiled in |

### Steady-state cost with no save running (feature on vs off, same plain binary 20aa93d06)

Two tools were added under this directory. `microbench.sh` measures redis-benchmark ops/s (pinned, 2 M ops, pipeline 16);
`callgrind.sh` counts instructions inside `processCommand` for 200 k SET and 200 k GET under callgrind.

- **ops/s on this laptop is too noisy to resolve a few percent.** Alternating on/off/on/off with 5 runs each gave SET
  1.13 M / 0.76 M / 0.76 M / 0.88 M ops/s and GET 1.28 M / 0.97 M / 1.15 M / 1.27 M: the first mode measured is the fastest
  whatever it is, and run-to-run spread within one mode is up to 40% (powersave governor, thermal state after an hour of
  benchmarks). No conclusion about the feature can be drawn from this; the earlier "SET -4..-6%" figure came from the same kind
  of measurement on the debug build and should be treated as unmeasured.
- **Instruction counts: SET +0.01%, GET +0.9% with the feature on, but without the arena.** Under valgrind the server cannot
  reserve the 16 TB DONTFORK range, the arena reports unavailable and values stay in the default allocator, so this measures the
  feature's code path (write sections, overlay checks, placement decisions) and not the arena `mallocx`. It is the number that
  matters for a build with the feature compiled in but the arena unavailable (any non-Linux or non-jemalloc build).
- **The arena's own cost is still unmeasured on a quiet machine.** `perf stat -e instructions` on the server pid would give it in
  one run but needs `kernel.perf_event_paranoid <= 1` (it is 4 here) or root.

### Verdict for TASK-1.21.5

The serialize-before-write scheme replaces the frozen-dict overlay: same correctness on every harness variant including 100
accurate iterations, TSan (2026-09-22) and ASan clean in arena-free mode, the stock suite unchanged with the feature off, and
on the benchmark it beats the overlay, stock, Valkey forkless and the teammate's hybrid on worst-case latency and extra memory
while matching or beating them on save time and main-thread CPU on 8 cores and on 1 core. Regressions found and fixed during
the pass: the owed-bucket position race (20aa93d06). Open: the arena's steady-state cost is unmeasured on a quiet machine; the
feature-on stock suite needs TASK-1.22 before it can run end to end.


## Fallback child copy-on-write (TASK-1.22 AC5, 2026-09-25, commit f6f680f87, plain build)

`utils/snap-bench/aof-cow.sh`: 1.2 M keys x 100 B (196 MB), memtier same-size overwrites at 20k/s, BGREWRITEAOF issued 2 s in.
With the feature on, `redisFork()` flips the arena forkable for the AOF child (one flip logged) and back afterwards
(`snap_nofork_arena_forkable` 0 when done).

| hybrid-snapshot | rewrite s | aof_last_cow_size | latest_fork_usec |
|---|---|---|---|
| on (arena flipped forkable for the child) | 0.98 | 18.3 MB | 3.3 ms |
| off (values in the default allocator) | 0.98 | 19.1 MB | 3.6 ms |

The fallback child pays the same copy-on-write as stock, as designed: the flip only restores stock behaviour for that child.
Nothing about the hybrid save path is involved in this measurement.


## Full stock suite with the feature on (TASK-1.22, 2026-09-25, commits f6f680f87 .. 4031dbf4b)

Before the arena fork-visibility flip the feature-on suite could not run end to end (AOF rewrite, diskless sync and module
forks were refused). After it, `./runtest --config hybrid-snapshot yes --clients 8` on the DEBUG_ASSERTIONS build found, in
order, and each was fixed the same day:

| finding | cause | fix |
|---|---|---|
| bare `ERR` from BGSAVE after a killed AOF child (moduleapi/rdbloadsave) | killed children reach `resetChildState()` without `checkChildrenDone()`, so the arena stayed forkable and the hybrid save refused to start | flip-back moved into `resetChildState()`; the refusal removed (a debugger child may leave the arena forkable, the hybrid child then just maps it) |
| `keyModified` assertion under XACKDEL during a full sync (integration/replication) | XACK/XACKDEL mutate the stream through a read lookup; safe for SNAP_FORK containers (the child serializes its CoW image) but the debug check did not know | `snapKvobjIsFrozenOriginal` exempts stream, module, hashtable, skiplist and quicklist values; audit addendum |
| `current_save_keys_processed` stayed 0 during a hybrid save (integration/rdb) | the child only sees SNAP_FORK keys | INFO reports the scan thread's and the main thread's dispatched keys |
| active defrag could not bring `allocator_frag_ratio` under 1.1 (unit/memefficiency, 12.5 of 12.9 MB of frag in the arena, 325 M key misses) | the arena's explicit tcache is only GC'd by its own allocations; idle keyspace or a defrag pass (tcache bypassed) pins slabs | `serverCron` flushes the arena tcache once a second |
| defrag recipes never reached their fragmentation precondition (11 tests) | they interleave keys with scripts, channels, argv or field-expiry structures in the same slabs; with the keyspace in its own arena that cannot fragment anything | those tests switch the feature off for their duration (runtime switch); keyspace-fragmenting ones run with it on |
| feature-off servers had headers and dict tables in the arena since the arena is created at startup | only value placement followed the flag | one gate, `zmalloc_nofork_active`, for every arena entry point |
| two stock tests assume stock semantics | `DEBUG LOADAOF` during a save aborts a hybrid save (the scan thread reads the dicts being freed); writes to small values create no CoW in the child | integration/aof-multi-part in-progress assertion stock-only; integration/rdb 'Test child sending info' skipped with the feature on |

Final runs (repo build, `-DREDIS_TEST -DDEBUG_ASSERTIONS`, 8 clients):

| suite | result |
|---|---|
| `./runtest --config hybrid-snapshot yes` (run 7 of the day, before the defrag fixes) | 6246 passed, 21 failed, all in unit/memefficiency (the two defrag findings above) |
| unit/memefficiency alone, feature on, after the fixes | 28 of 28 defrag tests pass (standalone and cluster) |
| `./runtest --config hybrid-snapshot yes` (final) | 5781 passed, 0 failed, then the cluster harness aborted with "cluster config did not reach a consistent state" while three cluster units ran in parallel; those three units pass alone with the feature on (170 tests). A convergence timeout under load, seen with the feature off too on this laptop in earlier sessions |
| `./runtest` (feature off, final) | 6267 passed, 0 failed |
| unit/snapshot, feature on | 41 of 41; unit tests 165 of 165 |
| **after the save_gen removal (41868cb93): `./runtest` feature off / `./runtest --config hybrid-snapshot yes`** | **6283 passed, 0 failed / 6270 passed, 0 failed, end to end, no cluster-harness timeout this time** |


## Per-key save generation removed (TASK-1.21.4, 2026-09-25, commit 41868cb93)

Suspicion: the byte-wide atomic on the kvobj byte (one relaxed store per kvobj creation, a release store per key on
the scan thread) costs SET/GET something. Measured with `callgrind.sh` on plain builds, feature off, instructions
inside `processCommand` per command:

| build | SET Ir/cmd | GET Ir/cmd |
|---|---|---|
| 20aa93d06 (generation, atomics) | 2952.8 | 1861.8 |
| 41868cb93 (upstream kvBits, plain field access) | 2949.9 | 1872.0 |

About 3 instructions per SET, 0.1%; GET within run-to-run noise (the two runs differ in dict layout). On x86 a relaxed
atomic byte store is a plain `mov`, so there was no fence to remove; the win of the removal is the upstream layout and
one less mechanism, not throughput. The feature-on GET number under callgrind (arena unavailable there) moved from
+0.9% to +3.2% over feature-off between the two runs, which is the same noise band and not a signal.


## Run 9 (2026-09-25): new traffic generator, uniform vs 20% hot set, our hybrid vs the teammate's hybrid vs upstream

Raw: `run9.csv`. Binaries: `up` (0d6266f2d), `hybrid` (41868cb93, plain worktree build, after the arena flip and the
save_gen removal), `yinon-hybrid` (1204d0970, `--bgsave-mode hybrid --forkless-string-max 4096`). 8 cores, 2 reps per cell
(6 for our two 50k/uniform cells, see below), medians.

**Traffic changed in this run**, so the big-dataset rows are not comparable with runs 6 to 8. `snapload.py` replaces memtier:
writes go to a random EXISTING field of a hash (`HSET key f<rand>`) or member of a zset (`ZINCRBY`), over the first `hot`
fraction of each class's keys (1.0 = uniform over all keys, 0.2 = a 20% hot set). memtier could only write a fixed element,
so on the big dataset every write hit field `f0` of one of 22 hashes, at most 22 pages, and all configurations showed 1-2 MB
of copy-on-write regardless of the rate. Now they show what big values really cost under writes.

### Small (300 MB, all values eligible for the small path)

| rate | hot | config | save s | fork ms | extra mem MB | child dirty MB | main cpu s | ping p99 ms | ping max ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 2.03 | 5.0 | 2 | 2 | 0.08 | 1.43 | 3.9 |
| 0 | - | yinon-hybrid | 1.49 | 1.3 | 2 | 1 | 0.07 | 0.61 | 15.4 |
| 0 | - | hybrid | 1.36 | 0.66 | 1.5 | 1 | 0.06 | 0.72 | 1.9 |
| 20k | 1.0 | up | 2.18 | 4.2 | 154.5 | 154.5 | 0.60 | 0.31 | 1.7 |
| 20k | 1.0 | yinon-hybrid | 1.57 | 0.79 | 32.5 | 26 | 0.44 | 0.29 | 13.2 |
| 20k | 1.0 | hybrid | 1.45 | 0.27 | 3 | 1 | 0.36 | 0.26 | 0.36 |
| 20k | 0.2 | up | 1.79 | 3.4 | 56.5 | 56.5 | 0.40 | 0.27 | 1.4 |
| 20k | 0.2 | yinon-hybrid | 1.87 | 0.72 | 34 | 28 | 0.59 | 0.34 | 19.6 |
| 20k | 0.2 | hybrid | 1.53 | 0.34 | 3 | 1 | 0.37 | 0.31 | 0.66 |
| 50k | 1.0 | up | 2.13 | 4.0 | 229.5 | 229.5 | 0.73 | 0.35 | 1.3 |
| 50k | 1.0 | yinon-hybrid | 2.05 | 0.69 | 36.5 | 26.5 | 0.95 | 0.43 | 14.7 |
| 50k | 1.0 | hybrid (n=6) | 1.77 | 0.30 | 3 | 2 | 0.65 | 0.34 | see caveat |
| 50k | 0.2 | up | 1.96 | 3.4 | 60 | 60 | 0.63 | 0.28 | 1.2 |
| 50k | 0.2 | yinon-hybrid | 2.25 | 0.71 | 38 | 29 | 1.00 | 0.43 | 21.4 |
| 50k | 0.2 | hybrid | 1.70 | 0.32 | 3 | 1.5 | 0.65 | 0.34 | 0.45 |

### Mixed (260 MB, 55% of bytes in 9 KB hashtable hashes)

| rate | hot | config | save s | fork ms | extra mem MB | child dirty MB | main cpu s | ping p99 ms | ping max ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 1.69 | 4.8 | 2 | 2 | 0.08 | 0.66 | 3.3 |
| 0 | - | yinon-hybrid | 1.53 | 4.7 | 2 | 2 | 0.09 | 0.90 | 14.9 |
| 0 | - | hybrid | 0.92 | 3.3 | 2.5 | 2 | 0.04 | 0.53 | 1.9 |
| 20k | 1.0 | up | 2.36 | 4.4 | 137 | 137 | 0.71 | 0.69 | 3.5 |
| 20k | 1.0 | yinon-hybrid | 1.53 | 2.6 | 91 | 87.5 | 0.48 | 0.29 | 10.4 |
| 20k | 1.0 | hybrid | 1.32 | 1.9 | 47 | 46.5 | 0.39 | 0.28 | 0.48 |
| 20k | 0.2 | up | 2.71 | 2.9 | 47 | 47 | 0.73 | 0.40 | 1.8 |
| 20k | 0.2 | yinon-hybrid | 1.63 | 2.5 | 72 | 69 | 0.47 | 0.26 | 8.5 |
| 20k | 0.2 | hybrid | 1.31 | 1.8 | 28 | 27 | 0.38 | 0.27 | 2.6 |
| 50k | 1.0 | up | 2.82 | 3.5 | 191.5 | 191.5 | 1.08 | 0.39 | 1.0 |
| 50k | 1.0 | yinon-hybrid | 2.19 | 2.7 | 143.5 | 138.5 | 1.09 | 0.66 | 15.1 |
| 50k | 1.0 | hybrid (n=6) | 2.57 | 2.0 | 104 | 103 | 1.13 | 0.63 | see caveat |
| 50k | 0.2 | up | 2.66 | 3.2 | 47 | 47 | 0.93 | 0.41 | 1.3 |
| 50k | 0.2 | yinon-hybrid | 1.81 | 2.5 | 85 | 80.5 | 0.88 | 0.34 | 14.3 |
| 50k | 0.2 | hybrid | 1.32 | 1.9 | 33 | 31.5 | 0.63 | 0.33 | 0.67 |

### Big (260 MB, 10 MB hashes and 300k-member zsets; random existing field/member per write)

| rate | hot | config | save s | fork ms | extra mem MB | main cpu s | ping p99 ms | ping max ms | load ops/s |
|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 1.59 | 4.7 | 1 | 0.06 | 0.69 | 1.9 | - |
| 0 | - | yinon-hybrid | 1.58 | 5.5 | 1 | 0.07 | 0.57 | 7.9 | - |
| 0 | - | hybrid | 1.62 | 5.9 | 0.5 | 0.06 | 0.64 | 5.0 | - |
| 20k | 1.0 | up | 1.68 | 3.3 | 99.5 | 0.40 | 0.25 | 0.38 | 19998 |
| 20k | 1.0 | yinon-hybrid | 1.78 | 3.4 | 102 | 0.46 | 0.27 | 8.6 | 19998 |
| 20k | 1.0 | hybrid | 1.68 | 3.1 | 98.5 | 0.41 | 0.23 | 1.2 | 19997 |
| 20k | 0.2 | up | 1.85 | 3.1 | 46.5 | 0.43 | 0.31 | 1.7 | 19998 |
| 20k | 0.2 | yinon-hybrid | 1.96 | 3.2 | 44 | 0.46 | 0.34 | 6.8 | 19997 |
| 20k | 0.2 | hybrid | 1.66 | 2.8 | 42 | 0.38 | 0.26 | 0.77 | 19997 |
| 50k | 1.0 | up | 1.77 | 3.2 | 161.5 | 0.53 | 0.32 | 0.88 | 49985 |
| 50k | 1.0 | yinon-hybrid | 2.78 | 3.7 | 171 | 1.03 | 0.73 | 14.4 | 47067 |
| 50k | 1.0 | hybrid | 2.35 | 3.6 | 170 | 0.76 | 0.53 | 3.3 | 48954 |
| 50k | 0.2 | up | 2.44 | 3.0 | 49 | 0.72 | 0.39 | 3.3 | 49398 |
| 50k | 0.2 | yinon-hybrid | 1.84 | 3.0 | 45 | 0.47 | 0.34 | 9.7 | 49659 |
| 50k | 0.2 | hybrid | 1.91 | 2.8 | 45 | 0.43 | 0.33 | 1.7 | 49990 |

### Reading the run

- **Big values now show their real cost, and it is the same for everyone that forks**: 100 MB of child copy-on-write at 20k
  writes/s uniform, 160-170 MB at 50k, 42-49 MB with the 20% hot set (bounded by the hot set's pages). Our hybrid, the
  teammate's hybrid and stock are within noise of each other here because all three serialize big values from a fork child;
  the hybrid designs neither help nor hurt on this dataset. This is the number a forkless design trades against its main-thread
  copies (runs 6 and 8: Valkey forkless 140-170 MB of parent growth plus 65-214 ms PING p99 on the same dataset).
- **Small and mixed repeat run 7** with the new generator: at 20k uniform ours is 3 MB / 0.27 ms fork / 0.36 ms PING max
  against 32.5 MB / 0.79 ms / 13.2 ms for the teammate's hybrid and 154.5 MB / 4.2 ms / 1.7 ms for stock. On mixed the
  big-value CoW remains for all three and is smallest for ours (47 vs 91 vs 137 MB at 20k) because our child finishes sooner.
- **The 20% hot set changes little for the small path** (3 MB either way for us, 32-38 MB for the teammate's hybrid) and
  cuts stock and big-value CoW by 2.5-4x, as expected once repeated writes land on already-copied pages. The teammate's
  hybrid keeps its 7-21 ms PING max in every cell with writes, unchanged from run 7.
- **Caveat, and the reason two cells have n=6: thermal throttling.** Our two 50k/uniform cells each had one rep where the
  CPU seconds of the main thread, the scan thread AND the child doubled at once (small: 4.18 s save, PING max 19.8 ms;
  mixed: 5.24 s, 21.9 ms) while the other rep was normal (1.57 s / 0.36 ms; 2.45 s / 0.8 ms). That signature is a clock drop,
  not a lock. Re-measuring those cells with frequency sampling confirmed it: package at 85-89 C, cores averaging 1.5-2.6 GHz
  with dips to 0.76 GHz (max 4.7), and save time tracking the average clock (1.40 s at 2.5 GHz, 2.25 s at 1.65 GHz). Every
  configuration in this run was affected to an unknown and uneven degree, since they ran back to back for 100 minutes:
  treat save-time and latency differences under about 25% as noise in this run; memory numbers do not depend on the clock.
  bench.py now records `cpu_mhz_min`, `cpu_mhz_avg`, `temp_c_start`, `temp_c_max` per cell and has a thermal gate
  (`--cool-below C`, `COOL=` in run.sh) that waits for the package to cool before each cell. A rerun with the gate, and with
  configurations interleaved per cell now that datasets load from the RDB cache in 2 s, is the clean way to get medians that
  are comparable across configurations.


## Run 10 (2026-09-25/26): run 9 on AWS, configurations interleaved per cell

Raw: `run10.csv`. Host: EC2 **c7i.4xlarge** (Xeon Platinum 8488C, 8 cores / 16 vCPUs, 30 GB, Ubuntu 24.04, kernel
6.8.0-1021-aws, no cpufreq exposed), server on 4 physical cores with both threads (vCPUs 0-3,8-11), load generator on the other
4 (4-7,12-15), dumps and dataset cache on tmpfs. Same binaries as run 9 (upstream 0d6266f2d, hybrid 41868cb93, teammate
1204d0970), plain builds on the instance. `run-interleaved.sh`: for every (dataset, rate, rep) each binary is started, loads
the dataset from the RDB cache, runs one cell and stops, so the three configurations see the same machine state. 2 reps per
cell; rep-to-rep spread is tight everywhere (our save times agree within 0.1 s in 17 of 18 cells), the opposite of run 9.

The run was interrupted three times by the FinOps NoTag-NoRun policy (FINOPS-416): the instance had no `owner`/`team` tags
and was stopped 12-22 minutes after each boot. Cells are self-contained and the CSV was trimmed to complete cells before each
resume, so the interruptions cost time, not data.

### Small (300 MB, all values eligible for the small path)

| rate | hot | config | save s | fork ms | extra mem MB | child dirty MB | main cpu s | ping p99 ms | ping max ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 2.55 | 4.9 | 1.5 | 3.5 | 0.06 | 0.62 | 3.9 |
| 0 | - | yinon-hybrid | 2.34 | 0.84 | 1.5 | 1 | 0.05 | 0.64 | 9.8 |
| 0 | - | hybrid | 2.27 | 0.40 | 1 | 1 | 0.04 | 0.65 | 0.79 |
| 20k | 1.0 | up | 2.51 | 4.4 | 172 | 172 | 0.62 | 0.69 | 3.2 |
| 20k | 1.0 | yinon-hybrid | 2.45 | 0.98 | 35 | 28 | 0.66 | 0.65 | 7.5 |
| 20k | 1.0 | hybrid | 2.23 | 0.41 | 3 | 1 | 0.58 | 0.70 | 0.89 |
| 20k | 0.2 | up | 2.72 | 3.5 | 165.5 | 165.5 | 0.66 | 0.64 | 0.82 |
| 20k | 0.2 | yinon-hybrid | 2.60 | 0.99 | 35 | 28 | 0.69 | 0.65 | 8.8 |
| 20k | 0.2 | hybrid | 2.33 | 0.41 | 3 | 1 | 0.61 | 0.65 | 0.77 |
| 50k | 1.0 | up | 2.56 | 5.2 | 243 | 243 | 1.30 | 0.41 | 4.6 |
| 50k | 1.0 | yinon-hybrid | 2.42 | 0.99 | 41 | 28 | 1.44 | 0.51 | 11.5 |
| 50k | 1.0 | hybrid | 2.12 | 0.40 | 3 | 1 | 1.19 | 0.49 | 0.63 |
| 50k | 0.2 | up | 2.65 | 3.6 | 223 | 223 | 1.35 | 0.41 | 2.3 |
| 50k | 0.2 | yinon-hybrid | 2.57 | 0.98 | 40 | 28 | 1.54 | 0.56 | 10.6 |
| 50k | 0.2 | hybrid | 2.30 | 0.40 | 3 | 1 | 1.29 | 0.39 | 0.53 |

### Mixed (260 MB, 55% of bytes in 9 KB hashtable hashes)

| rate | hot | config | save s | fork ms | extra mem MB | child dirty MB | main cpu s | ping p99 ms | ping max ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 2.30 | 3.5 | 1.5 | 1.5 | 0.05 | 0.63 | 3.6 |
| 0 | - | yinon-hybrid | 1.87 | 3.1 | 2 | 1.5 | 0.06 | 0.62 | 9.2 |
| 0 | - | hybrid | 1.11 | 2.0 | 1 | 1 | 0.03 | 0.66 | 0.83 |
| 20k | 1.0 | up | 2.26 | 4.6 | 143.5 | 143.5 | 0.62 | 0.67 | 2.9 |
| 20k | 1.0 | yinon-hybrid | 1.83 | 4.0 | 108 | 105 | 0.62 | 0.68 | 10.4 |
| 20k | 1.0 | hybrid | 1.42 | 2.7 | 53 | 51 | 0.50 | 0.63 | 1.6 |
| 20k | 0.2 | up | 2.47 | 4.1 | 104.5 | 104.5 | 0.70 | 0.67 | 3.9 |
| 20k | 0.2 | yinon-hybrid | 1.98 | 3.4 | 75.5 | 71.5 | 0.66 | 0.65 | 7.7 |
| 20k | 0.2 | hybrid | 1.36 | 2.3 | 29.5 | 28 | 0.47 | 0.67 | 0.99 |
| 50k | 1.0 | up | 2.31 | 5.2 | 196 | 196 | 1.17 | 0.45 | 2.6 |
| 50k | 1.0 | yinon-hybrid | 1.92 | 4.0 | 152.5 | 147.5 | 1.17 | 0.48 | 7.0 |
| 50k | 1.0 | hybrid | 1.86 | 3.0 | 99 | 96 | 1.04 | 0.48 | 2.2 |
| 50k | 0.2 | up | 2.25 | 2.8 | 88 | 88 | 1.11 | 0.35 | 0.52 |
| 50k | 0.2 | yinon-hybrid | 1.91 | 2.6 | 75 | 70.5 | 0.98 | 0.59 | 6.3 |
| 50k | 0.2 | hybrid | 1.30 | 1.5 | 34 | 32 | 0.78 | 0.50 | 0.61 |

### Big (260 MB, 10 MB hashes and 300k-member zsets; random existing field/member per write)

| rate | hot | config | save s | fork ms | extra mem MB | main cpu s | ping p99 ms | ping max ms |
|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 1.99 | 3.9 | 1 | 0.03 | 0.65 | 3.6 |
| 0 | - | yinon-hybrid | 2.00 | 3.3 | 1 | 0.05 | 0.62 | 7.7 |
| 0 | - | hybrid | 1.97 | 3.7 | 1 | 0.05 | 0.63 | 2.8 |
| 20k | 1.0 | up | 2.09 | 2.9 | 115.5 | 0.64 | 0.67 | 0.82 |
| 20k | 1.0 | yinon-hybrid | 2.25 | 3.0 | 120 | 0.70 | 0.75 | 5.6 |
| 20k | 1.0 | hybrid | 2.34 | 2.7 | 121.5 | 0.65 | 0.73 | 2.7 |
| 20k | 0.2 | up | 1.88 | 2.8 | 43 | 0.49 | 0.66 | 2.1 |
| 20k | 0.2 | yinon-hybrid | 1.98 | 3.1 | 44 | 0.54 | 0.65 | 4.8 |
| 20k | 0.2 | hybrid | 2.02 | 3.1 | 44 | 0.53 | 0.63 | 2.2 |
| 50k | 1.0 | up | 2.23 | 3.4 | 174 | 1.31 | 0.43 | 2.9 |
| 50k | 1.0 | yinon-hybrid | 2.14 | 3.8 | 172 | 1.29 | 0.41 | 5.3 |
| 50k | 1.0 | hybrid | 2.16 | 3.5 | 172.5 | 1.29 | 0.40 | 2.9 |
| 50k | 0.2 | up | 1.96 | 2.8 | 45 | 1.09 | 0.37 | 2.0 |
| 50k | 0.2 | yinon-hybrid | 1.97 | 2.8 | 45 | 1.14 | 0.46 | 6.0 |
| 50k | 0.2 | hybrid | 1.92 | 3.0 | 45 | 1.07 | 0.40 | 1.5 |

### Reading the run

- **This is the clean version of run 9.** No thermal drift, no order effect, rep spreads of a few percent. The conclusions
  of runs 7 and 9 hold on a server CPU: on the small path our hybrid saves in 2.1-2.4 s against 2.3-2.6 s for the teammate's
  hybrid and 2.5-2.7 s for stock, with a 0.4 ms fork (his 1.0, stock 3.5-5.2), 3 MB of extra memory (his 35-41, stock 165-243)
  and a PING max of 0.5-0.9 ms (his 7.5-11.5, stock 0.8-4.6).
- **Mixed is where the two hybrids differ most**: 53 MB vs 108 MB extra memory at 20k uniform (stock 143.5), 99 vs 152.5 at
  50k (stock 196), and save time 1.1-1.9 s vs 1.8-2.0 s vs 2.3 s. Both children copy the pages of the 9 KB hashes as they are
  written; ours finishes sooner and keeps the headers and small values out of the child.
- **Big is a wash for everything that forks**, as it must be: 116-123 MB at 20k uniform, 172-175 MB at 50k, 43-45 MB with the
  hot set, for all three. The only difference on this dataset is the teammate's PING max of 4.8-7.7 ms against 1.5-2.9 ms for
  ours and 0.8-3.6 ms for stock.
- **The 20% hot set** behaves as in run 9: it cuts stock and big-value copy-on-write by 2-4x and changes nothing for our
  small path.
- **PING p99 is 0.4-0.7 ms for every configuration here**, higher than the 0.25-0.35 ms the laptop showed: the probe runs
  from Python on the load cores and a virtualized network stack adds its share. It is the same for all three, so it does not
  affect the comparison; PING max does, and it separates the three designs clearly.
- Main-thread CPU during the save is at or below stock in every small and mixed cell for ours; the teammate's hybrid is
  5-15% above stock at 50k on small (its parent-side helper handshake).


## Copy-on-write sources other than big values (2026-09-26, `cow-sources.py`)

Mixed dataset (260 MB), write traffic at 20k/s on the small classes only (strings, lists, sets; the 9 KB hashes untouched), so
every dirtied page in the child is a parent mechanism other than big-value CoW. Laptop, plain build 41868cb93, one save per
variant, measured 3 s into the traffic.

| variant | our hybrid: child dirty MB | stock: child dirty MB | INFO memory during the save |
|---|---|---|---|
| base (4 pipelined clients) | 3 | 95 | clients 2 KB |
| + replica (diskless sync, 1 MB backlog churning) | 3 | 97 | slaves 37 KB, backlog 1 MB |
| + AOF (appendfsync everysec) | 3 | 97 | aof_buf 3 KB |
| + 64 pipelined clients | 3 | 92 | clients 2 KB |

The 3 MB floor is the same as an idle save's 1-3 MB and is mostly the child's own working set (rio buffer, stack, allocator
metadata), not parent pages. Adding a replica, AOF or 64 clients moved nothing at this rate: the reply buffer is 16 KB per
client and reused in place, the default backlog is 1 MB, the AOF buffer a few KB. On this workload there is nothing left to
mark DONTFORK. Where it can matter in production: a churning replication backlog under a heavy write stream (CoW bounded by
min(backlog size, stream bytes during the save); 50 MB/s x 2 s = 100 MB, the size of the big-value CoW), and thousands of
active clients' reply buffers and reply lists. Both are single allocation sites (`replBufBlock`, `c->buf`/`clientReplyBlock`),
never read by any fork child, and `zfree` is already range-aware, so moving them into the arena is cheap; it should be done
against a measurement with a heavy replication stream first.


## Run 11 (2026-09-26): mixed dataset, our hybrid vs Valkey forkless vs Valkey fork, c7i.4xlarge

Raw: `run11.csv`. Same host and layout as run 10 (server on 4 physical cores with both threads, load on the other 4, tmpfs).
Binaries: `hybrid` 41868cb93 (plain), `valkey-forkless` and `valkey-fork` from Valkey unstable 06d35aca6 built on the instance
(`--forkless-infrastructure-enabled yes --bgsave-default-method forkless` for the forkless rows). Interleaved per cell, 2 reps.
Mixed = 800k strings x 50 B, 200k 1-element lists, 200k 1-element sets, 16k hashtable hashes of 64 x 96 B (about 9 KB); 260 MB;
writes hit a random existing field of the hashes, same-size overwrites elsewhere.

| rate | keys | config | save s | fork ms | extra mem MB | main cpu s | threads cpu s | PING p99 ms | PING max ms | load p99 ms | load max ms | load ops/s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| idle | - | valkey-fork | 2.18 | 3.3 | 1 | 0.04 | 0 | 0.65 | 2.4 | - | - | - |
| idle | - | valkey-forkless | 2.57 | 0 | 1 | 0.60 | 2.2 | 1.11 | 1.2 | - | - | - |
| idle | - | hybrid | 1.40 | 2.2 | 2 | 0.03 | 1.1 | 0.61 | 1.2 | - | - | - |
| 20k | uniform | valkey-fork | 2.21 | 4.8 | 141 | 0.63 | 0 | 0.59 | 3.8 | 0.64 | 5.7 | 19998 |
| 20k | uniform | valkey-forkless | 3.14 | 0 | 1.5 | 1.07 | 2.6 | 0.98 | 1.1 | 1.74 | 12.4 | 19633 |
| 20k | uniform | hybrid | 1.41 | 2.4 | 52.5 | 0.49 | 1.1 | 0.61 | 1.2 | 0.63 | 3.7 | 19998 |
| 20k | 20% hot | valkey-fork | 2.17 | 4.1 | 100.5 | 0.59 | 0 | 0.60 | 1.5 | 0.62 | 4.8 | 19997 |
| 20k | 20% hot | valkey-forkless | 2.99 | 0 | 1 | 1.09 | 2.5 | 0.96 | 1.1 | 1.14 | 12.2 | 19898 |
| 20k | 20% hot | hybrid | 1.32 | 2.3 | 29 | 0.44 | 1.1 | 0.69 | 2.0 | 0.64 | 3.6 | 19998 |
| 50k | uniform | valkey-fork | 2.31 | 5.0 | 201 | 1.22 | 0 | 0.47 | 2.3 | 0.29 | 6.6 | 49995 |
| 50k | uniform | valkey-forkless | 3.10 | 0 | 1.5 | 1.84 | 2.7 | 1.06 | 1.2 | 1.51 | 17.1 | 48876 |
| 50k | uniform | hybrid | 2.15 | 2.8 | 104.5 | 1.21 | 1.2 | 0.39 | 2.8 | 0.30 | 4.9 | 49993 |
| 50k | 20% hot | valkey-fork | 2.21 | 4.7 | 131 | 1.12 | 0 | 0.39 | 2.9 | 0.31 | 6.2 | 49995 |
| 50k | 20% hot | valkey-forkless | 2.99 | 0 | 2 | 1.90 | 2.6 | 0.68 | 1.0 | 0.56 | 16.4 | 49784 |
| 50k | 20% hot | hybrid | 1.36 | 2.3 | 34.5 | 0.85 | 1.1 | 0.41 | 2.0 | 0.37 | 4.2 | 49994 |

### Reading the run

- **Memory: forkless wins outright on this dataset.** 1-2 MB of extra memory in every cell against 29-105 MB for us and
  100-201 MB for Valkey's fork. The reason is the value sizes: the biggest value here is a 9 KB hash, which Valkey copies on the
  main thread before it is written for a few microseconds, so nothing is ever forked and nothing is copied on write. Our 29-105 MB
  is the child's copy-on-write on exactly those hashes, the class we send to the child.
- **Everything the main thread does, forkless pays for on the main thread.** Its main-thread CPU is 0.6 s with no traffic at all
  (the snapshot cut and the value copies of the walk) and 1.07-1.9 s under writes, 1.5-2.2x ours, and its save takes 2.6-3.1 s
  against our 1.3-2.2 s and Valkey fork's 2.2-2.3 s. Command latency shows the same thing: load p99 1.1-1.7 ms against our
  0.3-0.6 ms, load max 12-17 ms against our 3.6-4.9 ms, PING p99 about 1.0 ms against 0.4-0.7 ms for the two fork-based
  designs, and at 50k writes/s it is the only configuration that misses the offered rate (48.9k of 50k).
- **PING max is where forkless looks good here (1.0-1.2 ms)**: no fork, so no fork stall. Ours is 1.2-2.8 ms, which is the
  fork of the page tables for the 16k hashes. On the big dataset in runs 6 and 8 the same forkless design showed 65-214 ms PING
  p99 because 10 MB values are copied on the main thread; the copy cost is proportional to value size and this dataset's values
  are small enough to hide it.
- **The trade in one line for mixed data**: forkless buys about 50-100 MB of peak memory per save on a 260 MB dataset for a
  permanent 1.5-2x main-thread cost during saves, 3x command latency p99, 3-4x command latency max and 40% longer saves. Our
  design keeps the command path at stock and pays copy-on-write only for values above the small-value cap; where that cap sits
  (4 KB today) is the lever that trades between the two, since 9 KB hashes serialized on the scan thread would take the 29-105 MB
  away at the cost of more scan-thread work.


## Run 12 (2026-09-26): 4 GB datasets, our hybrid vs upstream vs Valkey forkless, c7i.4xlarge

Raw: `run12.csv`, driver `run4g.sh` (per-dataset scale, tmpfs remounted to 24 GB, a watcher deleting the dump files of
configurations not running so three 3 GB dumps plus two caches fit). Host: a fresh c7i.4xlarge (i-00fe113633e1d929e, 30 GB),
server on vCPUs 0-3,8-11, load on 4-7,12-15, dumps and dataset cache on tmpfs. Binaries built on the instance: `up` = upstream
0d6266f2d, `hybrid` = 54b7d4f0c (`--hybrid-snapshot yes`, cap 4 KB), `valkey-forkless` = Valkey unstable 06d35aca6
(`--forkless-infrastructure-enabled yes --bgsave-default-method forkless`). Interleaved per cell, 2 reps, every save `ok`, no
hard-mark aborts. Scales: small 13.5 (18.9 M keys, 4.1 GB), mixed 16 (19.5 M keys, 4.0 GB), big 16 (240 keys, 3.9 GB).
**The big dataset changed for this run**: it now has a class of 1M-field hashes (16 x about 100 MB) beside 192 x 100k-field
hashes (10 MB) and 32 zsets of 300k; runs 4-11 had 22 x 100k-field hashes only. Columns: `peak` = parent RssAnon + child
Private_Dirty (the memory the machine must have), `extra` = peak minus the parent's RSS before the save, `wavg/wp99/wmax` =
load-generator latency per pipelined batch, `ops` = achieved writes/s against the offered rate. Medians of 2 reps; ranges where
the reps differ materially.

### Small (4.1 GB, 18.9 M keys: 100-byte strings and 10-field listpack hashes)

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 33.8 | 34.4 | 4109 | 2 | 0.46 | 0 | 31.3 | - | - | - | - |
| 0 | - | hybrid | 31.3 | 1.6 | 4030 | 2 | 0.41 | 31.0 | 1.8 | - | - | - | - |
| 0 | - | valkey-forkless | 36.1 | 0 | 3911 | 0.5 | 10.7 | 35.2 | 1.7 | - | - | - | - |
| 20k | 1.0 | up | 35.1 | 33.6 | 6408 | 2380 | 7.7 | 0 | 30.0 | 19994 | 0.218 | 0.60 | 34.5 |
| 20k | 1.0 | hybrid | 31.5 | 1.6 | 4036 | 8 | 6.9 | 31.2 | 1.0 | 19999 | 0.220 | 0.63 | 2.5 |
| 20k | 1.0 | valkey-forkless | 46.0 | 0 | 3904 | 9 | 17.2 | 41.3 | 1.7 | 19980 | 0.302 | 3.41 | 7.0 |
| 50k | 1.0 | up | 35.6 | 38.0 | 7334 | 3306 | 13.9 | 0 | 36.1 | 49982 | 0.109 | 0.45 | 39.5 |
| 50k | 1.0 | hybrid | 29.3 | 1.6 | 4036 | 7.5 | 11.8 | 29.1 | 1.4 | 49998 | 0.134 | 0.49 | 3.1 |
| 50k | 1.0 | valkey-forkless | 41.9 | 0 | 3916 | 20.5 | 25.6 | 40.9 | 2.7 | 49999 | 0.202 | 1.25 | 4.5 |
| 50k | 0.2 | up | 35.3 | 40.2 | 6910 | 2882 | 14.5 | 0 | 38.4 | 49980 | 0.095 | 0.33 | 41.3 |
| 50k | 0.2 | hybrid | 29.7 | 1.6 | 4036 | 8 | 12.8 | 29.5 | 1.2 | 49999 | 0.118 | 0.31 | 3.6 |
| 50k | 0.2 | valkey-forkless | 41.0 | 0 | 3906 | 11.5 | 23.5 | 39.7 | 2.6 | 49999 | 0.183 | 1.12 | 4.9 |

### Mixed (4.0 GB, 19.5 M keys: 45% of bytes in small values, 55% in 256k hashtable hashes of about 9 KB)

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 36.9 | 36.7 | 3979 | 2.5 | 0.52 | 0 | 35.8 | - | - | - | - |
| 0 | - | hybrid | 18.7 | 16.6 | 3909 | 2 | 0.27 | 18.5 | 17.0 | - | - | - | - |
| 0 | - | valkey-forkless | 40.3 | 0 | 3900 | 1 | 11.0 | 37.7 | 1.6 | - | - | - | - |
| 20k | 1.0 | up | 36.0 | 38.4 | 6223 | 2324 | 8.4 | 0 | 37.5 | 19995 | 0.205 | 0.63 | 39.1 |
| 20k | 1.0 | hybrid | 23.3 | 18.7 | 4772 | 852 | 5.8 | 19.1 | 16.6 | 20000 | 0.194 | 0.65 | 20.1 |
| 20k | 1.0 | valkey-forkless | 44.1 | 0 | 3828 | 7 | 15.8 | 39.2 | 1.7 | 18970 (missed) | 0.346 | 7.1 | 13.7 |
| 50k | 1.0 | up | 37.4 | 41.9 | 7058 | 3148 | 14.8 | 0 | 38.8 | 49981 | 0.088 | 0.50 | 43.6 |
| 50k | 1.0 | hybrid | 31.3 | 17.9 | 5492 | 1576 | 14.3 | 18.7 | 15.5 | 49995 | 0.085 | 0.40 | 20.9 |
| 50k | 1.0 | valkey-forkless | 44.4 | 0 | 3861 | 15.5 | 23.6 | 40.4 | 1.9 | 46490 (missed) | 0.322 | 12.6 | 17.6 |
| 50k | 0.2 | up | 36.0 | 42.8 | 5899 | 1988 | 14.8 | 0 | 40.6 | 49982 | 0.079 | 0.32 | 44.5 |
| 50k | 0.2 | hybrid | 21.8 | 18.7 | 4416 | 506 | 9.6 | 18.8 | 16.9 | 49996 | 0.082 | 0.33 | 20.8 |
| 50k | 0.2 | valkey-forkless | 45.3 | 0 | 3827 | 14 | 26.3 | 42.1 | 1.25 | 49203 | 0.166 | 0.91 | 16.9 |

### Big (3.9 GB, 240 keys: 16 hashes of 1M fields (about 100 MB), 192 hashes of 100k fields (10 MB), 32 zsets of 300k)

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms | stall s | blocked clients |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 30.2 | 24-39 | 3890 | 1 | 0.43 | 0 | 1.1-35.6 | - | - | - | - | - | 0 |
| 0 | - | hybrid | 31.2 | 24-33 | 3800 | 1.5 | 0.45 | 0 | 24-29 | - | - | - | - | - | 0 |
| 0 | - | valkey-forkless | 31.8 | 0 | 3639 | 1 | 0.68 | 31.7 | 1.2 | - | - | - | - | - | 0 |
| 20k | 1.0 | up | 32.5 | 31-35 | 5628 | 1830 | 7.5 | 0 | 28.9 | 19995 | 0.224 | 0.70 | 33.7 | 0 | 0 |
| 20k | 1.0 | hybrid | 31.3 | 26-28 | 5586 | 1787 | 7.2 | 0 | 25.8 | 19997 | 0.223 | 0.71 | 28.4 | 0 | 0 |
| 20k | 1.0 | valkey-forkless | 32.9 | 0 | 3606 | 1 | 1.1 | 32.8 | 1.4 | 9689 (48%) | 0.94 | 0.65 | 25672-29442 | 9-10 | 7 |
| 50k | 1.0 | up | 33.2 | 26-34 | 6546 | 2748 | 11.9 | 0 | 29.7 | 49986 | 0.133 | 0.56 | 31.1 | 0 | 0 |
| 50k | 1.0 | hybrid | 33.7 | 26-28 | 6557 | 2759 | 12.0 | 0 | 26.7 | 49989 | 0.150 | 0.61 | 28.8 | 0 | 0 |
| 50k | 1.0 | valkey-forkless | 33.4 | 0 | 3606 | 1 | 1.3 | 33.4 | 0.9 | 24723 (49%) | 0.81 | 0.68 | 30136-32759 | 10-11 | 14 |
| 50k | 0.2 | up | 32.0 | 33-34 | 4398 | 599 | 9.5 | 0 | 30.4 | 49984 | 0.142 | 0.65 | 34.8 | 0 | 0 |
| 50k | 0.2 | hybrid | 32.5 | 25-26 | 4398 | 599 | 9.8 | 0 | 22.3 | 49990 | 0.143 | 0.63 | 27.0 | 0 | 0 |
| 50k | 0.2 | valkey-forkless | 33.8 | 0 | 3607 | 2 | 5.9 | 33.8 | 1.2 | 35355 (71%) | 0.31 | 0.47 | 19708-20518 | 6-8 | 14 |

### Reading the run

- **The 300 MB conclusions hold at 4 GB and the absolute numbers are now operator-sized.** Small: upstream needs 7.3 GB of
  memory to save a 4 GB dataset at 50k writes/s (3.3 GB of copy-on-write, over 80% of the data), a 34-40 ms fork stall that
  lands on PING max and write max alike; ours saves 6 s faster with 8 MB extra, a 1.6 ms stall and a 3 ms write max.
  Forkless keeps memory at 9-20 MB but its save is 40-50% longer than ours, its main thread burns 17-26 CPU-seconds against
  7-13, and write p99 is 2-5x (3.4 ms at 20k). Nobody misses the offered rate on small.
- **Mixed is where the cap costs us, now in gigabytes.** The 256k 9 KB hashes are forkable: 2.3 GB of page tables give a
  17-19 ms stall (upstream 37-43) and their copy-on-write is 0.5-1.6 GB (upstream 2.0-3.1). Forkless stays at 7-16 MB but
  misses the offered rate at 20k (94.9%) and 50k uniform (93%), with write p99 of 7-13 ms against 0.4-0.65 for the two
  fork-based designs and 42-45 s saves against our 22-31. Our save is the shortest in every mixed cell because the scan thread
  and the child overlap; idle it is half of upstream (18.7 vs 36.9 s).
- **Big is fork parity for us and a failure mode for forkless.** Upstream and hybrid agree within noise on every column
  (1.8 GB and 2.7 GB of copy-on-write at 20k and 50k, 0.6 GB with the hot set, 25-35 ms stalls). Forkless with 1M-field
  hashes: a write to a hash under serialization waits until the whole 100 MB hash is written, so the load generator saw
  20-33 s maximum write latency, 6-11 s of stalled seconds per save, 7-14 clients blocked at the peak, and delivered
  48%, 49% and 71% of the offered rate at 20k, 50k uniform and 50k hot. Its p99 stays at 0.5-0.7 ms because the blocked
  writes are few; they are just very long.
- **Base RSS differs between binaries for the same data** (small: up 4186 loaded fresh / 4028 from cache, hybrid 4028, Valkey
  3926): compare `extra` across configurations and `peak` within one.
- The scan thread's CPU (`threads cpu s`) equals the save duration on small and mixed: it serializes for the whole save, on a
  core the fork child would otherwise use. Forkless's background thread does the same for longer.


## Run 13 (2026-09-26): 4 GB datasets whose big component is 1M-field hashes, our hybrid vs upstream vs Valkey forkless

Raw: `run13.csv`, driver `run13.sh` (same host, binaries and layout as run 12; caches cleared first). Two new datasets, both at
scale 16 so the earlier names stay comparable: **mixed1m** = 12.8 M strings x 50 B, 3.2 M one-element lists, 3.2 M one-element
sets and 24 hashtable hashes of 1M fields x 64 B (about 90 MB each): 19.2 M keys, 4.0-4.2 GB, roughly half the bytes small and
half in the big hashes; **big1m** = 36 hashes of 1M fields and 32 zsets of 300k members: 68 keys, 3.8-4.0 GB. Same matrix
(idle, 20k, 50k uniform, 50k on a 20% hot set; 2 reps; interleaved per cell), every save `ok`, no hard-mark aborts. Values as
rep a / rep b.

### mixed1m

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 40.6 / 43.9 | 40 / 29 | 4232 / 4073 | 4 / 1 | 0.6 | 0 | 38.5 / 30.0 | - | - | - | - | - | 0 |
| 0 | - | hybrid | 41.7 / 42.6 | 13.6 / 14.1 | 4075 / 4074 | 2 / 1 | 0.6 | 19.9 | 13.4 / 14.0 | - | - | - | - | - | 0 |
| 0 | - | valkey-forkless | 50.7 / 50.8 | 0 | 4106 / 4008 | 1 | 11.9 / 11.2 | 41.0 / 43.9 | 2.1 / 2.3 | - | - | - | - | - | 0 |
| 20k | 1.0 | up | 43.7 / 42.4 | 30 / 29 | 6584 / 6549 | 2512 / 2476 | 9.9 / 9.6 | 0 | 26.7 / 28.8 | 19997 | 0.21 | 0.64 | 30.7 / 30.4 | 0 | 0 |
| 20k | 1.0 | hybrid | 41.1 / 41.6 | 17.6 / 16.9 | 5321 / 5327 | 1248 / 1254 | 9.0 / 9.9 | 18.7 / 18.1 | 15.2 / 17.5 | 19999 | 0.20 / 0.21 | 0.65 | 18.8 | 0 | 0 |
| 20k | 1.0 | valkey-forkless | 49.9 / 46.6 | 0 | 4011 / 4010 | 4 / 3 | 14.4 / 13.5 | 47.4 / 44.4 | 1.9 / 1.8 | 15109 / 14981 (75%) | 0.63 | 1.51 / 1.46 | 22756 / 22375 | 6 / 7 | 9 |
| 50k | 1.0 | up | 46.2 / 40.6 | 31 / 41 | 7352 / 7298 | 3279 / 3225 | 18.7 / 16.2 | 0 | 28.2 / 36.9 | 49988 | 0.08 | 0.36 / 0.41 | 32.2 / 42.4 | 0 | 0 |
| 50k | 1.0 | hybrid | 41.4 / 40.0 | 14.9 / 16.1 | 5819 / 5806 | 1746 / 1733 | 17.0 / 16.8 | 18.2 / 18.4 | 12.7 / 13.3 | 49999 | 0.09 | 0.41 / 0.35 | 16.9 / 17.8 | 0 | 0 |
| 50k | 1.0 | valkey-forkless | 44.5 / 46.7 | 0 | 4014 / 4015 | 7 / 8 | 17.7 / 18.5 | 43.8 / 46.2 | 1.5 | 38028 / 38221 (76%) | 0.38 | 1.41 | 21414 / 22076 | 10 / 11 | 16 |
| 50k | 0.2 | up | 45.4 / 45.5 | 41 / 31 | 5893 / 5894 | 1820 / 1821 | 17.6 / 17.1 | 0 | 41.1 / 30.6 | 49988 | 0.08 | 0.26 / 0.33 | 42.9 / 31.9 | 0 | 0 |
| 50k | 0.2 | hybrid | 41.5 / 42.0 | 14.9 / 17.6 | 4410 / 4409 | 337 / 336 | 16.2 / 16.5 | 18.4 / 18.7 | 14.3 / 14.5 | 49999 | 0.09 | 0.45 / 0.50 | 16.9 / 19.2 | 0 | 0 |
| 50k | 0.2 | valkey-forkless | 45.1 / 45.4 | 0 | 4015 | 8 | 24.1 / 24.6 | 43.3 / 42.4 | 1.5 / 2.1 | 46753 / 46894 (94%) | 0.30 / 0.29 | 1.40 / 1.41 | 3553 / 3311 | 32 / 27 | 14 / 15 |

### big1m

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 35.2 / 34.6 | 37 / 25 | 3930 / 3850 | 1 | 0.5 | 0 | 33.8 / 25.2 | - | - | - | - | - | 0 |
| 0 | - | hybrid | 36.3 / 34.9 | 24 / 33 | 3850 | 1 | 0.5 | 0 | 25.0 / 30.4 | - | - | - | - | - | 0 |
| 0 | - | valkey-forkless | 35.7 / 35.2 | 0 | 3900 / 3754 | 0 / 1 | 0.75 / 0.73 | 35.6 / 35.1 | 1.2 / 0.9 | - | - | - | - | - | 0 |
| 20k | 1.0 | up | 34.6 / 33.7 | 34 / 30 | 5763 / 5735 | 1915 / 1887 | 8.0 / 7.8 | 0 | 34.2 / 29.4 | 19995 | 0.21 | 0.67 | 35.7 / 30.5 | 0 | 0 |
| 20k | 1.0 | hybrid | 35.8 / 35.5 | 26 / 26 | 5796 / 5793 | 1947 / 1944 | 8.0 / 8.2 | 0 | 24.7 / 23.4 | 19996 | 0.22 | 0.68 | 27.0 / 27.0 | 0 | 0 |
| 20k | 1.0 | valkey-forkless | 35.0 / 34.3 | 0 | 3754 | 1 | 0.9 / 1.1 | 35.0 / 34.2 | 0.9 / 0.8 | 8407 / 8656 (43%) | 1.22 / 1.05 | 0.61 / 0.68 | 33834 / 34059 | 7 / 5 | 7 |
| 50k | 1.0 | up | 35.9 / 35.9 | 27 / 36 | 6691 / 6689 | 2843 / 2841 | 16.2 / 16.3 | 0 | 26.8 / 35.8 | 49982 | 0.12 | 0.31 / 0.32 | 28.2 / 37.4 | 0 | 0 |
| 50k | 1.0 | hybrid | 36.0 / 34.4 | 30 / 27 | 6696 / 6661 | 2847 / 2812 | 16.1 / 15.6 | 0 | 28.9 / 26.0 | 49985 | 0.12 | 0.31 / 0.33 | 31.5 / 28.9 | 0 | 0 |
| 50k | 1.0 | valkey-forkless | 33.3 / 36.5 | 0 | 3754 | 0 / 1 | 1.1 / 1.3 | 33.2 / 36.4 | 1.4 / 1.5 | 22055 / 19430 (41%) | 0.79 / 0.89 | 0.30 / 0.33 | 32993 / 35302 | 10 / 9 | 10 |
| 50k | 0.2 | up | 32.7 / 35.8 | 37 / 33 | 4462 / 4463 | 614 | 13.5 / 14.9 | 0 | 35.5 / 31.9 | 49980 | 0.12 | 0.33 / 0.31 | 38.2 / 34.4 | 0 | 0 |
| 50k | 0.2 | hybrid | 31.4 / 34.7 | 26 / 29 | 4463 | 614 | 13.2 / 14.5 | 0 | 25.4 / 28.3 | 49987 | 0.11 | 0.30 / 0.31 | 27.6 / 30.9 | 0 | 0 |
| 50k | 0.2 | valkey-forkless | 35.7 / 36.1 | 0 | 3754 | 1 / 0 | 3.4 / 2.8 | 35.6 / 36.0 | 0.9 | 24087 / 23089 (47%) | 0.73 / 0.74 | 0.18 / 0.31 | 32494 / 31801 | 5 / 3 | 10 |

### Reading the run

- **Forkless with 1M-field hashes cannot serve writes to them.** A write that lands on the hash under serialization is blocked
  until the whole 90 MB hash is written: 20-35 s maximum write latency in every traffic cell of both datasets, 7-16 clients
  blocked at the peak, 5-11 stalled seconds per save (27-32 with the hot set on mixed1m, where 5 hot hashes take most of the
  writes), and 41-47% of the offered rate delivered on big1m, 75-76% on mixed1m uniform. Its p99 stays under 1.5 ms because
  the blocked writes are few, so a p99 dashboard would not show it; the achieved rate and the max do.
- **On big1m upstream and hybrid are the same save**, as on run 12's big: 1.9 GB and 2.8 GB of copy-on-write at 20k and 50k,
  0.6 GB with the hot set, 25-37 ms stalls, full rate, write max 27-38 ms (the stall). Everything is fork-class, so the hybrid
  adds nothing and costs nothing.
- **On mixed1m the hybrid pays copy-on-write for the hashes only**: 1.25 GB vs 2.5 GB (20k), 1.7 GB vs 3.25 GB (50k),
  0.34 GB vs 1.8 GB (hot set) against upstream, with a 14-18 ms stall against 29-41 ms, the same write latency as upstream and
  the full rate. Peak memory to save 4 GB at 50k: upstream 7.3 GB, hybrid 5.8 GB, forkless 4.0 GB.
- **Save time did not halve on mixed1m as it did on run 12's mixed** (41-42 s vs upstream 40-46 s, idle 41.7 vs 40.6). The
  scan thread finished its 2 GB of small values in about 20 s (`threads cpu s` = 18-20) but the child spent about 40 s
  serializing 24 hashes of 1M fields, one at a time, and while it is inside a hash it does not drain the pipe, so the scan
  thread blocks on the 1 MB pipe buffer instead of running ahead. With 9 KB hashes (run 12 mixed) the child's units of work
  were small and the two overlapped. Fix on our side: let the scan thread queue completed 64 KB blocks in memory (bounded by
  the retained-bytes mark) rather than blocking on the pipe, or give the child a reader thread. Filed as TASK-1.27.
- Forkless's idle save on mixed1m is 25% longer than either fork-based one (50.7 s) and its main thread spends 11-25
  CPU-seconds per save against our 0.6-17.


## Run 14 (2026-09-27, lost): our hybrid vs the teammate's hybrid on the 4 GB datasets

Started 00:12 UTC on the run 12/13 host (i-00fe113633e1d929e) with `run14.sh`: `hybrid` (54b7d4f0c) vs `yinon-hybrid`
(1204d0970, `--bgsave-mode hybrid --forkless-string-max 4096`), datasets small (13.5), mixed, mixed1m, big1m (16), rates
0/20k/50k uniform and 50k on the 20% hot set, two passes of one rep each, interleaved per cell. The instance powered off on its
own shutdown timer at 03:58 UTC and was then no longer available, so `~/run14.csv` was never fetched. The one cell seen in the
log before the connection dropped, small idle: yinon-hybrid save 30.3 s, fork 9.3 ms, extra 4 MB, PING p99 0.58 ms, **PING max
147.9 ms** (ours in run 12: 31.3 s, 1.6 ms, 2 MB, 0.60 ms, 1.8 ms; his PING max at 300 MB in run 10 was 7.5-11.5 ms, so the
parent-side helper handshake appears to scale with the dataset). One cell, no conclusion. Rerun with the recipe above on a new
host; copy the CSV off the host after every dataset.


## Run 15 (2026-09-27): single core, mixed at 4 GB, our hybrid vs upstream vs Valkey forkless

Raw: `run15.csv`, driver `run15.sh`. Fresh c7i.4xlarge (i-003628ddea3294b66, same layout as runs 12-13). The only change from
run 12: `SERVER_CPUS=0`, so the server, its scan thread, its fork child and Valkey's background thread all run on vCPU 0 with
its SMT sibling vCPU 8 idle; load generator on vCPUs 4-7,12-15. Mixed dataset at scale 16 (19.5 M keys, 3.9 GB, 256k hashtable
hashes of 9 KB). Binaries: `up` 0d6266f2d, `hybrid` 9e21ef6c3 (src as 54b7d4f0c), `valkey-forkless` 06d35aca6. 2 reps,
interleaved per cell, every save `ok`, no hard-mark aborts. Values as rep a / rep b.

| rate | hot | config | save s | fork ms | peak MB | extra MB | main cpu s | threads cpu s | child cpu s | ping p99 ms | ping max ms | ops | wavg ms | wp99 ms | wmax ms | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | - | up | 38.0 / 41.5 | 41 / 32 | 4064 / 3910 | 4 / 1 | 0.35 | 0 | 37.6 / 41.0 | 1.70 / 1.63 | 37.5 / 33.4 | - | - | - | - | - | 0 |
| 0 | - | hybrid | 42.6 / 41.4 | 17 / 19 | 3919 / 3906 | 2 / 1 | 0.34 | 23.0 / 23.1 | 19.2 / 17.9 | 3.37 / 3.04 | 14.9 / 16.4 | - | - | - | - | - | 0 |
| 0 | - | valkey-forkless | 48.1 / 50.9 | 0 | 3943 / 3830 | 1 | 10.8 / 11.0 | 36.4 / 39.1 | 0 | 3.83 / 3.78 | 5.0 / 4.8 | - | - | - | - | - | 0 |
| 20k | 1.0 | up | 50.3 / 53.2 | 35 / 59 | 6601 / 6640 | 2680 / 2735 | 7.2 / 7.6 | 0 | 43.1 / 45.6 | 3.29 / 3.36 | 31.8 / 58.0 | 19996 / 19990 | 0.23 / 0.24 | 3.04 / 3.15 | 35.8 / 60.4 | 0 | 0 |
| 20k | 1.0 | hybrid | 47.7 / 49.3 | 30 / 32 | 5207 / 5241 | 1306 / 1328 | 6.9 / 7.2 | 21.8 / 22.9 | 19.0 / 19.2 | 4.17 / 3.99 | 28.4 / 31.0 | 19996 | 0.33 | 3.98 / 3.96 | 31.8 / 32.7 | 0 | 0 |
| 20k | 1.0 | valkey-forkless | 56.6 / 59.3 | 0 | 3837 / 3853 | 8 | 16.5 / 16.9 | 37.5 / 39.5 | 0 | 2.41 | 3.5 / 3.7 | 17663 / 17548 (88%) | 0.74 / 0.79 | 11.8 / 12.3 | 24.3 / 24.1 | 32 / 33 | 7 |
| 50k | 1.0 | up | 61.8 / 63.9 | 46 / 64 | 7234 / 7222 | 3309 / 3313 | 19.6 / 20.2 | 0 | 42.5 / 43.9 | 3.72 / 3.68 | 43.1 / 64.1 | 49979 / 49971 | 0.32 / 0.30 | 3.76 / 3.72 | 47.9 / 65.7 | 0 | 0 |
| 50k | 1.0 | hybrid | 65.7 / 60.8 | 27 / 33 | 5702 / 5690 | 1777 / 1769 | 24.3 / 19.8 | 21.2 / 21.0 | 20.5 / 20.0 | 3.41 / 3.55 | 25.2 / 33.2 | 49989 / 49983 | 0.23 | 3.19 / 3.14 | 29.2 / 35.0 | 0 | 0 |
| 50k | 1.0 | valkey-forkless | 64.2 / 62.5 | 0 | 3870 / 3838 | 25 | 22.6 / 22.1 | 40.2 / 39.0 | 0 | 2.87 / 2.92 | 158 / 162 | 44001 / 44261 (88%) | 1.04 / 1.02 | 18.5 / 18.2 | 162 / 165 | 32 / 35 | 12 |
| 50k | 0.2 | up | 63.8 / 61.1 | 66 / 43 | 5980 / 5973 | 2063 / 2060 | 19.6 / 18.9 | 0 | 44.4 / 42.4 | 3.76 / 3.72 | 63.8 / 43.7 | 49968 / 49981 | 0.32 / 0.31 | 3.73 / 3.72 | 67.9 / 45.9 | 0 | 0 |
| 50k | 0.2 | hybrid | 55.3 / 56.6 | 19 / 23 | 4445 / 4425 | 532 | 14.1 / 14.5 | 22.5 / 22.6 | 18.9 / 19.7 | 4.53 / 4.74 | 17.9 / 20.8 | 49995 / 49989 | 0.51 / 0.52 | 4.58 / 4.73 | 20.9 / 25.8 | 0 | 0 |
| 50k | 0.2 | valkey-forkless | 66.2 / 66.2 | 0 | 3844 / 3828 | 15 | 24.9 / 24.9 | 39.7 / 39.7 | 0 | 2.63 / 2.65 | 3.8 / 4.8 | 48664 / 48635 (97%) | 0.66 / 0.67 | 6.91 / 7.17 | 27.8 / 25.1 | 6 | 12 |

### Reading the run

- **On one core the hybrid's parallelism is gone, and so is its save-time win on mixed.** Scan thread (21-23 s CPU) and child
  (18-20 s) take turns on the core, so idle saves take 42 s against upstream's 38-41 (four cores: 18.7 vs 36.9). Under traffic
  the two are within noise of each other (48-49 vs 50-53 s at 20k, 56 vs 61-64 with the hot set, 61-66 vs 62-64 at 50k).
- **Memory and stall are unchanged by the core count**, as they must be: 1.3 GB vs 2.7 GB (20k), 1.8 vs 3.3 GB (50k), 0.5 vs
  2.1 GB (hot) of copy-on-write; stalls 17-33 ms vs 32-66 ms (upstream's 59-66 ms outliers are one-core scheduling: the parent
  waits to be rescheduled after fork). Peak memory to save 3.9 GB at 50k: upstream 7.2 GB, hybrid 5.7, forkless 3.9.
- **Command latency on one core: the hybrid costs about 1 ms at p99 when the main thread is light, and nothing when it is
  busy.** Idle: PING p99 3.0-3.4 ms vs 1.6-1.7 for upstream (two workers instead of one share the core with the main thread).
  20k: write p99 3.96-3.98 vs 3.04-3.15. 50k uniform: the order flips, 3.14-3.19 vs 3.72-3.76, and PING p99 3.4-3.5 vs 3.7;
  upstream's child copying 3.3 GB of pages now takes more of the core than our scan thread. 50k hot: 4.6-4.7 vs 3.7 (our
  child has little to copy and the scan thread's 22 s dominate). Write max follows the fork stall for both: ours 21-35 ms,
  upstream 36-68 ms. Run 8 at 300 MB showed the same shape (3.95 vs 4.67 ms at 50k).
- **Forkless does not survive one core at 4 GB either.** It misses the offered rate at 20k (88%) and 50k uniform (88%), with
  32-35 s of stalled seconds per 57-64 s save, 7-12 clients blocked at the peak, write p99 12-18 ms and a 162-165 ms worst
  write and PING max at 50k; with the hot set it delivers 97% with 6 stalled seconds and a 7 ms write p99. Its main thread
  spends 16.5-25 CPU-seconds per save against 7-24 for ours and upstream's, and its saves are the longest in every cell but
  one. Memory stays at 8-25 MB, as on four cores. Its PING p99 (2.4-2.9 ms) is the lowest under traffic because blocked
  writers do not count against PING; the write columns show where the time went.
- Caveat: one P-core with its SMT sibling idle is a generous "one CPU"; a one-vCPU cgroup on a busy host is tighter. The
  relative picture is what this run tests.


## Run 16 (2026-09-29/30): the scan thread's outbound queue (TASK-1.27), before/after on our own branch, c7i.4xlarge

Raw: `run16.csv`, drivers `run16.sh` (pass 1: `hybrid-before` = 444feb8d4 vs `hybrid` = first queue version, interleaved),
`run16b.sh` (pass 2: `hybrid2` = zero-copy staging), `run16c.sh` (pass 3: `hybrid3` = exact allocation, the committed
version 16fda179b), `run16d.sh` (pass 4: `hybrid-before` vs `hybrid3` interleaved, 3 reps, on the cells where pass 3
differed from before by more than a few percent). Fresh c7i.4xlarge at 54.219.8.216, same layout as runs 12-15 (server on
vCPUs 0-3,8-11, load on 4-7,12-15, dumps and dataset cache on a 24 GB tmpfs). Datasets: mixed1m at scale 16 (run 13's
recipe), small 13.5 and mixed 16 (run 12's). All saves `ok`, no hard-mark aborts. New columns: `used_mem +MB` is the peak
growth of `used_memory` during the save, `queued peak MB` is `snap_last_save_queued_peak` (added in this task).

**What changed between the versions.** Before: the scan thread wrote the pipe with blocking `write()`, so while the child
serialized one 90 MB hash the 1 MB pipe filled and the scan stalled. v1: every message is copied into an owned buffer and
queued; the pipe write end is non-blocking; past `hybrid-snapshot-max-retained-bytes` the thread waits. v2: the staging
buffer is handed to the queue without a copy and drained buffers return to a pool (v1 cost 11% scan CPU on small). v3:
exact allocations, pool for staging-sized buffers only, queue bytes are allocation sizes (v2 let 170-byte KVOBJ messages
pin 160 KB pooled buffers and let greedy sds doubling make each 64 KB buffer a 160 KB allocation: `used_memory` grew by
5-20 GB during mixed saves while RSS grew 0.6 GB; maxmemory would have seen it).

**Cell ordering caveat.** The first cell of every dataset in every pass runs right after a fresh populate (the cache is
deleted per dataset) and is 30-40% slower for every binary (mixed1m idle 32 s vs 24 s from cache, mixed idle 27 vs 19),
with the child's wall time far above its CPU time. Compare from-cache cells; the from-populate cells are the first value
in each pair below where a pass has two reps.

### mixed1m

| rate | config | save s | main cpu s | scan cpu s | child cpu s | extra MB | parent +MB | CoW MB | used_mem +MB | queued peak MB | wp99 ms | wmax ms | ops |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | before | 38.1 / 38.3 | 0.5 / 0.5 | 18.7 / 17.4 | 21.0 / 22.4 | 4 / 1 | 1 / 0 | 4 / 1 | 6 / 5 | - / - | - / - | - / - | - / - |
| 0 | queue v1 (copy) | 27.3 / 21.4 | 0.4 / 0.2 | 18.5 / 19.2 | 24.6 / 20.7 | 301 / 278 | 268 / 225 | 33 / 53 | 324 / 299 | - / - | - / - | - / - | - / - |
| 0 | queue v2 (zero-copy) | 32.6 / 23.8 | 0.5 / 0.3 | 18.6 / 17.2 | 20.3 / 22.2 | 241 / 277 | 233 / 248 | 8 / 29 | 551 / 644 | 220 / 256 | - / - | - / - | - / - |
| 0 | queue v3 (exact alloc) | 32.2 / 24.6 | 0.5 / 0.3 | 18.7 / 18.6 | 20.4 / 23.7 | 250 / 246 | 237 / 231 | 13 / 16 | 262 / 260 | 256 / 256 | - / - | - / - | - / - |
| 20000 | before | 40.9 / 41.9 | 9.3 / 10.2 | 18.2 / 18.6 | 24.0 / 24.6 | 1241 / 1256 | 23 / 23 | 1236 / 1251 | 35 / 36 | - / - | 0.57 / 0.55 | 14.8 / 16.0 | 20000 / 19999 |
| 20000 | queue v1 (copy) | 37.0 / 37.3 | 7.9 / 8.4 | 19.4 / 18.1 | 23.5 / 24.6 | 1176 / 1181 | 283 / 283 | 1173 / 1178 | 325 / 327 | - / - | 0.55 / 0.56 | 16.4 / 15.8 | 19999 / 20000 |
| 20000 | queue v2 (zero-copy) | 34.0 / 35.2 | 8.4 / 8.0 | 18.8 / 17.2 | 20.9 / 23.5 | 1120 / 1150 | 289 / 293 | 1120 / 1143 | 1206 / 1207 | 274 / 277 | 0.56 / 0.56 | 16.0 / 15.1 | 19999 / 20000 |
| 20000 | queue v3 (exact alloc) | 36.0 / 39.0 | 8.3 / 9.0 | 17.0 / 18.3 | 22.4 / 24.2 | 1163 / 1217 | 141 / 161 | 1182 / 1207 | 282 / 283 | 280 / 281 | 0.57 / 0.57 | 15.6 / 15.5 | 19999 / 19999 |

### small

| rate | config | save s | main cpu s | scan cpu s | child cpu s | extra MB | parent +MB | CoW MB | used_mem +MB | queued peak MB | wp99 ms | wmax ms | ops |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | before | 29.3 | 0.4 | 29.1 | 3.0 | 5 | 1 | 4 | 6 | - | - | - | - |
| 0 | queue v1 (copy) | 32.5 | 0.4 | 32.3 | 3.0 | 2 | 1 | 1 | 4 | - | - | - | - |
| 0 | queue v2 (zero-copy) | 31.2 | 0.4 | 31.0 | 3.0 | 1 | 0 | 1 | 6 | 0 | - | - | - |
| 0 | queue v3 (exact alloc) | 29.6 | 0.4 | 29.3 | 2.9 | 4 | 0 | 4 | 6 | 0 | - | - | - |
| 20000 | before | 28.9 / 31.3 / 31.5 / 31.1 | 6.3 / 7.0 / 6.9 / 6.8 | 28.7 / 31.1 / 31.4 / 30.9 | 3.3 / 3.3 / 3.3 / 3.3 | 8 / 17 / 8 / 8 | 7 / 8 / 7 / 7 | 1 / 9 / 1 / 1 | 4 / 6 / 4 / 4 | - / - / - / - | 0.54 / 0.56 / 0.54 / 0.54 | 2.2 / 4.3 / 2.7 / 2.6 | 20000 / 19999 / 20000 / 20000 |
| 20000 | queue v1 (copy) | 30.9 | 6.8 | 30.7 | 3.3 | 8 | 7 | 1 | 4 | - | 0.53 | 2.1 | 19999 |
| 20000 | queue v2 (zero-copy) | 30.2 | 6.3 | 30.0 | 3.3 | 8 | 7 | 1 | 4 | 96 | 0.58 | 2.6 | 20000 |
| 20000 | queue v3 (exact alloc) | 30.9 / 31.1 / 30.5 / 30.1 | 6.8 / 6.7 / 6.8 / 6.7 | 30.7 / 30.9 / 30.3 / 30.0 | 3.1 / 3.1 / 3.1 / 3.0 | 8 / 8 / 8 / 8 | 7 / 7 / 7 / 7 | 1 / 1 / 1 / 1 | 4 / 4 / 4 / 4 | 98 / 99 / 97 / 96 | 0.53 / 0.57 / 0.53 / 0.53 | 2.8 / 2.6 / 2.7 / 2.4 | 19999 / 19999 / 20000 / 20000 |
| 50000 | before | 29.3 | 13.0 | 29.1 | 3.0 | 7 | 6 | 1 | 4 | - | 0.31 | 3.0 | 49999 |
| 50000 | queue v1 (copy) | 29.1 | 9.4 | 29.0 | 3.2 | 7 | 6 | 1 | 4 | - | 0.62 | 3.0 | 49998 |
| 50000 | queue v2 (zero-copy) | 28.3 | 12.5 | 28.1 | 3.1 | 8 | 7 | 1 | 4 | 219 | 0.36 | 4.1 | 49999 |
| 50000 | queue v3 (exact alloc) | 29.6 | 13.2 | 29.4 | 2.9 | 8 | 7 | 1 | 4 | 229 | 0.35 | 3.3 | 49999 |

### mixed

| rate | config | save s | main cpu s | scan cpu s | child cpu s | extra MB | parent +MB | CoW MB | used_mem +MB | queued peak MB | wp99 ms | wmax ms | ops |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | before | 26.8 | 0.4 | 19.6 | 16.1 | 5 | 1 | 4 | 6 | - | - | - | - |
| 0 | queue v1 (copy) | 18.8 | 0.3 | 18.6 | 18.0 | 3 | 1 | 2 | 4 | - | - | - | - |
| 0 | queue v2 (zero-copy) | 27.0 | 0.4 | 20.2 | 16.2 | 694 | 624 | 70 | 20763 | 208 | - | - | - |
| 0 | queue v3 (exact alloc) | 27.0 | 0.4 | 20.1 | 16.1 | 39 | 29 | 10 | 262 | 256 | - | - | - |
| 20000 | before | 21.8 / 21.2 / 23.1 / 23.1 | 6.1 / 5.7 / 5.9 / 6.3 | 18.1 / 18.4 / 20.0 / 19.9 | 18.5 / 16.3 / 18.6 / 18.6 | 814 / 791 / 847 / 847 | 7 / 8 / 6 / 7 | 809 / 784 / 843 / 842 | 4 / 6 / 5 / 4 | - / - / - / - | 0.57 / 0.59 / 0.55 / 0.56 | 18.2 / 17.3 / 18.4 / 18.4 | 20000 / 20000 / 19999 / 20000 |
| 20000 | queue v1 (copy) | 19.8 | 5.5 | 19.6 | 18.2 | 838 | 160 | 757 | 147 | - | 0.56 | 18.4 | 19999 |
| 20000 | queue v2 (zero-copy) | 19.5 | 5.2 | 19.3 | 17.4 | 929 | 403 | 747 | 5235 | 110 | 0.55 | 18.2 | 19999 |
| 20000 | queue v3 (exact alloc) | 21.2 / 21.8 / 22.5 / 20.6 | 5.6 / 5.9 / 6.2 / 5.6 | 18.2 / 19.8 / 20.1 / 18.1 | 18.1 / 17.5 / 18.2 / 17.3 | 800 / 817 / 835 / 783 | 79 / 72 / 74 / 76 | 792 / 810 / 828 / 777 | 261 / 261 / 261 / 261 | 264 / 263 / 264 / 264 | 0.55 / 0.56 / 0.56 / 0.55 | 18.6 / 19.1 / 19.2 / 18.8 | 20000 / 19999 / 19999 / 20000 |
| 50000 | before | 28.5 / 31.9 / 30.9 / 30.9 | 12.8 / 14.5 / 14.1 / 14.2 | 17.1 / 19.2 / 19.3 / 19.3 | 17.9 / 19.2 / 18.1 / 18.3 | 1533 / 1589 / 1571 / 1571 | 17 / 18 / 17 / 17 | 1527 / 1581 / 1565 / 1564 | 15 / 17 / 16 / 15 | - / - / - / - | 0.34 / 0.33 / 0.28 / 0.33 | 19.8 / 19.6 / 19.8 / 23.4 | 49996 / 49996 / 49997 / 49992 |
| 50000 | queue v1 (copy) | 20.2 | 8.5 | 19.2 | 18.1 | 1564 | 352 | 1339 | 289 | - | 0.57 | 19.6 | 49996 |
| 50000 | queue v2 (zero-copy) | 20.4 | 9.7 | 19.9 | 17.8 | 1773 | 620 | 1363 | 7930 | 276 | 0.36 | 20.2 | 49996 |
| 50000 | queue v3 (exact alloc) | 29.9 / 28.3 / 26.9 / 27.9 | 13.6 / 13.0 / 12.4 / 12.7 | 20.2 / 19.7 / 18.0 / 18.8 | 19.1 / 18.2 / 18.1 / 18.6 | 1557 / 1532 / 1505 / 1528 | 97 / 96 / 96 / 98 | 1549 / 1525 / 1497 / 1517 | 262 / 262 / 262 / 262 | 285 / 284 / 283 / 284 | 0.36 / 0.36 / 0.32 / 0.35 | 20.2 / 20.2 / 19.8 / 19.9 | 49995 / 49996 / 49996 / 49996 |

### Pass 4: the noisy cells repeated, before vs v3 interleaved, 3 reps

| dataset | rate | config | save s | main cpu s | scan cpu s | child cpu s | parent +MB | CoW MB |
|---|---|---|---|---|---|---|---|---|
| mixed | 20k | before | 21.3 / 23.1 / 23.1 | 5.7 / 5.9 / 6.3 | 18.4 / 20.0 / 19.9 | 16.3 / 18.6 / 18.6 | 8 / 6 / 7 | 784 / 843 / 842 |
| mixed | 20k | queue v3 | 21.8 / 22.5 / 20.6 | 5.9 / 6.2 / 5.6 | 19.8 / 20.1 / 18.1 | 17.5 / 18.2 / 17.3 | 72 / 74 / 76 | 810 / 828 / 777 |
| mixed | 50k | before | 31.9 / 30.9 / 30.9 | 14.5 / 14.1 / 14.2 | 19.2 / 19.3 / 19.3 | 19.2 / 18.2 / 18.3 | 18 / 17 / 17 | 1581 / 1565 / 1564 |
| mixed | 50k | queue v3 | 28.3 / 26.9 / 27.9 | 13.0 / 12.4 / 12.7 | 19.7 / 18.0 / 18.8 | 18.2 / 18.1 / 18.6 | 96 / 96 / 98 | 1525 / 1497 / 1517 |
| small | 20k | before | 31.3 / 31.5 / 31.1 | 7.0 / 6.9 / 6.8 | 31.1 / 31.4 / 30.9 | 3.3 / 3.3 / 3.3 | 8 / 7 / 7 | 9 / 1 / 1 |
| small | 20k | queue v3 | 31.1 / 30.5 / 30.1 | 6.7 / 6.8 / 6.7 | 30.9 / 30.3 / 30.0 | 3.2 / 3.1 / 3.0 | 7 / 7 / 7 | 1 / 1 / 1 |

### Reading the run

- **mixed1m idle: the save now tracks the child.** Before, 38.1 / 38.3 s = scan (17-19 s CPU) + child (21-22 s CPU) in
  series. With the queue, from-cache cells: v1 21.4 s against a 20.7 s child, v2 23.8 against 22.2, v3 24.6 against 23.7,
  i.e. within 3-7% of the slower half. The from-populate cells (27.3 / 32.6 / 32.2 s) are the caveat above, not the queue.
- **mixed1m at 20k writes/s: a smaller gain, 41-42 s -> 36-39 s (v3), 34-35 (v2).** The child's CPU is unchanged at
  21-24 s but its wall time is not: the queue sits at its bound most of the save (queued peak 280 MB = the 256 MiB bound
  plus the main-thread queue), so the scan thread is throttled to the child's pace, and the child is waiting on something
  for 10-15 s that it does not wait on at idle. Not investigated here; the same signature appears in the from-populate
  cells at idle. A larger bound would show whether the gap closes.
- **The cost is the queue's memory.** Parent RSS grows by the bound while the child is behind: 231-293 MB on mixed1m
  (before: 0-23 MB), 72-98 MB on mixed under writes (before: 6-18), nothing on small (the child is never behind there).
  `used_memory` grows by the same amount once v3's accounting is in place (262 MB on mixed1m against a 256 MB queued peak;
  v2 showed 551-1207 MB there and 5-20 GB on mixed). It is released at the end of the save. Copy-on-write is 3-6% lower
  because the save is shorter.
- **No regression on small and mixed (pass 4, 3 interleaved reps).** mixed 20k 21.3-23.1 vs 20.6-22.5 s, small 20k
  31.1-31.5 vs 30.1-31.1 s, main-thread CPU within 0.3 s; mixed 50k is 10% faster (30.9-31.9 -> 26.9-28.3 s) with 1.5 s
  less main-thread CPU, because the shorter save emits fewer buckets. The single-rep differences of passes 1-3 (small 20k
  +7%, mixed 50k v3 29.9 vs 28.5) were noise: the same cells spread 21.3-23.1 and 30.9-31.9 for the unchanged binary.
- **Write latency is unchanged** (wp99 0.55-0.57 ms at 20k on both, wmax 15-16 ms on mixed1m from the fork stall).

### Pass 5: the queue's own bound, 128 MB vs 256 MB (`run16e.csv`, `run16e.sh`, 41527cab3)

`hybrid-snapshot-max-queued-bytes` (default 128 MB, `hybrid` = ~/redis-after4) against the queue bounded by the 256 MB
retained limit (`hybrid3`), mixed1m, interleaved, 2 reps (first rep of each pair from a fresh populate).

| rate | queue bound | save s | scan cpu s | child cpu s | extra MB | parent +MB | used_mem +MB | CoW MB | wp99 ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | 256 MB | 32.3 / 25.3 | 18.9 / 17.7 | 20.9 / 24.1 | 247 / 247 | 236 / 230 | 258 / 260 | 11 / 17 | - |
| 0 | 128 MB | 26.8 / 23.8 | 19.1 / 17.7 | 23.7 / 21.2 | 126 / 138 | 113 / 115 | 132 / 132 | 13 / 23 | - |
| 20k | 256 MB | 37.0 / 38.4 | 17.1 / 17.3 | 23.4 / 24.6 | 1179 / 1205 | 162 / 165 | 284 / 285 | 1175 / 1196 | 0.57 / 0.56 |
| 20k | 128 MB | 36.2 / 41.0 | 17.1 / 18.2 | 21.5 / 25.3 | 1159 / 1248 | 83 / 69 | 155 / 160 | 1159 / 1276 | 0.57 / 0.56 |

Halving the bound halves the save's own memory (parent growth 113-115 MB vs 230-236 idle, `used_memory` +132 vs +260) and
costs no save time that the noise can show: idle 23.8-26.8 s vs 25.3-32.3, 20k 36.2-41.0 vs 37.0-38.4. The reasoning that
a full 90 MB hash needs about 150 MB of buffered scan output does not bind here because the child drains between hashes
faster than the scan refills, so a 128 MB queue keeps the two overlapped. 128 MB is the default.

## Run 17 (2026-09-30): mixed1m three-way on one host and day, upstream vs hybrid (with the queue) vs Valkey forkless

Raw: `run17.csv`, driver `run17.sh`. Same c7i.4xlarge and layout as run 16. `up` = 0d6266f2d, `hybrid` = the tree of
41527cab3 (outbound queue, 128 MB queue bound), `valkey-forkless` = 06d35aca6 (`--forkless-infrastructure-enabled yes
--bgsave-default-method forkless`). mixed1m at scale 16, rates 0 / 20k / 50k at HOT=1.0, 2 reps, interleaved per cell,
every save `ok`. Values as rep a / rep b.

| rate | config | save s | fork ms | peak MB | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | ops | wavg ms | wp99 ms | wmax ms | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 43.2 / 43.1 | 41 / 28 | 4231 / 4073 | 3 / 1 | 0 | 3 / 1 | 0.6 | 0 | 43.0 | 40.1 / 26.5 | - | - | - | - | - | 0 |
| 0 | hybrid | 28.7 / 26.3 | 14 / 14 | 4262 / 4248 | 158 / 136 | 126 / 96 | 32 / 40 | 0.4 | 19.0 | 24.2 / 23.6 | 11.2 / 12.1 | - | - | - | - | - | 0 |
| 0 | valkey-forkless | 51.0 / 52.1 | 0 | 4106 / 4008 | 1 | 1 | 0 | 12.3 / 11.5 | 40.7 / 45.0 | 0 | 1.9 / 2.0 | - | - | - | - | - | 0 |
| 20k | up | 43.3 / 40.9 | 29 / 29 | 6574 / 6510 | 2501 / 2437 | 1 | 2502 / 2438 | 10.2 / 9.6 | 0 | 43.2 / 40.8 | 26.2 / 25.3 | 19997 | 0.18 | 0.53 | 29.9 / 30.1 | 0 | 0 |
| 20k | hybrid | 39.9 / 40.7 | 14 / 14 | 5311 / 5326 | 1230 / 1245 | 88 / 88 | 1229 / 1243 | 10.1 / 9.6 | 18.8 / 18.7 | 23.6 / 24.5 | 11.7 / 15.4 | 19999 | 0.18 / 0.19 | 0.56 / 0.57 | 15.7 / 15.6 | 0 | 0 |
| 20k | valkey-forkless | 49.3 / 48.1 | 0 | 4010 / 4011 | 3 / 4 | 3 / 4 | 0 | 14.0 / 14.2 | 46.9 / 45.6 | 0 | 1.9 / 1.8 | 14851 / 15242 (75%) | 0.65 / 0.60 | 1.51 / 1.53 | 23609 / 21166 | 5 / 6 | 9 |
| 50k | up | 43.8 / 44.2 | 31 / 31 | 7331 / 7334 | 3258 / 3261 | 2 | 3256 / 3260 | 17.0 / 14.4 | 0 | 43.7 / 44.1 | 31.1 / 30.0 | 49991 | 0.09 / 0.12 | 0.42 / 0.61 | 31.8 / 31.7 | 0 | 0 |
| 50k | hybrid | 38.3 / 37.5 | 15 / 15 | 5796 / 5796 | 1721 / 1713 | 108 / 97 | 1711 | 15.5 / 15.6 | 16.8 / 18.5 | 23.7 / 21.5 | 16.3 / 16.0 | 49998 | 0.10 / 0.09 | 0.53 / 0.40 | 17.4 / 16.9 | 0 | 0 |
| 50k | valkey-forkless | 47.3 / 46.0 | 0 | 4015 | 8 | 8 | 0 | 19.1 / 18.6 | 45.8 / 44.5 | 0 | 1.7 / 1.6 | 38356 / 38252 (77%) | 0.37 / 0.38 | 1.38 / 1.41 | 22207 / 18471 | 8 / 13 | 16 |

### Reading the run

- **Idle: the hybrid now saves mixed1m in 26-29 s against 43 for stock and 51-52 for forkless.** Run 13 had it at 42, tied
  with stock, because the scan thread waited on the pipe while the child was inside a hash; the queue (TASK-1.27) is the
  difference. The cost is the queue, 96-126 MB of parent growth (bounded at 128 MB plus the main-thread queue), 136-158 MB
  extra in total against 1-3 MB for the others; it is released at the end of the save.
- **Under writes the hybrid keeps its memory advantage and gains 10-15% of save time, not the idle 40%.** 20k: 40-41 s
  against 41-43 (stock) and 48-49 (forkless); 50k: 37.5-38.3 against 43.8-44.2 and 46-47. Copy-on-write is the hashes
  only, 1.23-1.71 GB against stock's 2.44-3.26 GB; the fork stall 14-15 ms against 29-31. The child's CPU is 22-25 s in
  every hybrid cell, so under writes the child's wall time exceeds its CPU by 13-16 s; that gap is what caps the gain and
  is still unexplained (run 16 reading).
- **Forkless on 1M-field hashes still cannot serve writes to them**: 75-77% of the offered rate, worst writes of 18-24 s,
  9-16 clients blocked at the peak, 5-13 stalled seconds per save, with 1.4-1.5 ms p99 that hides it. Its idle save is
  20% longer than stock's and twice the hybrid's, and its main thread spends 11.5-19 CPU-seconds per save against the
  hybrid's 0.4-15.6 (the hybrid's main-thread CPU under writes is the write load itself: stock's is 9.6-17.0).
- **Write latency on the hybrid is stock's**: p99 0.40-0.57 ms against 0.42-0.61 (stock) and 1.4-1.5 (forkless); the
  worst write is the fork stall, 16-17 ms against 30-32.

## Run 18 (2026-09-30): diskless full sync to a fresh replica, upstream vs hybrid vs Valkey, c7i.4xlarge

Raw: `run18.csv`, drivers `run18.sh` (three configurations, interleaved per cell) and `run18b.sh` (Valkey's forkless full
sync from PR 4797, appended afterwards as an experimental fourth configuration; see the addendum). Same host and layout as
runs 16-17. The primary runs on vCPUs 0-3,8-11 with the dataset loaded from the RDB cache; for every cell bench.py starts a
fresh replica of the same binary on the load CPUs (4-7,12-15) with `--repl-diskless-load on-empty-db`, so it loads the
stream directly and writes no file, points it at the primary and measures until the replica reports its link up. `sync s`
is that time; `transfer` (the primary's child finishing) equalled it in every cell. `up` = 0d6266f2d with its default
rdb-channel sync (the child writes the replica's second connection, the main channel streams the backlog, the replica
buffers it: `replica buf MB` is `replica_full_sync_buffer_peak`), `hybrid` = c5183cd4b (the hybrid child on the same
rdb-channel connection), `valkey-fork` = 06d35aca6 with its default single-channel diskless sync (the replication stream
waits in the primary's replica output buffer: `primary COB MB` is `mem_clients_slaves`). A replica that loads disklessly
asks Redis for an uncompressed RDB (`REPLCONF rdb-no-compress 1`), which both Redis binaries honour; Valkey has no such
request and compresses, which is most of its extra time. 2 reps, values as rep a / rep b.
### mixed1m

| rate | config | sync s | fork ms | extra MB | parent +MB | CoW MB | primary COB MB | replica buf MB | main cpu s | scan cpu s | child cpu s | ops | wp99 ms | wmax ms | full syncs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | stock, rdb-channel | 16.3 / 16.2 | 40 / 28 | 3 / 0 | 0 / 0 | 3 / 0 | 0 / 0 | 1 / 1 | 0.3 / 0.2 | 0.0 / 0.0 | 14.2 / 14.3 | - / - | - / - | - / - | 1 / 1 |
| 0 | stock, one connection | 15.6 / 15.7 | 38 / 27 | 3 / 0 | 0 / 0 | 3 / 0 | 0 / 0 | 0 / 0 | 2.2 / 2.1 | -0.0 / 0.0 | 14.0 / 13.8 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, rdb-channel | 16.6 / 16.4 | 14 / 14 | 123 / 124 | 79 / 107 | 44 / 30 | 0 / 0 | 1 / 1 | 0.2 / 0.2 | 8.9 / 8.9 | 6.4 / 6.3 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, one connection | 16.1 / 15.9 | 14 / 14 | 115 / 124 | 94 / 89 | 21 / 42 | 0 / 0 | 0 / 0 | 1.5 / 1.7 | 8.8 / 8.8 | 6.3 / 6.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey fork | 34.0 / 39.2 | 41 / 28 | 2 / 1 | 1 / 0 | 1 / 1 | 0 / 0 | 0 / 0 | 4.4 / 4.8 | 0.0 / 0.0 | 34.0 / 39.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey forkless (PR 4797) | 48.3 / 49.6 | 0 / 0 | 1 / 1 | 1 / 1 | 0 / 0 | 0 / 0 | 0 / 0 | 11.5 / 11.4 | 38.6 / 41.1 | 0.0 / 0.0 | - / - | - / - | - / - | 1 / 1 |
| 20000 | stock, rdb-channel | 17.3 / 16.7 | 29 / 29 | 1436 / 1398 | 2 / 2 | 1435 / 1396 | 0 / 0 | 33 / 32 | 4.3 / 4.2 | 0.0 / -0.0 | 14.4 / 14.4 | 19998 / 19998 | 0.52 / 0.54 | 29.4 / 30.0 | 1 / 1 |
| 20000 | stock, one connection | 16.0 / 16.4 | 30 / 29 | 1382 / 1408 | 31 / 32 | 1354 / 1378 | 29 / 29 | 0 / 0 | 4.6 / 4.8 | 0.0 / 0.0 | 13.9 / 14.0 | 19998 / 19998 | 0.51 / 0.53 | 30.7 / 29.8 | 1 / 1 |
| 20000 | hybrid, rdb-channel | 17.2 / 17.5 | 14 / 15 | 799 / 806 | 129 / 124 | 692 / 713 | 0 / 0 | 33 / 33 | 4.3 / 4.5 | 9.0 / 8.9 | 6.3 / 6.4 | 20000 / 20000 | 0.55 / 0.54 | 15.5 / 15.6 | 1 / 1 |
| 20000 | hybrid, one connection | 16.4 / 16.6 | 14 / 14 | 749 / 768 | 123 / 135 | 683 / 674 | 29 / 30 | 0 / 0 | 4.0 / 4.0 | 9.2 / 9.0 | 6.4 / 6.4 | 20000 / 20000 | 0.52 / 0.54 | 15.1 / 15.6 | 1 / 1 |
| 20000 | Valkey fork | 39.4 / 38.2 | 29 / 29 | 2471 / 2431 | 77 / 74 | 2396 / 2361 | 63 / 61 | 0 / 0 | 8.7 / 8.6 | 0.0 / 0.0 | 39.4 / 38.3 | 19998 / 19998 | 0.56 / 0.53 | 29.6 / 29.5 | 1 / 1 |
| 20000 | Valkey forkless (PR 4797) | 47.0 / 43.9 | 0 / 0 | 13 / 13 | 13 / 13 | 0 / 0 | 0 / 0 | 0 / 0 | 15.9 / 15.1 | 44.4 / 40.5 | 0.0 / 0.0 | 18331 / 18503 | 1.39 / 1.45 | 908.8 / 847.1 | 1 / 1 |

### small

| rate | config | sync s | fork ms | extra MB | parent +MB | CoW MB | primary COB MB | replica buf MB | main cpu s | scan cpu s | child cpu s | ops | wp99 ms | wmax ms | full syncs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | stock, rdb-channel | 10.1 / 10.1 | 39 / 30 | 3 / 0 | 0 / 0 | 3 / 0 | 0 / 0 | 1 / 1 | 0.2 / 0.2 | 0.0 / 0.0 | 9.2 / 9.3 | - / - | - / - | - / - | 1 / 1 |
| 0 | stock, one connection | 10.1 / 10.1 | 37 / 29 | 3 / 0 | 0 / 0 | 3 / 0 | 0 / 0 | 0 / 0 | 2.0 / 2.0 | 0.0 / 0.0 | 9.4 / 9.3 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, rdb-channel | 10.3 / 10.3 | 2 / 2 | 100 / 115 | 99 / 114 | 1 / 1 | 0 / 0 | 1 / 1 | 0.1 / 0.1 | 9.9 / 9.8 | 1.4 / 1.4 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, one connection | 10.2 / 10.1 | 2 / 2 | 102 / 114 | 101 / 113 | 1 / 1 | 0 / 0 | 0 / 0 | 1.5 / 1.5 | 9.9 / 9.7 | 1.2 / 1.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey fork | 28.0 / 28.1 | 34 / 27 | 1 / 1 | 0 / 0 | 1 / 1 | 0 / 0 | 0 / 0 | 3.9 / 3.9 | 0.0 / 0.0 | 28.0 / 28.1 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey forkless (PR 4797) | 36.3 / 36.8 | 0 / 0 | 2 / 1 | 2 / 1 | 0 / 0 | 0 / 0 | 0 / 0 | 11.4 / 11.3 | 35.7 / 36.1 | 0.0 / 0.0 | - / - | - / - | - / - | 1 / 1 |
| 20000 | stock, rdb-channel | 10.3 / 10.7 | 31 / 31 | 1133 / 1164 | 1 / 1 | 1137 / 1164 | 0 / 0 | 23 / 24 | 2.4 / 2.5 | 0.0 / 0.0 | 9.4 / 9.4 | 19997 / 19997 | 0.48 / 0.47 | 30.8 / 31.3 | 1 / 1 |
| 20000 | stock, one connection | 10.3 / 10.5 | 30 / 30 | 1155 / 1179 | 24 / 24 | 1136 / 1154 | 22 / 22 | 0 / 0 | 3.4 / 3.3 | 0.0 / 0.0 | 9.4 / 9.3 | 19997 / 19997 | 0.46 / 0.47 | 31.3 / 30.5 | 1 / 1 |
| 20000 | hybrid, rdb-channel | 10.6 / 10.4 | 2 / 2 | 120 / 118 | 119 / 117 | 1 / 1 | 0 / 0 | 24 / 24 | 2.3 / 2.2 | 10.1 / 10.1 | 1.4 / 1.4 | 20000 / 20000 | 0.52 / 0.51 | 2.0 / 2.8 | 1 / 1 |
| 20000 | hybrid, one connection | 10.5 / 10.3 | 2 / 2 | 154 / 90 | 153 / 89 | 1 / 1 | 22 / 21 | 0 / 0 | 2.6 / 2.6 | 10.0 / 10.1 | 1.2 / 1.1 | 20000 / 20000 | 0.51 / 0.50 | 2.5 / 2.2 | 1 / 1 |
| 20000 | Valkey fork | 30.6 / 30.3 | 28 / 27 | 2124 / 2112 | 68 / 68 | 2057 / 2046 | 57 / 56 | 0 / 0 | 7.0 / 7.1 | 0.0 / 0.0 | 30.6 / 30.3 | 19997 / 19998 | 0.45 / 0.46 | 29.2 / 27.7 | 1 / 1 |
| 20000 | Valkey forkless (PR 4797) | 45.1 / 45.0 | 0 / 0 | 11 / 11 | 11 / 11 | 0 / 0 | 0 / 0 | 0 / 0 | 16.6 / 16.4 | 40.5 / 40.4 | 0.0 / 0.0 | 20000 / 20000 | 0.97 / 0.97 | 5.2 / 3.4 | 1 / 1 |

### mixed

| rate | config | sync s | fork ms | extra MB | parent +MB | CoW MB | primary COB MB | replica buf MB | main cpu s | scan cpu s | child cpu s | ops | wp99 ms | wmax ms | full syncs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | stock, rdb-channel | 12.6 / 12.4 | 40 / 32 | 4 / 0 | 0 / 0 | 4 / 0 | 0 / 0 | 1 / 1 | 0.2 / 0.2 | 0.0 / 0.0 | 11.1 / 11.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | stock, one connection | 12.4 / 12.5 | 37 / 33 | 2 / 0 | 0 / 0 | 2 / 0 | 0 / 0 | 0 / 0 | 1.9 / 1.9 | 0.0 / 0.0 | 11.4 / 11.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, rdb-channel | 13.0 / 12.9 | 17 / 16 | 41 / 44 | 22 / 43 | 20 / 1 | 0 / 0 | 1 / 1 | 0.2 / 0.2 | 9.8 / 9.7 | 3.2 / 3.2 | - / - | - / - | - / - | 1 / 1 |
| 0 | hybrid, one connection | 12.9 / 12.9 | 16 / 16 | 44 / 44 | 43 / 43 | 1 / 1 | 0 / 0 | 0 / 0 | 1.8 / 1.7 | 9.7 / 9.7 | 3.5 / 3.3 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey fork | 28.6 / 30.7 | 40 / 28 | 1 / 1 | 0 / 0 | 1 / 1 | 0 / 0 | 0 / 0 | 3.8 / 4.0 | -0.0 / 0.0 | 28.6 / 30.7 | - / - | - / - | - / - | 1 / 1 |
| 0 | Valkey forkless (PR 4797) | 37.6 / 39.9 | 0 / 0 | 1 / 1 | 1 / 1 | 0 / 0 | 0 / 0 | 0 / 0 | 11.4 / 11.8 | 35.6 / 37.9 | 0.0 / 0.0 | - / - | - / - | - / - | 1 / 1 |
| 20000 | stock, rdb-channel | 13.6 / 13.1 | 33 / 33 | 1264 / 1236 | 1 / 1 | 1268 / 1236 | 0 / 0 | 30 / 29 | 3.5 / 3.4 | 0.0 / -0.0 | 11.4 / 11.3 | 19998 / 19998 | 0.52 / 0.52 | 34.1 / 33.9 | 1 / 1 |
| 20000 | stock, one connection | 12.6 / 12.7 | 33 / 33 | 1228 / 1235 | 29 / 29 | 1199 / 1207 | 27 / 27 | 0 / 0 | 3.9 / 3.8 | -0.0 / -0.0 | 11.3 / 11.2 | 19999 / 19998 | 0.52 / 0.53 | 33.7 / 33.8 | 1 / 1 |
| 20000 | hybrid, rdb-channel | 13.4 / 13.6 | 17 / 17 | 621 / 628 | 61 / 62 | 563 / 569 | 0 / 0 | 30 / 31 | 3.6 / 3.6 | 10.0 / 10.0 | 3.1 / 3.3 | 20000 / 20000 | 0.55 / 0.54 | 17.6 / 18.8 | 1 / 1 |
| 20000 | hybrid, one connection | 13.9 / 13.2 | 17 / 17 | 667 / 638 | 91 / 87 | 580 / 554 | 29 / 28 | 0 / 0 | 3.8 / 3.8 | 9.8 / 9.8 | 3.5 / 3.3 | 20000 / 20000 | 0.53 / 0.53 | 18.2 / 18.5 | 1 / 1 |
| 20000 | Valkey fork | 33.1 / 31.2 | 30 / 30 | 2288 / 2211 | 76 / 71 | 2215 / 2142 | 63 / 59 | 0 / 0 | 7.7 / 7.4 | 0.0 / 0.0 | 33.2 / 31.2 | 19998 / 19998 | 0.52 / 0.53 | 30.9 / 31.0 | 1 / 1 |
| 20000 | Valkey forkless (PR 4797) | 42.9 / 41.4 | 0 / 0 | 13 / 13 | 13 / 13 | 0 / 0 | 0 / 0 | 0 / 0 | 16.8 / 16.2 | 39.4 / 38.1 | 0.0 / 0.0 | 20000 / 20000 | 1.01 / 1.01 | 4.0 / 4.2 | 1 / 1 |

### Reading the run

- **Sync time is the replica's load time, and the hybrid matches stock on it.** With the rdb channel and a diskless load
  the 4 GB replica is up in 10 s (small), 13 s (mixed) and 16-17 s (mixed1m) for both Redis binaries, idle or under 20k
  writes/s; the primary's child is never the bottleneck once it skips compression. Valkey's fork-based sync takes 28-31 s
  (small, mixed) and 34-39 s (mixed1m): compressed RDB, single channel.
- **Primary memory during the sync is where the hybrid differs.** Under 20k writes/s stock's child pays copy-on-write on
  the whole keyspace: 1.13-1.16 GB (small), 1.24-1.27 GB (mixed), 1.40-1.44 GB (mixed1m). The hybrid pays it on the
  fork-class values only: 1 MB on small, 0.56-0.57 GB on mixed, 0.69-0.71 GB on mixed1m, plus its queue (60-130 MB): in
  total 0.12, 0.62 and 0.80 GB. Valkey's fork pays 2.1-2.5 GB and holds 56-77 MB of replication stream in its output
  buffer. At idle the hybrid's queue is its only cost (41-124 MB) where the fork children hold 0-4 MB.
- **The fork stall and the worst write follow the page tables.** Stock stalls 29-40 ms at the fork and its worst write
  during the sync is 30-34 ms; the hybrid stalls 2 ms on small (nothing forkable but the buffers), 14-17 ms on mixed and
  mixed1m, with worst writes of 2-3 ms and 15-19 ms. Write p99 is equal (0.47-0.55 ms) and the offered 20k writes/s are
  delivered by all three.
- **Primary CPU is equal in total and moved off the child.** Main-thread CPU during the sync is the write load
  (2.2-4.5 s, same for stock and hybrid); stock's child spends 9.4 (small), 11.3 (mixed) and 14.4 s (mixed1m); the hybrid
  spends 8.9-10.1 s on the scan thread and 1.4, 3.2 and 6.4 s in the child. Valkey's main thread spends 3.8-8.7 s.
- **The replication stream buffered during a sync is small at these durations**: 23-33 MB on the replica for a 10-17 s
  sync at 20k writes/s (rdb-channel), 56-77 MB in Valkey's output buffer for a 30-39 s one. This is the number TASK-1.29
  (inline replication) has to justify itself against: at these sync times it is a few percent of the dataset.

### Addendum: the single-connection shape (`run18c.sh`, `up-1ch` and `hybrid-1ch`)

The same 12 cells with `repl-rdb-channel no` on the primary: the child (stock or hybrid) writes a pipe, the parent relays
it to the replica's one connection, and the replication stream waits in the primary's replica output buffer instead of on
the replica. Their rows are the `one connection` lines above.

- Sync time, copy-on-write, fork stall and worst write are the same as on the rdb channel for both binaries: the shape of
  the connection does not change what the child does or what the parent's pages cost.
- The stream buffer moves, not shrinks: 22-33 MB in the primary's output buffer (`mem_clients_slaves`) instead of the
  replica's full-sync buffer, and it counts in the parent's growth (the stock rows show +24-32 MB of parent growth under
  writes where the rdb-channel rows show 1-2).
- The relay costs the primary's main thread about 2 CPU-seconds per 4 GB sync (idle: 1.9-2.2 s against 0.2-0.3 with the
  rdb channel, stock and hybrid alike): it copies every RDB byte from the pipe to the socket.
- The hybrid's queue growth is a little higher on one connection (mixed1m 123-135 vs 79-129 MB; small 89-153 vs 99-119)
  because the relay drains the child in bursts; within the 128 MB bound plus one message either way.

### Addendum: Valkey forkless full sync (PR 4797, experimental)

`run18b.sh` ran the PR branch (8dc5df0d5 at the time, `--forkless-infrastructure-enabled yes --bgsave-default-method
forkless` on the primary, the infrastructure flag on the replica) over the same cells afterwards; its rows are the
`Valkey forkless (PR 4797)` lines above. Every sync completed with the replica's dbsize equal to the primary's.

- **It delivers what it promises on memory**: 1-2 MB extra at idle and 11-13 MB under 20k writes/s on every dataset, no
  copy-on-write and no replication buffer anywhere, since the commands are spliced into the stream and applied as the
  replica loads.
- **It pays in time and on the main thread.** 36-50 s per sync against 10-17 s for the two Redis binaries (the same
  3-4x as its BGSAVE, single thread, compressed); main-thread CPU 11.3-16.8 s per sync against 0.2-4.5 for stock and the
  hybrid, ping p99 1.1-1.7 ms against 0.5.
- **And the 1M-field hashes are still the wall**: on mixed1m at 20k writes/s the load delivered 92% of the offered rate,
  the worst write was 0.85-0.91 s, 5 clients were blocked at the peak and 31-34 of the 44-47 s were stalled seconds. On
  small and mixed it kept the rate, with write p99 1.0 ms (stock and hybrid 0.5) and a worst write of 3-5 ms.
- The branch is a day old and under review; treat the numbers as its shape, not its final performance.

## Run 19 (2026-09-30): the scan thread's queue bound, 128 MB vs 16 MB vs 2 MB

Raw: `run19.csv`, driver `run19.sh`. Same host as runs 16-18, later in the day and measurably slower (the 128 MB idle
mixed1m cells took 32-38 s here against 26-29 in run 17 with the same binary; compare within rows only). BGSAVE, hybrid
build c5183cd4b, `hybrid-snapshot-max-queued-bytes` 128 MB (the default until this run) vs 16 MB vs 2 MB, mixed1m and small
at 0 and 20k writes/s, interleaved per cell, 2 reps.

| dataset | rate | queue bound | save s | extra MB | queue (parent +MB) | CoW MB | scan cpu s | child cpu s | wp99 ms | wmax ms |
|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | 128 MB | 38.5 / 32.5 | 126 / 135 | 98 / 110 | 28 / 25 | 22.2 / 20.9 | 25.5 / 26.7 | - | - |
| mixed1m | 0 | 16 MB | 44.3 / 40.4 | 17 / 17 | 9 / 7 | 8 / 10 | 24.2 / 20.9 | 28.8 / 26.2 | - | - |
| mixed1m | 0 | 2 MB | 47.7 / 40.6 | 4 / 3 | 1 / 0 | 3 / 3 | 23.8 / 17.8 | 26.5 / 25.0 | - | - |
| mixed1m | 20000 | 128 MB | 37.7 / 40.6 | 1193 / 1241 | 91 / 79 | 1184 / 1248 | 18.3 / 18.6 | 21.9 / 24.5 | 0.56 / 0.55 | 15.6 / 16.1 |
| mixed1m | 20000 | 16 MB | 40.7 / 39.6 | 1243 / 1224 | 27 / 29 | 1241 / 1219 | 18.6 / 16.6 | 23.5 / 24.3 | 0.56 / 0.56 | 15.1 / 15.8 |
| mixed1m | 20000 | 2 MB | 42.0 / 38.1 | 1265 / 1197 | 24 / 21 | 1258 / 1190 | 18.0 / 18.4 | 25.2 / 21.0 | 0.56 / 0.54 | 15.7 / 15.6 |
| small | 0 | 128 MB | 30.3 / 31.2 | 6 / 2 | 0 / 1 | 6 / 1 | 30.1 / 31.0 | 2.9 / 2.8 | - | - |
| small | 0 | 16 MB | 31.0 / 31.8 | 2 / 2 | 1 / 1 | 1 / 1 | 30.8 / 31.6 | 2.9 / 2.9 | - | - |
| small | 0 | 2 MB | 30.7 / 31.2 | 2 / 2 | 1 / 1 | 1 / 1 | 30.5 / 31.0 | 2.9 / 2.8 | - | - |
| small | 20000 | 128 MB | 30.1 / 29.6 | 8 / 8 | 7 / 7 | 1 / 1 | 29.8 / 29.5 | 3.1 / 3.1 | 0.51 / 0.54 | 2.3 / 2.5 |
| small | 20000 | 16 MB | 29.5 / 30.9 | 8 / 8 | 7 / 7 | 1 / 1 | 29.4 / 30.6 | 3.1 / 3.1 | 0.52 / 0.49 | 2.6 / 2.6 |
| small | 20000 | 2 MB | 30.3 / 30.5 | 8 / 8 | 7 / 7 | 1 / 1 | 30.1 / 30.4 | 3.1 / 3.0 | 0.52 / 0.52 | 2.4 / 2.2 |

### Reading the run

- **The queue's only measurable benefit is the idle save on datasets with huge fork-class values.** mixed1m idle: 32-38 s
  at 128 MB, 40-44 at 16 MB, 41-48 at 2 MB. The 128 MB queue lets the scan thread run for the whole of one 90 MB hash
  while the child is inside it; 16 MB covers a sixth of it and keeps about half of the gain; 2 MB is the pipe plus a
  little and gives the sum of the two halves back.
- **Under writes the bound does not matter** (37.7-42.0 s for all three, within the run's noise): the child's wall time
  is the limit there, as in runs 16-17.
- **On small the queue never fills in a BGSAVE** (0-7 MB at any bound), so the bound changes nothing. It does fill during
  a full sync (run 18: 90-150 MB, the child drains more slowly into a socket than into a file) while the sync time is the
  replica's load either way, so there the bound is pure memory.
- **Decision (the user's): the default is 16 MB** (config.c, redis.conf, spec section 6, blog). It costs about a tenth of
  the memory of 128 MB where the queue fills, keeps roughly half of the idle mixed1m gain, and the knob remains for
  datasets of hundred-megabyte values. The run 17 and run 18 tables were measured at 128 MB and say so.


## Run 20 (2026-10-01): A/B of the side-table drain (TASK-1.21.3), upstream vs before vs after, c7i.4xlarge

Fresh c7i.4xlarge (18.144.225.10), `run-interleaved.sh run20.csv 0,20000,50000 small,mixed1m 1.0 2`,
`SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15"`, HOT=1.0, scale 1.0 (about 300 MB datasets, so the saves are
2 s cells: this is a regression check of one commit, not a capacity run). Binaries: `up` = upstream
0d6266f2d, `hybrid-before` = d42921437 (TASK-1.25, before the drain), `hybrid` = 817c96857 (the drain,
overlay in the dict metadata, reads skip an empty side table). Two reps per cell, values `rep1/rep2`.

| dataset | rate | config | save s | extra MB | parent growth MB | CoW MB | main CPU s | thread CPU s | ping max ms |
|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | up | 2.20/2.12 | 2/1 | 0/0 | 2/1 | 0.05/0.03 | 0 | 0.69/0.97 |
| mixed1m | 0 | hybrid-before | 1.91/1.93 | 18/17 | 4/1 | 14/16 | 0.04/0.04 | 1.09/1.09 | 0.58/0.68 |
| mixed1m | 0 | hybrid | 1.83/1.83 | 17/17 | 1/1 | 16/16 | 0.04/0.04 | 1.03/1.05 | 0.82/0.71 |
| mixed1m | 20000 | up | 2.22/2.22 | 131/130 | 1/0 | 131/130 | 0.61/0.62 | 0 | 0.74/2.50 |
| mixed1m | 20000 | hybrid-before | 1.92/2.01 | 61/64 | 9/11 | 54/53 | 0.59/0.61 | 0.97/1.06 | 0.64/1.27 |
| mixed1m | 20000 | hybrid | 1.93/1.93 | 62/62 | 8/8 | 57/57 | 0.58/0.58 | 1.07/1.04 | 2.83/3.36 |
| mixed1m | 50000 | up | 2.22/2.32 | 168/169 | 0/0 | 168/169 | 0.85/0.87 | 0 | 2.42/3.46 |
| mixed1m | 50000 | hybrid-before | 2.00/1.90 | 83/82 | 5/9 | 81/77 | 0.78/0.81 | 1.12/1.07 | 3.25/1.50 |
| mixed1m | 50000 | hybrid | 2.02/1.92 | 82/83 | 9/9 | 78/77 | 0.85/0.80 | 1.06/1.08 | 1.53/0.70 |
| small | 0 | up | 2.57/2.51 | 2/1 | 0/0 | 2/1 | 0.06/0.05 | 0 | 5.14/0.85 |
| small | 0 | hybrid-before | 2.32/2.22 | 1/1 | 0/0 | 1/1 | 0.03/0.03 | 2.24/2.16 | 0.72/0.65 |
| small | 0 | hybrid | 2.22/2.22 | 1/1 | 0/0 | 1/1 | 0.03/0.04 | 2.15/2.17 | 0.97/0.75 |
| small | 20000 | up | 2.52/2.52 | 171/171 | 0/0 | 173/173 | 0.64/0.65 | 0 | 0.60/0.69 |
| small | 20000 | hybrid-before | 2.13/2.23 | 3/3 | 2/2 | 1/1 | 0.58/0.58 | 2.01/2.10 | 0.68/0.72 |
| small | 20000 | hybrid | 2.12/2.13 | 3/3 | 2/2 | 1/1 | 0.58/0.57 | 2.04/2.06 | 0.72/0.82 |
| small | 50000 | up | 2.50/2.50 | 239/241 | 0/0 | 241/242 | 1.30/1.31 | 0 | 4.38/3.94 |
| small | 50000 | hybrid-before | 2.02/2.12 | 3/3 | 2/2 | 1/1 | 1.15/1.22 | 1.95/2.01 | 0.58/1.05 |
| small | 50000 | hybrid | 2.20/2.12 | 3/3 | 2/2 | 1/1 | 1.24/1.20 | 2.11/2.01 | 0.63/0.83 |

- **The drain is performance-neutral**: before and after agree within the rep-to-rep spread on save time,
  memory, main-thread and thread CPU at every cell. Worst PING is noise at this scale (single 2-3 ms
  outliers on either side).
- Same picture as runs 6-8 for hybrid versus stock at this size: 3 MB of extra memory against 170-240 MB
  on small under writes, 60-80 MB against 130-170 MB on mixed1m.

## Run 21 (2026-10-01): mixed1m at 4 GB with the 16 MB queue default, BGSAVE and full sync, upstream vs hybrid, c7i.4xlarge

Raw: `run21.csv` (BGSAVE) and `run21s.csv` (full sync), driver `~/run21.sh` on the host (recipe: run 17 for part A,
run 18 for part B). Same instance as run 20 (18.144.225.10). `up` = 0d6266f2d, `hybrid` = e7062762b (TASK-1.21.3 drain,
TASK-1.21.6 stage A, `hybrid-snapshot-max-queued-bytes` at its 16 MB default). mixed1m at scale 16 (19.2M keys, 4.0 GB),
HOT=1.0, 2 reps interleaved per cell, every save and sync `ok`. Runs 17 and 18 measured the same cells with the queue
bound at 128 MB; this run replaces their footnote. Values as rep a / rep b.

### Part A: BGSAVE, rates 0 / 20k / 50k writes/s

| rate | config | save s | fork ms | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | queued peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 43.5 / 39.6 | 39 / 28 | 4 / 1 | 0 | 4 / 1 | 0.6 | 0 | 43.4 / 39.5 | 39.2 / 26.0 | - | - |
| 0 | hybrid | 36.7 / 37.0 | 14 / 14 | 17 / 17 | 8 / 9 | 9 / 8 | 0.5 / 0.6 | 19.2 / 18.8 | 23.9 / 24.1 | 12.0 / 13.7 | - | 16 / 16 |
| 20k | up | 46.2 / 45.6 | 29 / 29 | 2579 / 2559 | 1 | 2578 / 2560 | 10.6 / 10.5 | 0 | 46.0 / 45.5 | 26.1 / 29.2 | 29.7 / 30.7 | - |
| 20k | hybrid | 37.5 / 43.3 | 14 / 15 | 1184 / 1283 | 26 / 28 | 1183 / 1282 | 8.6 / 9.4 | 17.1 / 19.6 | 21.7 / 25.2 | 11.0 / 13.8 | 15.5 / 16.1 | 43 / 48 |
| 50k | up | 44.1 / 39.7 | 30 / 31 | 3263 / 3215 | 3 / 2 | 3261 / 3213 | 17.8 / 16.1 | 0 | 44.0 / 39.6 | 27.0 / 29.5 | 32.2 / 32.5 | - |
| 50k | hybrid | 41.3 / 38.4 | 15 / 15 | 1745 / 1721 | 51 / 51 | 1744 / 1714 | 17.3 / 16.1 | 18.7 / 16.9 | 23.9 / 22.9 | 12.7 / 13.1 | 18.2 / 17.8 | 90 / 87 |

### Part B: diskless full sync to a fresh replica (rdb-channel yes, replica `--repl-diskless-load on-empty-db`), rates 0 / 20k

| rate | config | sync s | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | wmax ms |
|---|---|---|---|---|---|---|---|---|---|
| 0 | up | 16.6 / 16.4 | 3 / 0 | 0 | 3 / 0 | 0.3 / 0.2 | 0 | 14.2 / 14.3 | - |
| 0 | hybrid | 16.5 / 16.6 | 16 / 16 | 7 / 13 | 9 / 3 | 0.2 | 9.0 / 9.0 | 6.4 / 6.4 | - |
| 20k | up | 17.6 / 18.4 | 1451 / 1499 | 1 | 1455 / 1499 | 4.1 / 4.4 | 0 | 14.5 / 14.5 | 29.3 / 29.6 |
| 20k | hybrid | 17.6 / 17.2 | 724 / 711 | 26 / 24 | 705 / 693 | 4.2 / 4.1 | 9.0 / 9.0 | 6.8 / 6.7 | 16.1 / 15.0 |

### Reading the run

- **Idle BGSAVE: 36.7-37.0 s against 39.6-43.5 for stock**, with 17 MB of extra memory against the 136-158 MB the 128 MB
  bound cost in run 17 (where the save was 26-29 s). This is the trade the 16 MB default makes: about a third of the idle
  gain for a tenth of the memory, as run 19 predicted (40-44 s there; this host and day land at 37).
- **Under writes the hybrid keeps its memory advantage and 5-15% of the save time**: 20k 37.5-43.3 s against 45.6-46.2,
  50k 38.4-41.3 against 39.7-44.1; copy-on-write 1.18-1.75 GB against 2.56-3.26 GB; parent growth 26-51 MB. The queued
  peak passes the 16 MB scan-thread bound (43-90 MB) because the main-thread queue of emitted buckets is bounded only by
  the hard mark; still a fifth of stock's child copy-on-write.
- **Worst write latency is the fork stall**: 15-18 ms against 30-33 for stock; worst PING 11-14 against 26-39.
- **Full sync: the sync time is the replica's load either way** (16.5-18.4 s both). The hybrid child spends 6.4-6.8 CPU-s
  against 14.2-14.5 (the scan thread does 9.0 s of the work) and under 20k writes/s the primary pays 0.71-0.72 GB
  against 1.45-1.50 GB.
- The child wall-time gap under writes (child CPU 22-25 s inside a 37-43 s save) is unchanged from run 17 and still the
  open observation.

## Run 22 (2026-10-01): probing the child wall-time gap, mixed1m at 4 GB, idle and 20k writes/s

Raw: `run22-probe-samples.txt` (one line per 0.5 s: child process state, utime+stime, schedstat run/wait, wchan;
scan thread state, schedstat, wchan; INFO queue, keys and bytes counters), driver `~/probe.sh` + `~/sampler.sh` on the
host, same c7i.4xlarge and binaries as run 21, hybrid only, `run.sh ~/probe.csv 0,20000 mixed1m 16 1`.

| cell | wall s | child cpu s | child run-queue wait | scan thread cpu s | child sleeping (pipe_read) | scan sleeping (poll at the 16 MB bound) |
|---|---|---|---|---|---|---|
| idle (save 0) | 35.4 | 20.9 | 0.00 s | 19.5 | 23 of 70 samples | 33 of 70 samples |
| idle (save 1) | 36.4 | 21.5 | 0.00 s | 19.5 | 21 of 72 | 31 of 72 |
| 20k writes/s | 42.1 | 23.9 | 0.00 s | 19.5 | 33 of 83 | 44 of 83 |

Timeline, idle: t = 0-14 s the child sleeps in `pipe_read` about half the time while the scan thread serializes small
values at about 1M keys/s (14M of 19.2M keys, 820 MB sent); the first big hash reaches the child at t = 15 s (keys_fork
3) because the 24 hashes sit where scan order puts them; t = 15-35 s the child serializes the hashes (keys_fork 3 -> 24,
about 0.85 s each) and the scan thread sleeps in poll with the queue pinned at 16 MB, finishing its last 5M keys only as
the child drains between hashes. Wall = scan-bound phase (14 s) + child-bound phase (21 s).

Timeline, 20k writes/s: t = 0-25 s the child is running flat out and the scan thread is parked after 195,471 keys
(bytes sent stuck at 12 MB, queue 11 -> 49 MB: the scan queue at its 16 MB bound plus the main-thread queue of emitted
buckets, which is not bounded). The child's work is the 24 hashes, delivered at once by the main thread: the first HSET
on each hash during the save emits it ahead (a KVOBJ header copy), so the child gets all the big values up front. From
t = 25 s the hashes are done, the child sleeps in `pipe_read` and the scan thread serializes the remaining 19M keys in
17 s. Wall = child-bound phase (25 s) + scan-bound phase (17 s). Neither side ever waits on the run queue; neither side
page-faults (child minor faults 5-167 per save).

### Reading the run

- **The gap is serialization of the two halves, not a stall inside either.** The scan thread needs 19.5 s and the child
  21-24 s; a full overlap would give a 24 s save against 35-42 today and 40-46 for stock. The 16 MB queue is what
  prevents it: the child cannot read the pipe while it is inside a 90 MB hash, so the scan thread blocks after 16 MB.
  Run 17's 26-29 s at the 128 MB bound was the partial overlap that bound bought; run 19 measured the same curve.
- **Under writes the main thread hands the child every big value at the start** (the first write to each hash emits it),
  so the child-bound phase comes first and the scan-bound phase after; the total is the same sum.
- **A bigger queue is the wrong fix**: holding 1 GB of scan output in anonymous parent memory to hide 21 s of hashing.
  Two designs give the overlap without that memory: (1) the scan thread spools its output to a file instead of the pipe
  (a spool in the save's directory; page cache, reclaimable, no parent memory, no bound, no poll), and the child copies
  spool -> RDB file or socket between big values and at the end, which also lets the child serialize the big values
  first; (2) a per-db index of SNAP_FORK values maintained at placement time, so the child can start on the big values
  at the fork instant instead of waiting for scan order. (1) alone gives the overlap; (2) additionally removes the
  dependence on scan order and makes the child's part start at t = 0 in the idle case. Proposed as a task.
- **Correction (2026-10-01, after run 29).** "The 24 hashes sit where scan order puts them" undersold what the probe
  showed: the first hash at 12.5-12.8M of 19.2M keys on both saves is not where 24 uniformly hashed keys land. The
  probe's instance was populated live (no cache yet) and its main dict was still mid-rehash from 2^24 to 2^25 when the
  saves ran: the walker visits table 0 from `rehashidx` up and only then table 1 (snapshot.c, the window loop), and the
  24 hashes, inserted last, were all in table 1, behind the 2/3 of the keys still in table 0. A dict loaded from the RDB
  cache (DEBUG RELOAD, RESIZEDB hint, no rehash) spreads them evenly: measured locally with 1M strings + 24 hashes and
  `rdb-key-save-delay`, the first hash is met at 1-8% of the scan, the 24th at 92-99%, after a live populate, after
  DEBUG RELOAD and in a fresh process alike. Consequence: with the pipe the order never mattered (the scan parks while
  the child is inside a hash, so wall = scan + child either way), but with the spool the idle gain depends on the child
  getting big values early. Runs 23-29 loaded from the cache, so the hashes came at a steady rate and the child was
  busy from the start (run 29 idle: child CPU 24.9 s of a 25.5 s save). On the probe's layout the spool alone would
  have given about 13 + 21 = 34 s, no better than the pipe. Design (2), the per-db index of SNAP_FORK values handed to
  the child at the fork instant, is what makes the idle case independent of scan order; under writes the main thread's
  emit-ahead already does this.

## Run 23 (2026-10-01): spool file instead of the pipe (TASK-1.30, first version), mixed1m at 4 GB and small, c7i.4xlarge

Raw: `run23.csv`, driver `~/run23.sh` on the host. Same instance and layout as runs 20-22. One binary, the spool
commit c85968b09 as first built (every BUFFER message to the spool; the scan thread's close of the spool fixed in the
same commit but after this run), `hybrid-nospool` = `--hybrid-snapshot-spool no` (pipe + 16 MB queue, run 21's shape),
`hybrid` = spool on. mixed1m scale 16, rates 0 / 20k / 50k, 2 reps interleaved; small scale 13.5, rates 0 / 20k, 1 rep.
Values as rep a / rep b.

| dataset | rate | config | save s | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | spooled MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | nospool | 35.8 / 36.9 | 20 / 18 | 8 / 8 | 12 / 10 | 0.5 | 18.5 / 19.3 | 22.0 / 24.5 | 17.6 / 12.0 | - | 0 |
| mixed1m | 0 | spool | 25.8 / 24.9 | 2 / 2 | 1 / 1 | 1 / 1 | 0.4 | 20.3 / 19.2 | 24.1 / 24.1 | 56.1 / 57.2 | - | 1071 |
| mixed1m | 20k | nospool | 43.3 / 43.1 | 1283 / 1282 | 31 / 30 | 1281 / 1277 | 10.2 / 9.4 | 19.0 / 19.2 | 25.7 / 25.3 | 15.3 / 14.8 | 16.2 / 15.4 | 0 |
| mixed1m | 20k | spool | 25.1 / 24.6 | 915 / 906 | 7 / 7 | 913 / 901 | 6.3 / 5.8 | 20.3 / 18.0 | 24.9 / 24.5 | 55.2 / 58.1 | 57.2 / 61.2 | 1072 |
| mixed1m | 50k | nospool | 39.8 / 41.4 | 1733 / 1749 | 51 / 53 | 1729 / 1744 | 16.9 / 14.3 | 17.2 / 18.1 | 24.0 / 24.7 | 14.3 / 20.5 | 17.2 / 22.5 | 0 |
| mixed1m | 50k | spool | 25.1 / 23.5 | 1510 / 1470 | 7 / 7 | 1509 / 1470 | 11.1 / 10.4 | 20.4 / 19.9 | 25.0 / 23.4 | 54.5 / 56.0 | 58.0 / 57.7 | 1072 |
| small | 0 | nospool | 30.1 | 6 | 1 | 5 | 0.4 | 29.9 | 2.9 | 5.0 | - | 0 |
| small | 0 | spool | 33.6 | 2 | 1 | 1 | 0.6 | 33.2 | 2.1 | 154.8 | - | 2987 |
| small | 20k | nospool | 31.5 | 8 | 7 | 1 | 6.6 | 31.2 | 3.2 | 0.8 | 2.7 | 0 |
| small | 20k | spool | 30.1 | 8 | 7 | 1 | 6.5 | 29.8 | 2.2 | 153.3 | 153.8 | 2988 |

### Reading the run

- **mixed1m saves in 24-26 s at every write rate**, where the pipe shape takes 36-43 and stock 40-46 (run 21): the two
  halves overlap as run 22 predicted (max of scan 19-20 s and child 24-25 s). The shorter save also cuts the child's
  copy-on-write under writes (0.90-0.91 GB against 1.28 at 20k, 1.47-1.51 against 1.73-1.75 at 50k) and the main
  thread's CPU (6 s against 10 at 20k: fewer emissions ahead of a faster walker). Parent growth 7 MB against 30-53: the
  queue holds only big-value headers.
- **Two costs of spooling everything, both fixed in the follow-up commit:** (1) worst PING 55-58 ms on mixed1m and
  153-155 ms on small, which is the main thread's close of the unlinked spool freeing its 1-3 GB of pages at save end
  (now the scan thread closes its end and the child's exit frees the pages); (2) on small, where the child keeps up, the
  spool is pure overhead: 3.0 GB written and read for nothing, +3.3 s of scan-thread CPU idle (33.2 against 29.9).
  The user's refinement measured as run 24: the queue stays the primary path and the spool takes only the overflow once
  the queue is at its bound, with the scan thread returning to the queue when the child has drained it to half.
- The benchmark's `dir` is tmpfs, so here the spool's pages are RAM, not reclaimable page cache; they are outside
  `used_memory` and RSS (extra memory 2 MB) and are freed at save end. On a disk-backed `dir` they are page cache.

## Run 24 (2026-10-01): queue first, spool as the overflow (TASK-1.30 final), mixed1m at 4 GB and small, c7i.4xlarge

Raw: `run24.csv`, driver `~/run24.sh`. Same instance and layout as runs 20-23. Binary bc33196f5: `hybrid-nospool` =
`--hybrid-snapshot-spool no` (pipe + 16 MB queue, the scan thread waits at the bound), `hybrid` = the default: the queue
fills first, BUFFER messages overflow to the unlinked spool once the queue is at its 16 MB bound, the scan thread
returns to the queue when the child has drained it to half; the scan thread closes its spool end, the child's exit
frees the pages. mixed1m scale 16, rates 0 / 20k / 50k, 2 reps interleaved; small scale 13.5, rates 0 / 20k, 1 rep.

| dataset | rate | config | save s | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | spooled MB | queued peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | nospool | 34.8 / 37.0 | 20 / 17 | 8 / 5 | 12 / 12 | 0.5 | 19.3 / 19.4 | 21.3 / 24.2 | 17.3 / 13.9 | - | 0 | 16 |
| mixed1m | 0 | overflow spool | 25.4 / 26.1 | 18 / 17 | 1 / 2 | 17 / 15 | 0.4 | 19.1 / 19.1 | 24.5 / 24.6 | 14.3 / 11.5 | - | 951 / 803 | 16 |
| mixed1m | 20k | nospool | 40.5 / 40.4 | 1239 / 1238 | 29 / 26 | 1236 / 1238 | 9.4 / 9.3 | 18.3 / 18.8 | 23.6 / 23.0 | 12.1 / 11.4 | 15.5 / 15.5 | 0 | 45 / 44 |
| mixed1m | 20k | overflow spool | 24.4 / 21.6 | 909 / 835 | 10 / 11 | 902 / 826 | 6.2 / 5.3 | 19.9 / 19.4 | 24.4 / 21.5 | 13.0 / 13.2 | 16.6 / 15.7 | 1063 | 23 |
| mixed1m | 50k | nospool | 40.3 / 42.3 | 1736 / 1752 | 52 / 56 | 1730 / 1745 | 16.8 / 17.6 | 18.2 / 18.2 | 23.4 / 25.4 | 13.0 / 12.3 | 16.9 / 17.0 | 0 | 88 / 95 |
| mixed1m | 50k | overflow spool | 21.4 / 21.2 | 1423 / 1414 | 5 / 11 | 1420 / 1405 | 9.7 / 9.6 | 18.2 / 19.6 | 21.4 / 21.0 | 14.8 / 13.7 | 17.4 / 18.2 | 1064 | 31 / 33 |
| small | 0 | nospool | 29.9 | 6 | 0 | 6 | 0.4 | 29.7 | 3.0 | 4.2 | - | 0 | 0 |
| small | 0 | overflow spool | 31.5 | 2 | 1 | 1 | 0.4 | 31.3 | 3.1 | 1.8 | - | 0 | 0 |
| small | 20k | nospool | 30.7 | 8 | 7 | 1 | 6.3 | 30.5 | 3.1 | 1.0 | 2.3 | 0 | 98 |
| small | 20k | overflow spool | 31.3 | 8 | 7 | 1 | 6.6 | 31.2 | 3.3 | 1.5 | 2.7 | 0 | 100 |

### Reading the run

- **mixed1m: 21-26 s at every write rate**, against 35-42 for the pipe shape and 40-46 for stock (run 21): idle 25-26
  (-30%), 20k 22-24 (-45%), 50k 21 (-49%). Under writes the save is now shorter than idle because the main thread hands
  the child every big value at the first write to it (run 22), so the child starts on them at t = 0 and the spool
  absorbs the scan's output meanwhile. Copy-on-write follows the save time down (0.83-0.91 GB against 1.24 at 20k,
  1.41-1.42 against 1.73-1.75 at 50k), and so does the main thread's CPU (5-6 s against 9 at 20k, 10 against 17 at 50k:
  fewer buckets to emit ahead of a faster walker).
- **Memory: the queue holds at most its 16 MB bound plus big-value headers** (queued peak 16 / 23 / 31-33 MB against
  16 / 44-45 / 88-95 for the pipe shape, whose main-thread queue grows while the scan thread is parked); parent growth
  1-11 MB. The 0.8-1.1 GB that overflowed sits in the spool (page cache on disk, RAM on this tmpfs benchmark dir),
  outside `used_memory` and RSS, freed when the child exits.
- **Latency: back to the fork stall.** Worst PING 11.5-14.8 ms, worst write 15.7-18.2 ms, the same as the pipe shape;
  run 23's 55-155 ms close spike is gone.
- **small never touches the file** (0 MB spooled: the child keeps up and the queue never reaches its bound) and stays
  within one rep's noise of the pipe shape (31.5 against 29.9 idle, 31.3 against 30.7 at 20k, single reps on a dataset
  whose cells spread 29-33 s in earlier runs).
- The remaining gap to max(scan, child) is small: 21-26 s against 19-20 s of scan CPU and 21-25 s of child CPU.
- Idle depends on the big values arriving early in scan order (see the run 22 correction): here the dataset comes
  from the RDB cache and the 24 hashes are spread evenly, so the child is busy from the first seconds.

## Run 25 (2026-10-01): full sync through the overflow spool, mixed1m at 4 GB, c7i.4xlarge

Raw: `run25.csv`, driver `~/run25.sh`. Run 18/21 recipe (`SYNC=1`, rdb-channel yes, replica
`--repl-diskless-load on-empty-db`), binary bc33196f5, 1 rep per cell.

| rate | config | sync s | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | spooled MB | queued peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | nospool | 16.2 | 19 | 9 | 10 | 0.24 | 8.8 | 6.6 | 15.5 | - | 0 | 16 |
| 0 | overflow spool | 16.2 | 16 | 0 | 16 | 0.23 | 8.7 | 6.3 | 12.7 | - | 797 | 15 |
| 20k | nospool | 17.0 | 708 | 24 | 691 | 4.0 | 8.9 | 6.5 | 11.7 | 15.4 | 0 | 25 |
| 20k | overflow spool | 16.9 | 692 | 19 | 688 | 3.8 | 9.0 | 6.4 | 14.2 | 15.5 | 916 | 18 |

- **A full sync is unchanged**: 16.2 s idle and 16.9-17.0 s at 20k writes/s either way, the replica's load time as
  in runs 18 and 21 (the uncompressed stream a diskless-loading replica asks for makes the child three times faster
  than the same binary's BGSAVE, so nothing waited on the pipe in the first place). The spool carries 0.8-0.9 GB
  of it (the child drains the spool into the socket between big values), the queue peak drops to 15-18 MB, memory
  and latency are within noise. No regression, as TASK-1.30's AC3 asked.

## Runs 26-28 (2026-10-01): the spool's true footprint (TASK-1.30, "reflect true memory consumption")

The spool's pages are outside `used_memory` and RSS (page cache on disk, RAM on this tmpfs benchmark dir), so run 24's
"extra 17 MB" hid about 1 GB. Three steps, each measured on mixed1m at 4 GB on the same host (`hybrid` only):

| run | child behaviour | footprint measure | idle: spooled / footprint peak MB | 20k: spooled / peak | 50k: spooled / peak |
|---|---|---|---|---|---|
| 26 | pipe-first, holes punched 16 MB behind the reads | written minus first data offset | 258 / 258 | 1060 / 1060 | - |
| 27 | plus: flush the spool after every big value | same | 323-330 / 307-314 | 1060 / 1044 | 1061-1063 / 1045-1047 |
| 28 | same, hole punches aligned to 4 KB blocks | same | 337-350 / 61-62 | 1060-1061 / 60-64 | 1061-1065 / 59-70 |

- **Run 26** measured no reduction because the child, with pipe-first alone, handled the queued big values back to back and
  drained the spool only afterwards: the file held everything written in the meantime.
- **Run 27** flushed the spool after each big value, yet the peak still read "written minus 16 MB": an strace of the child
  showed the drains and punches happening as intended, so the *measure* was wrong. A hole punched to an unaligned byte
  offset leaves the straddling 4 KB block allocated, and `SEEK_DATA` from the start of the file stops at the first such
  block for good.
- **Run 28**, punches aligned to blocks: the footprint peaks at 59-70 MB while 0.34-1.07 GB pass through, about one big
  value's worth of scan output (the hashes take the child 0.85 s each, the scan thread produces about 70 MB/s). Save
  times 21-25 s, as in run 24. Two cells show 34-41 ms worst PING: the main thread's `SEEK_DATA` walked the whole punched
  prefix (a gigabyte of holes, page by page) on every INFO call; fixed by resuming from the previous frontier (run 29).
- Found on the way, by this test coverage rather than by the benchmark: a torn message header read by the child while
  the scan thread was still writing it (fixed: the scan thread publishes the committed spool length through a shared
  page and the child never reads past it), and a crash in the hybrid child that predates the spool: the arena's 16 TB
  range is not mapped in the child, the kernel reused those addresses for the child's own heap, and `zmalloc_is_nofork`
  then routed a realloc of a child buffer to the parent-only arena (fixed: the child re-reserves the range PROT_NONE
  right after the fork). The latter is what the 'converges under write load' test's occasional second save was.

## Run 29 (2026-10-01): final spool (overflow, aligned punches, committed offset, frontier resume) vs pipe only, c7i.4xlarge

Raw: `run29.csv` (header restored from run 28 after an interrupted first start), driver `~/run29.sh`. Binary fd2034f0b.
`hybrid-nospool` = `--hybrid-snapshot-spool no`, `hybrid` = default. mixed1m scale 16, rates 0 / 20k / 50k, 2 reps
interleaved; small scale 13.5, rates 0 / 20k, 1 rep. Every save `ok`. "spool peak" is the file's true footprint
(allocated bytes not yet consumed by the child).

| dataset | rate | config | save s | extra MB | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | spooled MB | spool peak MB | queued peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | nospool | 34.8 / 35.2 | 20 / 18 | 9 / 1 | 11 / 17 | 0.5 | 17.3 / 19.4 | 21.7 / 21.8 | 15.4 / 13.1 | - | 0 | 0 | 16 |
| mixed1m | 0 | spool | 25.6 / 25.4 | 17 / 17 | 10 / 2 | 7 / 15 | 0.4 / 0.3 | 17.1 / 18.5 | 24.9 / 24.7 | 11.1 / 10.2 | - | 957 / 922 | 77 / 73 | 16 |
| mixed1m | 20k | nospool | 41.1 / 39.3 | 1249 / 1218 | 29 / 27 | 1245 / 1216 | 9.7 / 9.3 | 18.2 / 19.2 | 24.3 / 21.5 | 14.8 / 12.6 | 15.5 / 16.1 | 0 | 0 | 46 / 43 |
| mixed1m | 20k | spool | 24.3 / 21.4 | 904 / 829 | 12 / 7 | 897 / 824 | 6.2 / 5.5 | 18.9 / 19.5 | 24.2 / 21.3 | 15.0 / 11.9 | 15.4 / 15.8 | 1063 | 71 / 61 | 22 / 23 |
| mixed1m | 50k | nospool | 41.9 / 41.5 | 1748 / 1745 | 54 / 54 | 1745 / 1742 | 15.7 / 14.5 | 17.9 / 17.7 | 25.4 / 25.2 | 15.4 / 21.7 | 16.8 / 22.4 | 0 | 0 | 95 / 94 |
| mixed1m | 50k | spool | 25.7 / 24.4 | 1529 / 1507 | 12 / 14 | 1524 / 1494 | 11.5 / 10.3 | 19.6 / 19.4 | 25.6 / 24.4 | 11.9 / 15.8 | 17.4 / 17.0 | 1064 | 73 / 69 | 33 |
| small | 0 | nospool | 29.6 | 4 | 0 | 4 | 0.4 | 29.4 | 2.9 | 4.0 | - | 0 | 0 | 0 |
| small | 0 | spool | 32.9 | 2 | 1 | 1 | 0.5 | 32.7 | 3.1 | 0.9 | - | 0 | 0 | 0 |
| small | 20k | nospool | 31.8 | 8 | 7 | 1 | 6.8 | 31.6 | 3.1 | 1.4 | 2.4 | 0 | 0 | 102 |
| small | 20k | spool | 31.6 | 8 | 7 | 1 | 6.9 | 31.4 | 3.2 | 1.0 | 2.3 | 0 | 0 | 101 |

### Reading the run

- **mixed1m: 21-26 s at every write rate against 35-42 for the pipe shape** (run 21's stock: 40-46), as run 24; the
  three fixes since (committed offset, aligned punches, frontier resume) cost nothing measurable.
- **The spool's true footprint is 61-77 MB** while 0.92-1.06 GB pass through it: one big value's worth of scan output,
  freed as the child consumes it; the queue stays at 16-33 MB; parent growth 2-14 MB. This is the number to put next to
  RSS: the save holds about 90 MB outside `used_memory` at its peak, not a gigabyte.
- **Latency is back to the fork stall**: worst PING 10-16 ms (run 27/28's 34-41 ms SEEK_DATA walks are gone), worst
  write 15-17 ms.
- **small never spools.** Its idle cell reads 32.9 against 29.6 s (single reps; the same cell has read 29.6-33.6 s
  for both shapes across runs 23, 24 and 29), its 20k cell 31.6 against 31.8. Flagged, not established: a two-rep
  interleaved small pass would settle whether the per-buffer drain attempt costs anything on a dataset the child
  keeps up with.

## Run 30 (2026-10-01): two channels and a small-first child (TASK-1.31, first build 3406f4b4c), mixed1m at 4 GB and small, c7i.4xlarge

Raw: `run30.csv`, `run30s.csv` (full sync), driver `~/run30.sh`. The user's design: the scan thread feeds two pipes
(BUFFER messages on a small channel, KVOBJ/END/ABORT on a big one), the child takes the small channel while the
parent reports a small backlog of 1 MB or more and a big value otherwise, `hybrid-snapshot-max-queued-bytes` default
100 MB, spool off by default. `hybrid` = that default; `hybrid-spool` = `--hybrid-snapshot-spool yes` (spool as the
small channel's overflow past the bound, in stream order through SPOOL markers); `hybrid-q16` = the two channels
with run 29's 16 MB bound. mixed1m scale 16, rates 0 / 20k / 50k, 2 reps interleaved; small scale 13.5, rates
0 / 20k, 2 reps (`hybrid`, `hybrid-spool`); full sync (run 25 recipe) rates 0 / 20k, 1 rep, `hybrid`. Values as
rep a / rep b. "queued peak" is oq + mq (both queues plus the main thread's emitted buckets).

| dataset | rate | config | save s | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | queued peak MB | spooled MB | spool peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | hybrid | 33.2* / 26.2 | 48 / 110 | 9 / 8 | 0.5 / 0.4 | 18.9 / 19.4 | 21.1 / 24.9 | 17.3 / 12.6 | - | 54 / 100 | 0 | 0 |
| mixed1m | 0 | hybrid-spool | 27.2 / 27.0 | 103 / 99 | 2 / 6 | 0.4 | 17.7 / 18.9 | 23.8 / 23.7 | 12.3 / 13.5 | - | 100 | 8 / 16 | 8 / 16 |
| mixed1m | 0 | hybrid-q16 | 32.9 / 35.9 | 7 / 9 | 10 / 8 | 0.5 | 19.0 / 19.4 | 21.0 / 23.3 | 11.4 / 10.6 | - | 16 | 0 | 0 |
| mixed1m | 20k | hybrid | 28.9 / 35.1 | 101 / 85 | 1014 / 1145 | 6.8 / 8.1 | 17.6 / 17.5 | 23.0 / 24.3 | 14.9 / 12.1 | 15.3 / 15.5 | 111 / 113 | 0 | 0 |
| mixed1m | 20k | hybrid-spool | 21.2 / 23.3 | 95 / 97 | 815 / 874 | 5.1 / 5.6 | 17.9 / 17.9 | 21.1 / 23.1 | 13.4 / 11.5 | 16.4 / 16.1 | 106 | 119 / 183 | 119 / 71 |
| mixed1m | 20k | hybrid-q16 | 36.4 / 39.0 | 19 / 18 | 1166 / 1212 | 8.8 / 9.1 | 19.1 / 19.2 | 21.3 / 23.8 | 11.2 / 14.6 | 15.8 / 16.3 | 28 / 30 | 0 | 0 |
| mixed1m | 50k | hybrid | 36.5 / 33.0 | 78 / 93 | 1696 / 1655 | 15.2 / 11.1 | 19.5 / 17.5 | 23.3 / 23.2 | 15.8 / 16.5 | 16.7 / 17.5 | 133 / 131 | 0 | 0 |
| mixed1m | 50k | hybrid-spool | 24.0 / 21.2 | 81 / 96 | 1490 / 1412 | 10.6 / 8.8 | 20.3 / 19.9 | 23.8 / 21.2 | 13.8 / 15.8 | 17.6 / 17.1 | 117 | 577 / 563 | 244 / 162 |
| mixed1m | 50k | hybrid-q16 | 38.9 / 35.8 | 23 / 21 | 1722 / 1691 | 16.2 / 14.9 | 17.4 / 18.0 | 25.0 / 21.5 | 15.9 / 13.8 | 17.7 / 18.8 | 54 / 48 | 0 | 0 |
| small | 0 | hybrid | 29.4* / 31.0 | 0 / 1 | 6 / 1 | 0.4 | 29.2 / 30.7 | 3.0 | 4.0 / 1.1 | - | 0 | 0 | 0 |
| small | 0 | hybrid-spool | 31.6 / 32.3 | 1 | 1 | 0.4 | 31.4 / 32.1 | 3.0 | 0.9 | - | 0 | 0 | 0 |
| small | 20k | hybrid | 31.1 / 31.6 | 7 | 1 | 6.5 / 6.8 | 30.8 / 31.4 | 3.2 | 1.0 / 0.9 | 2.2 / 2.5 | 99 / 101 | 0 | 0 |
| small | 20k | hybrid-spool | 30.7 / 31.0 | 7 | 1 | 6.4 / 6.5 | 30.5 / 30.8 | 3.2 | 1.1 / 0.8 | 2.8 / 2.6 | 98 / 99 | 0 | 0 |
| sync mixed1m | 0 | hybrid | 16.2 | 54 | 3 | 0.2 | 8.9 | 6.5 | 19.6 | - | 57 | 0 | 0 |
| sync mixed1m | 20k | hybrid | 17.0 | 99 | 695 | 3.8 | 9.3 | 6.4 | 15.9 | 15.9 | 104 | 0 | 0 |

\* first cell of the dataset, right after the live populate (run 16 pitfall): for mixed1m that layout also puts the
24 hashes last in scan order (the run 22 correction), so it is not comparable.

### Reading the run

- **Idle, from the cache: the bounded two-channel shape overlaps (26.2 s against run 29's 25.4-25.6 with the spool
  and 34.8-35.2 pipe-only)**, with the queue at its 100 MB bound and parent growth 110 MB: the child is the longer
  side (24.9 s CPU against 19.4 of scan), so whatever the policy, the scan thread's lead accumulates up to the bound.
  The 16 MB bound does not (32.9-35.9 s): one hash's worth of scan output, about 47 MB, has to fit.
- **Under writes the bounded shape did NOT overlap: 28.9-36.5 s against 21.2-24.0 for the spool shape** (run 29's
  spool: 21.4-25.7; pipe-only 39-42). Parent growth 78-101 MB says the queue hit the bound and the scan thread parked.
  Cause (fixed as bfaa21174, run 30b): the child's rule read "small channel while the backlog is 1 MB or more" but
  the child could only act on it when the small *pipe* was readable, and the scan thread pushes the queue into the
  pipe only at its own enqueues (about once a millisecond, a pipe's worth each time). At every such gap the child
  found the pipe empty and the big channel ready, and took the next big value with tens of megabytes waiting in
  the parent's queue; with the 24 hashes handed over at the first write to each, that is the back-to-back shape of
  run 17 again, slightly interleaved. The fix makes the child wait up to 20 ms for the pending backlog before taking
  a big value.
- **The spool shape is unchanged by the two channels** (21.2-27.2 s at every rate), with the spool doing more of the
  work than in run 29 because the queue now fills to 100 MB before anything spills: 8-16 MB spooled idle, 119-183 MB
  at 20k, 563-577 MB at 50k, footprint peak up to 244 MB (the child reads spooled segments at their place in the
  stream, after the queued buffers that precede them, so the footprint is no longer bounded by one big value's
  worth as in run 29).
- **small is noise either way**: 29.4-32.3 idle and 30.7-31.6 at 20k for both configs (two reps each); nothing is
  spooled and the queue never fills (the 98-101 MB peak at 20k is the main thread's emitted buckets, as in runs
  24-29). This settles run 29's single-rep flag: no cost from the spool's drain attempt.
- **Full sync unchanged**: 16.2 / 17.0 s (run 25: 16.2 / 16.9-17.0).
- Latency as before: worst PING 10.6-17.3 ms (the fork stall), worst write 15.3-18.8 ms.

## Run 30b (2026-10-01): two channels, the child waits for a pending small backlog (bfaa21174), mixed1m at 4 GB and small, c7i.4xlarge

Raw: `run30b.csv`, `run30bs.csv`, driver `~/run30b.sh`, chained after run 30 by `~/chain30b.sh` (rebuild of
`~/redis-2ch` with the fix). Same layout as run 30 without `hybrid-q16`: `hybrid` = two channels, 100 MB bound, no
spool (the defaults); `hybrid-spool` = the spool as the small channel's overflow. The fix: when the small pipe is
momentarily empty but the parent reports a small backlog of 1 MB or more, the child polls the small pipe for up to
20 ms before taking a big value (run 30 took the big value at once at every such gap).

| dataset | rate | config | save s | parent +MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | wmax ms | queued peak MB | spooled MB | spool peak MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 0 | hybrid | 32.1* / 22.7 | 63 / 59 | 4 / 1 | 0.4 / 0.3 | 17.7 / 19.1 | 21.3 / 20.7 | 19.7 / 12.5 | - | 58 / 54 | 0 | 0 |
| mixed1m | 0 | hybrid-spool | 24.5 / 25.8 | 69 / 71 | 4 / 9 | 0.3 / 0.4 | 17.4 / 17.5 | 23.7 / 23.5 | 9.1 / 12.8 | - | 67 | 0 | 0 |
| mixed1m | 20k | hybrid | 24.0 / 23.6 | 94 / 95 | 886 / 880 | 5.9 / 5.6 | 19.2 / 19.5 | 23.8 / 23.4 | 15.4 / 12.0 | 15.5 / 15.5 | 104 / 101 | 0 | 0 |
| mixed1m | 20k | hybrid-spool | 25.3 / 23.9 | 67 / 96 | 952 / 883 | 6.1 / 5.9 | 20.4 / 19.2 | 25.0 / 23.7 | 11.6 / 14.9 | 15.8 / 15.8 | 104 / 103 | 11 / 2 | 11 / 2 |
| mixed1m | 50k | hybrid | 21.0 / 22.7 | 80 / 78 | 1406 / 1458 | 8.2 / 10.0 | 18.0 / 19.3 | 20.8 / 22.6 | 14.4 / 14.4 | 17.2 / 17.4 | 113 / 116 | 0 | 0 |
| mixed1m | 50k | hybrid-spool | 24.2 / 24.9 | 83 / 87 | 1488 / 1503 | 8.8 / 10.9 | 19.4 / 20.5 | 24.0 / 24.7 | 11.7 / 15.9 | 17.1 / 17.6 | 115 / 116 | 97 / 98 | 33 / 24 |
| small | 0 | hybrid | 31.4* / 30.3 | 1 | 6 / 1 | 0.4 | 31.2 / 30.1 | 3.0 | 5.6 / 1.0 | - | 0 | 0 | 0 |
| small | 0 | hybrid-spool | 31.1 / 30.4 | 1 | 1 | 0.4 | 30.9 / 30.1 | 3.0 | 0.9 / 0.8 | - | 0 | 0 | 0 |
| small | 20k | hybrid | 28.7 / 30.0 | 7 | 1 | 5.9 / 6.4 | 28.5 / 29.9 | 3.1 | 0.9 / 1.3 | 2.5 / 2.4 | 92 / 96 | 0 | 0 |
| small | 20k | hybrid-spool | 30.7 / 30.0 | 7 | 1 | 6.6 / 6.1 | 30.5 / 29.8 | 3.2 | 0.9 / 0.8 | 2.5 / 2.3 | 98 / 96 | 0 | 0 |
| sync mixed1m | 0 | hybrid | 15.9 | 49 | 7 | 0.2 | 8.8 | 6.3 | 15.1 | - | 54 | 0 | 0 |
| sync mixed1m | 20k | hybrid | 16.5 | 102 | 675 | 3.8 | 9.0 | 6.2 | 14.6 | 15.5 | 95 | 0 | 0 |

\* first cell after the live populate (see run 30).

### Reading the run

- **The bounded two-channel shape now overlaps at every rate without a spool: mixed1m 22.7 s idle, 23.6-24.0 at
  20k, 21.0-22.7 at 50k writes/s** (run 29 with the spool: 25.4-25.6 / 21.4-24.3 / 24.4-25.7; pipe-only 35-42;
  stock 40-46). The save is at the child's CPU (20.7-23.8 s). TASK-1.31 AC5 met: within 10% of run 29, in fact
  2-10% faster idle and at 50k.
- **Memory: queue peak 54-58 MB idle (one hash's worth of scan output, never the bound), 101-116 MB under writes**,
  where the main thread's emitted buckets (mq, counted in the same figure) ride on top of the 100 MB small-channel
  bound; parent growth 59-95 MB, all of it released at the end and none of it counted for eviction. No spool, no
  file: the whole save's footprint is in used_memory.
- **The spool shape is now a little slower than the bounded one** (24.5-25.8 idle, 23.9-25.3 at 20k, 24.2-24.9 at
  50k) and spools 0 / 2-11 / 97-98 MB: with the queue filling to 100 MB first the spool is reached only at 50k,
  where the child then copies about 100 MB from the file in order. Off by default is the right call; it stays as
  the option for TASK-1.29 (inline syncs under writes to big keys) and for values larger than the bound allows.
- **small**: 28.7-31.4 s for both configs across two reps, nothing spooled, the queue never fills idle; the
  one-rep flag of run 29 is closed as noise.
- **Full sync**: 15.9 / 16.5 s (run 25: 16.2 / 16.9-17.0; run 30: 16.2 / 17.0).
- Latency unchanged: worst PING 9-20 ms (the fork stall, the 19.7 was the post-populate cell), worst write
  15.5-17.6 ms.

## Run 31 (2026-10-01): three-way, stock upstream vs the two-channel hybrid vs Valkey forkless, mixed1m and small at 4 GB, c7i.4xlarge

Raw: `run31.csv`, driver `~/run31.sh`. `up` = upstream 0d6266f2d (`~/redis-up`), `hybrid` = bfaa21174 (`~/redis-2ch`, two
channels, 100 MB bound, no spool, the defaults), `valkey-forkless` = Valkey 06d35aca6 `--forkless-infrastructure-enabled yes
--bgsave-default-method forkless`. mixed1m scale 16 and small scale 13.5 (about 4 GB each), rates 0 / 20k / 50k at HOT=1.0,
2 reps interleaved per cell, one host and day. Ranges are rep a / rep b (one value when they agree within 0.05).
"extra" = peak (parent RSS + child private dirty) minus the parent's RSS before the save. Run 17 was the previous three-way
on mixed1m (hybrid then with the 128 MB single FIFO); run 12 the previous one on small.

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | idle | stock upstream | 39.8 / 45.8 * | 29 / 48 | 1 / 4 | 1 / 4 | 0.6 / 0.7 | 0.0 | 39.6 / 45.6 | 26.1 / 47.0 | - | - | - | - | 0 |
| mixed1m | idle | hybrid (two channels) | 25.8 / 26.3 | 14 / 14 | 67 / 75 | 3 / 8 | 0.3 / 0.4 | 19.3 / 19.7 | 24.7 / 24.8 | 10.5 / 11.6 | - | - | - | - | 0 |
| mixed1m | idle | Valkey forkless | 49.7 / 53.7 | 0 | 0 | 0 | 11.4 / 12.1 | 41.2 / 45.1 | 0.0 | 2.1 / 2.6 | - | - | - | - | 0 |
| mixed1m | 20k | stock upstream | 44.4 / 46.0 | 29 / 30 | 2532 / 2573 | 2531 / 2573 | 10.2 / 10.4 | 0.0 | 44.3 / 45.9 | 29.9 / 30.7 | 0.52 | 30 / 31 | 19997 | 0 | 0 |
| mixed1m | 20k | hybrid (two channels) | 21.9 / 25.2 | 15 / 15 | 875 / 939 | 835 / 920 | 5.4 / 6.1 | 19.8 / 20.2 | 21.7 / 24.9 | 11.3 / 13.5 | 0.54 | 16 / 16 | 19999 | 0 | 0 |
| mixed1m | 20k | Valkey forkless | 44.9 / 49.6 | 0 | 3 | 0 | 13.8 / 14.6 | 41.5 / 46.4 | 0.0 | 1.9 | 1.57 | 20665 / 22597 | 15269 / 15530 | 6 / 7 | 9 |
| mixed1m | 50k | stock upstream | 43.6 / 45.0 | 31 / 31 | 3256 / 3271 | 3254 / 3269 | 15.2 / 17.4 | 0.0 | 43.4 / 44.8 | 27.0 / 29.7 | 0.34 / 0.60 | 32 / 33 | 49990 | 0 | 0 |
| mixed1m | 50k | hybrid (two channels) | 25.1 / 25.5 | 15 / 15 | 1552 / 1572 | 1511 / 1518 | 9.2 / 10.8 | 20.6 / 21.0 | 24.9 / 25.2 | 12.6 / 13.6 | 0.46 / 0.63 | 18 | 49998 | 0 | 0 |
| mixed1m | 50k | Valkey forkless | 45.3 / 49.5 | 0 | 8 | 0 | 17.9 / 19.5 | 44.4 / 48.6 | 0.0 | 1.5 / 1.7 | 1.41 | 22335 / 23892 | 37340 / 38458 | 10 | 16 |
| small | idle | stock upstream | 34.8 / 36.3 * | 30 / 48 | 1 / 4 | 1 / 4 | 0.5 | 0.0 | 34.7 / 36.2 | 27.9 / 46.6 | - | - | - | - | 0 |
| small | idle | hybrid (two channels) | 30.8 / 33.2 | 2 | 2 | 1 | 0.3 / 0.4 | 30.6 / 33.0 | 3.0 / 3.0 | 1.0 / 1.7 | - | - | - | - | 0 |
| small | idle | Valkey forkless | 35.0 / 38.1 | 0 | 0 / 1 | 0 | 11.6 | 34.1 / 37.4 | 0.0 | 1.9 / 2.1 | - | - | - | - | 0 |
| small | 20k | stock upstream | 33.6 / 36.0 | 31 | 2327 / 2406 | 2330 / 2407 | 7.1 / 7.6 | 0.0 | 33.5 / 35.9 | 29.2 / 30.0 | 0.51 | 32 / 32 | 19995 | 0 | 0 |
| small | 20k | hybrid (two channels) | 32.0 / 32.2 | 2 | 8 | 1 | 6.6 / 6.8 | 31.8 / 32.1 | 3.3 | 1.1 / 1.1 | 0.54 | 2 / 3 | 19999 / 20000 | 0 | 0 |
| small | 20k | Valkey forkless | 44.9 / 46.8 | 0 | 6 / 11 | 0 | 17.3 / 17.7 | 40.9 / 42.5 | 0.0 | 1.8 / 2.1 | 3.44 / 3.52 | 7 / 7 | 19983 / 19990 | 0 | 2 |
| small | 50k | stock upstream | 34.7 / 36.1 | 32 / 33 | 3287 / 3314 | 3288 / 3315 | 14.8 / 15.1 | 0.0 | 34.6 / 36.0 | 32.5 / 32.7 | 0.35 | 34 / 34 | 49986 | 0 | 0 |
| small | 50k | hybrid (two channels) | 30.6 / 31.0 | 2 | 7 | 1 | 12.2 / 13.6 | 30.3 / 30.8 | 3.1 | 1.6 / 1.6 | 0.34 / 0.41 | 3 / 4 | 49999 | 0 | 0 |
| small | 50k | Valkey forkless | 42.6 / 45.1 | 0 | 21 | 0 | 26.6 / 28.0 | 41.3 / 42.9 | 0.0 | 1.6 | 1.29 / 1.43 | 4 / 6 | 49998 / 49999 | 0 | 5 |

\* first cell of the dataset, right after the live populate (slower for every binary; on mixed1m the layout also puts the
big hashes last in scan order, see the run 22 correction).

### Reading the run

- **mixed1m: the hybrid saves in 22-26 s at every write rate; stock needs 40-46, forkless 45-54.** Idle 25.8-26.3 against
  39.8 (stock, from cache) and 49.7-53.7; 20k 21.9-25.2 against 44.4-46.0 and 44.9-49.6; 50k 25.2-25.5 against 43.6-45.0
  and 45.3-49.5. Run 17's hybrid was 26-29 idle and 38-41 under writes: the two channels took the under-writes cells from
  "10-15% better than stock" to "about half of stock".
- **Memory under writes: the hybrid copies the hashes only.** Extra 0.88-1.57 GB (CoW 0.84-1.52 GB plus 64-89 MB of queue)
  against stock's 2.5-3.3 GB (CoW of the whole dataset) and forkless's 3-8 MB. Idle the hybrid holds 64-75 MB (the queue,
  released at the end), stock 1-4 MB, forkless 0.
- **Latency: the hybrid's fork stall is 14-15 ms against stock's 27-31**, and its worst write is that stall (16-18 ms) where
  stock's is 30-33 ms. Forkless has no stall and 1.5-2.6 ms worst PING, but a write that lands on the hash being serialized
  waits for the whole hash: worst writes of 20.7-23.9 s, 9-16 clients blocked at the peak, 6-10 stalled seconds per save
  (the p99 of 1.4-1.6 ms hides it; stock and hybrid p99 are 0.34-0.63 ms).
- **CPU: forkless pays with the main thread.** Its main thread spends 11-19 CPU-seconds per save (serialization and
  copy-on-write in process) against the hybrid's 0.3-10.8 and stock's 0.6-17.4, which are the write load itself; the hybrid's
  scan thread adds 18-21 s and its child 21-25 s, both off the main thread, where stock's child is 40-46 s.
- **small: the hybrid saves in 30.3-33.2 s, stock 33.6-36.3, forkless 35.0-46.8.** Here the child has nothing to do (3 s of
  CPU) and the save is the scan thread's serialization, 30-33 s against stock's single child's 34-36; memory is 7-8 MB extra
  against stock's 2.3-3.3 GB at 20k/50k; the fork stall is 1.6 ms against 30-33 (a keyspace with no fork-class values has
  almost no page tables for the child to copy); worst write 2.0-4.3 ms against 32-34. Forkless is 35-47 s, with a main
  thread at 11.6-28.0 CPU-seconds and 1.3-3.5 ms p99 writes; 2-5 clients blocked at the peak even here.

## Run 32 (2026-10-01): three-way on mixed (9 KB hashes) at 4 GB, uniform and 20% hot set, plus small at 50k hot, c7i.4xlarge

Raw: `run32.csv` (HOT=1.0), `run32h.csv` (HOT=0.2), driver `~/run32.sh`, chained after run 31. Same binaries as run 31
(`up` 0d6266f2d, `hybrid` bfaa21174 with the two channels and the 100 MB bound, `valkey-forkless` 06d35aca6). mixed scale
16 (19.46M keys, 800k 50-byte strings, 200k small lists and sets, 256k hash-table hashes of 64 x 96-byte fields), rates
0 / 20k / 50k uniform and 50k on a 20% hot set, 2 reps interleaved; small scale 13.5 at 50k on a 20% hot set, 2 reps.
Run for the blog's mixed table, whose hybrid rows (run 12) predated the queue and the two channels. Values rep a / rep b.

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock upstream | 35.1* / 36.9 | 47 / 32 | 4 / 1 | 4 / 1 | 0.5 | 0 | 35.0 / 36.8 | 43.7 / 28.9 | - | - | - | - | 0 |
| mixed | idle | hybrid | 19.3 / 19.8 | 17 | 4 / 3 | 3 / 2 | 0.3 | 19.0 / 19.6 | 16.9 / 17.0 | 13.0 / 13.9 | - | - | - | - | 0 |
| mixed | idle | Valkey forkless | 39.1 / 37.1 | 0 | 1 | 0 | 11.1 / 11.7 | 36.8 / 35.0 | 0 | 1.6 / 1.8 | - | - | - | - | 0 |
| mixed | 20k | stock upstream | 38.1 / 35.0 | 34 | 2389 / 2293 | 2387 / 2292 | 9.0 / 8.3 | 0 | 37.9 / 34.8 | 31.1 / 29.9 | 0.52 | 34 / 35 | 19996 | 0 | 0 |
| mixed | 20k | hybrid | 20.4 / 19.7 | 18 / 17 | 780 / 761 | 773 / 752 | 5.4 / 5.3 | 20.2 / 19.4 | 16.9 / 18.5 | 14.3 / 15.5 | 0.55 / 0.56 | 20 / 19 | 19999 / 20000 | 0 | 0 |
| mixed | 20k | Valkey forkless | 41.9 / 45.7 | 0 | 7 | 0 | 16.6 / 17.4 | 37.8 / 41.1 | 0 | 1.8 / 1.7 | 7.66 / 7.67 | 15 | 18864 / 18821 | 15 / 17 | 7 |
| mixed | 50k | stock upstream | 38.5 / 39.1 | 36 | 3166 / 3177 | 3165 / 3174 | 16.1 / 13.1 | 0 | 38.4 / 38.9 | 32.0 / 36.2 | 0.26 / 0.59 | 37 | 49986 | 0 | 0 |
| mixed | 50k | hybrid | 20.3 / 20.2 | 18 | 1343 / 1348 | 1335 / 1333 | 9.7 / 8.8 | 19.9 / 20.0 | 18.2 / 17.7 | 17.2 / 17.3 | 0.29 / 0.56 | 21 | 49995 | 0 | 0 |
| mixed | 50k | Valkey forkless | 47.1 / 47.2 | 0 | 16 / 15 | 0 | 25.0 / 25.7 | 43.0 / 43.4 | 0 | 3.1 / 1.6 | 13.2 | 18 | 46119 / 46146 | 16 | 12 |
| mixed | 50k hot 20% | stock upstream | 38.3 / 39.5 | 35 | 1996 / 2002 | 1993 / 2000 | 14.9 / 13.1 | 0 | 38.1 / 39.4 | 32.8 / 34.6 | 0.36 / 0.62 | 37 | 49988 / 49987 | 0 | 0 |
| mixed | 50k hot 20% | hybrid | 20.3 / 19.4 | 18 | 506 | 498 / 495 | 8.5 / 8.7 | 20.0 / 19.2 | 17.1 / 19.1 | 15.5 / 14.2 | 0.44 / 0.27 | 20 | 49995 / 49996 | 0 | 0 |
| mixed | 50k hot 20% | Valkey forkless | 44.0 / 43.8 | 0 | 13 / 14 | 0 | 26.4 / 26.5 | 41.6 / 41.2 | 0 | 1.5 | 0.85 / 0.94 | 17 / 18 | 49208 / 49248 | 3 | 12 |
| small | 50k hot 20% | stock upstream | 33.6* / 36.2 | 53 / 33 | 782 / 2708 | 782 / 2708 | 9.8 / 15.2 | 0 | 33.5 / 36.0 | 52.6 / 32.7 | 0.58 / 0.31 | 56 / 34 | 49970 / 49986 | 0 | 0 |
| small | 50k hot 20% | hybrid | 31.5 / 31.1 | 1.6 | 8 | 1 | 13.8 / 12.8 | 31.3 / 30.8 | 3.2 | 3.2 / 1.5 | 0.33 / 0.39 | 3.8 / 3.5 | 49999 | 0 | 0 |
| small | 50k hot 20% | Valkey forkless | 40.7 / 39.7 | 0 | 10 / 12 | 0 | 25.4 / 25.3 | 39.0 / 39.1 | 0 | 2.5 / 3.7 | 1.10 / 1.00 | 6.0 / 4.6 | 49999 | 0 | 5 |

\* first cell of the dataset, right after the live populate (the small hot stock cell also ran with a cold page cache:
782 MB of CoW against 2708 in the cached rep).

### Reading the run

- **mixed: the hybrid saves in 19-20 s at every rate; stock 35-39, forkless 37-47.** Run 12 had the hybrid at 18.7 idle but
  23-31 s under writes (pipe, no queue); the two channels make the under-writes cells equal to idle. Copy-on-write is the
  hash tables only: 0.50-1.35 GB against stock's 2.0-3.2 GB; the fork stall 17-18 ms against 32-36; worst write 19-21 ms
  (the stall) against 34-37.
- **Forkless on 9 KB hash tables under writes**: 94% of the offered rate at 20k and 92% at 50k uniform, 15-17 stalled
  seconds per save, 7-12 clients blocked, p99 7.7-13.2 ms against 0.3-0.6 for the others; at 50k on the hot set it
  delivers 98% with a 0.85-0.94 ms p99 and 3 stalled seconds. Idle its save is 37-39 s with 11-12 CPU-seconds on the
  main thread.
- **small at 50k on the hot set**: hybrid 31.1-31.5 s with 8 MB extra, stock 36.2 s (cached rep) with 2.7 GB, forkless
  39.7-40.7 s with 25 CPU-seconds on the main thread and 5 blocked clients.

## Run 33 (2026-10-02): one core, stock upstream vs the two-channel hybrid vs Valkey forkless, mixed at 4 GB, fresh c7i.4xlarge

Raw: `run33.csv` (HOT=1.0), `run33h.csv` (HOT=0.2), driver `~/run33.sh` on the new instance (18.145.109.115). Server,
scan thread and fork child pinned to vCPU 0 (`SERVER_CPUS="0"`), load on 4-7,12-15; `up` 0d6266f2d, `hybrid` 2fa3ad6a6
(two channels, 100 MB bound; the spool removal that followed does not touch the measured path), `valkey-forkless`
06d35aca6. mixed scale 16, rates 0 / 20k / 50k uniform and 50k on a 20% hot set, 2 reps interleaved. Run 15 was the
previous one-core run (hybrid then with the plain pipe). Values rep a / rep b as ranges.

| rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| idle | Redis (fork) | 46.0-47.3 | 34-43 | 1-4 | 1-4 | 0.4-0.5 | 0.0 | 45.5-46.7 | 37.1-42.4 | - | - | - | - | 0 |
| idle | hybrid | 47.1-47.4 | 18 | 2-3 | 1 | 0.4 | 25.2 | 21.5-21.6 | 16.8-17.1 | - | - | - | - | 0 |
| idle | Valkey forkless | 50.6-54.8 | 0 | 1 | 0 | 11.6-11.8 | 38.0-42.2 | 0.0 | 4.6-5.4 | - | - | - | - | 0 |
| 20k | Redis (fork) | 52.0-55.6 | 36 | 2716-2778 | 2715-2777 | 7.8-8.6 | 0.0 | 44.3-47.0 | 33.9-35.9 | 3.09-3.12 | 37-38 | 19996 | 0 | 0 |
| 20k | hybrid | 53.2-54.2 | 19-25 | 1373-1384 | 1364-1374 | 7.7-8.0 | 24.3-24.9 | 21.3-21.4 | 16.1-26.3 | 4.89-4.96 | 20-27 | 19998-19999 | 0 | 0 |
| 20k | Valkey forkless | 64.4-65.5 | 0 | 8-9 | 0 | 18.5-18.8 | 42.8-43.4 | 0.0 | 3.8-4.3 | 11.98-12.72 | 23-25 | 17437-17624 (88%) | 34-37 | 7 |
| 50k | Redis (fork) | 68.1-69.4 | 57-61 | 3320-3321 | 3316-3317 | 21.6-21.8 | 0.0 | 46.7-47.8 | 56.7-58.4 | 3.83-3.99 | 59-63 | 49974 | 0 | 0 |
| 50k | hybrid | 60.4-60.8 | 33-34 | 1770-1771 | 1754-1755 | 16.0-16.1 | 23.6-23.9 | 21.0-21.1 | 33.3-34.5 | 6.24 | 36-37 | 49982 | 0 | 0 |
| 50k | Valkey forkless | 67.8-69.6 | 0 | 26 | 0 | 24.6-25.0 | 41.8-43.2 | 0.0 | 4.3-4.9 | 18.74-18.81 | 27-35 | 44230-44384 (89%) | 44-47 | 12 |
| 50k, 20% hot | Redis (fork) | 66.6-68.1 | 62-65 | 2065-2067 | 2061-2063 | 20.8-21.2 | 0.0 | 46.0-47.2 | 60.9-65.4 | 3.84-3.96 | 64-68 | 49971 | 0 | 0 |
| 50k, 20% hot | hybrid | 59.6-59.9 | 33-36 | 530-531 | 520 | 14.9-15.0 | 23.5-24.0 | 21.2-21.4 | 34.4-36.3 | 5.94-6.02 | 35-39 | 49980-49984 | 0 | 0 |
| 50k, 20% hot | Valkey forkless | 70.8-74.2 | 0 | 16 | 0 | 27.2-28.3 | 42.2-44.4 | 0.0 | 4.0-4.8 | 5.49-6.10 | 25-28 | 48677-48747 (97%) | 6 | 12 |

### Reading the run

- **On one core the hybrid's save-time win is gone, as in run 15, and the two channels change nothing there**: the
  scan thread (23.5-25.2 CPU-seconds) and the child (21 s) take turns on the core, so idle 47.1-47.4 s against stock's
  46.1-47.3 and forkless's 50.6-54.8; 20k 53.2-54.2 against 52.0-55.6; 50k 60.4-60.8 against 68.1-69.4, where stock's
  child copying 3.3 GB of pages takes more of the core than our scan thread does; 50k on the hot set 59.6-59.9 against
  66.6-68.1.
- **What does not depend on cores holds**: copy-on-write 1.37-1.77 GB against stock's 2.72-3.32 GB uniform and 0.53
  against 2.07 on the hot set; the fork stall 18-36 ms against 34-65; worst write 20-39 ms against 37-68.
- **The scan thread competes with the main thread for the core**: write p99 4.9-6.2 ms against stock's 3.1-4.0, PING
  p99 5.3-5.8 against 3.3-3.7. That is the one-core cost of the design.
- **Forkless does not survive one core at this size**: 87-89% of the offered rate uniform (34-47 stalled seconds per
  save, 7-12 clients blocked, p99 12-19 ms), 97% on the hot set with 6 stalled seconds; its main thread spends 18.5-28.3
  CPU-seconds per save; saves of 64-74 s.



## Run 34 (2026-10-04): three-way after the per-dict save state and the side-chain table (TASK-1.21.8/1.21.9), mixed1m, mixed and small at 4 GB, c7i.4xlarge

Raw: `run34.csv` (mixed1m), `run34m.csv` (mixed, HOT=1.0), `run34mh.csv` (mixed, 50k on a 20% hot set), `run34s.csv` (small);
driver `~/run34.sh` on a fresh instance (18.145.208.145), tables from `table.py`. `up` = upstream 0d6266f2d, `hybrid` = 0c4e68488
(TASK-1.21.8: per-dict save state stamped with the generation, no per-slot arrays, no freeze pass; TASK-1.21.9: side table as an
array of per-bucket chains of dict entries; otherwise run 31's two-channel hybrid), `valkey-forkless` = Valkey 06d35aca6
`--forkless-infrastructure-enabled yes --bgsave-default-method forkless`. Same recipe as runs 31/32: scale 16 for mixed1m and
mixed, 13.5 for small, rates 0 / 20k / 50k at HOT=1.0 plus mixed 50k at HOT=0.2, 2 reps interleaved per cell, server on vCPUs
0-3,8-11, load on 4-7,12-15. Values rep a / rep b (one value when the reps agree within 5%). The first rep of each dataset runs
right after a live populate and is slower for every binary.

**Purpose:** confirm that the three structural commits of 2026-10-03 (643bc2c21, afae47fb1, 0c4e68488), all on the write path
during a save, cost nothing measurable. **Result:** the hybrid rows match runs 31/32 cell by cell once the instance's own offset
is taken out: this instance is 5-10% slower for every binary (stock mixed1m 50k 44.1 / 50.4 s against 43.6 / 45.0 s on 2026-10-01,
Valkey 50.3 / 47.3 against 45.3 / 49.5), and the hybrid-to-stock ratio is unchanged (mixed1m 50k 0.59 against 0.57, mixed 50k 0.50
against 0.52, small 50k 0.84 against 0.87). Memory, CPU split, write latency and achieved rate are the same as before; main-thread
CPU is up 15-20% for stock and hybrid alike (the instance). Valkey forkless on mixed1m is slower than on 2026-10-01 (56.5 s idle
against 49.7 / 53.7).

**One hard-mark abort** (the only one of the run): small 50k, hybrid, rep a. 31 s into the save the server logged
`0 bytes retained plus 268450621 queued for the child, past hybrid-snapshot-max-retained-bytes (268435456): aborting the save`.
**The figure was an accounting drift, not memory (TASK-1.32, found 2026-10-04):** `snapSaveEmitBucket` counted every record it
appended to the main thread's staging buffer in `mq_bytes`, and the hand-over of the stage as a message counted the whole stage
again; the walker's forwarding subtracted once, so the counter grew by the total volume the main thread emitted ahead of the
walker (50k writes/s x 31 s x about 170 bytes per fork-instant chain is about 265 MB) while the queue itself was being forwarded
and drained at every window boundary as designed. Run 31's identical cell computed to just under the 256 MiB mark, this rep to
15 KB over it. The drift dates from 3da2cd28a0 (2026-09-22): until the fix, INFO `snap_save_queued_bytes` and
`snap_last_save_queued_peak` overreported by the emitted volume and eviction's not-counted memory included it. Fixed by counting
the stage once, at hand-over; regression test in unit/snapshot; the cell rerun as run 34b below.

### mixed1m (4.0 GB)

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | idle | stock upstream | 42.6 / 48.0 | 42 / 31 | 5 / 1 | 5 / 1 | 0.6 / 0.7 | 0.0 | 42.5 / 48.0 | 37.6 / 29.1 | - | - | - | - | 0 |
| mixed1m | idle | hybrid (0c4e68488) | 27.6 / 26.2 | 15 | 85 / 74 | 2 / 7 | 0.4 | 20.2 | 25.3 | 12.0 | - | - | - | - | 0 |
| mixed1m | idle | Valkey forkless | 56.5 | 0 | 1 | 0 | 13.1 / 12.3 | 48.2 | 0.0 | 2.4 / 2.7 | - | - | - | - | 0 |
| mixed1m | 20k | stock upstream | 49.3 / 43.2 | 31 / 39 | 2642 / 2500 | 2643 / 2498 | 11.3 / 9.6 | 0.0 | 49.1 / 43.0 | 31.5 / 36.9 | 0.7 | 32 / 40 | 19996 | 0.0 | 0 |
| mixed1m | 20k | hybrid (0c4e68488) | 25.6 / 27.4 | 18 | 968 | 950 | 6.2 / 6.8 | 19.3 / 21.8 | 25.4 / 27.2 | 17.4 / 15.9 | 0.7 | 20 | 19998 | 0.0 | 0 |
| mixed1m | 20k | Valkey forkless | 48.6 / 51.9 | 0 | 4 / 5 | 0 | 15.7 | 45.2 / 49.8 | 0.0 | 2.1 / 1.8 | 1.6 / 1.4 | 19701 / 23218 | 15707 | 11.0 / 6.0 | 9 |
| mixed1m | 50k | stock upstream | 44.1 / 50.4 | 32 / 42 | 3283 | 3280 | 17.8 / 20.2 | 0.0 / -0.0 | 43.9 / 50.2 | 28.6 / 39.3 | 0.3 / 0.3 | 34 / 44 | 49987 | 0.0 | 0 |
| mixed1m | 50k | hybrid (0c4e68488) | 27.9 | 18 / 17 | 1606 | 1570 | 12.4 | 22.6 / 21.3 | 27.7 | 13.8 | 0.4 / 0.4 | 20 / 19 | 49996 | 0.0 | 0 |
| mixed1m | 50k | Valkey forkless | 50.3 / 47.3 | 0 | 8 / 7 | 0 | 20.1 | 49.8 / 45.0 | 0.0 | 1.7 | 1.6 | 24566 / 21294 | 36926 / 39365 | 10.0 / 9.0 | 16 |

### mixed (4.0 GB, 9 KB hashes), uniform and 20% hot set

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock upstream | 39.8 | 42 / 33 | 3 / 1 | 3 / 1 | 0.6 | -0.0 / 0.0 | 39.8 | 37.5 / 29.8 | - | - | - | - | 0 |
| mixed | idle | hybrid (0c4e68488) | 20.6 | 18 | 5 / 2 | 2 / 3 | 0.3 / 0.3 | 20.3 | 19.6 | 15.0 / 13.5 | - | - | - | - | 0 |
| mixed | idle | Valkey forkless | 39.7 / 45.3 | 0 | 0 / 1 | 0 | 11.6 / 12.8 | 37.2 / 42.3 | 0.0 | 2.0 | - | - | - | - | 0 |
| mixed | 20k | stock upstream | 41.9 | 35 / 39 | 2492 | 2492 | 9.9 | 0.0 | 41.7 | 34.2 / 39.0 | 0.7 | 37 / 40 | 19996 | 0.0 | 0 |
| mixed | 20k | hybrid (0c4e68488) | 19.9 / 21.7 | 18 | 764 / 813 | 756 / 807 | 5.6 | 19.6 / 21.5 | 19.6 / 18.6 | 15.7 / 17.4 | 0.7 | 20 | 19999 | 0.0 | 0 |
| mixed | 20k | Valkey forkless | 52.0 | 0 | 8 | 0 | 19.0 | 46.1 | 0.0 | 1.9 | 8.0 / 7.6 | 15 | 18804 | 19.0 | 7 |
| mixed | 50k | stock upstream | 43.0 | 37 | 3216 | 3213 | 18.1 | 0.0 / -0.0 | 42.8 | 36.1 / 34.2 | 0.3 / 0.4 | 39 | 49986 | 0.0 | 0 |
| mixed | 50k | hybrid (0c4e68488) | 21.4 | 20 | 1380 | 1367 | 10.1 / 11.2 | 20.4 / 21.6 | 21.2 | 19.7 / 18.5 | 0.4 / 0.3 | 22 | 49994 | 0.0 | 0 |
| mixed | 50k | Valkey forkless | 49.7 | 0 | 16 / 17 | 0 | 26.3 | 45.9 | 0.0 | 1.5 / 3.6 | 13.8 | 18 | 46084 | 17.0 / 18.0 | 12 |
| mixed | 50k hot 0.2 | stock upstream | 42.9 | 46 / 40 | 2018 | 2015 | 17.5 | 0.0 | 42.7 | 43.2 / 37.6 | 0.4 | 47 / 42 | 49982 | 0.0 | 0 |
| mixed | 50k hot 0.2 | hybrid (0c4e68488) | 19.7 / 21.4 | 18 | 505 | 496 | 8.9 / 9.8 | 19.0 / 21.1 | 19.6 / 21.1 | 19.5 | 0.3 / 0.4 | 20 / 21 | 49995 | 0.0 | 0 |
| mixed | 50k hot 0.2 | Valkey forkless | 47.0 / 49.8 | 0 | 14 / 15 | 0 | 28.2 / 30.3 | 44.2 / 46.9 | 0.0 | 1.4 / 1.4 | 0.9 | 18 | 49114 | 3.0 / 4.0 | 12 |

### small (4.1 GB)

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | idle | stock upstream | 35.0 | 46 / 32 | 3 / 1 | 3 / 1 | 0.5 / 0.5 | 0.0 | 34.9 | 42.4 / 31.4 | - | - | - | - | 0 |
| small | idle | hybrid (0c4e68488) | 32.6 / 35.5 | 2 | 2 | 1 | 0.4 / 0.5 | 32.4 / 35.4 | 3.2 | 1.1 / 1.6 | - | - | - | - | 0 |
| small | idle | Valkey forkless | 38.2 | 0 | 1 / 0 | 0 | 12.0 | 37.4 | 0.0 | 1.9 | - | - | - | - | 0 |
| small | 20k | stock upstream | 39.2 | 32 | 2504 | 2505 | 8.5 | 0.0 | 39.1 | 32.9 | 0.7 | 33 | 19994 | 0.0 | 0 |
| small | 20k | hybrid (0c4e68488) | 34.6 | 2 | 8 | 1 | 7.7 | 34.4 | 3.5 | 11.7 / 2.9 | 0.7 | 2 / 3 | 20000 | 0.0 | 0 |
| small | 20k | Valkey forkless | 50.1 | 0 | 10 | 0 | 18.9 | 45.2 | 0.0 | 1.9 / 1.6 | 3.5 | 7 | 19982 | 0.0 | 2 |
| small | 50k | stock upstream | 38.5 | 38 / 35 | 3359 | 3359 | 16.1 | 0.0 | 38.2 | 36.9 / 32.6 | 0.3 / 0.4 | 40 / 37 | 49985 | 0.0 | 0 |
| small | 50k | hybrid (0c4e68488) (err,ok) | 31.1 / 33.6 | 2 | 8 | 1 | 14.2 / 15.3 | 31.2 / 33.4 | 3.0 / 3.2 | 3.5 / 0.8 | 0.3 | 6 / 4 | 49999 | 0.0 | 0 |
| small | 50k | Valkey forkless | 44.3 | 0 | 21 | 0 | 29.6 | 43.9 | 0.0 | 3.8 / 2.9 | 1.2 / 1.1 | 5 / 5 | 49999 | 0.0 | 5 |


## Run 34b (2026-10-04): the small 50k hybrid cell again with the queue byte-count fix (TASK-1.32), same instance

Raw: `run34b.csv`, driver `~/run34b.sh`: `~/redis-hyb` rebuilt with the `mq_bytes` fix (the stage counted once, at hand-over),
small scale 13.5 from the cached dataset, 50k writes/s at HOT=1.0, 3 reps, hybrid only. All three saves `ok`, no hard-mark abort;
save time and memory as in run 34 and run 31 (30.6 / 31.0 s there), write p99 0.3 ms, nothing blocked.

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | 50k | hybrid (0c4e68488 + mq_bytes fix) | 31.9 / 33.8 / 32.8 | 2 | 8 | 1 | 14.4 / 15.2 / 14.6 | 31.7 / 33.5 / 32.6 | 3.2 | 1.1 / 1.7 / 1.0 | 0.3 / 0.3 / 0.3 | 5 / 4 / 3 | 49999 | 0.0 | 0 |


## Run 35 (2026-10-04): A/B on one host, run 31's hybrid binary against the current one, mixed1m 20k and 50k

Raw: `run35.csv`, driver `~/run35.sh` on the run 34 instance (18.145.208.145). `hybrid-before` = bfaa21174, the binary of runs
31/32, built from `git archive` on this host; `hybrid` = d2a464f34 (TASK-1.21.8, 1.21.9 and the TASK-1.32 counter fix). mixed1m
scale 16 from a fresh populate, 20k and 50k writes/s at HOT=1.0, 3 reps interleaved per cell. **Question:** run 34's hybrid rows
were 10-13% slower than run 31's under writes while idle rows were 3% slower and stock and Valkey 2-9% slower everywhere; host or
code? **Answer: host.** On this host the run 31 binary is as slow as run 34 measured (25.6 / 25.8 / 24.0 s at 20k, 27.2 s three
times at 50k against run 31's 21.9 / 25.2 and 25.1 / 25.5 on 2026-10-01), and the current binary is equal within the spread at
20k and 1.1 s faster at 50k. Every save of both binaries wrote the same 2,896,000,433 bytes (the child's work does not depend on
the write rate; it only runs slower when the main thread's copy-on-write and emit-ahead traffic compete with it for memory
bandwidth, which this host has less of to spare: no steal, no throttling, THP madvise, 4-6 GB/s to tmpfs, a 16-vCPU slice of a
shared machine). Nothing in TASK-1.21.8, 1.21.9 or 1.32 costs save time; run 34's cross-day comparisons should be read with the
host offset, as the run 34 notes already do.

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 20k | hybrid bfaa21174 (run 31 binary) | 25.6 / 25.8 / 24.0 | 20 / 18 / 21 | 939 | 913 | 6.0 / 6.5 / 5.8 | 21.1 | 25.2 / 25.5 / 23.8 | 17.8 | 0.7 | 21 / 20 / 23 | 19998 | 0.0 | 0 |
| mixed1m | 20k | hybrid d2a464f34 (current) | 23.5 / 27.4 / 26.1 | 15 / 15 / 16 | 916 / 992 / 975 | 871 / 972 / 938 | 6.2 / 6.9 / 6.8 | 21.1 / 21.7 / 22.5 | 23.3 / 27.1 / 25.8 | 11.5 / 2.1 / 15.6 | 0.7 | 16 / 16 / 18 | 19999 | 0.0 | 0 |
| mixed1m | 50k | hybrid bfaa21174 (run 31 binary) | 27.2 | 17 / 19 / 16 | 1595 | 1554 | 12.1 | 21.5 / 21.5 / 19.6 | 27.0 | 14.3 / 17.5 / 14.6 | 0.4 / 0.3 / 0.3 | 19 / 21 / 19 | 49997 | 0.0 | 0 |
| mixed1m | 50k | hybrid d2a464f34 (current) | 26.1 | 16 / 16 / 17 | 1581 | 1535 | 11.6 | 21.7 | 25.9 | 13.1 / 12.4 / 16.9 | 0.3 / 0.4 / 0.4 | 19 | 49997 | 0.0 | 0 |


## Run 36 (2026-10-04): where the serializer's time goes, rdbcompression yes against no, idle saves, same instance

Raw: `run36.csv` (mixed1m), `run36s.csv` (small), driver `~/run36.sh` on the run 34 instance; `hybrid` = d2a464f34, `up` =
0d6266f2d, each with the default `rdbcompression yes` and with `--rdbcompression no` (run.sh configs `hybrid-nocomp`, `up-nocomp`),
idle saves, 2 reps interleaved. **Question:** the hybrid's save time is the longer of two single-threaded serializers (the child on
mixed1m: 24 hashes of 1M fields in 25-28 s; the thread on small: 18.9M keys in 31-35 s; both on mixed), about 1M keys or fields
per second per core. What is that second spent on? **Answer: LZF.** Every value here is 50-100 random bytes, so every save wrote
the same 2,896,000,433 bytes with compression on and off: each LZF attempt failed and the writer kept the raw bytes, and the
attempts were about two thirds of the serializer's CPU on both sides. Without compression the thread does 1.8M small keys per
second and the child the 24 big hashes in 8.6 s.

| dataset | config | save s, rdbcompression yes | save s, rdbcompression no | ratio |
|---|---|---|---|---|
| mixed1m | hybrid | 26.9 / 28.4 | 9.6 | 2.9x |
| mixed1m | stock upstream | 42.0 / 48.4 | 19.3 | 2.3x |
| small | hybrid | 32.1 / 34.7 | 10.3 | 3.2x |
| small | stock upstream | 35.3 / 38.1 | 14.8 / 13.9 | 2.4x |

Consequences. (1) The hybrid's edge grows without compression (mixed1m 0.50 of stock against 0.64 with it): the child's share, the
big hashes, was the most compression-heavy part, and the hybrid already splits the compression two ways while stock cannot.
(2) On data that compresses the attempts are not wasted but cost the same, so the lever on save time is more serializers (a second
scan thread, or a second child for the big values), not cheaper per-key code: the pipeline is CPU-bound on compression and would
scale almost linearly. (3) Independent of the hybrid, `rdbSaveLzfStringObject` tries LZF on every value of 20 bytes or more and
keeps the raw bytes when it does not shrink; an adaptive skip (give up after a run of failures per object, or sample a few values
first) would save most of this on incompressible data for stock and hybrid alike. (4) The benchmark datasets being incompressible
is also why the stock CoW and the hybrid's retained figures are as large as they are per key: nothing shrinks in the file.

### mixed1m

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | idle | hybrid | 26.9 / 28.4 | 15 | 80 / 92 | 7 / 2 | 0.4 / 0.4 | 20.9 / 19.5 | 25.7 | 11.2 / 12.8 | - | - | - | - | 0 |
| mixed1m | idle | hybrid, rdbcompression no | 9.6 | 23 / 20 | 44 | 16 / 20 | 0.2 / 0.2 | 9.1 | 8.6 | 22.0 / 17.4 | - | - | - | - | 0 |
| mixed1m | idle | stock upstream | 42.0 / 48.4 | 30 | 1 | 1 | 0.6 / 0.7 | -0.0 / 0.0 | 41.8 / 48.3 | 29.1 / 30.8 | - | - | - | - | 0 |
| mixed1m | idle | stock upstream, rdbcompression no | 19.3 | 38 | 0 | 0 | 0.3 | 0.0 | 19.2 | 38.3 / 35.9 | - | - | - | - | 0 |

### small

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | idle | hybrid | 32.1 / 34.7 | 2 / 2 | 5 / 2 | 5 / 1 | 0.5 | 31.9 / 34.5 | 3.2 | 3.0 / 1.3 | - | - | - | - | 0 |
| small | idle | hybrid, rdbcompression no | 10.3 | 2 | 1 | 1 | 0.2 / 0.1 | 10.1 | 2.7 | 1.1 / 1.1 | - | - | - | - | 0 |
| small | idle | stock upstream | 35.3 / 38.1 | 31 | 1 | 1 | 0.5 / 0.6 | -0.0 / 0.0 | 35.2 / 38.0 | 28.5 | - | - | - | - | 0 |
| small | idle | stock upstream, rdbcompression no | 14.8 / 13.9 | 31 | 0 | 0 | 0.2 / 0.2 | 0.0 | 14.7 / 13.8 | 27.5 | - | - | - | - | 0 |

## Run 37 (2026-10-06): fragmentation when small values turn big, two arenas vs one, laptop

Question (user): does the DONTFORK arena add fragmentation when values cross the 4 KB cap and move to the default arena,
and does active defrag recover it? Script `frag.py <binary> <port> <label> [server args]` (`CONVERT=set|append`): 300k
keys of 3 KB strings (all under the cap), then 30% of the keys converted in pairs (one replaced by a 6 KB value, so it
crosses the cap and moves to the default arena; the other deleted) so the data bytes stay equal, then `activedefrag yes`
(ignore-bytes 1, threshold-lower 1, cycle 25-75) until the frag counters stop moving. INFO memory 12 s after each step,
plus after MEMORY PURGE. Laptop, hybrid = 44a1bb220 (`--hybrid-snapshot yes`, DEBUG_ASSERTIONS build: memory layout
identical), stock = upstream 0d6266f2d.

**Conversion by SET (exact-size allocation in both binaries), the fair comparison:**

| step | hybrid used_memory | hybrid RSS | hybrid frag bytes (of which nofork) | stock used_memory | stock RSS | stock frag bytes |
|---|---|---|---|---|---|---|
| A populated | 894 MB | 914 MB | 0.7 (0.5) | 894 MB | 915 MB | 0.7 |
| B 45k pairs converted | 892 MB | 1177 MB (+29%) | 258.8 (258.5) | 892 MB | 1173 MB (+28%) | 258.7 |
| C after defrag (25 s both) | 893 MB | 922 MB (+0.9%) | 6.8 (6.5) | 893 MB | 921 MB (+0.7%) | 6.4 |

- **Identical with one arena or two.** 258 MB of holes in both: 90k freed 3 KB slots (45k deleted, 45k moved out of the
  small class), none of whose slabs empties under a random 30% removal. In the hybrid every hole is in the nofork arena
  (`allocator_frag_bytes_nofork` 258.5 of 258.8).
- **Defrag recovers both equally**: same 25 s, same hit/miss counts (163k hits, 1.55 M misses, 116k key hits), frag
  down to 6-7 MB in both, RSS back to within 1% of the start. The nofork arena shrank from 886 to 635 MB active.
- The 30% RSS growth is the conversion itself (the converted bytes become holes until defrag or new small allocations
  reuse them), not a two-arena effect.

**Conversion by APPEND (the first variant)** gave the same frag bytes (258.8 vs 258.7) and the same defrag outcome, but
stock's used_memory rose by 262 MB and stayed there (RSS +38% before defrag, +11% after): APPEND on a 3 KB sds grows it
greedily to a 12 KB allocation, while the hybrid's cap crossing re-allocates the value at its exact size in the default
arena. That is an sds effect of the test's choice of command, so the SET variant is the one to compare.

- `allocator_resident_nofork` reads 0 in INFO: not populated; worth fixing before the field is relied on.

## Run 38 (2026-10-07): diskless full sync with the primary on one core, upstream vs hybrid vs Valkey fork, mixed and mixed1m at 4 GB, fresh c7i.4xlarge

Raw: `run38.csv`, driver `run38.sh` (fresh instance at 54.183.184.38). Run 18's recipe with the primary confined to one
vCPU: server, scan thread and fork child on vCPU 0 (`SERVER_CPUS="0"`, sibling vCPU 8 idle), the fresh replica and the
load on 4-7,12-15, `SYNC=1`, `--repl-diskless-load on-empty-db` on the replica, rdb channel on (stock's default; the
hybrid child on the same connection). `up` = 0d6266f2d, `hybrid` = 44a1bb220 (TASK-1.37 reference counts; the save path
is run 34's two-channel shape), `valkey-fork` = 06d35aca6 with its default single-channel fork-based diskless sync.
mixed and mixed1m at scale 16, 2 reps interleaved; `small` skipped (nothing forkable there, run 33 covers scan thread
versus main thread on one core). Values rep a / rep b where they differ by more than 5%. Every sync ended with the
replica's dbsize equal to the primary's; no hard-mark aborts.

| dataset | rate | config | sync s | fork ms | extra MB | parent +MB | CoW MB | primary COB MB | replica buf MB | main cpu s | scan cpu s | child cpu s | ops | wp99 ms | wmax ms | full syncs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock upstream | 12.8 | 38 / 32 | 2 / 0 | 0 | 2 / 0 | 0 | 1 | 0.2 / 0.1 | 0.0 / 0.0 | 11.2 | - | - | - | 1 |
| mixed | idle | hybrid | 13.5 | 16 | 12 / 14 | 10 / 12 | 2 | 0 | 1 | 0.1 / 0.1 | 9.5 | 3.6 | - | - | - | 1 |
| mixed | idle | Valkey fork | 35.7 | 37 / 29 | 1 | 0 | 1 | 0 | 0 | 1.9 | 0.0 / 0.0 | 33.7 | - | - | - | 1 |
| mixed | 20k | stock upstream | 16.1 | 35 | 1436 | 2 | 1434 | 0 | 36 | 3.0 / 3.2 | 0.0 | 13.0 / 12.2 | 19998 | 1.70 / 1.83 | 35.9 | 1 |
| mixed | 20k | hybrid | 15.1 | 17 | 626 | 9 / 12 | 618 | 0 | 34 | 2.4 | 9.3 | 3.5 | 20000 | 2.48 | 17.5 | 1 |
| mixed | 20k | Valkey fork | 41.1 | 30 | 2566 | 94 | 2474 | 80 | 0 | 8.2 | 0.0 / 0.0 | 33.1 | 19998 | 0.93 | 31.1 | 1 |
| mixed | 50k | stock upstream | 18.1 / 19.7 | 35 / 38 | 2620 | 2 / 3 | 2618 | 0 | 101 / 110 | 6.8 / 7.3 | 0.0 / 0.0 | 11.7 / 12.6 | 49992 | 2.38 | 36.5 / 39.3 | 1 |
| mixed | 50k | hybrid | 19.4 | 19 | 1316 | 16 / 14 | 1306 | 0 | 108 | 6.4 | 9.8 | 3.6 | 49994 | 3.13 | 21.3 | 1 |
| mixed | 50k | Valkey fork | 139.2 | 95 | 3870 | 264 | 2829 | 245 | 0 | 42.7 | 0.0 | 39.0 / 36.9 | 49925 | 1.67 | 98.5 | 3 |
| mixed1m | idle | stock upstream | 18.9 / 17.9 | 43 / 30 | 2 / 0 | 0 | 2 / 0 | 0 | 1 | 0.2 / 0.2 | 0.0 / -0.0 | 15.2 | - | - | - | 1 |
| mixed1m | idle | hybrid | 18.2 | 15 | 50 | 35 / 45 | 15 / 6 | 0 | 1 | 0.2 | 9.1 | 6.4 | - | - | - | 1 |
| mixed1m | idle | Valkey fork | 40.8 / 44.1 | 43 / 29 | 1 | 0 | 1 | 0 | 0 | 2.3 | 0.0 | 38.6 / 41.9 | - | - | - | 1 |
| mixed1m | 20k | stock upstream | 19.4 | 31 | 1560 | 2 / 1 | 1560 | 0 | 37 | 3.6 | 0.0 | 15.0 | 19998 | 1.75 | 31.9 | 1 |
| mixed1m | 20k | hybrid | 20.7 | 16 | 810 | 60 / 46 | 799 | 0 | 40 | 3.5 | 9.4 / 10.0 | 6.7 | 19999 | 2.29 / 2.60 | 16.9 | 1 |
| mixed1m | 20k | Valkey fork | 54.1 | 31 | 2875 | 105 | 2772 | 91 | 0 | 10.5 | 0.0 | 43.8 | 19998 | 1.10 | 32.5 | 1 |

### Reading the run

- **Sync time stays the replica's load time, even with the primary on one core.** mixed 12.8 s stock against 13.5 s
  hybrid idle, 16.1 against 15.1 at 20k, 18.1-19.7 against 19.4 at 50k; mixed1m 17.9-18.9 against 18.2 idle and 19.4
  against 20.7 at 20k. The core is saturated in both cases (stock: child 11-15 CPU-s plus the write load; hybrid: scan
  thread 9.1-10.0 plus child 3.5-6.7 plus the write load) and the syncs come out within a second or two of each other,
  with run 18's 8-core times 2-3 s shorter. Run 33's one-core BGSAVE result holds for syncs: the hybrid's parallelism is
  gone, its memory and stall gains are not.
- **Primary memory during the sync is half of stock's.** 0.63 GB against 1.44 GB (mixed 20k), 1.32 against 2.62 (mixed
  50k), 0.81 against 1.56 (mixed1m 20k): copy-on-write on the fork-class values only, with a 9-60 MB queue on top. Fork
  stall 15-19 ms against 31-43, worst write 17-21 ms against 32-39.
- **The scan thread's one-core cost lands on write p99**: 2.5 against 1.7-1.8 ms (mixed 20k), 3.1 against 2.4 (50k),
  2.3-2.6 against 1.75 (mixed1m 20k); PING p99 3.8-5.5 against 3.3-3.6 ms. Same shape and size as run 33 (+1-2 ms).
  The offered rate is delivered in every cell.
- **The replica-side buffer grows with the longer sync**: 34-40 MB at 20k, 101-110 MB at 50k, against 23-33 MB in run
  18. Still a few percent of the dataset; TASK-1.29's case remains long syncs at high write rates.
- **Valkey's single-channel fork sync fails the 50k cell on one core.** Its main thread relays the child's RDB to the
  socket and holds the replication stream in the replica's output buffer; on one core the relay and the 50k writes share
  the core with the child, the sync stretches, the buffer reaches 245 MB (the default 256 MB hard limit, sampled every
  second), the replica is dropped and resyncs: 3 full syncs per cell, 138-140 s to a replica up, 42.7 CPU-s on the main
  thread, 3.9 GB extra memory, a 95 ms fork stall and a 98 ms worst write. The classic "output buffer limit reached
  during sync" failure the rdb channel moves to the replica. At 20k it holds: 41-54 s syncs, 80-91 MB in the output
  buffer, 2.6-2.9 GB of copy-on-write.
- Caveat as in runs 15 and 33: one P-core with its SMT sibling idle is a generous "one CPU"; a one-vCPU cgroup on a
  busy host is tighter.


## Run 39 (2026-10-12): atomic slot migration on the source node, stock child vs hybrid save, small and mixed at 4 GB, fresh c7i.4xlarge

Raw: `run39s5.csv`, `run39s25.csv` (small), `run39m5.csv`, `run39m25.csv` (mixed); driver `run39.sh` (fresh instance at
54.176.250.28, same build 24393071a for both configurations). TASK-1.49 made the slot snapshot of an atomic slot
migration a hybrid save over the migrating slots; this run measures what the SOURCE node pays per migration. bench.py's
new `--asm-bin` mode (`ASM=1` in run.sh): the server under test runs as a one-node cluster owning all 16384 slots, a
second node from the same binary and flags runs on the load CPUs, and a cell is `CLUSTER MIGRATION IMPORT 0 n-1` issued
on the destination, timed until the task reports `completed`, then the slice is migrated back unmeasured so every cell
starts from the same source. bench.py's keys carry no hashtags, so a slice of 5% of the slots (819) holds 5% of the keys
(945k on small, 973k on mixed) and 25% (4096 slots) a quarter (4.7M). `hybrid-off` is our tree with `hybrid-snapshot no`,
i.e. the unchanged stock slot-snapshot child (upstream 0d6266f2d has no slot migration to compare against); `hybrid` is
the same binary with it on. Server on vCPUs 0-3,8-11, destination and load on 4-7,12-15, uniform writes over all keys
(HOT 1.0), 2 reps interleaved per cell. Valkey was left out: its slot migration (`cluster_migrateslots.c`) forks a child
whatever the forkless settings say, so it would only have repeated the stock profile.

Columns: `migration s` = IMPORT to completed; `snapshot s` = until the source's child/save ended (here the whole migration
but the hand-off); `fork ms` = latest_fork_usec; `CoW MB` = the child's copy-on-write (rdb_last_cow_size, reported by
both children); `child dirty MB` = the sampler's view of the same; `parent +MB` = the source's RSS growth (the hybrid's
output queue and tables); `retained MB` = snap_last_save_retained_peak, which includes the queued records; `pause ms` =
the hand-off's write pause (`write_pause_ms` of the migrate task); `redirects` = MOVED replies the uniform load got for
keys of the moved slice between the hand-off and the migrate-back (counted, not errors). Every cell completed, every
migrate-back restored the source's key count, no hard-mark aborts.

### Small (4.1 GB, 18.9M keys, all in the arena): 5% of the slots, a 0.8 s migration

| dataset | rate | config | migration s | snapshot s | fork ms | extra MB | parent +MB | child dirty MB | CoW MB | retained MB | main cpu s | scan cpu s | child cpu s | ping max ms | ops | wp99 ms | wmax ms | pause ms | redirects |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | idle | stock (hybrid off) | 0.8 | 0.8 | 44 / 32 | 3 / 1 | 0 | 3 / 1 | 5 / 1 | 0.0 | 0.1 | 0.4 / 0.1 | 0.7 / 0.3 | 40.9 / 32.1 | - | - | - | 0 | - |
| small | idle | hybrid | 0.8 | 0.8 | 2 | 91 | 90 | 1 | 1 | 100.1 | 0.0 | 0.5 | 0.1 | 1.7 / 2.7 | - | - | - | 0 / 1 | - |
| small | 20k | stock (hybrid off) | 0.8 | 0.8 | 33 | 107 | 0 | 107 | 112 | 0.0 | 0.4 | 0.2 / 0.2 | 0.4 | 30.9 / 29.0 | 19972 | 0.67 | 33.4 | 0 | 1696 |
| small | 20k | hybrid | 0.9 / 0.8 | 0.9 / 0.8 | 2 | 91 | 90 | 1 | 1 | 100.0 | 0.3 / 0.3 | 0.5 | 0.1 | 0.7 | 19998 | 0.62 / 0.68 | 3.6 | 0 | 1792 / 1686 |
| small | 50k | stock (hybrid off) | 0.8 / 0.8 | 0.8 / 0.8 | 35 | 255 / 293 | 0 | 255 / 293 | 276 | 0.0 | 0.8 | 0.2 / 0.2 | 0.3 / 0.3 | 32.8 | 49920 | 0.53 / 0.77 | 37.0 | 1 / 0 | 4640 |
| small | 50k | hybrid | 0.8 | 0.8 | 2 | 90 | 90 | 1 | 1 | 99.9 | 0.7 | 0.6 / 0.6 | 0.1 | 2.3 / 1.1 | 49993 | 0.54 | 4.4 | 0 / 1 | 4580 |

### Small: 25% of the slots, a 3.5-4 s migration

| dataset | rate | config | migration s | snapshot s | fork ms | extra MB | parent +MB | child dirty MB | CoW MB | retained MB | main cpu s | scan cpu s | child cpu s | ping max ms | ops | wp99 ms | wmax ms | pause ms | redirects |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | idle | stock (hybrid off) | 3.5 | 3.5 | 38 | 11 / 1 | 0 | 11 / 1 | 3 / 2 | 0.0 | 0.1 | 0.8 | 1.4 / 1.4 | 36.0 / 39.0 | - | - | - | 0 | - |
| small | idle | hybrid | 3.7 | 3.7 | 2 | 97 | 96 | 1 | 1 | 100.1 | 0.1 | 2.3 | 0.4 | 1.2 / 1.5 | - | - | - | 1 / 0 | - |
| small | 20k | stock (hybrid off) | 3.6 / 3.9 | 3.6 / 3.9 | 40 | 481 / 536 | 0 | 481 / 536 | 487 / 525 | 0.0 | 1.0 / 1.2 | 0.8 | 1.5 | 36.8 | 19972 | 0.65 | 41.1 | 8 / 6 | 24863 |
| small | 20k | hybrid | 4.0 | 4.0 | 2 | 100 | 98 | 1 / 2 | 1 / 2 | 100.1 | 0.9 | 2.4 | 0.4 | 2.4 / 3.0 | 19998 | 0.67 | 9.3 / 8.7 | 7 | 26184 |
| small | 50k | stock (hybrid off) | 3.8 | 3.8 | 40 | 1055 | 0 | 1055 | 1056 | 0.0 | 2.4 / 2.3 | 0.8 | 1.5 | 39.7 | 49934 | 0.55 | 42.6 | 7 / 5 | 70137 |
| small | 50k | hybrid | 4.0 | 4.0 | 2 | 102 | 100 | 2 | 2 | 100.1 | 2.1 | 2.4 | 0.5 / 0.5 | 1.5 / 3.3 | 49996 | 0.58 | 12.6 / 9.9 | 8 / 6 | 72205 |

### Mixed (4.0 GB, 19.5M keys, 55% of bytes in 9 KB hashtable hashes above the cap): 5% of the slots, a 1 s migration

| dataset | rate | config | migration s | snapshot s | fork ms | extra MB | parent +MB | child dirty MB | CoW MB | retained MB | main cpu s | scan cpu s | child cpu s | ping max ms | ops | wp99 ms | wmax ms | pause ms | redirects |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock (hybrid off) | 0.9 | 0.9 | 51 / 34 | 4 / 1 | 1 / 0 | 4 / 1 | 3 / 1 | 0.0 | 0.1 / 0.1 | 0.5 / 0.2 | 0.7 / 0.4 | 49.6 / 31.4 | - | - | - | 1 / 0 | - |
| mixed | idle | hybrid | 1.1 / 1.0 | 1.1 / 1.0 | 21 | 28 | 26 | 1 | 1 | 100.1 | 0.1 | 0.5 | 0.2 / 0.2 | 17.4 / 19.8 | - | - | - | 1 | - |
| mixed | 20k | stock (hybrid off) | 1.0 / 1.1 | 1.0 / 1.1 | 37 | 135 / 150 | 0 | 135 / 150 | 141 / 157 | 0.0 | 0.5 / 0.5 | 0.2 | 0.5 | 36.6 / 34.6 | 19973 | 0.77 | 37.5 | 1 | 1878 / 1977 |
| mixed | 20k | hybrid | 1.3 / 1.0 | 1.3 / 1.0 | 21 | 101 / 89 | 28 | 78 / 69 | 79 / 69 | 100.0 | 0.5 / 0.5 | 0.6 / 0.5 | 0.2 / 0.2 | 19.3 / 17.6 | 19992 | 0.93 | 23.2 | 0 | 1948 |
| mixed | 50k | stock (hybrid off) | 1.0 | 1.0 | 38 | 310 | 0 | 310 | 323 | 0.0 | 0.9 | 0.2 / 0.2 | 0.5 | 35.5 | 49917 | 0.84 | 40.2 | 0 | 5351 |
| mixed | 50k | hybrid | 1.2 | 1.2 | 22 | 174 | 28 | 154 | 157 | 100.0 | 0.9 | 0.6 | 0.3 / 0.2 | 18.5 / 20.5 | 49972 | 0.95 / 1.05 | 24.5 | 0 / 1 | 5296 |

### Mixed: 25% of the slots, a 5 s migration

| dataset | rate | config | migration s | snapshot s | fork ms | extra MB | parent +MB | child dirty MB | CoW MB | retained MB | main cpu s | scan cpu s | child cpu s | ping max ms | ops | wp99 ms | wmax ms | pause ms | redirects |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock (hybrid off) | 4.5 | 4.5 | 41 | 1 / 9 | 0 | 1 / 9 | 1 | 0.0 | 0.1 | 0.8 | 2.1 | 40.1 | - | - | - | 1 | - |
| mixed | idle | hybrid | 4.8 | 4.8 | 23 | 54 | 52 | 1 / 2 | 1 / 2 | 100.1 | 0.2 | 2.5 | 1.1 | 21.5 | - | - | - | 1 / 0 | - |
| mixed | 20k | stock (hybrid off) | 5.0 | 5.0 | 43 | 608 | 1 / 0 | 608 | 606 | 0.0 | 1.4 | 0.8 | 2.1 | 40.1 | 19978 | 0.80 | 44.5 | 9 | 30642 |
| mixed | 20k | hybrid | 5.0 | 5.0 | 23 / 24 | 284 | 50 | 253 | 253 | 100.1 | 1.3 / 1.4 | 2.6 | 1.2 | 22.2 / 26.0 | 19994 | 1.02 | 25.7 | 10 / 9 | 31575 |
| mixed | 50k | stock (hybrid off) | 5.2 | 5.1 | 45 | 1238 | 1 | 1238 | 1239 | 0.0 | 3.1 | 0.8 | 2.2 / 2.1 | 44.8 | 49938 | 0.87 | 47.1 | 7 | 87005 |
| mixed | 50k | hybrid | 5.4 | 5.3 | 23 | 597 | 57 | 559 | 560 | 100.1 | 3.1 | 2.7 | 1.2 / 1.1 | 21.5 / 20.3 | 49980 | 1.12 / 1.06 | 26.5 | 10 / 7 | 89406 |

**Findings.**

- **The migration's fork stall is the hybrid BGSAVE's.** Small: 32-44 ms stock against 2 ms hybrid, at both slices
  (the arena holds every key, the child maps nothing of the data). Mixed: 34-51 ms against 21-24 ms, the fork-class
  hashes' page tables. The source's `ping max` during a migration IS the fork stall in every stock cell (29-50 ms) and
  drops to 1-3 ms (small) or 17-26 ms (mixed) with the hybrid.
- **Copy-on-write goes from every written page to the fork-class values written during the migration.** Small: 107-293 MB
  (5% slice) and 481-1055 MB (25% slice) stock against 1-2 MB hybrid, at any rate and slice. Mixed: 141-323 MB and
  606-1239 MB stock against 69-157 MB and 253-560 MB hybrid, i.e. 45-55% of stock: the uniform load writes the 9 KB
  hashes, which stay forkable, as often as the small values, which do not.
- **The control holds: the stock child's copy-on-write scales with the migration's duration and the write rate, not with
  the slice.** A 5x longer migration (25% against 5%) costs 4-5x the CoW on both datasets, because the child maps the
  whole heap whatever it serializes; the hybrid's cost is flat on small and tracks the fork-class writes on mixed. That is
  the "hybrid BGSAVE cost profile, not slot-proportional" expectation of the design note, measured.
- **Worst write latency during a migration** falls from 33-47 ms (stock, the fork stall) to 4-13 ms on small and
  23-27 ms on mixed; p99 is unchanged (0.5-1.1 ms). The hand-off's write pause is 0-10 ms in both configurations.
- **The hybrid's own memory is its output queue.** On small the scan thread serializes RESTORE records faster than the
  destination applies them, so the queue fills to its `hybrid-snapshot-max-queued-bytes` cap (100 MB default) and the
  thread waits on it: `parent +MB` 90-100 and `retained MB` 100 in every small cell, idle included. On mixed the queue
  peaks at 26-57 MB. Stock has no such cost at idle (1-11 MB) but pays the copy-on-write above under writes; the knob
  bounds the hybrid's side. The queue also makes the hybrid migration 3-10% longer (small 4.0 s against 3.6-3.9 s at
  25%): the migration is destination-bound either way, and the scan thread's 2.3-2.7 CPU-s replace the child's 1.4-2.2.
- The 5% cells are short (0.8-1.2 s), so their copy-on-write figures are small in absolute terms; the 25% cells are the
  representative ones for a real rebalance, where a slice of this size at 50k writes/s costs the stock source a gigabyte
  of copy-on-write per migration.


## Run 40 (2026-10-16): bucket-granular overlay vs the per-key side table vs stock upstream, mixed1m, mixed and small at 4 GB, fresh c7i.4xlarge

Raw: `run40-mixed1m.csv`, `run40-mixed.csv`, `run40-mixed-hot.csv`, `run40-small.csv`; driver `run40.sh` (fresh instance at
52.53.25.74). Three builds of the same tree: `up` = upstream 0d6266f2d, `hybrid` = the committed side-table design
(ba5f0052d, "before"), `hybrid2` = the bucket overlay of TASK-1.50 (working tree of branch proto-bucket-cow, "after"): a
write to a bucket the scan thread may be reading duplicates the bucket's chain and the dict's slot is never written inside
the window. Same recipe as Run 34 (server on vCPUs 0-3,8-11, load on 4-7,12-15, 4 GB datasets, tmpfs 24 GB, 2 reps per
cell, rates idle / 20k / 50k, mixed also at 50k with a 20% hot set).

### mixed1m

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | idle | stock upstream (0d6266f2d) | 48.2 | 42 | 3 | 3 | 0.7 | -0.0 | 48.0 | 39.1 | - | - | - | - | 0 |
| mixed1m | idle | hybrid before (side table) | 28.1 | 14 | 85 | 4 | 0.4 | 19.9 | 25.6 | 12.8 | - | - | - | - | 0 |
| mixed1m | idle | hybrid after (bucket overlay) | 26.3 | 17 | 76 | 7 | 0.4 | 19.8 | 25.4 | 14.1 | - | - | - | - | 0 |
| mixed1m | 20k | stock upstream (0d6266f2d) | 46.6 / 42.5 | 30 | 2533 | 2534 | 10.8 / 9.8 | 0.0 | 46.5 / 42.4 | 26.8 / 31.0 | 0.7 | 32 | 19996 | 0.0 | 0 |
| mixed1m | 20k | hybrid before (side table) | 25.3 / 23.0 | 15 / 18 | 985 / 908 | 924 / 863 | 5.9 / 5.4 | 21.1 | 25.1 / 22.8 | 14.7 / 18.4 | 0.7 | 17 / 19 | 19999 | 0.0 | 0 |
| mixed1m | 20k | hybrid after (bucket overlay) | 23.5 / 26.0 | 15 | 946 | 878 / 942 | 5.8 / 6.6 | 21.3 | 23.2 / 25.8 | 13.0 / 14.4 | 0.7 | 17 | 19999 | 0.0 | 0 |
| mixed1m | 50k | stock upstream (0d6266f2d) | 45.2 / 49.1 | 32 / 37 | 3284 | 3283 | 18.6 / 19.9 | 0.0 | 45.1 / 48.9 | 32.0 / 34.8 | 0.3 / 0.4 | 34 / 39 | 49989 | 0.0 | 0 |
| mixed1m | 50k | hybrid before (side table) | 26.3 | 16 | 1584 | 1536 | 11.9 | 21.7 | 26.0 | 15.8 / 14.2 | 0.3 / 0.5 | 18 | 49998 | 0.0 | 0 |
| mixed1m | 50k | hybrid after (bucket overlay) | 27.1 | 16 | 1611 | 1552 | 12.2 | 21.9 | 26.8 | 16.3 | 0.5 / 0.3 | 18 | 49998 | 0.0 | 0 |

### mixed

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | idle | stock upstream (0d6266f2d) | 38.6 | 40 | 5 | 5 | 0.6 | 0.0 | 38.4 | 41.4 | - | - | - | - | 0 |
| mixed | idle | hybrid before (side table) | 19.1 | 17 | 6 | 2 | 0.3 | 18.1 | 19.0 | 15.9 | - | - | - | - | 0 |
| mixed | idle | hybrid after (bucket overlay) | 19.8 | 18 | 3 | 3 | 0.3 | 19.5 | 18.8 | 14.9 | - | - | - | - | 0 |
| mixed | 20k | stock upstream (0d6266f2d) | 41.6 | 36 / 41 | 2486 | 2484 | 10.1 | 0.0 / 0.0 | 41.4 | 36.3 / 42.6 | 0.7 | 37 / 43 | 19996 | 0.0 | 0 |
| mixed | 20k | hybrid before (side table) | 20.8 | 19 | 786 | 780 | 5.5 | 20.5 | 18.1 / 20.2 | 19.8 / 16.8 | 0.7 / 0.7 | 20 | 19999 | 0.0 | 0 |
| mixed | 20k | hybrid after (bucket overlay) | 20.8 | 23 / 21 | 786 | 778 | 5.8 / 5.5 | 20.4 | 19.6 | 22.6 / 18.9 | 0.7 / 0.7 | 24 / 23 | 19998 | 0.0 | 0 |
| mixed | 50k | stock upstream (0d6266f2d) | 40.5 | 42 / 37 | 3192 | 3190 | 17.6 | 0.0 | 40.4 | 41.1 / 36.3 | 0.4 / 0.3 | 44 / 39 | 49984 | 0.0 | 0 |
| mixed | 50k | hybrid before (side table) | 21.7 / 20.4 | 19 / 20 | 1368 | 1354 | 10.4 | 21.4 / 20.0 | 18.7 | 18.5 | 0.4 / 0.5 | 22 | 49994 | 0.0 | 0 |
| mixed | 50k | hybrid after (bucket overlay) | 21.1 | 23 / 18 | 1367 | 1358 | 10.6 | 20.9 | 18.2 | 21.5 / 15.4 | 0.5 / 0.4 | 26 / 21 | 49992 | 0.0 | 0 |

### mixed, 50k writes/s, 20% hot set

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | 50k hot 0.2 | stock upstream (0d6266f2d) | 37.7 / 42.1 | 36 / 41 | 2015 | 2014 | 16.3 / 17.9 | 0.0 / 0.0 | 37.6 / 42.0 | 33.1 / 37.7 | 0.3 / 0.4 | 38 / 44 | 49984 | 0.0 | 0 |
| mixed | 50k hot 0.2 | hybrid before (side table) | 20.1 / 21.6 | 19 / 18 | 504 | 496 | 9.4 / 10.2 | 19.8 / 21.3 | 18.8 | 16.2 / 17.6 | 0.4 | 21 / 20 | 49995 | 0.0 | 0 |
| mixed | 50k hot 0.2 | hybrid after (bucket overlay) | 21.0 | 18 / 20 | 504 | 496 | 9.9 / 9.2 | 20.7 | 19.8 | 14.5 / 21.8 | 0.4 | 20 / 23 | 49995 | 0.0 | 0 |

### small

| dataset | rate | config | save s | fork ms | extra MB | CoW MB | main cpu s | threads cpu s | child cpu s | ping max ms | write p99 ms | write max ms | achieved/s | stall s | blocked |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | idle | stock upstream (0d6266f2d) | 36.2 | 42 | 3 | 3 | 0.5 | 0.0 | 36.1 | 39.0 | - | - | - | - | 0 |
| small | idle | hybrid before (side table) | 34.7 | 2 | 2 | 1 | 0.5 | 34.5 | 3.1 | 0.9 | - | - | - | - | 0 |
| small | idle | hybrid after (bucket overlay) | 34.5 | 2 | 2 | 1 | 0.3 | 34.3 | 3.1 | 0.9 | - | - | - | - | 0 |
| small | 20k | stock upstream (0d6266f2d) | 37.8 / 35.9 | 32 / 36 | 2432 | 2432 | 8.5 / 7.6 | -0.0 / 0.0 | 37.7 / 35.7 | 29.2 / 32.4 | 0.6 / 0.7 | 33 / 37 | 19994 | 0.0 | 0 |
| small | 20k | hybrid before (side table) | 33.5 | 2 | 7 / 8 | 1 | 7.5 | 33.3 | 3.4 | 1.2 / 1.1 | 0.7 | 3 / 3 | 20000 | 0.0 | 0 |
| small | 20k | hybrid after (bucket overlay) | 33.6 | 2 | 8 | 1 | 7.4 | 33.4 | 3.5 | 1.2 / 1.0 | 0.7 | 2 / 3 | 20000 | 0.0 | 0 |
| small | 50k | stock upstream (0d6266f2d) | 38.2 | 37 / 34 | 3352 | 3352 | 16.4 | 0.0 / -0.0 | 38.1 | 34.7 / 30.1 | 0.4 / 0.3 | 39 / 36 | 49984 | 0.0 | 0 |
| small | 50k | hybrid before (side table) | 32.1 | 2 | 9 | 2 | 14.7 | 31.9 | 3.2 | 2.2 / 1.2 | 0.3 / 0.4 | 5 / 3 | 49999 | 0.0 | 0 |
| small | 50k | hybrid after (bucket overlay) | 32.6 | 2 | 8 / 9 | 2 | 15.2 | 32.5 | 3.2 | 1.1 | 0.4 / 0.4 | 6 / 4 | 49999 | 0.0 | 0 |

**Findings.**

- **The bucket overlay equals the side table within noise on every metric.** Save time, extra and copy-on-write memory
  (within 3% in every cell), CPU, write p99 (0.3-0.7 ms in all three builds) and achieved rate; e.g. mixed1m at 50k
  27.1 s / 1611 MB against 26.3 s / 1584 MB, stock upstream 45-49 s / 3284 MB. Cloning the whole bucket instead of
  one key costs nothing measurable at these write rates (a collision with the window is about 0.1% of the writes).
- Both hybrids against stock upstream match Run 34: mixed1m 50k ratio 0.55 against 0.59, small 50k 0.85 against 0.84.
- Watch item: in the mixed cells the new build's write max is 23-26 ms against 20-22 ms and its fork 18-23 ms against
  17-20 ms. Within the spread between cells of this run and no code on the freeze path changed; not chased.
- Not covered: one instance, 2 reps, the 8-vCPU server configuration only, no one-core, full-sync or atomic-slot-migration
  cells, and the arena build was not run under a sanitizer (TSAN and ASAN ran the arena-free build, see TASK-1.51).

## Run 41 (2026-10-16): insert-heavy writes during a hybrid save, rehash held by the overlay (local, TASK-1.54)

Driver `rehash-pause.sh`: one dict of 1.04M keys (table 2^20, 8k keys short of
the resize threshold), `redis-benchmark -t set -r 1e9 -P 8 -c 20 --threads 2`, 6-8M mostly new keys at about 700k/s
while a save runs (`rdb-key-save-delay` makes the save last 67-121 s), local laptop, server and load share the
machine. While any bucket of a dict is overlayed its rehash and auto-resize are held; this checks what that does to the
chains when the dict has to grow several times during the save. Control: the same inserts with no save.

| run | keys after | table size | max chain | avg chain | overlay buckets / clones | peak buckets | rehash held (dict-ms) | main-thread buckets emitted ahead |
|---|---|---|---|---|---|---|---|---|
| no save | 7.02M | 8.39M | 9 | 1.48 | - | - | - | - |
| classic child | 7.02M | 8.39M | 9 | 1.48 | - | - | - | - |
| hybrid, save 67 s | 7.02M | 8.39M | 9 | 1.48 | 1038 / 1069 | 50 | 2466 | 955k |
| hybrid, save 121 s (slower scan) | 9.01M | 8.39M | 10 | 1.63 | 979 / 932 | 73 | 2858 | 990k |

- **The hold is intermittent and does not stop the table growing.** The dict went 1M -> 8M buckets during the save in
  the hybrid runs exactly as in the control: chain statistics are identical (max 9, avg 1.48) because overlayed buckets
  exist only while the window is on them (a few to 70 at a time) and each resize happens in a gap. Only in the last
  run, which ended with 9.0M keys in an 8.4M table, the next doubling (at 8.39M keys) had not happened yet when the
  inserts stopped: average chain 1.63 where load alone says 1.07; still short chains.
- **Collisions are rare, emit-ahead is not.** 1.0-1.1k buckets collided with the window in 6-8M writes (about 0.02%) and
  cloned about one key each; the main thread serialized 955-990k of the 1.05M
  fork-instant buckets ahead of the window (91-95%), by far the largest main-thread work item at this write rate (CPU not profiled here).
  The control is a run without a save, not one with the hold disabled: there is no knob for that, since a bucket's
  (table, index) name is only valid while the layout holds still.
- **Decision (TASK-1.54): keep the hold unbounded within a dict; no bounded variant implemented.** The pause comes in
  gaps and costs nothing visible at 700k inserts/s with a window of 1024 buckets; revisit if a workload keeps a bucket
  overlayed continuously (slower scan with a much larger window), which the new INFO counters
  (`snap_save_overlay_paused_ms`, `snap_save_overlay_peak_buckets`) would show.

## Run 42 (2026-10-16): scan-thread profile and bucket prefetch, 10M keys x 64 B, fresh c7i.4xlarge (TASK-1.55)

Single save, no writes: `debug populate 10000000 key 64`, hybrid snapshot, server pinned to cpus 0-3,8-11, scan thread
CPU read from /proc (ticks of 10 ms, sampled at the save's end), 3 alternating rounds per build. "no prefetch" is the same
tree before the change (stage 1 compiled out with `-DSNAP_SCAN_PREFETCH=0`).
Prefetch: stage 1 = first entry of the bucket 16 ahead (`dictWalkPrefetchBucket`), stage 2 = the raw string value of the
bucket 8 ahead; both only for window buckets the scan will read (not the ones the main thread emitted ahead).

| rdbcompression | scan CPU, no prefetch | scan CPU, prefetch | save time, no prefetch | save time, prefetch |
|---|---|---|---|---|
| yes | 897-942 (avg 926) | 722-742 (avg 730) | 9-10 s | 7 s |
| no | 367-385 (avg 375) | 280-282 (avg 281) | 4 s | 3 s |

Scan-thread `perf record` (4 s at 5 kHz) after the save is under way:

| function | no prefetch, no compression | prefetch, no compression | prefetch, compression |
|---|---|---|---|
| lzf_compress | - | - | 61% |
| rdbSaveStringObject (stalls on the value) | 43% | 15% | 6% |
| snapKeyClass (stalls on the kvobj header) | 23% | 7% | 6% |
| memcpy (libc) | 5% | 35% | - |

Findings:
- The scan thread is the limit of an all-arena save here (8.7 s of CPU in a 9 s save on the laptop; 7-10 s on AWS).
  With the default `rdbcompression yes`, LZF is 46-61% of that thread; without it the thread falls to 40%.
- Without the prefetch two thirds of the uncompressed scan is waiting for memory (kvobj header, then the value);
  the prefetch moves that to a `memcpy` of the value into the staging buffer (the value's remaining lines) and cuts scan
  CPU by 21% (compressed) and 25% (uncompressed).
- Not measured: the child writer and the main thread (this is the scan thread's profile only), mixed and big datasets,
  save time under writes. Values here are `debug populate` strings, which LZF may handle unlike real data.
- ASAN found a bug in the first stage 2 (it read `kv->ptr` of a kvobj whose allocation is shorter than the field); the
  encoding check is back and TSAN found the scan reading buckets the main thread had emitted ahead (written in place
  inside later windows): both prefetch stages skip them.

## Run 43 (2026-10-16): committed hybrid (6df646b93 + prefetch) vs stock upstream (0d6266f2d) vs Valkey forkless (06d35aca6), 4 GB datasets, fresh c7i.4xlarge, partial

Same matrix as Run 40 (server on 0-3,8-11, 1 rep at 0 writes/s, 2 reps otherwise, writes/s 0/20k/50k, mixed also at hot 0.2). **Partial:** the instance was terminated during the small dataset's 20k cell (no timer was set; likely the FinOps untagged-instance sweep), so small has only the 0 and one 20k stock cell. CSVs: run43-mixed1m.csv, run43-mixed.csv, run43-mixed-hot.csv, run43-small.csv. Mean save seconds / extra memory MB (peak) / ping p99 ms / ping max ms:

| dataset, writes/s | stock | hybrid | Valkey forkless |
|---|---|---|---|
| mixed1m, 0 | 45.0 / 4 / 0.61 / 41.6 | 25.8 / 92 / 0.63 / 15.9 | 52.7 / 1 / 1.75 / 2.0 |
| mixed1m, 20k | 43.6 / 2508 / 0.64 / 31.7 | 23.1 / 881 / 0.65 / 10.5 | 49.4 / 4 / 1.55 / 2.0 |
| mixed1m, 50k | 44.1 / 3260 / 0.40 / 35.2 | 24.8 / 1532 / 0.45 / 15.9 | 47.6 / 8 / 1.38 / 1.8 |
| mixed, 0 | 37.2 / 4 / 0.62 / 38.7 | 19.1 / 7 / 0.56 / 17.5 | 41.1 / 0 / 1.20 / 6.2 |
| mixed, 20k | 38.8 / 2407 / 0.65 / 33.3 | 17.5 / 699 / 0.67 / 16.4 | 45.4 / 8 / 1.31 / 1.7 |
| mixed, 50k | 37.7 / 3156 / 0.28 / 40.4 | 19.2 / 1312 / 0.39 / 17.2 | 45.9 / 16 / 1.25 / 1.6 |
| mixed hot 0.2, 50k | 39.2 / 2008 / 0.35 / 38.8 | 18.0 / 499 / 0.41 / 18.3 | 46.0 / 14 / 0.82 / 2.2 |
| small, 0 (1 rep) | 33.3 / 4 / 0.61 / 40.0 | 27.9 / 2 / 0.64 / 1.0 | 37.7 / 1 / 1.26 / 1.9 |

- Hybrid saves in about 55% of stock's time on mixed and mixed1m and uses 40-60% of stock's copy-on-write memory under writes; on small (all in the arena) it is 16% faster with no fork pause (1.6 ms vs 41 ms).
- Valkey forkless is slower than stock here (7-27%), uses almost no extra memory, and has the lowest max stall (1.6-6 ms) but a higher ping p99 (0.8-1.75 ms vs 0.3-0.65).
- Hybrid's max stall on mixed (10-18 ms) is the fork of the remaining non-arena memory (15-18 ms), well under stock's 32-41 ms.


## Run 165 (2026-10-30/31): per-key save epoch (TASK-1.65) vs bucket emit-ahead, 4 GB datasets, fresh c7i.4xlarge

Three builds of our branch, interleaved per cell: **before** = 37dcc99a2 (a write ahead of the scan emits the whole bucket and marks it in the per-dict bitmap), **A** = 9f75125c8 with `hybrid-snapshot-epoch-prealloc yes` (default: every kvobj carries the 4-byte epoch while the feature is on), **B** = the same binary with `prealloc no` (`hybrid2-b` in run.sh: the epoch only where the allocation has room, else attached on the first write ahead of the scan, in place or by a realloc). Server on 0-3,8-11, load on 4-7,12-15, writes/s 0/20k/50k uniform plus mixed 50k on a 20% hot set, 2 reps per cell; medians shown; each dataset's first cell (run right after a live populate) is left out. CSVs: run165-small.csv, run165-mixed.csv, run165-mixed-hot.csv, run165-mixed1m.csv; the mixed1m 50k repeat: run165r-mixed1m.csv (8 reps, rep 1 a warm-up), run165p-mixed1m.csv (one profiled save each). Driver `~/run165.sh` (`CFGS="hybrid-before hybrid2 hybrid2-b"`, `HYB_BEFORE`/`HYB2`). bench.py now keeps the `snap_save_*` counters of the save in progress as last seen while polling (they read 0 once the save ends; valid from small 20k rep 2 on) and records `scan_done_s`, when the scan thread finished its last slot.

**small** (18.9 M keys)

| writes/s | config | save s | fork stall ms | peak MB | extra MB | main CPU s | PING max ms | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|---|---|
| idle | before (bucket emit) | 27.7 | 1.6 | 4030 | 2 | 0.4 | 2.2 |  |  |
| idle | A (epoch, prealloc) | 28.0 | 1.5 | 4073 | 2 | 0.4 | 1.0 |  |  |
| idle | B (epoch, on demand) | 28.1 | 1.6 | 4030 | 2 | 0.4 | 1.0 |  |  |
| 20k | before (bucket emit) | 28.5 | 1.6 | 4036 | 8 | 6.2 | 1.9 | 0.69 | 2.6 |
| 20k | A (epoch, prealloc) | 29.6 | 1.5 | 4074 | 4 | 6.2 | 1.3 | 0.70 | 2.7 |
| 20k | B (epoch, on demand) | 29.7 | 1.6 | 4100 | 72 | 6.3 | 3.5 | 0.70 | 4.6 |
| 50k | before (bucket emit) | 28.1 | 1.6 | 4036 | 8 | 13.1 | 1.0 | 0.33 | 4.2 |
| 50k | A (epoch, prealloc) | 28.6 | 1.5 | 4076 | 4 | 12.8 | 3.3 | 0.37 | 4.8 |
| 50k | B (epoch, on demand) | 28.7 | 1.6 | 4106 | 78 | 13.0 | 1.9 | 0.36 | 4.8 |

**mixed** (19.5 M keys)

| writes/s | config | save s | fork stall ms | peak MB | extra MB | main CPU s | PING max ms | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|---|---|
| idle | before (bucket emit) | 18.7 | 15.9 | 3928 | 5 | 0.3 | 16.9 |  |  |
| idle | A (epoch, prealloc) | 17.6 | 16.3 | 3962 | 4 | 0.3 | 16.4 |  |  |
| idle | B (epoch, on demand) | 18.9 | 16.1 | 3918 | 8 | 0.3 | 15.3 |  |  |
| 20k | before (bucket emit) | 18.1 | 17.4 | 4638 | 717 | 4.9 | 14.9 | 0.71 | 19.0 |
| 20k | A (epoch, prealloc) | 17.5 | 16.5 | 4622 | 682 | 4.5 | 13.8 | 0.69 | 17.9 |
| 20k | B (epoch, on demand) | 18.5 | 16.7 | 4639 | 722 | 4.7 | 14.1 | 0.69 | 18.2 |
| 50k | before (bucket emit) | 19.0 | 17.2 | 5216 | 1308 | 8.5 | 16.1 | 0.61 | 20.1 |
| 50k | A (epoch, prealloc) | 18.6 | 16.9 | 5220 | 1276 | 8.9 | 14.2 | 0.39 | 19.6 |
| 50k | B (epoch, on demand) | 18.9 | 17.1 | 5212 | 1304 | 9.1 | 16.0 | 0.36 | 19.5 |
| 50k, 20% hot | before (bucket emit) | 18.5 | 17.1 | 4412 | 501 | 8.6 | 14.2 | 0.41 | 19.6 |
| 50k, 20% hot | A (epoch, prealloc) | 18.1 | 17.0 | 4436 | 494 | 8.1 | 14.0 | 0.39 | 19.2 |
| 50k, 20% hot | B (epoch, on demand) | 18.1 | 16.9 | 4404 | 496 | 8.1 | 13.7 | 0.43 | 19.2 |

**mixed1m** (19.2 M keys)

| writes/s | config | save s | fork stall ms | peak MB | extra MB | main CPU s | PING max ms | write p99 ms | write max ms |
|---|---|---|---|---|---|---|---|---|---|
| idle | before (bucket emit) | 28.1 | 14.1 | 4160 | 86 | 0.4 | 10.9 |  |  |
| idle | A (epoch, prealloc) | 27.0 | 13.9 | 4204 | 92 | 0.4 | 11.0 |  |  |
| idle | B (epoch, on demand) | 27.3 | 14.0 | 4176 | 100 | 0.4 | 14.8 |  |  |
| 20k | before (bucket emit) | 24.5 | 14.7 | 4992 | 916 | 5.9 | 13.8 | 0.70 | 16.4 |
| 20k | A (epoch, prealloc) | 26.0 | 14.7 | 5046 | 935 | 6.1 | 14.9 | 0.70 | 16.0 |
| 20k | B (epoch, on demand) | 24.9 | 14.6 | 4996 | 918 | 5.9 | 11.9 | 0.70 | 16.1 |
| 50k | before (bucket emit) | 22.6 | 15.3 | 5564 | 1487 | 10.2 | 12.6 | 0.56 | 17.2 |
| 50k | A (epoch, prealloc) | 25.4 | 15.2 | 5640 | 1530 | 10.7 | 13.3 | 0.61 | 17.3 |
| 50k | B (epoch, on demand) | 24.6 | 15.3 | 5615 | 1536 | 10.9 | 15.5 | 0.44 | 17.7 |
| 50k (7 reps, run 165r) | before (bucket emit) | 25.6 | 15.3 | 5627 | 1550 | 11.3 | 13.9 | 0.41 | 17.5 |
| 50k (7 reps, run 165r) | A (epoch, prealloc) | 25.2 | 15.3 | 5636 | 1524 | 11.0 | 14.4 | 0.45 | 17.5 |

Main-thread emit-ahead (keys serialized by the main thread before an in-place write ahead of the scan), per save:

| cell | before: keys (buckets) | A | B |
|---|---|---|---|
| small 50k | 1.07 M (690 k) / 1.04 M (675 k) | 698 k / 696 k | 697 k / 700 k |
| mixed 20k | 237 k / 242 k | 154 k / 143 k | 157 k / 155 k |
| mixed 50k | 526 k / 487 k | 348 k / 343 k | 335 k / 339 k |
| mixed 50k, 20% hot | 364 k / 359 k | 233 k / 234 k | 225 k / 230 k |
| mixed1m 50k (7 reps, mean) | 317 k | 208 k | |

- **Emit-ahead is 30-37% smaller** on today's dict: the old build serialized about 1.55 keys per bucket (its key count is about 1.55x its bucket count, and the new key count is about the old bucket count). On a swiss-table hashtable (about 5 keys per bucket) the gap grows accordingly.
- **Save time, fork stall, latency and main-thread CPU are unchanged.** The 2-rep mixed1m cells showed A about 2.5 s slower; 8 interleaved reps at 50k (rep 1 dropped) say otherwise: before 24.99 +- 1.71 s (22.3-26.7), A 24.79 +- 1.39 s (22.8-26.3); scan thread done at 20.48 vs 20.40 s, the child's tail after it 4.51 vs 4.38 s. Single cells on mixed1m vary by about 4 s, so read the 2-rep save seconds as +-2 s.
- **Memory before the save: A costs 38-47 MB (0.9-1.2%)**, keys that crossed a jemalloc size class with the 4 bytes; B matches before. The test key of string.tcl's MEMORY USAGE check (32 B exact fit) is such a key: 40 B under A.
- **Peak during the save: B is the worst on small.** B reallocates about 25% of the keys it stamps (71 k at 20k, 172 k at 50k; 17-48 k on mixed and mixed1m). Each realloc repoints the dict table entry (and the expires entry), which lives in memory shared with the fork child, so the child's private dirty grows by about 70 MB (extra 72-78 MB vs A's 4 and before's 8). On mixed and mixed1m the big values' copy-on-write (0.5-1.5 GB) dominates and the three are equal. A keeps the default.
- **Overlay (writes into the scan window):** 5-50 buckets per save, 0.001-0.004% of the writes, about 1.6 keys cloned per bucket. The new build overlays about 1.5-2x more buckets than before: a bucket emitted ahead earlier was skipped whole by the old scan (bitmap), so writes into it stayed in place once the window reached it; now only the written key is stamped and the thread still walks the bucket. A lazy per-key clone (TASK-1.65 phase 2) would save some 20-30 clones per save.
- **Profile** (perf record -a on the server cores, mixed1m 50k, one save each): child 45.8% vs 46.7% of the samples, scan thread 30.2% vs 32.6%, main thread 17.5% vs 15.2%. The child's top functions are identical (lzf_compress 28%, entryGetValue 5%, crc64 3%, fwrite 3%) and it is the save's critical path (it finishes 4-5 s after the scan). In the scan thread hybsnapScanThreadMain goes from 4.6% to 6.3%: the entry callback with the epoch read is inlined there, and hybsnapKeyClass (1.7% before) no longer shows separately.

## Run 166 (2026-11-20/21): scan window held for the whole write section vs grants between statements, 1 GB datasets, c7i.4xlarge

- **Baseline:** the hybrid snapshot before the change (`3351efe16`): a write section per command,
  `hi` raised between the statements of EXEC and scripts once the thread is half way through its
  credit, W = 1024.
- **Prototype:** `f1e761b63`: a section lasts until the event loop is about to sleep and `hi` does
  not move inside it; a thread waiting at `hi` forwards the main thread's queue. W = 1024 and 2048
  (run 166b), 8192 and 65536 (run 166, 2 repetitions).
- Both builds carry the section counters; plain `make`; server on 8 vCPUs, load on the other 8,
  dumps on tmpfs; datasets at scale 4 (about 1 GB).
- CSVs: `run166-small.csv`, `run166-mixed.csv`, `run166b-small.csv`, `run166b-mixed.csv`,
  `run166-longscript.csv`.

Means of 3 repetitions from run 166b (`run166b-small.csv`, `run166b-mixed.csv`):

| dataset | rate | config | save s | main CPU s | PING p99 ms | load p99 / p99.9 ms | stalls | keys cloned |
|---|---|---|---|---|---|---|---|---|
| small | 50,000 | baseline W=1024 | 8.25 | 3.93 | 0.43 | 0.31 / 0.91 | 0 | 76 |
| small | 50,000 | prototype W=1024 | 8.41 | 3.98 | 0.40 | 0.30 / 0.69 | 0 | 95 |
| small | 50,000 | prototype W=2048 | 8.40 | 3.99 | 0.43 | 0.30 / 0.70 | 0 | 181 |
| small | 200,000 | baseline W=1024 | 7.75 | 5.65 | 0.45 | 1.09 / 1.17 | 0 | 308 |
| small | 200,000 | prototype W=1024 | 7.61 | 5.79 | 0.45 | 1.09 / 1.52 | 0 | 264 |
| small | 200,000 | prototype W=2048 | 7.71 | 5.49 | 0.46 | 1.09 / 1.33 | 0 | 631 |
| mixed | 50,000 | baseline W=1024 | 4.86 | 2.45 | 0.50 | 0.51 / 1.00 | 1 | 39 |
| mixed | 50,000 | prototype W=1024 | 4.95 | 2.54 | 0.48 | 0.40 / 0.77 | 2 | 35 |
| mixed | 50,000 | prototype W=2048 | 5.11 | 2.65 | 0.48 | 0.40 / 0.76 | 1 | 86 |
| mixed | 200,000 | baseline W=1024 | 4.88 | 4.12 | 0.62 | 1.28 / 1.56 | 2 | 160 |
| mixed | 200,000 | prototype W=1024 | 5.03 | 4.07 | 0.53 | 1.62 / 2.15 | 10 | 162 |
| mixed | 200,000 | prototype W=2048 | 5.11 | 4.13 | 0.49 | 1.32 / 1.75 | 2 | 305 |

- Client throughput and latency are the same in the three configs, within run-to-run spread.
- On `mixed` the prototype's save is 2 to 5% longer (about 0.1 to 0.25 s); the cause is not
  identified. On `small` there is no difference.
- Stalls are negligible everywhere (at most 10 per save, 2 ms in total). W = 2048 brings the
  prototype's stalls back to the baseline's count at no measurable cost.
- From run 166 (2 repetitions): W = 8192 has no stalls and no CPU cost but overlays ten times more
  buckets; W = 65536 costs 25 to 70% more main-thread CPU. Retained plus queued memory peaks stay
  under 7 MB in every cell.
- The section counters explain why 1024 is nearly enough: the prototype's longest section is 0.6 to
  2 ms and the scan thread covers roughly 700 to 1000 buckets per millisecond.

**The case the design gives up: one long script that writes during a save**
(`utils/snap-bench/run166-longscript.csv`; 5M keys, one EVAL overwriting N existing keys, 2
repetitions, values of the two repetitions shown):

| keys written | config | script time | save time | scan stalled |
|---|---|---|---|---|
| 500,000 | baseline | 1.12 / 1.16 s | 3.94 / 3.89 s | 0 |
| 500,000 | prototype W=1024 | 1.05 / 1.06 s | 5.07 / 4.80 s | 1.04 / 1.06 s |
| 2,000,000 | baseline | 3.68 / 3.73 s | 4.10 / 4.16 s | 0 |
| 2,000,000 | prototype W=1024 | 4.08 / 4.13 s | 6.92 / 6.96 s | 4.08 / 4.12 s |
| 4,000,000 | baseline | 6.52 / 6.33 s | 6.95 / 6.76 s | 0 |
| 4,000,000 | prototype W=1024 | 8.09 / 8.12 s | 9.53 / 9.44 s | 8.09 / 8.12 s |

- The scan thread waits for the whole script, so the save ends about one script-length later.
- The script itself is 11% slower at 2M writes and 25% slower at 4M: every key it writes is ahead
  of the thread and is serialized on the main thread, where the baseline's thread would have passed
  many of them already.
- No failure: the queue peak stays at 0.36 MB (the waiting thread forwards it), no hard-mark abort,
  every save `ok`. W = 2048 behaves the same as 1024 here.

**Not measured:** 4 GB datasets, cluster mode with many small slot dicts, long EXEC (expected to
behave like the script), module threads.

## Run 167 (2026-12-04): a write inside the window waits for the scan thread or pulls `hi` back (no overlay) vs the kvstore overlay, 4 GB datasets, c7i.4xlarge

- **One binary, two modes:** branch `moticless/hybsnap-no-overlay` (`b2ff5d5e2` plus the uncommitted
  step-1 change). Hidden config `hybrid-snapshot-window-wait`: `no` is the overlay path unchanged
  (`hybrid-overlay` in run.sh), `yes` is wait mode (`hybrid-wait`).
- **Wait mode:** a write to a bucket inside the window pulls `hi` back to that bucket. If the scan
  thread has not announced the bucket, the write goes on as for a bucket ahead of the thread: the
  main thread emits the key, stamps it and writes in place (a *pullback*). If it has, the main
  thread waits (64 spins, then `sched_yield`) until the thread has read the bucket or has given it
  up (a *wait*). No overlay bucket is created.
- **Two builds of wait mode:** *batch* (the thread looks at `hi` once per batch of 128 buckets, so a
  waiting write is released when the batch ends) and *bucket* (the thread looks at `hi` before
  every bucket and gives up the announced buckets from `hi` on). *bucket* is the final code. In
  both the thread never blocks with buckets announced: the queue-bound drain and
  `rdb-key-save-delay` wait for the next bucket boundary.
- Plain `make`; server on 8 vCPUs, load on the other 8; dumps on tmpfs. Matrix: 4 GB datasets, 4
  repetitions per cell, the order of the two configs alternating between repetitions, one warm-up
  cell per dataset not counted.
- Files: `run167-mixed1m.csv`, `run167-mixed.csv`, `run167-mixed-hot.csv`, `run167-small.csv`
  (matrix, *bucket*), `run167a-mixed.csv`, `run167a-small.csv` (probe at 1 GB, *batch*, 3
  repetitions), `run167-stress.txt`, `run167-verify.txt`, `run167-queue-bound.txt`,
  `run167-longscript.csv`, `run167-local50k.csv`. Scripts: `run167.sh`, `run167-table.py`,
  `run167-pairs.py`, `run167-stress-table.py`, `waitstress.sh`, `wverify.sh`, `queuebound.sh`,
  `longscript.sh`.
- **After this run** (2026-12-04) the overlay and the `hybrid-snapshot-window-wait` switch were
  removed from the branch: wait mode is the only path, `kvstore_overlay.c/.h` are gone, and the
  maximum of `hybrid-snapshot-small-max-bytes` went from 1 GB to 64 KB. The rows below that raise
  the cap past 64 KB (the 8 MB strings) cannot be repeated on the current tree, and `run167.sh`
  and `longscript.sh` (which compare the two modes) need the measured tree: `b2ff5d5e2` plus
  `.scratch/step1-window-wait-switch.patch` (not committed).
- **Check after the removal** (2026-12-05, laptop, plain `make`, not a benchmark): `wverify.sh`
  12/12 dumps equal to the fork-instant dataset (8 standalone, 4 cluster, 1.2M keys);
  `waitstress.sh` (2M keys of 64 B, pipeline 16, 6 saves, two rounds each, alternating) on the
  measured binary and on the new one: 365k and 379k vs 386k and 375k SET/s, 34-39 waits per save
  on both, longest wait 114 us vs 32 us, SET p50/p99/p99.9/p99.99 of 1/3-4/8/15 us vs 1/4/8/15-17 us.

**The matrix** (*bucket* build; means of 4 repetitions; load = the writes during the save; "waits"
and "pullbacks" per save; the 200k cells reached 194k writes/s in both modes):

| dataset | rate | config | save s | scan done s | main CPU s | PING p99 ms | load p99 ms (range) | load p99.9 ms | load max ms (worst) | pullbacks | waits | wait mean | wait max | overlay buckets | thread stalls |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 50,000 | overlay | 24.64 | 16.82 | 11.16 | 0.45 | 0.43 (0.31-0.54) | 0.75 | 18.1 (18.5) | 0 | 0 | - | - | 38 | 4 (2 ms) |
| mixed1m | 50,000 | wait | 25.11 | 17.24 | 10.78 | 0.49 | 0.53 (0.40-0.73) | 0.80 | 17.8 (19.2) | 53 | 2.2 | 0.4 us | 1 us | 0 | 3 (2 ms) |
| mixed | 50,000 | overlay | 17.85 | 17.53 | 8.95 | 0.40 | 0.31 (0.28-0.33) | 0.68 | 20.3 (20.8) | 0 | 0 | - | - | 56 | 3 (1 ms) |
| mixed | 50,000 | wait | 18.04 | 17.52 | 9.04 | 0.40 | 0.36 (0.28-0.44) | 0.69 | 19.4 (20.1) | 52 | 2.5 | 0.8 us | 2 us | 0 | 4 (1 ms) |
| mixed | 200,000 | overlay | 18.12 | 17.74 | 14.32 | 0.59 | 1.63 (1.59-1.68) | 2.01 | 24.5 (25.8) | 0 | 0 | - | - | 191 | 4 (1 ms) |
| mixed | 200,000 | wait | 18.58 | 17.30 | 14.63 | 0.52 | 1.71 (1.65-1.84) | 2.04 | 24.3 (26.1) | 180 | 9.5 | 0.7 us | 2 us | 0 | 9 (2 ms) |
| mixed, 20% hot keys | 50,000 | overlay | 17.46 | 17.24 | 8.08 | 0.43 | 0.38 (0.25-0.48) | 0.70 | 20.1 (20.2) | 0 | 0 | - | - | 57 | 3 (1 ms) |
| mixed, 20% hot keys | 50,000 | wait | 17.75 | 17.07 | 8.15 | 0.39 | 0.35 (0.31-0.40) | 0.67 | 19.7 (20.9) | 44 | 2.8 | 0.6 us | 2 us | 0 | 3 (0 ms) |
| small | 50,000 | overlay | 28.07 | 27.87 | 12.68 | 0.44 | 0.35 (0.28-0.47) | 0.69 | 3.7 (4.6) | 0 | 0 | - | - | 77 | 0 |
| small | 50,000 | wait | 28.61 | 28.39 | 12.90 | 0.45 | 0.35 (0.28-0.42) | 0.70 | 4.7 (5.2) | 80 | 4.2 | 1.6 us | 4 us | 0 | 1 (0 ms) |
| small | 200,000 | overlay | 25.90 | 25.69 | 18.02 | 0.46 | 1.07 (1.06-1.07) | 1.28 | 4.3 (4.4) | 0 | 0 | - | - | 303 | 0 |
| small | 200,000 | wait | 25.26 | 25.06 | 18.11 | 0.46 | 1.07 (1.06-1.08) | 1.17 | 4.7 (5.8) | 268 | 14.2 | 1.1 us | 4 us | 0 | 5 (0 ms) |

Wait minus overlay inside each repetition (the two saves run back to back), pooled over the 24
pairs, mean and standard error in percent (`run167-pairs.py`):

| save time | scan thread done | child CPU | main CPU | PING p99 | load p99 | load p99.9 | load max |
|---|---|---|---|---|---|---|---|
| +1.2 +-0.9 (14 of 24 higher) | -0.2 +-1.1 | +3.0 +-1.5 (16 of 24) | +0.5 +-1.4 | -0.4 +-3.1 | +9.9 +-6.6 (14 of 24) | +0.2 +-2.3 | +5.2 +-3.5 (10 of 24) |

- **Waits at benchmark rates are a non-event:** 2 to 14 waits per save (one per 300,000 to
  600,000 writes), mean about 1 us, longest 4 us in the whole matrix; 44 to 268 pullbacks per
  save, about as many as the overlay buckets they replace. No overlay bucket in wait mode.
- **Latency:** PING p99, load p99.9 and the scan thread's finish time do not differ. Load p99
  reads 0.03 ms higher on average, 1.5 standard errors, in 14 of 24 pairs; the same config varies
  0.28 to 0.44 ms between repetitions. The 1 GB probe with the *batch* build and a fixed order
  (wait first) read higher in 12 of 12 pairs (+0.01 to +0.25 ms by cell). The waits cannot produce
  this (under 20 us per save in total), the server-side percentiles in the stress below are
  equal, and no cause was found; treat a p99 cost of a few hundredths of a millisecond as not
  excluded.
- **Save time:** 1.2% longer on average, within the error. The scan thread finishes at the same
  time; the child's CPU time reads 3% higher (2 standard errors), cause not identified.
- **Load max** on `small` at 50k is 1 ms higher in all four pairs (4.7 against 3.7 ms); on
  `mixed` at 50k it is 0.8 ms lower in all four. Neither is a wait: the longest is 4 us.

**Probe at 1 GB, *batch* build** (`run167a-*.csv`, 3 repetitions, wait always first):

| dataset | rate | config | load p99 / p99.9 / max ms | pullbacks | waits | wait mean | wait max |
|---|---|---|---|---|---|---|---|
| mixed | 50,000 | overlay | 0.52 / 0.78 / 7.6 | 0 | 0 | - | - |
| mixed | 50,000 | wait | 0.66 / 1.07 / 7.8 | 48 | 0.7 | 26 us | 35 us |
| mixed | 200,000 | overlay | 1.29 / 1.65 / 10.2 | 0 | 0 | - | - |
| mixed | 200,000 | wait | 1.54 / 1.86 / 10.9 | 186 | 7.3 | 20 us | 50 us |
| small | 50,000 | overlay | 0.29 / 0.68 / 2.9 | 0 | 0 | - | - |
| small | 50,000 | wait | 0.33 / 0.85 / 2.3 | 87 | 3.0 | 37 us | 95 us |
| small | 200,000 | overlay | 1.06 / 1.13 / 2.9 | 0 | 0 | - | - |
| small | 200,000 | wait | 1.07 / 1.21 / 2.7 | 345 | 17.3 | 41 us | 124 us |

**Stress: max-rate pipelined SETs over the whole keyspace while BGSAVE runs in a loop**
(`waitstress.sh`, `run167-stress.txt`; `redis-benchmark -P 16`, 32 clients; latency is the server's
own `latencystats` for SET; one row per run, sums and means over its saves):

| run | dataset and setting | mode | saves | SETs/s | pullbacks / save | waits / save | waits per 1M SETs | wait mean | wait max | waits <1us / <10us / <100us / <1ms / >=1ms | thread stalls / save | SET p99 / p99.9 / p99.99 / max us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| S1 | 1M keys x 64 B | overlay | 40 | 690k | 0 (781 overlay buckets) | 0 | 0 | - | - | - | 0 | 2 / 6 / 13 / 655 |
| S1 | | overlay | 40 | 678k | 0 (788) | 0 | 0 | - | - | - | 0 | 2 / 7 / 15 / 733 |
| S1 | | wait, batch | 40 | 709k | 701 | 37.6 | 65 | 29 us | 131 us | 37 / 296 / 1167 / 4 / 0 | 143 (24 ms) | 2 / 6 / 16 / 614 |
| S1 | | wait, batch | 40 | 693k | 686 | 35.8 | 62 | 31 us | 100 us | 35 / 243 / 1154 / 1 / 0 | 152 (26 ms) | 2 / 7 / 18 / 602 |
| S1 | | wait, bucket | 40 | 706k | 691 | 35.3 | 61 | 1.1 us | 232 us | 1047 / 359 / 5 / 1 / 0 | 173 (31 ms) | 2 / 6 / 13 / 618 |
| S1 | | wait, bucket | 40 | 699k | 681 | 37.0 | 64 | 1.2 us | 209 us | 1085 / 378 / 16 / 1 / 0 | 178 (33 ms) | 2 / 6 / 13 / 590 |
| S2 | 500k keys x 4000 B | overlay | 30 | 218k | 0 (1688) | 0 | 0 | - | - | - | 0 | 12 / 22 / 68 / 778 |
| S2 | | wait, batch | 30 | 223k | 1481 | 68.9 | 133 | 235 us | 1747 us | 8 / 62 / 537 / 1447 / 13 | 31 (9 ms) | 11 / 22 / 107 / 1753 |
| S2 | | wait, bucket | 30 | 219k | 1468 | 67.7 | 133 | 10 us | 299 us | 236 / 1290 / 474 / 30 / 0 | 67 (22 ms) | 12 / 23 / 68 / 618 |
| S3 | S1 plus 1000 hashes of 1000 fields and 1000 lists of 2000 items, under HSET and RPOPLPUSH | overlay | 30 | 601k | 0 (798) | 0 | 0 | - | - | - | 1 | 2 / 7 / 15 / 606 |
| S3 | | wait, bucket | 30 | 608k | 736 | 43.7 | 147 | 1.8 us | 151 us | 862 / 434 / 13 / 3 / 0 | 268 (74 ms) | 2 / 7 / 16 / 705 |
| S4 | S1 plus 200 strings of 8 MB, `hybrid-snapshot-small-max-bytes 64mb` | overlay | 12 | 960k | 0 (12260) | 0 | 0 | - | - | - | 201 (56 ms) | 2 / 3 / 12 / 4112 |
| S4 | | wait, batch | 12 | 563k | 5532 | 180 | 49 | 19.6 ms | 67.3 ms | 6 / 89 / 145 / 13 / 1903 | 271 (270 ms) | 2 / 5 / 22 / 67633 |
| S4 | | wait, bucket | 12 | 552k | 5490 | 182 | 50 | 19.3 ms | 36.4 ms | 223 / 30 / 5 / 24 / 1906 | 392 (595 ms) | 2 / 5 / 17 / 36438 |
| S5 | S1 with the server, its scan thread and the child on one vCPU | overlay | 30 | 418k | 0 (893) | 0 | 0 | - | - | - | 346 (334 ms) | 2 / 10 / 1516 / 12190 |
| S5 | | wait, batch | 30 | 663k | 2258 | 14.7 | 10 | 263 us | 5.6 ms | 2 / 0 / 70 / 359 / 11 | 303 (1107 ms) | 2 / 9 / 639 / 13500 |
| S5 | | wait, bucket | 30 | 579k | 1732 | 18.8 | 16 | 314 us | 23.2 ms | 0 / 0 / 110 / 446 / 7 | 306 (562 ms) | 2 / 10 / 1016 / 23331 |
| S6 | S2 with `hybrid-snapshot-max-queued-bytes 1mb` | overlay | 20 | 219k | 0 (1712) | 0 | 0 | - | - | - | 0 | 11 / 21 / 68 / 897 |
| S6 | | wait, bucket | 20 | 220k | 1484 | 66.0 | 128 | 8.3 us | 231 us | 148 / 870 / 293 / 8 / 0 | 66 (29 ms) | 11 / 23 / 68 / 635 |
| S6 | S4 with `hybrid-snapshot-max-queued-bytes 1mb` | overlay | 12 | 963k | 0 (11926) | 0 | 0 | - | - | - | 226 (53 ms) | 2 / 3 / 11 / 4096 |
| S6 | | wait, bucket | 12 | 544k | 5294 | 176 | 50 | 18.8 ms | 37.4 ms | 180 / 38 / 2 / 13 / 1875 | 403 (596 ms) | 2 / 4 / 15 / 37487 |
| S8 | S1 in cluster mode, every slot on the node (16384 dicts) | overlay | 30 | 633k | 0 (589) | 0 | 0 | - | - | - | 0 | 2 / 8 / 13 / 799 |
| S8 | | wait, bucket | 30 | 644k | 527 | 13.5 | 22 | 0.8 us | 4 us | 314 / 90 / 0 / 0 / 0 | 174 (35 ms) | 2 / 8 / 13 / 635 |

- **How often:** with the whole keyspace under write, about 60 waits per million SETs on 1M keys
  (1M buckets) and 130 on 500k keys (0.5M buckets): the write has to land in the roughly 70
  buckets the thread has announced and not read yet. Pullbacks are about 20 times as frequent.
  Together they come to about as many as the overlay buckets they replace (780 per save on S1).
- **How long, bucket build:** a wait lasts until the thread's next bucket boundary: mean 1 us with
  64 B values, 10 us with 4000 B values; 74% (S1) and 12% (S2) of the waits end inside 1 us. The
  longest wait in any run with values under the default 4096 B cap was 299 us. Waits of 100 us
  to 1 ms: 1 of 1,400 on S1, 3 of 1,300 on S3, 30 of 2,000 on S2; what the thread was doing in
  those buckets was not identified.
- **Batch vs bucket:** looking at `hi` once per batch makes a wait last the rest of the batch: mean
  29 us (64 B) and 235 us (4000 B), max 1.7 ms. The per-bucket look cuts the mean by 25 times and
  shows in the server's SET p99.99 on S2 (107 us back to the overlay's 68 us).
- **SET latency:** with values up to 4000 B the server-side percentiles of the bucket build and of
  the overlay are the same up to p99.99, and the maxima (0.6 to 0.9 ms in both) are not waits.
  Throughput is the same.
- **Big values serialized by the scan thread (S4):** the wait is the serialization of the value in
  that bucket. With 8 MB strings and the size cap raised to 64 MB: 19 ms mean, 36 ms max, about
  180 per save, and the SET throughput during the save falls from 960k to 552k per second. The
  overlay's max is 4 ms. With the default cap (4096 B) the thread serializes nothing larger than
  that, and big hashes and lists under write (S3) cost nothing: mean 1.8 us, max 151 us.
- **One core (S5):** a write that collides while the scan thread is descheduled waits for the
  thread to get the CPU back: mean 0.3 ms, max 23 ms, 16 per million SETs. The server's SET max is
  23 ms against the overlay's 12 ms; p99.99 is 1.0 ms against 1.5 ms. The main thread gets more
  of the one CPU (579k SETs per second against 418k) and the save takes longer (2.0 s against
  1.5 s); the thread stalls at the pulled-back `hi` for 562 ms per save against 334 ms.
- **Cluster mode (S8):** with 16384 small dicts the waits are a third of S1's (22 per million
  SETs) and none is longer than 4 us.
- **Thread stalls:** a pulled-back `hi` stays until the section closes, and the thread, a few
  hundred buckets behind, reaches it: 170 stalls and 31 ms per 0.8 s save on S1, none with the
  overlay. The save time is the same (0.8 s).

**Is the dump still the fork-instant dataset?** (`wverify.sh`, `run167-verify.txt`; 1.2M keys:
strings, hashes, lists; `DEBUG DIGEST` before BGSAVE, then max-rate SET, DEL, APPEND, HSET, LPOP
and new keys until the save ends; the dump is loaded into a second server and its digest compared.)
Wait mode: 25 of 25 dumps equal (7,553 pullbacks, 553 waits, longest 12 us). Overlay: 5 of 5.
Cluster mode with every slot on the node (16384 dicts, `CLUSTER=1`): wait 10 of 10 equal (3,615
pullbacks, 149 waits, longest 3 us), overlay 3 of 3.

**The queue bound** (`hybrid-snapshot-max-queued-bytes`). In wait mode the thread does not block on
the child while it has buckets announced, so the drain that holds the queue at the bound waits for
the next bucket boundary and the queue passes the bound by what the rest of that bucket adds.

- On the AWS host the bound almost never engages: the non-blocking drain keeps up with the child.
  With the bound at 1 MB (S6): 5 stops in 20 saves, queue past the bound by at most 131,072 B
  (4000 B values) and 106,496 B (8 MB values). With the default 100 MB bound: one stop in all the
  runs (S4, *batch*), 25,344 B past it.
- Local, bound at 1 MB and the child stopped 300 ms of every 400 ms (`queuebound.sh`,
  `run167-queue-bound.txt`): 0 to 4 stops per save, at most 262,144 B past the bound, always a
  multiple of one 128 KB staged message. With 8 MB values no stop at all in 5 saves: the 8 MB
  record leaves the thread at the window boundary, where nothing is announced and the drain blocks
  as before.
- So the bound becomes "bound plus the rest of one bucket". With the default cap that is at most
  a few staged messages (256 KB seen); with a raised cap it is one value of up to that cap.

**One long script writing during a save** (`longscript.sh`, `run167-longscript.csv`; 5M keys of
64 B, one EVAL overwriting N existing keys 0.3 s into the save; the two repetitions shown):

| keys written | config | script time | save time | scan stalled | pullbacks | waits |
|---|---|---|---|---|---|---|
| 500,000 | overlay | 1.03 / 1.03 s | 4.56 / 4.55 s | 1.03 / 1.02 s | 0 | 0 |
| 500,000 | wait | 1.03 / 1.04 s | 4.66 / 4.57 s | 1.03 / 1.03 s | 0 / 1 | 0 |
| 2,000,000 | overlay | 4.10 / 4.10 s | 6.62 / 6.64 s | 4.10 / 4.09 s | 0 | 0 |
| 2,000,000 | wait | 4.05 / 4.19 s | 6.57 / 6.72 s | 4.04 / 4.18 s | 0 | 0 |

- No difference and nothing to wait for: the thread reaches `hi` within the first few milliseconds
  of the script and stands there until the section closes, so the window is empty and every write
  is either ahead or behind (as in run 166).

**Local 50k cells** (`run167-local50k.csv`, plain build, 4 repetitions, alternating order; the
laptop was throttled to 0.7-1.2 GHz at 82-87 C and missed the target rate in most cells, so only
the counters are worth reading):

| dataset | config | load p99 / p99.9 / max ms | pullbacks | waits | wait mean | wait max |
|---|---|---|---|---|---|---|
| mixed | overlay | 7.86 / 8.68 / 9.69 | 0 | 0 | - | - |
| mixed | wait | 7.38 / 8.05 / 9.66 | 79 | 3.5 | 1.9 us | 8 us |
| small | overlay | 5.50 / 5.82 / 6.91 | 0 | 0 | - | - |
| small | wait | 4.87 / 5.54 / 6.03 | 108 | 3.2 | 2.4 us | 13 us |

**Tests, both modes** (`hybrid-snapshot yes`): C unit tests 230 of 230. Tcl, switch off: every
suite at its baseline count (`unit/hybrid_snapshot` 98, `integration/aof` 63,
`integration/replication` 85, `unit/other` 43, `unit/cluster/atomic-slot-migration` 122,
`unit/type/hash-field-expire` 240); the slot-migration suite passed on a rerun alone, after
"CLUSTER FORGET command cancels a slot migration task" failed once while a TSan stress loaded the
same laptop. Switch on: the same except `unit/hybrid_snapshot`, 96 passed and 2 failed, the two
tests that assert on overlay counters ("writes to keys the scan already passed are applied in
place, not cloned": `retained_bytes > 0`; "writes inside the window go to overlayed buckets and
are written back once the window has moved": `overlay_pending > 0`).
TSan: unit tests, `unit/hybrid_snapshot` in wait mode without those two, and a 40-save stress
with colliding SET, DEL, APPEND and HSET (1,088 waits): no report. `unit/hybrid_snapshot` with
the switch off, every test: no report.

**Not measured:** a mitigation for big values (the thread giving up all announced buckets but
the one it reads before it serializes a large value); a sliding claim instead of the batch claim;
full sync and slot migration benchmarks in wait mode (their Tcl suites pass); module threads;
long EXEC (expected to behave like the script); the cause of the 100 us to 1 ms waits.

## Run 168 (2026-12-05): the committed no-overlay code (`7cfb0f032`) vs the kvstore overlay (`b2ff5d5e2`), two binaries, 4 GB datasets, c7i.4xlarge

- **Two binaries:** *head* = branch `moticless/hybsnap-no-overlay` at `7cfb0f032` (no overlay: a
  write inside the window waits for one bucket; the retained limit counts the buffer being filled;
  the stamp-by-copy fix; `hybrid` in the CSVs). *overlay* = `b2ff5d5e2`, the base of the branch
  (`hybrid-before` in the CSVs). Run 167 compared two modes of one uncommitted binary; this run
  measures what was committed.
- Fresh c7i.4xlarge (Xeon 8488C, 16 vCPUs), Ubuntu 24.04, gcc 13.3, plain `make` of two
  `git archive` tarballs; server on vCPUs 0-3,8-11, load on 4-7,12-15; dumps on tmpfs. The head's
  harness drives both binaries.
- Matrix: Run 167's six cells at 4 GB, **8 repetitions** per cell (Run 167: 4), the order of the two
  binaries alternating between repetitions, one warm-up cell per dataset not counted. 96
  measurements, every save `ok`, no load errors; 2 h 33 min.
- Files: `run168-mixed1m.csv`, `run168-mixed.csv`, `run168-mixed-hot.csv`, `run168-small.csv`,
  `run168-stress.txt`, `run168-verify.txt`. Scripts: `run168.sh`; tables by `run167-table.py`,
  `PAIR="hybrid hybrid-before" run167-pairs.py` and `run167-stress-table.py`.

**The matrix** (means of 8 repetitions; columns as in Run 167; the 200k cells reached 193k to
199k writes/s):

| dataset | rate | config | save s | scan done s | main CPU s | PING p99 ms | load p99 ms (range) | load p99.9 ms | load max ms (worst) | pullbacks | waits | wait mean | wait max | overlay buckets | thread stalls |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed1m | 50,000 | overlay | 24.16 | 17.37 | 10.55 | 0.47 | 0.45 (0.31-0.65) | 0.76 | 17.7 (18.6) | 0 | 0 | - | - | 41 | 2 (1 ms) |
| mixed1m | 50,000 | head | 24.86 | 17.10 | 10.76 | 0.45 | 0.46 (0.33-0.75) | 0.76 | 17.4 (18.2) | 51 | 1.2 | 0.6 us | 2 us | 0 | 3 (1 ms) |
| mixed | 50,000 | overlay | 18.18 | 17.52 | 8.78 | 0.49 | 0.50 (0.36-0.73) | 0.78 | 19.6 (20.8) | 0 | 0 | - | - | 55 | 4 (1 ms) |
| mixed | 50,000 | head | 17.97 | 17.40 | 8.77 | 0.44 | 0.41 (0.28-0.47) | 0.73 | 19.9 (20.7) | 53 | 2.4 | 1.0 us | 4 us | 0 | 3 (1 ms) |
| mixed | 200,000 | overlay | 18.10 | 17.04 | 14.43 | 0.55 | 1.68 (1.41-1.93) | 1.98 | 23.4 (24.2) | 0 | 0 | - | - | 200 | 3 (1 ms) |
| mixed | 200,000 | head | 17.76 | 17.04 | 14.03 | 0.59 | 1.47 (1.24-1.80) | 1.97 | 23.5 (24.2) | 191 | 8.4 | 0.9 us | 3 us | 0 | 8 (1 ms) |
| mixed, 20% hot keys | 50,000 | overlay | 17.93 | 17.18 | 8.03 | 0.43 | 0.40 (0.31-0.52) | 0.72 | 19.6 (20.2) | 0 | 0 | - | - | 48 | 3 (0 ms) |
| mixed, 20% hot keys | 50,000 | head | 17.64 | 16.76 | 7.75 | 0.42 | 0.45 (0.33-0.76) | 0.75 | 19.5 (20.8) | 52 | 2.4 | 2.2 us | 30 us | 0 | 4 (1 ms) |
| small | 50,000 | overlay | 28.43 | 28.21 | 12.77 | 0.45 | 0.36 (0.30-0.43) | 0.72 | 4.3 (5.1) | 0 | 0 | - | - | 88 | 0 |
| small | 50,000 | head | 28.26 | 28.04 | 12.61 | 0.44 | 0.34 (0.31-0.43) | 0.72 | 4.6 (5.7) | 82 | 4.5 | 1.9 us | 11 us | 0 | 1 (0 ms) |
| small | 200,000 | overlay | 25.55 | 25.35 | 18.76 | 0.47 | 1.07 (1.06-1.08) | 1.27 | 4.7 (6.8) | 0 | 0 | - | - | 292 | 0 |
| small | 200,000 | head | 25.34 | 25.15 | 17.95 | 0.47 | 1.08 (1.06-1.08) | 1.24 | 4.2 (4.7) | 275 | 12.2 | 1.6 us | 11 us | 0 | 2 (0 ms) |

Head minus overlay inside each repetition (the two saves run back to back), pooled over the 48
pairs, mean and standard error in percent, and the pairs in which the head reads higher:

| save time | scan thread done | child CPU | main CPU | PING p99 | load p99 | load p99.9 | load max | load average |
|---|---|---|---|---|---|---|---|---|
| -0.4 +-0.7 (21 of 48) | -0.8 +-0.9 (17) | -0.8 +-0.9 (18) | -1.5 +-1.1 (19) | -0.5 +-2.4 (19) | -0.5 +-4.5 (21) | -0.1 +-1.6 (22) | +0.3 +-1.8 (25) | -0.3 +-2.1 (19) |

- **No difference beyond the noise:** every pooled mean is within 1.4 standard errors of zero.
- **Load p99, the question Run 167 left open:** -0.5% +-4.5 over 48 pairs, the head higher in 21.
  By cell the difference runs from -0.21 ms (mixed at 200k) to +0.05 ms (mixed, 20% hot keys).
  Run 167's +9.9% +-6.6 over 24 pairs is not reproduced. One config in one cell still ranges
  as widely as 0.33 to 0.76 ms between repetitions at 50k.
- **Main CPU** reads lower on the head in the 200k cells: small -4.3% +-1.2 (lower in 8 of 8
  pairs), mixed -2.6% +-2.6 (6 of 8). Pooled over all cells it is -1.5% +-1.1.
- **Achieved rate at the 200k target** (the load generator is at its limit there): mixed +0.8%
  +-0.2 (the head higher in 8 of 8 pairs), small -0.4% +-0.1 (lower in 7 of 8; 193.5k against
  194.3k, so bench.py's `target_missed`, under 97% of the target, is set in 6 head rows and 1
  overlay row). The average latency moves the opposite way (-1.9% +-1.8 and +1.2% +-0.7). The two
  datasets disagree in sign; cause not identified.
- **mixed1m save time** +3.2% +-2.7 (higher in 6 of 8) and child CPU +3.5% +-2.9, both within 1.2
  standard errors; the scan thread finishes at the same time (-1.1% +-3.5).
- **Waits** as in Run 167: 1 to 12 per save, mean 0.6 to 2.2 us; the longest in the matrix is
  30 us (one wait, mixed with 20% hot keys; 4 us in Run 167). 51 to 275 pullbacks per save
  against 41 to 292 overlay buckets.
- **Memory:** the process-level peaks are equal (extra memory at the peak 1252 against 1260 MB on
  mixed at 50k, 1494 against 1487 on mixed1m, 1785 against 1786 on mixed at 200k, 4 to 6 on
  small), and so is `hybrid_snapshot_last_save_queued_peak` (16 against 16 MB on mixed, 80
  against 75 on mixed1m). `hybrid_snapshot_last_save_retained_peak` is not comparable: the
  overlay binary counts the overlay's retained originals plus the queues of both threads (7 to
  72 MB on the mixed datasets), the head only what the main thread holds (under 0.1 MB there;
  0.2 MB at most on small for both).

**Stress: max-rate pipelined SETs over the whole keyspace while BGSAVE runs in a loop**
(`waitstress.sh`, `run168-stress.txt`; Run 167's S1 and S2, two runs per binary, order head,
overlay, overlay, head; save time 0.8 s on S1 and 2.8 s on S2 for both):

| run | dataset | binary | saves | SETs/s | pullbacks / save | waits / save | waits per 1M SETs | wait mean | wait max | waits <1us / <10us / <100us / <1ms / >=1ms | thread stalls / save | SET p99 / p99.9 / p99.99 / max us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| S1 | 1M keys x 64 B | overlay | 40 | 693k | 0 (806 overlay buckets) | 0 | 0 | - | - | - | 0 | 2 / 6 / 13 / 610 |
| S1 | | overlay | 40 | 681k | 0 (800) | 0 | 0 | - | - | - | 0 | 2 / 6 / 13 / 676 |
| S1 | | head | 40 | 706k | 697 | 36.1 | 62 | 1.0 us | 42 us | 1055 / 380 / 8 / 0 / 0 | 178 (33 ms) | 2 / 6 / 13 / 582 |
| S1 | | head | 40 | 708k | 705 | 37.0 | 62 | 1.1 us | 19 us | 1048 / 421 / 10 / 0 / 0 | 179 (33 ms) | 2 / 6 / 14 / 602 |
| S2 | 500k keys x 4000 B | overlay | 30 | 219k | 0 (1678) | 0 | 0 | - | - | - | 0 | 12 / 23 / 67 / 803 |
| S2 | | overlay | 30 | 221k | 0 (1689) | 0 | 0 | - | - | - | 0 | 11 / 21 / 67 / 860 |
| S2 | | head | 30 | 223k | 1471 | 69.9 | 137 | 10.7 us | 341 us | 211 / 1398 / 450 / 39 / 0 | 67 (21 ms) | 11 / 22 / 67 / 610 |
| S2 | | head | 30 | 223k | 1459 | 66.9 | 131 | 10.7 us | 314 us | 229 / 1307 / 432 / 39 / 0 | 67 (21 ms) | 13 / 22 / 67 / 606 |

- The committed code repeats Run 167's *bucket* build: the same wait counts, means of 1 us and
  11 us, no wait of 1 ms or more, and the server's SET percentiles equal to the overlay's up to
  p99.99. Throughput reads 3% (S1) and 1% (S2) higher on the head, as it did in Run 167; with
  two runs per binary that is a reading, not a measured difference.

**Is the dump still the fork-instant dataset?** (`wverify.sh`, `run168-verify.txt`, head only.)
Standalone: 8 of 8 dumps equal (2,455 pullbacks, 206 waits, longest 4 us). Cluster mode with
every slot on the node: 4 of 4 equal (1,512 pullbacks, 65 waits, longest 3 us).

**Not measured:** Run 167's other stress settings (S3 to S8), the queue bound and the long script
on the committed code; `hybrid-snapshot-epoch-prealloc no`; one core; full sync and slot
migration; upstream and Valkey (not rerun: the two binaries here do not differ).

## Run 169 (2026-12-07/08): window and batch defaults on the dict of 64-byte buckets; hybrid vs stock (`ff28c55fc`) vs Valkey forkless (`2e7b1c8`) on 8 cores and on one core; the cost of plain commands; 4 GB datasets, c7i.4xlarge

- **Why (TASK-1.69 AC 7):** the merge of unstable `ff28c55fc` brought the dict of 64-byte buckets
  (#15967). A scan position, one top-level bucket with its chain, now holds about 4.5 keys instead of
  about 1, so the window of 2048 buckets and the batch of 128, which the port left alone, cover four
  to five times the keys they were chosen for. Every earlier run measured the old dict.
- **Binaries:** *hybrid* = `bd4e90654` plus two uncommitted additions that change no default
  behaviour: `DEBUG HYBRID-SNAPSHOT SCAN-BATCH n` (the batch at run time, as `WINDOW-BUCKETS` does for
  the window) and, from A3 on, `hybrid_snapshot_save_scan_stall_us`. Its built-in defaults are still
  window 2048 and batch 128; every hybrid config here sets both at server start (`hybrid-w<W>b<B>`
  in `run.sh`). *stock* = `ff28c55fc`, the branch's base. *Valkey* = unstable `2e7b1c8`
  (2026-12-07), forkless save by `--forkless-infrastructure-enabled yes --forkless-policy
  prefer-forkless` (the option was `--bgsave-default-method forkless` up to Run 43); the policy may
  fall back to fork, so each Valkey row is checked for `rdb_last_bgsave_type=forkless`.
- **Host:** fresh c7i.4xlarge (Xeon 8488C, 16 vCPUs), Ubuntu 24.04, kernel 6.8.0-1021-aws, plain
  `make`; server on vCPUs 0-3,8-11, load on 4-7,12-15; dumps and the dataset cache on a tmpfs of
  their own (`/mnt/bench`, not `/dev/shm`).
- **Datasets** (`used_memory` as loaded, before the save): small x13.5 = 18.9M keys, 3.95 GB;
  mixed x16 = 19.5M keys, 3.9 GB; mixed1m x16 = 19.2M keys, 4.05 to 4.2 GB.
- **Files:** `run169w-*.csv` (window sweep), `run169b-*.csv` (batch sweep), `run169-stress-w.txt`,
  `run169-stress-b.txt`, `run169-{mixed1m,mixed,mixed-hot,small}.csv` (part B),
  `run169-1core-{mixed,mixed1m,small}.csv` and `run169-outlier.csv` (part B1), `run169-verify.txt` (part C), `run169-cmd.csv`,
  `run169-cmd-mem.csv` and `run169-prof/` (part D). Scripts: `run169.sh`, `stress169.sh`,
  `wverify.sh`, `cmdbench.sh`, `prof169.sh`; tables by `run169-sweep-table.py`,
  `run169-stress-table.py`, `run169-h2h-table.py` and `run169-cmd-table.py`.

### Part A: the window and the batch

**A1. Window sweep** (batch 128; three cells x five windows x 4 repetitions, the order of the
configs rotating per repetition; 60 measurements, every save `ok`):

| cell | window | batch | n | save s (range) | main CPU s | scan CPU s | load p99 ms (range) | load p99.9 ms | PING p99 ms | pullbacks | waits | wait mean us | wait max us | thread stalls | retained peak KB | extra memory MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small, idle | 256 | 128 | 4 | 26.39 (25.87-27.49) | 0.45 | 26.18 | - | - | 0.67 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 512 | 128 | 4 | 26.25 (25.96-26.88) | 0.44 | 26.07 | - | - | 0.67 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 1024 | 128 | 4 | 26.50 (25.67-27.08) | 0.46 | 26.28 | - | - | 0.68 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 2048 | 128 | 4 | 26.55 (25.87-27.07) | 0.44 | 26.34 | - | - | 0.68 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 4096 | 128 | 4 | 26.41 (25.38-27.26) | 0.44 | 26.18 | - | - | 0.69 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, 200k | 256 | 128 | 4 | 24.14 (23.83-24.85) | 17.47 | 23.92 | 1.09 (1.07-1.09) | 1.22 | 0.47 | 185 | 93.8 | 3.8 | 18 | 3.5 | 123 | 6 |
| small, 200k | 512 | 128 | 4 | 23.23 (22.34-23.73) | 16.23 | 22.98 | 1.08 (1.08-1.09) | 1.30 | 0.45 | 459 | 78.2 | 3.8 | 25 | 2.8 | 260 | 6 |
| small, 200k | 1024 | 128 | 4 | 23.78 (23.43-24.04) | 17.18 | 23.57 | 1.11 (1.07-1.22) | 1.33 | 0.46 | 1026 | 85.5 | 4.1 | 28 | 2.8 | 523 | 6 |
| small, 200k | 2048 | 128 | 4 | 24.04 (23.73-24.54) | 16.46 | 23.80 | 1.08 (1.05-1.10) | 1.21 | 0.46 | 2139 | 83.0 | 4.0 | 29 | 2.2 | 1108 | 6 |
| small, 200k | 4096 | 128 | 4 | 23.73 (23.32-23.94) | 16.47 | 23.49 | 1.09 (1.08-1.09) | 1.41 | 0.46 | 4312 | 83.0 | 4.1 | 57 | 4.8 | 1964 | 7 |
| mixed, 50k, 20% hot keys | 256 | 128 | 4 | 17.46 (16.12-18.43) | 7.63 | 15.02 | 0.43 (0.37-0.53) | 0.76 | 0.44 | 29 | 14.0 | 2.8 | 10 | 6.0 | 3 | 505 |
| mixed, 50k, 20% hot keys | 512 | 128 | 4 | 17.04 (16.03-18.44) | 7.52 | 14.68 | 0.48 (0.40-0.58) | 0.77 | 0.46 | 75 | 14.8 | 2.5 | 13 | 3.0 | 7 | 505 |
| mixed, 50k, 20% hot keys | 1024 | 128 | 4 | 17.66 (16.04-18.56) | 7.87 | 15.56 | 0.47 (0.39-0.53) | 0.77 | 0.46 | 174 | 14.8 | 2.5 | 9 | 0.2 | 13 | 506 |
| mixed, 50k, 20% hot keys | 2048 | 128 | 4 | 17.16 (15.92-18.23) | 6.75 | 14.75 | 0.62 (0.41-0.78) | 0.87 | 0.55 | 348 | 14.5 | 2.5 | 19 | 0.8 | 27 | 505 |
| mixed, 50k, 20% hot keys | 4096 | 128 | 4 | 16.78 (15.96-17.93) | 7.34 | 15.62 | 0.45 (0.31-0.60) | 0.76 | 0.42 | 765 | 14.2 | 2.6 | 8 | 0.0 | 61 | 502 |

- **No effect on save time, CPU or client latency.** Idle saves are 26.3 to 26.6 s at every window
  (one config's repetitions spread over up to 1.9 s). At 200k writes/s: 23.2 to 24.1 s, load p99
  1.08 to 1.11 ms. With hot keys: 16.8 to 17.7 s, load p99 0.43 to 0.62 ms with overlapping ranges
  (2048 reads 0.62 with a range of 0.41 to 0.78, and its PING p99, which the window cannot move, is
  high in the same repetitions).
- **What follows the window:** pullbacks (185 to 4,312 per save on small, 29 to 765 with hot keys)
  and what the main thread holds ahead (retained peak 0.1 to 2.0 MB on small). The number of writes
  that wait does not (78 to 94 on small, 14 to 15 with hot keys), nor does the length of a wait
  (2.5 to 4.1 us on average, no wait of 1 ms).
- **The scan thread hardly reaches the edge of the window in these cells:** 2 to 5 stalls per save
  on small at any window; with hot keys 6.0 and 3.0 per save at 256 and 512, under 1 above.

**A2. Max-rate stress at each window** (`stress169.sh`: `waitstress.sh` S1 and S2 of Run 167,
pipeline 16 from 32 clients while BGSAVE runs in a loop; each window twice, in the order given and
reversed; the two runs of a config are pooled, a range is the two runs):

| dataset | window | batch | runs | saves ok | SETs/s k | pullbacks/save | waits/save | waits per M SETs | wait mean us | wait total ms/save | wait max us | waits 0.1-1 ms | waits >=1 ms | thread stalls/save | stall ms/save | SET p99 / p99.9 / p99.99 us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | 256 | 128 | 2 | 80/80 | 745 | 167 | 119 | 214 | 1.8 | 0.2 | 79 | 0 | 0 | 180 | 31 | 2 / 6 / 13 |
| 1M keys x 64 B | 512 | 128 | 2 | 80/80 | 738 | 522 | 130 | 235 | 1.9 | 0.2 | 90 | 0 | 0 | 176 | 32 | 2 / 6 / 14 |
| 1M keys x 64 B | 1024 | 128 | 2 | 80/80 | 746 | 1123 | 133 | 240 | 1.9 | 0.2 | 65 | 0 | 0 | 178 | 32 | 2 / 6 / 13-16 |
| 1M keys x 64 B | 2048 | 128 | 2 | 80/80 | 745 | 1946 | 130 | 237 | 1.9 | 0.2 | 143 | 2 | 0 | 180 | 32 | 2 / 6 / 13-14 |
| 1M keys x 64 B | 4096 | 128 | 2 | 80/80 | 745 | 2921 | 132 | 242 | 1.9 | 0.2 | 107 | 2 | 0 | 177 | 32 | 2 / 6 / 14-18 |
| 500k keys x 4000 B | 256 | 128 | 2 | 60/60 | 226 | 537 | 262 | 506 | 16.8 | 4.4 | 405 | 243 | 0 | 65 | 19 | 12 / 23-26 / 68-69 |
| 500k keys x 4000 B | 512 | 128 | 2 | 60/60 | 227 | 1290 | 269 | 519 | 20.1 | 5.4 | 571 | 525 | 0 | 65 | 20 | 11-12 / 24-27 / 69-70 |
| 500k keys x 4000 B | 1024 | 128 | 2 | 60/60 | 228 | 2604 | 270 | 515 | 21.8 | 5.9 | 638 | 614 | 0 | 66 | 24 | 12-13 / 25-29 / 71-72 |
| 500k keys x 4000 B | 2048 | 128 | 2 | 60/60 | 227 | 4576 | 271 | 518 | 23.0 | 6.2 | 509 | 687 | 0 | 68 | 31 | 13-14 / 29-30 / 72-74 |
| 500k keys x 4000 B | 4096 | 128 | 2 | 60/60 | 229 | 7086 | 269 | 509 | 25.6 | 6.9 | 703 | 815 | 0 | 69 | 41 | 14 / 32 / 75-76 |

- **64 B values: nothing moves** except 9% fewer waits at 256. Throughput 738k to 746k SETs/s, the
  thread stalls 176 to 180 times (31 to 32 ms) per save whatever the window, SET percentiles equal.
- **4000 B values: a small cost that grows with the window**, the same in both runs of every size:
  mean wait 16.8 to 25.6 us, waits of 0.1 to 1 ms 243 to 815 (60 saves), thread stall 19 to 41 ms
  per save, SET p99.9 23-26 to 32 us. The number of waits (262 to 271 per save) and the throughput
  (226k to 229k) are flat. No wait of 1 ms at any size.
- **A larger window does not spare the thread stalls** under this load (the expectation before the
  run): the count is flat and the time grows.
- Save time is not compared here: the server reports it in whole seconds.

**A3. Batch sweep** (window 512; the binary's 2048/128 rides along as a reference; three cells x
five configs x 4 repetitions; 60 measurements, every save `ok`):

| cell | window | batch | n | save s (range) | main CPU s | scan CPU s | load p99 ms (range) | load p99.9 ms | PING p99 ms | pullbacks | waits | wait mean us | wait max us | thread stalls | retained peak KB | extra memory MB |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small, idle | 512 | 32 | 4 | 26.37 (24.75-27.19) | 0.44 | 26.16 | - | - | 0.66 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 512 | 64 | 4 | 26.52 (26.27-26.77) | 0.43 | 26.30 | - | - | 0.66 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 512 | 128 | 4 | 27.18 (26.05-27.80) | 0.45 | 26.94 | - | - | 0.65 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 2048 | 128 | 4 | 26.35 (24.67-26.98) | 0.44 | 26.13 | - | - | 0.65 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, idle | 512 | 256 | 4 | 26.52 (26.26-26.87) | 0.39 | 26.32 | - | - | 0.62 | 0 | 0.0 | 0.0 | 0 | 0.0 | 0 | 2 |
| small, 200k | 512 | 32 | 4 | 23.91 (23.04-24.52) | 16.56 | 23.66 | 1.07 (1.06-1.08) | 1.44 | 0.47 | 528 | 35.8 | 3.6 | 13 | 2.2 | 296 | 6 |
| small, 200k | 512 | 64 | 4 | 23.76 (23.24-24.23) | 16.87 | 23.52 | 1.07 (1.06-1.07) | 1.17 | 0.47 | 501 | 57.2 | 3.3 | 18 | 5.2 | 256 | 6 |
| small, 200k | 512 | 128 | 4 | 23.93 (23.33-24.34) | 17.07 | 23.70 | 1.06 (1.05-1.08) | 1.14 | 0.46 | 478 | 87.2 | 3.7 | 15 | 3.0 | 278 | 6 |
| small, 200k | 2048 | 128 | 4 | 23.86 (23.63-24.13) | 16.61 | 23.65 | 1.07 (1.06-1.08) | 1.20 | 0.46 | 2103 | 82.8 | 3.6 | 31 | 4.0 | 1003 | 6 |
| small, 200k | 512 | 256 | 4 | 24.13 (23.73-24.54) | 16.71 | 23.89 | 1.07 (1.07-1.08) | 1.27 | 0.46 | 380 | 159.5 | 4.2 | 25 | 3.2 | 282 | 6 |
| mixed, 50k, 20% hot keys | 512 | 32 | 4 | 18.01 (17.84-18.14) | 7.48 | 15.46 | 0.55 (0.38-0.75) | 0.82 | 0.52 | 88 | 4.8 | 2.3 | 6 | 1.5 | 7 | 508 |
| mixed, 50k, 20% hot keys | 512 | 64 | 4 | 17.32 (15.76-18.13) | 6.72 | 15.04 | 0.65 (0.49-0.78) | 0.88 | 0.53 | 76 | 5.8 | 2.3 | 16 | 2.5 | 7 | 504 |
| mixed, 50k, 20% hot keys | 512 | 128 | 4 | 17.52 (17.23-17.84) | 7.36 | 14.91 | 0.54 (0.42-0.76) | 0.81 | 0.48 | 76 | 17.2 | 2.5 | 7 | 1.5 | 6 | 506 |
| mixed, 50k, 20% hot keys | 2048 | 128 | 4 | 18.27 (18.02-18.62) | 8.03 | 15.40 | 0.48 (0.39-0.56) | 0.76 | 0.43 | 367 | 18.8 | 2.8 | 20 | 1.0 | 27 | 509 |
| mixed, 50k, 20% hot keys | 512 | 256 | 4 | 17.69 (16.95-18.84) | 7.36 | 14.88 | 0.58 (0.52-0.65) | 0.85 | 0.52 | 63 | 23.2 | 2.9 | 22 | 1.2 | 7 | 506 |

- **The number of waiting writes follows the batch:** 36, 57, 87, 160 per save on small at 200k and
  5, 6, 17, 23 with hot keys for batches of 32, 64, 128, 256. A wait stays 2 to 4 us.
- **Nothing else moves:** idle saves 26.4 to 27.2 s (the 27.2 of 512/128 has the widest range, 26.1
  to 27.8), 23.8 to 24.1 s at 200k with load p99 1.06 to 1.07 ms, 17.3 to 18.3 s with hot keys.
  Announcing every 32 buckets instead of every 256 costs the scan nothing that shows.
- **512/128 against 2048/128 in one pass:** the same waits (87 against 83, 17 against 19), a
  quarter of the pullbacks (478 against 2,103, 76 against 367) and of the retained peak.

**A4. Max-rate stress at each batch** (window 512; as A2):

| dataset | window | batch | runs | saves ok | SETs/s k | pullbacks/save | waits/save | waits per M SETs | wait mean us | wait total ms/save | wait max us | waits 0.1-1 ms | waits >=1 ms | thread stalls/save | stall ms/save | SET p99 / p99.9 / p99.99 us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | 512 | 32 | 2 | 80/80 | 748 | 602 | 54 | 98 | 1.9 | 0.1 | 79 | 0 | 0 | 175 | 31 | 2 / 6 / 13-16 |
| 1M keys x 64 B | 512 | 64 | 2 | 80/80 | 748 | 571 | 79 | 145 | 1.9 | 0.1 | 123 | 3 | 0 | 176 | 31 | 2 / 6 / 13-14 |
| 1M keys x 64 B | 512 | 128 | 2 | 80/80 | 747 | 525 | 128 | 236 | 1.9 | 0.2 | 59 | 0 | 0 | 174 | 31 | 2 / 6 / 13-14 |
| 1M keys x 64 B | 512 | 256 | 2 | 80/80 | 745 | 418 | 232 | 430 | 1.8 | 0.4 | 66 | 0 | 0 | 178 | 32 | 2 / 6 / 13 |
| 500k keys x 4000 B | 512 | 32 | 2 | 60/60 | 228 | 1444 | 110 | 211 | 17.8 | 1.9 | 395 | 132 | 0 | 68 | 22 | 11 / 24 / 68 |
| 500k keys x 4000 B | 512 | 64 | 2 | 60/60 | 229 | 1387 | 165 | 317 | 18.6 | 3.1 | 413 | 259 | 0 | 68 | 22 | 12 / 23 / 69 |
| 500k keys x 4000 B | 512 | 128 | 2 | 60/60 | 228 | 1293 | 265 | 511 | 19.9 | 5.3 | 467 | 496 | 0 | 65 | 21 | 11 / 22 / 69 |
| 500k keys x 4000 B | 512 | 256 | 2 | 60/60 | 228 | 1087 | 469 | 904 | 20.7 | 9.7 | 455 | 965 | 0 | 62 | 20 | 11-12 / 23-24 / 71-72 |

- **Waits follow the claim** (the batch plus the 16 buckets of prefetch lookahead announced with
  it): 54, 79, 128, 232 per save on 64 B values and 110, 165, 265, 469 on 4000 B, that is 0.85 to
  1.1 and 1.7 to 2.3 waits per claimed bucket. The time writers spend waiting per save falls from
  9.7 ms (256) to 1.9 ms (32) on 4000 B values.
- **No cost found:** throughput (745k to 748k and 228k to 229k SETs/s) and the SET percentiles up
  to p99.99 are equal at every batch. The thread stalls 68 times (22 ms) per save at 32 and 64
  against 62 to 65 times (20 to 21 ms) at 128 and 256 on 4000 B values.

**Decision: window 512, batch 32** (`HYBSNAP_WINDOW_BUCKETS_DEFAULT`, `HYBSNAP_SCAN_BATCH`), a
quarter of both, which is about what they were in keys before the merge (about 2,300 and 150 keys).
A larger window buys nothing measured and costs a little under max-rate writes of large values; a
smaller batch removes waits in proportion and costs nothing measured. 256 reads slightly better
than 512 in A2 but is where the thread starts to reach the edge in the hot-keys cell. With the new
defaults: the C unit tests (166), `unit/hybrid_snapshot` (97) and `unit/hybrid_snapshot_review` (9)
pass on the laptop build.

**Not measured in part A:** a batch under 32 and the lookahead of 16 (about a third of the claim at
batch 32); long write sections (a script, EXEC) at the new window (`longscript.sh` not rerun);
cluster mode, where a window spans many small dicts; one core; more than 4 repetitions per cell
and 2 stress runs per config.

### Part B: hybrid (window 512, batch 32) against stock and Valkey forkless, 8 cores

`run169.sh h2h hybrid-w512b32`: three datasets, idle and under writes, 6 repetitions per cell, the
config order rotated per repetition. All 162 rows are `ok` and every Valkey save reports
`rdb_last_bgsave_type=forkless`. Cells are means over the 6; "worst" is the largest of the 6.

- Extra memory = the parent's growth plus the child's private dirty pages, at their peak.
- CPU seconds cover the save's duration; the main thread's include the commands it served.
- Writes are spread over the value classes by the bytes each holds: on mixed 56% go to the 9 KB
  hashes, on mixed1m 59% to the 24 hashes of 1M fields, on small 63% to strings and 37% to the
  listpack hashes.
- "stalled s" = seconds of the save in which the load ran under 90% of its target rate.

| dataset | rate | config | n | save s (range) | fork ms | extra memory MB, mean (max) | main CPU s | threads CPU s | child CPU s | PING p99 ms | PING max ms, mean (worst) | load p99 ms (range) | load p99.9 ms | load max ms, mean (worst) | achieved writes/s | stalled s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | 0 | stock | 6 | 30.3 (28.2-32.5) | 33.1 | 1 (1) | 0.5 | 0.0 | 30.2 | 0.64 | 31.8 (32.6) | - | - | - | - | - |
| mixed | 0 | hybrid | 6 | 17.2 (15.8-17.9) | 18.8 | 7 (8) | 0.3 | 14.7 | 17.0 | 0.65 | 17.6 (18.4) | - | - | - | - | - |
| mixed | 0 | Valkey forkless | 6 | 42.1 (40.0-44.1) | 0.0 | 1 (1) | 12.9 | 39.4 | 0.0 | 1.58 | 5.0 (9.5) | - | - | - | - | - |
| mixed | 50,000 | stock | 6 | 30.4 (28.5-33.5) | 36.7 | 3040 (3114) | 12.7 | 0.0 | 30.3 | 0.42 | 35.2 (36.7) | 0.42 (0.28-0.53) | 0.74 | 38.7 (39.0) | 49983 (100%) | 0.0 |
| mixed | 50,000 | hybrid | 6 | 17.7 (17.3-18.3) | 20.2 | 1238 (1262) | 8.0 | 15.2 | 17.6 | 0.51 | 18.2 (19.2) | 0.54 (0.39-0.77) | 0.83 | 22.4 (23.8) | 49991 (100%) | 0.0 |
| mixed | 50,000 | Valkey forkless | 6 | 45.3 (43.8-48.2) | 0.0 | 15 (16) | 26.4 | 41.6 | 0.0 | 1.36 | 3.2 (6.8) | 11.70 (10.75-12.97) | 15.24 | 18.3 (18.9) | 46912 (94%) | 13.5 |
| mixed | 200,000 | stock | 6 | 31.9 (28.7-33.4) | 41.6 | 3395 (3409) | 20.8 | 0.0 | 31.8 | 0.42 | 41.3 (43.1) | 1.51 (1.25-1.63) | 1.83 | 44.5 (44.8) | 196079 (98%) | 3.0 |
| mixed | 200,000 | hybrid | 6 | 18.0 (17.5-18.3) | 22.4 | 1794 (1796) | 13.8 | 14.6 | 17.6 | 0.64 | 22.1 (23.8) | 1.62 (1.34-2.00) | 2.04 | 26.6 (28.0) | 196299 (98%) | 2.2 |
| mixed | 200,000 | Valkey forkless | 6 | 46.4 (45.5-47.3) | 0.0 | 54 (54) | 39.1 | 43.0 | 0.0 | 1.40 | 6.8 (9.4) | 7.60 (7.30-8.51) | 8.84 | 8147.6 (9319.6) | 161855 (81%) | 44.0 |
| mixed, 20% hot keys | 50,000 | stock | 6 | 32.3 (30.8-34.2) | 36.3 | 2020 (2041) | 13.0 | 0.0 | 32.2 | 0.41 | 35.9 (37.5) | 0.42 (0.27-0.66) | 0.71 | 38.4 (39.3) | 49983 (100%) | 0.0 |
| mixed, 20% hot keys | 50,000 | hybrid | 6 | 17.0 (15.6-17.8) | 19.7 | 503 (506) | 7.1 | 15.5 | 16.9 | 0.52 | 18.1 (21.3) | 0.58 (0.41-0.74) | 0.84 | 21.9 (23.2) | 49991 (100%) | 0.0 |
| mixed, 20% hot keys | 50,000 | Valkey forkless | 6 | 44.6 (40.8-46.1) | 0.0 | 14 (15) | 28.0 | 43.0 | 0.0 | 0.82 | 3.3 (6.8) | 1.08 (0.97-1.21) | 13.92 | 17.3 (18.0) | 49247 (98%) | 2.8 |
| mixed1m | 0 | stock | 6 | 37.6 (33.5-39.7) | 31.6 | 1 (1) | 0.7 | 0.0 | 37.5 | 0.66 | 30.5 (31.9) | - | - | - | - | - |
| mixed1m | 0 | hybrid | 6 | 24.1 (23.6-24.5) | 16.4 | 105 (128) | 0.4 | 14.2 | 23.0 | 0.65 | 15.1 (16.4) | - | - | - | - | - |
| mixed1m | 0 | Valkey forkless | 6 | 55.7 (52.9-58.0) | 0.0 | 0 (1) | 12.7 | 46.6 | 0.0 | 1.78 | 2.4 (2.6) | - | - | - | - | - |
| mixed1m | 50,000 | stock | 6 | 38.2 (33.6-40.0) | 34.3 | 3211 (3238) | 15.5 | 0.0 | 38.1 | 0.40 | 32.5 (34.9) | 0.41 (0.31-0.47) | 0.71 | 36.0 (36.5) | 49986 (100%) | 0.0 |
| mixed1m | 50,000 | hybrid | 6 | 23.7 (21.7-24.7) | 17.6 | 1466 (1507) | 10.1 | 14.6 | 23.1 | 0.52 | 17.4 (18.9) | 0.55 (0.44-0.73) | 0.81 | 20.6 (23.8) | 49996 (100%) | 0.0 |
| mixed1m | 50,000 | Valkey forkless | 6 | 50.7 (48.0-54.4) | 0.0 | 8 (8) | 21.1 | 47.3 | 0.0 | 1.43 | 1.9 (2.1) | 1.56 (1.50-1.71) | 1.98 | 22818.5 (25726.2) | 38806 (78%) | 10.5 |
| small | 0 | stock | 6 | 27.5 (25.4-29.3) | 28.7 | 1 (1) | 0.5 | 0.0 | 27.4 | 0.64 | 27.1 (28.6) | - | - | - | - | - |
| small | 0 | hybrid | 6 | 26.5 (25.6-27.0) | 1.5 | 2 (2) | 0.4 | 26.3 | 2.4 | 0.64 | 1.4 (2.1) | - | - | - | - | - |
| small | 0 | Valkey forkless | 6 | 37.0 (36.1-38.4) | 0.0 | 0 (1) | 12.7 | 35.8 | 0.0 | 1.66 | 6.2 (7.5) | - | - | - | - | - |
| small | 50,000 | stock | 6 | 28.6 (26.6-30.1) | 31.8 | 3128 (3173) | 12.5 | 0.0 | 28.5 | 0.43 | 29.5 (30.5) | 0.39 (0.29-0.45) | 0.65 | 33.7 (34.0) | 49984 (100%) | 0.0 |
| small | 50,000 | hybrid | 6 | 25.9 (25.1-26.7) | 1.5 | 4 (5) | 11.5 | 25.7 | 2.4 | 0.45 | 1.1 (1.7) | 0.38 (0.36-0.41) | 0.73 | 6.3 (16.9) | 49999 (100%) | 0.0 |
| small | 50,000 | Valkey forkless | 6 | 41.8 (40.2-43.2) | 0.0 | 21 (21) | 28.4 | 41.5 | 0.0 | 1.06 | 2.1 (3.1) | 1.27 (1.08-1.64) | 1.60 | 4.9 (5.0) | 49999 (100%) | 0.0 |
| small | 200,000 | stock | 6 | 28.8 (28.1-29.6) | 36.1 | 3623 (3624) | 15.9 | -0.0 | 28.6 | 0.45 | 34.1 (35.8) | 1.11 (1.07-1.17) | 1.55 | 38.6 (39.5) | 193704 (97%) | 0.5 |
| small | 200,000 | hybrid | 6 | 23.8 (23.4-24.2) | 1.5 | 6 (6) | 16.6 | 23.6 | 2.2 | 0.46 | 1.1 (1.3) | 1.09 (1.05-1.22) | 1.25 | 4.5 (5.5) | 193955 (97%) | 0.0 |
| small | 200,000 | Valkey forkless | 6 | 44.0 (42.7-45.1) | 0.0 | 90 (90) | 40.5 | 43.7 | 0.0 | 1.29 | 11.7 (12.6) | 2.00 (1.92-2.08) | 2.80 | 16.4 (16.7) | 195600 (98%) | 7.7 |

- **Save time.** Hybrid takes 0.53 to 0.64 of stock's time on mixed and mixed1m (17.0 to 18.0 s
  against 30.3 to 32.3 s, 23.7 to 24.1 s against 37.6 to 38.2 s) and 0.83 to 0.96 on small (23.8
  to 26.5 s against 27.5 to 28.8 s). Valkey forkless takes 37 to 56 s: hybrid is 0.38 to 0.47 of
  it on mixed and mixed1m, 0.54 to 0.72 on small.
- **Memory under writes.** Stock: 2.0 to 3.6 GB, the copy-on-write of most of the dataset. Hybrid:
  4 to 6 MB on small; on mixed and mixed1m 0.5 to 1.8 GB, 25% to 53% of stock, which is the
  child's copy-on-write of the hashes above the cap. Valkey forkless: 8 to 90 MB in every cell. On
  small hybrid is under Valkey (4 and 6 MB against 21 and 90 MB). Idle: 0 to 7 MB for all three,
  except hybrid on mixed1m, 105 MB: the scan thread's output queued for the child (peak 85 MB,
  bound `hybrid-snapshot-max-queued-bytes` 100 MB).
- **The fork stall.** Stock's fork takes 29 to 42 ms and is its worst latency in every cell (PING
  max 27 to 41 ms, write max 34 to 45 ms). Hybrid: 1.5 ms on small (PING max 1.1 to 1.4 ms, write
  max 4.5 and 6.3 ms, one repetition 16.9 ms) and 16 to 22 ms on mixed and mixed1m (PING max 15
  to 22 ms, write max 21 to 27 ms). Valkey has no fork: PING max 1.9 to 11.7 ms.
- **Latency below the max.** Hybrid's write p99 equals stock's on small (0.38 against 0.39 ms at
  50k, 1.09 against 1.11 ms at 200k) and is 0.1 to 0.16 ms above it on mixed and mixed1m (0.54 to
  0.58 against 0.41 to 0.42 ms at 50k, 1.62 against 1.51 ms at 200k; the ranges overlap). PING p99
  is 0.40 to 0.66 ms for both. Valkey's PING p99 is 0.8 to 1.8 ms in every cell, idle included,
  and its write p99 is 1.1 to 2.0 ms where it holds the rate.
- **Valkey forkless does not hold the write rate on values it cannot clone.** It reaches 94% of
  50k on mixed (write p99 11.7 ms), 81% of 200k on mixed (under the target for the whole save,
  worst write 6.7 to 9.3 s) and 78% of 50k on mixed1m, where the worst write is 20.6 to 25.7 s in
  all six repetitions. PING max stays under 2.2 ms there: clients are blocked (16 at the peak; 12
  and 19 on mixed), the server is not. Its source at this commit (`bgiteration.c`, `addEarlyIterationKey`,
  `tryCloneDbEntry`) queues a key that is written before the save reached it ahead of the others,
  clones the value only if it is a string of at most 512 bytes (pool 1 MB) and otherwise blocks
  the writer until the thread has serialized the key. With 20% hot keys it reaches 98%. On small
  all three reach the target (97% to 100%). Stock and hybrid reach 97% to 100% in every cell.
- **CPU.** Main thread, threads and child together: idle 27.9 to 38.1 s stock, 29.1 to 37.6 s
  hybrid, 48.4 to 59.3 s Valkey; under writes 41.0 to 53.6 s, 39.5 to 47.8 s and 67.9 to 84.2 s.
  Valkey's main thread works 12.7 to 12.9 s per idle save (0.02 s per second of save for the
  other two) and is 84% to 92% busy at 200k.
- **Hybrid's main thread serializes the keys it writes ahead of the scan**
  (`hybrid_snapshot_save_main_keys`): 2.15M of the 18.9M keys on small at 200k, 0.87M on mixed.
  That is why it is busier than stock's at 200k (0.70 against 0.55 and 0.77 against 0.65 CPU-s
  per second of save; equal within 0.03 at 50k) and why the save gets shorter under load on small
  (26.5 s idle, 23.8 s at 200k).
- **The window at the new defaults in these cells:** 5 to 36 waiting writes per save, 12 to 134 us
  of waiting per save in total, worst single wait 346 us (mixed1m, 50k); the thread stalls at the
  window's edge 0 to 5 times per save, under 0.5 ms in total.

**Not covered in part B:** one instance; Valkey at one commit and its defaults; the byte-weighted
write mix sends most writes on mixed and mixed1m to values Valkey cannot clone, its least
favourable case, and no cell writes only small strings on a mixed dataset; RDB formats and loaded
sizes differ (Valkey 3.78 to 3.97 GB, Redis 3.85 to 4.09 GB); no replication.

### Part B1: the same three on one core

`run169.sh h2h1 hybrid-w512b32`: the server, its threads and its child share vCPU 0
(`SERVER_CPUS=0`); the load keeps its 8 vCPUs. mixed, mixed1m and small, idle and at 20k and 50k
writes/s, 3 repetitions per cell (mixed1m ran afterwards: `run169.sh h2h1 hybrid-w512b32 mixed1m:16`).
All 81 rows are `ok` and every Valkey save is forkless. Columns as part B.

| dataset | rate | config | n | save s (range) | fork ms | extra memory MB, mean (max) | main CPU s | threads CPU s | child CPU s | PING p99 ms | PING max ms, mean (worst) | load p99 ms (range) | load p99.9 ms | load max ms, mean (worst) | achieved writes/s | stalled s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed | 0 | stock | 3 | 31.5 (31.2-31.8) | 33.5 | 1 (1) | 0.3 | 0.0 | 31.1 | 1.61 | 32.5 (32.6) | - | - | - | - | - |
| mixed | 0 | hybrid | 3 | 32.3 (31.5-33.0) | 18.6 | 6 (7) | 0.3 | 15.2 | 16.8 | 3.09 | 17.8 (18.0) | - | - | - | - | - |
| mixed | 0 | Valkey forkless | 3 | 49.4 (48.0-50.2) | 0.0 | 1 (1) | 10.8 | 37.7 | 0.0 | 3.75 | 6.9 (7.8) | - | - | - | - | - |
| mixed | 20,000 | stock | 3 | 37.6 (37.3-38.1) | 35.1 | 2362 (2379) | 5.5 | 0.0 | 32.2 | 3.26 | 31.7 (33.1) | 3.02 (3.00-3.05) | 4.08 | 36.2 (36.6) | 19994 (100%) | 0.0 |
| mixed | 20,000 | hybrid | 3 | 37.4 (36.6-38.4) | 19.6 | 1128 (1143) | 5.0 | 15.0 | 17.4 | 5.09 | 54.4 (124.6) | 4.78 (4.77-4.80) | 6.20 | 55.7 (124.7) | 19986 (100%) | 0.3 |
| mixed | 20,000 | Valkey forkless | 3 | 55.6 (55.4-55.8) | 0.0 | 8 (8) | 16.0 | 38.7 | 0.0 | 2.83 | 5.6 (6.5) | 12.26 (12.06-12.51) | 17.54 | 23.2 (24.0) | 17582 (88%) | 31.3 |
| mixed | 50,000 | stock | 3 | 47.1 (46.3-47.4) | 38.2 | 3274 (3281) | 14.9 | 0.0 | 32.3 | 3.73 | 38.5 (41.3) | 3.63 (3.61-3.66) | 4.74 | 39.7 (42.0) | 49981 (100%) | 0.0 |
| mixed | 50,000 | hybrid | 3 | 43.0 (42.6-43.3) | 19.8 | 1699 (1702) | 11.2 | 14.8 | 17.3 | 5.13 | 18.4 (19.5) | 5.34 (5.28-5.42) | 6.82 | 22.3 (23.5) | 49991 (100%) | 0.0 |
| mixed | 50,000 | Valkey forkless | 3 | 59.6 (58.5-60.8) | 0.0 | 16 (17) | 20.9 | 38.6 | 0.0 | 4.09 | 5.1 (5.2) | 19.75 (19.66-19.84) | 22.99 | 30.1 (32.6) | 43271 (87%) | 30.7 |
| mixed1m | 0 | stock | 3 | 39.1 (37.9-40.4) | 36.1 | 1 (1) | 0.4 | 0.0 | 38.6 | 1.70 | 36.9 (40.6) | - | - | - | - | - |
| mixed1m | 0 | hybrid | 3 | 38.3 (37.6-38.7) | 19.1 | 104 (120) | 0.4 | 14.8 | 23.0 | 2.96 | 18.2 (18.9) | - | - | - | - | - |
| mixed1m | 0 | Valkey forkless | 3 | 60.4 (59.2-61.5) | 0.0 | 1 (1) | 10.8 | 45.2 | 0.0 | 3.37 | 7.8 (13.5) | - | - | - | - | - |
| mixed1m | 20,000 | stock | 3 | 44.0 (43.6-44.6) | 37.4 | 2532 (2547) | 6.1 | 0.0 | 38.0 | 3.27 | 37.5 (42.4) | 3.06 (3.03-3.08) | 4.06 | 39.7 (42.3) | 19994 (100%) | 0.0 |
| mixed1m | 20,000 | hybrid | 3 | 44.4 (42.7-45.9) | 19.7 | 1270 (1289) | 5.6 | 14.9 | 24.0 | 4.74 | 19.1 (19.4) | 4.41 (4.24-4.51) | 5.87 | 21.0 (21.2) | 19999 (100%) | 0.0 |
| mixed1m | 20,000 | Valkey forkless | 3 | 57.9 (56.4-59.1) | 0.0 | 4 (4) | 13.3 | 44.7 | 0.0 | 2.65 | 7.3 (13.4) | 4.83 (4.64-4.94) | 6.42 | 24037.7 (25183.3) | 15318 (77%) | 9.0 |
| mixed1m | 50,000 | stock | 3 | 56.9 (56.2-57.5) | 38.6 | 3363 (3365) | 17.7 | 0.0 | 39.4 | 3.75 | 36.9 (38.2) | 3.67 (3.64-3.69) | 4.65 | 40.4 (40.6) | 49982 (100%) | 0.0 |
| mixed1m | 50,000 | hybrid | 3 | 51.8 (51.1-52.7) | 20.3 | 1795 (1798) | 13.7 | 14.9 | 23.4 | 5.06 | 21.1 (22.4) | 5.21 (5.18-5.25) | 6.50 | 23.0 (24.8) | 49993 (100%) | 0.0 |
| mixed1m | 50,000 | Valkey forkless | 3 | 61.3 (60.2-62.2) | 0.0 | 9 (9) | 16.7 | 44.9 | 0.0 | 4.03 | 4.9 (5.0) | 4.57 (4.42-4.74) | 8.05 | 24240.2 (25026.9) | 38540 (77%) | 10.3 |
| small | 0 | stock | 3 | 28.8 (28.3-29.2) | 28.7 | 1 (1) | 0.3 | 0.0 | 28.5 | 1.80 | 27.5 (28.6) | - | - | - | - | - |
| small | 0 | hybrid | 3 | 28.2 (27.7-28.9) | 1.5 | 0 (0) | 0.2 | 26.5 | 1.4 | 0.81 | 3.7 (3.8) | - | - | - | - | - |
| small | 0 | Valkey forkless | 3 | 47.3 (47.0-47.7) | 0.0 | 1 (1) | 10.8 | 36.1 | 0.0 | 3.58 | 7.9 (8.9) | - | - | - | - | - |
| small | 20,000 | stock | 3 | 33.0 (32.4-33.5) | 31.9 | 2312 (2330) | 4.2 | -0.0 | 28.8 | 3.31 | 31.0 (34.9) | 2.39 (2.37-2.43) | 4.11 | 33.0 (36.8) | 19993 (100%) | 0.0 |
| small | 20,000 | hybrid | 3 | 31.7 (30.9-32.2) | 1.5 | 3 (3) | 3.8 | 26.4 | 1.5 | 2.98 | 4.4 (4.6) | 2.05 (2.03-2.09) | 3.91 | 6.2 (7.6) | 19999 (100%) | 0.0 |
| small | 20,000 | Valkey forkless | 3 | 54.1 (53.8-54.5) | 0.0 | 7 (7) | 16.2 | 37.0 | 0.0 | 2.96 | 3.5 (3.6) | 9.69 (9.57-9.87) | 12.80 | 20.0 (21.6) | 18684 (93%) | 30.3 |
| small | 50,000 | stock | 3 | 41.9 (41.6-42.2) | 36.3 | 3408 (3413) | 13.1 | 0.0 | 29.1 | 3.67 | 34.6 (35.0) | 3.53 (3.50-3.56) | 4.67 | 38.4 (38.6) | 49979 (100%) | 0.0 |
| small | 50,000 | hybrid | 3 | 40.8 (39.3-41.6) | 1.5 | 5 (5) | 14.2 | 25.3 | 1.5 | 3.39 | 4.3 (4.6) | 3.14 (3.13-3.15) | 4.45 | 7.1 (7.5) | 49998 (100%) | 0.0 |
| small | 50,000 | Valkey forkless | 3 | 62.9 (62.2-64.1) | 0.0 | 22 (23) | 25.3 | 37.5 | 0.0 | 3.30 | 9.3 (14.5) | 5.23 (5.18-5.26) | 9.41 | 45.2 (49.2) | 49559 (99%) | 8.0 |

- **Save time is now the CPU the save needs, and hybrid equals stock:** 0.91 to 1.03 of its time
  (mixed 32.3 / 37.4 / 43.0 s against 31.5 / 37.6 / 47.1 s, mixed1m 38.3 / 44.4 / 51.8 s against
  39.1 / 44.0 / 56.9 s, small 28.2 / 31.7 / 40.8 s against 28.8 / 33.0 / 41.9 s). The scan thread
  and the child no longer run in parallel. Valkey forkless takes 47 to 63 s; hybrid is 0.59 to
  0.85 of it.
- **Stock and hybrid hold the write rate in every cell (100%); Valkey forkless does not on mixed
  and mixed1m:** on mixed 88% of 20k and 87% of 50k, on mixed1m 77% of both with a worst write of
  23 to 25 s in every save, on small 93% of 20k and 99% of 50k. The load has 5 connections at 20k
  and 8 at 50k and a blocked writer holds its connection, which is how the lower rate is the one
  missed on small. Its write p99 is 4.6 to 19.8 ms against 2.1 to 5.3 ms for hybrid and 2.4 to
  3.7 ms for stock. On mixed1m its p99 (4.8 and 4.6 ms) is near hybrid's (4.4 and 5.2 ms):
  fewer than 0.1% of its writes are delayed there (p99.9 6 to 8 ms) and those wait for seconds.
- **Memory and the fork are as on 8 cores:** under writes stock 2.3 to 3.4 GB, hybrid 3 to 5 MB
  on small, 1.1 to 1.7 GB on mixed (48% and 52% of stock) and 1.3 to 1.8 GB on mixed1m (50% and
  53%), Valkey 4 to 22 MB. Idle on mixed1m hybrid holds 104 MB, the queue of serialized values
  (105 MB on 8 cores). Fork 29 to 39 ms stock; hybrid 1.5 ms on small, 19 to 20 ms on mixed and
  mixed1m.
- **On mixed and mixed1m, hybrid's latency below the max is worse than stock's:** the main thread
  shares the core with two busy threads of control (scan thread, child) instead of one. PING p99
  3.0 to 3.1 ms idle and 4.7 to 5.1 ms under writes against 1.6 to 1.7 and 3.3 to 3.8 ms; write
  p99 4.4 to 5.3 ms against 3.0 to 3.7 ms. The worst write is the fork in both: 21 to 25 ms
  against 36 to 42 ms (leaving out the pause below). On small, where the child has almost
  nothing to do, hybrid is ahead: PING p99 0.8 ms idle against 1.8 ms, write p99 2.05 and
  3.14 ms against 2.39 and 3.53 ms, write max 6 to 7 ms against 33 to 38 ms.
- **A write that waits for the scan thread waits for the scheduler:** 1 to 7 ms on one core (the
  thread is not running while the main thread is) against microseconds on 8 cores. 1 to 14 writes
  per save wait, 2 to 43 ms per save in total.
- **One pause of 125 ms, not explained:** hybrid, mixed, 20k, the second of three repetitions.
  The PING probe and the load both saw it (124.6 and 124.7 ms); the server's latency monitor
  recorded nothing longer than the fork (19 ms) in that save, so the main thread was not inside a
  command. The other 26 hybrid saves of this part have a PING max of 3.5 to 22.4 ms.
  **It did not recur in 8 more saves of that cell** (`run169-outlier.csv`: hybrid alone, mixed,
  20k, one core): PING max 19.5 to 33.2 ms and worst write 24.2 to 36.7 ms, every one at the
  fork (`ping_max_at_s` 0.0; fork 23 ms). So it is 1 of 35 hybrid saves on one core, and its
  place in the save is not known (the first run did not record it).

**Not covered in part B1:** 3 repetitions; no 200k cell; one instance; the window and batch were
not swept on one core.

### Part C: the dump is the dataset at the fork, at window 512 and batch 32

`wverify.sh` with both knobs set (`EXTRA_SETUP`): populate 1.44M keys (strings, hashes, lists),
`DEBUG DIGEST`, `BGSAVE`, then max-rate overwrites, deletes, appends, hash and list edits and new
keys until the save ends; the dump is loaded into a second server and the digests compared.

| mode | iterations | dumps equal to the fork instant | saves ok | pullbacks/save | waits/save (range) | wait total us/save | longest wait us | waits >= 0.1 ms |
|---|---|---|---|---|---|---|---|---|
| standalone | 8 | 8 | 8 | 789 | 81 (70-95) | 216 | 22 | 0 |
| cluster, one node owning the 16384 slots | 4 | 4 | 4 | 875 | 22 (11-27) | 46 | 7 | 0 |

- All 12 dumps equal the dataset at the fork while writes collided with the scan 800 to 900 times
  per save.
- Not covered: 12 saves of 1.4M keys, about 2 s each; no sanitizer build on this host; the
  cluster run is one node, no migration.

### Part D: the cost of plain commands, no save running

`cmdbench.sh`: stock (`ff28c55fc`), the branch with `hybrid-snapshot no` (*off*) and with
`hybrid-snapshot yes` (*on*), each loading one RDB of 12.3M keys (5.2 GB): 10M strings of 100 B,
300k strings of 8 KB, 2M listpack hashes of 8 fields x 32 B, one hash of 1M fields. The server's
main thread is alone on vCPU 0, `io-threads 1`; `redis-benchmark -c 50 --threads 6` on 8 other
vCPUs, random existing keys, so SET and HSET overwrite and GET and HGET hit. 2M requests per test
at pipeline 1, 20M at pipeline 200 (the 8 KB tests 1M and 3M). 5 repetitions, the config order
rotated; cells are medians and each "vs stock" is a ratio of medians. Instructions and cycles are
the server's (`perf stat -p`) for the test's duration, divided by the requests.

Throughput has a resolution of about 2% here: `redis-benchmark` with threads ends a test on a
250 ms timer, against tests of about 12 s. Instructions per request are the precise column.

| test | pipeline | n | stock k req/s (spread) | off vs stock | on vs stock | spread off / on | stock p50 / p99 ms | off p50 / p99 | on p50 / p99 | stock instr/req | off vs stock | on vs stock | stock cycles/req | off vs stock | on vs stock |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| get100 | 1 | 5/5/5 | 167 (2.0%) | -2.0% | +0.0% | 2.1% / 2.0% | 0.279 / 0.575 | 0.279 / 0.583 | 0.279 / 0.575 | 19936 | -0.0% | -0.0% | 21351 | +0.4% | -0.9% |
| set100 | 1 | 5/5/5 | 163 (2.0%) | +0.0% | -3.9% | 0.0% / 2.0% | 0.287 / 0.591 | 0.287 / 0.583 | 0.295 / 0.607 | 21139 | +0.4% | +3.8% | 21745 | -0.4% | +2.4% |
| get8k | 1 | 5/5/5 | 118 (2.9%) | +0.0% | +0.0% | 0.0% / 0.0% | 0.399 / 0.815 | 0.399 / 0.807 | 0.399 / 0.815 | 22439 | -0.1% | -0.0% | 29860 | -0.1% | +0.3% |
| set8k | 1 | 5/5/5 | 108 (0.0%) | +0.0% | +0.0% | 0.0% / 0.0% | 0.431 / 0.879 | 0.431 / 0.879 | 0.431 / 0.879 | 22840 | +0.3% | +1.0% | 32437 | +0.4% | +0.8% |
| hget_small | 1 | 5/5/5 | 163 (2.0%) | -2.0% | +0.0% | 2.0% / 0.0% | 0.287 / 0.591 | 0.287 / 0.591 | 0.287 / 0.591 | 20964 | -0.1% | -0.1% | 21765 | +0.2% | -0.1% |
| hset_small | 1 | 5/5/5 | 157 (2.0%) | +2.0% | +0.0% | 2.0% / 2.0% | 0.295 / 0.607 | 0.287 / 0.599 | 0.295 / 0.607 | 21884 | +0.3% | +0.3% | 22373 | -0.7% | -0.0% |
| hget_big | 1 | 5/5/5 | 178 (0.0%) | +0.0% | +0.0% | 0.0% / 0.0% | 0.255 / 0.535 | 0.255 / 0.535 | 0.255 / 0.535 | 20756 | -0.1% | -0.1% | 19709 | -0.2% | -0.5% |
| hset_big | 1 | 5/5/5 | 178 (2.2%) | -2.2% | -2.2% | 0.0% / 2.2% | 0.263 / 0.543 | 0.263 / 0.543 | 0.263 / 0.543 | 21735 | +0.3% | +0.3% | 19978 | +0.6% | +0.7% |
| get100 | 200 | 5/5/5 | 1598 (0.1%) | +0.0% | +2.0% | 0.1% / 2.0% | 5.559 / 6.447 | 5.527 / 6.447 | 5.431 / 6.359 | 4505 | -0.1% | -0.2% | 2186 | +0.4% | -0.9% |
| set100 | 200 | 5/5/5 | 1630 (2.0%) | -3.9% | -17.0% | 3.9% / 4.9% | 3.807 / 4.831 | 3.895 / 4.943 | 4.679 / 6.023 | 5838 | +1.3% | +13.3% | 2172 | +2.7% | +20.8% |
| get8k | 200 | 5/5/5 | 169 (10.3%) | +6.0% | +2.9% | 2.9% / 7.3% | 19.903 / 38.175 | 14.431 / 36.415 | 13.983 / 33.951 | 19021 | -11.0% | -6.7% | 21018 | -5.6% | -3.4% |
| set8k | 200 | 5/5/5 | 285 (2.5%) | +2.4% | -2.4% | 2.4% / 2.3% | 1.343 / 1.639 | 1.367 / 1.639 | 1.439 / 1.767 | 10195 | -0.2% | +1.0% | 12200 | -1.0% | +3.8% |
| hget_small | 200 | 5/5/5 | 1566 (2.0%) | -1.9% | -0.0% | 2.0% / 1.9% | 5.855 / 6.503 | 5.863 / 6.487 | 5.767 / 6.479 | 5399 | -0.4% | -0.5% | 2244 | +1.6% | +1.3% |
| hset_small | 200 | 5/5/5 | 1228 (1.5%) | -3.0% | -3.0% | 1.5% / 1.5% | 7.647 / 8.383 | 7.839 / 8.575 | 7.823 / 8.487 | 6430 | +1.0% | +1.0% | 2895 | +2.6% | +2.1% |
| hget_big | 200 | 5/5/5 | 1507 (1.9%) | -1.9% | -0.0% | 1.9% / 1.9% | 6.055 / 6.767 | 6.183 / 6.919 | 6.071 / 6.847 | 5153 | +0.9% | -0.5% | 2316 | +3.3% | +2.0% |
| hset_big | 200 | 5/5/5 | 1377 (3.4%) | -3.3% | -3.3% | 3.3% / 6.7% | 6.711 / 7.423 | 6.975 / 7.727 | 6.799 / 7.575 | 6253 | +2.2% | +1.1% | 2568 | +3.3% | +2.6% |

| config | n | keys | used_memory MB | RSS MB | allocator frag MB | allocator rss MB |
|---|---|---|---|---|---|---|
| up | 5 | 12300001 | 5315 | 5365 | 0 | 48 |
| off | 5 | 12300001 | 5315 | 5365 | 0 | 48 |
| on | 5 | 12300001 | 5315 | 5365 | 0 | 50 |

- **Reads cost the same.** GET and HGET, small and big: instructions per request -0.5% to +0.9%
  off and on, throughput within one resolution step, p50 and p99 at pipeline 1 identical.
- **Compiled in but off, writes cost 0.3% to 2.2% more instructions** (SET 100 B +1.3%, HSET
  +1.0% and +2.2% at pipeline 200; +0.3% to +0.4% at pipeline 1) and up to 3.3% more cycles.
  Throughput at pipeline 200 reads 3% to 4% lower, one to two resolution steps.
- **On, SET of a 100 B string is the one command that stands out:** +13.3% instructions and +20.8%
  cycles per request, -17% throughput at pipeline 200; +3.8% instructions and -3.9% throughput at
  pipeline 1, p50 0.295 against 0.287 ms. The other writes are as with the feature off (HSET
  +1.0% to +1.1% instructions, SET 8 KB +1.0%; an 8 KB value is over the small-value limit and
  stays in the default heap).
- **Why (a profile of the three under SET at pipeline 200, `prof169.sh`):** stock keeps the buffer
  the argument was parsed into as the stored value. With the feature on the value has to be in
  the arena, so `_hybsnapEnsureValueArena` allocates there, copies and frees the original. Of the
  783 extra instructions per SET, `je_mallocx` is 163, `je_malloc_usable_size` 163 and
  `je_sdallocx_default` 122. Of the 508 extra cycles, `je_malloc_usable_size` alone is 351: the
  arena path asks the allocator for the size of the block it just allocated
  (`hybridArenaTryAlloc`, and again in `zmalloc_hybrid_usable_slow`), a lookup of allocator
  metadata that is cold for a block taken from the arena's cache, where stock's
  `je_malloc_with_usize` returns the size with no lookup. TASK-1.70 prototypes both remedies.
- **GET of 8 KB at pipeline 200 is not a CPU measurement:** 1.6 MB of replies per batch make it
  network-bound, stock's five repetitions spread 10.3% and its instructions per request move with
  them.
- **Memory is the same:** `used_memory` 5315 MB and RSS 5365 MB for all three after the load.

**Not covered in part D:** `io-threads` above 1; values between 45 B and the limit other than
100 B; MSET, APPEND, lists, sets and sorted sets; a save running; the profile's call graphs did
not unwind through jemalloc, so the callers above are from the source.

## Run 170 (2026-12-08): SET with the feature on: computing the arena block's size and a value-argument hint for the parser (TASK-1.70), c7i.4xlarge

- **Why:** Run 169 part D: SET of a 100 B value costs +13% instructions and +21% cycles with
  `hybrid-snapshot yes`, and the profile puts 351 of the 508 extra cycles in
  `je_malloc_usable_size`. Two remedies, built as three trees from the instance's *hybrid* tree:
  - **s** (size): `hybridArenaTryAlloc()` computes the block's usable size with `je_nallocx()`
    instead of asking the allocator, `zmalloc_hybrid_usable_slow()` returns it, and
    `_hybsnapEnsureValueArena()` takes a raw string's size from its sds header.
  - **h** (hint): a command names the arguments it keeps as a string value (SET, SETNX, SETEX,
    PSETEX, GETSET, MSET, MSETNX, MSETEX); the parser builds such an argument, when it is above
    44 bytes and within the small class, in the arena, so SET keeps it with no copy.
  - **sh:** both.
- **Method:** `cmdbench.sh` as in Run 169 part D (same instance, same `base.rdb`: 12.3M keys,
  5.2 GB; one server thread on vCPU 0, `redis-benchmark` with 50 clients), no save running.
  `up` = stock `ff28c55fc`, `on` = the *hybrid* tree unchanged. 5 repetitions, the order of the
  configs rotating; medians. New test `set1k`: SET of a 1 KB value over 1M keys that are not in
  the RDB (run last: it adds them, then overwrites).
- **Files:** `run170-set.csv` (part A), `run170-all.csv` (part B),
  `run170-queue-{8core,1core,warm}.csv` and `queue170.sh` (part Q); patches and scripts in the session scratchpad
  (`S.patch`, `H.patch`, `SH.patch`, `proto170.sh`); table by `run170-table.py`. The prototype is
  the worktree `.worktrees/arg-arena` (branch `proto-arg-arena`), not committed.

### Part A: the string tests

Per config: throughput, instructions per request and cycles per request against stock, and the
spread of its repetitions' throughput.

| test | pipeline | n | up k req/s (spread) | up instr/req | up cycles/req | on: req/s, instr, cycles (spread) | s: req/s, instr, cycles (spread) | h: req/s, instr, cycles (spread) | sh: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|---|---|---|
| get100 | 1 | 5/5/5/5/5 | 163 (2.1%) | 19938 | 21367 | +2.1%, -0.0%, -0.3% (0.0%) | +2.1%, -0.0%, -0.6% (0.0%) | +2.1%, +0.0%, -1.0% (0.0%) | +2.1%, +0.1%, -1.0% (2.0%) |
| set100 | 1 | 5/5/5/5/5 | 163 (0.0%) | 21135 | 21647 | -2.0%, +3.8%, +2.6% (2.0%) | +0.0%, +3.3%, +0.7% (2.0%) | -2.0%, +3.0%, +2.4% (2.0%) | +0.0%, +2.5%, +0.1% (2.0%) |
| set1k | 1 | 5/5/5/5/5 | 154 (0.0%) | 22388 | 22965 | -3.7%, +4.4%, +2.4% (0.0%) | -3.7%, +3.9%, +1.7% (0.0%) | -3.7%, +3.2%, +1.9% (0.0%) | -3.7%, +2.8%, +1.0% (3.9%) |
| set8k | 1 | 5/5/5/5/5 | 108 (0.0%) | 22841 | 32574 | +0.0%, +1.0%, +0.4% (0.0%) | +0.0%, +0.9%, -0.2% (0.0%) | -0.0%, +1.2%, +0.8% (2.6%) | -0.0%, +1.1%, -0.2% (0.0%) |
| get100 | 200 | 5/5/5/5/5 | 1598 (2.0%) | 4505 | 2185 | +2.0%, -0.2%, -0.6% (2.0%) | +2.0%, -0.2%, -1.2% (0.0%) | -0.0%, +0.2%, +0.3% (0.0%) | -0.0%, +0.2%, +1.1% (0.0%) |
| set100 | 200 | 5/5/5/5/5 | 1630 (2.0%) | 5839 | 2174 | -16.9%, +13.7%, +20.3% (3.4%) | -7.5%, +11.8%, +8.3% (1.9%) | -15.5%, +10.6%, +17.3% (1.8%) | -7.6%, +8.8%, +7.5% (0.1%) |
| set1k | 200 | 5/5/5/5/5 | 856 (0.1%) | 7098 | 3943 | -6.7%, +12.6%, +10.4% (6.4%) | +0.0%, +11.3%, +3.8% (0.1%) | -6.7%, +8.6%, +11.5% (0.1%) | +0.0%, +7.7%, +3.5% (6.7%) |
| set8k | 200 | 5/5/5/5/5 | 299 (4.7%) | 9971 | 11868 | -7.0%, +2.9%, +7.1% (2.3%) | -2.4%, +2.8%, +2.1% (2.4%) | -7.0%, +3.1%, +6.6% (2.3%) | -2.4%, +3.7%, +1.8% (2.4%) |

- **The size computation recovers most of the cycles; the hint recovers little.** SET of 100 B
  at pipeline 200, against stock: cycles per request +20.3% as built, +8.3% with the size
  computation, +17.3% with the hint, +7.5% with both; throughput -16.9%, -7.5%, -15.5%, -7.6%.
- **What the hint adds on top of the size computation** (sh against s, pipeline 200): 3.0 to 3.6
  points fewer instructions (set100 +11.8% to +8.8%, set1k +11.3% to +7.7%), under one point of
  cycles, no change in throughput. The copy it removes is cheap next to the lookup.
- **The hint alone moves the lookups, it does not remove them:** the argument is now an arena
  block at parse time, and the same three size lookups run on it.
- **SET of 8 KB, a value over the cap, also paid a lookup:** +7.1% cycles and -7.0% throughput at
  pipeline 200 as built, +2.1% and -2.4% with the size computation (the classification read the
  allocation's size before deciding the value stays out).
- **Pipeline 1:** SET of 100 B is +2.6% cycles as built and +0.1% to +0.7% with the size
  computation; throughput moves in steps of 2%, the benchmark's resolution.
- **What is left with both, SET of 100 B at pipeline 200:** +8.8% instructions, +7.5% cycles,
  -7.6% throughput against stock. Not profiled in this run; in Run 169's profile the other
  extra instructions were in `je_mallocx` and `je_sdallocx_default`, the allocation and free
  with explicit arena flags.
- **GET is unchanged** by any of the three (within 0.3% of stock's instructions).

**Not covered in part A:** `io-threads` above 1 (the hint applies only to arguments parsed on the
main thread); the instance-side move counter did not print (`cmdbench.sh` starts the server
without `enable-debug-command`), so "no copy with the hint" rests on the laptop test; MSET and
the other hinted commands were not measured, only SET.

### Part B: the hint with the size computation on every test, feature on and off

`cmdbench.sh`, all nine tests, 3 repetitions, medians. `sh` and `on` run with
`hybrid-snapshot yes`; `shoff` and `off` are the same two builds with `hybrid-snapshot no`. No
stock config in this part.

Feature on, `sh` against `on`:

| test | pipeline | n | on k req/s (spread) | on instr/req | on cycles/req | sh: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|
| get100 | 1 | 3/3 | 167 (0.0%) | 19928 | 21223 | +0.0%, +0.1%, -0.2% (2.0%) |
| set100 | 1 | 3/3 | 157 (0.0%) | 21959 | 22321 | +4.1%, -1.4%, -2.8% (2.0%) |
| set1k | 1 | 3/3 | 148 (3.6%) | 23387 | 23638 | +0.0%, -1.7%, -1.6% (3.9%) |
| get8k | 1 | 3/3 | 118 (2.9%) | 22431 | 29997 | +0.0%, +0.0%, -0.2% (0.0%) |
| set8k | 1 | 3/3 | 108 (2.6%) | 23071 | 32672 | +0.0%, +0.1%, -0.1% (0.0%) |
| hget_small | 1 | 3/3 | 163 (2.0%) | 20938 | 21703 | +0.0%, +0.1%, +0.0% (0.0%) |
| hset_small | 1 | 3/3 | 157 (2.0%) | 21953 | 22162 | -0.0%, +0.2%, +1.0% (0.0%) |
| hget_big | 1 | 3/3 | 178 (0.0%) | 20730 | 19731 | +0.0%, +0.1%, +0.1% (0.0%) |
| hset_big | 1 | 3/3 | 174 (0.0%) | 21809 | 20070 | +0.0%, +0.1%, +0.2% (0.0%) |
| get100 | 200 | 3/3 | 1630 (2.1%) | 4497 | 2162 | -2.0%, +0.4%, +1.9% (2.0%) |
| set100 | 200 | 3/3 | 1331 (4.9%) | 6641 | 2635 | +13.2%, -4.3%, -11.8% (1.9%) |
| set1k | 200 | 3/3 | 749 (6.7%) | 7988 | 4423 | +6.6%, -4.4%, -7.3% (7.2%) |
| get8k | 200 | 3/3 | 174 (7.0%) | 17357 | 20065 | -0.0%, +4.3%, +1.6% (10.0%) |
| set8k | 200 | 3/3 | 279 (2.3%) | 10325 | 12701 | +2.4%, +1.1%, -3.3% (2.4%) |
| hget_small | 200 | 3/3 | 1536 (2.0%) | 5373 | 2260 | -0.0%, +0.5%, +0.7% (0.0%) |
| hset_small | 200 | 3/3 | 1210 (1.5%) | 6491 | 2944 | -2.9%, +0.6%, +2.0% (4.3%) |
| hget_big | 200 | 3/3 | 1479 (1.9%) | 5130 | 2355 | +1.9%, +1.9%, -1.4% (5.6%) |
| hset_big | 200 | 3/3 | 1309 (5.0%) | 6319 | 2695 | -0.0%, +1.7%, -0.5% (3.3%) |

Feature off, `shoff` against `off`:

| test | pipeline | n | off k req/s (spread) | off instr/req | off cycles/req | shoff: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|
| get100 | 1 | 3/3 | 163 (2.1%) | 19937 | 21224 | +0.0%, +0.1%, +0.3% (2.1%) |
| set100 | 1 | 3/3 | 160 (2.0%) | 21218 | 21608 | +0.0%, +0.0%, +0.2% (2.0%) |
| set1k | 1 | 3/3 | 148 (3.8%) | 22501 | 23050 | +0.0%, +0.1%, -0.1% (0.0%) |
| get8k | 1 | 3/3 | 118 (0.0%) | 22431 | 29771 | +0.0%, +0.1%, +0.1% (0.0%) |
| set8k | 1 | 3/3 | 108 (0.0%) | 22917 | 32373 | +0.0%, +0.0%, +0.3% (0.0%) |
| hget_small | 1 | 3/3 | 160 (2.0%) | 20937 | 21622 | +0.0%, +0.1%, +0.8% (0.0%) |
| hset_small | 1 | 3/3 | 157 (0.0%) | 21956 | 22160 | -0.0%, +0.1%, -0.0% (3.9%) |
| hget_big | 1 | 3/3 | 178 (0.0%) | 20735 | 19502 | +0.0%, +0.1%, +1.2% (0.0%) |
| hset_big | 1 | 3/3 | 174 (0.0%) | 21800 | 20057 | +0.0%, +0.2%, -0.0% (0.0%) |
| get100 | 200 | 3/3 | 1597 (1.9%) | 4500 | 2202 | -1.9%, +0.3%, +1.1% (4.0%) |
| set100 | 200 | 3/3 | 1566 (3.9%) | 5915 | 2216 | +0.0%, +0.3%, +0.0% (2.0%) |
| set1k | 200 | 3/3 | 856 (0.1%) | 7186 | 4001 | +0.0%, +0.2%, -0.5% (0.0%) |
| get8k | 200 | 3/3 | 171 (8.4%) | 17972 | 20551 | -0.0%, +0.5%, +0.8% (2.8%) |
| set8k | 200 | 3/3 | 285 (2.5%) | 10230 | 12204 | +0.0%, -1.0%, -0.7% (2.4%) |
| hget_small | 200 | 3/3 | 1536 (1.9%) | 5377 | 2293 | +0.0%, +0.3%, -1.1% (0.0%) |
| hset_small | 200 | 3/3 | 1174 (1.5%) | 6495 | 2967 | -0.0%, +0.3%, +1.1% (1.4%) |
| hget_big | 200 | 3/3 | 1479 (3.8%) | 5133 | 2362 | -0.0%, +0.3%, +0.7% (5.7%) |
| hset_big | 200 | 3/3 | 1331 (3.5%) | 6321 | 2623 | +0.0%, +0.3%, +1.6% (4.9%) |

- **SET gains what part A showed:** 100 B at pipeline 200 +13.2% throughput, -4.3%
  instructions, -11.8% cycles; 1 KB +6.6%, -4.4%, -7.3%.
- **Every other command pays for the hint, feature on:** instructions +0.4% on `get100` (4515
  against 4497), +0.5% on `hget_small`, +0.6% on `hset_small` (6528 against 6491), identical in
  the three repetitions: the parser resolves the command before it builds the arguments. In
  cycles `get100` is 2196 / 2203 / 2204 against 2162 / 2154 / 2172 and `hset_small`
  3028 / 2988 / 3002 against 2932 / 2950 / 2944: about +2%, the ranges do not overlap.
- **Feature off:** +0.2% to +0.3% instructions on the 100 B, 1 KB and small-hash tests (13 to
  23 per command), cycles within 1.6% and overlapping, except `hset_small` (2999 / 2992 / 3023
  against 2967 / 2959 / 2988).
- **So TASK-1.70's criterion "the other tests do not get slower" is not met** for the hint as
  prototyped: a small cost on every command, for under one point of cycles on SET beyond the
  size computation (part A).
- **`hget_big`, `hset_big` and `get8k` at pipeline 200 are not readable here:** their
  instructions per request come in steps from run to run in every build (Run 172 part D).

**Not covered in part B:** the hint without the size computation; whether the 2% of cycles on
GET and HSET is the hint's code or the layout of a different binary (instructions say 0.4% to
0.6%).

### Part Q: the scan thread's queue bound on mixed1m

Run 169 part B1 left 104 MB of extra memory on an idle mixed1m save: the scan thread's queue of
serialized values, at its bound `hybrid-snapshot-max-queued-bytes` (100 MB default). `queue170.sh`
lowers the bound to 48, 16 and 4 MB (config `hybrid-w512b32q<M>`), idle and at 50k writes/s, the
server on 8 vCPUs and on one. Build: the instance's *hybrid* tree (`on`), which does not have
TASK-1.71's two changes; they do not touch the queue. mixed1m at scale 16 (19.2M keys, 4.1 GB),
2 repetitions per row, values per repetition. All 24 rows `ok`, no save aborted.

| server | bound | idle: save s | idle: extra memory MB | 50k: save s | 50k: extra memory MB | 50k: main CPU s | 50k: write p99 ms | 50k: worst write ms |
|---|---|---|---|---|---|---|---|---|
| 8 vCPUs | 100 MB | 25.5 / 23.9 | 87 / 98 | 23.3 / 21.6 | 1446 / 1399 | 10.3 / 9.8 | 0.50 / 0.40 | 20.4 / 21.1 |
| 8 vCPUs | 48 MB | 26.0 / 23.9 | 48 / 48 | 24.9 / 24.3 | 1520 / 1510 | 11.0 / 10.6 | 0.46 / 0.48 | 21.1 / 20.5 |
| 8 vCPUs | 16 MB | 32.9 / 31.7 | 17 / 17 | 29.3 / 29.6 | 1576 / 1585 | 12.6 / 12.8 | 0.45 / 0.44 | 20.0 / 21.3 |
| 8 vCPUs | 4 MB | 35.0 / 35.0 | 6 / 6 | 36.6 / 36.8 | 1682 / 1682 | 15.5 / 13.7 | 0.53 / 0.72 | 20.1 / 20.7 |
| 1 vCPU | 100 MB | 39.2 / 38.3 | 99 / 104 | 48.7 / 55.4 | 1780 / 1809 | 13.1 / 14.8 | 5.17 / 5.27 | 20.7 / 20.3 |
| 1 vCPU | 16 MB | 38.0 / 37.7 | 24 / 24 | 49.6 / 52.2 | 1784 / 1799 | 14.1 / 16.0 | 4.18 / 4.32 | 20.0 / 20.4 |

- **Idle, 8 vCPUs:** the extra memory is the bound (87 to 98, 48, 17, 6 MB). 48 MB costs no save
  time; 16 MB and 4 MB add 7 to 10 s (the scan thread waits for the child).
- **50k writes/s, 8 vCPUs: every step down is worse.** The save is longer (22 to 23 s at
  100 MB, 37 s at 4 MB), and a longer save has more writes to absorb: extra memory 1.40 to 1.45 GB
  against 1.68 GB, main thread CPU 10 against 14 to 15 s. The memory is copy-on-write of the
  written pages (1.39 to 1.68 GB, growing with the save's length); the parent's own growth still
  follows the bound (93 to 97, 56 to 60, 16, 9 to 10 MB) but is the small part. Write p99 and the
  worst write (the fork) do not move.
- **One vCPU:** the 16 MB bound costs nothing measurable: idle saves are as long (the save is
  bound elsewhere there) with 24 MB against about 100 MB; at 50k writes/s save time and extra
  memory overlap, write p99 is 4.2 to 4.3 ms against 5.2 to 5.3 ms.
- **For reference,** stock on the same cell (8 vCPUs, 50k writes/s, one run,
  `run170-queue-warm.csv`): save 40.0 s, extra memory 3226 MB, fork 53 ms, worst write 55 ms.

**Not covered:** two repetitions; one dataset, where copy-on-write dominates the memory under
writes (a dataset of small values only was not run); no bound between 48 and 100 MB; the retained-bytes
limit (`hybrid-snapshot-max-retained-bytes`) stayed at its default and peaked at 2.1 MB.

## Run 171 (2026-12-08): placement by the value's own bytes instead of the allocation's size (TASK-1.71), before against after, c7i.4xlarge

- **Change:** `_hybsnapEnsureValueArena()` compares `hybrid-snapshot-small-max-bytes` with the sds
  length, the listpack's bytes or the intset's bytes, read from the value's header, instead of
  `zmalloc_size()` of its allocation. It removes one of the three size lookups on the SET path
  (Run 169 part D); the other two are on the arena allocation in `zmalloc.c` (variant *s* of
  Run 170).
- **Binaries:** `on` = the instance's *hybrid* tree (before); `l` = the same tree plus the change
  (`apply-L.py`, the edit of the main tree). Same instance and session as Run 170.
- **Files:** `run171-cmd.csv` (part A), `run171-save-{before,after}.csv` (part B, small only); the
  driver `chain171.sh` and `apply-L.py` are in the session scratchpad.

### Part A: plain commands, no save running

`cmdbench.sh` as in Run 170, 5 repetitions, medians; `l` against `on`.

| test | pipeline | n | on k req/s (spread) | on instr/req | on cycles/req | l: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|
| get100 | 1 | 5/5 | 167 (2.0%) | 19930 | 21225 | +0.0%, -0.0%, -0.3% (2.0%) |
| set100 | 1 | 5/5 | 160 (2.0%) | 21931 | 22244 | +0.0%, -0.2%, -0.2% (2.0%) |
| set1k | 1 | 5/5 | 148 (0.0%) | 23381 | 23525 | +0.0%, -0.2%, -0.0% (0.0%) |
| set8k | 1 | 5/5 | 108 (2.6%) | 23086 | 32821 | +0.0%, -0.3%, -0.5% (0.0%) |
| hset_small | 1 | 5/5 | 157 (2.0%) | 21951 | 22350 | +0.0%, -0.0%, -0.5% (2.0%) |
| get100 | 200 | 5/5 | 1630 (2.0%) | 4497 | 2172 | +0.0%, -0.0%, -0.3% (2.0%) |
| set100 | 200 | 5/5 | 1354 (5.0%) | 6609 | 2608 | -1.7%, -0.4%, +1.9% (6.7%) |
| set1k | 200 | 5/5 | 749 (6.7%) | 7989 | 4423 | +0.0%, -0.6%, +0.6% (6.7%) |
| set8k | 200 | 5/5 | 272 (4.5%) | 10312 | 12807 | +7.3%, -0.9%, -5.4% (4.6%) |
| hset_small | 200 | 5/5 | 1192 (1.5%) | 6493 | 2962 | +1.5%, +0.0%, -2.0% (4.6%) |

- **SET of a value that goes to the arena does not gain:** 100 B at pipeline 200 is -0.4%
  instructions and +1.9% cycles (throughput -1.7% with spreads of 5.0% and 6.7%), 1 KB is -0.6%
  and +0.6%. Against stock it stays where `on` is (Run 170: -16.9% throughput, +20.3% cycles).
  The lookup this change removes is on the parser's block, which the same connection frees and
  takes again, so its allocator metadata is in the CPU cache. The cold one is on the arena block
  the copy allocates, which is the block an old value at a random address freed.
- **SET of a value over the cap gains:** 8 KB at pipeline 200 is -5.4% cycles and +7.3%
  throughput. Such a value never enters the arena; the only lookup it paid was this one, and its
  10 KB block comes back from the cache at a random address.
- **HSET on a small hash, GET and pipeline 1 are unchanged** (within 0.5% on instructions and
  cycles at pipeline 1; hset_small at pipeline 200 +1.5% throughput, -2.0% cycles, inside its
  4.6% spread).
- **So the remedy for small values is the allocation side** (variant *s* of Run 170 computes the
  arena block's size: SET of 100 B +8.3% cycles against stock instead of +20.3%). This change is
  the part of *s* that helps values over the cap, and it makes the classification free.

**Not covered in part A:** stock was not re-run here (Run 170 part A, same session, has it; `on`
is within 0.5% of itself across the two runs on instructions and cycles); lists, sets and sorted
sets; `io-threads` above 1.

### Part B: saves under writes, small at 200k writes/s

`hybrid-w512b32` on 8 cores as in Run 169 part B, before and after alternating, 2 repetitions
each (the queue was replaced after these: Run 172 measures this change together with the
allocation side, on small and on mixed).

| build | save s | extra memory MB | main CPU s | threads CPU s | PING p99 ms | write p99 ms | write p99.9 ms | worst write ms | achieved writes/s |
|---|---|---|---|---|---|---|---|---|---|
| before | 23.7 / 23.0 | 6 / 6 | 19.5 / 15.9 | 23.5 / 22.9 | 0.46 / 0.45 | 1.06 / 1.08 | 1.18 / 1.49 | 4.3 / 4.7 | 194387 / 193375 |
| after | 21.9 / 23.4 | 6 / 6 | 15.1 / 16.4 | 21.8 / 23.2 | 0.47 / 0.47 | 1.06 / 1.06 | 1.22 / 1.28 | 4.8 / 3.7 | 193521 / 193764 |

- **No difference in either direction:** save time, memory, latency and the achieved rate overlap
  between the two builds. Two repetitions each, so only a large change would show.

## Run 172 (2026-12-08): the main tree's two changes together (TASK-1.71): placement by the value's own bytes and the arena allocation computing its usable size, c7i.4xlarge

- **Binaries:** `up` = stock `ff28c55fc`; `on` = the instance's *hybrid* tree (before); `m` = that
  tree plus both changes as they are in the main tree: `apply-L.py` (Run 171) and
  `S1-zmalloc.patch` (`hybridArenaTryAlloc()` computes the usable size with `je_nallocx()`,
  `zmalloc_hybrid_usable_slow()` returns it). No hint (Run 170's *h*). Same instance and session
  as Runs 170 and 171.
- **Files:** `run172-cmd.csv` (part A), `run172-save-{before,after}.csv` (part B),
  `run172-prof/` with `prof172.sh`, `prof172-table.py` and `prof172-incl.py` (part P),
  `run172-cmd2.csv` (part C), `run170-all.csv` and `run172-off2.csv` (part D); the driver
  `chain172.sh` is in the session scratchpad.

### Part A: the string tests, no save running

`cmdbench.sh`, 5 repetitions, medians; each config against stock.

| test | pipeline | n | up k req/s (spread) | up instr/req | up cycles/req | on: req/s, instr, cycles (spread) | m: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|---|
| get100 | 1 | 5/5/5 | 167 (2.0%) | 19942 | 21326 | +0.0%, -0.0%, -0.3% (2.0%) | +0.0%, -0.0%, -0.2% (2.0%) |
| set100 | 1 | 5/5/5 | 163 (2.0%) | 21133 | 21645 | -3.9%, +3.9%, +3.2% (0.0%) | +0.0%, +3.2%, +0.1% (2.0%) |
| set1k | 1 | 5/5/5 | 154 (3.7%) | 22388 | 22951 | -3.7%, +4.5%, +2.8% (0.0%) | -3.7%, +3.8%, +1.9% (0.0%) |
| set8k | 1 | 5/5/5 | 108 (0.0%) | 22841 | 32419 | +0.0%, +1.0%, +0.7% (0.0%) | +0.0%, +0.8%, +0.8% (0.0%) |
| get100 | 200 | 5/5/5 | 1598 (2.0%) | 4505 | 2187 | +2.0%, -0.2%, -0.6% (2.0%) | +2.0%, -0.2%, -0.3% (2.0%) |
| set100 | 200 | 5/5/5 | 1630 (2.0%) | 5838 | 2177 | -18.3%, +13.6%, +20.7% (3.4%) | -9.3%, +11.3%, +9.7% (0.0%) |
| set1k | 200 | 5/5/5 | 856 (0.1%) | 7111 | 3971 | -12.5%, +12.4%, +11.7% (6.7%) | -0.0%, +10.7%, +2.2% (6.7%) |
| set8k | 200 | 5/5/5 | 292 (2.4%) | 10095 | 12060 | -6.8%, +2.7%, +6.2% (2.3%) | -0.0%, +1.6%, +0.2% (2.4%) |

- **SET of 100 B at pipeline 200 recovers about half of the gap to stock:** throughput -18.3%
  before, -9.3% after (1630 / 1331 / 1479 thousand per second for stock, before, after); cycles
  per request +20.7% to +9.7%; instructions +13.6% to +11.3%.
- **SET of 1 KB and of 8 KB reach stock's throughput:** 1 KB from -12.5% to 0.0% (cycles +11.7%
  to +2.2%), 8 KB from -6.8% to 0.0% (cycles +6.2% to +0.2%).
- **Pipeline 1:** SET of 100 B from +3.2% cycles to +0.1%, throughput from -3.9% to 0.0% (one
  2% step of the benchmark's resolution each way); 1 KB +2.8% to +1.9%.
- **GET is unchanged** (within 0.3% of stock on instructions and cycles).
- **It agrees with Run 170's *s*** (-7.5% throughput, +11.8% instructions, +8.3% cycles on SET of
  100 B at pipeline 200), which differed only in reading the sds allocation size instead of its
  length.
- **What is left on SET of 100 B:** +11.3% instructions and +9.7% cycles: the copy of the parsed
  value into the arena and the allocation and free with explicit arena flags (Run 169's profile).
  The hint of Run 170 would take 3.0 points of instructions and under one point of cycles off.

**Not covered in part A:** `io-threads` above 1; no new profile of what is left.

### Part B: saves under writes, before against after

`hybrid-w512b32` on 8 cores as in Run 169 part B, the two builds alternating, 3 repetitions per
cell (values per repetition). All 12 rows `ok`.

| dataset | rate | build | save s | fork ms | extra memory MB | main CPU s | threads CPU s | child CPU s | PING p99 ms | PING max ms | write p99 ms | write p99.9 ms | worst write ms | achieved writes/s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | 200k | before | 24.1 / 23.3 / 23.4 | 1.5 | 6 / 6 / 5 | 19.4 / 19.2 / 16.4 | 23.9 / 23.1 / 23.3 | 2.2 | 0.44 / 0.47 / 0.48 | 0.8 / 0.8 / 0.8 | 1.06 / 1.06 / 1.08 | 1.10 / 1.11 / 1.28 | 3.9 / 4.2 / 4.5 | 193565 / 193709 / 191894 |
| small | 200k | after | 23.8 / 24.4 / 23.8 | 1.5 | 6 / 6 / 6 | 16.5 / 16.9 / 16.2 | 23.6 / 24.2 / 23.6 | 2.2 | 0.47 / 0.47 / 0.47 | 1.1 / 2.1 / 1.2 | 1.06 / 1.07 / 1.08 | 1.23 / 1.12 / 1.33 | 4.3 / 4.5 / 4.6 | 194154 / 192010 / 191687 |
| mixed | 50k | before | 17.3 / 17.9 / 17.3 | 20.4 / 20.0 / 20.7 | 1228 / 1246 / 1221 | 7.7 / 8.5 / 8.2 | 15.2 / 13.7 / 14.9 | 17.1 / 17.8 / 17.2 | 0.60 / 0.47 / 0.53 | 17.7 / 17.4 / 17.1 | 0.68 / 0.51 / 0.59 | 0.92 / 0.77 / 0.82 | 22.6 / 22.7 / 22.7 | 49989 / 49991 / 49989 |
| mixed | 50k | after | 15.7 / 17.1 / 17.6 | 20.5 / 20.7 / 20.6 | 1160 / 1218 / 1236 | 7.3 / 8.1 / 8.3 | 15.5 / 16.8 / 15.5 | 15.5 / 16.2 / 17.5 | 0.61 / 0.52 / 0.51 | 22.0 / 17.9 / 20.5 | 0.66 / 0.59 / 0.52 | 0.87 / 0.83 / 0.79 | 23.1 / 23.6 / 23.1 | 49992 / 49989 / 49990 |

- **The saves are the same:** save time, extra memory, write p99 and the achieved rate overlap
  between the builds in both cells.
- **Main thread CPU on small:** 16.2 to 16.9 s after against 16.4 to 19.4 s before (two of the
  three before-runs at 19.2 and 19.4 s; Run 171's before-runs had 19.5 and 15.9 s). Not enough
  repetitions to call it a gain.
- **PING max on mixed is 17.9 to 22.0 ms after against 17.1 to 17.7 ms before,** and the worst
  write 23.1 to 23.6 ms against 22.6 to 22.7 ms. Both are the fork, whose measured stall is the
  same (20.0 to 20.7 ms); three repetitions, no mechanism known. Flagged, not explained.

### Part P: where the cycles of SET 100 B go, after the two changes

`prof172.sh`: `perf record` of the server's main thread (alone on vCPU 0) under `set100` at
pipeline 200, for `up`, `on` and `m`. Every key exists, so every SET overwrites a 100-byte value
with a 100-byte value. Two recordings per build: a flat one (cycles and instructions at 6000 Hz,
20M requests) and one with DWARF call graphs (cycles at 1500 Hz, 10M requests). One recording of
each kind per build, no repetition. Cost per request = the event count divided by the requests.

**By area, flat recording, cycles per SET** (`prof172-table.py run172-prof cycles 20000000`):

| area | up | on | m | on - up | m - up |
|---|---|---|---|---|---|
| allocator (jemalloc and zmalloc) | 111 | 530 | 227 | +419 | +116 |
| the command (SET, keyspace, dict, object) | 690 | 715 | 737 | +26 | +47 |
| hybrid snapshot code | 0 | 34 | 30 | +34 | +30 |
| parse (arguments, command lookup) | 187 | 192 | 199 | +5 | +12 |
| reply and event loop | 31 | 30 | 34 | -1 | +3 |
| libc (memcpy, memcmp, ...) | 291 | 290 | 292 | -2 | +1 |
| below the report's 0.1% cut | 167 | 177 | 163 | +10 | -4 |
| kernel (socket read and write) | 59 | 43 | 55 | -16 | -5 |
| prefetch of the batch's keys | 308 | 305 | 291 | -4 | -17 |
| dispatch (processCommand, call, ACL, clock) | 401 | 387 | 376 | -14 | -25 |
| total | 2245 | 2702 | 2403 | +457 | +158 |

Instructions per SET: 5851 / 6659 / 6512 (`m` - `up` = +661: allocator +456, the command +136,
hybrid snapshot code +64). The largest single symbols of `m` - `up`: `je_sdallocx_default` +47
cycles and +195 instructions, `je_mallocx` +41 and +152, `_hybsnapEnsureValueArena` +20 cycles,
`zfree` +12, `hybsnapSdsCopy` +11.

**By call path, call-graph recording, cycles per SET including callees**
(`prof172-incl.py run172-prof`; totals 2191 / 2634 / 2342, `m` - `up` = +151):

| step | up | on | m |
|---|---|---|---|
| `setGenericCommand`, everything | 541 | 990 | 724 |
| value into the arena (`hybsnapEnsureValueArena`) | 0 | 410 | 120 |
| - choosing the class (`_hybsnapEnsureValueArena` itself) | 0 | 22 | 19 |
| - the copy (`hybsnapSdsCopy`) | 0 | 366 | 81 |
| -- arena allocation (`zmalloc_hybrid_usable_slow`) | 0 | 348 | 47 |
| --- size lookup (`je_malloc_usable_size`) | 0 | 313 | 0 |
| --- `je_mallocx` | 0 | 38 | 33 |
| -- header and `memcpy` of the 100 bytes | 0 | 18 | 34 |
| - free of the parser's block | 0 | 8 | 19 |
| free of the old value (`freeStringObject`) | 14 | 26 | 57 |
| - `je_sdallocx_default` | 0 | 19 | 48 |
| the rest of `setGenericCommand` | 527 | 554 | 547 |

- **The 313 cycles of the size lookup are gone,** and nothing replaced them: `je_nallocx` costs
  6 cycles.
- **What is left of the gap to stock (+151 to +158 cycles, 7%) is two things.** Moving the value
  into the arena costs 120 cycles: 19 to choose the class, 47 to allocate in the arena, 34 to
  write the header and copy 100 bytes, 19 to free the block the parser allocated. Freeing the old
  value costs 57 cycles against 14 in stock (+43). 120 + 43 = 163; the rest of the command is
  within 20 cycles of stock, and the other areas are equal or lower.
- **The allocator part is the path, not a cache miss.** An arena block is allocated with
  `mallocx(size, arena | tcache)` and freed with `sdallocx(ptr, size, arena | tcache)`. jemalloc
  has an inlined fast path only for calls without flags; with flags it takes the general one:
  152 instructions and 41 cycles for the allocation, 195 instructions and 47 cycles for the free,
  against about 14 cycles for stock's free of the same value. Both use the thread's explicit
  cache for the arena, which stays balanced here (one block out, one block in per SET): no
  other jemalloc symbol (cache fill or flush, the arena's bins) is above the report's 0.1% cut.
- **The `on` column is distorted past the lookup.** The lookup's miss stalls the core for about
  300 cycles while it goes on executing the instructions that follow; those then retire in a
  burst and look cheap. `je_sdallocx_default` shows 19 cycles for 121 instructions in `on` (more
  than 6 instructions per cycle) and 47 for 195 in `m`, with the same single caller
  (`decrRefCount` from `dbSetValue`) in both: checked with `perf script` on the two call-graph
  recordings. So the free did not get slower; `on` hid its cost under the miss. Read `m` against
  `up`, not against `on`, for anything after the copy.
- **Differences that are not costs:** `getMonotonicUs_x86` (156 / 128 / 126) and
  `prefetchCommands` (260 / 255 / 240) are lower with the feature on in both builds; the code is
  the same, so this is where samples land, not work saved.
- **Reading across to the hint (Run 170):** the hint removes the copy and the free of the
  parser's block (34 + 19 cycles here) but keeps the arena allocation in place of a default one,
  which is consistent with the under 1 point of cycles it measured there.

**Not covered:** one recording per build; no other value size or command; the cost of an
unflagged allocation in stock is not isolated (only the free, 14 cycles), so how much a fast
path for arena blocks could recover is an estimate, not a measurement; `zfree()` without a size
on an arena block still looks the size up (`zfree_with_flags()`), which SET does not use and no
test here measures.

### Part C: the other tests, no save running

`cmdbench.sh`, 3 repetitions, medians; each config against stock. `get8k` reads an 8 KB string,
`hget_small` / `hset_small` a field of an 8-field listpack hash, `hget_big` / `hset_big` a field
of one hashtable-encoded hash of 1M fields.

| test | pipeline | n | up k req/s (spread) | up instr/req | up cycles/req | on: req/s, instr, cycles (spread) | m: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|---|
| get8k | 1 | 3/3/3 | 118 (0.0%) | 22440 | 29894 | -0.0%, +0.0%, -0.0% (0.0%) | -0.0%, -0.0%, +0.4% (0.0%) |
| hget_small | 1 | 3/3/3 | 163 (2.0%) | 20963 | 21774 | +0.0%, -0.1%, -0.6% (0.0%) | -0.0%, -0.1%, -0.2% (2.0%) |
| hset_small | 1 | 3/3/3 | 157 (2.0%) | 21883 | 22231 | +0.0%, +0.3%, +0.3% (2.0%) | +0.0%, +0.3%, +0.6% (0.0%) |
| hget_big | 1 | 3/3/3 | 178 (2.3%) | 20760 | 19670 | +0.0%, -0.1%, -0.0% (0.0%) | +0.0%, -0.1%, +0.6% (0.0%) |
| hset_big | 1 | 3/3/3 | 174 (0.0%) | 21734 | 20140 | +0.0%, +0.3%, -0.2% (0.0%) | -0.0%, +0.3%, -0.4% (0.0%) |
| get8k | 200 | 3/3/3 | 171 (1.4%) | 18706 | 20726 | +1.4%, -1.7%, -1.4% (7.0%) | +0.0%, -0.4%, -0.1% (7.5%) |
| hget_small | 200 | 3/3/3 | 1566 (0.0%) | 5398 | 2248 | +0.0%, -0.4%, +0.6% (0.0%) | -1.9%, -0.4%, +1.2% (2.0%) |
| hset_small | 200 | 3/3/3 | 1229 (3.1%) | 6430 | 2887 | -3.0%, +1.0%, +2.5% (1.5%) | -1.5%, +1.0%, +1.7% (1.5%) |
| hget_big | 200 | 3/3/3 | 1535 (1.9%) | 5153 | 2306 | -1.8%, -0.4%, +1.5% (1.9%) | -3.7%, -0.4%, +2.8% (3.7%) |
| hset_big | 200 | 3/3/3 | 1377 (0.0%) | 6254 | 2570 | -3.3%, +1.0%, +2.5% (0.0%) | -3.3%, +1.1%, +2.4% (1.7%) |

- **The two changes leave these tests where they were.** After against before at pipeline 200:
  instructions within 0.1% on the four hash tests, cycles between -0.8% and +1.3%. At pipeline 1
  everything is within 0.7% of stock.
- **HSET against stock is +1.0% to +1.1% instructions and +1.7% to +2.5% cycles,** before and
  after: a field write to an existing hash moves no value into the arena, so neither change
  applies to it.
- **`hget_big` after is 2336 / 2411 / 2369 cycles per request against 2340 / 2348 / 2312 before**
  (stock 2339 / 2298 / 2306), on identical instructions. A read runs none of the changed code;
  three repetitions, the ranges overlap at the low end. Flagged, not explained.
- **`get8k` at pipeline 200 spreads 7% between repetitions** in the feature builds (instructions
  per request too, 16910 to 19517), so its row says nothing either way.

### Part D: the feature off

The two builds with `hybrid-snapshot no`: `off` = before, `moff` = after. `cmdbench.sh`, all
nine tests, 3 repetitions, medians (`run170-all.csv`, the stage that also ran Run 170 part B).

| test | pipeline | n | off k req/s (spread) | off instr/req | off cycles/req | moff: req/s, instr, cycles (spread) |
|---|---|---|---|---|---|---|
| get100 | 1 | 3/3 | 163 (2.1%) | 19937 | 21224 | +0.0%, -0.0%, +0.7% (0.0%) |
| set100 | 1 | 3/3 | 160 (2.0%) | 21218 | 21608 | +0.0%, +0.0%, +0.6% (2.0%) |
| set1k | 1 | 3/3 | 148 (3.8%) | 22501 | 23050 | +3.8%, -0.0%, -0.4% (3.7%) |
| get8k | 1 | 3/3 | 118 (0.0%) | 22431 | 29771 | +0.0%, -0.0%, -0.1% (0.0%) |
| set8k | 1 | 3/3 | 108 (0.0%) | 22917 | 32373 | -0.0%, +0.1%, +0.5% (0.0%) |
| hget_small | 1 | 3/3 | 160 (2.0%) | 20937 | 21622 | +0.0%, +0.0%, +0.6% (2.0%) |
| hset_small | 1 | 3/3 | 157 (0.0%) | 21956 | 22160 | +0.0%, -0.0%, +0.9% (0.0%) |
| hget_big | 1 | 3/3 | 178 (0.0%) | 20735 | 19502 | +0.0%, +0.2%, +0.9% (0.0%) |
| hset_big | 1 | 3/3 | 174 (0.0%) | 21800 | 20057 | +0.0%, +0.2%, +0.5% (0.1%) |
| get100 | 200 | 3/3 | 1597 (1.9%) | 4500 | 2202 | -1.9%, -0.0%, +0.7% (2.0%) |
| set100 | 200 | 3/3 | 1566 (3.9%) | 5915 | 2216 | +2.0%, +0.1%, +0.2% (2.0%) |
| set1k | 200 | 3/3 | 856 (0.1%) | 7186 | 4001 | -0.0%, -0.0%, -1.1% (0.1%) |
| get8k | 200 | 3/3 | 171 (8.4%) | 17972 | 20551 | +0.0%, -1.5%, -0.6% (2.9%) |
| set8k | 200 | 3/3 | 285 (2.5%) | 10230 | 12204 | +0.0%, -0.5%, -0.8% (2.4%) |
| hget_small | 200 | 3/3 | 1536 (1.9%) | 5377 | 2293 | +0.0%, -0.0%, -0.8% (0.0%) |
| hset_small | 200 | 3/3 | 1174 (1.5%) | 6495 | 2967 | +1.5%, -0.0%, -1.6% (3.1%) |
| hget_big | 200 | 3/3 | 1479 (3.8%) | 5133 | 2362 | -1.9%, +2.8%, +1.9% (5.6%) |
| hset_big | 200 | 3/3 | 1331 (3.5%) | 6321 | 2623 | -0.0%, +2.3%, +1.2% (3.3%) |

- **With the feature off the two changes cost nothing measurable:** instructions within 0.2%
  on every test at pipeline 1 and on the 100 B, 1 KB and small-hash tests at pipeline 200; the
  8 KB tests are lower there (-0.5% and -1.5%; `get8k` spreads 8% between repetitions). Cycles
  on all of these are between -1.6% and +0.9%.
- **The two big-hash tests at pipeline 200 showed +2.8% and +2.3% instructions,** in all three
  repetitions. Repeated alone with 5 repetitions and stock added (`run172-off2.csv`),
  instructions per request by repetition:

| test, pipeline 200 | off | moff | up |
|---|---|---|---|
| hget_big | 5271 / 5272 / 5127 / 5271 / 5271 | 5127 / 5127 / 5271 / 5127 / 5269 | 5150 / 5150 / 5222 / 5150 / 5150 |
| hset_big | 6465 / 6464 / 6320 / 6464 / 6465 | 6319 / 6320 / 6464 / 6319 / 6462 | 6253 / 6252 / 6323 / 6252 / 6252 |

  Each server start lands on one of two levels 144 instructions apart (72 in stock), the same
  level for both tests, and both builds take both levels: here `off` was on the upper one four
  times of five and `moff` twice. So the first result was which level the three starts
  happened to take, not the change. Cycles overlap (`hget_big` 2316 to 2358 after against 2339
  to 2393 before). What picks the level was not looked into; it is there in stock too, so it
  is not the feature's.

## Run 173 (2026-12-08): a scan batch under 32 (8 and 1 bucket), max-rate stress, c7i.4xlarge

- **Why:** Run 169 part A left "a batch under 32" unmeasured. The question: should the thread
  announce one bucket at a time instead of a batch? A write waits only when its bucket is in the
  announced range, which is the batch plus the 16 buckets of prefetch lookahead: 48 buckets at
  batch 32, 24 at 8, 17 at 1.
- **Method:** `stress169.sh run173-stress.txt 512:32 512:8 512:1`: as Run 169 A4 (max-rate SETs
  at pipeline 16 during back-to-back saves, 1M keys of 64 B and 500k keys of 4000 B), each pair
  run twice, once in each order. Build: the instance's *hybrid* tree (`DEBUG HYBRID-SNAPSHOT
  SCAN-BATCH`). File: `run173-stress.txt`.

| dataset | window | batch | runs | saves ok | SETs/s k | pullbacks/save | waits/save | waits per M SETs | wait mean us | wait total ms/save | wait max us | waits 0.1-1 ms | waits >=1 ms | thread stalls/save | stall ms/save | SET p99 / p99.9 / p99.99 us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | 512 | 1 | 2 | 80/80 | 746 | 634 | 28 | 51 | 1.8 | 0.1 | 58 | 0 | 0 | 184 | 34 | 2 / 6 / 13-16 |
| 1M keys x 64 B | 512 | 8 | 2 | 80/80 | 745 | 610 | 34 | 64 | 1.9 | 0.1 | 83 | 0 | 0 | 179 | 32 | 2 / 6 / 13-15 |
| 1M keys x 64 B | 512 | 32 | 2 | 80/80 | 741 | 587 | 54 | 98 | 1.8 | 0.1 | 125 | 1 | 0 | 179 | 34 | 2 / 6 / 13-14 |
| 500k keys x 4000 B | 512 | 1 | 2 | 60/60 | 227 | 1489 | 57 | 111 | 17.9 | 1.0 | 414 | 76 | 0 | 71 | 22 | 11 / 24 / 68 |
| 500k keys x 4000 B | 512 | 8 | 2 | 60/60 | 228 | 1473 | 68 | 130 | 18.9 | 1.3 | 466 | 101 | 0 | 67 | 22 | 11-12 / 23-24 / 69 |
| 500k keys x 4000 B | 512 | 32 | 2 | 60/60 | 228 | 1441 | 107 | 206 | 17.8 | 1.9 | 381 | 139 | 0 | 69 | 22 | 11-12 / 23 / 68 |

- **Waits fall by about half from batch 32 to batch 1,** not to the 35% the announced range
  would give: 54 to 28 per save on 64 B values, 107 to 57 on 4000 B. The time writers spend
  waiting per save goes from 1.9 to 1.0 ms on 4000 B values and stays at 0.1 ms on 64 B.
- **Nothing a client sees moves:** throughput (741k to 746k and 227k to 228k SETs/s) and the SET
  percentiles up to p99.99 are the same at the three batches; the thread's stalls at `hi` too
  (179 to 184 and 67 to 71 per save).

**Not measured:** the scan thread's own cost at batch 1 (one full-barrier store per bucket
instead of one per 32; these saves last under a second and are reported in whole seconds), so
no 4 GB save cell; one core, where a wait costs 1 to 7 ms (Run 169 part B1); the dump at batch
1 (`wverify.sh`); the unit tests, which assume the announced range of the default batch.


## Run 174 (2026-12-09): the scan thread claims one bucket at a time (no batch) against the batch of 32, c7i.4xlarge

- **Why:** TASK-1.72 removed the scan batch: the thread claims each bucket with the 16 buckets
  its prefetch reads, one store per bucket instead of one per 32. Run 173 left unmeasured what
  that costs the thread on a 4 GB save, one core, and the dump. TASK-1.74 lowered
  `hybrid-snapshot-max-retained-bytes` to 64 MB without a retained peak from the stress runs.
- **Two builds,** plain `make`: *no batch* = the tree committed as `de3beb201` (`hybrid` in the
  CSVs); *batch 32* = `c7e2ef009` (`hybrid-before`). Fresh c7i.4xlarge, Ubuntu 24.04; server on
  vCPUs 0-3,8-11 (one core: vCPU 0 for the server, its threads and the child), load on
  4-7,12-15; dumps on tmpfs. The no-batch tree's harness drives both.
- **Method:** `run174.sh verify | stress | ab | more | stress1 | stress1r`. Cells: `small` (18.9M keys) and `mixed`
  at 4 GB, idle and loaded, the order of the two builds alternating per repetition, one warm-up
  cell per dataset not counted. 64 measurements, every save `ok`, no load errors.
- Files: `run174-small.csv`, `run174-mixed.csv`, `run174-1core-small.csv`,
  `run174-1core-mixed.csv`, `run174-1core-mixed-more.csv`, `run174-stress.txt`,
  `run174-stress-1core.txt`, `run174-verify.txt`. Tables by `run169-table.py`, `PAIR="hybrid hybrid-before" run167-pairs.py`
  and `run169-stress-table.py` (now with the retained peak, which `waitstress.sh` records).

**Eight vCPUs** (means of 4 repetitions; the 200k cells reached 190k writes/s):

| dataset | rate | build | save s (range) | scan CPU s | child CPU s | main CPU s | load p99 ms (range) | load p99.9 ms | load max ms (worst) | pullbacks | waits | wait mean us | wait max us |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | 0 | no batch | 26.66 (26.36-26.96) | 26.46 | 2.45 | 0.43 | - | - | - | 0 | 0 | - | - |
| small | 0 | batch 32 | 27.21 (26.87-27.48) | 26.99 | 2.46 | 0.45 | - | - | - | 0 | 0 | - | - |
| small | 200,000 | no batch | 23.73 (23.13-24.43) | 23.51 | 2.20 | 16.86 | 1.08 (1.08-1.09) | 1.35 | 4.1 (4.7) | 509 | 14.5 | 5.0 | 34 |
| small | 200,000 | batch 32 | 24.20 (23.94-24.64) | 24.00 | 2.17 | 17.18 | 1.08 (1.08-1.09) | 1.55 | 4.4 (4.9) | 520 | 34.2 | 4.1 | 18 |
| mixed | 0 | no batch | 17.43 (15.83-18.43) | 15.21 | 17.30 | 0.31 | - | - | - | 0 | 0 | - | - |
| mixed | 0 | batch 32 | 17.79 (17.63-18.03) | 14.79 | 17.68 | 0.30 | - | - | - | 0 | 0 | - | - |
| mixed | 50,000 | no batch | 17.79 (16.23-18.86) | 15.40 | 17.62 | 8.66 | 0.37 (0.26-0.46) | 0.76 | 20.7 (23.7) | 96 | 2.5 | 2.2 | 4 |
| mixed | 50,000 | batch 32 | 18.04 (17.73-18.24) | 15.65 | 17.90 | 8.39 | 0.51 (0.37-0.78) | 0.84 | 20.0 (20.4) | 92 | 6.8 | 2.2 | 5 |

No batch minus batch 32 inside each repetition, pooled over the 16 pairs: save time
-1.9% +-1.0 (no batch higher in 5 of 16), scan thread CPU -0.6% +-1.3, child CPU -0.6% +-1.1.
On `small` alone, where the thread is the whole save: -2.0% +-0.8 at both rates (1 of 8 pairs
higher), the thread's CPU the same -2.0%.

**One core** (idle 2 repetitions, `small` loaded 3, `mixed` loaded 9: 3 from `ab` and 6 from
`more`, added because the first 3 read +4.5%):

| dataset | rate | build | n | save s (range) | scan CPU s | child CPU s | main CPU s | load p99 ms (range) | load p99.9 ms | load max ms (worst) | pullbacks | waits | wait mean ms | wait max ms | waits >= 1 ms, all saves |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| small | 0 | no batch | 2 | 27.55 (26.86-28.25) | 25.84 | 1.40 | 0.25 | - | - | - | 0 | 0 | - | - | 0 |
| small | 0 | batch 32 | 2 | 28.37 (27.98-28.75) | 26.69 | 1.38 | 0.24 | - | - | - | 0 | 0 | - | - | 0 |
| small | 50,000 | no batch | 3 | 40.96 (40.64-41.18) | 25.49 | 1.51 | 14.19 | 3.14 (3.13-3.15) | 4.50 | 6.4 (6.7) | 243 | 9.0 | 1.0 | 2.4 | 13 |
| small | 50,000 | batch 32 | 3 | 40.95 (39.63-41.76) | 25.38 | 1.51 | 14.30 | 3.11 (3.08-3.14) | 4.45 | 7.9 (8.8) | 229 | 16.7 | 0.9 | 3.7 | 18 |
| mixed | 0 | no batch | 2 | 32.98 (32.62-33.34) | 15.18 | 17.43 | 0.30 | - | - | - | 0 | 0 | - | - | 0 |
| mixed | 0 | batch 32 | 2 | 33.77 (33.21-34.32) | 15.50 | 17.88 | 0.30 | - | - | - | 0 | 0 | - | - | 0 |
| mixed | 50,000 | no batch | 9 | 45.24 (43.67-46.38) | 15.33 | 18.29 | 11.86 | 5.56 (5.42-5.82) | 6.91 | 65.9 (265.0) | 233 | 8.4 | 2.8 | 7.0 | 61 |
| mixed | 50,000 | batch 32 | 9 | 44.36 (42.70-45.36) | 15.29 | 17.79 | 11.53 | 5.53 (5.41-5.61) | 6.88 | 60.7 (371.3) | 220 | 14.0 | 2.8 | 8.1 | 101 |

**Max-rate stress** (`waitstress.sh`, as Run 173: SETs at pipeline 16 during back-to-back saves,
each build twice, in the order no batch, batch 32, batch 32, no batch; the retained peak is what
`serverCron` sampled):

| dataset | build | runs | saves ok | SETs/s k | pullbacks/save | waits/save | waits per M SETs | wait mean us | wait total ms/save | wait max us | waits 0.1-1 ms | waits >=1 ms | thread stalls/save | stall ms/save | SET p99 / p99.9 / p99.99 us | retained peak, mean (max) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | no batch | 2 | 80/80 | 753 | 630 | 29 | 53 | 1.9 | 0.1 | 91 | 0 | 0 | 178 | 31 | 2 / 6 / 13-14 | 42 KB (48 KB) |
| 1M keys x 64 B | batch 32 | 2 | 80/80 | 740 | 610 | 55 | 99 | 1.9 | 0.1 | 95 | 0 | 0 | 177 | 32 | 2 / 6 / 13-14 | 43 KB (112 KB) |
| 500k keys x 4000 B | no batch | 2 | 60/60 | 234 | 1550 | 60 | 112 | 18.0 | 1.1 | 456 | 77 | 0 | 72 | 22 | 11 / 22-23 / 70-71 | 9.4 MB (11.6 MB) |
| 500k keys x 4000 B | batch 32 | 2 | 60/60 | 235 | 1484 | 109 | 203 | 17.2 | 1.9 | 396 | 114 | 0 | 68 | 22 | 11-12 / 22-23 / 70 | 9.0 MB (11.4 MB) |

**Max-rate stress on one core** (the same workload with the server, its threads and the child
on vCPU 0; the build without the batch, one run each; the third row sets
`hybrid-snapshot-max-retained-bytes 256mb`, the default before TASK-1.74):

| dataset | retained limit | hybrid saves started | completed | aborted at the limit, then a classic save | retained peak MB, completed saves | retained peak MB at the aborts | SETs/s k | SET p99 / p99.9 / p99.99 us | SET max ms |
|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | 64 MB | 40 | 40 | 0 | mean 12.3, max 29.0 | - | 608 | 2 / 10 / 971 | 13.6 |
| 500k keys x 4000 B | 64 MB | 16 | 2 | 14 | 49, 59 | 71 to 117 | 155 | 8 / 30 / 4030 | 43.0 |
| 500k keys x 4000 B | 256 MB | 18 | 5 | 13 | 43, 60, 98, 119, 252 | 256 to 311 | 143 | 10 / 32 / 4030 | 76.0 |

- **Claiming per bucket costs the thread nothing measurable.** On `small` saves are 2% shorter
  without the batch (26.66 against 27.21 s idle, 23.73 against 24.20 s at 200k), and so is the
  thread's CPU. Why it is shorter was not looked into. On `mixed` the difference is inside the
  spread of one build.
- **Waits fall by half or more, clients see no change.** Per save: 34 to 14.5 on `small` at
  200k, 6.8 to 2.5 on `mixed` at 50k, 55 to 29 and 109 to 60 under stress (Run 173 at batch 1:
  28 and 57). Load p99 on `small` is 1.08 ms in both builds; on `mixed` it is 0.37 against 0.51 ms
  with overlapping ranges (0.26-0.46 and 0.37-0.78). Stress throughput and SET
  percentiles are the same.
- **One core: no cost shown, one cell not settled.** Idle saves are 2 to 3% shorter (2
  repetitions), `small` under 50k writes is equal (40.96 and 40.95 s). `mixed` under 50k is
  45.24 against 44.36 s: +2.0% +-1.1 over 9 pairs (+4.5% in the first 3, +0.8% in the next 6;
  no batch higher in 6 of 9). The scan thread's CPU is equal there (15.33 and 15.29 s); the
  child's reads +2.9% +-1.1. A wait on one core lasts as long as with the batch (2.8 ms on
  average on `mixed`, 1.0 ms on `small`; longest 7.0 against 8.1 ms) and there are fewer (8.4
  against 14.0 per save on `mixed`, 9.0 against 16.7 on `small`). Load p99 is 5.56 against
  5.53 ms and 3.14 against 3.11 ms. Both builds have a rare long stall on `mixed` (a load max
  over 100 ms in 2 of 9 and 1 of 9 saves).
- **Retained peak on eight vCPUs (TASK-1.74):** at most 48 KB on 64 B values and 11.6 MB on
  4000 B values (mean 9.4 MB), 18% of the 64 MB default; the batch does not change it. 4000 B
  is close to the largest value the main thread serializes (`hybrid-snapshot-nofork-max-bytes`
  4096). In the 4 GB cells the peak is at most 0.3 MB. No retained-limit abort in the 280
  stress saves or the 64 cells.
- **On one core the 4000 B stress aborts most hybrid saves whatever the limit.** At 64 MB 2 of
  16 hybrid saves complete, at 256 MB 5 of 18; the others are aborted after 0 to 5 s and a
  classic save (9 to 10 s) replaces each. Every BGSAVE ends `ok` and the SET percentiles are
  the same at both limits. The limit decides what the parent holds before it gives up: at
  most 117 MB against 311 MB. The peak passes the limit by up to 55 MB, since `serverCron`
  checks it 10 times a second. The child is not the cause: in 8 of the 14 aborts at 64 MB the
  queue to the child was below its bound. Run 175 finds the cause (the waits' `sched_yield()`
  loops) and removes it.
- **One core, 64 B values:** every save completes as hybrid; the retained peak is 12 MB on
  average and 29 MB at most (48 KB on eight vCPUs).
- **The dump is the fork-instant dataset** (`wverify.sh`, no batch, 1.44M keys under colliding
  writes): standalone 8 of 8 dumps equal (6,144 pullbacks, 309 waits, longest 49 us); cluster
  mode with every slot on the node 4 of 4 (3,013 pullbacks, 77 waits, longest 13 us).

**Not measured:** `mixed1m` and the hot-key cell; more than 4 repetitions on eight vCPUs
(differences under 2% on `mixed` are open); the one-core idle cells beyond 2 repetitions; the
one-core stress on the batch-32 build and more than one run of it; stock and Valkey (not
rerun).

## Run 175 (2026-12-09): one core under max-rate writes: the waits' sched_yield() loops keep the scan thread off the CPU; waits that spin and then sleep, mailbox forwarded by size, c7i.4xlarge

- **Why:** Run 174's one-core 4000 B stress aborted 14 of 16 hybrid saves at the retained
  limit, and the queue to the child was below its bound in 8 of them: something else let the
  mailbox grow.
- **Builds,** plain `make`, on Run 174's instance with its placement (one core: vCPU 0 for the
  server, its threads and the child). The files keep the `run174-` prefix: `run174.sh` drives
  them.
  - *committed* = `de3beb201` (Run 174's no batch).
  - *take* = committed, and the scan thread forwards the mailbox before its next bucket once
    it holds 1 MB (committed: every W buckets, at the end of a dict, while waiting at hi).
  - *take3* = committed, and the three waits that called `sched_yield()` in a loop (the main
    thread waiting for a claimed bucket, the scan thread waiting at hi and for the last
    section) spin 1024 CPU pauses and then sleep (`usleep` 50 us on the main thread, 20 us
    on the scan thread).
  - *take2* = take and take3 together.
  - *take4* = take2 with 4096 pauses. This is the working tree.
- **Method:** `run174.sh take | take2 | take3 | take4`: Run 174's max-rate stress, on one core
  twice and on eight vCPUs once per build. `probe174.sh`: the one-core 4000 B stress with
  `probe174.py` sampling, every 50 ms of each save, the `schedstat` of the main thread, the
  scan thread and the child. `yield174.sh`: `perf record -e syscalls:sys_enter_sched_yield`
  on vCPU 0 over 20 s of that stress. `run174.sh ab2 | ab2more | ab2more1 | ab2more8`: Run
  174's loaded 4 GB cells, take4 (`hybrid` in the CSVs) against committed (`hybrid-before`),
  the order alternating per repetition; 56 measurements, every save `ok`, no load errors.
- Files: `run174-stress-1core-take*.txt`, `run174-stress-take*.txt`, `run174-probe-take.txt`,
  `run174-probe-take2.txt`, `run174-probe-take3.txt`, `run174-yield.txt`, `run174-ab2-small.csv`,
  `run174-ab2-mixed.csv`, `run174-ab2-1core-small.csv`, `run174-ab2-1core-mixed.csv`.

**The probe, one core, 4000 B** (a sample is about 55 ms; the committed build was not probed,
take has its wait loops):

| build | saves probed | completed | samples with the scan thread at most 2 ms on the CPU | scan thread's longest runqueue wait reported in one sample | main thread's share of the CPU time | `sched_yield()` calls in 20 s |
|---|---|---|---|---|---|---|
| take | 6 | 1 | 24 of 199 | 81 to 161 ms | 51 to 65% (100% in a save aborted after 0.3 s) | 8,555 scan thread, 3,101 main thread (2 saves, both aborted) |
| take3 | 8 | 8 | 0 of 798 | 37 to 40 ms | 44 to 45% | 170, scan thread (4 saves) |
| take2 | 8 | 8 | 0 of 795 | 37 to 41 ms | 45% | 125, scan thread (4 saves) |

In take a save starts balanced (per sample about 24 ms main thread, 25 ms scan thread, 8 ms
child; mailbox and queue 1 to 8 MB). Then come samples in which the main thread has the
vCPU alone and the scan thread, runnable, gets nothing; the mailbox grows by about 34 MB in
each, and the save is aborted. The calls left in take2 and take3 are the single yield after a
pullback.

**Max-rate stress on one core** (two runs per build, committed one; `SETs in the run` is
counted from before the first BGSAVE to after the last, `save s` is the sum of the whole
seconds the server reports):

| dataset | build | hybrid saves completed / started | retained peak MB, mean (max) | save s, sum | dumps | SETs in the run M | SETs/s k at each save's end | SET p99 / p99.9 / p99.99 us | SET max ms | waits/save | wait mean us | wait max ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | committed | 40 / 40 | 12.3 (29.0) | 70 | 40 | 41.7 | 608 | 2 / 10 / 971 | 13.6 | 16 | 299 | 9.8 |
| 1M keys x 64 B | take | 80 / 80 | 10.4 (40.0) | 69, 71 | 40, 40 | 40.1, 41.3 | 593 | 2 / 10 / 1028-1081 | 13.1, 141.6 | 17 | 350 | 141.4 |
| 1M keys x 64 B | take3 | 80 / 80 | 0.16 (0.37) | 58, 58 | 40, 40 | 28.9, 29.1 | 516 | 2 / 10 / 1237-1253 | 5.9, 5.8 | 14 | 132 | 0.4 |
| 1M keys x 64 B | take2 | 80 / 80 | 0.17 (0.37) | 59, 57 | 40, 40 | 28.9, 28.9 | 510 | 2 / 10 / 1237-1253 | 6.0, 5.9 | 13 | 130 | 0.2 |
| 1M keys x 64 B | take4 | 80 / 80 | 0.19 (0.37) | 59, 60 | 40, 40 | 28.9, 29.7 | 508 | 2 / 10 / 1278-1294 | 6.1, 5.9 | 13 | 164 | 0.7 |
| 500k keys x 4000 B | committed | 2 / 16 | 49, 59 (aborts: 71 to 117) | 175 | 16 | 24.0 | 155 | 8 / 30 / 4030 | 43.0 | - | - | - |
| 500k keys x 4000 B | take | 1 / 31 | 11 (aborts: 65 to 122) | 163, 168 | 15, 15 | 22.1, 22.9 | 138 | 8 / 30 / 4030 | 36.4, 22.0 | - | - | - |
| 500k keys x 4000 B | take3 | 60 / 60 | 9.8 (15.0) | 175, 178 | 30, 30 | 16.0, 15.6 | 137 | 12 / 43-46 / 5439 | 10.4, 9.4 | 55 | 361 | 5.0 |
| 500k keys x 4000 B | take2 | 60 / 60 | 2.6 (5.9) | 177, 178 | 30, 30 | 15.7, 15.7 | 136 | 11 / 40-42 / 5374-5407 | 9.4, 8.5 | 56 | 330 | 5.8 |
| 500k keys x 4000 B | take4 | 60 / 60 | 2.3 (5.4) | 180, 175 | 30, 30 | 15.8, 15.6 | 136 | 11 / 42-46 / 5407 | 8.5, 8.5 | 58 | 386 | 4.2 |

**Max-rate stress on eight vCPUs** (committed two runs, the others one):

| dataset | build | saves ok | SETs/s k | waits/save | wait mean us | wait max us | waits 0.1-1 ms, all saves | SET p99 / p99.9 / p99.99 us | retained peak, mean (max) |
|---|---|---|---|---|---|---|---|---|---|
| 1M keys x 64 B | committed | 80/80 | 753 | 29 | 1.9 | 91 | 0 | 2 / 6 / 13-14 | 42 KB (48 KB) |
| 1M keys x 64 B | take | 40/40 | 753 | 29 | 1.8 | 19 | 0 | 2 / 6 / 14 | 43 KB (48 KB) |
| 1M keys x 64 B | take3 | 40/40 | 760 | 29 | 2.2 | 123 | 7 | 2 / 6 / 13 | 46 KB (48 KB) |
| 1M keys x 64 B | take2 | 40/40 | 744 | 28 | 2.5 | 123 | 8 | 2 / 6 / 13 | 46 KB (112 KB) |
| 1M keys x 64 B | take4 | 40/40 | 745 | 29 | 1.8 | 159 | 1 | 2 / 6 / 13 | 41 KB (48 KB) |
| 500k keys x 4000 B | committed | 60/60 | 234 | 60 | 18.0 | 456 | 77 | 11 / 22-23 / 70-71 | 9.4 MB (11.6 MB) |
| 500k keys x 4000 B | take | 30/30 | 233 | 55 | 13.7 | 65 | 0 | 12 / 21 / 31 | 0.94 MB (1.0 MB) |
| 500k keys x 4000 B | take3 | 30/30 | 234 | 56 | 54.2 | 542 | 634 | 11 / 22 / 71 | 9.0 MB (10.8 MB) |
| 500k keys x 4000 B | take2 | 30/30 | 235 | 58 | 49.8 | 230 | 620 | 12 / 21 / 38 | 0.94 MB (1.0 MB) |
| 500k keys x 4000 B | take4 | 30/30 | 234 | 57 | 14.7 | 177 | 15 | 12 / 21 / 31 | 0.95 MB (1.0 MB) |

**The loaded 4 GB cells, take4 against committed** (each cell started at 3 repetitions; three
were extended because 3 did not settle them):

| placement | dataset | rate | build | n | save s (range) | scan CPU s | child CPU s | main CPU s | load p99 ms (range) | load p99.9 ms | load max ms (worst) | waits | wait mean us | wait max us | waits >= 1 ms, all saves |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| eight vCPUs | small | 200,000 | take4 | 8 | 23.73 (23.21-24.23) | 23.50 | 2.20 | 16.29 | 1.07 (1.06-1.09) | 1.19 | 4.7 (5.9) | 15.8 | 3.7 | 16 | 0 |
| eight vCPUs | small | 200,000 | committed | 8 | 23.64 (22.93-24.04) | 23.41 | 2.20 | 16.16 | 1.08 (1.07-1.09) | 1.32 | 4.5 (5.8) | 17.0 | 4.0 | 29 | 0 |
| eight vCPUs | mixed | 50,000 | take4 | 8 | 17.39 (15.83-18.44) | 15.33 | 17.23 | 8.33 | 0.46 (0.28-0.74) | 0.79 | 19.7 (20.4) | 2.5 | 1.1 | 3 | 0 |
| eight vCPUs | mixed | 50,000 | committed | 8 | 17.79 (16.64-18.62) | 15.29 | 17.66 | 8.14 | 0.55 (0.33-0.77) | 0.85 | 19.5 (20.1) | 3.5 | 3.3 | 21 | 0 |
| one core | small | 50,000 | take4 | 3 | 39.63 (39.25-39.98) | 24.74 | 1.49 | 13.63 | 3.06 (3.02-3.09) | 4.51 | 6.5 (6.8) | 6.7 | 162 | 185 | 0 |
| one core | small | 50,000 | committed | 3 | 40.36 (39.95-40.67) | 25.08 | 1.48 | 14.04 | 3.08 (3.04-3.12) | 4.47 | 7.2 (9.3) | 10.0 | 1053 | 2714 | 15 |
| one core | mixed | 50,000 | take4 | 9 | 44.04 (41.65-45.04) | 14.96 | 17.87 | 11.45 | 5.51 (5.37-5.64) | 6.84 | 20.1 (25.4) | 7.3 | 500 | 2807 | 10 |
| one core | mixed | 50,000 | committed | 9 | 43.80 (42.08-45.49) | 15.06 | 17.53 | 11.43 | 5.54 (5.37-5.75) | 6.93 | 22.0 (25.2) | 8.4 | 2716 | 7260 | 61 |

Save time, take4 minus committed inside each repetition: eight vCPUs `small` +0.4% +-0.9 (take4
higher in 4 of 8) and `mixed` -2.2% +-1.6 (2 of 8); one core `small` -1.8% +-0.9 (0 of 3) and
`mixed` +0.6% +-1.4 (5 of 9: +4.4% in the first 3, -1.2% +-1.5 in the next 6).

- **The yield loops are what aborts the saves.** With them (committed, take) 3 of 47 hybrid
  saves on one core complete at 4000 B and the 64 MB limit; without them (take3, take2, take4) 180 of 180, in 5.9 s
  each against 9 to 10 s for the classic save that replaced an aborted one. Why the scheduler
  (6.8.0-1021-aws, EEVDF) leaves a thread that yields in a loop off the CPU was not traced.
- **Forwarding by size alone does not help on one core** (take: 30 of 31 aborted): the thread
  that should take the mailbox is not running. With the new waits it lowers the retained peak
  from 9.8 MB (15.0 MB at most) to 2.3 to 2.6 MB (5.9 MB at most), and on eight vCPUs from
  9.4 MB (11.6 MB) to 0.95 MB (1.0 MB); SET p99.99 there falls from 70 to 31-38 us in the
  three builds that have it.
- **1024 pauses are too few on eight vCPUs, 4096 are enough.** A wait that outlasts the spin
  sleeps at least 0.1 ms. At 4000 B, 1024 pauses made a wait 50 to 54 us on average with 21
  per save over 0.1 ms; with 4096 it is 14.7 us with 15 in 30 saves over 0.1 ms and the
  longest 177 us (committed 18.0 us, 456 us). One core pays for the longer spin: a wait is
  164 and 386 us on average against 130 and 330 us.
- **On one core the saves now take their share from the clients.** In the probe the main thread
  has 45% of the CPU time during a save instead of 51 to 65%. At 64 B the SET rate at the save's end is
  508k against 608k and a save takes 1.5 s against 1.75 s. At 4000 B the run serves 15.7M SETs
  against 24.0M in about the same save seconds and writes 30 dumps against 16. SET p99.99 is
  5.4 ms against 4.0 ms (64 B: 1.3 ms against 1.0 ms); the longest SET is 8.5 ms against 43 ms
  (64 B: 6 ms against 13.6 ms).
- **Eight vCPUs under stress: no cost seen.** Throughput is that of the committed build in
  every build, SET p99 and p99.9 within 1 us of it.
- **The loaded 4 GB cells show no save-time cost.** No cell differs by more than its error
  allows once it has 8 or 9 repetitions; at 3 repetitions two of them read +2% and +4%. Load
  p99 differs by at most 0.1 ms.
- **A wait on one core is five to six times shorter** in those cells: 0.16 against 1.05 ms on
  `small`, 0.50 against 2.72 ms on `mixed`; waits of 1 ms or more are 0 against 15 in 3 saves
  and 10 against 61 in 9 saves. Load p99 there does not move (3.06 against 3.08 ms, 5.51
  against 5.54 ms).

**Not measured:** the committed build under the probe and the yield count; the scheduler's
side (no trace); another kernel or CPU (the length of a pause differs, and so does the spin);
ARM; take4 under the probe; more than one eight-vCPU stress run per build; the idle cells; the
one-core `small` cell beyond 3 repetitions; the single `sched_yield()` left after a pullback,
on or off (Run 177 does); a child slower than the writes, every dump being on tmpfs (Run 176
does).


## Run 176 (2026-12-10): a child slower than the writes: the dump on a 150 MB/s disk, 4000 B values at fixed rates and at max rate, retained limit 64 MB against 256 MB, c7i.4xlarge

- **Why:** every dump so far was written to tmpfs, where the child keeps up. The retained limit
  exists for a child that does not; Run 175 left that unmeasured, and with it the choice
  between 64 MB and 256 MB.
- **Build:** take4 of Run 175 (`56dcf467a` but for one comment), plain `make`, the same
  instance, eight vCPUs for the server (0-3,8-11), eight for the load.
- **The disk:** the instance's root EBS volume (8 GB). `dd` of 1 GiB wrote 149 and 130 MB/s
  with `oflag=direct` and 112 MB/s buffered with `fdatasync`. The child syncs its file every
  4 MB (`rdb-save-incremental-fsync`), so a save runs at the disk's speed: an idle save of
  the 0.8 GB dataset takes 5.2 s on the disk (154 MB/s) and 4.4 s on tmpfs.
- **Method:** `run176.sh slow | fast | stress`. Dataset `str4k`: 200k strings of 4000 B (random
  bytes; 790 MB, a dump of 0.8 GB). `slow`: writes at a fixed rate (`snapload.py`, same-size
  SETs over all keys) during one save to the disk, for the 64 MB limit (`hybrid`), 256 MB
  (`hybrid-r256`) and the classic save (`hybrid-off`); the three alternate, 3 repetitions;
  0 to 80k writes/s first, 100k to 160k added after. `fast`: the 64 MB cells with the dump on
  tmpfs, once. `stress`: max-rate pipelined SETs (`waitstress.sh`) during 10 BGSAVEs in a row to
  the disk, per limit. MB is 2^20 bytes. The retained peak is a `serverCron` sample (10 a second).
- **Harness changes:** `bench.py` times a hybrid save aborted at the retained limit together
  with the classic save that replaces it (`limit_aborted`, `abort_sec`; `save_sec` covers
  both) and takes `--load-factor`; `snapload.py` draws values of 1 KB and more from 256
  random ones (a random 4000 B value per command, 0.4 ms of Python on the laptop, cannot
  reach these rates);
  `run.sh` takes `DUMP_DIR` and the configuration `hybrid-r<N>`.
- Files: `run176-slow.csv`, `run176-slow-hi.csv`, `run176-fast.csv`, `run176-stress-slow.txt`;
  `run176-table.py` prints the table below. 90 measurements on the disk, every save `ok`,
  no load errors; the load missed its target (by 6%) only in the three 160k cells of 256 MB.

**Fixed write rate, dump on the disk** (`extra memory` is the most the parent grew plus what
the child held privately, sampled every 100 ms; `load` is per pipelined batch of 16):

| writes/s | configuration | n | hybrid saves aborted | save s | aborted after s | retained peak MB, mean (max) | extra memory MB, mean (max) | parent MB | child MB | load p99 ms | load p99.9 ms | load max ms, mean (worst) | PING max ms, mean (worst) | writes/s served |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | hybrid, 64 MB | 3 | 0 | 5.23 | - | 0.0 (0.0) | 92 (95) | 40 | 55 | - | - | - (-) | 1.5 (2.4) | - |
| 0 | hybrid, 256 MB | 3 | 0 | 5.25 | - | 0.0 (0.0) | 93 (95) | 38 | 57 | - | - | - (-) | 1.7 (3.1) | - |
| 0 | classic | 3 | - | 5.25 | - | - | 1 (1) | 0 | 1 | - | - | - (-) | 8.6 (8.9) | - |
| 10,000 | hybrid, 64 MB | 3 | 0 | 5.17 | - | 1.0 (1.0) | 103 (104) | 96 | 7 | 0.76 | 0.92 | 2.2 (2.3) | 1.4 (1.8) | 9999 |
| 10,000 | hybrid, 256 MB | 3 | 0 | 5.17 | - | 0.9 (0.9) | 103 (104) | 97 | 6 | 0.73 | 0.87 | 1.9 (2.2) | 0.9 (1.0) | 9999 |
| 10,000 | classic | 3 | - | 5.28 | - | - | 54 (55) | 0 | 54 | 0.71 | 0.85 | 11.3 (11.7) | 8.3 (9.2) | 9999 |
| 20,000 | hybrid, 64 MB | 3 | 0 | 5.19 | - | 1.3 (1.4) | 117 (117) | 115 | 2 | 0.69 | 0.92 | 2.5 (2.8) | 1.5 (1.9) | 19986 |
| 20,000 | hybrid, 256 MB | 3 | 0 | 5.18 | - | 1.2 (1.4) | 117 (120) | 115 | 2 | 0.70 | 0.91 | 2.6 (2.7) | 2.1 (3.4) | 19986 |
| 20,000 | classic | 3 | - | 5.24 | - | - | 96 (96) | 0 | 96 | 0.66 | 0.79 | 15.9 (16.0) | 12.8 (15.1) | 19986 |
| 30,000 | hybrid, 64 MB | 3 | 0 | 5.20 | - | 1.9 (2.0) | 136 (137) | 134 | 2 | 0.71 | 0.93 | 3.1 (3.3) | 1.4 (1.6) | 29970 |
| 30,000 | hybrid, 256 MB | 3 | 0 | 5.18 | - | 1.6 (1.7) | 133 (137) | 131 | 2 | 0.70 | 0.94 | 2.7 (3.0) | 1.9 (3.2) | 29970 |
| 30,000 | classic | 3 | - | 5.25 | - | - | 133 (133) | 0 | 133 | 0.67 | 0.81 | 17.3 (17.6) | 13.8 (14.9) | 29969 |
| 40,000 | hybrid, 64 MB | 3 | 0 | 5.19 | - | 3.5 (3.9) | 142 (146) | 140 | 2 | 0.78 | 1.65 | 4.3 (4.5) | 2.7 (3.1) | 39962 |
| 40,000 | hybrid, 256 MB | 3 | 0 | 5.17 | - | 3.9 (4.1) | 148 (149) | 146 | 2 | 0.77 | 1.53 | 4.2 (4.3) | 2.2 (2.2) | 39961 |
| 40,000 | classic | 3 | - | 5.27 | - | - | 169 (174) | 0 | 169 | 0.71 | 0.86 | 18.5 (18.7) | 9.7 (14.7) | 39962 |
| 60,000 | hybrid, 64 MB | 3 | 0 | 5.22 | - | 26.7 (28.2) | 147 (153) | 145 | 2 | 0.83 | 5.64 | 7.2 (7.3) | 3.0 (3.2) | 59609 |
| 60,000 | hybrid, 256 MB | 3 | 0 | 5.18 | - | 27.5 (28.3) | 149 (154) | 147 | 2 | 0.82 | 5.72 | 7.4 (8.0) | 3.5 (3.9) | 59568 |
| 60,000 | classic | 3 | - | 5.25 | - | - | 225 (226) | 0 | 225 | 0.61 | 0.84 | 19.5 (19.8) | 17.3 (18.6) | 59932 |
| 80,000 | hybrid, 64 MB | 3 | 0 | 5.22 | - | 55.4 (58.8) | 144 (145) | 142 | 2 | 0.93 | 6.75 | 9.5 (9.6) | 4.5 (4.8) | 78630 |
| 80,000 | hybrid, 256 MB | 3 | 0 | 5.20 | - | 56.5 (57.1) | 138 (140) | 136 | 2 | 1.78 | 6.91 | 9.0 (9.3) | 3.7 (4.4) | 78632 |
| 80,000 | classic | 3 | - | 5.24 | - | - | 271 (274) | 0 | 271 | 0.54 | 0.79 | 19.6 (19.9) | 16.4 (16.8) | 79905 |
| 100,000 | hybrid, 64 MB | 3 | 3 | 8.47 | 2.35 | 65.1 (66.2) | 362 (364) | 95 | 335 | 0.46 | 8.67 | 18.9 (19.8) | 14.9 (17.3) | 97226 |
| 100,000 | hybrid, 256 MB | 3 | 0 | 5.23 | - | 66.7 (69.6) | 136 (143) | 111 | 25 | 0.76 | 8.94 | 13.3 (14.2) | 6.1 (6.4) | 97131 |
| 100,000 | classic | 3 | - | 5.20 | - | - | 310 (312) | 0 | 310 | 0.35 | 0.51 | 14.6 (14.8) | 12.2 (14.2) | 99896 |
| 120,000 | hybrid, 64 MB | 3 | 3 | 8.48 | 2.35 | 64.6 (65.1) | 424 (427) | 125 | 363 | 0.45 | 9.19 | 22.1 (22.4) | 17.7 (18.7) | 115556 |
| 120,000 | hybrid, 256 MB | 3 | 0 | 5.19 | - | 69.9 (70.5) | 133 (135) | 131 | 3 | 0.80 | 9.30 | 13.7 (14.5) | 7.1 (7.7) | 115374 |
| 120,000 | classic | 3 | - | 5.23 | - | - | 346 (350) | 0 | 346 | 0.43 | 0.54 | 19.9 (20.1) | 16.3 (17.5) | 119865 |
| 160,000 | hybrid, 64 MB | 3 | 3 | 8.47 | 2.35 | 64.4 (64.7) | 477 (479) | 126 | 417 | 0.40 | 7.75 | 21.9 (22.3) | 17.7 (18.5) | 152129 |
| 160,000 | hybrid, 256 MB | 3 | 0 | 5.24 | - | 72.2 (73.6) | 132 (133) | 129 | 3 | 0.50 | 7.76 | 15.4 (17.6) | 7.3 (7.8) | 150657 |
| 160,000 | classic | 3 | - | 5.26 | - | - | 398 (400) | 0 | 398 | 0.39 | 0.51 | 20.4 (20.6) | 15.5 (16.1) | 159767 |

**The same cells with the dump on tmpfs** (64 MB limit, one repetition): no save aborted,
retained peak 0.9 to 1.0 MB at every rate, extra memory 4 to 5 MB, save 4.37 s idle falling
to 2.99 s at 80k writes/s (the main thread's emit-ahead takes serialization off the scan
thread), load p99.9 0.94 to 0.99 ms up to 30k and 2.0, 5.7, 6.9 ms at 40k, 60k, 80k.

**Max-rate SETs, dump on the disk** (each aborted save is followed by its classic
replacement, 6 s each, whose fork took 20 ms; the server reports 346k to 364k SETs/s at the
end of each classic save):

| limit | hybrid saves started | aborted | mailbox when aborted MB | queue + mailbox peak MB | BGSAVE status | SETs served M | SET p99 / p99.9 / p99.99 us | SET max ms |
|---|---|---|---|---|---|---|---|---|
| 64 MB | 5 | 5 | 65.6 to 101.4 | 161.5 to 198.5 | ok, 10 of 10 | 10.5 | 7 / 15 / 44 | 0.65 |
| 256 MB | 5 | 5 | 266.1 to 288.3 | 362.7 to 385.3 | ok, 10 of 10 | 11.0 | 8 / 30 / 47 | 0.62 |

- **Up to 80k writes/s (320 MB/s of new values against a disk that takes 154 MB/s) no hybrid
  save is aborted,** and the two limits measure the same. The retained peak is 1 to 4 MB up to
  40k writes/s, 27 MB at 60k and 55 MB (58.8 MB at most) at 80k.
- **From 100k to 160k writes/s the 64 MB limit aborts every save (9 of 9) and 256 MB
  completes every save (9 of 9),** with a retained peak of 62.5 to 73.6 MB: the peak sits at
  the 64 MB limit, and Run 177's repetitions of these cells abort 23 of 39 at 64 MB and 0 of 9
  at 256 MB. The abort comes
  2.3 s into the save, and what follows costs more than the save it ended: a dump after 8.5 s
  instead of 5.2 s, 362 to 477 MB of extra memory instead of 132 to 136 MB (the classic
  save's copy-on-write is 335 to 417 MB), a worst batch of 19 to 22 ms instead of 13 to 15 ms.
- **At max rate both limits abort every hybrid save** (5 of 5 each). 256 MB holds 266 to
  288 MB of mailbox (363 to 385 MB with the queue to the child) before it gives up, 64 MB
  holds 66 to 101 MB (162 to 199 MB). Every BGSAVE ends `ok` through the classic save.
- **The mailbox passes the limit by up to 37 MB** (64 MB) and 32 MB (256 MB) at max rate
  (Run 174, one core: up to 55 MB): `serverCron` looks 10 times a second. At 100k to 160k
  writes/s it passes by 0.1 to 2.2 MB.
- **The peak the limit has to cover is bounded by the dataset here.** The main thread emits a
  key once; at 100k to 160k writes/s it emitted 62 to 70% of the 200k keys (124k to 140k)
  and the peak levelled off near 70 MB. A larger dataset under the same writes has more keys
  ahead of the scan; where its peak levels off was not measured.
- **Against the classic save on the same disk** (0 to 80k writes/s, where nothing aborts):
  the save time is the disk's in both (5.2 s). The hybrid save holds 92 MB idle (40 MB in
  the parent, 55 MB in the child) and 103 to 149 MB under load, level from 40k writes/s: the
  scan thread is faster than the disk, and the queue to the child reaches its 100 MB bound
  at every rate (93 to 99 MB queued idle, 101 to 105 MB up to 40k writes/s). The
  classic save holds 1 MB idle and 54 to 271 MB of copy-on-write, growing with the rate; the
  two cross near 30k writes/s. PING max is 0.9 to 4.5 ms against 8.3 to 17.3 ms, the worst
  batch 1.9 to 9.5 ms against 11.3 to 19.6 ms.
- **The cost at high rates is on the main thread.** It serializes what it emits: its CPU
  time over the save is 4.0 to 4.6 s at 60k and 80k writes/s against 2.1 and 2.7 s with the
  classic save. Load p99.9 is 5.6 to 9.3 ms from 60k writes/s up against 0.5 to 0.8 ms with
  the classic save (the same on tmpfs, so it is not the disk). At 100k to 160k writes/s the
  hybrid cells serve 94 to 97% of the target rate over the 27 s of load, with 1 to 2 of the
  save's seconds below 90% of it; the classic cells serve 99.9% with none.

**Not measured:** a larger dataset (the peak a limit must cover); values of another size; a
slower disk; the limits between 64 and 256 MB; an AOF rewrite; a transfer to replicas (it
fails at the limit, it has no classic fallback); one core; the copy-on-write of the classic
saves in the max-rate stress; the 55 MB the child holds in an idle save to the disk (not
explained).


## Run 177 (2026-12-10): the retained limit checked at the end of every event loop iteration; the single sched_yield() on against off, c7i.4xlarge

- **Why:** the mailbox passes the retained limit by up to 37 MB at max rate (Run 176; 55 MB on
  one core in Run 174) because `serverCron` checks it 10 times a second. And Run 175 left the
  single `sched_yield()` after a pullback unmeasured.
- **Builds,** plain `make`, Run 176's instance and placement:
  - *take4* = Run 175's (`56dcf467a` but for one comment).
  - *t-emit* = `56dcf467a` with the check moved from `serverCron` to `beforeSleep`
    (`hybsnapSaveRetainedCheck()`, after the write section closes). The retained peak is
    taken there too: the highest value at the end of any iteration, no longer a sample.
  - *t-noyield* = t-emit without the `sched_yield()` in `hybsnapScanReach()`.
- **Method:** `run176.sh stress` and `slow` (100k to 160k writes/s) with `TREE=t-emit`;
  `run176.sh band`: the 64 MB cells at 100k, 120k and 160k writes/s, take4 and t-emit
  alternating, 5 repetitions; `run177.sh stress <tree> <tag>`: Run 174's max-rate stress (dump
  on tmpfs), one core twice and eight vCPUs once, for t-emit and t-noyield.
- Files: `run176-stress-slow-emit.txt`, `run176-slow-emit-hi.csv`, `run176-band-take4.csv`,
  `run176-band-emit.csv`, `run177-stress-1core-emit.txt`, `run177-stress-emit.txt`,
  `run177-stress-1core-noyield.txt`, `run177-stress-noyield.txt`. Every save `ok`.

**Max-rate SETs, dump on the disk** (Run 176's stress; take4's rows are Run 176's):

| limit | build | hybrid saves aborted / started | mailbox when aborted MB | queue + mailbox peak MB |
|---|---|---|---|---|
| 64 MB | take4 | 5 / 5 | 65.6 to 101.4 | 161.5 to 198.5 |
| 64 MB | t-emit | 5 / 5 | 64.1 to 64.7 | 154.6 to 163.5 |
| 256 MB | take4 | 5 / 5 | 266.1 to 288.3 | 362.7 to 385.3 |
| 256 MB | t-emit | 5 / 5 | 256.0 to 256.5 | 345.4 to 352.8 |

**100k to 160k writes/s, dump on the disk, 64 MB limit** (the rates at which the mailbox peaks
near the limit; first pass = Run 176's three repetitions and t-emit's an hour later, A/B = the
two builds alternating):

| build | pass | writes/s | n | aborted | mailbox peak MB of the completed saves | mailbox when aborted MB | save s, completed / aborted |
|---|---|---|---|---|---|---|---|
| take4 | first | 100k, 120k, 160k | 9 | 9 | - | 64.1 to 66.2 | - / 8.47 |
| t-emit | first | 100k, 120k, 160k | 9 | 3 | 40.0 to 62.9 | 64.1 to 64.2 | 5.21 / 8.66 |
| take4 | A/B | 100,000 | 5 | 3 | 58.4, 64.0 | 64.2 to 64.9 | 5.23 / 8.55 |
| take4 | A/B | 120,000 | 5 | 3 | 48.1, 63.7 | 64.6 to 66.1 | 5.18 / 8.59 |
| take4 | A/B | 160,000 | 5 | 4 | 59.4 | 64.3 to 66.3 | 5.17 / 8.61 |
| t-emit | A/B | 100,000 | 5 | 3 | 60.3, 60.7 | 64.1 to 64.2 | 5.22 / 8.42 |
| t-emit | A/B | 120,000 | 5 | 5 | - | 64.1 to 64.3 | - / 8.47 |
| t-emit | A/B | 160,000 | 5 | 2 | 61.6 to 63.4 | 64.2 | 5.23 / 8.38 |

At 256 MB t-emit completes 9 of 9 in the first pass, with a peak of 59.1 to 70.3 MB.

**Run 174's max-rate stress, dump on tmpfs** (take4's rows are Run 175's; one core two runs,
eight vCPUs one):

| placement | dataset | build | saves ok | SETs/s k | waits/save | wait mean us | wait max us | waits >= 1 ms, all saves | SET p99 / p99.9 / p99.99 us | SET max ms | retained peak MB, mean (max) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| one core | 1M keys x 64 B | take4 | 80/80 | 508 | 13 | 164 | 734 | 0 | 2 / 10 / 1278-1294 | 6.1, 5.9 | 0.19 (0.37) |
| one core | 1M keys x 64 B | t-emit | 80/80 | 518 | 14 | 166 | 764 | 0 | 2 / 10 / 1278-1286 | 6.2, 6.2 | 0.49 (0.59) |
| one core | 1M keys x 64 B | t-noyield | 80/80 | 521 | 13 | 164 | 390 | 0 | 2 / 10 / 1278-1286 | 6.3, 6.2 | 0.50 (0.59) |
| one core | 500k keys x 4000 B | take4 | 60/60 | 136 | 58 | 386 | 4232 | 252 | 11 / 42-46 / 5407 | 8.5, 8.5 | 2.25 (5.44) |
| one core | 500k keys x 4000 B | t-emit | 60/60 | 137 | 57 | 382 | 4197 | 246 | 11 / 40-41 / 5374-5407 | 9.4, 8.5 | 6.35 (9.18) |
| one core | 500k keys x 4000 B | t-noyield | 60/60 | 138 | 57 | 399 | 4234 | 259 | 11 / 40 / 5374-5407 | 9.0, 8.5 | 6.43 (9.73) |
| eight vCPUs | 1M keys x 64 B | take4 | 40/40 | 745 | 29 | 1.8 | 159 | 0 | 2 / 6 / 13 | 0.60 | 0.04 (0.05) |
| eight vCPUs | 1M keys x 64 B | t-emit | 40/40 | 757 | 29 | 1.7 | 33 | 0 | 2 / 6 / 15 | 0.59 | 0.11 (0.22) |
| eight vCPUs | 1M keys x 64 B | t-noyield | 40/40 | 751 | 28 | 1.6 | 21 | 0 | 2 / 6 / 13 | 0.60 | 0.12 (0.22) |
| eight vCPUs | 500k keys x 4000 B | take4 | 30/30 | 234 | 57 | 14.7 | 177 | 0 | 12 / 21 / 31 | 0.63 | 0.95 (1.00) |
| eight vCPUs | 500k keys x 4000 B | t-emit | 30/30 | 233 | 57 | 14.3 | 178 | 0 | 12 / 22 / 30 | 0.67 | 1.01 (1.05) |
| eight vCPUs | 500k keys x 4000 B | t-noyield | 30/30 | 235 | 56 | 13.9 | 182 | 0 | 12 / 21 / 30 | 0.67 | 1.01 (1.06) |

- **Checked every iteration, the mailbox passes the limit by at most 0.7 MB:** 64.1 to 64.7 MB
  and 256.0 to 256.5 MB when a save is aborted at max rate, against 65.6 to 101.4 MB and 266.1
  to 288.3 MB with the `serverCron` check. What one iteration emits (a script, an EXEC, a
  pipeline) can still pass it before the check.
- **It does not change how often a save is aborted.** With the builds alternating, each aborts
  10 of 15 saves at 64 MB between 100k and 160k writes/s. The first pass (take4 9 of 9, t-emit
  3 of 9, an hour apart, not alternating) did not repeat: the peak of a completed save there
  is 40 to 64 MB, at the limit, and the outcome varies from save to save.
- **No cost in the stress.** SET rate, waits and SET latency are take4's on one core and on
  eight vCPUs, 210 saves `ok`.
- **The reported peak reads higher for the same behaviour,** since it is no longer a sample:
  one core at 4000 B 6.4 MB (9.2 MB at most) against 2.3 MB (5.4 MB).
- **The single `sched_yield()` changes nothing measurable.** With and without it: 518k and
  521k SETs/s, 14 and 13 waits per save of 166 and 164 us (one core, 64 B); 137k and 138k, 57
  and 57 waits of 382 and 399 us (one core, 4000 B); eight vCPUs the same. It stays in.

**Not measured:** an AOF rewrite or a transfer to replicas at the limit on the disk; a long
script or EXEC that emits past the limit inside one iteration; the yield on another kernel
(Linux 6.8 only) or in the regular loaded cells; more than one eight-vCPU stress run per build.

## Run 178 (2026-12-10): listpacks above the 4 KB cap: saved by the child (cap 4 KB) against by the scan thread (cap 64 KB), c7i.4xlarge

- **Why:** `hybrid-snapshot-nofork-max-bytes` (4096) decides for a listpack as for a string:
  above it the value stays in forkable memory and the child serializes it. Whether listpacks
  should be exempt was left open; the numbers of 2026-11-24 (`run-lp.csv`, laptop) are from a
  build with the overlay.
- **Build:** t-emit of Run 177, the same instance, eight vCPUs for the server, dump on tmpfs.
- **Method:** `run178.sh lp`. `hybrid` = cap 4096, `hybrid-cap64k` = cap 65536 (the config's
  maximum), one binary; the two alternate and the order switches per repetition; 4
  repetitions idle and 4 at 20k writes/s (HSET of an existing field, 64 B; on `lpmix` 71% of
  the writes go to the hashes, the classes' shares of the bytes). `lphash`: 400k listpack
  hashes of 120 fields x 64 B, about 9 KB each (3.9 GB). `lpmix`: 11.6M strings of 50 B and
  290k such hashes (4.0 GB).
- Files: `run178-lphash.csv`, `run178-lpmix.csv`. 32 measurements, every save `ok`, no load
  errors, no target missed.

| dataset | writes/s | cap | save s (range) | fork ms | extra memory MB | scan thread CPU s | child CPU s | main CPU s | keys the main thread handed over | load p99 ms | load p99.9 ms | load max ms | PING p99 ms | PING max ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| lphash | 0 | 4 KB | 23.44 (23.37-23.47) | 21.1 | 40 | 1.1 | 23.4 | 0.4 | 0 | - | - | - | 0.64 | 21.3 |
| lphash | 0 | 64 KB | 20.76 (20.73-20.83) | 0.9 | 1 | 20.5 | 2.5 | 0.4 | 0 | - | - | - | 0.68 | 1.2 |
| lphash | 20,000 | 4 KB | 23.78 (23.44-24.04) | 22.3 | 838 | 1.2 | 23.7 | 5.6 | 1.8k | 0.63 | 0.80 | 23.9 | 0.69 | 15.8 |
| lphash | 20,000 | 64 KB | 14.73 (14.67-14.78) | 0.9 | 5 | 14.5 | 2.1 | 9.3 | 128k | 1.20 | 4.10 | 4.9 | 3.31 | 4.0 |
| lpmix | 0 | 4 KB | 17.35 (17.32-17.41) | 17.5 | 16 | 9.8 | 17.2 | 0.3 | 0 | - | - | - | 0.67 | 15.9 |
| lpmix | 0 | 64 KB | 23.83 (23.26-24.56) | 1.0 | 6 | 23.6 | 2.0 | 0.4 | 0 | - | - | - | 0.68 | 1.3 |
| lpmix | 20,000 | 4 KB | 17.66 (17.58-17.86) | 18.4 | 398 | 9.8 | 17.6 | 4.7 | 86k | 0.70 | 0.83 | 19.7 | 0.71 | 16.5 |
| lpmix | 20,000 | 64 KB | 19.30 (18.88-19.77) | 1.0 | 7 | 19.1 | 2.0 | 9.9 | 169k | 0.91 | 1.52 | 3.0 | 1.26 | 2.5 |

Save time, 64 KB minus 4 KB inside each repetition: `lphash` -11.2 to -11.7% idle and -37.4
to -38.9% under writes; `lpmix` +34.2 to +41.1% idle and +7.3 to +12.5% under writes.

- **With the 4 KB cap these hashes are saved as by a classic save.** The child reads them
  from its own memory: the fork takes 17 to 22 ms and is the longest stall (PING max 16 to
  21 ms, worst batch 20 to 24 ms), and under 20k writes/s copy-on-write is 811 MB on `lphash`
  and 387 MB on `lpmix`.
- **With the 64 KB cap they are in the arena:** fork 0.9 to 1.0 ms, 5 to 7 MB of extra memory
  under writes, PING max 1.2 to 4.0 ms, worst batch 3.0 to 4.9 ms.
- **The main thread pays for it under writes.** A write to a hash the scan has not reached
  serializes its 9 KB first: 9.3 against 5.6 s and 9.9 against 4.7 s of main-thread CPU over
  the save; load p99 1.20 against 0.63 ms and p99.9 4.1 against 0.8 ms on `lphash` (0.91
  against 0.70 ms and 1.5 against 0.8 ms on `lpmix`); PING p99 3.3 against 0.7 ms (1.3
  against 0.7 ms).
- **Save time goes both ways.** Hashes alone: 11% shorter idle and 38% shorter under writes,
  where the main thread serializes 128k of the 400k hashes beside the scan thread. Beside
  small strings: 37% longer idle and 9% longer under writes. At 4 KB the scan thread (the
  strings, 9.8 s of CPU) and the child (the hashes, 17.2 s) work at the same time; at 64 KB
  one thread serializes everything (23.6 s).

**Not measured:** listpacks between 4 and 9 KB, or larger (raised listpack limits); listpack
sets, sorted sets and lists; a cap for listpacks apart from the one for strings (there is no
such config: these datasets have no string above 4 KB, so the 64 KB cap moves only the
hashes); a listpack that grows past the cap in place (it stays in the arena, while one loaded
above the cap is outside); one core; a slow disk.

## Default change (2026-12-10): `hybrid-snapshot-max-retained-bytes` 64 MB to 256 MB

On Runs 176 and 177. With the dump on a 150 MB/s disk and 4000 B values at 100k to 160k
writes/s, the 64 MB limit aborted 32 of 48 hybrid saves and the 256 MB limit 0 of 18 (retained
peak 59 to 74 MB). An aborted save gave its dump after 8.5 s instead of 5.2 s and held 360 to
480 MB of extra memory instead of about 135 MB. The 64 MB default (TASK-1.74) rested on runs
with a fast output, where the peak stayed under 12 MB.

**Not measured:** limits between 64 and 256 MB, larger datasets, slower disks.
