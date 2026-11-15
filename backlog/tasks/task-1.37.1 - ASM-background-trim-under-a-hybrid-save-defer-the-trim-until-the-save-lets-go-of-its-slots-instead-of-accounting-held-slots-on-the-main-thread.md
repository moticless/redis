---
id: TASK-1.37.1
title: >-
  ASM background trim under a hybrid save: defer the trim until the save lets go
  of its slots, instead of accounting held slots on the main thread
status: In Progress
assignee: []
created_date: '2026-11-14 09:59'
updated_date: '2026-11-15 13:39'
labels:
  - hybrid-snapshot
  - cluster
  - asm
  - perf
dependencies: []
references:
  - src/cluster_asm.c asmTriggerBackgroundTrim
  - src/cluster_asm.c asmTrimJobAccountHeldSlot
  - src/cluster_asm.c asmTrimJobProcessPending
  - src/hybrid_snapshot.c hybsnapScanFreezeStore
  - src/hybrid_snapshot.c hybsnapScanCompleteSlot
  - src/lazyfree.c freeDetachedDictAsync
parent_task_id: TASK-1.37
priority: medium
ordinal: 64000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Why: when an ASM background trim (migration cleanup, SFLUSH) runs while a hybrid save is in progress, asmTrimJobAccountHeldSlot (src/cluster_asm.c) walks every key of every trimmed slot whose dict the save still holds (refcount > 1), on the main thread, in one event-loop iteration, to compute the key-size / alloc-size histogram deltas. Without a save the trim is O(1) per slot on the main thread and the histogram pass runs on BIO (asmTrimJobPopulateDeltaHistograms). With many keys in slots the save has not reached yet (e.g. ~10M keys over thousands of held slots) that walk is a main-thread stall of seconds. The overlap is not exotic: a replica full sync, a scheduled BGSAVE or a failed import's trim on the destination can each meet a save.

Why the walk is on the main thread (TASK-1.37): a held dict is not final at trim time. The main thread keeps writing the save's overlay buckets back into it until the save completes the slot, and the raw dict shows the fork-instant layout. A BIO walk races the write-back and counts the wrong keys; the live, overlay-aware view only exists on the main thread.

Direction (replaces the earlier "account on BIO at slot completion" idea): do not trim a held slot at all until the save lets go of it. ASM already has deferred trims (pending_trim_jobs), and a slot in a trim job is already handled everywhere: writes refused (CLUSTER_REDIR_TRIMMING), dbSize excludes it, RDB / AOF rewrite and a hybrid save skip it, re-import and CLUSTER SETSLOT refused. Waiting costs no memory: the save's reference keeps the dict alive until hybsnapScanCompleteSlot anyway. Once no slot of the job is held (refcount 1), the stock background trim runs: O(1) moves, histograms on BIO.

Steps:
1. (done) A save leaves the slots under a trim at the fork instant out of its freeze (skip_dicts in the scan, trim_slots of the save): it never holds them, so a deferred trim cannot be starved by back-to-back saves, and the save no longer walks keys it skips.
2. (done) asmTrimJobStart parks a background trim of slots no longer served (migration_cleanup: migration cleanup, failed import, TRIMSLOTS) whose slots a running hybrid save holds in save_held_trim_jobs; asmBeforeSleep starts it once every slot is released. The job is already started for everything else (TRIMSLOTS propagated by the caller as before, slots counted as under trim), only the move waits.
3. (reduced) SFLUSH cannot wait: its slots are still served, and a deferred flush would let reads see the flushed keys. It keeps asmTrimJobAccountHeldSlot and the detached-dict skip in asmTrimJobPopulateDeltaHistograms (debug-asserted to be the only caller); SFLUSH is EXPERIMENTAL and not built by default. So nothing to delete; left as is unless SFLUSH graduates, then account its held slots differently (e.g. on BIO at slot completion, the earlier idea).

Behavior notes:
- A replica's master stream for deferred slots is blocked (BLOCKED_POSTPONE_TRIM) for the longer window; rare (migrate away and back within one save). asmTriggerBackgroundTrim unblocks it when the deferred trim runs.
- Module trim event (CLUSTER_SLOT_MIGRATION_TRIM_BACKGROUND) fires when the deferred trim actually runs.
- No client waits on a migration_cleanup job (client_id is CLIENT_ID_NONE on those paths); the SFLUSH reply is unaffected.
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 A save started while a trim is under way freezes none of the trimmed slots' dicts; its dump and its 'keys skipped' count match the classic save (test in tests/unit/hybrid_snapshot.tcl)
- [x] #2 A background trim of slots no longer served (migration cleanup, failed import, TRIMSLOTS) whose slots a running hybrid save holds is deferred and starts once the save has released every one of them; the trim does no per-key work on the main thread
- [x] #3 asmTrimJobAccountHeldSlot is reached only by SFLUSH (slots still served, cannot wait; debug-asserted); key-size histograms equal a recount after a deferred trim (DEBUG KEYSIZES-HIST-ASSERT)
- [x] #4 A replica's deferred trim is not cancelled by the replica's pending-job cancel, and TRIMSLOTS is propagated once per job
- [x] #5 Tests: the trim waits for the save and then completes, on the source and on a replica; a save started during a trim holds none of its slots, so back-to-back saves cannot starve a deferred trim
- [ ] #6 TSan and ASan clean on the cluster trim tests; hybrid_snapshot and atomic-slot-migration suites pass with hybrid-snapshot yes
- [x] #7 docs/hybrid-snapshot.md describes how a trim meets a save (deferred, slots left out of the freeze, SFLUSH the exception)
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-11-15 step 1 implemented (not committed): scan ctx skip_dicts / skipped_keys, the freeze leaves out dicts of slots under a trim job at the fork instant; the save's trim_slots is passed as skip_dicts and freed after the freeze; hybsnapSaveSlotTrimmed and its per-key checks in hybsnapSaveDispatch / hybsnapSaveEmitKey removed; keys_skipped is the freeze's count. New test 'a save started during a trim holds none of the trimmed slots' (fails without the change: 2636 dicts frozen vs 1332).

2026-11-15 step 2 implemented (not committed): cluster_asm.c save_held_trim_jobs; asmTrimJobStart defers a bg trim with migration_cleanup when asmTrimJobHeldBySave (refcount > 1 on a slot's keys dict, resumable cursor held_range/held_slot); asmBeforeSleep -> asmTrimJobProcessSaveHeld starts it when released; isSlotInTrimJob / asmIsTrimInProgress include the list; asmCancelTrimJobs empties it (flush, full sync, CLUSTER RESET), asmCancelPendingTrimJobs (replica) does not; log line + INFO cluster_slot_migration_bg_trim_deferred. SFLUSH (migration_cleanup 0, slots still served) is not deferred: deferring it would let reads see flushed keys; it keeps the main-thread walk, debug-asserted to be the only caller. SFLUSH is EXPERIMENTAL (not generated into commands.def), so no SFLUSH test runs here. Tests: trim-under-save rewritten (migrates 8192-16383, the scan's last half; deferred, raw keys via INFO keyspace since COUNTKEYSINSLOT reports 0 for unserved slots, histograms recounted, no retained dicts); new replica TRIMSLOTS test (start_cluster 2 1). Suites: C unit 227, hybrid 96 + replica test ok, ASM hybrid 109, ASM classic 107. Open: AC #6 TSan/ASan.
<!-- SECTION:NOTES:END -->
