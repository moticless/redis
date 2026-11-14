---
id: TASK-1.37.1
title: >-
  ASM background trim under a hybrid save: account the save-held slots off the
  main thread
status: To Do
assignee: []
created_date: '2026-11-14 09:59'
labels:
  - hybrid-snapshot
  - cluster
  - asm
  - perf
dependencies: []
references:
  - src/cluster_asm.c asmTrimJobAccountHeldSlot
  - src/hybrid_snapshot.c hybsnapScanCompleteSlot
  - src/lazyfree.c freeDetachedDictAsync
parent_task_id: TASK-1.37
priority: low
ordinal: 64000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Why: when an ASM background trim (migration cleanup, SFLUSH) runs while a hybrid save is in progress, asmTrimJobAccountHeldSlot (src/cluster_asm.c) walks every key of every trimmed slot whose dict the save still holds (refcount > 1), on the main thread, in one event-loop iteration, to compute the key-size / alloc-size histogram deltas. Without a save the trim is O(1) per slot on the main thread and the histogram pass runs on BIO (asmTrimJobPopulateDeltaHistograms). With many keys in slots the save has not reached yet (e.g. ~10M keys over thousands of held slots) that walk is a main-thread stall.

Why it is on the main thread today (TASK-1.37): a held dict is not final at trim time. The main thread keeps writing the save's overlay buckets back into it after the move (kvstoreOverlayDrain, kvsoRelease) until the save completes the slot, and the raw dict shows the fork-instant layout where buckets are still overlayed. A BIO walk then races the write-back (TSan caught it) and counts deleted-after-freeze keys while missing added ones. The live, overlay-aware view only exists on the main thread before the move.

The dict is final at hybsnapScanCompleteSlot (src/hybrid_snapshot.c): overlay written back, scan thread done. There a large dict the save is the last to hold is already handed to BIO to be freed (freeDetachedDictAsync, src/lazyfree.c), so the natural direction is to compute the histogram deltas on BIO at that point. That needs: a link from a detached dict to its trim job (or to the target kvstore), the trim job's completion (apply deltas, bg_trim_running--, client reply) waiting for its outstanding held dicts or a separate late-delta completion, and the histograms over-counting the trimmed keys until the save passes those slots (debug histogram checks already suspended while bg_trim_running > 0; INFO keysizes would over-count meanwhile). The SFLUSH / trim reply should not wait for the save.

Trigger to pick this up: a benchmark of an ASM trim (or SFLUSH of many slots) during a hybrid save on a large dataset shows a main-thread stall that matters. Until then the current behavior is correct, and it only hits when a trim overlaps a save.
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [ ] #1 A benchmark measures the main-thread latency of a background trim of many slots during a hybrid save on a large dataset, before and after
- [ ] #2 After the change the trim does no per-key work on the main thread for slots the save holds
- [ ] #3 Key-size and alloc-size histograms end equal to a recount once the save completes and the trim finishes (debug histogram assertions pass)
- [ ] #4 The trim / SFLUSH client reply does not wait for the save to pass the held slots
- [ ] #5 TSan and ASan clean on the trim-under-save cluster test in tests/unit/hybrid_snapshot.tcl, extended to cover the deferred accounting
- [ ] #6 docs/hybrid-snapshot.md describes how a trim under a save accounts and frees the held slots
<!-- AC:END -->
