# Hybrid snapshot: open items after the review (2026-11-29)

Handoff for continuing on `snapshot-hybrid-bgsave`. The full review, with the reasoning and the
evidence for every item, is `.mfiles/hybrid-snapshot-review.md` next to this file; its "Status of
every item" table near the top lists what is done. File and line references in the review are
from the review date and have moved since.

## Where things stand

- `snapshot-hybrid-bgsave` has every review fix, the naming pass, the merge of `upstream/unstable`
  (165 commits, `b5074dfc5`), the INFO split, the two daily CI jobs, the unit-test fix for builds
  without the arena (`c40d449ab`) and the refusal of `hybrid-snapshot yes` without the arena
  (`3c5eef8cd`). Nothing is pushed.
- Only on `moticless/hybrid-snapshot-merge-upstream`: `ef98ae016`, which removes
  `utils/snap-bench/`, the four `poc-hybrid-bgsave-*.md` files and `backlog/` and drops the spec's
  pointer to the POC file. Deleting that branch loses the commit; it is a `git rm` to redo when the
  upstream-bound branch is cut.
- Last full verification was at `521e68c4d`: full suite with defaults 7697 ok, with hybrid on 7716
  ok and one failure (upstream's `slowlog` off-CPU timing test, passes alone); TSan and ASan suites
  clean. After that only the hybrid, review, introspection and hash-field-expire suites were run.
- Since then (2026-12-04 to 2026-12-07, commits `62d2d33d7`..`85732f23d`): the overlay is removed
  (a write inside the window lowers `hi` to its bucket or waits for that one bucket; run 168 on
  AWS found no difference from the overlay); a full arena latches the server to classic saves
  until restart; `hybrid-snapshot` is turned on only at startup and can be turned off at runtime;
  every kvobj carries the epoch, so the stamp by copy is gone; the figure is redrawn. Verified at
  `394cc7b60` (the commit after it changes docs only): C unit tests 160 of 160; full suite with
  defaults 7689 ok; with hybrid on 7685 ok and one failure (upstream's HPERSIST-replay timing test
  in `hash-field-expire`, a 50 ms TTL between two commands; 6 of 6 passes alone); module API with
  hybrid on 980 of 980. Not run on these commits: TSan, ASan.
- Not reviewed by this work: `2ef040b84` (a listpack hash with field TTLs is placed by size) and
  the uncommitted edits in the main checkout.
- S3 (`1d63d3e0a`, see "Simplifications" below) and the removal of the unreachable held-dict
  paths (B13, B14) were verified with the C unit tests (224), `unit/hybrid_snapshot` (98 ok),
  `unit/cluster/atomic-slot-migration` (122 ok), `integration/replication` (85 ok) and
  `unit/other` (43 ok), all with `hybrid-snapshot yes`. Not run on them: TSan, ASan, the full
  suite.

## Decisions waiting

| Item | Question | Recommendation |
|---|---|---|
| S1.1 | Drop command-form AOF rewrite (`aof-use-rdb-preamble no`) from the hybrid path? About 80 lines | Yes: the classic rewrite covers it |
| S1.2 | Drop `RM_ForkWithFlags` / `REDISMODULE_FORK_NO_KEYSPACE` from the first PR? About 210 lines with tests | Decide with the PR split; a new public module API draws its own review |
| S1.3 | Drop the trim save-wait (a trim that meets a held dict runs as an active trim)? About 110 lines of `cluster_asm.c`, closes B23 | Lean yes: the one unexplained stuck trim was seen here |
| S1.4 | `HYBSNAP_EPOCH_IF_FREE` and the hidden `hybrid-snapshot-epoch-prealloc`: keep one mode? | Done (`394cc7b60`): both are removed; every kvobj carries the epoch while the feature is on |
| S1.5 | `DEBUG HYBRID-SNAPSHOT PLACEMENT` / `DRIFT`: keep, or build only under `REDIS_TEST`? About 150 lines for 3 test uses | Keep until drift is measured (see U4) |
| S1.6 | `HYBSNAP_MSG_ABORT` and the child's NOERROR path: main thread kills the child instead? About 30 lines, removes B16 | Yes |
| S1.7 | Atomic slot migration's slot snapshot as a second PR? | Yes, it is the newest part |
| U1 | The PR split (8 steps proposed in the review) | Needed before any upstream work |
| housekeeping | `.mfiles/bgsave-blog/` is tracked and `.gitignore` has a `.scratch/` line | Remove both on the upstream-bound branch |
| U5 | Startup-only switch instead of `CONFIG SET hybrid-snapshot` | Done half way (`2818d4298`, `394cc7b60`): on only at startup; `CONFIG SET hybrid-snapshot no` works at runtime and holds until restart. The epoch-after-the-fact paths are removed. The arena flip stays: classic saves still run with values in the arena |

## Open bugs

None is known to corrupt data or crash in a flow the server reaches today.

B13 and B14 are closed: the paths they were in were unreachable in the server and are
removed. `kvstoreEmpty`, `kvstoreRelease` and `kvstoreMoveDict` now assert that no dict is held by
a save; FLUSHDB hands the db to the save whole, a full-sync load kills the save first, and a slot
trim waits for the save or deletes key by key. `freeDetachedDictAsync` went with them (the only
detached dict left is an emptied one, freed inline), and so did the 7 unit test conditions that
moved, released or emptied a held dict.

| ID | What | Note |
|---|---|---|
| B16 | ABORT can be framed after a truncated head message; the child may exit 1 and record an error for an intentional abort | S1.6 removes it |
| B19 | A negative `rdb-key-save-delay` is ignored, so tests that pace a save with it run unpaced with hybrid on | Low value |
| B21 | `moduleHasSaveCallbacks` misses modules that subscribe only to `CLUSTER_SLOT_MIGRATION` and counts FORK_CHILD handlers, which run in the parent | Changes which modules force a classic save: a policy choice |
| B22 | FLUSHDB of a db that was empty at the fork instant keeps the flushed structures until the save ends | Memory only |
| B23 | A trim waiting for the save keeps `isSlotInTrimJob` true for the rest of the save: re-import and `SETSLOT` refused, memory held | S1.3 removes it |
| B24 | The arena's explicit tcaches are never destroyed: a thread-per-request module leaks one per thread, and past about 4094 the code falls back to no tcache | Allocator level |
| B18, rest | `killThreads()` does not know the scan thread | SIGALRM part fixed |
| B25, rest | `hybsnapKvobjIsWritable` inside `debugServerAssert` opens a section, so debug and release builds behave differently | Asserts kept because the daily CI builds with `-DDEBUG_ASSERTIONS` |
| B9, rest | `RM_RdbSave` in the no-keyspace child was not checked | |
| B17, rest | END carries the KVOBJ count in 32 bits | Config capped at 1 GB |
| B10, B5 (module threads) | Module contract: the READ-handle rule went with the stamp by copy (`394cc7b60`). The rule about the GIL, now rule 4, stays in the spec and the `RM_SetModuleOptions` comment | A rule; no code enforces it |
| long script | `hybsnapSaveCron` does not run during a script, so the retained limit is not checked for the main thread's queue until the script ends | A question only when the child is slow to read |

Scan-thread reads of main-thread state that TSan may report, benign in value:
`server.lfu_decay_time` and `server.unixtime` through `LFUDecrAndReturn`, `o->lru` against
`RM_SetLRU`, `kvBits.no_evict`. `hybsnapMsgHdr` writes 4 uninitialized padding bytes to the pipe.

## Simplifications

- **S3, done except two pieces (`1d63d3e0a`).** `hybsnapScanCtx` is folded into `hybsnapSave`: one
  struct, the scan calls `hybsnapSaveDispatch` / `WindowDone` / `ThreadDone` / `StoreDone` and
  `freeDetachedDictAsync` directly, the four hook pointers are gone, and `num_stores`, `skip_dicts`
  and `skipped_keys` merged into `dbnum`, `trim_slots` and `keys_skipped`. The generation stamp,
  `cur_dict` and `ctx->hi` are removed. About 40 lines net; the diff is large because of the rename.
  - The unit tests were not rewritten: the save keeps three test-only fields (`test_dispatch`,
    `test_dict_done`, `test_priv`), and with `test_dispatch` set the save's own steps are skipped.
    `has_ov`, `ov_priv`, `skip_stamped` and `hybsnapGuardPriv.user` stay for the same reason.
    Removing them means rewriting the tests to drive a real save.
  - Lost with the generation stamp: the assertion that a queried dict belongs to this save.
  - Left: gather the file statics into one struct; derive dict completion from `lo` instead of
    the ring and the event notifier (about 120 lines, medium risk).
- **S4. The overlay.** Done: B13 and B14 (asserts in `kvstoreEmpty`, `kvstoreRelease`,
  `kvstoreMoveDict`); the store refcount; the `detached` flag (a store does not free an emptied
  dict a save holds, the save asks it to when it completes the dict; INFO
  `hybrid_snapshot_detached_dicts` removed); `kvstoreDictTwoPhaseUnlinkFreeKey`; `ov->kvs`; the
  second `enter` call; the six arena ternaries in `dict.c` (`dictAlloc`). Left: key the ring by a
  hash instead of the dense scan index; drop the overlay's own pause and `paused_ms`; split the
  two-part header. The overlay itself is removed since (`eb1b2d3a5`: a write inside the window
  lowers `hi` to its bucket or waits for that one bucket), and what was left here went with it.
- **S5. Save orchestration.** Reuse `rdbSaveToSlavesSockets` / `rdbSaveBackground` with a hook
  instead of re-implementing them (about 100 lines); one format-ops table instead of the `kind` +
  `aof_cmd_form` + `slots_form` + `rdb_channel` if-chains; `hybsnapKillChild()` by child type;
  drop `oq_pool` if a benchmark shows no difference; trim the zmalloc surface (about 20 symbols);
  one module-guard helper; fewer log lines per save.
- **S5, one placement point.** The review proposed calling placement from `updateSlotAllocSize`.
  On a closer look that does not work as is: every caller guards it with
  `server.memory_tracking_enabled` (off by default), and it would move `o->ptr` inside an
  accounting call. If drift matters, add explicit `hybsnapEnsureValueArena` calls at the listpack and
  intset growth sites instead.
- **S6 leftovers.** `ext_word` / `ext`. The three class predicates were looked at and kept: they
  answer different questions (may, should by size, is) and merging two saves about three lines.
- **S7 leftovers.** No INFO field says why the last save aborted; no figure for time parked at the
  queue bound; no latency-monitor sample for the abort path. `hybrid-snapshot-max-queued-bytes`
  could be a constant in a first version.
- **S8.** Looked at, no change made. Candidates remain: fewer arena-visibility entry points,
  `hybsnapSaveOwnsKvstore` + `hybsnapSaveDetachDb` as one call, `hybsnapSaveSetKeySaveDelay`.
- **D3 leftover.** Done: the figure is redrawn without the overlay; its source is
  `docs/images/hybrid-snapshot-flow.svg`, rendered with Inkscape.

## Operations and performance (U4), nothing done

- Values that outgrow the cap in place stay in the arena ("drift"). Bounded by the listpack
  limits, not measured. `DEBUG HYBRID-SNAPSHOT DRIFT` reports it.
- Cluster mode emit-ahead: each written key of a different slot is its own message plus a
  SLOT_INFO record.
- `hybsnapWindowAdvance` walks every remaining dict index once fewer than W buckets remain; the
  thread's wait at `hi` polls with `usleep(20)`.
- Arena exhaustion: done (`2818d4298`). The request that finds the arena full gets default-arena
  memory and the server latches to classic saves until restart (`hybrid_snapshot_arena_full`); a
  save running at that moment finishes as hybrid. Real exhaustion of the range was only simulated
  (`DEBUG HYBRID-SNAPSHOT ARENA-LIMIT`).
- The save's overhead is excluded from eviction, so `used_memory` can exceed `maxmemory` by the
  retained limit plus the queue bound (356 MB by default). `redis.conf` does not say so.
- Questions an upstream maintainer will ask, with no number in the branch: the cost on SET of
  moving every small value into the arena; 16 TB of reserved address space with the feature off;
  the two compares on every `zfree`.

## Tests

- The daily CI jobs (`test-hybrid-snapshot`, `test-hybrid-snapshot-sanitizer`) have never run on
  GitHub.
- Sanitizer builds have no arena, so placement and fork visibility have no sanitizer coverage.
  They run hybrid saves only because `tests/assets/default.conf` sets
  `hybrid-snapshot-allow-no-arena yes`.
- Missing scenarios: a forked Lua debugger session during a hybrid save; `RM_Call("BGSAVE")` from a
  command holding a write handle; child killed at each stage per save kind; `pthread_create`
  failure; fork failure fd count (B11's fix has no test); CLUSTER RESET HARD; `RM_ResetDataset`;
  replica of replica; TLS; io-threads; a multi-db dump with emit-ahead loaded by `redis-check-rdb`,
  an older server and librdb.
- Flaky by design: assertions that compare client speed with a slowed save, and fixed sleeps, in
  `tests/unit/hybrid_snapshot.tcl`. The file is about 3000 lines and uses `rdb-key-save-delay` over
  100 times; split by area and add one "start a slow save" helper.
- The C unit tests are 35% of `src/hybrid_snapshot.c`.

## Seen once, not explained

- **Stuck trim.** In one run of `unit/cluster/atomic-slot-migration` with hybrid on under parallel
  load, after the eviction test failed, three instances kept `trim_tasks=1` that never completed
  and the later tests of the file timed out. Not seen in 8 later runs, nor in the full suite at
  `521e68c4d`.
- **Command-form `BGREWRITEAOF` harness test** failed once under parallel load ("rewrite did not
  end"), passed alone.
- **ASan, retained-limit test:** one command took 77 ms against the 50 ms latency threshold while
  the 16-client full suite ran beside it; 3 of 3 passes alone.

## Build and test notes

- After the upstream merge an old build tree needs `src/*.d` and `src/Makefile.dep` removed
  (upstream renamed `entry.h`).
- With gcc 11, upstream's `listpack.c` test code trips `-Werror=array-bounds`:
  `make REDIS_CFLAGS='-DREDIS_TEST -Werror -Wno-error=array-bounds'`.
- Whole suite with the feature on: `./runtest --config hybrid-snapshot yes`.
- Sanitizers: `make MALLOC=libc SANITIZER=thread|address REDIS_CFLAGS='-DREDIS_TEST'` in a clean
  copy of the tree (a stale `src/.make-settings` gives an uninstrumented binary); TSan needs
  `setarch $(uname -m) -R` in front of the server and of `./runtest` on this kernel.
- C unit tests: `./src/redis-server test hybrid_snapshot` (224 with jemalloc; the libc count was
  not recounted).
