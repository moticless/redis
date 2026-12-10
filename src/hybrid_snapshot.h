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
 *    1. Overview
 *    2. Value classes and the arena
 *    3. One save, end to end
 *    4. Save epochs
 *    5. A write inside the window
 *    6. Dict lifecycle
 *    7. Serialization pipeline and backpressure
 *    8. Invariants
 *    9. Entry points
 *   10. Glossary
 *   11. Where to read
 *
 * 1. OVERVIEW
 * -----------
 * To reduce copy-on-write during a fork-based save (BGSAVE, full sync, AOF
 * rewrite, slot migration), the hybrid snapshot feature (`hybrid-snapshot`)
 * maintains two distinct jemalloc arenas. The hybrid arena is marked
 * MADV_DONTFORK, so the child never maps it; it holds the kvstore, the kvobj
 * headers and the values held in one small allocation (NOFORK). The default
 * arena is forked as usual and holds the rest (FORK).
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
 * The output is that of a classic save: the dataset at the fork instant, in
 * the same format (RDB, AOF base, slot snapshot stream), with the replication
 * offset taken before the fork. Any replica version loads it.
 *
 * 2. VALUE CLASSES AND THE ARENA
 * ------------------------------
 *   NOFORK  a value in one allocation of at most
 *           hybrid-snapshot-nofork-max-bytes (4096 by default): a string, a
 *           listpack, an intset, a listpackEx with its listpack. Int and
 *           embstr strings are inside the kvobj.
 *   FORK    the rest: hash table, skiplist, quicklist, stream, module types,
 *           a value above the cap, and any key with module key metadata
 *           (module callbacks run only in the child).
 * The class is applied to the value when a key is inserted, when a string
 * grows in place and when an encoding conversion yields one allocation
 * (hybsnapEnsureValueArena). Only the value moves between the arenas: the
 * kvobj, and every pointer to it, stays.
 *
 * The arena is one address range reserved at startup (64-bit Linux with
 * jemalloc). zfree() and zrealloc() recognise its blocks by address, so no
 * caller needs the class to free. The feature is turned on at startup only,
 * so every key is placed and carries an epoch (section 4) from the start;
 * CONFIG SET hybrid-snapshot no turns it off until restart. A request that
 * finds the arena full gets default-arena memory and latches the arena as
 * full until restart: nothing new is placed in it and every later save runs
 * the classic child.
 *
 * 3. ONE SAVE, END TO END
 * -----------------------
 * Three parties take part in a save:
 *   main thread  serves commands; emits a key itself before it writes one
 *                the scan has not reached.
 *   scan thread  one per save, in the parent: reads the keyspace and feeds
 *                the child.
 *   child        writes the output. It has the forkable memory as it was at
 *                the fork (copy-on-write) and no keyspace. The parent feeds
 *                it through two pipes, and reports how much is queued for it
 *                in one shared page.
 *
 * The steps:
 *   freeze    (main) take the save's epoch; reference every non-empty dict,
 *             mark it PENDING and record it in the save's table; install the
 *             store's snapshot hooks (kvstore.h). Nothing is paused yet.
 *   fork      (main) redisFork() with REDIS_FORK_NO_KEYSPACE. The child
 *             reserves the arena's range, so nothing of its own maps there.
 *   scan      (thread) dict by dict, bucket by bucket (sections 4 to 6).
 *             (main) serves commands; a write to a frozen dict first goes
 *             through the store's prepare hook (the funnel).
 *   complete  (main) for each dict the thread reports as read: resume its
 *             rehashing and resize, drop the reference.
 *   end       (thread) after the last dict: wait for an open write section
 *             to close, forward the last records, send END. (child) footer,
 *             fsync, rename, exit. (main) the classic done handler calls
 *             hybsnapOnChildEnd(): join the thread, release the save.
 *
 * The path the records take to the child, and what a slow child does to it:
 * section 7.
 *
 * 4. SAVE EPOCHS
 * --------------
 * The save epoch is a global 32-bit counter (hybsnap_epoch_stamp). Each save
 * increments it when it starts, at the freeze step just before the fork, and
 * the new value is that save's epoch. Every kvobj carries a 4-byte epoch at
 * the end of its allocation (kvobjGetEpoch), set at creation to the counter's
 * current value. The thread skips a key whose epoch is at least the save's:
 * the main thread emitted it ahead, or it was created after the fork instant.
 * A key with an older epoch is fork-instant. Stamps are never cleared (they
 * are older than the next save's epoch), and a stamp is written in place: it
 * never moves a key.
 * Only the main thread writes epochs, only at or beyond hi and inside a write
 * section, and the thread reads a bucket only after it loaded a hi past it.
 * So the key needs no atomics.
 * Wraparound is not handled: after 2^32 saves an old stamp would compare as
 * new and its key would be skipped. At one save per second that is about 136
 * years.
 *
 * 5. A WRITE INSIDE THE WINDOW
 * ----------------------------
 * Here p is the position of the bucket a command writes. A position is one
 * uint64_t, most significant field first, so integer order is scan order
 * (lo, hi and claim are positions too):
 *
 *     [ dict ordinal : 22 ][ phase : 2 ][ bucket index : 40 ]
 *
 *   dict ordinal  the dict's number in the scan order: the dbs in order,
 *                 and within a db its dicts (one, or one per cluster slot).
 *   phase         0 the dict's layout (its table sizes, read first),
 *                 1 table 0, 2 table 1 (only while rehashing).
 *   bucket index  the bucket in that table.
 *
 * The two threads meet on three atomic words, without a lock:
 *   lo     (thread) every bucket below it is read.
 *   hi     (main thread) the window's end: the thread reads nothing at or
 *          past it. W buckets past lo when a write section opens, and it does
 *          not rise until the section closes (in beforeSleep()).
 *   claim  (thread) the end of what the thread may be reading: [lo, claim).
 *          Before every bucket it stores claim (past that bucket and the L
 *          buckets its prefetch reads) and then loads hi. lo alone cannot
 *          tell reading p from blocked before p.
 *
 *     scan order -->
 *            lo            claim                        hi
 *      saved |   announced   |   in window, unclaimed   |  out of the thread's
 *            |<-- <= L+1 --->|                          |  reach, this section
 *            |<----------------------- W -------------->|
 *
 * A write to bucket p. Only when p is inside [lo, hi) does the main thread
 * write a shared word: it stores hi = p, then loads claim.
 *     p < lo            behind  saved already, main thread can modify safely.
 *     lo <= p < claim   wait    announced: the main thread spins (CPU pause,
 *                               then 50 us sleeps) until the thread, at its
 *                               next bucket boundary, either
 *                                 read p (lo > p): behind, hi is restored, or
 *                                 gave p up (claim <= p): ahead, hi stays.
 *     claim <= p < hi   ahead   not announced, no wait: hi stays at p and the
 *                               thread's next announcement stays below it.
 *     p >= hi           ahead   in place after the emit: hi is not touched.
 *
 * Each side stores and then loads (seq_cst), so at least one sees the other:
 * the thread never reads a bucket the main thread took for ahead. The thread
 * lowers claim to its next bucket before it blocks (a full queue, the stall
 * at hi), so a wait is at most the rest of the bucket being read (its NOFORK
 * values, each at most hybrid-snapshot-nofork-max-bytes, and a header copy
 * per FORK key), whatever W and L are. That bounds the work, not the time:
 * the thread can be descheduled inside a bucket. Measured, saving 1M keys of
 * 64 bytes at the maximum write rate: about 30 of the 550,000 writes during
 * a save wait (spin), about 2 us each.
 *
 * W decides how many writes need the thread at all, and L how many of those
 * wait. W = 512 by default (HYBSNAP_WINDOW_BUCKETS_DEFAULT), L = 16
 * (HYBSNAP_SCAN_LOOKAHEAD). The claim never passes hi (it is lowered to
 * hi), and a window that opens never cuts the claim (hi is at least claim).
 * (main thread: hybsnapWindowYield. Scan thread: hybsnapScanReach)
 *
 * 6. DICT LIFECYCLE (hybsnapDictState)
 * ------------------------------------
 * A dict the save holds (frozen) goes PENDING -> SCANNING -> SCANNED -> DONE:
 * the thread publishes SCANNING and SCANNED, the main thread PENDING and DONE.
 * Its per-save state comes on demand: the store's guard hook attaches a dict
 * at its first structural write, or at any access while the thread is on it.
 * From then on its accesses open a write section and its writes take the
 * prepare hook.
 * A dict's rehashing and auto-resize are paused before hi may pass it (a
 * position names a bucket by table and index). Once lo is past its last
 * bucket the thread publishes SCANNED, and the main thread then resumes
 * them and marks it DONE.
 * While paused a delete leaves a hole and no key moves between buckets, so a
 * write changes only the bucket of its key. A dict beyond hi grows and
 * shrinks freely: what was emitted ahead is in the keys' epochs.
 * The save holds a reference on every frozen dict, so the store neither frees
 * nor moves one: FLUSHDB gives the db new empty structures and leaves the
 * fork-instant ones with the save, and a background slot trim waits until
 * the save has completed its dicts.
 *
 * 7. SERIALIZATION PIPELINE AND BACKPRESSURE
 * ------------------------------------------
 * Who serializes a fork-instant key:
 *   scan thread  a NOFORK key of a bucket it reads.
 *   main thread  a NOFORK key it emits ahead (section 5).
 *   child        a FORK key, from its own memory: the parent sends it a
 *                header copy only.
 *
 * The path to the child:
 *
 *   main thread --> mailbox --+
 *                             v
 *   scan thread ----------> rq, hq --> two pipes --> child --> output
 *
 *   pipe    queue  message  payload                       the child
 *   record  rq     BUFFER   ~64 KB of serialized NOFORK   writes it as is
 *                           records of one db (of one
 *                           slot in a slot snapshot)
 *   header  hq     KVOBJ    a header copy of one FORK key serializes the value
 *                                                         from its own memory
 *                  END      message counts of both pipes  finishes once it
 *                                                         has read that many
 *
 * The mailbox is the only lock between the two threads: the main thread
 * appends under it, and the scan thread takes it every W buckets (sooner once
 * it holds 1 MB), at the end of each dict and about once a millisecond while
 * it waits at hi. The child drains the record pipe while the parent reports
 * (in the shared page) 1 MB or more queued for it, and otherwise takes one
 * header.
 *
 * Backpressure. A child slower than the producers fills the path from its
 * end:
 *   pipes    1 MB each (best effort). The thread writes them without
 *            blocking; what does not fit stays in rq and hq, so a child busy
 *            with one large value does not stall the scan.
 *   rq + hq  Bound: hybrid-snapshot-max-queued-bytes (100 MB). Past it the
 *            thread waits for the child at its next bucket boundary (never
 *            aborts), so the queues may pass the bound by one bucket's
 *            output. The mailbox goes through the same queues: past the
 *            bound it is taken only as fast as the child drains.
 *   mailbox  The main thread never waits for the child, so the mailbox grows
 *            by what it emits beyond that. Limit:
 *            hybrid-snapshot-max-retained-bytes (256 MB), checked at the
 *            end of every event loop iteration. Past it the save is aborted;
 *            a save to a file then runs once more as the classic child, a
 *            transfer to sockets fails.
 * So a slow child costs memory up to the two limits, then the save, and
 * never a wait on the main thread.
 *
 * A save also holds:
 *   tables   a pointer per dict slot of each frozen store, and the layout
 *            state of each paused dict.
 *   epochs   4 bytes per kvobj, permanent.
 * The queues and tables are excluded from the eviction calculation, like the
 * replication buffers: a save causes no evictions by itself. The child pays
 * page tables and copy-on-write for the forkable memory only.
 *
 * 8. INVARIANTS
 * -------------
 *   1. The thread reads a fork-instant key only while it is unchanged: a
 *      write to a bucket pending save first emits the key or, rarely, waits
 *      until the thread has read the bucket.
 *   2. The thread reads only buckets it announced in claim and found below
 *      hi. The main thread writes only outside [lo, hi), inside a write
 *      section. hi never passes a bucket a command found ahead: it is lifted
 *      only when the section closes, where no command is running.
 *   3. Every fork-instant key reaches the output exactly once: from the
 *      thread, from the main thread's emit-ahead, or from the child.
 *   4. A record is the key's state at the fork instant, under its
 *      fork-instant db id, with its fork-instant TTL and field TTLs.
 *   5. What a save holds in the parent is bounded (section 7) and released
 *      when it ends. A failed or aborted save leaves the previous dump as is.
 *   6. The child never reads hybrid arena memory: it is not mapped there,
 *      so a pointer into it would fault. Module APIs that reach for the
 *      keyspace (RM_OpenKey, RM_Call, ...) fail in the child instead.
 *   7. No state a save attached to a dict outlives the save. The keys'
 *      epochs do, by design.
 *   8. The main thread never waits for the child, and rarely waits for the thread
 *      only for a bucket the thread announced (section 5). The thread waits
 *      for the main thread only at hi inside a write section and once at the
 *      end, and for the child only at the queue bound.
 *
 * 9. ENTRY POINTS
 * ---------------
 * Start. Each fork-based save asks hybsnapSaveEligible() and, on yes, calls
 * its hybrid counterpart:
 *
 *   rdbSaveBackground()                --> hybsnapStartSaveBackground()
 *   rdbSaveToSlavesSockets()           --> hybsnapStartSaveToSlavesSockets()
 *   rewriteAppendOnlyFileBackground()  --> hybsnapStartRewriteAofBackground()
 *
 * On no it runs the classic child, and redisFork() makes the arena forkable
 * for that child (hybsnapArenaBeforeFork).
 *
 * Run and end, from the classic child machinery:
 *
 *   serverCron()                           --> hybsnapSaveCron()
 *   beforeSleep()                          --> hybsnapSaveRetainedCheck()
 *   checkChildrenDone()                    --> hybsnapOnChildEnd()
 *   killRDBChild(), killAppendOnlyChild()  --> hybsnapSaveAbort()
 *
 * The comment of hybsnapSaveEligible() (hybrid_snapshot.c) lists every entry
 * point, and what else may touch the keyspace or the child during a save.
 *
 * 10. GLOSSARY
 * ------------
 *   fork instant   the moment of redisFork(): the snapshot's point in time.
 *   store          a kvstore the save scans, known by the db id it had at
 *                  the fork instant (SWAPDB and FLUSHDB change its owner).
 *   dict           one kvstore dict: one per db, or one per cluster slot.
 *   bucket         one slot group of a dict table (seven keys) with its
 *                  chain of child buckets: what the thread reads at a time.
 *   pending save   a bucket, and its keys, whose fork-instant content the
 *                  save has not taken yet.
 *   write section  on the main thread, from its first access to a frozen
 *                  dict (reads included) until beforeSleep(): the commands
 *                  of one event loop iteration.
 *   funnel         the store's prepare hook: every write to a frozen dict
 *                  passes it before it touches the dict.
 *   emit-ahead     the main thread serializes a key the thread has not
 *                  reached and stamps it with the save's epoch.
 *   pullback       a write inside the window that lowers hi without a wait.
 *
 * 11. WHERE TO READ
 * -----------------
 *   hybrid_snapshot.c  
 *   kvstore.h          the snapshot hooks (guard, enter, prepare).
 *   dict.c             the paused dict and the bucket walk.
 *   zmalloc.c          the arena.
 *   module.c           the module contract
 *                      (REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT).
 *
 * TODO (measure first): client reply buffers and replication backlog blocks in the arena too.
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

/* serverCron: start the classic save that replaces one aborted at the retained limit. */
void hybsnapSaveCron(void);
/* beforeSleep: abort the save once the mailbox is past the retained limit. */
void hybsnapSaveRetainedCheck(void);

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
