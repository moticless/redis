---
id: TASK-1.68
title: >-
  Hybrid save abort: wake the scan thread's pipe wait at once instead of after
  up to 100 ms
status: To Do
assignee: []
created_date: '2026-11-14 21:32'
labels:
  - hybrid-snapshot
  - perf
  - latency
dependencies: []
references:
  - src/hybrid_snapshot.c hybsnapOutDrain
  - src/hybrid_snapshot.c hybsnapScanAbort / hybsnapScanJoin
  - src/hybrid_snapshot.c hybsnapSaveAbort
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
- [ ] #1 An abort while the scan thread waits in hybsnapOutDrain for a child that does not read returns from the join without waiting for the poll timeout
- [ ] #2 A test holds the child (pipes full), aborts the save and checks the abort's main-thread latency stays well under 100 ms
- [ ] #3 No fd leaks: the wake-up fd is closed with the save, on every abort and failure path
- [ ] #4 The hybrid unit suite, the C unit tests and the ASM suite under hybrid-snapshot yes pass; TSan clean on the abort tests
- [ ] #5 The comment in hybsnapSaveAbort and the spec's abort description name the wake-up
<!-- AC:END -->
