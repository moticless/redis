# Hybrid snapshot review

Branch `moticless/hybrid-snapshot-review` at `e92535702`, against merge-base `0d6266f2d` (redis/redis).
Review only: no source, test or doc was changed.

**How this was done.** The spec and headers were read first, then the code in five slices (scan
engine and credit window; kvstore overlay and dict hooks; save orchestration, channels and child;
arena, placement, clone and epochs; ASM, module API and tests), plus a cross-cutting pass on naming,
API, docs and upstream overlap.

**What was run.**
- `./src/redis-server test hybrid_snapshot`: 227 passed.
- `./runtest --single unit/hybrid_snapshot --config hybrid-snapshot yes`: all passed, 97 `[ok]`,
  6 min 48 s. The SFLUSH block was skipped ("experimental test not allowed"), so SFLUSH as an
  active trim did not run.
- Two bugs were reproduced with ad-hoc scripts (marked **reproduced** below).

**What was not run.** The ASM suite, the whole test suite with the config on, 32-bit. ASan and
TSan were run later, see the verification pass. Every finding not marked reproduced or listed
there is from reading the code.

Confidence is stated per finding: **high** (code path read end to end, or reproduced), **medium**
(mechanism read, trigger plausible but not exercised), **low** (hazard seen, no concrete trigger
found).

---

## Status of every item (updated 2026-11-24)

Commits are on `moticless/hybrid-snapshot-merge-upstream`; `snapshot-hybrid-bgsave` is at `521e68c4d`
and has all of them except `ef98ae016`. Nothing is pushed. The tables below carry the same marks in a
Status column.

| Item | Status | Commit or note |
|---|---|---|
| B1 EXEC use-after-free | Done | `f1e761b63` |
| B2 SCAN misses keys | Done | `abb354348` |
| B3 AOF rewrite retries after an abort | Done | `3551c965f` |
| B4 huge value fails the save | Done | `f95edc9df`, `474bdbac4`, `b0ecaf8c7`: runs again as the classic child. No spill file (decided) |
| B5 section closed mid-command | Done / contract | `e14f78371`; the module-thread part is contract rule 5 (`36fa37e90`), not enforced |
| B6 section open across the poll | Not reproduced | its test passes; wait raised in `14b73e269` |
| B7 metadata + LISTPACK_EX | Done | `75ff3a1e8` |
| B8 emit-ahead ignores serializer config | Done | `ebe3cf7c8` |
| B9 module APIs in the no-keyspace child | Done | `d8651b7fe`; `RM_RdbSave` not checked |
| B10 stale READ handle | Contract | rule 4 (`36fa37e90`), not enforced |
| B11, B15, B17, B20, B26 | Done | `d8651b7fe`, `f22daaa31` |
| B12 | Gone | `e14f78371` removed the grant code |
| B18, B25 | Partly | `d8651b7fe`; see the smaller-findings table |
| B13, B14, B16, B19, B21, B22, B23, B24 | Open | |
| S1 scope cut | Partly | non-source files cut (`ef98ae016`, merge branch only); the code cuts need a decision |
| S2 serializer config in the rio | Done | `ebe3cf7c8` |
| S3, S4, S5 | Open | need a decision |
| S6 naming | Done | `364cf1c90` .. `61ec92e5f`; left: the class predicates, `ext_word` / `ext` |
| S7 config and INFO | Partly | `df6e1aa27`; left: abort reason, time at the queue bound, latency sample |
| S8 header API | No change | looked at, kept as is |
| D1, D2 | Done | `32f9e1176`, `61ec92e5f` |
| D3 stale statements | Done | `3cdea70f7`; the PNG is not redrawn |
| U1 PR split | Open | needs a decision |
| U2 merge upstream | Done | `b5074dfc5` |
| U3 tests and CI | Done | `5fc698866` (jobs not run on GitHub), `521e68c4d`; full suite and sanitizers rerun at `521e68c4d` |
| U4, U5 | Open | |


## Verification pass (added after the review)

Done on branch `moticless/hybrid-snapshot-review-verify`: one debug assert
(`debugServerAssert(orig->refcount == 1)` in `hybsnapOverlayFreeOriginal`) and a new test file,
`tests/unit/hybrid_snapshot_review.tcl`. Each test states what the spec promises, so a failing test
confirms its finding. Run with
`./runtest --single unit/hybrid_snapshot_review --config hybrid-snapshot yes`.

| Finding | Plain release build (jemalloc) | ASan (libc) | TSan (libc) |
|---|---|---|---|
| B1 EXEC use-after-free | server panics, `illegal decrRefCount ... refcount 0 #object.c:774`, no gdb | `heap-use-after-free`: read in `decrRefCount` ← `freePendingCommand` ← `discardTransaction` ← `execCommand` (`multi.c:260`); freed by `kvsoWriteBack` (`kvstore_overlay.c:325`) ← `hybsnapSectionGrant` ← `execCommand` (`multi.c:228`) | not run |
| B2 SCAN misses keys | fails, 957 of 1000 | fails, 950 | fails, 959 |
| B3 AOF hard mark | fails: status `ok`; 13 to 15 rewrites started in 5 s, nearly all aborted | same | same (11 in 5 s) |
| B7 metadata + field TTL | fails: placement reports 2 violations, `rdb_last_bgsave_status:err` | skipped, no arena | skipped, no arena |
| B8 no-compress replica | fails: 972 keys emitted ahead, 1028 of 2000 values uncompressed | fails | fails |
| B6 idle-expiry stall | **not reproduced**: 0 stalls in the test; a probe with W = 16 gave 212 ms stalled against 328 ms of expire-cycle CPU | passes | passes |

- **B1 is timing-dependent.** On a plain build it crashed on some runs and passed silently on
  others, as it did under ASan (one of two runs reported). The test's EXEC now outlasts the scan.
- **The new assert fires on the B1 test** with `-DDEBUG_ASSERTIONS` (`hybrid_snapshot.c:959`). The
  existing suite passes on that build, so the existing harness does not reach this path; the claim
  in B1 below that the assert would have caught it there was wrong.
- **B6 is downgraded to unconfirmed.** The mechanism reads as described, but the stall never
  exceeded the time the server spent expiring, so either the fast cycle does not open a section in
  practice or the loop does not sleep while expiry is pending. Treat it as a question.
- **Existing suite, `unit/hybrid_snapshot`:** ASan 86 ok, no report. TSan 86 ok, one report: the
  known race at `src/cluster.c:114` in `createDumpPayload`. The other scan-thread reads of globals
  listed below (`lfu_decay_time`, `unixtime`) were not reported; the suite does not run an LFU
  policy during a save.
- **C unit tests:** no ASan or TSan report. One test fails on both sanitizer builds ("kvobjAddEpoch
  works in place and into a new allocation") because it requires spare bytes in the allocation,
  which sanitizer mallocs do not give. A test assumption, not a bug.
- **Sanitizer builds have no arena** (`MALLOC=libc`), so arena, placement and fork-visibility code
  is not covered by any sanitizer run.
- **Build trap:** `make SANITIZER=...` after a plain build silently produces an uninstrumented
  binary, because `src/.make-settings` restores an empty `CFLAGS`. Remove that file or run
  `make distclean` first; check with `nm src/redis-server | grep -c __asan`.
- Not covered by a test: B4, B5, B9 to B12 and the smaller findings.

### Fixes on the verify branch (added later)

Each fix is one commit on `moticless/hybrid-snapshot-review-verify`; its test in
`tests/unit/hybrid_snapshot_review.tcl` passes after it.

| Finding | Commit | Fix |
|---|---|---|
| B1 | `f1e761b63` | The window moves only before the event loop sleeps (the prototype below), so no write-back runs while a queued argv holds a kvobj. |
| B2 | `abb354348` | `kvsoScan` hands out a bucket the dict has no entry for at that bucket's cursor position. |
| B3 | `3551c965f` | `hybsnapOnChildEnd` sets the AOF failure status and failure count on a hard-mark abort. |
| B5 (part), B12 | `e14f78371` | Grant code removed (`hybsnapSectionGrant`, `hybsnapWindowRefill`, the midpoint, `snap_save_window_grants`), so B12 no longer exists. Slot completions (`hybsnapScanAeHandler`) do nothing while a command lets the event loop run (busy script, `RM_Yield`); the section is not closed there either. The spec's section 3, invariants, glossary and INFO table describe the section-long window. |
| B7 | `75ff3a1e8` | `hybsnapPlaceValue` after a hash converts to LISTPACK_EX. |
| B9 | `d8651b7fe` | In a no-keyspace child `RM_GetServerInfo` returns only the sections that do not read the keyspace, `RM_SignalModifiedKey` does nothing, and arena placement is turned off. `RM_RdbSave` still not checked. |
| B11 | `d8651b7fe` | A failed launch of a pipe-shape diskless sync closes the child's ends of both pipes. No test (needs a fork failure). |
| B17 | `d8651b7fe` | `save-small-max-bytes` capped at 1 GB. The 32-bit KVOBJ count in END is unchanged. |
| B18 | `d8651b7fe` | The scan thread blocks SIGALRM. `killThreads()` still does not know the thread. |
| B25 | `d8651b7fe` | The leftover "slot alloc_size drift" log line is removed. `hybsnapKvobjIsWritable` opening a section is unchanged. |
| B4 | `f95edc9df`, `474bdbac4`, `b0ecaf8c7` | A hybrid save to a file (RDB or AOF base) aborted at the hard mark runs once more as the classic fork child and is not reported as failed; `snap_hard_mark_fallbacks` counts it. This replaces the failure status of the B3 fix. A transfer to sockets still ends at the mark. A save with a replica's filter is not restarted (its replicas ask again and get the classic save). |
| B15 | `f22daaa31` | A save the scan thread stopped for a failure of its own is reported as failed (it was neither ok nor err, so an automatic save would retry every tick). No test: the trigger needs fault injection. |
| B20 | `f22daaa31` | The hybrid slot-snapshot child fires no PERSISTENCE module events, as the classic one. |
| B26 | `f22daaa31` | A hard mark acted on after the child had finished cleanly does not start a classic save. No test (narrow race). |
| long script + hard mark | `e61648750` | Test only: the abort follows the script and a classic save replaces it. The overshoot inside the script stays (an abort must not run inside a command). |
| test gap | `df45c2471` | `unit/other` "Don't rehash if redis has child process" failed under `--config hybrid-snapshot yes` (tables keep resizing by design); it now runs with the classic child. |
| new: eviction accounting | `ee45825b1` | Found by running the whole suite with `--config hybrid-snapshot yes` (6340 ok, one failure: `unit/maxmemory` "replica buffer don't induce eviction"). A running save held about 150 KB that the eviction calculation counted as dataset: the staging buffers of both threads, the pool of drained buffers (up to 16 x 80 KB) and the overlay's bucket index (64 KB at W = 2048). `hybsnapSaveOverheadBytes()` now covers them; measured residue about 3 KB. |
| B8, S2, the known `createDumpPayload` race | `ebe3cf7c8` | The serializer's settings travel with the rio (`RIO_FLAG_RDB_CFG`, `_COMPRESS`, `_LRU`, `_LFU` in `rio.h`). A hybrid save fixes them at start and sets them on every rio the parent writes to; `createDumpPayload` sets the flag instead of changing `server.rdb_compression`; a slot snapshot's RESTORE payload asks for no compression itself. `hybsnapRdbCfg`, the scan thread's thread-locals and the `thread_init` hook are removed. |

- B8 before the fix: 145 of 2000 values uncompressed with 1855 keys emitted ahead (window pinned to
  16 buckets). After: 2000 of 2000.
- The B8 test stopped reading when the save ended and could see a truncated stream; it now reads
  the whole payload.
- Two existing tests had thresholds set for W = 1024 and were loosened for W = 2048 (`5618def43`,
  `178583f15`).
- The two suite tests that asserted grants were rewritten: the MULTI/script race test keeps its
  digest check only, and the long-script test now states that the thread waits at its window until
  the script ends and the save then completes.
- B9's fix is covered by the `fork.nokeyspace` test child, which now calls both APIs; the test was
  not run against the code before the fix.

**Still open after these fixes**

- **B10** (a module READ handle goes stale after a write lookup of the same key) and **B5, the
  module-thread part**: decided as module contract rules (Moti, 2026-11-22), now rules 4 and 5 in
  section 7 of the spec and in the `RM_SetModuleOptions` comment. No code enforces them.
- **B4, the rest.** The fallback covers the abort. Not done: the scan thread spilling its queue to
  a side file at the queue bound, which would keep a save to disk hybrid; and an abort at default
  limits was not reproduced (see the measurements under B4). Decision (Moti, 2026-11-22): the
  fallback to the classic fork is enough as long as an overflow is unlikely; no spill file.
- **A long script and the hard mark.** `hybsnapSaveCron` does not run while a script runs, so the
  hard mark is checked only when an original is retained, not for the main thread's queue. The
  waiting scan thread forwards that queue, and run 166 saw 0.36 MB at most, so this is a question
  for the case where the child is slow to read.
- B13, B14 (unreachable today; the kvstore code has changed since the review), B16 (not a small
  change), B19 (low value), B21 (changes which modules force a classic save: a policy choice),
  B22 to B24 (operational or allocator-level) and the smaller docs findings: untouched.

---

## Prototype: the window moves only before the event loop sleeps (added after the review)

Committed on `moticless/hybrid-snapshot-review-verify` as `f1e761b63` (default W = 2048), finished
by `e14f78371` (grant code removed, tests and spec updated).

**Change.** EXEC and scripts no longer raise `hi` between statements. The write section closes only
just before the event loop polls (after `beforeSleep`'s early return for
`processEventsWhileBlocked`) and when a module thread releases the GIL, not at the end of each
command. A scan thread waiting at `hi` forwards the main thread's queue about once a millisecond.
About 15 lines changed in `server.c`, `multi.c`, `script.c` and `hybrid_snapshot.c`; the grant code
was removed afterwards (`e14f78371`). Five section counters were added to
`INFO persistence` (`snap_save_sections`, `snap_save_section_open_ms`, `snap_save_section_max_us`,
`snap_save_section_buckets`, `snap_save_section_crossed`).

**Tests** (at `d8651b7fe`, grants removed). The B1 test passes. C unit tests 227/227. The two tests
that asserted grants were rewritten; `unit/hybrid_snapshot` and the review tests pass.

**Sanitizers** (`MALLOC=libc`, so no hybrid arena). At `d8651b7fe` and again at `ee45825b1` (with
the B4 fallback, the small fixes and the eviction accounting), TSan and ASan each:
`unit/hybrid_snapshot`, `unit/hybrid_snapshot_review`, `unit/dump`, `unit/moduleapi/fork`, and at
`ee45825b1` also `integration/aof` and `unit/maxmemory`, with `hybrid-snapshot yes`: no errors, no
sanitizer reports (233 ok at `ee45825b1`). The `createDumpPayload` race no longer shows under TSan.
C unit tests: 168 of 169 pass under both; the one failure is "kvobjAddEpoch works in place and into
a new allocation", which fails only in sanitizer builds (not investigated).

**Benchmark, run 166** (c7i.4xlarge, snap-bench harness, 1 GB datasets, server on 8 vCPUs, tmpfs;
CSVs in `utils/snap-bench/run166*.csv`). Means of 3 repetitions from run 166b:

| dataset | rate | config | save s | main CPU s | PING p99 ms | load p99 / p99.9 ms | stalls | keys cloned |
|---|---|---|---|---|---|---|---|---|
| small | 50,000 | baseline W=1024 | 8.25 | 3.93 | 0.43 | 0.31 / 0.91 | 0 | 76 |
| small | 50,000 | prototype W=1024 | 8.41 | 3.98 | 0.40 | 0.30 / 0.69 | 0 | 95 |
| small | 50,000 | prototype W=2048 | 8.40 | 3.99 | 0.43 | 0.30 / 0.70 | 0 | 181 |
| small | 200,000 | baseline W=1024 | 7.75 | 5.65 | 0.45 | 1.09 / 1.17 | 0 | 308 |
| small | 200,000 | prototype W=1024 | 7.61 | 5.79 | 0.45 | 1.09 / 1.52 | 0 | 264 |
| small | 200,000 | prototype W=2048 | 7.71 | 5.49 | 0.46 | 1.09 / 1.33 | 0 | 631 |
| mixed | 50,000 | baseline W=1024 | 4.86 | 2.45 | 0.50 | 0.51 / 1.00 | 1 | 39 |
| mixed | 50,000 | prototype W=1024 | 4.95 | 2.54 | 0.48 | 0.40 / 0.77 | 2 | 35 |
| mixed | 50,000 | prototype W=2048 | 5.11 | 2.65 | 0.48 | 0.40 / 0.76 | 1 | 86 |
| mixed | 200,000 | baseline W=1024 | 4.88 | 4.12 | 0.62 | 1.28 / 1.56 | 2 | 160 |
| mixed | 200,000 | prototype W=1024 | 5.03 | 4.07 | 0.53 | 1.62 / 2.15 | 10 | 162 |
| mixed | 200,000 | prototype W=2048 | 5.11 | 4.13 | 0.49 | 1.32 / 1.75 | 2 | 305 |

- Client throughput and latency are the same in the three configs, within run-to-run spread.
- On `mixed` the prototype's save is 2 to 5% longer (about 0.1 to 0.25 s); the cause is not
  identified. On `small` there is no difference.
- Stalls are negligible everywhere (at most 10 per save, 2 ms in total). W = 2048 brings the
  prototype's stalls back to the baseline's count at no measurable cost.
- From run 166 (2 repetitions): W = 8192 has no stalls and no CPU cost but overlays ten times more
  buckets; W = 65536 costs 25 to 70% more main-thread CPU. Retained plus queued memory peaks stay
  under 7 MB in every cell.
- The section counters explain why 1024 is nearly enough: the prototype's longest section is 0.6 to
  2 ms and the scan thread covers roughly 700 to 1000 buckets per millisecond.

**The case the design gives up: one long script that writes during a save**
(`utils/snap-bench/run166-longscript.csv`; 5M keys, one EVAL overwriting N existing keys, 2
repetitions, values of the two repetitions shown):

| keys written | config | script time | save time | scan stalled |
|---|---|---|---|---|
| 500,000 | baseline | 1.12 / 1.16 s | 3.94 / 3.89 s | 0 |
| 500,000 | prototype W=1024 | 1.05 / 1.06 s | 5.07 / 4.80 s | 1.04 / 1.06 s |
| 2,000,000 | baseline | 3.68 / 3.73 s | 4.10 / 4.16 s | 0 |
| 2,000,000 | prototype W=1024 | 4.08 / 4.13 s | 6.92 / 6.96 s | 4.08 / 4.12 s |
| 4,000,000 | baseline | 6.52 / 6.33 s | 6.95 / 6.76 s | 0 |
| 4,000,000 | prototype W=1024 | 8.09 / 8.12 s | 9.53 / 9.44 s | 8.09 / 8.12 s |

- The scan thread waits for the whole script, so the save ends about one script-length later.
- The script itself is 11% slower at 2M writes and 25% slower at 4M: every key it writes is ahead
  of the thread and is serialized on the main thread, where the baseline's thread would have passed
  many of them already.
- No failure: the queue peak stays at 0.36 MB (the waiting thread forwards it), no hard-mark abort,
  every save `ok`. W = 2048 behaves the same as 1024 here.

**Not measured:** 4 GB datasets, cluster mode with many small slot dicts, long EXEC (expected to
behave like the script), module threads.

---

## Top 10, across correctness, simplification and the rest

| # | What | Kind | Why it ranks here | Status |
|---|---|---|---|---|
| 1 | Overlay write-back frees a fork-instant original that `c->argv` / MULTI / propagation still references: use-after-free in EXEC (B1) | bug, reproduced (panic) | Memory corruption in a mainstream flow (MULTI with SET during a save); usually silent | **Done** `f1e761b63` |
| 2 | SCAN misses keys inserted into an empty bucket inside the window (B2) | bug, reproduced (957 of 1000) | Breaks the SCAN guarantee for clients and `RM_Scan` | **Done** `abb354348` |
| 3 | Cut scope for a first upstream version: command-form AOF, `RM_ForkWithFlags`, the trim save-wait, detached dicts and store refcounts, epoch `IF_FREE`, DEBUG placement commands, bench/POC/backlog files (S1, U1) | simplification, upstreaming | Removes roughly 600 source lines, 6 concepts and about 190 non-source files from the PR, and takes several bugs with it | **Partly.** Bench/POC/backlog files cut (`ef98ae016`, merge branch only). The other cuts wait for a decision; U1 open |
| 4 | A hard-mark abort of a hybrid AOF rewrite is not a failure, so the rewrite restarts every cron tick; a single huge value under writes drives any save into the hard mark with no fallback (B3, B4) | bug | An operator-visible loop of fork, abort, kill; `MISCONF` for RDB | **Done** `3551c965f` (B3); `f95edc9df`, `474bdbac4`, `b0ecaf8c7` (B4: classic fallback; no spill file, decided) |
| 5 | Write-section lifetime in `beforeSleep`: closed in the middle of a command through `processEventsWhileBlocked`, and left open across the poll when no module is loaded (B5, B6) | bug | The first is a use-after-free for modules that yield; the second throttles the scan to W buckets per loop on an idle, expiry-heavy server | **Done** for the main thread: `e14f78371`, `f1e761b63`. B5 module-thread part is contract rule 5 (`36fa37e90`). B6 never reproduced; its test passes |
| 6 | Serializer configuration travels in the rio instead of thread-locals and the `server.rdb_compression` global (S2) | simplification that fixes bugs | One change fixes the known `createDumpPayload` race, the emit-ahead no-compress violation (B8) and removes the `rdb.c` hot-path hook | **Done** `ebe3cf7c8` |
| 7 | A hash on a key with module metadata that converts to LISTPACK_EX is placed in the arena; the child faults on it and every later save fails (B7) | bug | Persistent save failure until the key changes; one missing placement call | **Done** `75ff3a1e8` |
| 8 | Fold `hybsnapScanCtx` into `hybsnapSave`, drop the generation stamp, `cur_slot`, the overlay's own pause, and the dense overlay index (S3, S4) | simplification | About 250 lines and four concepts; the "generic scan engine" layer has one user | **Open**, needs a decision |
| 9 | Module contract holes: `RM_GetServerInfo` and `RM_SignalModifiedKey` unguarded in the no-keyspace child; a READ handle goes stale after a write lookup of the same key (B9, B10) | bug | A child crash for an opted-in module; a contract rule the spec does not state | **Done** `d8651b7fe` (B9, `RM_RdbSave` not checked); B10 is contract rule 4 (`36fa37e90`), not enforced |
| 10 | One vocabulary and one document: `snap_*` vs `hybsnap` vs `hybrid-snapshot-*`, `kvstoreSnap*` vs `kvstoreOverlay*` vs `kvso*`, "frozen" with two meanings; the design is written in four places (S6, D1) | naming, docs | Cheapest change for the largest gain in reviewability | **Done** `364cf1c90` .. `61ec92e5f` (S6); `32f9e1176` (D1, D2) |

---

## 1. Correctness

### B1. Overlay write-back raw-frees an original that still has other references. Confidence: high, reproduced.

- **Where:** `src/hybrid_snapshot.c:952-962` (`hybsnapOverlayFreeOriginal` calls
  `zfree(kvobjGetAllocPtr(orig))` whatever `orig->refcount` is); the clone forces `refcount = 1`
  (`src/hybrid_snapshot.c:847`). Reached from the grant drain: `multi.c:228` →
  `hybsnapSectionGrant` → `hybsnapWindowRefill` (`src/hybrid_snapshot.c:1272`) →
  `hybsnapSectionDrain` → `kvsoWriteBack` (`src/kvstore_overlay.c:325`).
- **Why a kvobj has refcount 2:** SET-family commands leave the dict's kvobj in `c->argv`
  (`src/t_string.c:188`, also 567, 800, 874, 1377). Inside MULTI that reference lives in the
  queued command's argv until `discardTransaction`. With AOF or a replication backlog,
  `alsoPropagate` holds one more until the outermost unit ends, which covers scripts and functions.
- **Scenario**, during a save, inside EXEC:
  1. `SET k v` with k's bucket ahead of `hi`: written in place, refcount 2.
  2. A grant between statements moves `hi` over the bucket.
  3. A later statement writes that bucket: the chain is cloned, the original is retained.
  4. The thread passes the bucket; the next grant's drain frees the original.
  5. At the end of EXEC `decrRefCount` runs on freed, possibly reused, memory. Propagation reads
     `argv[2]->ptr` from it as well, so garbage can reach the AOF and replicas.
- **Evidence:** `DEBUG SNAP-WINDOW-BUCKETS 16`, `rdb-key-save-delay 5000`, a MULTI of 40 rounds of
  1000 SETs with `DEBUG SLEEP` between rounds. A gdb breakpoint on `hybsnapOverlayFreeOriginal if
  refcount > 1` hit three times, then the server panicked with `illegal decrRefCount ... refcount 0
  #object.c:774`. A second, independent run (W = 256, SET then APPEND rounds) saw 37 frees with
  `refcount=2`, all with `server.in_exec=1`.
- **Not shown:** runs without gdb showed no visible symptom, so the corruption is usually silent.
  Wrong bytes in the AOF were not observed. The script variant was not run.
- **Same pattern:** `hybsnapKvobjStamp`'s realloc path (`src/hybrid_snapshot.c:2501-2519`) copies
  the refcount and frees the old allocation at section close. No way to reach it with an extra
  reference was found.
- **Fix direction:** the free and the clone honour the refcount, or SET does not share the kvobj
  with argv while a save runs. Moving `hi` only at `beforeSleep` (no grants) removes this path
  too, provided the waiting thread forwards `mq`; keep a refcount assert in the free either way.

### B2. SCAN misses keys that sit in an overlayed bucket with no originals. Confidence: high, reproduced.

- **Where:** `src/kvstore_overlay.c:598-615` (`kvsoScan`), `:555` (`kvsoNextBare`).
- **Mechanism:** a key inserted into a dict bucket that is empty and inside `[lo, hi)` lands in an
  overlayed bucket with no originals. `kvsoScan` emits such buckets only with the final batch
  (cursor returning 0). `dictScan` never calls back for an empty dict bucket, so the SCAN call that
  passes that position emits nothing. The write-back then installs the key behind the cursor, and
  when the cursor reaches 0 the bucket is no longer overlayed.
- **Result:** a key present from before `SCAN 0` until the cursor returns 0 is never returned. Same
  for `RM_Scan`.
- **Evidence:** 3000 keys, slow save, 1000 `SET new:i`, `SCAN 0 COUNT 1500`, let the save finish,
  continue to cursor 0. Hybrid on: 957 of 1000 new keys returned. Hybrid off: 1000 of 1000.
- **Fix direction:** after `dictScan`, look up the bucket(s) the cursor just visited in the overlay
  and emit those with no originals there, not at the end.
- **Test gap:** the unit test at `src/hybrid_snapshot.c:5128-5143` only checks keys that have
  originals.

### B3. A hard-mark abort of a hybrid AOF rewrite is not reported as failed and retries at once. Confidence: high (read).

- **Where:** `src/hybrid_snapshot.c:2766-2769`, `:3848-3854`; `src/aof.c:4051-4057`.
- `hybsnapSaveCron` ends the child with `killRDBChild()` (SIGUSR1) whatever the save kind.
  `backgroundRewriteDoneHandler` whitelists SIGUSR1, and `hybsnapOnChildEnd` sets the failure
  status only for an RDB file (`!hybsnapToSockets(sv) && !hybsnapIsAof(sv)`).
- **Scenario:** an automatic rewrite on growth under a write rate that crosses
  `hybrid-snapshot-max-retained-bytes`. The growth condition still holds on the next cron tick and
  `aofRewriteLimited()` never engages, so the server freezes, forks, aborts and kills about every
  100 ms. The spec (section 4) says the save is "reported as failed"; that holds for RDB only.
- The test at `tests/unit/hybrid_snapshot.tcl:1316` covers RDB only.

### B4. One huge value under writes fails the save, with no fallback. Confidence: medium (reasoned, not measured).

- **Where:** `src/hybrid_snapshot.c:2863-2891`, `:2751-2765`.
- While the child is inside one multi-GB value the scan thread parks at the queue bound and stops
  taking `mq`. The main thread keeps emitting ahead into `mq`, and `mq_bytes` counts toward the
  hard mark, so the save aborts once 256 MB accumulates.
- **Result:** `rdb_last_bgsave_status:err` and, with `stop-writes-on-bgsave-error yes`, `MISCONF`.
  It repeats on every retry; nothing falls back to the classic child. With B3 the AOF case loops.
- Design question more than a bug: should the hard mark fall back to a classic save once, or should
  the main thread stop emitting ahead (overlay instead) when `mq` is over a threshold?
- **Measured (verify branch, `d8651b7fe`):**
  - *Mechanism, scaled limits* (test "B4: writes while the child is busy inside one value do not
    fail the save" in `tests/unit/hybrid_snapshot_review.tcl`; queue bound 1 MB, hard mark 4 MB,
    child stopped to stand in for a child inside a huge value): the save aborts after 19,232 keys
    emitted by the main thread, `rdb_last_bgsave_status:err`. The test fails by design.
  - *Default limits, real values* (laptop, tmpfs, 4 Python writers, one run each): no abort in six
    runs. The child takes a big value only when the small backlog is under 1 MB
    (`HYBSNAP_SMALL_BACKLOG`). With 1 KB small values the child lags the scan thread, so it starts
    its first big value only after the scan has ended (queue peak 42 to 87 MB, no emit-ahead left).
    With 100-byte values the child keeps up and enters an 8M-field hash (about 750 MB, 18 s to
    write) in mid-scan: the scan thread parks at 100 MB and the main thread's queue grows by about
    6 MB/s (72k distinct keys/s) to 87 MB, then the value ends. Peak 187 MB, save ok.
  - *Extrapolated, not observed:* at that rate the hard mark needs about 40 s inside one value,
    i.e. a hash of some 18M fields (about 1.7 GB) met in mid-scan, or the same value with a write
    rate a few times higher. A run with two 20M-field hashes did not show it: the scan reached
    them too late (queue at 69 MB when the scan ended).

### B5. The write section is closed in the middle of a command. Confidence: medium for the mechanism, low for likelihood.

- **Where:** `src/server.c:2000`: `hybsnapSectionClose()` sits above the
  `ProcessingEventsWhileBlocked` early return in `beforeSleep`. Slot completions also run there as
  a file event (`hybsnapScanAeHandler` → `kvstoreOverlayRelease`).
- **Triggers:** `RM_Yield`, a module thread's yield releasing the GIL, the busy-script hook
  (including a script run by `RM_Call`, which `hybsnapSectionGrant` deliberately excludes).
- **Effect:** `hi` goes unlimited, overlayed buckets are written back, originals and retired kvobjs
  are freed. Invariant 2 says this happens only between statements.
- **Concrete hazards:** a module that holds a READ handle on an original, or that calls `RM_Yield`
  inside an `RM_Scan` callback while the bucket being walked is overlayed (`kvsoScan` returns into
  a freed bucket).
- A busy Lua script is safe (the hook fires between statements). No core holder of a link across a
  yield was found.
- **Fix direction:** skip the close and the completions when `ProcessingEventsWhileBlocked`, or add
  the rule to the module contract.

### B6. A section opened late in `beforeSleep` stays open across the poll when no module is loaded. Confidence: low, not reproduced (see the verification pass).

- **Where:** `src/server.c:2000` closes at the top; `activeExpireCycle(FAST)` (`src/server.c:2059`)
  and `clusterBeforeSleep` run after it and open a section on any access to a frozen dict. The only
  later close is `moduleReleaseGIL()` at `src/server.c:2203`, under `if (moduleCount())`.
- **Effect:** the thread is capped at W buckets for the whole `aeApiPoll` sleep. On a low-traffic,
  expiry-heavy master the scan advances about 1024 buckets per loop iteration. Contradicts
  invariant 8. Not a data bug. Fix: one unconditional close just before the poll.

### B7. Key with module metadata, hash converts to LISTPACK_EX: the struct lands in the arena. Confidence: high (read), not run.

- **Where:** `src/t_hash.c:3298` (`listpackExCreate()` allocates through `zcalloc_hybrid`,
  `src/t_hash.c:1616`) with no placement call afterwards; `t_hash.c` has no `hybsnapPlaceValue`.
- **Sequence:** `HSET h f v`; a module attaches key metadata (value forced out of the arena, fine);
  `HEXPIRE h 100 FIELDS 1 f` creates the listpackEx struct in the arena.
- The save forces such a key to FORK and sends a header copy (`src/hybrid_snapshot.c:2382`,
  `:2983`); the only guard is a `debugServerAssert`. The child follows `kv->ptr` into the
  `PROT_NONE` range and dies. Every later save and full sync fails until the key changes.
- The reverse order (HEXPIRE first, then attach) is handled.

### B8. Main-thread emit-ahead ignores the save's serializer configuration. Confidence: high (read).

- **Where:** `src/hybrid_snapshot.c:1119-1124`, `:2380-2403`. `hybsnapRdbCfgGet()` returns the
  frozen copies only on the scan thread; emit-ahead reads live `server.rdb_compression` and
  `server.maxmemory_policy`.
- A replica that sent `REPLCONF rdb-no-compress 1` gets LZF strings in emit-ahead records. A slot
  snapshot is meant never to compress (`src/cluster_asm.c:2410`), yet its emit-ahead `RESTORE`
  payloads are compressed, on the main thread inside a client command.
- A mid-save `CONFIG SET maxmemory-policy` mixes IDLE and FREQ opcodes in one file (the loader
  accepts it).

### B9. Module APIs not refused in the no-keyspace child. Confidence: high (read).

- `RM_GetServerInfo` (`src/module.c:11768`) calls `genRedisInfoString` with no child guard; the
  default sections read the unmapped kvstores. An opted-in module that calls it from `rdb_save`,
  `aux_save`, a PERSISTENCE handler or a `FORK_NO_KEYSPACE` child faults the child.
- `RM_SignalModifiedKey` (`src/module.c:2608`) does a lookup and is unguarded. `RM_RdbSave` was not
  checked.
- The no-keyspace child also keeps `zmalloc_hybrid_arena_active == 1`
  (`src/hybrid_snapshot.c:570`): any `zmalloc_hybrid*` there would be served from inherited tcache
  memory that is `PROT_NONE`. No such call was found on the save paths; one line closes it.

### B10. A READ handle goes stale after a write lookup of the same key in the same command. Confidence: medium-low.

- **Where:** `src/hybrid_snapshot.c:2497-2519` (`hybsnapKvobjStamp`) and the clone path.
- `h1 = OpenKey(k, READ)`, then `OpenKey(k, WRITE)` or `RM_Call("APPEND", k)`:
  - bucket inside the window: the write lands on the clone, `h1` keeps reading the original;
  - bucket ahead with no epoch room (key created while the feature was off, or
    `epoch-prealloc no`): the key moves to a new allocation and the old header's value pointer
    dangles.
- Classic Redis shares one kvobj here. Contract rule 3 does not forbid the pattern. In core, only
  PFCOUNT is handled for "read lookup, then write through the first pointer".

### Smaller findings

| ID | Where | What | Confidence | Status |
|---|---|---|---|---|
| B11 | `src/hybrid_snapshot.c:3775-3794` | Fork failure in pipe-shape diskless sync leaks `sv->rdb_pipe_write` and `sv->safe_to_exit_pipe` (classic closes them, `src/rdb.c:5475`); retried every replication cron tick | high | **Done** `d8651b7fe`, no test |
| B12 | `src/hybrid_snapshot.c:1224-1227` | The 64-dict stop sets `mid = hi`; the thread waits at that layout so `lo < mid` for the rest of the section and no grant follows. Cluster mode, tiny slot dicts, long EXEC or script. Liveness only | high | **Gone** `e14f78371` (grant code removed) |
| B13 | `src/kvstore.c:445-462`, `src/kvstore_overlay.c:540-541` | `kvstoreRelease` does not mark a still-held dict detached, then frees `kvs->dicts`; a later `kvstoreOverlayRelease` reads it. No server flow reaches it today (dbs are handed over whole) | high as code, unreachable | Open (unreachable) |
| B14 | `src/kvstore.c:302-304`, `:765-770` | `detached` is never cleared: a held dict moved by `kvstoreMoveDict` is never rehashed again in its destination. Unit-test-only path today | high as code, unreachable | Open (unreachable) |
| B15 | `src/hybrid_snapshot.c:2998-3001`, `:3363` | A scan-thread self-abort makes the child exit with the NOERROR code: no error status, no failure counter | high on the path, trigger theoretical | **Done** `f22daaa31`, no test |
| B16 | `src/hybrid_snapshot.c:2901-2908`, `:3030-3035` | ABORT can be framed after a truncated head message; the child may exit 1 with "unknown message" before SIGUSR1 lands, recording an error for an intentional abort | low-medium | Open |
| B17 | `src/hybrid_snapshot.c:229`, `:328`, `src/config.c:3658` | END carries the KVOBJ count in 32 bits; `hybsnapMsgHdr.len` is 32 bits while `save-small-max-bytes` allows `LONG_MAX`. Cap the config (about 1 MB) | high, extreme inputs | **Done** `d8651b7fe` (config capped at 1 GB; the 32-bit count stays) |
| B18 | `src/hybrid_snapshot.c:1853-1857` | The scan thread does not block SIGALRM (compare `src/bio.c:276-283`) and `killThreads()` does not know it: watchdog stack on the wrong thread, crash-time memory test while it allocates | high | **Partly** `d8651b7fe` (SIGALRM blocked; `killThreads()` unchanged) |
| B19 | `src/hybrid_snapshot.c:2432` | Negative `rdb-key-save-delay` is ignored; tests that pace a save with a negative delay run unpaced under the hybrid config | high | Open (low value) |
| B20 | `src/hybrid_snapshot.c:3129` vs `src/rdb.c:5431` | The hybrid slot-snapshot child fires PERSISTENCE events; the classic one does not | high, low severity | **Done** `f22daaa31` |
| B21 | `src/module.c:7777` | `moduleHasSaveCallbacks` misses modules that subscribe only to `CLUSTER_SLOT_MIGRATION` (its propagate event runs in the child) and counts FORK_CHILD handlers, which run in the parent | medium | Open (policy choice) |
| B22 | `src/hybrid_snapshot.c:2596-2615`, `:1731` | FLUSHDB of a db that was empty at the fork instant keeps the flushed structures until the save ends (`store_done` never fires for an unfrozen store) | medium | Open |
| B23 | `src/cluster_asm.c:2957`, `:3857` | A trim waiting for the save keeps `isSlotInTrimJob` true for the rest of the save: replica master link can block, re-import and `SETSLOT` refused, memory held. No deadlock found | medium, operational | Open (the trim save-wait cut of S1 would close it) |
| B24 | zmalloc.c `hybridArenaThreadFlagsInit` | Explicit arena tcaches are never destroyed: thread-per-request modules leak one per thread; past about 4094 ids the code falls back to no tcache. Only the main thread's is flushed | high on mechanism | Open |
| B25 | `src/hybrid_snapshot.c:2686`, `src/server.c:355-357` | `hybsnapKvobjIsWritable` (used in `debugServerAssert`) opens a section, so debug and release builds behave differently; a leftover `serverLog("slot alloc_size drift ...")` sits in `dictDestructorKV` | high | **Partly** `d8651b7fe` (log line removed; the assert still opens a section) |
| B26 | `src/hybrid_snapshot.c:3848-3853` | Hard mark racing a clean child exit: status set to err, then the done handler sets it back to ok | medium, cosmetic | **Done** `f22daaa31`, no test |

### More instances of the known scan-thread global pattern

The `createDumpPayload` race is known. Two additions:

- Its consequence is worse than a TSan report: the function restores `server.rdb_compression =
  prev_comp` even when it did not change it, so a `CONFIG SET rdbcompression no` that lands between
  the scan thread's read and restore is lost for good; with `DONT_COMPRESS` callers on both threads
  the global can be left at 0. Confidence: medium, narrow window.
- Other scan-thread reads of main-thread state: `server.lfu_decay_time` and `server.unixtime` via
  `LFUDecrAndReturn` (`src/evict.c:321`, from `src/rdb.c:1721`); `o->lru` against `RM_SetLRU`
  (documented); `kvBits.no_evict` via `blessIsNoEvict` (not checked whether BLESS goes through a
  write lookup). Benign in value; TSan will report them. No other writer of a `server.*` field was
  found on the scan thread.
- `hybsnapMsgHdr` has 4 uninitialized padding bytes written to the pipe.

### Checked and found sound

- The credit window: the seq_cst store/load pair on `cur`/`hi`, the `cur >= H` fix-up, claim before
  announce, the layout read versus `pausedExpandAllowed`, the end handshake, abort in both waits.
- Position packing: 22 + 2 + 40 bits, asserted at create and in the walk.
- Epochs across saves and for recreated kvobjs; the epoch position for every kvobj layout.
- Write-back counts: `ht_used`, the logical size, the store key count, the non-empty count and the
  Fenwick tree. Two-phase unlink over an overlayed bucket. Iterators with deletes.
- Expires and sub-expires move to the clone; `free_orig` unregisters nothing.
- `hybsnapOriginalSharesValue` is stable between clone and free.
- No deadlock between the queue-bound wait and an abort; the join waits at most one 100 ms poll.
- The child handles parent death; the checksum covers BUFFER payloads; `rsi` and the offset are
  taken before the freeze; AOF temp-file names match the done handler.
- `used_memory` accounting on every arena path; realloc stays in the arena; defrag is off while
  any child exists and allocates in the same arena.
- ASM: the slot set is fixed at the freeze, SLOT-INFO uses fork-instant sizes, cancel goes through
  `killRDBChild`, the active-trim iterator does not span a write-back.

### Not verified

- Any sanitizer run of the above.
- A forked Lua debugger session during a hybrid save: the child inherits `hybsnap_save`, the guards
  and possibly a locked `mq_lock` with no scan thread. Worth a test.
- `RM_Call("BGSAVE")` from a module command that already holds a write handle.
- A kvobj the scan thread classifies while its value is "drifted" (FORK-class value in the arena).

---

## 2. Simplification

Ranked by value over risk. Line counts are estimates from reading.

### S1. Cut scope for a first version. Value: very high. Risk: low.

| Cut | Removes | Risk | Status |
|---|---|---|---|
| Command-form AOF rewrite (`aof-use-rdb-preamble no` takes the classic child) | `aof_cmd_form`, the `rewriteAppendOnlyFileHeader` split, the `rewriteHashObject` change, `rewriteObject` on the scan thread; about 80 lines and one of three record forms | low, legacy mode | Open, needs a decision |
| `RM_ForkWithFlags` / `REDISMODULE_FORK_NO_KEYSPACE` | about 60 lines of `module.c`, 16 of `redismodule.h`, 95 of `tests/modules/fork.c`, 38 of `fork.tcl`, a spec subsection. A new public module API draws its own review | none | Open, needs a decision |
| The trim save-wait: a trim that meets a held dict runs as an active trim, which SFLUSH already does | about 110 lines of `cluster_asm.c` (the wait list, the held cursor, three predicate hunks) and one INFO field; closes B23 | low; cost is key-by-key deletes during a save | Open, needs a decision |
| `HYBSNAP_EPOCH_IF_FREE` and hidden `hybrid-snapshot-epoch-prealloc` | one mode, one config, `hybsnapEpochConfigApply`, branches in both `kvobjCreate*`; about 40 lines | low | Open, needs a decision |
| `DEBUG SNAP-PLACEMENT` / `SNAP-DRIFT` under `REDIS_TEST`, or one command | about 150 lines for 3 tcl uses | none | Open, needs a decision (renamed `DEBUG HYBRID-SNAPSHOT PLACEMENT` / `DRIFT`) |
| `HYBSNAP_MSG_ABORT` and the child's NOERROR path: the main thread kills the child and sets `failed` | about 30 lines; removes B15 and B16 | low | Open (B15 fixed separately; B16 open) |
| Possibly ASM's slot snapshot as a second PR | `slots_form`, the third record form, most of the `cluster_asm.c` diff (271 lines) | low; it is the newest part | Open, part of U1 |

Going further: making `hybrid-snapshot` startup-only would delete `kvobjAddEpoch`, the retired
list, `snap_save_epoch_reallocs`, the DOFORK/DONTFORK flip for the feature-off state and B10's
second case (about 80 lines), at the price of the runtime switch.

### S2. Serializer configuration in the rio. Value: high. Risk: low-medium.

Replace `hybsnapRdbCfg`, `hybsnapRdbCfgGet()` (one call and a struct return per
`rdbSaveRawString`), the four thread-locals at `src/hybrid_snapshot.c:1106-1109` and the
save/restore of the global in `createDumpPayload` with rio flags plus the policy carried by the
save. About 40 lines. Fixes the known race, B8 and removes the hook from the `rdb.c` hot path.

### S3. One layer instead of two: fold `hybsnapScanCtx` into `hybsnapSave`. Value: high. Risk: medium.

The scan context is written as a generic engine: seven function pointers (`dispatch`, `slot_done`,
`thread_done`, `thread_init`, `window_done`, `store_done`, `free_retained`), `has_ov`, `ov_priv`,
`skip_stamped`, `hybsnapGuardPriv.user`. It has one production user, and the claim that it knows
nothing of the save (`src/hybrid_snapshot.c:1087`) is already false: `hybsnapOverlayPrepare` and
`hybsnapSectionDrain` use `hybsnap_save`. About 150 lines. The cost is rewriting the unit tests
that drive the engine with plain strings.

Smaller pieces in the same area, each low risk:

- **Drop the generation stamp** (`HYBSNAP_WORD*`, `ctx->gen`, `hybsnap_scan_gen`): assertion-only
  now that no state outlives a save, and the save already has an epoch. Two names for "which save".
  About 20 lines.
- **Remove `cur_slot`**: `hybsnapScanFinishAll` already completes every remaining entry. 10 lines.
- **Remove `ctx->hi`** (duplicates `hybsnap_hi`); gather the dozen file statics (`hybsnap_live`,
  `hybsnap_drain_lo`, `hybsnap_retired*`, `hybsnap_last_window`, the epoch globals) into one struct.
- **Derive completion from `lo`** instead of the SPSC ring, eventNotifier, ae handler and the
  SCANNING/SCANNED publication: a dict whose last position is below `lo` is done. About 120 lines
  and one concept; medium risk, completion latency becomes cron or the next section. It also
  removes the mid-command completion of B5.

### S4. The overlay. Value: medium-high. Risk: low to medium.

1. **One mechanism for "the store lets go of a held dict".** The server only uses the db-level
   handover (`emptyDbDetachToSnapshot`) plus `freeDictIfNeeded` on an emptied slot. Make
   `freeDictIfNeeded` return when the dict is held and assert not-held in `kvstoreEmpty`,
   `kvstoreRelease`, `kvstoreMoveDict`. Removes the `detached` flag and its guards, the store
   refcount (`kvstoreRetain`/`kvstoreUnref`/`kvstoreRefcount`), `freeDetachedDictAsync`,
   `ctx->free_retained`, `kvstoreDictDetached`, `snap_retained_dicts`. About 100-120 lines, two
   concepts, closes B13 and B14. Medium risk.
2. **Key the ring by a hash of (dict, table, index)** instead of a dense scan index. Removes
   `kvstoreOverlayIndexBase`, `ov_index_base` in the dict metadata, `ctx->index_next`,
   `kvsoDenseOffset` and the invariant that the slot is recomputed from mutable inputs. About 40
   lines. Low risk; the cost is locality, small next to a bucket clone.
3. **Drop the overlay's own pause and `paused_us`** (`src/kvstore_overlay.c:300-308`, `:341-348`):
   an in-window bucket's dict is already paused by the save, and the stat measures the wrong
   interval. About 35 lines and one INFO field.
4. **Delete `kvstoreDictTwoPhaseUnlinkFreeKey`**: its `key` argument is unused
   (`src/kvstore_overlay.c:849`). Reverts the `db.c:932` hunk. 15 lines, no risk.
5. **Dead pieces:** `ov->kvs` is write-only (so `kvsoDetachFromStore` is a no-op), `enter` runs
   twice per write, unused `kvs` parameters, optional `enter`/`prepare` hooks exist for unit tests.
6. **`dict.c`:** six `hybrid_arena_alloc ? zmalloc_hybrid : zmalloc` ternaries become one inline;
   `DICT_RESIZE_AVOID_SHARED` plus `dictResizePolicy` (about 35 lines in four hot functions) could
   wait for a second PR.
7. **Header:** a contract header plus a small internal header instead of the
   `INCLUDE_KVSTORE_OVERLAY_H` two-part file.

### S5. Save orchestration. Value: medium. Risk: medium.

- **Reuse the classic start functions.** `hybsnapStartSaveToSlavesSockets` re-implements about 80
  lines of `rdbSaveToSlavesSockets` (pipes, replica collection, undo) and `hybsnapSaveLaunch`
  repeats `rdbSaveBackground`'s bookkeeping. Keep the classic functions and swap the child body
  plus a post-fork hook. About 100 lines; removes the class of B11.
- **One format-ops table** (header, select, record, footer) with three instances instead of the
  `kind` + `aof_cmd_form` + `slots_form` + `rdb_channel` if-chains in `hybsnapChildSelect`,
  `hybsnapSaveChildWrite` (251 lines, the largest function) and `hybsnapSaveWriteRecord`.
- **`hybsnapKillChild()`** dispatching by child type: `killRDBChild()` is used for AOF children
  today (`:2769`, `:3631`); fixes B3.
- **`oq_pool` buffer recycling** (about 30 lines): jemalloc's tcache does this. Drop if a benchmark
  shows no difference.
- **One placement point.** Seven `hybsnapPlaceValue` calls plus `hybsnapValueDetachFromArena`
  across `t_*.c` and `bitops.c` could be one call where the write path already updates accounting
  (`updateSlotAllocSize` / `updateKeysizesHist`). Closes B7 and the `RM_StringTruncate` gap.
  Smaller upstream diff; medium risk.
- **zmalloc surface** (about 20 new symbols): `zrealloc_hybrid` is unit-test-only; merge `_range`
  and `_va_stats`; derive "exists" from the range; one usable-size entry. About 60 lines.
- **Module guards:** one helper taking the API name instead of the enum and name table (25 lines);
  drop the `RM_GetExpire` / `RM_ScanKey` guards (no key handle can exist in the child).
- **Logs:** a successful save prints five NOTICE lines. Drop the join line, fold the counts.

### S6. Naming. Value: high for reviewers. Risk: none in code, INFO names are user-facing.

| Problem | Today | Suggestion | Status |
|---|---|---|---|
| Four prefixes for one feature | C `hybsnap`, INFO `snap_*`, DEBUG `SNAP-*`, config `hybrid-snapshot-*`, `save-small-max-bytes` | One user-facing stem: `hybrid_snapshot_*` INFO, `DEBUG HYBRID-SNAPSHOT <sub>`, `hybrid-snapshot-small-max-bytes` | **Done** `61ec92e5f` |
| Four vocabularies in the overlay | `kvstoreSnap*` (`kvstoreSnapGuardSet` installs five hooks), `kvstoreOverlay*`, `kvso*`, `KVSTORE_OV_*` / `KVSO_W_*` | `kvstoreOverlay*` public, `kvso*` internal; `kvstoreOverlaySetHooks` | **Done** `364cf1c90` |
| "frozen" means two things | spec: the save took a reference; `kvstoreOverlayIsFrozen`: an overlay is attached | `IsAttached`; keep "freeze" for the fork instant | **Done** `364cf1c90`, `3cdea70f7` |
| drain / write back / release | all three for one action | "write back" | **Done** `f5c8c669f`, `e488401dd` |
| retained / hard mark | `max-retained-bytes`, "hard mark", `snap_hard_mark_aborts`; also `snap_retained_dicts` is a different "retained" | one word | **Done** `61ec92e5f` ("retained limit"), `78f8c1a61` (`detached_dicts`) |
| window / credit / grant / W | all name the credit window | "window" and "grant" | **Done** `e488401dd` ("window" only; grants no longer exist) |
| slot / dict / store | `hybsnapSlotState` (enum), `hybsnapDictState` (struct), `hybsnapDictStateOf()` returns the enum; `snap_save_slots_total` counts dicts | "dict" throughout, slot only in cluster context | **Done** `3d528b72a` |
| class predicates | `hybsnapEncodingIsNoforkClass`, `hybsnapClassify`, `hybsnapKeyClass` | two would do | Open (code change) |
| Leftovers of old designs | `snap_save_side_entries` / `hybsnapSaveSideEntries`, `hybsnapWalkerQuiesce`, `HYBSNAP_WINDOW_BUCKETS_MAX` comment ("overlay windows"), `ext_word` / `ext`, "stock fork", TASK-1.43 cited in `src/kvstore.c:82` | rename or delete | **Done** `78f8c1a61`, except `ext_word` / `ext` |
| `HYBSNAP_POS_*` | bucket zone enum shares the prefix with the position macros | `HYBSNAP_ZONE_*` | **Done** `ec83c230c` |
| Asymmetric pairs | `kvstoreDictRetain` / `kvstoreDictUnref`; `zmalloc_hybrid_arena_active` vs `_enabled()`; `hybsnapPlaceValueArena` vs `hybsnapPlaceValue` | pair them | **Done** `c0a687ace`; `zmalloc_hybrid_arena_enabled()` kept (`4e62f75b3`) |
| Typos | "RELEATED FILES" (`src/hybrid_snapshot.h:106`), "the the one" (`docs/hybrid-snapshot.md:149`) | fix | **Done** `3cdea70f7` |

**Status (2026-11-22, on `moticless/hybrid-snapshot-review-verify`, after the merge of the fixes).**

| Row | Done | Commit |
|---|---|---|
| Overlay prefixes | `kvstoreOverlayHooks`, `kvstoreOverlaySetHooks`, `kvstoreOverlayGetHooks`, `KVSTORE_OVERLAY_*`; `kvso*` stays internal | `364cf1c90` |
| "frozen" | `kvstoreOverlayIsAttached`; frozen, attached and detached are defined in the glossary | `364cf1c90`, `3cdea70f7` |
| drain / write back | `kvstoreOverlayWriteBack`, `hybsnapSectionWriteBack`; "drain" is left for the queues to the child | `f5c8c669f`, `e488401dd` |
| window / credit / grant | "window" only | `e488401dd` |
| slot / dict | `hybsnapDictState` (`HYBSNAP_DICT_*`), `hybsnapDictLayout`, `dicts_total`; INFO `snap_save_dicts_total`, `snap_save_dicts_done` (bench.py updated) | `3d528b72a` |
| `HYBSNAP_POS_*` | the zone enum is `HYBSNAP_ZONE_*` | `ec83c230c` |
| Leftovers | `hybsnapScanQuiesce`, "classic fork", task ids out of comments; INFO `snap_save_overlay_pending` (was `side_entries`), `snap_detached_dicts` (was `retained_dicts`) | `78f8c1a61` |
| Asymmetric pairs | `kvstoreDictRetain` / `kvstoreDictRelease`, `hybsnapPlaceValue` / `hybsnapPlaceValueSlow` | `c0a687ace` |
| Typos | fixed ("RELEATED" was already gone) | `3cdea70f7` |
| D3 stale comments and spec statements | fixed, except the PNG (not redrawn; its caption says what differs) | `3cdea70f7`, and the commit after it |

Done afterwards, on Moti's say-so (2026-11-22):

| Item | Done | Commit |
|---|---|---|
| User-facing stem | INFO `hybrid_snapshot_*`, `DEBUG HYBRID-SNAPSHOT PLACEMENT / DRIFT / WINDOW-BUCKETS / STATS`, `hybrid-snapshot-small-max-bytes`, thread title `hybsnap_scan` | `61ec92e5f` |
| "hard mark" | the retained limit, after `hybrid-snapshot-max-retained-bytes`; INFO `hybrid_snapshot_retained_limit_aborts`, `_fallbacks` | `61ec92e5f` |
| D1 | the header comments of `hybrid_snapshot.h` and `kvstore_overlay.h` are summaries that point at the spec | `32f9e1176`, `61ec92e5f` |
| D2 | invariants are section 3, the steps are a list, atomic slot migration is section 8 | `32f9e1176` |
| `zmalloc_hybrid_arena_enabled()` | kept (Moti's choice over `_is_active`) | `4e62f75b3` |

Then, on `moticless/hybrid-snapshot-merge-upstream` (branched from the verify branch):

| Item | Done | Commit |
|---|---|---|
| U2 | `upstream/unstable` merged (165 commits). 8 conflicts. A set with member TTLs is HYBSNAP_FORK and wholly outside the arena; its sub-expiry registration follows a clone or an epoch copy. Placement after the new set conversion and the B-tree to listpack zset conversion. ASM progress and key total use the hybrid figures. | `b5074dfc5` |
| S7 | INFO keeps 13 operator fields; 22 diagnostic counters are `DEBUG HYBRID-SNAPSHOT STATS`. Not done: "why the last save aborted", time parked at the queue bound, a latency sample for the abort. | `df6e1aa27` |
| S8 | No change. The `hybsnapKvobjIsWritable` asserts stay: the daily CI builds with `-DDEBUG_ASSERTIONS`, so with the hybrid job they check the write paths. The other entry points did not fold into fewer. | |
| U3 | Two daily CI jobs: the whole suite with `--config hybrid-snapshot yes`, and the save suites under TSan and ASan. Not run on GitHub. | `5fc698866` |

State of the tests on the merge branch: the full suite with hybrid on and with defaults fails only
upstream's `slowlog` off-CPU timing test, under parallel load, in both modes. The ASM eviction test
needed a wait for a leftover save (the next commit after the CI one). Seen once and not explained:
after that test failed in a run under parallel load, three instances kept a trim job that never
completed and the later tests of the file timed out; it did not recur in 8 later runs of the file.
The command-form BGREWRITEAOF harness test failed once under parallel load ("rewrite did not end")
and passed in the runs of its suite alone.

Not done, code changes rather than names: the three class predicates, `ext_word` / `ext`.

### S7. Configuration and INFO. Value: medium. Risk: low.

- **INFO has 36 new fields.** Keep about 8 for operators: in progress, dicts total and done, keys
  by class, retained and queued with peaks, hard-mark aborts, blocked-by. Move the rest to a DEBUG
  command: `overlay_*`, `scan_stamped_keys`, `epoch_reallocs`, `window_grants`, three
  `inplace_writes`, `retained_dicts`, `arena_va_*`. Drop `snap_save_side_entries`. This also lets
  the roughly 15 one-line static accessors and their forward declarations go (about 60 lines).
- `snap_save_bytes_sent` counts bytes enqueued, not sent. `snap_save_inplace_writes` also counts
  adds and stamped rewrites ahead of the thread.
- **Missing for operators:** why the last save aborted; time parked at the queue bound
  (`snap_save_scan_stalls` covers `hi` only); a latency-monitor sample for the abort path (only
  `hybrid-freeze` has one).
- **Configs:** four public plus one hidden. `max-queued-bytes` could be a constant in a first
  version. The `redis.conf` block on it (14 lines on channels and a 90 MB hash) is spec text.

### S8. `hybrid_snapshot.h` API (40 functions used outside the file)

- `hybsnapKvobjIsWritable`: seven call sites in `db.c`, all debug asserts with a side effect
  (B25). Removing them is seven fewer upstream hunks.
- Arena visibility has seven entry points (`ArenaInit`, `ArenaExists`, `ArenaIsForkable`,
  `ForkSeesKeyspace`, `ArenaBeforeFork`, `ArenaChildExited`, `ChildNoKeyspaceInit`,
  `IsChildNoKeyspace`); `redisFork` needs before-fork, child-init and child-exited, the rest can be
  static or one predicate.
- `hybsnapSaveOwnsKvstore` + `hybsnapSaveDetachDb` are one call from `lazyfree.c`.
- `hybsnapSaveSetKeySaveDelay` exists for a hidden debug config; read the config atomically.
- The header's usage example shows `rdbSaveBackground()` under `hybsnapSaveEligible()`; the
  callers actually call the `hybsnapStart*` functions.
- `hybsnap_epoch_mode` and `hybsnap_epoch_stamp` are extern globals read by `object.c`; with S1's
  epoch cut one remains.

---

## 3. Documentation

### D1. The design is written in four places

`docs/hybrid-snapshot.md` (579 lines), the header comment of `src/hybrid_snapshot.h` (115 lines),
the header comment of `src/kvstore_overlay.h` (105 lines) and the section comments of
`src/hybrid_snapshot.c` (964 comment lines against 2652 code lines before the tests), plus
`poc-hybrid-bgsave-spec.md` (993 lines) as history. They already disagree in places (below).
Suggestion: the spec is the reference; each header keeps 15-20 lines (what it is, the three zones,
where to read more); section comments state only what the code below them needs.

### D2. Structure of `docs/hybrid-snapshot.md`

- A new reader needs, in this order: the two classes, the three zones (the ASCII figure), the
  three parties and two channels, then the invariants. Today the invariants are section 10 and the
  figure is inside a 6-row table whose cells run to 100 words. Move invariants to section 2 and
  turn the step table into a numbered list.
- Section 3 is the core and the longest (175 lines). "Why an epoch and not a generation byte" is
  history in a document that says it describes the design as implemented; move it to the POC spec.
- "Why it is race-free" is the most valuable part and reads well; keep it, and add the two cases
  this review found missing: an original with refcount above 1 (B1) and a section closed by a
  yield (B5).
- The ASM trim cell in section 6 is one 180-word sentence. Give ASM its own short section.
- Section 7 (module contract) should state the READ-handle rule (B10) and the yield rule (B5), and
  list every refused API.

### D3. Stale or wrong

- The PNG caption says the figure draws a per-key overlay with tombstones that the implementation
  does not have. Redraw or remove.
- Lines 307-309: "with no per-bucket position check" contradicts the code (`b->pos < below`).
- Section 8 omits `hybrid-snapshot-epoch-prealloc` from the config table and
  `cluster_slot_migration_bg_trim_save_wait` from the INFO table.
- Section 4 says a hard-mark abort is reported as failed; true for RDB only (B3).
- `snap_save_side_entries`: "the name predates the bucket overlay".
- Code comments: `src/hybrid_snapshot.c:59` (removed per-window arrays), `:399` ("may raise the
  cap"; they never do), `:1517-1524` (above the wrong function), `:2740` (says
  serverCron/beforeSleep; only serverCron calls it), `src/kvstore.c:567-570` (pause and overlay
  "attached together"), zmalloc header ("one load and one compare" on free; it is two when an arena
  exists).

---

## 4. What was not asked

### U1. Upstreamability

- **Size.** 163 files and 21.6k lines without the bench files; 251 files and 27.5k with them. No
  redis/redis maintainer reviews that as one PR.
- **Not for the PR:** `utils/snap-bench/` (88 files of CSVs and scripts), four `poc-*.md` files at
  the repo root, `backlog/` (90 files), `.mfiles/bgsave-blog/`. Task ids in code comments.
- **A split that reviews in order**, each step useful or at least inert alone:
  1. Standalone fixes: `rio.c` `failed` reset; the `zmalloc_get_allocator_info_by_arena` stat name
     change (`zmalloc.c:1299`, also moves it out of an `assert`).
  2. kvstore dict references and the `redisFork(purpose, flags)` signature.
  3. The arena: zmalloc, placement, INFO memory. Measurable alone (fork time, page tables), with
     the classic child flipping it forkable.
  4. The save epoch on kvobj.
  5. The overlay (kvstore_overlay.c and the kvstore/dict hooks) with its C unit tests.
  6. The scan engine and BGSAVE to disk.
  7. Diskless sync, then the RDB-preamble AOF rewrite.
  8. ASM slot snapshot; module opt-in refinements.
- **Questions a maintainer will ask first:**
  - The cost with the feature off: 16 TB of address space reserved in every 64-bit Linux jemalloc
    server (VSZ monitoring, `ulimit -v`); two loads and two compares on every `zfree`/`zrealloc`;
    4 bytes per key when on, a full size-class step when they cross one (64 → 80 for a full EMBSTR
    kvobj).
  - The cost on SET: `kvobjSet` → `hybsnapPlaceValue` moves every raw string or listpack up to the
    cap into the arena (alloc, memcpy, free), undoing the "reuse argv's sds" optimisation. Applies
    to SET, RDB load and RESTORE. No number for it is in the branch.
  - Why not Valkey's forkless approach, and what the numbers are; the comparison document exists
    but sits at the repo root as a POC file.
  - The swiss-table hashtable work upstream: the overlay and the scan positions are built on
    `dict` chains and `(table, bucket)` names.
- **Tests live inside the source file** (`src/hybrid_snapshot.c` is 35% tests, 2100 lines).

### U2. Merge with upstream/unstable (111 commits ahead)

A trial merge gives 9 textual conflict hunks (`cluster_asm.c` 3, `t_zset.c`, `t_set.c`, `server.c`,
`Makefile`, `kvstore.c`, `expire.c`). The semantic work is larger:

- **Set member expiration (#15938)** is the big one. `hybsnapKeyRepoint`
  (`src/hybrid_snapshot.c:2484`) repoints `subexpires` only for `OBJ_HASH`: a cloned or
  epoch-reallocated set with member TTLs would leave a dangling ebuckets registration. Member TTLs
  must be read from the value on the scan thread, active member expiry suspended, lazy expiry
  skipped on pending keys, as for hash fields. A listpack-ex set encoding must be made type-aware
  in the clone and the retained-bytes code before it can be NOFORK.
- **Roaring bitmaps (RDB v17, `RDB_TYPE_BITMAP 33`)**: falls to `default` in
  `hybsnapEncodingIsNoforkClass`, so FORK, which is safe. Add it to `hybsnapKvobjIsWritable`, audit
  read paths that mutate a bitmap (as PFCOUNT), place the value after a bitmap-to-string
  conversion.
- **Packed B+ tree zset (#15635)**: new encoding, FORK by default.
- **#16121 (stale `dictEntryLink` reuse after keyspace lookups)** touches the same link lifetime
  the overlay relies on; re-read `db.c` after the merge.
- **#16022 (prefetch in `rdbSaveDb`)** conflicts with the `rdbSaveRio` header/footer split.

### U3. Tests

- **No CI for the feature.** Nothing in the branch runs `--config hybrid-snapshot yes`, TSan, ASan
  or `MALLOC=libc`. The two hybrid tests in `atomic-slot-migration.tcl` are gated on the config
  value and never run by default. Nearly every block is `external:skip`.
- **The C unit tests drive the real scan thread** but only at engine and kvstore level with string
  entries; none goes through a save with a child.
- **Missing scenarios:** grants while an earlier statement's argv or propagation holds the kvobj
  (B1), under ASan; inserts plus a full SCAN during a save compared with the key set (B2); hard
  mark during BGREWRITEAOF and diskless sync (B3); a multi-GB value under writes (B4); a module
  that yields with open keys (B5); idle master with heavy expiry and no modules (B6); a key with
  module metadata converting to LISTPACK_EX (B7); `rdb-no-compress` replica with emit-ahead (B8);
  fork failure fd count (B11); a script crossing more than 64 tiny slot dicts (B12); child killed
  at each stage per kind; `pthread_create` failure; Lua debugger fork; BACKUP; CLUSTER RESET HARD;
  `RM_ResetDataset`; replica-of-replica; TLS; io-threads; keys created with the feature off then
  written ahead after enabling it; a multi-db dump with interleaved emit-ahead loaded by
  `redis-check-rdb`, an older server and librdb (repeated SELECTDB / RESIZEDB).
- **Flaky by design:**
  - `tests/unit/hybrid_snapshot.tcl:920`: `assert {$raced >= $ops / 2}` compares client speed with
    a save slowed by a fixed delay; slow runners can fail.
  - `:1055-1125`: `assert {$raced >= 3}` and `assert {$grants > 0}` against a full-speed save of
    500k keys; a fast machine can finish first.
  - Fixed sleeps: `:933` (500 ms), `:1500`, `:1953`, `:2028` (600 ms), `:2141`, `:2186` (200 ms).
  - Copy-on-write comparisons against the classic save depend on allocator and THP behaviour.
- **Organization:** one 3071-line tcl file; `rdb-key-save-delay` appears 129 times. Split by area
  and add one "start a slow save" helper.

### U4. Performance cliffs and operations

- **Values that outgrow the cap in place** (`RM_StringTruncate`, listpack or intset growth by
  realloc) stay in the arena. They are serialized on the main thread by emit-ahead and deep-copied
  whenever any key of their bucket is overlayed. Correct, but a latency spike per write.
- **Cluster mode emit-ahead:** each key of a different slot becomes its own message plus a
  SLOT_INFO in the file: one malloc, one lock and about 40 bytes per written key under random
  writes (`src/hybrid_snapshot.c:2405-2408`).
- **`hybsnapWindowAdvance`** walks every remaining dict index (up to 16384) on each section open
  once fewer than W readable buckets remain (`:1217-1241`); the thread's wait at `hi` polls with
  `usleep(20)` (`:1295-1300`).
- **Arena exhaustion** with a small fallback reservation aborts the server through the OOM handler
  (the task-1.59 idea). The bump pointer never goes back.
- **Memory accounting:** the save's overhead is excluded from eviction, so `used_memory` can exceed
  `maxmemory` by the hard mark plus the queue bound (356 MB by default). Say so in `redis.conf`.
- **Failure modes an operator will see:** `MISCONF` after hard-mark aborts (B4); a rewrite loop
  (B3); a save that never succeeds because of one key (B7); slow saves on idle servers (B6); no
  INFO field that says why.

### U5. Design choices worth a second look

- **Three write outcomes** (in place, overlay, emit-ahead) are two more than the minimum. The
  overlay exists only for the window `[lo, hi)`, about 1024 buckets. An alternative is to make the
  thread own its batch exclusively: it copies a batch of chains' key pointers under a short
  handshake and the main thread waits a few microseconds when it hits that batch. That trades
  invariant 8 ("the main thread never waits") for the removal of kvstore_overlay.c, the clone and
  retained accounting, the enumeration special cases (B2) and the refcount problem (B1). Worth
  measuring what the wait would be before committing to the overlay upstream.
- **Runtime switch.** Much of the complexity outside a save (the flip of the arena, epochs added
  after the fact, the `IF_FREE` mode) comes from `CONFIG SET hybrid-snapshot`. A startup-only
  switch is a reasonable first version.
- **The epoch at the kvobj tail** costs bytes on every key forever for a feature that runs
  seconds per hour; a per-bucket "emitted" bit was replaced by it (task 1.65) ahead of the swiss
  table. If the upstream hashtable lands first, revisit.

---

## Appendix: reproduction notes

Scripts and logs were written to the session scratchpad, which is not durable:
`/tmp/claude-1000/-home-moti-orca-workspaces-redis-bgsave-hybrid-snapshot-review/0b05e6c0-36ca-4641-98e4-49aea55802dc/scratchpad/`
(`scanrepro.sh` for B2; `scan-fork-exec2` to `scan-fork-exec4` for B1).

- **B1:** 4096 keys; `CONFIG SET rdb-key-save-delay 5000`; `DEBUG SNAP-WINDOW-BUCKETS 16`;
  `BGSAVE`; one MULTI of 40 rounds of 1000 `SET` with `DEBUG SLEEP 0.02` between rounds; `EXEC`.
  Break on `hybsnapOverlayFreeOriginal if ((robj*)orig_)->refcount > 1`.
- **B2:** 3000 keys; `CONFIG SET rdb-key-save-delay 1000000`; `BGSAVE`; 1000 `SET new:i`;
  `SCAN 0 COUNT 1500`; delay to 0; wait for the save to end; continue the SCAN to cursor 0; count
  `new:*` keys returned.

### Verification at `521e68c4d` (2026-11-23/24)

- Full suite, defaults: 7697 ok, 0 failed. Full suite, hybrid on: 7716 ok, 1 failed (upstream `slowlog`
  off-CPU timing test, passes alone).
- TSan suites (hybrid_snapshot, review, dump, moduleapi/fork, integration/aof, maxmemory): 238 ok, no reports.
- ASan suites: 237 ok, no reports; the retained-limit test failed once beside the 16-client full suite
  (one command took 77 ms against the 50 ms latency threshold) and passed 3 of 3 alone.
- C unit test 59 (`kvobjAddEpoch` in place / new allocation) fails under both sanitizers (libc malloc), also
  before the upstream merge; passes with jemalloc (227 of 227). The in-place path needs spare usable bytes,
  which the sanitizer allocators do not report. The test should not require an in-place case without jemalloc.

### After the verification (2026-11-24 to 2026-11-29)

- C unit test 59 fixed: the in-place case is required only where the arena exists (`09aa2f771`;
  `c40d449ab` on `snapshot-hybrid-bgsave`).
- `hybrid-snapshot yes` is refused on a build without the arena; the hidden, startup-only
  `hybrid-snapshot-allow-no-arena` (set in `tests/assets/default.conf`) lifts it for the tests
  (`0dcf73696`; `3c5eef8cd` on `snapshot-hybrid-bgsave`).
- Both were cherry-picked onto `snapshot-hybrid-bgsave` on 2026-11-29. `ef98ae016` (the cut of the
  bench harness, the POC notes and the backlog) stays only on `moticless/hybrid-snapshot-merge-upstream`.
- The open items are summarized in `.mfiles/hybrid-snapshot-open-items.md`.
