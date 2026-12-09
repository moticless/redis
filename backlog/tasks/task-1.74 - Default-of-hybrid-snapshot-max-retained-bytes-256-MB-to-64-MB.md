---
id: TASK-1.74
title: 'Default of hybrid-snapshot-max-retained-bytes: 256 MB to 64 MB'
status: In Progress
assignee: []
created_date: '2026-12-09 13:05'
updated_date: '2026-12-09 13:10'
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
- [ ] #3 Retained peak recorded in the next max-rate stress run on the instance (values of 64 B and near 4 KB)
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-09: default changed to 64 MB (src/config.c, redis.conf, header comment section 7, the four test lines that restore the default, docs/hybrid-snapshot.md); left unstaged. -Werror build clean; unit/hybrid_snapshot + unit/hybrid_snapshot_review with hybrid-snapshot yes: 107 ok, 0 err. AC 3 (retained peak in a max-rate stress run on the instance) is open: the instance was unreachable that day.
<!-- SECTION:NOTES:END -->
