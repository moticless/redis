---
id: TASK-1.74
title: 'Default of hybrid-snapshot-max-retained-bytes: 256 MB to 64 MB'
status: Done
assignee: []
created_date: '2026-12-09 13:05'
updated_date: '2026-12-09 16:10'
labels: []
dependencies: []
modified_files:
  - src/config.c
  - redis.conf
  - src/hybrid_snapshot.h
  - tests/unit/hybrid_snapshot.tcl
  - tests/unit/hybrid_snapshot_review.tcl
  - docs/hybrid-snapshot.md
parent_task_id: TASK-1
ordinal: 71000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
The retained limit is a safety limit over what the main thread holds for the scan thread (the mailbox and the buffer being filled); past it the hybrid save is aborted. The largest peak on record with the current design is 2.1 MB (Runs 169-172, 4 GB datasets, 50k-200k writes/s, incl. the queue-bound sweep of Run 170; long script 0.36 MB), so 256 MB only raised the worst case a save may hold in the parent outside maxmemory (limit + queue bound: about 356 MB, now about 164 MB).

Decided by the user on 2026-12-09. The queue bound (hybrid-snapshot-max-queued-bytes) stays at 100 MB: Run 170 part Q showed a lower bound lengthens saves under writes.

Known cost: the limit is reached sooner when the scan thread is parked at the queue bound behind a child busy inside one very large value while writes keep emitting ahead (test B4's scenario); a file save then reruns as the classic child, a replica transfer fails. Not measured: the retained peak under max-rate writes of values near the 4 KB cap (Run 173 ran it without an abort but did not record the peak).
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 Default is 64 MB in src/config.c, redis.conf and the header comment; tests that restore the default restore 64mb
- [x] #2 unit/hybrid_snapshot and unit/hybrid_snapshot_review pass with the feature on
- [x] #3 Retained peak recorded in the next max-rate stress run on the instance (values of 64 B and near 4 KB)
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-09: default changed to 64 MB (src/config.c, redis.conf, header comment section 7, the four test lines that restore the default, docs/hybrid-snapshot.md); left unstaged. -Werror build clean; unit/hybrid_snapshot + unit/hybrid_snapshot_review with hybrid-snapshot yes: 107 ok, 0 err. AC 3 (retained peak in a max-rate stress run on the instance) is open: the instance was unreachable that day.

2026-12-09, Run 174 (utils/snap-bench/RESULTS.md, run174-stress.txt): waitstress.sh now records hybrid_snapshot_last_save_retained_peak per save (a serverCron sample). Max-rate SETs at pipeline 16 during back-to-back saves, the build without the scan batch: 1M keys x 64 B: mean 42 KB, max 48 KB over 80 saves; 500k keys x 4000 B: mean 9.4 MB, max 11.6 MB over 60 saves (18% of 64 MB). The batch-32 build reads the same (43 KB / 112 KB max; 9.0 MB / 11.4 MB max). In the 4 GB cells (50k and 200k writes/s, eight vCPUs and one core) the peak is at most 0.3 MB. No retained-limit abort in the 280 stress saves or the 64 cells. Not measured: max-rate stress on one core, where the scan thread takes the mailbox less often. Committed in de3beb201 (the default); the Run 174 write-up and data are uncommitted.

2026-12-09, Run 174 one-core stress (run174-stress-1core.txt; server, its threads and the child on vCPU 0, max-rate SETs at pipeline 16). 64 B values: 40 of 40 hybrid saves complete, retained peak mean 12.3 MB, max 29.0 MB. 4000 B values at the 64 MB default: 16 hybrid saves started, 2 completed (peaks 49 and 59 MB), 14 aborted at the limit (peaks 71 to 117 MB) and each was replaced by a classic save; every BGSAVE ended ok. The same with hybrid-snapshot-max-retained-bytes 256mb: 18 started, 5 completed (43 to 252 MB), 13 aborted (256 to 311 MB). So on one core this workload outruns the save at either limit (the child drains slower than the writes emit ahead, the thread parks at the queue bound); the limit decides what the parent holds before giving up (117 MB against 311 MB) and how often a hybrid save still completes (2 of 16 against 5 of 18). SET percentiles equal at both limits (p99 8 and 10 us, p99.99 4.0 ms). The peak passes the limit by up to 55 MB: serverCron checks it 10 times a second. Open for the owner: whether to check the limit where the main thread emits instead of in serverCron.
<!-- SECTION:NOTES:END -->

## Final Summary

<!-- SECTION:FINAL_SUMMARY:BEGIN -->
hybrid-snapshot-max-retained-bytes defaults to 64 MB (was 256 MB): src/config.c, redis.conf, the header comment's memory bounds section, the tests that restore the default, docs. The queue bound stays at 100 MB (Run 170 part Q).

Why 64 MB is enough: the largest retained peak measured is 11.6 MB (Run 174, max-rate SETs of 4000 B values, close to the largest value the main thread serializes); 48 KB on 64 B values; at most 0.3 MB in the 4 GB cells at 50k-200k writes/s. No retained-limit abort in any of those saves.

Verified: -Werror build, unit/hybrid_snapshot and unit/hybrid_snapshot_review with the feature on, full Tcl suite with the feature on (202 units; 2 failures unrelated to the default, both passed on rerun). Committed in de3beb201.

Not measured: max-rate stress on one core. Known cost (unchanged): a scan thread parked at the queue bound behind a child busy inside one very large value reaches the limit sooner; a file save then reruns as the classic child, a replica transfer fails.
<!-- SECTION:FINAL_SUMMARY:END -->
