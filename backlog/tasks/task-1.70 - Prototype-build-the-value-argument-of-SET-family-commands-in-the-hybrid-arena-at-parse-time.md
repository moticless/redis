---
id: TASK-1.70
title: >-
  Prototype: build the value argument of SET-family commands in the hybrid arena
  at parse time
status: In Progress
assignee: []
created_date: '2026-12-08 08:16'
updated_date: '2026-12-08 13:58'
labels:
  - performance
  - prototype
dependencies: []
references:
  - src/networking.c
  - src/hybrid_snapshot.c
  - src/object.c
  - src/db.c
  - utils/snap-bench/cmdbench.sh
  - utils/snap-bench/RESULTS.md
parent_task_id: TASK-1
priority: medium
ordinal: 67000
---

## Description

<!-- SECTION:DESCRIPTION:BEGIN -->
Why: Run 169 part D (plain commands, no save running; utils/snap-bench/RESULTS.md) shows SET of a 100-byte string costing more with hybrid-snapshot yes than on stock ff28c55fc (first two repetitions: about +14% instructions per command and -21% throughput at pipeline 200, about 4% at pipeline 1; GET, HGET and HSET within 1% on instructions). Final numbers are in RESULTS.md once the run ends.

Cause: the parser builds every argument in the default heap (createStringObject in processMultibulkBuffer) before the command is known. Stock SET keeps that buffer as the stored value (dbSetValue swaps the pointer, kvobjSet reuses it). With the feature on the stored value has to be in the hybrid arena, so _hybsnapEnsureValueArena allocates there, copies and frees the original (hybsnapSdsMove): one more allocation, copy and free per SET of a raw string between 45 bytes and hybrid-snapshot-small-max-bytes.

Idea (owner, 2026-12-08): identify the command early in the parse and let the command say which arguments it stores as the key's value; the parser builds those in the arena.

Prototype design:
- struct redisCommand gets a runtime field pair: index of the first argument the command stores as a string value, and a step (0 = one argument). Set at startup for SET, SETNX, SETEX, PSETEX, GETSET, MSET, MSETNX.
- processMultibulkBuffer: when the feature is on, the client is parsed on the main thread and the bulk length is above the embstr limit and at most the small-value limit, identify the command (the previous command if its name matches argv[0], as preprocessCommand does, else a lookup) and, if this argument index is a stored value, build its sds in the arena.
- _hybsnapEnsureValueArena stays as it is: a missing or wrong hint costs today's copy, never correctness. A hinted argument that is not stored (NX fails, error, DISCARD) is freed back to the arena.

Out of scope for the prototype: parsing in I/O threads (their arena tcaches are not flushed by the cron), the inline protocol, arguments built by scripts and modules, APPEND, the command JSON files (the hint is set in code).

Work happens in a separate worktree so the main tree keeps only the Run 169 changes.
<!-- SECTION:DESCRIPTION:END -->

## Acceptance Criteria
<!-- AC:BEGIN -->
- [x] #1 With hybrid-snapshot yes, SET of a raw string under the small-value limit stores the parsed buffer with no move (a test or counter shows it)
- [x] #2 cmdbench on the c7i.4xlarge: set100 at pipelines 1 and 200, instructions per request and throughput against stock and against the build without the change, 5 repetitions
- [ ] #3 The other cmdbench tests and the feature-off configuration do not get slower (within the run's spread)
- [x] #4 C unit tests, unit/hybrid_snapshot and unit/type/string pass with hybrid-snapshot yes
- [x] #5 What the prototype does not cover is written in the task notes
<!-- AC:END -->

## Implementation Notes

<!-- SECTION:NOTES:BEGIN -->
2026-12-08: prototype in worktree .worktrees/arg-arena (branch proto-arg-arena from bd4e90654, nothing committed). Two changes. H (hint): redisCommand.value_arg_first/value_arg_step filled at startup for set, setnx, setex, psetex, getset, mset, msetnx, msetex; processMultibulkBuffer() resolves the command once per pending command and builds a hinted argument above 44 bytes and within the small class with createValueStringObject() (arena sds); _hybsnapEnsureValueArena stays the authority. S (size): hybridArenaTryAlloc() computes the usable size with je_nallocx() instead of zmalloc_size(), zmalloc_hybrid_usable_slow() returns it, and the RAW string case of _hybsnapEnsureValueArena takes the size from the sds header. S came from the SET profile: je_malloc_usable_size was 351 of the 508 extra cycles per request. Local, with both: -Werror build; unit/hybrid_snapshot 98 pass with hybrid-snapshot yes (new test: no value move for the eight commands, MULTI/EXEC and SET NX; a script's SET still moves; a 6000 B value stays in the default heap); unit/type/string, incr, keyspace, multi, hybrid_snapshot_review 357 pass with the feature on; unit/type/string and keyspace 252 pass with defaults; C unit tests 166 pass. Found: MSETEX with EX moves the value even with the hint, because setExpire() runs while argv still shares the kvobj and kvobjSet() duplicates the sds (stock duplicates too).

2026-12-08, Run 170 part A (RESULTS.md; c7i.4xlarge, cmdbench string tests, 5 reps, medians against stock ff28c55fc). SET 100 B at pipeline 200: as built -16.9% throughput, +13.7% instructions, +20.3% cycles; size computation alone -7.5%, +11.8%, +8.3%; hint alone -15.5%, +10.6%, +17.3%; both -7.6%, +8.8%, +7.5%. SET 1 KB at pipeline 200: as built -6.7%, +12.6%, +10.4%; size 0.0%, +11.3%, +3.8%; hint -6.7%, +8.6%, +11.5%; both 0.0%, +7.7%, +3.5%. SET 8 KB (over the cap) also gains from the size change: +7.1% cycles to +2.1%. Pipeline 1: SET 100 B +2.6% cycles as built, +0.1% to +0.7% with the size computation. GET unchanged. Reading: the size computation recovers most of the cycles; the hint adds 3.0 to 3.6 points of instructions, under one point of cycles and no throughput on top of it, because the copy it removes is cheap next to the lookup, and alone it only moves the three lookups to the parse-time block. So the hint is not justified by the arena choice alone.

Limitations of the prototype (AC 5): only arguments parsed on the main thread are hinted (an I/O thread has its own arena cache, but nothing flushes it); inline protocol, arguments built by scripts, modules and AOF loading are not hinted; arguments of 32 KB or more that take over the query buffer bypass it; MSETEX with EX still moves the value (upstream duplicates the sds when setExpire() finds the kvobj shared with argv); APPEND is not hinted; the hint is set in code at startup (hybsnapInitCommandValueArgs), not in the command JSON files; on the instance the move counter was not read (cmdbench starts servers without enable-debug-command), so 'no move' rests on the laptop test.

2026-12-08, Run 170 part B (RESULTS.md, run170-all.csv): size + hint (sh) against the build as it was (on) on all nine cmdbench tests, 3 reps, and both builds with the feature off. SET gains as in part A (100 B at pipeline 200: +13.2% throughput, -4.3% instructions, -11.8% cycles). AC 3 is NOT met: with the feature on every other command pays +0.4% to +0.6% instructions (get100 4515 against 4497, hset_small 6528 against 6491, identical in the three reps) and about +2% cycles on get100 and hset_small with non-overlapping ranges; with the feature off +0.2% to +0.3% instructions, cycles overlapping except hset_small (+1.1%). Not separated: whether the 2% of cycles is the hint's code or binary layout. Recommendation to the owner stands: drop the hint (under one point of cycles on SET beyond the size computation, which is now in the main tree as TASK-1.71; the Run 172 profile puts the copy it removes at 53 of the 155 cycles left). Owner has not decided; the worktree .worktrees/arg-arena is kept uncommitted.
<!-- SECTION:NOTES:END -->
