---
id: TASK-1.72
title: 'Scan thread claims one bucket at a time: remove the scan batch'
status: In Progress
assignee: []
created_date: '2026-12-09 07:37'
updated_date: '2026-12-09 07:56'
labels:
  - scan-thread
  - window
dependencies: []
references:
  - utils/snap-bench/RESULTS.md
  - src/hybrid_snapshot.c
  - src/hybrid_snapshot.h
  - docs/hybrid-snapshot.md
modified_files:
  - src/hybrid_snapshot.c
  - src/hybrid_snapshot.h
  - src/debug.c
  - docs/hybrid-snapshot.md
  - utils/snap-bench/run.sh
  - utils/snap-bench/stress169.sh
  - utils/snap-bench/run169-stress-table.py
parent_task_id: TASK-1
priority: medium
ordinal: 69000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
The scan thread announced its reads in batches (HYBSNAP_SCAN_BATCH, 32 buckets, plus the 16 buckets its prefetch reads). The batch is one more size to understand next to the window W, and Run 173 showed a smaller batch only removes waits (54 to 28 per save on 64 B values, 107 to 57 on 4000 B at batch 1) with nothing a client sees moving. Owner decision 2026-12-09: remove the batch now, measure afterwards.

Change: the thread announces every bucket before it reads it, together with the 16 buckets its prefetch reads (the claim is 17 buckets; it cannot be 1, the prefetch dereferences the entries of the buckets ahead). HYBSNAP_SCAN_BATCH, the scan_batch field and DEBUG HYBRID-SNAPSHOT SCAN-BATCH go; cur stays (lo alone cannot tell reading p from blocked before p).
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 The scan walk announces one bucket at a time with its prefetch lookahead; no batch constant, field or DEBUG knob is left
- [ ] #2 A write to an announced bucket still waits at most the rest of the bucket being read, and on one core the scan thread yields when a write lowered hi into its claim
- [x] #3 C unit tests and the hybrid snapshot Tcl units pass
- [x] #4 hybrid_snapshot.h and docs/hybrid-snapshot.md describe the claim without a batch
- [ ] #5 Measured against the batch-32 build on the benchmark instance: save time and scan thread CPU on a 4 GB save, a one-core cell, window waits under max-rate stress, dump verification (wverify.sh)
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-09, change made, left unstaged for the owner's review (not committed). hybsnapScanWalkDict announces each bucket with its lookahead (hybsnapScanReach per bucket); hybsnapScanHiPulledBack is gone, its one-core sched_yield moved into hybsnapScanReach (yield when the hi just loaded is inside the claim and lower than the hi loaded last, sv->scan_hi_seen). HYBSNAP_SCAN_BATCH, scan_batch and DEBUG HYBRID-SNAPSHOT SCAN-BATCH removed (debug.c help too). hybrid_snapshot.h section 'A write inside the window' rewritten around one table of the four positions of p; docs/hybrid-snapshot.md updated. Bench scripts: run.sh config hybrid-w<W>[b<B>][q<M>] (b optional), stress169.sh takes W or W:B and TREE, run169-stress-table.py accepts names without b<B>. C unit test hybsnapWindowWaitTests: the announced bucket is lo + 8 (was lo + 20, outside a 17-bucket claim).

Verified locally (laptop, REDIS_TEST build, -Werror): redis-server test hybrid_snapshot 166 passed; ./runtest unit/hybrid_snapshot + unit/hybrid_snapshot_review with hybrid-snapshot yes, 107 ok, 0 err; wverify.sh 300k keys x 10 saves under colliding writes: 10/10 digests EQUAL after reload (449-662 pullbacks and 28-59 waits per save). Not done: AC 5 (the benchmark instance did not answer on 2026-12-09, ssh timed out), and the one-core half of AC 2 is by code reading only until the one-core cell runs. Full Tcl suite not run. Run 173 was committed in c7e2ef009.

2026-12-09, owner asked to rename the word cur to claim, with an exclusive end like hi (was: the last announced bucket, inclusive). Announced positions are now [lo, claim); an empty claim is claim == lo (the lo - 1 special case in hybsnapScanUnclaim is gone). Shifted by one everywhere: hybsnapScanReach(sv, p, end) stores claim = end and lowers it to hi; hybsnapWindowYield takes p for ahead when claim <= p; hybsnapWindowCap raises hi to claim when claim > H and pauses the dict of position claim - 1; the end state is claim = pos_end. 'Claim' now means buckets only: hybsnapScanClaim(dict) is hybsnapScanTakeDict, and the comments and docs say the thread takes a dict. Header table and docs/hybrid-snapshot.md updated. Still unstaged. Verified on the renamed build: -Werror build, C unit tests 166 passed, wverify.sh 10/10 digests EQUAL (591-683 pullbacks, 32-52 waits per save).
<!-- SECTION:NOTES:END -->
