---
id: TASK-1.69
title: >-
  Merge upstream unstable (ff28c55fc): port the dict integration to the 64-byte
  bucket dict (#15967)
status: In Progress
assignee: []
created_date: '2026-12-07 17:16'
updated_date: '2026-12-08 15:25'
labels:
  - upstream-merge
  - dict
dependencies: []
references:
  - src/dict.c
  - src/dict.h
  - src/kvstore.c
  - src/hybrid_snapshot.c
  - docs/hybrid-snapshot.md
parent_task_id: TASK-1
priority: high
ordinal: 66000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Branch hybrid-snapshot is 3 commits on 9d5cd8c23; upstream/unstable is ff28c55fc (34 commits ahead, reviewed 2026-12-07). A trial merge conflicts only in src/dict.c (11 hunks) and src/kvstore.c (3). The work is the port of our dict integration to upstream's new dict (e31c500a7, bb490b4dc, 7b4fa0517).

What changed upstream: a table is an array of 64-byte buckets (7 slots + 1 tag byte each + presence bits); a full bucket chains a separately allocated child bucket through its last slot; the keyspace (no_value) stores the kvobj pointer in the slot, no per-entry allocation; pauserehash > 0 also pauses chain compaction; dictScan and safe iterators compact a chain only when pauserehash == 1; dictTwoPhaseUnlinkFind moves the entry into the parent bucket only when pauserehash == 0; dictRehash returns 0 while paused; _dictResize keeps an empty table 0 while paused; resize thresholds count slots.

Mapping: a scan position stays one top-level bucket index, now meaning the bucket plus its child chain. Every main-thread chain write (insert, chaining, delete, key replace, compaction) stays inside one position, and the three read paths that now write are off for a dict the save holds (we hold a pause from before the thread reads the layout until the dict completes).

Steps
1. Branch from hybrid-snapshot, merge upstream/unstable. dict.c: take upstream's file. kvstore.c: keep our side in the 3 hunks, and detachDict() subtracts dictBuckets(d) + dictChildBuckets(d).
2. dict.c/dict.h re-apply (about 150 lines): dictAlloc for the dict struct, both tables, allocChildBucket() and dictEntry (hybrid_arena_alloc flag); dictResizePolicy() with DICT_RESIZE_AVOID_SHARED in dictRehash, _dictBucketRehash, dictExpandIfNeeded, dictShrinkIfNeeded; pauseAutoResize check moved into dictExpandIfNeeded/dictShrinkIfNeeded (dictSetKeyAtLink calls dictExpandIfNeeded directly); pausedExpandAllowed (its ht_used[0] > 0 and force_full_rehash clauses are now covered by upstream's _dictResize).
3. Walk API on buckets: dictKeyBucket() over findBucketForKey(); dictWalkBucketRange() walks presence bits of the top-level bucket and its children; prefetch built on upstream's prefetchBucketEntries/prefetchBucketValues (dictWalkBucketHead goes away).
4. hybrid_snapshot.c: hybsnapScanWalkDict prefetch stages; retune HYBSNAP_WINDOW_BUCKETS_DEFAULT (2048), HYBSNAP_SCAN_BATCH (128), HYBSNAP_SCAN_PREFETCH/2 (16/8) for about 5 keys per position instead of about 1; C unit tests that read the layout (25 lines after line 4000).
5. Audit: write lookups in dbSetValue now pause rehashing upstream; RM_RemoveKeyMeta (5a77f9647) reallocates the kvobj through keyMetaReallocKv; zset listpack changes (ff28c55fc, 4f7d6acad, b516abba8) against the hybsnapEnsureValueArena sites.
6. Docs (66 bucket mentions in docs/hybrid-snapshot.md): position = bucket chain, one-chain wait and queue overshoot, holes left by deletes during a save.
7. Benchmarks again on the new base, classic and hybrid (the dict change moves both).

Decisions for the owner: merge commit vs re-squash on the new base; window/batch defaults after measurement.

Not verified in the review: that the auto-merged non-dict files build and pass; the review of the 31 non-dict commits was partial (a background review failed; done by hand for keymeta, db.c, kvstore.c, defrag.c, type files).
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 Branch contains upstream/unstable ff28c55fc or later; dict.c differs from upstream only by the hybrid snapshot hooks
- [x] #2 Child buckets, tables and the dict struct of a hybrid_arena_alloc type are in the arena (unit test)
- [x] #3 A test walks every position of a dict with chains, holes and a paused rehash and gets exactly its entries
- [x] #4 A test shows dictScan, a safe iterator, a delete and a two-phase unlink on a held dict move no entry
- [x] #5 -Werror build, C unit tests, unit/hybrid_snapshot and the full suite with hybrid-snapshot yes and no pass
- [x] #6 TSan (USE_JEMALLOC=no, setarch -R) is clean on unit/hybrid_snapshot
- [ ] #7 Window and batch defaults re-chosen from a benchmark on the new base; docs updated
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-07: merge started on branch hybrid-snapshot-dict-port (from hybrid-snapshot 0af491d4e, merging upstream/unstable ff28c55fc).

2026-12-07: merged on branch hybrid-snapshot-dict-port. dict.c is upstream's file plus the hooks (198 changed lines against upstream): dictAlloc for the dict struct, tables, child buckets and entries; dictResizePolicy() at its four sites; pauseAutoResize honoured inside dictExpandIfNeeded/dictShrinkIfNeeded; dictPausedExpandAllowed() without the two clauses _dictResize() now covers; dictKeyBucket(), dictWalkBucketRange(), dictWalkPrefetchBucket() and dictWalkPrefetchAhead() (upstream's iterator prefetch steps, shared through dictPrefetchAhead() with a caller-supplied value function and a limit). dictWalkBucketHead() and HYBSNAP_SCAN_PREFETCH/PREFETCH2 are gone. kvstore.c: detachDict() and kvstoreMoveDict() count child buckets.

Verified: -Werror build with REDIS_TEST; C unit tests dict, kvstore and hybrid_snapshot (166 pass, 6 new: walk over chains, holes and a paused rehash; nothing moves in a held dict; child buckets in the arena); unit/hybrid_snapshot with hybrid-snapshot yes: 95 of 97 on the first run, the two failures were hard-coded table sizes (2048 -> 512 and 256 buckets), both pass after the fix. Layout-dependent C tests adjusted to slot counts (4 blocks).

Open: full suite with the feature on and off (AC 5), TSan (AC 6), window and batch defaults and the benchmark (AC 7). The defaults are unchanged (2048 and 128 buckets), so a window now spans about five times more keys than before the merge.

Audit of the non-dict commits: RM_RemoveKeyMeta uses keyMetaReallocKv(), the body the set path had (kvstoreDictFindLink + kvstoreDictSetAtLink), no new write path. dbSetValue's new rehash pause nests with ours. Zset listpack changes add no new value-placement site (grep of the upstream diff).

2026-12-07, on merge commit 2c24821f8: full Tcl suite with hybrid-snapshot yes passes (202 files, 7766 tests) and with the default configuration passes (202 files, 7750 tests). A first run with the feature on had failures in unit/slowlog and unit/cluster/atomic-slot-migration while a sanitizer build ran on the same machine; both suites pass alone and the clean rerun passes. TSan (USE_JEMALLOC=no, setarch -R): C unit tests 96 pass, unit/hybrid_snapshot 86 pass, no reports; that build has no arena, so the arena placement tests are not covered by it.

Still open: AC 7 (window and batch defaults from a benchmark on the new base). This note is not in the merge commit.

2026-12-07: on the owner's request the branch hybrid-snapshot became one commit on top of unstable ff28c55fc. Its tree is the tree of the merge commit 2c24821f8 plus this file; the merge and the commits before it stay on branch hybrid-snapshot-dict-port.

2026-12-08, AC 7, Run 169 (utils/snap-bench/RESULTS.md, fresh c7i.4xlarge, 4 GB datasets; hybrid = bd4e90654 plus DEBUG HYBRID-SNAPSHOT SCAN-BATCH and hybrid_snapshot_save_scan_stall_us). Part A: window sweep 256 to 4096 and batch sweep 32 to 256, matrix cells (4 reps) and max-rate stress (64 B and 4000 B values). Save time, CPU and client latency do not move with either. Pullbacks and the retained peak scale with the window; waiting writes scale with the batch (36/57/87/160 per save at batches 32/64/128/256 on small at 200k); on 4000 B values under max-rate SETs a larger window raises the mean wait (16.8 to 25.6 us) and the thread's stall time. Chosen: HYBSNAP_WINDOW_BUCKETS_DEFAULT 512 (owner agreed), HYBSNAP_SCAN_BATCH 32 (picked from the batch sweep while the owner was away: needs the owner's word). In the working tree, not committed: the two defaults, the SCAN-BATCH debug knob, the stall_us field, docs/hybrid-snapshot.md, the Tcl tests that set window-buckets (2048 -> 512). With them: -Werror build, C unit tests 166, unit/hybrid_snapshot 97, unit/hybrid_snapshot_review 9 pass on the laptop.

2026-12-08, Run 169 part B (8 cores, 6 reps per cell, hybrid at window 512 / batch 32 against stock ff28c55fc and Valkey forkless 2e7b1c8; all 162 rows ok, every Valkey save forkless). Save time: hybrid 0.53 to 0.64 of stock on mixed and mixed1m, 0.83 to 0.96 on small; 0.38 to 0.72 of Valkey forkless. Extra memory under writes: stock 2.0 to 3.6 GB, hybrid 4 to 6 MB on small and 25% to 53% of stock on mixed and mixed1m, Valkey 8 to 90 MB. Fork: stock 29 to 42 ms, hybrid 1.5 ms on small and 16 to 22 ms on mixed. Valkey forkless misses the write rate where most writes hit values it cannot clone (94% and 81% on mixed, 78% on mixed1m with a worst write of 20 to 26 s): bgiteration.c blocks the writer of any value other than a string of at most 512 bytes until its thread has serialized the key. Not done yet when this note was written: the one-core part, the dump verification at the new defaults, the plain-command benchmark (part D).

Run 169 parts B1, C, D (2026-12-08, RESULTS.md 'Run 169'). B1, one core (server, threads and child on vCPU 0, 3 reps): hybrid save time 0.91-1.03 of stock and 0.59-0.72 of Valkey forkless; stock and hybrid hold the write rate, Valkey 87-88% on mixed; hybrid write p99 on mixed 4.8/5.3 ms vs 3.0/3.6 stock (window waits go through the scheduler: 1-7 ms each, 5-14 per save); one unexplained 125 ms pause in one hybrid row (re-run queued). C: wverify.sh at window 512, batch 32: 8/8 standalone and 4/4 cluster dumps EQUAL. D, plain commands with no save (cmdbench, 5 reps): reads equal to stock; feature off: writes +0.3% to +2.2% instructions; feature on: SET of a 100 B value +13.3% instructions, +20.8% cycles, -17% throughput at pipeline 200 (-3.9% at pipeline 1). Profile: the cost is the copy of the parsed value into the arena plus a cold je_malloc_usable_size lookup on the arena allocation path (351 of 508 extra cycles per request). Follow-up prototype: TASK-1.70.

2026-12-08, Run 170 part Q (RESULTS.md, run170-queue-*.csv, queue170.sh): follow-up to part B1's 104 MB on an idle mixed1m save. hybrid-snapshot-max-queued-bytes at 100 (default), 48, 16, 4 MB on 8 vCPUs and 100 vs 16 MB on one vCPU, idle and 50k writes/s, 2 reps, all 24 rows ok, build = the instance's hybrid tree without TASK-1.71. Idle, 8 vCPUs: extra memory is the bound (87-98 / 48 / 17 / 6 MB); 48 MB costs no save time, 16 and 4 MB add 7-10 s. 50k writes/s, 8 vCPUs: every step down is worse (save 22-23 s at 100 MB to 37 s at 4 MB, extra memory 1.40-1.45 to 1.68 GB, all copy-on-write growing with the save's length, main CPU 10 to 14-15 s); write p99 and worst write unchanged. One vCPU: 16 MB costs nothing measurable (idle 24 MB against ~100 MB at the same save time; at 50k save time and memory overlap, write p99 4.2-4.3 against 5.2-5.3 ms). No default changed; the owner has not decided on one.

2026-12-08, Run 173 (RESULTS.md, run173-stress.txt, not committed yet): owner asked whether the scan should work at bucket resolution instead of a batch. Max-rate stress at window 512 and batches 32 / 8 / 1 (announced range 48 / 24 / 17 buckets with the 16-bucket prefetch lookahead): waits per save 54 / 34 / 28 on 64 B values and 107 / 68 / 57 on 4000 B; time spent waiting per save 1.9 to 1.0 ms on 4000 B; throughput, SET percentiles up to p99.99 and the thread's stalls unchanged. Not measured: the scan thread's cost at batch 1 on a 4 GB save, one core, the dump at batch 1. True single-bucket resolution would need the prefetch lookahead out of the announcement (the prefetch would then read buckets the main thread may be writing). Default not changed; owner's decision.
<!-- SECTION:NOTES:END -->
