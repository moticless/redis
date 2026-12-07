---
id: TASK-1.68
title: >-
  Hybrid save abort: wake the scan thread's pipe wait at once instead of after
  up to 100 ms
status: Done
assignee: []
created_date: '2026-11-14 21:32'
updated_date: '2026-12-07 12:16'
labels:
  - hybrid-snapshot
  - perf
  - latency
dependencies: []
references:
  - src/hybrid_snapshot.c hybsnapOutDrain
  - src/hybrid_snapshot.c hybsnapScanAbort / hybsnapScanJoin
  - src/hybrid_snapshot.c hybsnapSaveAbort
modified_files:
  - src/hybrid_snapshot.c
  - tests/unit/hybrid_snapshot.tcl
  - docs/hybrid-snapshot.md
parent_task_id: TASK-1
priority: low
ordinal: 65000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Why: aborting a hybrid save (FLUSHALL, full-sync load, killRDBChild, the hybrid-snapshot-max-retained-bytes hard mark, a failed child) runs hybsnapScanAbort() on the main thread: it sets the abort flag and pthread_joins the scan thread (hybsnapScanJoin). The main thread blocks until the thread notices. Every wait of the thread checks the flag promptly (batch walk, hybsnapScanReach, hybsnapWalkerQuiesce, 10 ms slices of rdb-key-save-delay) except one: when the child does not read and the non-blocking pipes are full, hybsnapOutDrain() (src/hybrid_snapshot.c) checks the flag and then sleeps in poll(pipe fds, 100 ms). An abort that lands just after the thread entered that poll stalls the main thread for up to 100 ms, exactly in the situation where aborts are likely (a slow or stuck child, the queues near their bound).

Direction: give the save an abort wake-up fd (an eventfd or pipe; the scan ctx already owns an eventNotifier for completions, createEventNotifier in hybsnapScanCreate, which goes the other way) that hybsnapScanAbort() signals after setting the flag, and add it to the poll set in hybsnapOutDrain so the thread returns immediately. The 100 ms timeout can stay as a safety net.

Context: the rest of an abort's main-thread cost was reviewed on 2026-11-14 and is small: the window's overlay write-back (bounded by the credit window, about W..2W buckets), freeing mq (64 KB staging buffers, ~4k frees at the 256 MB hard mark), completing each held dict (up to 16384 per db in cluster mode); held dicts above the lazyfree threshold are freed on BIO (freeDetachedDictAsync).
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 An abort while the scan thread waits in hybsnapOutDrain for a child that does not read returns from the join without waiting for the poll timeout
- [x] #2 A test holds the child (pipes full), aborts the save and checks the abort's main-thread latency stays well under 100 ms
- [x] #3 No fd leaks: the wake-up fd is closed with the save, on every abort and failure path
- [x] #4 The hybrid unit suite, the C unit tests and the ASM suite under hybrid-snapshot yes pass; TSan clean on the abort tests
- [x] #5 The comment in hybsnapSaveAbort and the spec's abort description name the wake-up
<!-- AC:END -->

## Implementation Plan

<!-- SECTION:PLAN:BEGIN -->
1. Save owns a second event notifier (main thread -> scan thread), created and freed next to the completion notifier in hybsnapScanInit / hybsnapScanFree.
2. hybsnapScanAbort triggers it after setting the stop flag; hybsnapOutDrain adds its read fd to the poll set and returns -1 when it fires. The 100 ms timeout stays as a safety net.
3. Two debug counters (DEBUG HYBRID-SNAPSHOT STATS): aborts that ended the thread's pipe wait, and how long the last abort waited in the join.
4. Test: the existing "FLUSHALL while the scan thread waits at the queue bound (child stopped)" test also checks the wake-up fired, the join time, and the fd count.
5. Comment in hybsnapSaveAbort and the spec's abort description name the wake-up.
6. Verify: C unit tests, unit/hybrid_snapshot, ASM suite and replication with hybrid-snapshot yes; TSan on the abort tests.
<!-- SECTION:PLAN:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-07 implemented on branch hybrid-snapshot (uncommitted). The save owns a second event notifier, sv->wake (main -> thread), created and freed beside the completion notifier (hybsnapScanInit / hybsnapScanFree). hybsnapScanAbort triggers it after setting the stop flag; hybsnapOutDrain polls its read fd next to the pipes and returns -1 when it fires. The 100 ms timeout stays as a safety net (also the fallback when the notifier could not be created). Two debug counters in DEBUG HYBRID-SNAPSHOT STATS: hybrid_snapshot_abort_wakeups (aborts that ended the thread's pipe wait) and hybrid_snapshot_last_abort_join_us.

Test: the existing 'FLUSHALL while the scan thread waits at the queue bound (child stopped)' test now also asserts the wake-up counter rose by one, the join took under 50 ms, and the server's fd count is back to its value before the save. Checked that it discriminates: with the trigger line disabled the test fails on the counter (0 instead of 1).

Verified: build clean under -Werror; C unit tests 160 of 160; unit/hybrid_snapshot 97 ok and unit/cluster/atomic-slot-migration 122 ok with hybrid-snapshot yes. AC #3 holds by construction for the other paths: the notifier is freed in hybsnapScanFree, the one place the scan state is freed; the fd count is tested on the FLUSHALL abort path only. AC #4 TSan: a first run built with jemalloc reported races only inside jemalloc's own code (not the CI configuration); the CI configuration (USE_JEMALLOC=no) run is pending.

TSan, CI configuration (make SANITIZER=thread USE_JEMALLOC=no, malloc=libc, run with address randomization off because this kernel's layout stops the TSan runtime at startup): the FLUSHALL and the SHUTDOWN NOSAVE queue-bound tests pass with no race reported.
<!-- SECTION:NOTES:END -->

## Final Summary

<!-- SECTION:FINAL_SUMMARY:BEGIN -->
An abort no longer waits out the scan thread's 100 ms poll when the child does not read its pipes. The save owns a wake-up notifier (sv->wake): hybsnapScanAbort triggers it after setting the stop flag, and hybsnapOutDrain polls it beside the two pipes and returns at once. The timeout stays as a safety net.

Added: debug counters hybrid_snapshot_abort_wakeups and hybrid_snapshot_last_abort_join_us; asserts in the existing stopped-child FLUSHALL test (wake-up fired, join under 50 ms, fd count restored); the abort paragraph and counter table in docs/hybrid-snapshot.md.

Verified: -Werror build, C unit tests 160/160, unit/hybrid_snapshot 97 ok, unit/cluster/atomic-slot-migration 122 ok (hybrid-snapshot yes), the test fails with the trigger disabled, TSan (libc malloc) clean on the two queue-bound abort tests. Not measured: a before/after join time. Uncommitted on branch hybrid-snapshot as of 2026-12-07.
<!-- SECTION:FINAL_SUMMARY:END -->
