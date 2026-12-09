/*
 * Copyright (c) 2026-Present, Redis Ltd.
 * All rights reserved.
 *
 * Licensed under your choice of (a) the Redis Source Available License 2.0
 * (RSALv2); or (b) the Server Side Public License v1 (SSPLv1); or (c) the
 * GNU Affero General Public License v3 (AGPLv3).
 *
 *
 * HYBRID SNAPSHOT
 * ---------------
 * To reduce copy-on-write during a fork-based save (BGSAVE, full sync, AOF
 * rewrite, slot migration), the hybrid snapshot feature (`hybrid-snapshot`)
 * maintains two distinct jemalloc arenas. The hybrid arena is marked
 * MADV_DONTFORK, so the child never maps it; it holds the kvstore, the kvobj
 * headers and the small values held in one allocation (NOFORK). The default
 * arena is forked as usual and holds the rest, including the big values (FORK).
 *
 * During a hybrid snapshot the keyspace dict being scanned has its rehashing
 * and auto-resize paused, so its bucket positions are stable. A scan thread of
 * the parent runs in the background and reads the buckets in a fixed order: it
 * serializes the NOFORK values itself and sends the child a header copy of
 * each FORK key; the child serializes those from its own fork-instant memory
 * and writes the output. Before the main thread writes a key the scan has not
 * reached, it emits the key itself (serialized, or as a header copy) and the
 * thread forwards it to the child.
 *
 * The two threads synchronize through a sliding window of bucket positions,
 * [lo, hi). The thread publishes lo (every bucket position below it is read)
 * and never reads at or past hi, which the main thread caps W buckets past lo
 * while a write section is open. The zone of the bucket a command writes
 * decides how:
 *   behind  below lo      in place.
 *   inside  in [lo, hi)   the main thread lowers hi to the bucket, or waits
 *                         until the thread has read it or given it up (see
 *                         below): the bucket is then ahead or behind.
 *   ahead   hi and above  the main thread emits the key first, stamps it with
 *                         the save's epoch (the thread skips it), then in place.
 * So every fork-instant key is written exactly once, and a write waits at most
 * for the thread to read one bucket.
 *
 * A WRITE INSIDE THE WINDOW
 * -------------------------
 * Here p is the position of the bucket a command writes. A position is one
 * uint64_t that packs the dict's ordinal in the scan order, the table (0, or 1
 * while rehashing) and the bucket index, so integer order is scan order (lo,
 * hi and cur are positions too).
 *
 * Two ranges start at lo. The window is the limit the main thread sets: when
 * a write section opens, hi is W buckets past lo, and it does not rise until
 * the section closes (in beforeSleep()). The batch is the part of the window
 * the thread has claimed: before it reads, it announces in cur the last
 * bucket of its next batch and of the buckets it prefetches past it (B
 * buckets in all).
 *
 *     scan order -->
 *            lo             cur                         hi
 *      saved |   announced   |   in window, unclaimed   |  out of the thread's
 *            |<--- <= B ---->|                          |  reach, this section
 *            |<----------------------- W -------------->|
 *
 *     p < lo           behind: saved already. main thread can modify safely.
 *     lo <= p <= cur   announced: the main thread waits, at most one bucket.
 *     cur < p < hi     not announced: the main thread lowers hi to p, no wait.
 *     p >= hi          ahead already: no shared word is written.
 *
 * So W decides how many writes need the thread at all, and B how many of
 * those wait; a wait is for one bucket whatever the two sizes are. Defaults:
 * W = 512 (HYBSNAP_WINDOW_BUCKETS_DEFAULT), B = 32 + 16 (HYBSNAP_SCAN_BATCH +
 * HYBSNAP_SCAN_LOOKAHEAD). The claim never passes hi (cur is lowered to
 * hi - 1), and a window that opens never cuts the claim (hi is at least
 * cur + 1).
 *
 * The two threads meet on three atomic words, without a lock. lo tells what
 * the thread has finished, not what it is on: lo == p holds both while the
 * thread reads p and while it is blocked before p. So the thread also
 * publishes cur, the last bucket it announced: it reads a bucket only after
 * storing cur at or past it and then loading hi, and it loads hi again before
 * every bucket. The main thread, to write bucket p in [lo, hi), stores hi = p
 * and then loads cur:
 *   cur < p    p is not announced, and the thread's next announcement sees
 *              hi = p and stays below it: p is ahead, no wait (a pullback).
 *   cur >= p   p is announced. The main thread spins (CPU pause, then
 *              sched_yield) until one of:
 *                lo > p    the thread read p: behind, hi is restored.
 *                cur < p   the thread saw hi = p before its next bucket and
 *                          gave up the buckets from p on: ahead, hi stays.
 * Each side stores and then loads (seq_cst), so at least one sees the other:
 * the thread never reads a bucket the main thread took for ahead. The thread
 * lowers cur below its next bucket before it blocks (a full queue, the stall
 * at hi), so the wait is at most the rest of the bucket it is reading: its
 * small values, each at most hybrid-snapshot-small-max-bytes, and a header
 * copy per big key. That bounds the work, not the time: the thread can be
 * descheduled inside a bucket.
 * (main thread: hybsnapWindowYield, hybsnapScanReach. Scan thread: hybsnapScanHiPulledBack)
 *
 * rdbSaveBackground(), rdbSaveToSlavesSockets(), rewriteAppendOnlyFileBackground():
 * Ask hybsnapSaveEligible() and, on yes, call one of the hybsnapStart*() functions
 * below; otherwise they run the classic child, for which the arena is made forkable.
 *
 * TODO (measure first): client reply buffers and replication backlog blocks in the arena too.
 *
 * The design, with its invariants, memory bounds, interactions and module
 * contract: docs/hybrid-snapshot.md. Implementation: hybrid_snapshot.c (its
 * head lists its sections; unit tests: redis-server test hybrid_snapshot),
 * kvstore.c (the snapshot hooks), zmalloc.c (the arena).
 */

#ifndef __HYBRID_SNAPSHOT_H
#define __HYBRID_SNAPSHOT_H

#include <stddef.h>
#include "server.h"   /* kvobj, kvstore, listpackEx; server.h includes this header at its end */
#include "sds.h"
#include "intset.h"

typedef enum hybsnapValueClass {
    HYBSNAP_NOFORK = 0,   /* Value in the hybrid arena - serialized by the scan thread. */
    HYBSNAP_FORK   = 1,   /* Value in forkable memory  - serialized by the fork child. */
} hybsnapValueClass;

/* ---- hybrid arena (can be toggled forkable or not) ----------------------- */

/* If supported create the arena: once, main thread, before the first zmalloc_hybrid*() */
void hybsnapArenaInit(void);

/* 1 if the arena exists (DONTFORK or currently forkable). */
static inline int hybsnapArenaExists(void) { return zmalloc_hybrid_arena_index() != UINT_MAX; }

/* 1 if hybrid arena exists and set to MADV_DOFORK */
int hybsnapArenaIsForkable(void);

/* 1 when a fork child gets the entire keyspace in its address space */
static inline int hybsnapForkSeesKeyspace(void) {  return !hybsnapArenaExists() || hybsnapArenaIsForkable(); }

/* redisFork(), parent side: a child that walks the keyspace needs the arena mapped. */
void hybsnapArenaBeforeFork(int purpose, int flags);

/* After a child of any type ended: back arena to DONTFORK when the feature is on. */
void hybsnapArenaChildExited(void);

/* On redisFork(,+REDIS_FORK_NO_KEYSPACE) hybrid arena is unmapped: its range is reserved. */
void hybsnapChildNoKeyspaceInit(void);

/* Is this process is a child and keyspace is unavailable (hybrid arena unmapped) */
int hybsnapIsChildNoKeyspace(void);

/* ---- Classification and placement ---------------------------------------- */

/* Apply the policy to a value: move it into or out of the arena (only the value moves, never the header). */
void _hybsnapEnsureValueArena(robj *o);

/* Ensure the value is in the arena its encoding and size call for: it may move in or out. */
static inline void hybsnapEnsureValueArena(robj *o) {
    if (unlikely(zmalloc_hybrid_arena_enabled())) _hybsnapEnsureValueArena(o);
}

/* As obj value increase, move it to "common" arena to make it avail to child */
void hybsnapValueDetachFromArena(robj *o);

/* ---- Save epochs (object.h kvobjGetEpoch) ---------------------------------- */

/* While the feature is on every kvobj gets a save epoch when it is created
 * (kvobjCreate*), stamped with hybsnap_epoch_stamp: the running save's epoch,
 * else the last save's (older than the next one). Main thread. */
extern uint32_t hybsnap_epoch_stamp;

/* ---- Window and write sections ------------------------------------ */

/* End the open write section, if any: lift the cap. Called where the main thread holds no
 * link or kvobj pointer into the keyspace: just before the event loop sleeps
 * (beforeSleep, after its early return for processEventsWhileBlocked) and
 * when a module thread releases the GIL. A no-op outside a section: one
 * relaxed load. */
void hybsnapSectionClose(void);

/* ---- The server keyspace on the scan ------------------------------------- */

/* dictType.pausedExpandAllowed of the keyspace: may a dict whose layout a save
 * holds grow into a new table 1 now (hybrid_snapshot.c)? */
int hybsnapDictPausedExpandAllowed(dict *d);

/* ---- Hybrid snapshot: the save --------------------------------------------- */

/* What a hybrid save writes. */
typedef enum hybsnapSaveKind {
    HYBSNAP_SAVE_RDB     = 0,   /* BGSAVE or disk-based full sync: a file (filename, rsi, rdbflags) */
    HYBSNAP_SAVE_SOCKETS = 1,   /* diskless full sync: the replicas' sockets (rsi) */
    HYBSNAP_SAVE_AOF     = 2,   /* BGREWRITEAOF: the AOF base file */
} hybsnapSaveKind;

/* The one decision for rdb.c, replication.c and aof.c: 1 when a hybrid save
 * serves this request (the start functions below), 0 when the caller runs the
 * classic child. Call it only when the save is about to start: a classic
 * answer given because the last hybrid save of this kind was aborted at the
 * retained limit is given once, the save after it is hybrid again. */
int hybsnapSaveEligible(hybsnapSaveKind kind, int req);

/* Start a hybrid snapshot, verify before hybsnapSaveEligible() */
int hybsnapStartSaveBackground(int req, char *filename, rdbSaveInfo *rsi, int rdbflags);
int hybsnapStartSaveToSlavesSockets(int req, rdbSaveInfo *rsi);
int hybsnapStartRewriteAofBackground(void);

int hybsnapConfigIsValid(int val, const char **err);
int hybsnapConfigApply(const char **err);

int hybsnapIsEnabled(void);
void hybsnapArenaCron(void);    /* serverCron: says once that the arena was found full */

int hybsnapSaveIsInProgress(void);

/* Events during a save: a store the save is scanning; FLUSHDB/SWAPDB hand their dbs to the save. */
int hybsnapSaveOwnsKvstore(kvstore *kvs);

int hybsnapSaveDetachDb(kvstore *keys, kvstore *expires, void *subexpires, dict *stream_idmp_keys, kvstore *blessed);
/* Main thread: stop the scan (not the child, see killRDBChild). */
void hybsnapSaveAbort(void);
/* The one child-end hook, for every child type, before the type's done handler. */
void hybsnapOnChildEnd(int exitcode, int bysignal);

/* serverCron: act on a pending retained-limit abort, start the classic save that replaces an aborted one. */
void hybsnapSaveCron(void);

/* Read paths: is 'kv' a fork-instant original the save has not serialized yet (opens the command's write section). */
int hybsnapKvobjIsPendingSave(redisDb *db, kvobj *kv);

/* A read path about to write 'kv' in place: the object to write (the key's kvobj after a write lookup, when it was pending save). */
kvobj *hybsnapPrepareMutation(redisDb *db, robj *key, kvobj *kv);

/* Debug-build check at the write funnels (debugServerAssert): 'kv' is safe to
 * change in place, or to delete, during a hybrid save (not pending save, or
 * its value never moves). */
int hybsnapKvobjIsWritable(redisDb *db, kvobj *kv);

/* ---- Observability -------------------------------------------------------- */

/* INFO memory / persistence fields, DEBUG HYBRID-SNAPSHOT (1 when handled), the INFO sections safe in the hybrid child (else NULL). */
sds hybsnapInfoMemory(sds info);
sds hybsnapInfoPersistence(sds info);
int hybsnapDebugCommand(struct client *c);
const char *const *hybsnapCrashReportInfoSections(void);

/* The save's memory in the parent that the classic child would hold in its own process: excluded from the eviction calculation. */
size_t hybsnapSaveOverheadBytes(void);
size_t hybsnapSaveKeysProcessed(size_t classic);

/* ---- debug and tests ------------------------------------------------------ */

/* CONFIG SET rdb-key-save-delay: reaches the running scan thread (DEBUG) */
void hybsnapSaveSetKeySaveDelay(int usec);

#ifdef REDIS_TEST
int hybsnapTest(int argc, char *argv[], int flags);
#endif

#endif /* __HYBRID_SNAPSHOT_H */
