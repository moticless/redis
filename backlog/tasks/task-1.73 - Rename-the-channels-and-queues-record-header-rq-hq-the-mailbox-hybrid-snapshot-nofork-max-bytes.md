---
id: TASK-1.73
title: >-
  Rename the channels and queues: record / header (rq, hq), the mailbox,
  hybrid-snapshot-nofork-max-bytes
status: Done
assignee: []
created_date: '2026-12-09 12:48'
updated_date: '2026-12-09 12:53'
labels: []
dependencies: []
modified_files:
  - src/hybrid_snapshot.c
  - src/hybrid_snapshot.h
  - src/config.c
  - src/server.h
  - redis.conf
  - tests/unit/hybrid_snapshot.tcl
  - docs/hybrid-snapshot.md
  - utils/snap-bench/run.sh
  - utils/snap-bench/queuebound.sh
  - utils/snap-bench/cmdbench.sh
parent_task_id: TASK-1
ordinal: 70000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
"Small" and "big" named both the value classes and the two pipes to the child, and "big" collides with existing Redis vocabulary (big keys, --bigkeys, BigRedis). The three queue names (mq, oq, bq) also read as three siblings, though one is a hand-off between threads and two are pipe backlogs.

Rename by content, no behaviour change:
- pipes / channels: small -> record (serialized records, BUFFER), big -> header (kvobj header copies, KVOBJ, END, ABORT); queues oq -> rq, bq -> hq; fds pipe_rd/pipe_wr -> rec_rd/rec_wr, big_rd/big_wr -> hdr_rd/hdr_wr; HYBSNAP_SMALL_BACKLOG / _WAIT_MS -> HYBSNAP_RECORD_*; the oq_ prefix stays for what both queues share (limit, pool, bytes).
- the main thread's queue mq -> mailbox (mailbox_lock, mailbox_bytes, mailbox_ready); it stays one queue.
- values keep their class names (NOFORK / FORK); the config that decides the class becomes hybrid-snapshot-nofork-max-bytes (was hybrid-snapshot-small-max-bytes; not in upstream yet).

Decided with the user on 2026-12-09 after weighing simple/complex, class names for the pipes, and q1/q2.
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 No identifier, config name or comment in src/ uses small/big for the pipes, queues or value classes (plain-English uses about sizes may stay)
- [x] #2 Config is hybrid-snapshot-nofork-max-bytes in config.c, redis.conf and the Tcl tests
- [x] #3 -Werror build clean, C unit tests pass, unit/hybrid_snapshot and unit/hybrid_snapshot_review pass with the feature on
<!-- AC:END -->

## Final Summary

<!-- SECTION:FINAL_SUMMARY:BEGIN -->
Renamed, no behaviour change (2026-12-09, left unstaged for review):
- pipes/channels small -> record, big -> header; queues oq -> rq, bq -> hq (rq_head_off, hq_head_off, rq_bytes); fds rec_rd/rec_wr, hdr_rd/hdr_wr; HYBSNAP_RECORD_BACKLOG, HYBSNAP_RECORD_WAIT_MS; shared-page field rec_queued; child locals rec_total/rec_seen/rec_open/rec_ready/hdr_ready/hdrbuf; oq_limit/oq_pool/oq_bytes kept for what both queues share.
- mq -> mailbox (mailbox_lock, mailbox_bytes, mailbox_ready, hybsnapSaveMailboxPushLocked); still one queue.
- config hybrid-snapshot-small-max-bytes -> hybrid-snapshot-nofork-max-bytes (server.hybrid_snapshot_nofork_max_bytes) in config.c, server.h, redis.conf, tests/unit/hybrid_snapshot.tcl and the snap-bench scripts that pass it.
- comments in hybrid_snapshot.c and the header comment of hybrid_snapshot.h reworded (values by class name NOFORK / FORK); docs/hybrid-snapshot.md given the same names except its figure caption, which describes the image as drawn.
Left as is: plain-English "small"/"large" about sizes (redis.conf prose, test names), historical records (RESULTS.md, run*.txt, poc-*.md, old backlog tasks, the blog draft, .worktrees/arg-arena).
Verified: -Werror build clean; redis-server test hybrid_snapshot 166/166; unit/hybrid_snapshot + unit/hybrid_snapshot_review with hybrid-snapshot yes: 107 ok, 0 err.
<!-- SECTION:FINAL_SUMMARY:END -->
