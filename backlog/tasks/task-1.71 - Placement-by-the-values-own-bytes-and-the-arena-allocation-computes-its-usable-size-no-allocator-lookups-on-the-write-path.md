---
id: TASK-1.71
title: >-
  Placement by the value's own bytes, and the arena allocation computes its
  usable size (no allocator lookups on the write path)
status: In Progress
assignee: []
created_date: '2026-12-08 10:20'
updated_date: '2026-12-08 14:11'
labels:
  - performance
dependencies: []
references:
  - src/hybrid_snapshot.c
  - tests/unit/hybrid_snapshot.tcl
  - docs/hybrid-snapshot.md
  - utils/snap-bench/RESULTS.md
  - src/zmalloc.c
parent_task_id: TASK-1
priority: medium
ordinal: 68000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Why: Run 169 part D (utils/snap-bench/RESULTS.md) shows SET of a 100 B value costing +13% instructions and +21% cycles with hybrid-snapshot yes. The profile puts most of the extra cycles in je_malloc_usable_size: _hybsnapEnsureValueArena() classified a value by zmalloc_size() of its allocation, a lookup in the allocator's metadata that is rarely in the CPU cache.

Change (owner's request, 2026-12-08): the cap hybrid-snapshot-small-max-bytes is compared with the value's own bytes, read from its header: sdslen() for a raw string, lpBytes() for a listpack and a listpack-ex, intsetBlobLen() for an intset. hybsnapValueBytes() is the one definition used by the no-arena class, DEBUG hybrid-snapshot DRIFT and the placement statistics. The save is unaffected: it decides by where a value is (hybsnapKeyClass), the rule is only a placement policy.

What changes for a user: a string is in the arena when its length is at most the cap (before: when its allocation was), so a string with spare room after APPEND stays in while its length fits.

Not in this task: the two other size lookups on the SET path, in src/zmalloc.c on the arena allocation (hybridArenaTryAlloc, zmalloc_hybrid_usable_slow): TASK-1.70 measures computing that size with je_nallocx(). The listpack cap policy (4 KB, 64 KB or none; re-check on in-place growth) is a separate question.
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 _hybsnapEnsureValueArena and the audit sites call zmalloc_size() for no classification
- [x] #2 A test shows a 4096-byte string in the arena, a 4097-byte one outside, and an appended string with spare room staying in while its length fits
- [x] #3 C unit tests, unit/hybrid_snapshot and the per-type suites pass with hybrid-snapshot yes
- [x] #4 cmdbench on the c7i.4xlarge: the string tests before against after, 5 repetitions
- [x] #5 Saves under writes before against after (small at 200k, mixed at 50k): save time, extra memory and write latency do not get worse
- [x] #6 The arena allocation path (hybridArenaTryAlloc, zmalloc_hybrid_usable_slow) calls zmalloc_size() nowhere; used_memory accounting is unchanged (C unit tests, unit/info, unit/memefficiency pass)
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-08: done in the main tree (uncommitted, on top of the Run 169 changes): src/hybrid_snapshot.c (hybsnapValueBytes(), hybsnapClassify() takes the value's bytes, the four cases of _hybsnapEnsureValueArena read sdslen / lpBytes / intsetBlobLen, hybsnapKeyClass's no-arena branch, the drift list and the placement statistics use the helper), tests/unit/hybrid_snapshot.tcl (new test 'SNAP placement: the size cap is compared with the value's own bytes'), docs/hybrid-snapshot.md (the knob's row). Verified on the laptop: -Werror build with REDIS_TEST; C unit tests 166 pass; unit/hybrid_snapshot 97 pass with hybrid-snapshot yes plus the new test run alone; unit/hybrid_snapshot_review, type/string, incr, hash, set, zset, list, keyspace and bitops 1279 pass with hybrid-snapshot yes. Queued on the AWS instance as run 171 (tree L = the instance's build plus this change, applied by apply-L.py): cmdbench before against after (get100, set100, set1k, set8k, hset_small, 5 reps) and saves before against after (small at 200k, mixed at 50k, 3 reps).

2026-12-08, Run 171 (RESULTS.md), the placement change alone, before against after on the c7i.4xlarge. Plain commands, 5 reps: SET 100 B and 1 KB do not gain (within 0.6% on instructions, cycles +0.6% to +1.9%, inside the spread); SET 8 KB gains (-5.4% cycles, +7.3% throughput); HSET on a small hash, GET and pipeline 1 unchanged. Reason: the lookup it removes is on the parser's block, warm for small values; the cold one is on the arena block the copy allocates. Saves, small at 200k writes/s, 2 reps each: no difference (save 23.0-23.7 against 21.9-23.4 s, 6 MB, write p99 1.06-1.08 against 1.06 ms).

2026-12-08, owner asked to port the size computation (variant s of Run 170) to the main tree: src/zmalloc.c, hybridArenaTryAlloc() takes a usable out parameter and computes the size with je_nallocx(); zmalloc_hybrid_usable_slow() returns it; the four other callers pass NULL. Verified on the laptop with both changes: -Werror build; C unit tests 166 pass; unit/hybrid_snapshot 98 pass with hybrid-snapshot yes; unit/hybrid_snapshot_review, type/string, incr, hash, set, zset, list, keyspace, bitops, memefficiency and info 1348 pass with hybrid-snapshot yes; type/string, keyspace and info 285 pass with defaults. Nothing committed. Queued on the instance as run 172 (tree M = both changes): string tests stock / before / after 5 reps, save cells before against after (small at 200k, mixed at 50k, 3 reps), the other tests 3 reps, and feature off in the last stage.

2026-12-08, Run 172 (RESULTS.md), both changes (tree M) on the c7i.4xlarge. Part A, string tests, 5 reps, pipeline 200, against stock: SET 100 B from -18.3% throughput / +20.7% cycles before to -9.3% / +9.7% after (instructions +13.6% to +11.3%); SET 1 KB from -12.5% / +11.7% to 0.0% / +2.2%; SET 8 KB from -6.8% / +6.2% to 0.0% / +0.2%; pipeline 1 SET 100 B from +3.2% cycles to +0.1%; GET unchanged. Part B, saves before against after, 3 reps: small at 200k and mixed at 50k overlap on save time, extra memory, write p99 and achieved rate; flagged and not explained: PING max on mixed 17.9-22.0 ms after against 17.1-17.7 before (both at the fork, whose measured stall is the same). Open: a profile of what is left on SET 100 B (owner's request), the other cmdbench tests and the feature-off check.

Run 172 part P (2026-12-08, RESULTS.md, reports in utils/snap-bench/run172-prof/): perf profile of SET 100 B at pipeline 200, stock / before / after. Cycles per SET 2245 / 2702 / 2403 (flat recording). The 313 cycles of je_malloc_usable_size are gone; je_nallocx costs 6. The gap left to stock (+151 to +158 cycles, 7%) is: moving the value into the arena 120 (choose class 19, arena allocation 47, header + memcpy 34, free of the parser's block 19) and the free of the old value 57 against 14 in stock (+43). The allocator part is jemalloc's general path for calls with flags (je_mallocx 152 instructions / 41 cycles, je_sdallocx_default 195 / 47), not a cache miss: the explicit tcache stays balanced and no fill/flush symbol is above 0.1%. The before-profile under-reports code that runs after its lookup miss (je_sdallocx_default 19 cycles for 121 instructions there, same single caller), so compare after with stock, not with before. Not measured: how much a fast path for flagged arena calls would recover; zfree() without a size on an arena block still looks the size up (not on SET's path).

Run 172 part C (2026-12-08, RESULTS.md, run172-cmd2.csv): the other cmdbench tests (get8k, hget/hset on a listpack hash and on a hashtable hash), stock / before / after, 3 reps. After against before at pipeline 200: instructions within 0.1% on the hash tests, cycles -0.8% to +1.3%; pipeline 1 within 0.7% of stock. HSET against stock stays +1.0-1.1% instructions, +1.7-2.5% cycles in both builds. Flagged, not explained: hget_big after 2336-2411 cycles/request against 2312-2348 before on identical instructions (3 reps, overlapping at the low end). Still open: the feature-off check (last stage on the instance).

Run 172 part D (2026-12-08, RESULTS.md, run170-all.csv, run172-off2.csv): feature off, before against after, all nine cmdbench tests, 3 reps: instructions within 0.2% at pipeline 1 and on the 100 B, 1 KB and small-hash tests at pipeline 200, cycles -1.6% to +0.9%. The two big-hash tests at pipeline 200 first showed +2.8% / +2.3% instructions in all three reps; a 5-rep repeat with stock added shows every server start landing on one of two levels 144 instructions apart (72 in stock), both builds taking both (before on the upper one 4 of 5, after 2 of 5), cycles overlapping: not the change. What picks the level was not looked into. Before the commit, on the combined tree (these changes plus another agent's kvstore.h field rename and narrowing and comment edits): -Werror build current; C unit tests hybrid_snapshot, kvstore, dict pass; unit/hybrid_snapshot with the feature on; hybrid_snapshot_review, type/string, type/hash, keyspace, info, memefficiency, other with the feature on; type/string, keyspace, info, other, pubsub, expire with defaults (all rc 0).
<!-- SECTION:NOTES:END -->
