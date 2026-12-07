---
id: TASK-1.69
title: >-
  Merge upstream unstable (ff28c55fc): port the dict integration to the 64-byte
  bucket dict (#15967)
status: In Progress
assignee: []
created_date: '2026-12-07 17:16'
updated_date: '2026-12-07 19:51'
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
<!-- SECTION:NOTES:END -->
