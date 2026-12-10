/*
 * hybrid_snapshot.c - Hybrid snapshot: the implementation.
 *
 * The design (value classes, one save end to end, save epochs, the window,
 * the pipeline and backpressure, invariants, glossary) is the comment at the
 * top of hybrid_snapshot.h. This file keeps the implementation details next
 * to the code they describe; each section below opens with its own.
 *
 * Sections, in order:
 *   - fork visibility of the arena;
 *   - classification and placement;
 *   - the scan: scan positions, the window and write sections,
 *     per-dict save state, save epochs, the thread;
 *   - the save: INFO/DEBUG, bucket position and emit-ahead, stores versus
 *     dbs, the outbound queue to the child;
 *   - the child writer, then the parent orchestration;
 *   - unit tests (redis-server test hybrid_snapshot).
 *
 * Copyright (c) 2026-Present, Redis Ltd.
 * All rights reserved.
 *
 * Licensed under your choice of (a) the Redis Source Available License 2.0
 * (RSALv2); or (b) the Server Side Public License v1 (SSPLv1); or (c) the
 * GNU Affero General Public License v3 (AGPLv3).
 */

#include "server.h"
#include "hybrid_snapshot.h"
#include "cluster.h"
#include "cluster_asm.h"
#include "fmtargs.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "atomicvar.h"
#include "ae.h"
#include "eventnotifier.h"
#include <pthread.h>
#include <poll.h>
#include <signal.h>

/* ---- Constants -------------------------------------------------------- */

/* Dict states, monotonic; the save holds the dict until DONE. The
 * order is relied on (st >= HYBSNAP_DICT_SCANNED: the thread is finished with
 * it); stored in the dict's kvstoreDictMetaBase.snapshot_state. */
typedef enum hybsnapDictState {
    HYBSNAP_DICT_PENDING  = 0,   /* Not reached by the scan thread yet. */
    HYBSNAP_DICT_SCANNING = 1,   /* Being read by the scan thread. */
    HYBSNAP_DICT_SCANNED  = 2,   /* Fully dispatched; waiting for the main thread to complete it. */
    HYBSNAP_DICT_DONE     = 3,   /* Completed by the main thread: dict unfrozen. */
} hybsnapDictState;

/* The window size W (buckets per write section): about 2,300 keys. A larger
 * window only adds writes that wait. */
#define HYBSNAP_WINDOW_BUCKETS_DEFAULT 512
#define HYBSNAP_WINDOW_BUCKETS_MAX 65536
#define HYBSNAP_SCAN_LOOKAHEAD 16   /* buckets past the one it reads the scan may read to prefetch (dict.c reads this far ahead) */
/* A (store, dict) pair packed in one completion ring entry. */
#define HYBSNAP_SCAN_ENC(store_idx, didx) (((uint64_t)(uint32_t)(store_idx) << 32) | (uint32_t)(didx))
#define HYBSNAP_SCAN_DEC_STORE(v) ((int)((v) >> 32))
#define HYBSNAP_SCAN_DEC_DIDX(v) ((int)((v) & 0xffffffffu))

/* Messages to the child and the staging buffers. */
#define HYBSNAP_MSG_BUFFER 1     /* pre-encoded records of one db (of one slot in a slot snapshot) */
#define HYBSNAP_MSG_KVOBJ  2     /* whole kvobj allocation copy of a HYBSNAP_FORK key */
#define HYBSNAP_MSG_END    3     /* header channel: robj_off = KVOBJ messages sent, src_addr = record-channel messages sent */
#define HYBSNAP_MSG_ABORT  4
#define HYBSNAP_RECORD_BACKLOG (1024 * 1024)   /* child: take a header (one FORK value) only below this much record backlog in the parent */
#define HYBSNAP_RECORD_WAIT_MS 20              /* child: how long to wait for that backlog to reach the pipe before taking a header */
#define HYBSNAP_STAGE_BYTES (64 * 1024)   /* staging buffer flush threshold */
#define HYBSNAP_MAILBOX_TAKE_BYTES (1024 * 1024)   /* scan thread: forward the mailbox before the next bucket once it holds this much */

/* Where the scan thread is relative to a bucket. */
typedef enum hybsnapBucketZone {
    HYBSNAP_ZONE_BEHIND = 0,   /* the thread already read this bucket */
    HYBSNAP_ZONE_INSIDE = 1,   /* the thread is reading it now */
    HYBSNAP_ZONE_AHEAD  = 2,   /* the thread has not reached it */
} hybsnapBucketZone;

/* Outbound queue drain modes and buffer pool. */
typedef enum hybsnapDrainMode {
    HYBSNAP_DRAIN_TRY   = 0,   /* write what the pipe takes, never wait */
    HYBSNAP_DRAIN_BOUND = 1,   /* wait until oq_bytes <= target; give up on abort */
    HYBSNAP_DRAIN_ALL   = 2,   /* wait until the queue is empty, abort or not */
} hybsnapDrainMode;
#define HYBSNAP_OUT_POOL_MAX 16   /* staging buffers kept for reuse */
#define HYBSNAP_STAGE_SLACK (8 * 1024)   /* headroom a record may take before the flush */

/* ---- Types ------------------------------------------------------------ */

typedef struct hybsnapSave hybsnapSave;
/* Unit tests (hybsnapSave.test_dispatch): scan thread, once per fork-instant key of a dict. */
typedef void (hybsnapScanDispatchFn)(void *privdata, int store_idx, int didx, kvobj *kv);
/* Main thread, when a dict is complete, before it is unfrozen ('aborted': not fully scanned). */
typedef void (hybsnapScanDictDoneFn)(void *privdata, int store_idx, int didx, int aborted);

/* Keyspace placement statistics (DEBUG HYBRID-SNAPSHOT PLACEMENT, DRIFT). */
typedef struct hybsnapPlacementStats {
    int64_t keys;
    int64_t headers_in_arena;        /* every kvobj header should be here */
    int64_t headers_outside;
    int64_t class_nofork;            /* hybsnapKeyClass() == HYBSNAP_NOFORK */
    int64_t class_fork;
    int64_t drift_nofork_outside;    /* policy says NOFORK, value outside the arena */
    int64_t drift_fork_inside;       /* policy says FORK (single-alloc, above the cap), value inside */
    int64_t violations;              /* header outside, or multi-allocation value inside */
    int64_t dict_tables_in_arena;    /* dict structs + bucket arrays of db->keys / db->expires */
    int64_t dict_tables_outside;
} hybsnapPlacementStats;

/* The privdata of every kvstore hook on store s (guard, enter and prepare
 * alike, one convention): the save and the store index, plus what
 * the hooks' user handed to hybsnapScanSetHooks for that store. The redisDb
 * owning a store is resolved at call time (SWAPDB moves a store to another db
 * id; a FLUSHDB leaves it with no owner), the db id in the dump is always s. */
struct hybsnapGuardPriv { struct hybsnapSave *sv; int s; void *user; };

/* What the scan keeps per store (one per db: db->keys). */
typedef struct hybsnapScanStore {
    kvstore *kvs;
    dict **dicts;                 /* the fork-instant dicts by slot, one reference each; NULL once completed (allocated at freeze) */
    long nrefs;                   /* dicts not completed yet; the guard comes off at zero. Main thread. */
    int num_dicts;                /* kvstoreNumDicts() */
    int ord_base;                 /* the ordinal of its dict 0 in the scan positions */
    int frozen;                   /* 1 while our guard is installed (hybsnapScanFreeze() until its last dict completes) */
    struct hybsnapGuardPriv guard;   /* the privdata of every hook on the store */
} hybsnapScanStore;

/* What the save keeps per dict behind kvstoreDictMetaBase.snapshot_priv, allocated the
 * first time the save touches the dict (a write before the scan thread
 * reached it, a pause before hi may pass its layout, or any access while the
 * thread is on it) and freed when the dict's scan
 * completes. */
typedef struct hybsnapDictLayout {
    int paused;                 /* rehash and auto-resize paused: hi may pass the layout (positions are stable) */
    int rehashing;              /* the layout at the pause had a table 1; one made later holds no key the thread reads */
    uint64_t layout_pos;        /* the dict's layout position: lo past it, the thread has read the layout */
} hybsnapDictLayout;


/* The scan thread's chain-walk callback arguments. */
struct hybsnapScanEntryArgs { hybsnapSave *sv; int s; int didx; };




typedef struct hybsnapMsgHdr {
    uint32_t type;
    int32_t dbid;
    int32_t slot;
    uint32_t len;        /* payload bytes */
    uint32_t robj_off;   /* KVOBJ: offset of the robj inside the copied allocation.
                          * END: the number of KVOBJ messages sent. BUFFER: 0 */
    uint64_t src_addr;   /* KVOBJ: parent address of the copied allocation, to relocate
                          * pointers into it (an EMBSTR value points inside its kvobj) */
} hybsnapMsgHdr;

/* records the key and expire counts at the fork instant. RDB stream must announce 
 * those counts before the keys they describe, and by then the live keyspace has changed. */
typedef struct hybsnapDbSizes {
    uint64_t keys, expires;
    uint64_t *slot_keys, *slot_expires;   /* cluster mode */
    int nslots;
    int announced;   /* child, RDB form: the size hints of this db are written */
} hybsnapDbSizes;

/* A db flushed during the save: its fork-instant structures, kept alive for
 * the scan and freed (on BIO, as FLUSHDB ASYNC does) when the store completes. */
typedef struct hybsnapFlushedDb {
    int set;
    kvstore *keys, *expires, *blessed;
    void *subexpires;
    dict *stream_idmp_keys;
} hybsnapFlushedDb;

/* One page shared with the child (MAP_SHARED, mapped before the fork). */
typedef struct hybsnapShared {
    redisAtomic size_t rec_queued;   /* record-channel bytes queued in the parent, for the child's choice of channel */
} hybsnapShared;

struct hybsnapSave {
    /* The scan: the fork-instant dicts, the scan thread and its progress. */
    hybsnapScanStore *store;           /* dbnum entries, one per db. */
    int ended;                      /* Main thread: every store completed; the save holds no dict any more. */
    uint32_t epoch;                 /* this save's epoch (set at freeze): a key whose epoch is at least this was serialized
                                       by the main thread or born after the fork instant, and the thread skips it */
    int skip_stamped;               /* the keys are kvobjs and the thread skips those stamped with this save's epoch (the server
                                       keyspace; the unit tests' plain string keys have no epoch) */
    const slotRangeArray *slot_ranges;   /* cluster mode, optional: freeze and scan only these slots (a slot snapshot);
                                            borrowed, read by the freeze only, cleared after it */


    /* SPSC completion ring, capacity == dicts_total (allocated at freeze). */
    uint64_t *ring;
    redisAtomic long ring_wr;       /* Written by the thread. */
    long ring_rd;                   /* Main thread only. */
    eventNotifier *en;
    eventNotifier *wake;            /* Main -> thread: an abort ends its wait for the child's pipes at once. */
    int woke;                       /* Thread: 'wake' ended that wait. The main thread reads it after the join. */

    pthread_t tid;
    int started;
    int joined;
    redisAtomic int stop;           /* Main -> thread: stop scanning. */
    redisAtomic int finished;       /* Thread -> main. */

    long dicts_total;               /* fork-instant dicts (non-empty at freeze) in the scanned stores */
    redisAtomic long dicts_scanned; /* dicts the thread passed */
    long dicts_done;                /* dicts the thread took, completed. Main thread only. */
    redisAtomic int64_t keys_dispatched;

    /* The store hooks (optional: the unit tests' plain scans run without). */
    kvstoreSnapshotHooks hooks;     /* installed on every store: the scan's guard plus the user's enter and prepare */
    int has_hooks;
    void **hooks_priv;              /* Per store. */
    int frozen_all;                 /* hybsnapScanFreeze() done. */
    unsigned long window_buckets;   /* copied from hybsnap_window_buckets at create: the window size W */
    uint64_t pos_end;               /* the position past every dict: the thread's lo and claim at the end */
    redisAtomic int64_t stalls;   /* thread: times it waited for hi */
    redisAtomic int64_t stall_us; /* thread: time spent waiting */
    redisAtomic int64_t keys_stamped;      /* keys the thread skipped (epoch: already emitted, or newer than the fork instant) */
    /* A write inside the window pulls hi back or waits for the thread, so the
     * thread never blocks while unread buckets are announced in claim. */
    int scan_claimed;               /* scan thread: unread buckets are announced */
    uint64_t scan_hi_seen;          /* scan thread: the hi it loaded last (hybsnapScanReach) */
    int pause_due;                  /* scan thread: a wait was put off to the next bucket boundary */
    int64_t delay_owed;             /* scan thread: keys whose rdb-key-save-delay is due there */
    redisAtomic int64_t pauses;     /* scan thread: bucket boundaries it stopped at */
    redisAtomic size_t oq_over_max; /* scan thread: most the queue was past its bound at one */
    /* Unit tests only: they drive the scan alone, over plain keys. With
     * test_dispatch set the save's own dispatch and end-of-window, end-of-store
     * and end-of-thread steps are skipped. */
    hybsnapScanDispatchFn *test_dispatch;
    hybsnapScanDictDoneFn *test_dict_done;
    void *test_priv;
    /* The save. */
    void *tables;              /* one block: stores, flushed and sizes below, each dbnum entries */
    kvstore **stores;          /* per store (db id at the fork instant): the kvstore being scanned */
    hybsnapFlushedDb *flushed;    /* per store */
    int dbnum;
    /* Two channels to the child. The record channel carries the BUFFER
     * messages (serialized records), the header channel KVOBJ (a header copy
     * of one FORK key), END and ABORT, so the child can drain the record
     * backlog first and take a header only when that backlog is low: a
     * bounded queue then never parks the scan thread while the child is
     * inside one FORK value. */
    int rec_rd, rec_wr;               /* record channel */
    int hdr_rd, hdr_wr;               /* header channel */
    hybsnapShared *shared;
    hybsnapDbSizes *sizes;
    int req, rdbflags;
    hybsnapSaveKind kind;
    int aof_cmd_form;          /* CHILD_TYPE_AOF without the RDB preamble: records are AOF commands, not RDB pairs */
    int slots_form;            /* atomic slot migration's slot snapshot (SLAVE_REQ_SLOTS_SNAPSHOT): records are
                                  RESTORE commands from DUMP payloads (cluster_asm.c), the stream is RESP, no RDB framing */
    char *filename;
    rdbSaveInfo rsi;
    int has_rsi;
    int ae_registered;
    int aborted;               /* hybsnapSaveAbort() ran; waiting for the child to exit */
    int retained_limit_hit;         /* the main thread's queue passed hybrid-snapshot-max-retained-bytes */
    redisAtomic int scan_failed;   /* the scan thread stopped the save for a failure of its own */
    int failed;                /* a defined failure of ours (retained limit): report status err */
    size_t retained_peak;      /* most bytes the main thread held queued, as seen at the end of an event loop iteration */
    redisAtomic int key_save_delay;   /* rdb-key-save-delay, copied for the scan thread */
    uint64_t rio_cfg;                        /* RIO_FLAG_RDB_*: the serializer's settings, fixed at start, of every rio the parent writes records to */
    int64_t inplace_writes;  /* writes served in place on scanned keys (main thread) */
    /* Scan-thread staging buffer. */
    sds stage;
    int stage_dbid, stage_slot;
    redisAtomic int64_t keys_nofork, keys_fork, bytes_sent;
    /* Cluster mode: the slots an atomic slot migration was trimming at the
     * fork instant, one bit each (NULL when none), until the freeze. Their keys
     * are leaving the node: the classic child skips them, reading the
     * fork-instant copy of the trim jobs, and the freeze leaves their dicts
     * out: the save never holds one, so their trim, under way at
     * the fork instant, runs past the save as if there were none. A trim that
     * starts during the save is not in the set, as in the classic save.
     * keys_skipped: their keys at the fork instant, for the end-of-save line. */
    uint8_t *trim_slots;
    int64_t keys_skipped;             /* summed by the freeze */
    /* Main-thread emission (emit-ahead): what the main thread emitted before
     * writing a bucket the thread had not reached waits in the mailbox, the
     * one hand-off between the two threads. mailbox_lock guards mailbox
     * (ready messages of both kinds) and mstage (the partial BUFFER of one
     * db); the scan thread takes both at every window boundary and
     * forwards each message to rq or hq. */
    pthread_mutex_t mailbox_lock;
    list *mailbox;                      /* complete messages: sds, header followed by payload, as on the pipe */
    list *mailbox_ready;                /* scan thread: the batch swapped out of mailbox, being forwarded */
    sds mstage;                         /* a message in the making: header space reserved, records appended */
    int mstage_dbid, mstage_slot;
    sds mscratch;                       /* main thread only: one record at a time */
    redisAtomic size_t mailbox_bytes;   /* allocation bytes of the messages in mailbox, not yet forwarded */
    redisAtomic size_t mstage_bytes;    /* room of mstage, set under mailbox_lock (hybsnapSaveOverheadBytes, the retained limit) */
    redisAtomic int64_t main_keys;    /* keys the main thread emitted ahead (read by the scan thread: their save delay is due on it) */
    int64_t delayed_main_keys;        /* scan thread only: main-emitted keys it has slept the key-save delay for */
    /* Outbound queues, one per channel: every message the scan thread
     * produces or forwards waits here for its pipe, which is written
     * non-blockingly, so a child busy inside one huge FORK value does not
     * stall the scan. Owned by the scan thread; the oq_ fields cover both
     * queues, and oq_bytes and queued_peak are read by INFO. */
    list *rq;                           /* record channel (BUFFER): sds, header followed by payload */
    list *hq;                           /* header channel (KVOBJ, END, ABORT) */
    list *oq_pool;                      /* drained message buffers kept for reuse (scan thread) */
    size_t pool_alloc;                  /* their bytes (scan thread) */
    redisAtomic size_t idle_bytes;      /* the staging buffer plus the pool: buffers the save holds outside its queues */
    size_t stage_alloc;                 /* the staging buffer's bytes (scan thread) */
    size_t rq_head_off, hq_head_off;    /* bytes of each head message already written */
    size_t oq_limit;                    /* hybrid-snapshot-max-queued-bytes at save start, 0 = none */
    redisAtomic size_t oq_bytes;        /* allocation bytes of the messages queued for both pipes */
    size_t rq_bytes;                    /* of which the record channel's (scan thread; published to the child) */
    uint32_t kv_seq;                    /* KVOBJ messages sent so far (scan thread) */
    uint64_t rec_seq;                   /* record-channel messages sent so far (scan thread) */
    redisAtomic size_t queued_peak;     /* max of oq_bytes + mailbox_bytes seen by the scan thread */
    /* Output target. A BGSAVE or disk-based sync writes a temp
     * file renamed at the end. A diskless sync writes the replicas' sockets:
     * the child owns them, either directly (rdb-channel connections, blocking)
     * or through the classic rdb pipe that the parent fans out non-blockingly. */
    int rdb_channel;
    connection **conns;        /* rdb-channel: the replica connections the child writes */
    int numconns;
    int rdb_pipe_write;        /* pipe shape: child's end of server.rdb_pipe_read */
    int safe_to_exit_pipe;     /* pipe shape: the child waits on it before exiting */
};
static hybsnapSave *hybsnap_save = NULL;   /* the running hybrid save, main thread */


#define hybsnapIsAof(sv) ((sv)->kind == HYBSNAP_SAVE_AOF)
#define hybsnapToSockets(sv) ((sv)->kind == HYBSNAP_SAVE_SOCKETS)

/* ---- Function declarations (used only in this file) ------------------- */

/* ---- hybrid arena ------------------------------------------------ */

/* Address range reserved for the arena, and the part handed to jemalloc so far (0 if unavailable). */
static size_t hybsnapArenaVaReserved(void);
static size_t hybsnapArenaVaUsed(void);
static int hybsnapArenaSetForkable(int forkable);

/* ---- Classification and placement ------------------------------------- */

/* Single-allocation encoding that MAY be HYBSNAP_NOFORK (strings, listpacks, intsets). */
static int hybsnapEncodingIsNoforkClass(int type, int encoding);
/* Placement policy: the class a value of this encoding and size should have. */
static hybsnapValueClass hybsnapClassify(int type, int encoding, size_t bytes);
/* Actual class of a stored value, decided by where its memory is. */
static hybsnapValueClass hybsnapKeyClass(const robj *o);
static void hybsnapPlacementScan(redisDb *db, hybsnapPlacementStats *st);
static void hybsnapPlacementDriftReply(struct client *c, redisDb *db, int limit);

/* ---- Scan ------------------------------------------------------------- */

/* Set up the save's scan over its dbnum kvstores; nothing is frozen or started yet. */
static void hybsnapScanInit(hybsnapSave *sv, kvstore **stores);
/* The save's steps on the scan's events: a fork-instant key (scan thread), every W buckets and
 * before the end (scan thread), the thread's end, and a store's last dict completed (main thread). */
static void hybsnapSaveDispatch(hybsnapSave *sv, int s, int didx, kvobj *kv);
static void hybsnapSaveWindowDone(hybsnapSave *sv);
static void hybsnapSaveThreadDone(hybsnapSave *sv, int aborted);
static void hybsnapSaveStoreDone(hybsnapSave *sv, int s);
/* Scan thread: the waits put off while buckets were announced, taken between two buckets. */
static void hybsnapScanPause(hybsnapSave *sv, uint64_t lo);
/* Before start: the store hooks of the save (enter, prepare). */
static void hybsnapScanSetHooks(hybsnapSave *sv, const kvstoreSnapshotHooks *hooks, void **store_privdata);
/* Before start, cluster mode: freeze and scan only these slot ranges (borrowed, read by the freeze only). */
static void hybsnapScanSetSlotRanges(hybsnapSave *sv, const slotRangeArray *ranges);
/* Main thread: freeze every store (the fork instant), then, after the fork, spawn the thread; C_OK / C_ERR. */
static void hybsnapScanFreeze(hybsnapSave *sv);
static int hybsnapScanStartThread(hybsnapSave *sv);
/* Main thread: complete the dicts the thread finished since the last call; returns how many. */
static int hybsnapScanHandleCompletions(hybsnapSave *sv);
/* Readable when a dict completes or the thread exits (-1 if none); register the handler on it with the save as client data. */
static int hybsnapScanReadEventFd(hybsnapSave *sv);
static void hybsnapScanAeHandler(struct aeEventLoop *el, int fd, void *privdata, int mask);
/* 1 once the thread has exited (all dicts scanned, or aborted). */
static int hybsnapScanIsFinished(hybsnapSave *sv);
/* Main thread: stop and join the thread, complete every dict. */
static void hybsnapScanAbort(hybsnapSave *sv);
/* Main thread: join if needed and free the scan's tables; every dict must be DONE. */
static void hybsnapScanRelease(hybsnapSave *sv);
/* The scan was aborted; complete every dict of every store (main thread). */
static inline int hybsnapScanAborted(hybsnapSave *sv);
static void hybsnapScanFinishAll(hybsnapSave *sv);
/* Progress counters for INFO and tests. */
static void hybsnapScanProgress(hybsnapSave *sv, long *dicts_total, long *dicts_scanned,
                      long *dicts_done, int64_t *keys_dispatched);

/* ---- Window and write sections --------------------------------- */

/* Every guard or funnel hook (main thread, or a module thread holding the GIL): the first opens the section and caps the thread, later ones find it open (hi does not move inside a section). */
static void hybsnapSectionOpen(void);
/* The window size W, buckets per write section (DEBUG hybrid-snapshot WINDOW-BUCKETS; tests). */
static void hybsnapSetWindowBuckets(unsigned long n);
static unsigned long hybsnapGetWindowBuckets(void);

/* ---- Save epochs ------------------------------------------------------- */

/* Begin and end a scan's epoch (freeze, release); give a frozen key the save's epoch before an in-place write. */
static void hybsnapEpochBegin(hybsnapSave *sv);

/* ---- Stores and dbs --------------------------------------------------- */

/* The db that owns a store. */
/* A replacement kvobj (a copy with an epoch) takes over db->expires, db->subexpires and the slot accounting. */

/* ---- Messages to the child -------------------------------------------- */

static int hybsnapSendMsg(hybsnapSave *sv, uint32_t type, int dbid, int slot,
                       const void *payload, uint32_t len, uint32_t robj_off, uint64_t src_addr);
static void hybsnapStageFlush(hybsnapSave *sv);
static int hybsnapOutEnqueue(hybsnapSave *sv, sds m, uint32_t type);
static void hybsnapOutRecycle(hybsnapSave *sv, sds m);

/* ---- Observability ---------------------------------------------------- */

static size_t hybsnapScanTableBytes(hybsnapSave *sv);
/* The running save: dicts and keys. */
static void hybsnapSaveProgress(long *dicts_total, long *dicts_done, int64_t *keys_nofork,
                      int64_t *keys_fork, int64_t *bytes_sent);
/* The most the main thread held queued for the child over the last save, as seen at the end of an event loop iteration (the retained limit's measure). */
static size_t hybsnapSaveLastRetainedPeak(void);
/* Bytes queued for the child (main-thread queue plus the thread's outbound queue); the peak over the last save. */
static size_t hybsnapSaveQueuedBytes(void);
static size_t hybsnapSaveLastQueuedPeak(void);
/* Main-thread work: keys emitted ahead of the window; keys the thread
 * skipped for their epoch; in-place writes behind it (this save, last save). */
static int64_t hybsnapSaveMainKeys(void);
static int64_t hybsnapSaveKeysStamped(void);
static int64_t hybsnapSaveInplaceWrites(void);
static int64_t hybsnapSaveLastInplaceWrites(void);

/* ----------------------------------------------------------------------- */

/* The arena itself (reserved DONTFORK address range, extent hooks, per-thread
 * tcache flags, range-aware zfree/zrealloc) lives in zmalloc.c so that sds,
 * listpack, intset and dict code keep arena memory in the arena without
 * knowing about classes. These are the snapshot-facing entry points. */
/* 1 when hybrid-snapshot may be on: the arena exists, or the tests asked for
 * the feature without it (hybrid-snapshot-allow-no-arena). */
static int hybsnapArenaAllowsFeature(void) {
    return hybsnapArenaExists() || server.hybrid_snapshot_allow_no_arena;
}

/* -1 while the config file is read. From hybsnapArenaInit() on: 1 while the
 * feature is on as started, 0 once it started off or was switched off. */
static int hybsnap_on = -1;

/* Startup, no arena: the feature has nothing to gain without it, so it is
 * turned off unless the tests asked for it. */
static void hybsnapArenaMissing(void) {
    if (server.hybrid_snapshot && !hybsnapArenaAllowsFeature()) {
        serverLog(LL_WARNING, "hybrid-snapshot yes is ignored: there is no hybrid arena, saves use the classic fork child.");
        server.hybrid_snapshot = 0;
    }
    hybsnap_on = server.hybrid_snapshot;
}

void hybsnapArenaInit(void) {
#ifdef HAVE_HYBRID_ARENA
    if (!zmalloc_hybrid_arena_init()) {
        serverLog(LL_WARNING, "Hybrid arena disabled: could not reserve a DONTFORK address "
                              "range or create the jemalloc arena.");
        hybsnapArenaMissing();
        return;
    }
    hybsnap_on = server.hybrid_snapshot;
    zmalloc_hybrid_arena_set_active(server.hybrid_snapshot);       /* new headers, tables and values go there only when on */
    if (!server.hybrid_snapshot) hybsnapArenaSetForkable(1);   /* nothing is placed in it; classic forks map it */
    serverLog(LL_NOTICE, "Hybrid arena created (jemalloc arena %u, %zu GB of address space reserved, "
                         "%s).", zmalloc_hybrid_arena_index(), hybsnapArenaVaReserved() >> 30,
                         server.hybrid_snapshot ? "MADV_DONTFORK: hybrid snapshot on" : "forkable: hybrid-snapshot no");
#else
    serverLog(LL_NOTICE, "Hybrid arena unavailable on this platform/allocator (needs 64-bit Linux "
                         "with jemalloc).");
    hybsnapArenaMissing();
#endif
}

/* ---- Fork visibility of the arena ----------------------------------------- */

static int hybsnap_arena_fallback = 0;        /* flipped forkable for a non-hybrid child, flip back on reap */
static int hybsnap_child_no_keyspace = 0;     /* Is this process is a child forked without hybrid arena */
int hybsnapIsChildNoKeyspace(void) { return hybsnap_child_no_keyspace; }

/* Main thread: a hybrid save was requested but a loaded module has not
 * declared REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT; the classic child runs
 * instead. Logged when the blocking module changes, not on every save. */
static void hybsnapFallbackLog(void) {
    static sds last = NULL;
    const char *who = moduleHybridSnapshotBlockedBy();
    if (last && !strcmp(last, who)) return;
    sdsfree(last);
    last = sdsnew(who);
    serverLog(LL_WARNING, "Hybrid snapshot: falling back to the fork child, module '%s' has not declared "
                          "REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT", who);
}

/* Fork visibility of the arena. It is DONTFORK, so a child forked without the
 * keyspace (redisFork() with REDIS_FORK_NO_KEYSPACE) never maps it. Any other
 * fork (classic save, diskless sync, AOF rewrite, module, Lua debugger) needs
 * the keyspace: redisFork() makes the arena DOFORK (hybsnapArenaBeforeFork) and
 * the reap path restores DONTFORK once no child is left
 * (hybsnapArenaChildExited). One madvise each way; that child pays classic
 * copy-on-write.
 *
 * Returns 1 when the arena exists and is DOFORK, else 0. */
int hybsnapArenaIsForkable(void) {
#ifdef HAVE_HYBRID_ARENA
    return hybsnapArenaExists() && zmalloc_hybrid_arena_is_forkable();
#else
    return 0;
#endif
}

static int hybsnapArenaSetForkable(int forkable) {
#ifdef HAVE_HYBRID_ARENA
    if (!hybsnapArenaExists()) return 0;
    if (!zmalloc_hybrid_arena_set_forkable(forkable)) {
        serverLog(LL_WARNING, "Hybrid arena: madvise(%s) failed: %s",
                  forkable ? "MADV_DOFORK" : "MADV_DONTFORK", strerror(errno));
        return 0;
    }
    return 1;
#else
    UNUSED(forkable);
    return 0;
#endif
}

void hybsnapArenaBeforeFork(int purpose, int flags) {
    if ((flags & REDIS_FORK_NO_KEYSPACE) || hybsnapForkSeesKeyspace()) return;

    /* A classic child (RDB with the feature off, diskless sync, AOF rewrite,
     * module or Lua debugger fork) walks the keyspace: it must map the arena. */
    if (hybsnapArenaSetForkable(1)) {
        hybsnap_arena_fallback = 1;
        serverLog(LL_NOTICE, "Hybrid arena made forkable for a %s child (classic copy-on-write applies)",
                  strChildType(purpose));
    }
}

void hybsnapArenaChildExited(void) {
    if (!hybsnap_arena_fallback) return;
    if (hasActiveChildProcess() || ldbPendingChildren()) return;   /* another classic child still runs */
    hybsnap_arena_fallback = 0;
    if (server.hybrid_snapshot && hybsnapArenaSetForkable(0))
        serverLog(LL_NOTICE, "Hybrid arena back to MADV_DONTFORK");
}

/* redisFork(), child side, first thing in a child forked without the keyspace
 * (REDIS_FORK_NO_KEYSPACE: the hybrid save child, a REDISMODULE_FORK_NO_KEYSPACE
 * module fork). The keyspace module APIs are refused from here on
 * (hybsnapIsChildNoKeyspace), feature on or off.
 *
 * The hybrid arena is not mapped here, so the kernel could hand its
 * addresses to our own heap; zmalloc routes frees and reallocs by address
 * (zmalloc_in_hybrid_arena) and would treat such a block as an arena block.
 * Reserve the range PROT_NONE. A forkable arena (feature off, a debugger
 * child) is mapped: nothing to reserve. */
void hybsnapChildNoKeyspaceInit(void) {
    hybsnap_child_no_keyspace = 1;
#ifdef HAVE_HYBRID_ARENA
    void *lo; size_t len;
    if (hybsnapForkSeesKeyspace() || !zmalloc_hybrid_arena_range(&lo, &len)) return;
    zmalloc_hybrid_arena_set_active(0);   /* nothing is placed in an arena this process does not map */
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#ifdef MAP_FIXED_NOREPLACE
    flags |= MAP_FIXED_NOREPLACE;
#else
    flags |= MAP_FIXED;
#endif
    void *p = mmap(lo, len, PROT_NONE, flags, -1, 0);
    if (p == MAP_FAILED)
        serverLog(LL_WARNING, "Child without keyspace: cannot re-reserve the arena range (%s); allocations may collide with it", strerror(errno));
#endif
}

/* hybrid-snapshot, before the value is set. On is a startup choice: the
 * keyspace is placed and stamped for it from the first key. At runtime the
 * feature can only be turned off; a rollback of that, before it is applied, passes. */
int hybsnapConfigIsValid(int val, const char **err) {
    if (!val || hybsnap_on != 0) return 1;
    *err = hybsnapArenaAllowsFeature() ? "hybrid-snapshot can be turned on only at startup; at runtime it can be turned off" :
                                         "hybrid-snapshot needs the hybrid arena (64-bit Linux with jemalloc)";
    return 0;
}

/* CONFIG SET hybrid-snapshot no, applied: refused mid-save. O(1): the arena is
 * flipped forkable, values allocated from here on live in the default allocator.
 * Still on here: a failed CONFIG SET was rolled back before the switch. */
int hybsnapConfigApply(const char **err) {
    if (server.hybrid_snapshot) return 1;
    if (hasActiveChildProcess() || hybsnapSaveIsInProgress() || ldbPendingChildren()) {
        *err = "hybrid-snapshot cannot change while a save, rewrite, module fork or debugger child is running";
        return 0;
    }
    if (hybsnapArenaExists()) {
        /* Children must map the arena from here on. Values placed so far stay where they are. */
        if (!hybsnapArenaSetForkable(1)) {
            *err = "Hybrid arena: madvise failed, see the server log";
            return 0;
        }
        zmalloc_hybrid_arena_set_active(0);
        hybsnap_arena_fallback = 0;
    }
    hybsnap_on = 0;
    serverLog(LL_NOTICE, "Hybrid snapshot switched off at runtime%s",
              hybsnapArenaExists() ? "" : " (no hybrid arena: test configuration)");
    return 1;
}


static size_t hybsnapArenaVaReserved(void) {
#ifdef HAVE_HYBRID_ARENA
    size_t reserved = 0;
    if (hybsnapArenaExists()) zmalloc_hybrid_arena_va_stats(&reserved, NULL);
    return reserved;
#else
    return 0;
#endif
}

static size_t hybsnapArenaVaUsed(void) {
#ifdef HAVE_HYBRID_ARENA
    size_t used = 0;
    if (hybsnapArenaExists()) zmalloc_hybrid_arena_va_stats(NULL, &used);
    return used;
#else
    return 0;
#endif
}

/* serverCron: the arena was found full (zmalloc.h). Said once: the latch
 * holds until restart. A save running at that moment finishes as it is. */
void hybsnapArenaCron(void) {
    static int logged = 0;
    if (logged || !zmalloc_hybrid_arena_is_full()) return;
    logged = 1;
    serverLog(LL_WARNING, "Hybrid snapshot: the hybrid arena is full (%zu of %zu bytes of its address range used). "
                          "Until restart new memory is forkable and saves use the classic fork child.",
              hybsnapArenaVaUsed(), hybsnapArenaVaReserved());
}


/* ============================================================================
 * Classification and placement
 * ============================================================================ */

/* 1 if a value with this type/encoding is a single allocation that MAY be
 * HYBSNAP_NOFORK (strings; listpack list/set/zset/hash; intset; listpack-ex).
 * Multi-allocation encodings (hashtable, skiplist, quicklist, stream, module,
 * arrays) are always HYBSNAP_FORK. */
static int hybsnapEncodingIsNoforkClass(int type, int encoding) {
    switch (type) {
    case OBJ_STRING:
        return 1; /* int, embstr, raw */
    case OBJ_LIST:
        return encoding == OBJ_ENCODING_LISTPACK;
    case OBJ_SET:
        return encoding == OBJ_ENCODING_INTSET || encoding == OBJ_ENCODING_LISTPACK;
    case OBJ_ZSET:
        return encoding == OBJ_ENCODING_LISTPACK;
    case OBJ_HASH:
        return encoding == OBJ_ENCODING_LISTPACK || encoding == OBJ_ENCODING_LISTPACK_EX;
    default:
        return 0; /* module, stream, array, ... */
    }
}

/* INT and EMBSTR strings carry their value inside the object. */
static inline int hybsnapValueIsInline(int type, int encoding) {
    return type == OBJ_STRING && (encoding == OBJ_ENCODING_INT || encoding == OBJ_ENCODING_EMBSTR);
}

/* Placement policy: HYBSNAP_NOFORK iff the encoding qualifies and the value's
 * bytes (hybsnapValueBytes) are at most hybrid-snapshot-nofork-max-bytes (INT/EMBSTR
 * values have no separate allocation and are always HYBSNAP_NOFORK). */
static hybsnapValueClass hybsnapClassify(int type, int encoding, size_t bytes) {
    if (!hybsnapEncodingIsNoforkClass(type, encoding)) return HYBSNAP_FORK;
    if (hybsnapValueIsInline(type, encoding)) return HYBSNAP_NOFORK;
    return bytes <= server.hybrid_snapshot_nofork_max_bytes ? HYBSNAP_NOFORK : HYBSNAP_FORK;
}

/* The size placement goes by, read from the value's own header: the sds length,
 * the listpack's or the intset's bytes. Not the allocation's size: asking the
 * allocator reads its metadata of the block, which is rarely in the CPU cache. */
static size_t hybsnapValueBytes(const robj *o) {
    switch (o->encoding) {
    case OBJ_ENCODING_RAW: return sdslen(o->ptr);
    case OBJ_ENCODING_LISTPACK: return lpBytes(o->ptr);
    case OBJ_ENCODING_INTSET: return intsetBlobLen(o->ptr);
    case OBJ_ENCODING_LISTPACK_EX: {
        listpackEx *lpt = o->ptr;
        return lpt->lp ? lpBytes(lpt->lp) : 0;
    }
    default: return 0;
    }
}

/* The single value allocation of a single-allocation value (the sds
 * allocation start for raw strings), or NULL when the value is inline. */
static void *hybsnapValueAllocPtr(const robj *o) {
    switch (o->encoding) {
    case OBJ_ENCODING_RAW: return sdsAllocPtr(o->ptr);
    case OBJ_ENCODING_LISTPACK:
    case OBJ_ENCODING_INTSET:
    case OBJ_ENCODING_LISTPACK_EX: return o->ptr;
    default: return NULL;
    }
}


/* Actual class of a stored key, decided by where its value memory IS: a key is
 * HYBSNAP_NOFORK when its value has no separate allocation or when its single
 * allocation (for listpack-ex: both the struct and its listpack) lies in the
 * hybrid arena; otherwise HYBSNAP_FORK. The background scan serializes
 * HYBSNAP_NOFORK keys itself and ships HYBSNAP_FORK keys to the fork child, so this
 * is correct regardless of policy drift. */
static hybsnapValueClass hybsnapKeyClass(const robj *o) {
    if (!hybsnapEncodingIsNoforkClass(o->type, o->encoding)) return HYBSNAP_FORK;
    if (hybsnapValueIsInline(o->type, o->encoding)) return HYBSNAP_NOFORK;
    /* No arena: nothing is placed, the class is a pure size decision. */
    if (!hybsnapArenaExists()) return hybsnapClassify(o->type, o->encoding, hybsnapValueBytes(o));
    /* LISTPACK_EX: o->ptr is the struct; placement keeps its listpack on the
     * same side. */
    /* The arena is a range: the value pointer is as good as its allocation
     * start, and is never dereferenced. */
    if (o->ptr == NULL || !zmalloc_in_hybrid_arena(o->ptr)) return HYBSNAP_FORK;
    return HYBSNAP_NOFORK;
}

/* Copy an sds into the requested arena. */
static sds hybsnapSdsCopy(sds s, int to_arena) {
    size_t len = sdslen(s);
    char type = sdsReqType(len);
    size_t need = sdsReqSize(len, type);
    size_t usable = 0;
    char *buf = to_arena ? zmalloc_hybrid_usable(need, &usable) : zmalloc_usable(need, &usable);
    return sdsnewplacement(buf, usable, type, s, len);
}

/* Copy an sds into the requested arena and free the original. */
static sds hybsnapSdsMove(sds s, int to_arena) {
    sds ns = hybsnapSdsCopy(s, to_arena);
    sdsfree(s); /* range-aware */
    return ns;
}

/* Copy 'bytes' bytes of a blob (listpack, intset, struct) into the requested arena. */
static void *hybsnapBlobCopy(void *p, size_t bytes, int to_arena) {
    void *n = to_arena ? zmalloc_hybrid(bytes) : zmalloc(bytes);
    memcpy(n, p, bytes);
    return n;
}

/* Same, freeing the original. */
static void *hybsnapBlobMove(void *p, size_t bytes, int to_arena) {
    void *n = hybsnapBlobCopy(p, bytes, to_arena);
    zfree(p); /* range-aware */
    return n;
}

/* Apply the placement policy to a value: move a single-allocation value into
 * the arena when hybsnapClassify() says HYBSNAP_NOFORK and it is outside, or out of
 * the arena when it says HYBSNAP_FORK and it is inside. Called (through the
 * inline hybsnapEnsureValueArena) at every keyspace insertion (kvobjSet, dbSetValue),
 * after in-place growth of a string and after an encoding conversion produced
 * a single-allocation value. Only the value moves; the header (and thus every
 * pointer to it) stays. */
void _hybsnapEnsureValueArena(robj *o) {
    if (!hybsnapEncodingIsNoforkClass(o->type, o->encoding)) return;
    /* nothing to do if inline. the kvobj is already in the hybrid arena */
    if (hybsnapValueIsInline(o->type, o->encoding)) return;
    /* Module key metadata is serialized through module callbacks, which only
     * run in the fork child: such a key is HYBSNAP_FORK whatever its size, so
     * every piece of its value must be readable by the child. */
    int force_fork = o->iskvobj && getModuleMetaBits(((kvobj *)o)->metabits);

    switch (o->encoding) {
    case OBJ_ENCODING_RAW: {
        sds s = o->ptr;
        void *a = sdsAllocPtr(s);
        hybsnapValueClass want = force_fork ? HYBSNAP_FORK : hybsnapClassify(o->type, o->encoding, sdslen(s));
        int in = zmalloc_in_hybrid_arena(a);
        if (want == HYBSNAP_NOFORK && !in) o->ptr = hybsnapSdsMove(s, 1);
        else if (want == HYBSNAP_FORK && in) o->ptr = hybsnapSdsMove(s, 0);
        break;
    }
    case OBJ_ENCODING_LISTPACK: {
        unsigned char *lp = o->ptr;
        hybsnapValueClass want = force_fork ? HYBSNAP_FORK : hybsnapClassify(o->type, o->encoding, lpBytes(lp));
        int in = zmalloc_in_hybrid_arena(lp);
        if (want == HYBSNAP_NOFORK && !in) o->ptr = hybsnapBlobMove(lp, lpBytes(lp), 1);
        else if (want == HYBSNAP_FORK && in) o->ptr = hybsnapBlobMove(lp, lpBytes(lp), 0);
        break;
    }
    case OBJ_ENCODING_INTSET: {
        intset *is = o->ptr;
        hybsnapValueClass want = force_fork ? HYBSNAP_FORK : hybsnapClassify(o->type, o->encoding, intsetBlobLen(is));
        int in = zmalloc_in_hybrid_arena(is);
        if (want == HYBSNAP_NOFORK && !in) o->ptr = hybsnapBlobMove(is, intsetBlobLen(is), 1);
        else if (want == HYBSNAP_FORK && in) o->ptr = hybsnapBlobMove(is, intsetBlobLen(is), 0);
        break;
    }
    case OBJ_ENCODING_LISTPACK_EX: {
        /* Two allocations, kept on one side, chosen by the listpack's size as
         * for a plain listpack. The struct may move (as in defrag): ebuckets
         * reference the hash object, not the struct. */
        listpackEx *lpt = o->ptr;
        if (lpt->lp == NULL) break;
        hybsnapValueClass want = force_fork ? HYBSNAP_FORK : hybsnapClassify(o->type, o->encoding, lpBytes(lpt->lp));
        int to_arena = (want == HYBSNAP_NOFORK);
        if (!!zmalloc_in_hybrid_arena(lpt) != to_arena) {
            lpt = hybsnapBlobMove(lpt, sizeof(*lpt), to_arena);
            o->ptr = lpt;
        }
        if (!!zmalloc_in_hybrid_arena(lpt->lp) != to_arena)
            lpt->lp = hybsnapBlobMove(lpt->lp, lpBytes(lpt->lp), to_arena);
        break;
    }
    default:
        break;
    }
}

static void hybsnapPlacementScanTables(kvstore *kvs, hybsnapPlacementStats *st) {
    for (int didx = 0; didx < kvstoreNumDicts(kvs); didx++) {
        dict *d = kvstoreGetDict(kvs, didx);
        if (d == NULL) continue;
        if (zmalloc_in_hybrid_arena(d)) st->dict_tables_in_arena++; else st->dict_tables_outside++;
        for (int t = 0; t < 2; t++) {
            if (d->ht_table[t] == NULL) continue;
            if (zmalloc_in_hybrid_arena(d->ht_table[t])) st->dict_tables_in_arena++; else st->dict_tables_outside++;
        }
    }
}

/* Move a single-allocation value out of the arena if it is there. Must be
 * called before such a buffer is ADOPTED by a multi-allocation structure
 * (e.g. a listpack becoming the first quicklist node): every piece of a
 * HYBSNAP_FORK value has to be readable by the fork child. */
void hybsnapValueDetachFromArena(robj *o) {
    if (!hybsnapArenaExists()) return;
    switch (o->encoding) {
    case OBJ_ENCODING_RAW: {
        void *a = sdsAllocPtr(o->ptr);
        if (zmalloc_in_hybrid_arena(a)) o->ptr = hybsnapSdsMove(o->ptr, 0);
        break;
    }
    case OBJ_ENCODING_LISTPACK:
        if (zmalloc_in_hybrid_arena(o->ptr)) o->ptr = hybsnapBlobMove(o->ptr, lpBytes(o->ptr), 0);
        break;
    case OBJ_ENCODING_INTSET:
        if (zmalloc_in_hybrid_arena(o->ptr)) o->ptr = hybsnapBlobMove(o->ptr, intsetBlobLen(o->ptr), 0);
        break;
    default:
        break;
    }
}

/* Reply with up to 'limit' keys whose value placement disagrees with its
 * class: "key type encoding drift" per entry (test aid, DEBUG hybrid-snapshot DRIFT). */
static void hybsnapPlacementDriftReply(client *c, redisDb *db, int limit) {
    kvstoreIterator kvs_it;
    dictEntry *de;
    void *replylen = addReplyDeferredLen(c);
    int n = 0;
    kvstoreIteratorInit(&kvs_it, db->keys);
    while ((de = kvstoreIteratorNext(&kvs_it)) != NULL && n < limit) {
        kvobj *kv = dictGetKV(de);
        const char *drift = NULL;
        if (!zmalloc_in_hybrid_arena(kv)) drift = "header-outside";
        else if (!hybsnapEncodingIsNoforkClass(kv->type, kv->encoding)) {
            if (kv->ptr && kv->encoding != OBJ_ENCODING_INT && zmalloc_in_hybrid_arena(kv->ptr)) drift = "fork-value-in-arena";
        } else if (hybsnapValueIsInline(kv->type, kv->encoding)) {
            drift = NULL;
        } else if (kv->encoding == OBJ_ENCODING_LISTPACK_EX) {
            listpackEx *lpt = kv->ptr;
            int in = !!zmalloc_in_hybrid_arena(lpt);
            hybsnapValueClass want = hybsnapClassify(kv->type, kv->encoding, hybsnapValueBytes(kv));
            if (in != !!zmalloc_in_hybrid_arena(lpt->lp)) drift = "listpackex-split";
            else if (want == HYBSNAP_NOFORK && !in) drift = "nofork-outside";
            else if (want == HYBSNAP_FORK && in) drift = "fork-inside";
        } else {
            void *a = hybsnapValueAllocPtr(kv);
            hybsnapValueClass want = hybsnapClassify(kv->type, kv->encoding, hybsnapValueBytes(kv));
            int in = zmalloc_in_hybrid_arena(a);
            if (want == HYBSNAP_NOFORK && !in) drift = "nofork-outside";
            if (want == HYBSNAP_FORK && in) drift = "fork-inside";
        }
        if (!drift) continue;
        addReplyArrayLen(c, 4);
        addReplyBulkCBuffer(c, kvobjGetKey(kv), sdslen(kvobjGetKey(kv)));
        addReplyBulkCString(c, getObjectTypeName(kv));
        addReplyBulkCString(c, strEncoding(kv->encoding));
        addReplyBulkCString(c, drift);
        n++;
    }
    kvstoreIteratorReset(&kvs_it);
    setDeferredArrayLen(c, replylen, n);
}

static void hybsnapPlacementScan(redisDb *db, hybsnapPlacementStats *st) {
    memset(st, 0, sizeof(*st));
    hybsnapPlacementScanTables(db->keys, st);
    hybsnapPlacementScanTables(db->expires, st);
    kvstoreIterator kvs_it;
    dictEntry *de;
    kvstoreIteratorInit(&kvs_it, db->keys);
    while ((de = kvstoreIteratorNext(&kvs_it)) != NULL) {
        kvobj *kv = dictGetKV(de);
        st->keys++;
        int hdr_in = zmalloc_in_hybrid_arena(kv);
        if (hdr_in) st->headers_in_arena++; else { st->headers_outside++; st->violations++; }

        hybsnapValueClass cls = hybsnapKeyClass(kv);
        if (cls == HYBSNAP_NOFORK) st->class_nofork++; else st->class_fork++;

        if (getModuleMetaBits(kv->metabits)) {
            /* Serialized by the child (module callbacks): nothing of the value
             * may be in the arena. */
            if (cls == HYBSNAP_NOFORK && !hybsnapValueIsInline(kv->type, kv->encoding)) st->violations++;
            if (kv->encoding == OBJ_ENCODING_LISTPACK_EX) {
                listpackEx *lpt = kv->ptr;
                if (zmalloc_in_hybrid_arena(lpt) || zmalloc_in_hybrid_arena(lpt->lp)) st->violations++;
            }
            continue;
        }

        if (!hybsnapEncodingIsNoforkClass(kv->type, kv->encoding)) {
            /* Multi-allocation value: its top-level allocation must be forkable. */
            if (kv->ptr && kv->encoding != OBJ_ENCODING_INT && zmalloc_in_hybrid_arena(kv->ptr)) st->violations++;
            /* Quicklists adopt listpacks: every node must be forkable too. */
            if (kv->encoding == OBJ_ENCODING_QUICKLIST) {
                quicklist *ql = kv->ptr;
                for (quicklistNode *node = ql->head; node; node = node->next)
                    if (zmalloc_in_hybrid_arena(node->entry)) st->violations++;
            }
            continue;
        }
        if (hybsnapValueIsInline(kv->type, kv->encoding)) continue;
        if (kv->encoding == OBJ_ENCODING_LISTPACK_EX) {
            listpackEx *lpt = kv->ptr;
            int st_in = !!zmalloc_in_hybrid_arena(lpt), lp_in = !!zmalloc_in_hybrid_arena(lpt->lp);
            hybsnapValueClass want = hybsnapClassify(kv->type, kv->encoding, hybsnapValueBytes(kv));
            if (st_in != lp_in) st->violations++;   /* the two pieces go together: one side reads both */
            else if (want == HYBSNAP_NOFORK && !st_in) st->drift_nofork_outside++;
            else if (want == HYBSNAP_FORK && st_in) st->drift_fork_inside++;
            continue;
        }
        void *a = hybsnapValueAllocPtr(kv);
        hybsnapValueClass want = hybsnapClassify(kv->type, kv->encoding, hybsnapValueBytes(kv));
        int in = zmalloc_in_hybrid_arena(a);
        if (want == HYBSNAP_NOFORK && !in) st->drift_nofork_outside++;
        if (want == HYBSNAP_FORK && in) st->drift_fork_inside++;
    }
    kvstoreIteratorReset(&kvs_it);
}

/* ============================================================================
 * Per-dict background scan
 * ============================================================================
 *
 * The scan walks every kvstore dict of every store in sequence on a
 * dedicated thread and hands each fork-instant kvobj to hybsnapSaveDispatch().
 * Its state is the first part of hybsnapSave.
 *
 * Reading contract: the three zones of hybrid_snapshot.h (behind lo in place,
 * [lo, hi) after a wait or a pullback of hi, hi and beyond emit-ahead). Beyond it: a
 * dict's layout is paused before hi may pass it; a dict beyond hi may grow
 * and shrink (what was emitted ahead is in the keys' epochs). The thread reads
 * each bucket with its child buckets (dictWalkBucketRange) and never writes to a dict.
 *
 * Publication: dict states are atomics written with release semantics by the
 * thread (SCANNING, SCANNED) and by the main thread (PENDING, DONE), and read
 * with acquire semantics. Completed dicts are handed to the main thread over
 * a single-producer/single-consumer ring (no locks, no allocation on the
 * thread) plus an eventNotifier so the event loop wakes up; the main thread
 * completes a dict by releasing its state.
 */


/* ---- Scan positions, the window and write sections (hybrid_snapshot.h, section 5) ---- */

static unsigned long hybsnap_window_buckets = HYBSNAP_WINDOW_BUCKETS_DEFAULT;
static void hybsnapSetWindowBuckets(unsigned long n) { hybsnap_window_buckets = n ? n : 1; }
static unsigned long hybsnapGetWindowBuckets(void) { return hybsnap_window_buckets; }

static inline dict *hybsnapTableDict(hybsnapSave *sv, int s, int didx);
static inline hybsnapDictState hybsnapDictStateOf(dict *d);

/* The scan order as integers. A position packs (ord, phase, idx): ord is the
 * dict's ordinal (its store's base plus didx, the real slot), phase 0 the
 * dict's layout (the thread reads table sizes and rehashidx there), 1 and 2
 * its tables, idx the bucket. The thread visits stores, dicts, phases and
 * buckets in increasing order, so it only ever moves up; dicts it never
 * visits (empty at the freeze, outside a slot filter) are gaps nobody
 * compares against. */
#define HYBSNAP_POS_IDX_BITS 40
#define HYBSNAP_POS_ORD_BITS 22
#define HYBSNAP_POS(ord, phase, idx) (((uint64_t)(ord) << (HYBSNAP_POS_IDX_BITS + 2)) | ((uint64_t)(phase) << HYBSNAP_POS_IDX_BITS) | (uint64_t)(idx))
#define HYBSNAP_POS_ORD(p) ((p) >> (HYBSNAP_POS_IDX_BITS + 2))
#define HYBSNAP_POS_PHASE(p) ((int)(((p) >> HYBSNAP_POS_IDX_BITS) & 3))
#define HYBSNAP_POS_IDX(p) ((unsigned long)((p) & ((1ULL << HYBSNAP_POS_IDX_BITS) - 1)))
#define HYBSNAP_POS_INF UINT64_MAX            /* hi: no limit */
#define HYBSNAP_ADVANCE_DICTS 64              /* dicts one window may open */

/* The window (hybrid_snapshot.h, section 5). Here:
 * claim is the end of what the thread may read next (its next bucket and the
 * prefetch lookahead past it; exclusive, like hi), lo is stored after every
 * bucket, so the announced positions are [lo, claim). hi is capped by
 * hybsnapWindowCap at section open and does not move until the section
 * closes (hybsnapSectionClose lifts the cap): a key the main thread handed
 * out ahead of the thread (a link, a kvobj pointer, a kvobj a queued argv
 * still refers to) is written in place while the section is open, so its
 * bucket must stay out of the thread's reach until then. A write inside
 * the window pulls hi back to its bucket or waits for the thread to pass it
 * (hybsnapWindowYield).
 * The cap is a seq_cst store-load pair on each side (thread: store claim,
 * load hi; main: store hi, load claim): either the main thread sees where the
 * thread is, or the thread sees the cap. After the cap the thread is below
 * claim, and any later position it reaches sees it. */
/* What else keeps the two threads apart:
 * - Stamps: hi is raised only after the stamps written at or beyond it (its
 *   release store orders them), and the thread reads a key's epoch after its
 *   load of hi. It does not skip a bucket found ahead as a whole: once hi
 *   passes the bucket it walks the chain and reads the unstamped keys.
 * - Writes that take no hook (APPEND, INCR, HSET on a listpack) follow a
 *   write lookup that did: the key is behind the thread, or stamped ahead of
 *   hi, where it stays until the section closes. Links handed out point
 *   behind the thread or at or beyond hi.
 * - In-place writes outside the funnel: lookupKey() skips the LRU/LFU touch
 *   while a child exists, and PFCOUNT's cache write goes through
 *   hybsnapPrepareMutation(). The one accepted race is RM_SetLRU / RM_SetLFU
 *   on a READ handle: the save may record the new idle time or frequency.
 * - A hash's registered ExpireMeta is written by the main thread during the
 *   save, so the thread does not read it: the minimum field TTL is recomputed
 *   from the value.
 * - A dict the thread took while hi was unlimited is paused by the next
 *   section's cap, by hybsnapWindowAdvance() or by the guard; the main
 *   thread touched no frozen dict in between.
 * - A stale lo only sends a write through a yield it did not need.
 * - A module thread holding the GIL opens and closes sections as the main
 *   thread does; the GIL serializes the two.
 * - The end: the thread stores lo and claim past every position and waits
 *   once for an open section to close (hybsnapScanQuiesce), as that section
 *   may still be emitting. A section opened later finds every bucket behind.
 * - Abort: the thread's waits at hi and at the end check for it; its wait
 *   for the child to read the pipes is ended by a notifier the save owns. */
/* The thread's words on a cache line of their own: it stores lo after every
 * bucket, and the main thread reads hybsnap_section_seq after every command. */
static struct {
    uint64_t claim;                        /* thread: seq_cst stores */
    uint64_t lo;                           /* thread: release stores (seq_cst at the end) */
} __attribute__((aligned(CACHE_LINE_SIZE))) hybsnap_pos_thread;
#define hybsnap_claim (hybsnap_pos_thread.claim)
#define hybsnap_lo (hybsnap_pos_thread.lo)
static uint64_t hybsnap_hi __attribute__((aligned(CACHE_LINE_SIZE))) = HYBSNAP_POS_INF;   /* main thread: seq_cst at the cap, release otherwise */
static hybsnapSave *hybsnap_live = NULL;      /* main thread: the scan whose thread runs (the cap applies) */
/* Write-section counter: odd while the main thread is inside a write section,
 * +1 at each open and close. The scan thread reads it once, at the end, to
 * wait for an open section to close (hybsnapScanQuiesce). */
static redisAtomic uint64_t hybsnap_section_seq = 0;

static inline uint64_t hybsnapPosLoLoad(void) { return __atomic_load_n(&hybsnap_lo, __ATOMIC_ACQUIRE); }
/* Main thread: its own last store of hi. */
static inline uint64_t hybsnapPosHiOwn(void) { return __atomic_load_n(&hybsnap_hi, __ATOMIC_RELAXED); }

/* Write sections of the running save, else of the last one (main thread, or a
 * module thread holding the GIL; reset when a scan thread starts): how many
 * were opened while the thread ran, how long they stayed open, and how far the
 * thread got inside them (lo's advance from the open to the close, counted
 * when both are in the same table; 'crossed' counts the others). With the
 * thread's stalls this says how much of its window W a section uses. */
static struct {
    int64_t sections, open_us, max_us, buckets, crossed;
    monotime t_open;       /* of the open section */
    uint64_t lo_open;
    int counting;          /* the open section was opened with a thread running */
} hybsnap_sec;

/* The writes that found their bucket inside the window, of the running save,
 * else of the last one (main thread). */
static struct {
    int64_t pullbacks;                     /* the thread had not announced the bucket: hi pulled back to it, no wait */
    int64_t waits, wait_ns, wait_max_ns;   /* it had: waited until it read the bucket or lowered its claim */
    int64_t waits_ahead;                   /* ... of which ended with the claim lowered (the bucket is ahead) */
    int64_t hist[5];                       /* waits by length: below 1 us, 10 us, 100 us, 1 ms, and longer */
} hybsnap_yield;
#define HYBSNAP_YIELD_SPINS 4096           /* pause-spins (about 0.1 ms) before a wait starts sleeping */
#define HYBSNAP_YIELD_SLEEP_US 50          /* main thread: one sleep of a wait that outlasts the spins */
#if defined(__x86_64__) || defined(__i386__)
#define hybsnapCpuRelax() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define hybsnapCpuRelax() __asm__ __volatile__("yield")
#else
#define hybsnapCpuRelax() ((void)0)
#endif

/* A dict's ordinal and back. */
static inline uint64_t hybsnapOrd(hybsnapSave *sv, int s, int didx) { return (uint64_t)sv->store[s].ord_base + (uint64_t)didx; }
static void hybsnapOrdDecode(hybsnapSave *sv, uint64_t ord, int *s, int *didx) {
    int k = 0;
    while (k + 1 < sv->dbnum && ord >= (uint64_t)sv->store[k + 1].ord_base) k++;
    *s = k;
    *didx = (int)(ord - (uint64_t)sv->store[k].ord_base);
}

static void hybsnapScanPauseLayout(dict *d, uint64_t ord);
static int hybsnapLayoutRehashing(dict *d);

/* Main thread: the position 'budget' readable buckets after 'from' in the
 * scan order. Only buckets the thread will read
 * count (table 0 from rehashidx while rehashing, table 1 only then); dicts
 * the thread is done with, or that the save does not hold, are skipped. Every
 * dict the walk enters is paused first: positions name buckets by (table,
 * idx), so a dict's layout must hold still before hi may pass it. Stops
 * before the layout of the HYBSNAP_ADVANCE_DICTS-th dict. */
static uint64_t hybsnapWindowAdvance(hybsnapSave *sv, uint64_t from, unsigned long budget) {
    unsigned long used = 0;
    if (from >= sv->pos_end) return sv->pos_end;
    int s, didx, dicts = 0;
    hybsnapOrdDecode(sv, HYBSNAP_POS_ORD(from), &s, &didx);
    int phase = HYBSNAP_POS_PHASE(from);
    unsigned long idx = HYBSNAP_POS_IDX(from);
    for (; s < sv->dbnum; s++, didx = 0) {
        for (; didx < sv->store[s].num_dicts; didx++, phase = 0, idx = 0) {
            dict *d = sv->store[s].frozen ? hybsnapTableDict(sv, s, didx) : NULL;
            if (!d) continue;
            hybsnapDictState st = hybsnapDictStateOf(d);
            if (st == HYBSNAP_DICT_SCANNED || st == HYBSNAP_DICT_DONE) continue;
            uint64_t ord = hybsnapOrd(sv, s, didx);
            if (++dicts > HYBSNAP_ADVANCE_DICTS) return HYBSNAP_POS(ord, 0, 0);
            hybsnapScanPauseLayout(d, ord);
            if (phase == 0) phase = 1, idx = 0;
            int rehashing = hybsnapLayoutRehashing(d);   /* not a table 1 made since the pause */
            for (; phase <= (rehashing ? 2 : 1); phase++, idx = 0) {
                unsigned long size = DICTHT_SIZE(d->ht_size_exp[phase - 1]);
                if (phase == 1 && rehashing && idx < (unsigned long)d->rehashidx) idx = (unsigned long)d->rehashidx;
                if (idx >= size) continue;
                unsigned long avail = size - idx;
                if (used + avail >= budget) return HYBSNAP_POS(ord, phase, idx + (budget - used));
                used += avail;
            }
        }
    }
    return sv->pos_end;
}

/* Main thread, opening a write section: cap the thread. After the store of
 * hi and the load of claim, the thread is below claim (it announces before
 * it reads, and reads hi after announcing), so hi = max(H, claim). A
 * thread found past H ran free outside sections; the dicts between are done
 * with, and the one it is in is paused here. */
static void hybsnapWindowCap(hybsnapSave *sv) {
    uint64_t lo = __atomic_load_n(&hybsnap_lo, __ATOMIC_SEQ_CST);
    uint64_t h = hybsnapWindowAdvance(sv, lo, sv->window_buckets);
    __atomic_store_n(&hybsnap_hi, h, __ATOMIC_SEQ_CST);
    uint64_t c = __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST);
    if (c > h && c < sv->pos_end) {
        int s, didx;
        hybsnapOrdDecode(sv, HYBSNAP_POS_ORD(c - 1), &s, &didx);   /* the dict of the last position it may be on */
        dict *d = sv->store[s].frozen ? hybsnapTableDict(sv, s, didx) : NULL;
        if (d && hybsnapDictStateOf(d) == HYBSNAP_DICT_SCANNING) hybsnapScanPauseLayout(d, hybsnapOrd(sv, s, didx));
        h = c;
        __atomic_store_n(&hybsnap_hi, h, __ATOMIC_RELEASE);
    }
}

/* Scan thread: nothing at or beyond 'lo' is announced from here
 * until the next hybsnapScanReach(): the thread may block, and the main
 * thread, which waits only for an announced bucket, never waits for it. */
static inline void hybsnapScanUnclaim(hybsnapSave *sv, uint64_t lo) {
    __atomic_store_n(&hybsnap_claim, lo, __ATOMIC_SEQ_CST);
    sv->scan_claimed = 0;
}

/* Scan thread: may it read positions [p, end)? Announces 'end' in claim,
 * then waits while p is at or above hi. Returns the end (exclusive) it may
 * read to, at most 'end', or 0 when the scan was aborted meanwhile. */
static uint64_t hybsnapScanReach(hybsnapSave *sv, uint64_t p, uint64_t end) {
    __atomic_store_n(&hybsnap_claim, end, __ATOMIC_SEQ_CST);
    uint64_t hi = __atomic_load_n(&hybsnap_hi, __ATOMIC_SEQ_CST);
    if (p >= hi) {
        monotime t;
        elapsedStart(&t);
        atomicIncr(sv->stalls, 1);
        int spins = 0;
        for (;;) {
            hybsnapScanUnclaim(sv, p);   /* waiting at hi: claim nothing */
            while (p >= hi) {
                if (hybsnapScanAborted(sv)) return 0;
                /* Spin, then sleep; no sched_yield() loop. On a core shared with
                 * the main thread (Linux 6.8) such loops left this thread runnable
                 * but not running for up to 160 ms, and the mailbox reached the
                 * retained limit meanwhile. */
                if (++spins < HYBSNAP_YIELD_SPINS) {
                    hybsnapCpuRelax();
                } else {
                    usleep(20);
                    /* A long section (EXEC, a script, a busy event loop iteration)
                     * keeps emitting ahead: forward what the main thread queued once
                     * it is HYBSNAP_MAILBOX_TAKE_BYTES, or about once a millisecond,
                     * so it does not grow to the retained limit while we wait here. */
                    size_t mbx;
                    atomicGet(sv->mailbox_bytes, mbx);
                    if (mbx >= HYBSNAP_MAILBOX_TAKE_BYTES || spins % 16 == 0) hybsnapSaveWindowDone(sv);
                }
                hi = __atomic_load_n(&hybsnap_hi, __ATOMIC_SEQ_CST);
            }
            /* Announce again, and look again: hi may have been pulled back since. */
            __atomic_store_n(&hybsnap_claim, end, __ATOMIC_SEQ_CST);
            hi = __atomic_load_n(&hybsnap_hi, __ATOMIC_SEQ_CST);
            if (p < hi) break;
        }
        atomicIncr(sv->stall_us, (int64_t)elapsedUs(t));
    }
    /* Limited by hi: claim only what will be read, a write at hi need not wait
     * for it. hi came down since the last look: a write may be waiting for
     * this, and on one core it runs now. */
    if (hi < end) {
        __atomic_store_n(&hybsnap_claim, hi, __ATOMIC_SEQ_CST);
        if (hi < sv->scan_hi_seen) sched_yield();
        end = hi;
    }
    sv->scan_hi_seen = hi;
    sv->scan_claimed = 1;
    return end;
}

/* Main thread: a write to bucket p inside the window. Pull hi back
 * to p: a thread that has not announced p stays below it (AHEAD). Else wait
 * until it has read p (BEHIND) or given p up at its next bucket (AHEAD). */
static hybsnapBucketZone hybsnapWindowYield(hybsnapSave *sv, uint64_t p) {
    if (hybsnap_live != sv) return HYBSNAP_ZONE_AHEAD;   /* no thread runs: nothing reads p, nothing to wait for */
    uint64_t h0 = hybsnapPosHiOwn();
    __atomic_store_n(&hybsnap_hi, p, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) <= p) {
        hybsnap_yield.pullbacks++;
        return HYBSNAP_ZONE_AHEAD;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    hybsnapBucketZone zone;
    for (int spins = 0;; spins++) {
        if (hybsnapPosLoLoad() > p) { zone = HYBSNAP_ZONE_BEHIND; break; }
        if (__atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) <= p) { zone = HYBSNAP_ZONE_AHEAD; break; }
        /* Spin, then sleep; no sched_yield() loop, see hybsnapScanReach(). */
        if (spins < HYBSNAP_YIELD_SPINS) hybsnapCpuRelax();
        else usleep(HYBSNAP_YIELD_SLEEP_US);
    }
    /* Behind: the thread may be reading up to the hi it loaded, at most h0.
     * Ahead: hi stays at p, it never rises inside a section. */
    if (zone == HYBSNAP_ZONE_BEHIND) __atomic_store_n(&hybsnap_hi, h0, __ATOMIC_RELEASE);
    else hybsnap_yield.waits_ahead++;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    int64_t ns = (int64_t)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec);
    hybsnap_yield.waits++;
    hybsnap_yield.wait_ns += ns;
    if (ns > hybsnap_yield.wait_max_ns) hybsnap_yield.wait_max_ns = ns;
    hybsnap_yield.hist[ns < 1000 ? 0 : ns < 10000 ? 1 : ns < 100000 ? 2 : ns < 1000000 ? 3 : 4]++;
    return zone;
}

static inline void hybsnapScanSetLo(uint64_t lo) { __atomic_store_n(&hybsnap_lo, lo, __ATOMIC_RELEASE); }

/* Scan thread, at the end: wait until no write section is open. A section
 * opened after the seq_cst store of lo = END sees every bucket behind it, so
 * nothing more is emitted; one open before may still be emitting. This is
 * the only time the thread waits for a section. */
static void hybsnapScanQuiesce(hybsnapSave *sv) {
    uint64_t v;
    atomicGetWithSync(hybsnap_section_seq, v);
    if (!(v & 1)) return;
    int spins = 0;
    for (;;) {
        uint64_t n;
        atomicGetWithSync(hybsnap_section_seq, n);
        if (n != v) return;
        /* The command aborting the save may itself hold the section open and
         * be waiting to join us: an aborted scan thread reads nothing more. */
        if (hybsnapScanAborted(sv)) return;
        if (++spins < HYBSNAP_YIELD_SPINS) hybsnapCpuRelax();
        else usleep(20);
    }
}

/* Write sections. Opened by the first
 * guard or funnel hook after the last close, reads included: caps the thread
 * (hybsnapWindowCap). hi does not rise inside the section.
 * hybsnapSectionClose lifts the cap. */
static void hybsnapSectionOpen(void) {
    uint64_t v;
    atomicGet(hybsnap_section_seq, v);          /* single writer: relaxed read of our own value */
    if (v & 1) return;
    atomicSetWithSync(hybsnap_section_seq, v + 1);   /* seq_cst: pairs with hybsnapScanQuiesce */
    if (hybsnap_live) {
        hybsnapWindowCap(hybsnap_live);
        hybsnap_sec.sections++;
        hybsnap_sec.lo_open = hybsnapPosLoLoad();
        elapsedStart(&hybsnap_sec.t_open);
        hybsnap_sec.counting = 1;
    }
}

void hybsnapSectionClose(void) {
    uint64_t v;
    atomicGet(hybsnap_section_seq, v);
    if (likely(!(v & 1))) return;    /* outside a section */
    if (hybsnap_sec.counting) {
        hybsnap_sec.counting = 0;
        int64_t us = (int64_t)elapsedUs(hybsnap_sec.t_open);
        hybsnap_sec.open_us += us;
        if (us > hybsnap_sec.max_us) hybsnap_sec.max_us = us;
        uint64_t a = hybsnap_sec.lo_open, b = hybsnapPosLoLoad();
        if (HYBSNAP_POS_ORD(a) == HYBSNAP_POS_ORD(b) && HYBSNAP_POS_PHASE(a) == HYBSNAP_POS_PHASE(b))
            hybsnap_sec.buckets += (int64_t)(HYBSNAP_POS_IDX(b) - HYBSNAP_POS_IDX(a));
        else
            hybsnap_sec.crossed++;
    }
    if (hybsnap_live) __atomic_store_n(&hybsnap_hi, HYBSNAP_POS_INF, __ATOMIC_RELEASE);
    atomicSetWithSync(hybsnap_section_seq, v + 1);
}

/* The scan thread's waits for hi, of the running save, else of the last one
 * (kept at its release). */
static struct { int64_t stalls, stall_us; } hybsnap_last_window;
static void hybsnapScanWindowStats(hybsnapSave *sv, int64_t *stalls, int64_t *stall_us) {
    if (!sv) {
        *stalls = hybsnap_last_window.stalls;
        *stall_us = hybsnap_last_window.stall_us;
        return;
    }
    atomicGet(sv->stalls, *stalls);
    atomicGet(sv->stall_us, *stall_us);
}

/* The same way: the thread's stops between buckets and the most its queue
 * was past the bound at one. */
static struct { int64_t pauses; size_t over_max; } hybsnap_last_wait;
static void hybsnapScanWaitStats(hybsnapSave *sv, int64_t *pauses, size_t *over_max) {
    if (!sv) {
        *pauses = hybsnap_last_wait.pauses;
        *over_max = hybsnap_last_wait.over_max;
        return;
    }
    atomicGet(sv->pauses, *pauses);
    atomicGet(sv->oq_over_max, *over_max);
}

/* Aborts (main thread): those that ended the thread's wait for the child's
 * pipes, and how long the last one waited for the thread to exit. */
static struct { int64_t wakeups, join_us; } hybsnap_abort;

/* Main thread: the scan thread is about to start (positions from the first
 * dict, no limit), or failed to (NULL). */
static void hybsnapWindowReset(hybsnapSave *live) {
    __atomic_store_n(&hybsnap_claim, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&hybsnap_lo, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&hybsnap_hi, HYBSNAP_POS_INF, __ATOMIC_SEQ_CST);
    if (live) {   /* a new save: its sections and its window waits are counted from here */
        memset(&hybsnap_sec, 0, sizeof(hybsnap_sec));
        memset(&hybsnap_yield, 0, sizeof(hybsnap_yield));
    }
    hybsnap_live = live;
}

/* ---- Save epochs (object.h kvobjGetEpoch, hybrid_snapshot.h) ----
 *
 * Every save takes the next epoch at its freeze (the fork instant). A key
 * whose epoch is at least the save's is not the save's to serialize by the
 * scan thread: the main thread emitted it ahead of the thread (and stamped
 * it before writing it in place), or it was created after the fork instant
 * (a new kvobj gets the current epoch). A key with an older epoch is
 * fork-instant. Stamps of earlier saves are never cleared: they are older
 * than the next save's epoch. 2^32 saves would wrap it.
 *
 * Every kvobj has the epoch's 4 bytes: the feature is on from startup
 * (kvobjCreate*), so a stamp never moves a key.
 *
 * Only the main thread writes epochs, and only of keys in buckets at or
 * beyond hi, inside a write section: the thread reads a bucket only after
 * loading a hi past it, which orders the stamp before its read. */

uint32_t hybsnap_epoch_stamp = 0;

/* Main thread, at the freeze: the scan's epoch, the stamp of new kvobjs from here on. */
static void hybsnapEpochBegin(hybsnapSave *sv) {
    sv->epoch = ++hybsnap_epoch_stamp;
}

/* ---- Per-dict save state (kvstoreDictMetaBase.snapshot_state / snapshot_priv) ----
 *
 * At freeze the main thread takes one reference on every non-empty dict of
 * a scanned store, marks it PENDING and records it in the
 * save's own per-store table. That table is what the thread
 * walks and what the main thread compares a live dict against: a dict that
 * is not the table's entry for its slot (created or swapped in since the
 * fork instant, or the slot completed) holds nothing of the save. The store
 * never frees a table dict meanwhile (the save holds a reference). The
 * rest of the state (the pause, attached in the store) comes on first touch
 * and freed when the dict completes. */

static inline kvstoreDictMetaBase *hybsnapMeta(dict *d) { return (kvstoreDictMetaBase *)dictMetadata(d); }
static inline uint32_t hybsnapStateLoad(dict *d) { return __atomic_load_n(&hybsnapMeta(d)->snapshot_state, __ATOMIC_ACQUIRE); }
static inline void hybsnapStateStore(dict *d, uint32_t st) { __atomic_store_n(&hybsnapMeta(d)->snapshot_state, st, __ATOMIC_RELEASE); }

/* The save's table of fork-instant dicts (filled at freeze, one reference
 * each). Entries are cleared at completion, on the main thread, after the
 * thread published SCANNED for the dict or was joined. */
static inline dict *hybsnapTableDict(hybsnapSave *sv, int s, int didx) {
    return sv->store[s].dicts ? __atomic_load_n(&sv->store[s].dicts[didx], __ATOMIC_RELAXED) : NULL;
}

/* Either thread: the state of a table dict. */
static inline hybsnapDictState hybsnapDictStateOf(dict *d) {
    return (hybsnapDictState)hybsnapStateLoad(d);
}

/* Main thread: the state of the live dict d of slot (s, didx): DONE for a
 * store that is not scanned (empty at the fork instant, or completed), after
 * the end, and for a dict that is not the save's. */
static hybsnapDictState hybsnapScanDictStateMain(hybsnapSave *sv, int s, int didx, dict *d) {
    if (sv->ended || !sv->store[s].frozen) return HYBSNAP_DICT_DONE;
    if (d != hybsnapTableDict(sv, s, didx)) return HYBSNAP_DICT_DONE;
    return hybsnapDictStateOf(d);
}

/* Scan thread: take dict d for the walk (PENDING -> SCANNING; the main
 * thread changes no word before SCANNED). */
static void hybsnapScanTakeDict(dict *d) {
    serverAssert(hybsnapDictStateOf(d) == HYBSNAP_DICT_PENDING);
    hybsnapStateStore(d, HYBSNAP_DICT_SCANNING);
}

/* The scan's own tables: the per-store dict tables and the completion ring. */
static size_t hybsnapScanTableBytes(hybsnapSave *sv) {
    size_t n = sv->dicts_total ? sv->dicts_total : 1;
    size_t bytes = n * sizeof(uint64_t);   /* ring */
    for (int s = 0; s < sv->dbnum; s++)
        if (sv->store[s].dicts) bytes += (size_t)sv->store[s].num_dicts * sizeof(dict *);
    return bytes;
}

/* Before the freeze: restrict the scan to these slots (cluster mode). Only the
 * freeze reads them, and it clears the pointer, so 'ranges' must stay valid
 * until then only. Dicts outside the set are never frozen: the guard treats
 * them as not the save's, so their writes are plain writes, and the thread's
 * pass never visits them. */
static void hybsnapScanSetSlotRanges(hybsnapSave *sv, const slotRangeArray *ranges) {
    serverAssert(!sv->started && !sv->frozen_all);
    sv->slot_ranges = ranges;
}

/* Before hybsnapScanFreeze(): the save's store hooks (kvstore.h), 'enter' and
 * 'prepare' of 'hooks'; the guard is the scan's own. Every hook of store s
 * gets the store's hybsnapGuardPriv, its 'user' field 'store_privdata[s]' (or NULL). */
static void hybsnapScanSetHooks(hybsnapSave *sv, const kvstoreSnapshotHooks *hooks, void **store_privdata)
{
    serverAssert(!sv->started);
    sv->hooks.enter = hooks->enter;
    sv->hooks.prepare = hooks->prepare;
    sv->has_hooks = 1;
    sv->hooks_priv = store_privdata;
}


/* Set up the scan of the save's dbnum kvstores (one per db: db->keys). Nothing
 * is frozen or started until hybsnapScanFreeze() and hybsnapScanStartThread().
 * The scan thread then calls hybsnapSaveDispatch() once for every fork-instant
 * key; it is strictly read-only on the keyspace. */
static void hybsnapScanInit(hybsnapSave *sv, kvstore **stores) {
    int num_stores = sv->dbnum;
    sv->store = zcalloc(sizeof(hybsnapScanStore) * num_stores);
    int64_t ords = 0;
    for (int s = 0; s < num_stores; s++) {
        hybsnapScanStore *st = &sv->store[s];
        st->kvs = stores[s];
        st->num_dicts = kvstoreNumDicts(stores[s]);
        st->ord_base = (int)ords;
        ords += st->num_dicts;
        st->guard.sv = sv;
        st->guard.s = s;
    }
    serverAssert(ords < (1LL << HYBSNAP_POS_ORD_BITS));   /* hybsnapScanFits() */
    sv->pos_end = HYBSNAP_POS(ords, 0, 0);
    sv->window_buckets = hybsnap_window_buckets;
    sv->en = createEventNotifier();
    sv->wake = createEventNotifier();   /* NULL on failure: an abort then waits out the thread's poll timeout */
}

/* Main thread: the dict's save state (the pause), allocated on first use. */
static hybsnapDictLayout *hybsnapScanDictLayout(dict *d) {
    serverAssert(hybsnapDictStateOf(d) != HYBSNAP_DICT_DONE);
    hybsnapDictLayout *sn = hybsnapMeta(d)->snapshot_priv;   /* main thread: the only writer of the pointer */
    if (!sn) {
        sn = zcalloc(sizeof(*sn));
        __atomic_store_n(&hybsnapMeta(d)->snapshot_priv, sn, __ATOMIC_RELEASE);
    }
    return sn;
}

/* Main thread: hold the dict's layout (table sizes, rehashidx) until the dict
 * completes. Done before the thread may read the layout (hybsnapWindowAdvance,
 * hybsnapWindowCap) and on any access while it is on the dict (guard). Works for
 * a dict that left its store: nothing is attached here. 'ord' is the
 * dict's ordinal in the scan positions. */
static void hybsnapScanPauseLayout(dict *d, uint64_t ord) {
    hybsnapDictLayout *sn = hybsnapScanDictLayout(d);
    if (sn->paused) return;
    sn->paused = 1;
    sn->rehashing = dictIsRehashing(d);
    sn->layout_pos = HYBSNAP_POS(ord, 0, 0);
    dictPauseRehashing(d);
    dictPauseAutoResize(d);
}

static inline int hybsnapDictPaused(dict *d) {
    hybsnapDictLayout *sn = hybsnapMeta(d)->snapshot_priv;
    return sn && sn->paused;
}

/* Main thread: does the layout the thread reads have a table 1? For a held
 * dict, the one at the pause: a table 1 made since then is not the save's. */
static int hybsnapLayoutRehashing(dict *d) {
    hybsnapDictLayout *sn = hybsnapMeta(d)->snapshot_priv;
    return sn && sn->paused ? sn->rehashing : dictIsRehashing(d);
}

/* dictType.pausedExpandAllowed of the keyspace (main thread). A dict whose
 * layout the save holds may still grow into a new table 1 (rehashing stays
 * paused, so table 0 holds still and the thread walks only the tables it saw)
 * once the thread has read the layout: it reads it with no section open or
 * before announcing lo past it, so a later expand cannot race that read.
 * Table 1 then holds only keys the scan does not read: new ones, ones another
 * dict's scan covers, and ones that left table 0 emitted first
 * (hybsnapBucketPosition() puts it behind the thread). */
int hybsnapDictPausedExpandAllowed(dict *d) {
    hybsnapDictLayout *sn = hybsnapMeta(d)->snapshot_priv;
    return sn && sn->paused && !sn->rehashing && hybsnapPosLoLoad() > sn->layout_pos;
}

/* Main thread, inside a write section: attach dict (s, didx) to the scan on
 * demand: attached in its store, and a layout pause when the thread is on it. Called by
 * the guard on the first structural write to a dict the thread has not
 * finished, or on any access while the thread is on it. A dict attached but
 * not reached yet (beyond hi, unpaused) may still grow and shrink: emit-ahead
 * lives in the keys' epochs, which move with them. Returns whether the dict
 * is attached (never without hooks). */
static int hybsnapScanAttach(hybsnapSave *sv, int s, int didx, dict *d, int pause) {
    hybsnapScanDictLayout(d);
    if (sv->has_hooks && !hybsnapMeta(d)->snapshot_attached) kvstoreDictSnapshotAttach(sv->store[s].kvs, didx);
    if (pause) hybsnapScanPauseLayout(d, hybsnapOrd(sv, s, didx));
    return hybsnapMeta(d)->snapshot_attached;
}

/* kvstore snapshot guard (kvstore.h): every access to a dict that is not
 * attached while the scan runs lands here. */
static int hybsnapHookGuard(void *privdata, kvstore *kvs, int didx, int write) {
    struct hybsnapGuardPriv *g = privdata;
    hybsnapSave *sv = g->sv;
    int s = g->s;
    dict *d = kvstoreGetDict(kvs, didx);
    /* Not the save's dict (created or swapped into the slot since the fork
     * instant, or the save is done with the dict): nothing of the fork
     * instant in it, a plain access. */
    if (!d || d != hybsnapTableDict(sv, s, didx)) return 0;
    if (hybsnapDictStateOf(d) >= HYBSNAP_DICT_SCANNED) return 0;   /* the thread is finished with it */
    /* Every access runs inside a section, reads included (a find may step a
     * rehash): opening one caps the thread, and the cap pauses any dict the
     * thread may be reading or may enter before the section ends. */
    hybsnapSectionOpen();
    /* The state after the cap: the thread may have taken the dict while it
     * ran free. A write to a dict the thread has not reached attaches it
     * without pausing it. */
    hybsnapDictState st = hybsnapDictStateOf(d);
    if (st >= HYBSNAP_DICT_SCANNED) return 0;
    int pause = (st == HYBSNAP_DICT_SCANNING);
    if (!write && !pause) return 0;   /* a read of a dict the thread is not reading */
    return hybsnapScanAttach(sv, s, didx, d, pause);
}

/* Freeze one store: every dict non-empty now becomes the save's (a reference,
 * its state set to PENDING, its pointer in the save's table). The thread walks
 * that table, never the live slot table. A dict empty now, or allocated later, holds nothing of
 * the fork instant: the guard leaves it alone (an empty store is never scanned
 * nor guarded). */
static void hybsnapScanFreezeStore(hybsnapSave *sv, int s) {
    hybsnapScanStore *st = &sv->store[s];
    kvstore *kvs = st->kvs;
    if (kvstoreSize(kvs) == 0) return;
    int n = st->num_dicts;
    st->dicts = zcalloc(sizeof(dict *) * n);
    /* Every dict, or only those of the slot ranges, less the skipped ones: a
     * dict left out is not ours, a plain dict throughout. */
    const slotRangeArray *sr = sv->slot_ranges;
    int nr = sr ? sr->num_ranges : 1;
    for (int r = 0; r < nr; r++) {
        int first = sr ? sr->ranges[r].start : 0;
        int last = sr ? sr->ranges[r].end : n - 1;
        serverAssert(last < n);
        for (int didx = first; didx <= last; didx++) {
            dict *d = kvstoreGetDict(kvs, didx);
            if (!d || dictSize(d) == 0) continue;
            if (sv->trim_slots && (sv->trim_slots[didx >> 3] & (1u << (didx & 7)))) {
                sv->keys_skipped += dictSize(d);
                continue;
            }
            kvstoreDictRetain(kvs, didx);
            hybsnapStateStore(d, HYBSNAP_DICT_PENDING);
            st->dicts[didx] = d;
            st->nrefs++;
        }
    }
    sv->dicts_total += st->nrefs;
    sv->hooks.guard = hybsnapHookGuard;
    st->guard.user = sv->hooks_priv ? sv->hooks_priv[s] : NULL;
    kvstoreSetSnapshotHooks(kvs, &sv->hooks, &st->guard);
    st->frozen = 1;
}

/* The store's last dict completed: the guard comes off now, not at release,
 * because the caller of an abort (FLUSHALL, SWAPDB, DEBUG RELOAD) frees or
 * replaces the store right after, before hybsnapScanRelease() runs. */
static void hybsnapScanStoreDone(hybsnapSave *sv, int s) {
    hybsnapScanStore *st = &sv->store[s];
    if (!st->frozen) return;
    serverAssert(st->nrefs == 0);
    kvstoreSetSnapshotHooks(st->kvs, NULL, NULL);
    st->frozen = 0;
    hybsnapSaveStoreDone(sv, s);
}


/* Chain-walk callback on the scan thread: decode the entry and dispatch,
 * unless the key's epoch says the main thread emitted it ahead of the thread
 * or it was born after the fork instant (the stamp was written before hi
 * passed the bucket: the acquire of hi orders it before this read). */
static void hybsnapScanEntryCb(void *privdata, const dictEntry *de, dictEntry **plink) {
    UNUSED(plink);
    struct hybsnapScanEntryArgs *a = privdata;
    kvobj *kv = dictGetKV(de);
    if (a->sv->skip_stamped && kvobjGetEpoch(kv) >= a->sv->epoch) {
        atomicIncr(a->sv->keys_stamped, 1);
        return;
    }
    atomicIncr(a->sv->keys_dispatched, 1);
    if (a->sv->test_dispatch) a->sv->test_dispatch(a->sv->test_priv, a->s, a->didx, kv);
    else hybsnapSaveDispatch(a->sv, a->s, a->didx, kv);
}

static inline int hybsnapScanAborted(hybsnapSave *sv) {
    int v;
    atomicGet(sv->stop, v);
    return v;
}

/* Scan thread: the value allocation to prefetch for a key the walk gets to
 * soon, a raw string's ('ptr' exists only for encodings with a separate
 * allocation). Not instrumented for TSan, as kvobjEpochPtr(): the main thread
 * may drop a reference to the kvobj meanwhile, which rewrites the header word
 * with only refcount changed. */
REDIS_NO_SANITIZE("thread")
static void *hybsnapScanPrefetchValue(const dictEntry *de) {
    kvobj *kv = dictGetKV(de);
    return (kv->type == OBJ_STRING && kv->encoding == OBJ_ENCODING_RAW) ? kv->ptr : NULL;
}

/* Scan thread: read one frozen dict, bucket by bucket, each announced with
 * its prefetch lookahead and kept below hi (hybsnapScanReach). Returns 1 if aborted. */
static int hybsnapScanWalkDict(hybsnapSave *sv, int s, int didx, dict *d, unsigned long *since_done) {
    struct hybsnapScanEntryArgs a = { sv, s, didx };
    uint64_t ord = hybsnapOrd(sv, s, didx);
    /* The layout: hi past it means the main thread paused the dict first
     * (hybsnapWindowAdvance), and with no limit no section is open. */
    uint64_t lp = HYBSNAP_POS(ord, 0, 0);
    if (!hybsnapScanReach(sv, lp, lp + 1)) return 1;
    /* Stable: rehashing is paused, and a held dict grows a table 1 only once
     * lo is past lp (hybsnapDictPausedExpandAllowed), so after this read. */
    int rehashing = dictIsRehashing(d);
    hybsnapScanSetLo(lp + 1);
    for (int t = 0; t < (rehashing ? 2 : 1); t++) {
        unsigned long size = DICTHT_SIZE(d->ht_size_exp[t]);
        /* Not reachable: a table this size does not fit the arena, and a full
         * arena sends every new save to the classic child. */
        serverAssert(size < (1UL << HYBSNAP_POS_IDX_BITS));
        uint64_t base = HYBSNAP_POS(ord, 1 + t, 0);
        /* Buckets of table 0 below rehashidx were moved to table 1 already. */
        unsigned long first = (t == 0 && rehashing) ? (unsigned long)d->rehashidx : 0;
        for (unsigned long i = first; i < size; i++) {
            /* Bucket i is announced with the buckets its prefetch reads: the
             * thread reads no bucket at or beyond claim, nor at or beyond hi (the
             * main thread may be writing those, emitted ahead and then in place). */
            unsigned long ahead = i + 1 + HYBSNAP_SCAN_LOOKAHEAD;
            if (ahead > size) ahead = size;
            uint64_t end = hybsnapScanReach(sv, base + i, base + ahead);
            if (!end) return 1;
            unsigned long lim = (unsigned long)(end - base);   /* buckets below lim may be read */
            /* The first touch of each key's header is a cache miss: have the
             * entries of the next buckets on their way, then their values and
             * child buckets (dictWalkPrefetchAhead, which does not reach the
             * first buckets of the table). */
            if (i == first) {
                for (unsigned long k = i; k < i + HYBSNAP_SCAN_LOOKAHEAD && k < lim; k++)
                    dictWalkPrefetchBucket(d, t, k);
            }
            dictWalkPrefetchAhead(d, t, i, lim, hybsnapScanPrefetchValue);
            dictWalkBucketRange(d, t, i, i + 1, hybsnapScanEntryCb, &a);
            hybsnapScanSetLo(base + i + 1);
            if (unlikely(sv->pause_due)) hybsnapScanPause(sv, base + i + 1);   /* blocks here, with nothing announced */
            if (hybsnapScanAborted(sv)) return 1;
            /* Forward what the main thread emitted: every W buckets, and
             * sooner once its mailbox holds HYBSNAP_MAILBOX_TAKE_BYTES. A thread
             * short of CPU needs long for W buckets of large values, and writes
             * would fill the mailbox to the retained limit meanwhile. */
            size_t mbx;
            atomicGet(sv->mailbox_bytes, mbx);
            if (++*since_done >= sv->window_buckets || mbx >= HYBSNAP_MAILBOX_TAKE_BYTES) {
                *since_done = 0;
                hybsnapScanUnclaim(sv, base + i + 1);   /* the forward may wait for the child */
                hybsnapSaveWindowDone(sv);
            }
        }
    }
    sv->scan_claimed = 0;   /* every announced bucket is read */
    return 0;
}

static void hybsnapScanPublishScanned(hybsnapSave *sv, int s, int didx, dict *d) {
    hybsnapStateStore(d, HYBSNAP_DICT_SCANNED);
    long wr;
    atomicGet(sv->ring_wr, wr);
    sv->ring[wr] = HYBSNAP_SCAN_ENC(s, didx);
    atomicSetWithSync(sv->ring_wr, wr + 1);   /* release: ring[wr] visible before wr+1 */
    triggerEventNotifier(sv->en);
}

static void *hybsnapScanThreadMain(void *arg) {
    hybsnapSave *sv = arg;
    redis_set_thread_title("hybsnap_scan");
    makeThreadKillable();
    /* Block SIGALRM so only the main thread receives the watchdog signal (as bio.c does). */
    sigset_t sigset;
    sigemptyset(&sigset);
    sigaddset(&sigset, SIGALRM);
    int sigerr = pthread_sigmask(SIG_BLOCK, &sigset, NULL);
    if (sigerr) serverLog(LL_WARNING, "Warning: can't mask SIGALRM in the hybrid snapshot scan thread: %s", strerror(sigerr));

    unsigned long since_done = 0;   /* buckets read since the last hybsnapSaveWindowDone() */
    for (int s = 0; s < sv->dbnum && !hybsnapScanAborted(sv); s++) {
        if (!sv->store[s].frozen) continue;   /* nothing of the fork instant in it (hybsnapScanFreezeStore) */
        for (int didx = 0; didx < sv->store[s].num_dicts; didx++) {
            if (hybsnapScanAborted(sv)) break;
            /* The save's own table: the fork-instant dicts, referenced,
             * whatever the store did with them since. */
            dict *d = hybsnapTableDict(sv, s, didx);
            if (!d) continue;
            atomicIncr(sv->dicts_scanned, 1);
            /* Take the dict before announcing its layout: a cap that finds the
             * thread on the dict sees SCANNING and pauses it, as does any
             * access of the dict from then on (guard). */
            hybsnapScanTakeDict(d);
            if (hybsnapScanWalkDict(sv, s, didx, d, &since_done))
                break;   /* Aborted: leave the dict SCANNING; hybsnapScanAbort() completes it. */
            hybsnapScanPublishScanned(sv, s, didx, d);
            if (since_done) {
                since_done = 0;
                hybsnapSaveWindowDone(sv);
            }
        }
    }
    /* Past every position: from here on the main thread may write every
     * bucket. Once the section that may still be emitting has closed,
     * everything the main thread produced is in the queue: drain it before
     * the end marker. */
    __atomic_store_n(&hybsnap_claim, sv->pos_end, __ATOMIC_SEQ_CST);
    __atomic_store_n(&hybsnap_lo, sv->pos_end, __ATOMIC_SEQ_CST);
    sv->scan_claimed = 0;   /* also on an abort: a main thread waiting for a bucket sees lo past it */
    hybsnapScanQuiesce(sv);
    hybsnapSaveWindowDone(sv);
    hybsnapSaveThreadDone(sv, hybsnapScanAborted(sv));
    atomicSetWithSync(sv->finished, 1);
    triggerEventNotifier(sv->en);
    return NULL;
}

/* Main thread. Freeze every store: from here on the dicts are the fork-instant
 * keyspace and every write to one goes through the guard first. Nothing else
 * may run on the main thread between this call and the fork of the writer
 * child. One pass per non-empty store: a reference and a pointer per
 * fork-instant dict, nothing allocated per dict. */
static void hybsnapScanFreeze(hybsnapSave *sv) {
    serverAssert(!sv->started && !sv->frozen_all);
    hybsnapWindowReset(NULL);   /* no thread yet: drop the positions of a previous save */
    hybsnapEpochBegin(sv);
    for (int s = 0; s < sv->dbnum; s++) hybsnapScanFreezeStore(sv, s);
    sv->slot_ranges = NULL;   /* borrowed: never read past the freeze */
    sv->ring = zmalloc(sizeof(uint64_t) * (sv->dicts_total ? sv->dicts_total : 1));
    sv->frozen_all = 1;
}

/* Main thread. Spawn the scan thread over an already frozen keyspace. */
static int hybsnapScanStartThread(hybsnapSave *sv) {
    serverAssert(!sv->started && sv->frozen_all);
    hybsnapWindowReset(sv);
    uint64_t v;
    atomicGet(hybsnap_section_seq, v);
    if (v & 1) hybsnapWindowCap(sv);   /* started from inside a section: the thread begins capped */
    if (pthread_create(&sv->tid, NULL, hybsnapScanThreadMain, sv) != 0) {
        serverLog(LL_WARNING, "hybsnapScanStartThread: pthread_create failed: %s", strerror(errno));
        hybsnapWindowReset(NULL);
        return C_ERR;
    }
    sv->started = 1;
    return C_OK;
}

/* Thread-side request to stop (e.g. the channel to the child broke). */
static inline void hybsnapScanRequestAbort(hybsnapSave *sv) {
    atomicSetWithSync(sv->stop, 1);
}

/* Owner thread: the save is finished with the dict (its scan completed or
 * the save was aborted): the layout is unpaused and the dict detached. It may have left its
 * store meanwhile: the state follows the dict, so this works wherever it is. */
static void hybsnapScanStateRelease(dict *d) {
    hybsnapDictLayout *sn = hybsnapMeta(d)->snapshot_priv;
    if (sn) {
        if (sn->paused) {
            dictResumeRehashing(d);
            dictResumeAutoResize(d);
        }
        __atomic_store_n(&hybsnapMeta(d)->snapshot_priv, NULL, __ATOMIC_RELEASE);
        zfree(sn);
    }
    kvstoreDictSnapshotDetach(d);
}

/* Main thread: finish one dict (resume the layout, detach it, dict-done
 * hook, publish DONE). */
static void hybsnapScanCompleteDict(hybsnapSave *sv, int s, int didx, int aborted) {
    /* The thread no longer reads this dict: it is unfrozen, and the save's
     * reference goes. */
    dict *d = hybsnapTableDict(sv, s, didx);
    serverAssert(d != NULL);
    /* DONE first: the code below asks the store whether the dict may be
     * freed, through the public kvstore entry points, i.e. through the guard. An aborted dict is still SCANNING at
     * this point, and the guard would attach it again, with fresh state, as a
     * table dict in that state, which this completion would then leave
     * behind for the dict's eventual free to trip over (seen with the slot
     * snapshot's fail-point aborts). With DONE published the guard declines. */
    hybsnapStateStore(d, HYBSNAP_DICT_DONE);
    hybsnapScanStateRelease(d);
    if (sv->test_dict_done) sv->test_dict_done(sv->test_priv, s, didx, aborted);
    __atomic_store_n(&sv->store[s].dicts[didx], NULL, __ATOMIC_RELAXED);
    kvstoreDictRelease(d);
    kvstoreFreeDictIfNeeded(sv->store[s].kvs, didx);   /* emptied under the save: its store kept it until now */
    sv->store[s].nrefs--;
    sv->dicts_done++;
    if (sv->store[s].nrefs == 0) hybsnapScanStoreDone(sv, s);
}

/* Main thread. Handles dicts the thread finished since the last call: for
 * each, unfreezes the dict and publishes DONE. Returns the
 * number of dicts completed. Also to be called once after
 * hybsnapScanIsFinished() to drain the tail. */
static int hybsnapScanHandleCompletions(hybsnapSave *sv) {
    int n = 0;
    long wr;
    atomicGetWithSync(sv->ring_wr, wr);   /* acquire */
    while (sv->ring_rd < wr) {
        uint64_t v = sv->ring[sv->ring_rd++];
        hybsnapScanCompleteDict(sv, HYBSNAP_SCAN_DEC_STORE(v), HYBSNAP_SCAN_DEC_DIDX(v), 0);
        n++;
    }
    return n;
}

/* Main thread, the thread joined or never started: complete what the save
 * still holds as aborted (every remaining entry of the save's table, the
 * dict the thread was reading among them: a pointer per slot), then every
 * store. Every dict is DONE after this. */
static void hybsnapScanFinishAll(hybsnapSave *sv) {
    for (int s = 0; s < sv->dbnum; s++) {
        hybsnapScanStore *st = &sv->store[s];
        if (!st->frozen) continue;
        for (int didx = 0; st->nrefs > 0 && didx < st->num_dicts; didx++)
            if (st->dicts[didx]) hybsnapScanCompleteDict(sv, s, didx, 1);
        hybsnapScanStoreDone(sv, s);   /* a no-op when the last completion did it */
    }
    sv->ended = 1;
}

static int hybsnapScanIsFinished(hybsnapSave *sv) {
    int v;
    atomicGetWithSync(sv->finished, v);
    return v;
}

static void hybsnapScanJoin(hybsnapSave *sv) {
    if (sv->started && !sv->joined) {
        pthread_join(sv->tid, NULL);
        sv->joined = 1;
        if (hybsnap_live == sv) hybsnap_live = NULL;   /* lo stays where the thread left it */
    }
}

/* Main thread. Asks the thread to stop (it stops within one cursor step),
 * joins it, completes fully-scanned dicts normally and every other
 * dict with aborted=1, unfreezing all dicts. */
static void hybsnapScanAbort(hybsnapSave *sv) {
    if (!sv->started) {
        /* Frozen but no thread (fork failure path): unfreeze everything. */
        if (sv->frozen_all) hybsnapScanFinishAll(sv);
        return;
    }
    atomicSetWithSync(sv->stop, 1);
    /* A thread waiting for the child to read its pipes returns at once (hybsnapOutDrain). */
    if (sv->wake) triggerEventNotifier(sv->wake);
    monotime t;
    elapsedStart(&t);
    hybsnapScanJoin(sv);
    hybsnap_abort.join_us = (int64_t)elapsedUs(t);
    hybsnap_abort.wakeups += sv->woke;
    /* Fully scanned dicts complete normally. */
    hybsnapScanHandleCompletions(sv);
    /* Everything else was interrupted. */
    hybsnapScanFinishAll(sv);
}

/* Main thread. Joins the thread if still running (does not abort it: call
 * hybsnapScanAbort() first if the scan may be in progress) and frees the scan's
 * tables. Every dict must be DONE by then unless the thread was never started. */
static void hybsnapScanRelease(hybsnapSave *sv) {
    if (sv->store == NULL) return;   /* hybsnapScanInit() never ran */
    hybsnapScanJoin(sv);
    if (sv->started) {
        hybsnapScanWindowStats(sv, &hybsnap_last_window.stalls, &hybsnap_last_window.stall_us);
        hybsnapScanWaitStats(sv, &hybsnap_last_wait.pauses, &hybsnap_last_wait.over_max);
    }
    if (sv->started) {
        /* Drain the tail, then complete the dicts the thread left unfinished (it
         * stopped early on a broken channel) so no dict stays frozen. */
        hybsnapScanHandleCompletions(sv);
        hybsnapScanFinishAll(sv);
    }
    for (int s = 0; s < sv->dbnum; s++)
        serverAssert(!sv->store[s].frozen);   /* every dict completed: the guard is already off */
    for (int s = 0; s < sv->dbnum; s++) zfree(sv->store[s].dicts);
    zfree(sv->store);
    sv->store = NULL;
    zfree(sv->ring);
    freeEventNotifier(sv->en);
    if (sv->wake) freeEventNotifier(sv->wake);
}

/* Readable fd that becomes ready whenever a dict completes or the thread
 * exits; register hybsnapScanAeHandler() on it with AE_READABLE and the save as
 * client data. -1 if unavailable. */
static int hybsnapScanReadEventFd(hybsnapSave *sv) {
    return sv->en ? getReadEventFd(sv->en) : -1;
}

extern int ProcessingEventsWhileBlocked;   /* networking.c */
static void hybsnapScanAeHandler(struct aeEventLoop *el, int fd, void *privdata, int mask) {
    UNUSED(el);
    UNUSED(fd);
    UNUSED(mask);
    hybsnapSave *sv = privdata;
    /* Inside a command that lets the event loop run (a busy script,
     * RM_Yield): completing a dict unfreezes it (its layout may move again,
     * an emptied dict is freed) under a command that may hold a link into it.
     * The notifier is left unread, so this fires again from the
     * event loop proper, where no command is running. */
    if (ProcessingEventsWhileBlocked) return;
    handleEventNotifier(sv->en);
    hybsnapScanHandleCompletions(sv);
}

/* Progress for INFO / tests: dicts allocated at freeze in the scanned
 * stores, dicts the thread passed, dicts finished (completed or skipped). */
static void hybsnapScanProgress(hybsnapSave *sv, long *dicts_total, long *dicts_scanned,
                      long *dicts_done, int64_t *keys_dispatched)
{
    if (dicts_total) *dicts_total = sv->dicts_total;
    if (dicts_scanned) atomicGet(sv->dicts_scanned, *dicts_scanned);
    if (dicts_done) *dicts_done = sv->dicts_done;
    if (keys_dispatched) atomicGet(sv->keys_dispatched, *keys_dispatched);
}

/* ============================================================================
 * Hybrid snapshot: orchestration, channel, child writer
 * ============================================================================
 *
 * Fork-instant sequence (main thread, nothing interleaves):
 *   1. capture per-db (and per-slot) key/expire counts for RESIZEDB/SLOT_INFO
 *   2. hybsnapScanFreeze(): one reference and the PENDING state per non-empty
 *      keyspace dict, a guard on every store; nothing is paused and nothing
 *      is allocated per dict yet (dicts attach on demand, at the first
 *      write that needs it); the save's epoch is taken
 *   3. redisFork(): the child inherits the HYBSNAP_FORK values (copy-on-write)
 *      but none of the DONTFORK memory (headers, NOFORK values, tables)
 *   4. hybsnapScanStartThread(): the scan thread walks the save's table of
 *      fork-instant dicts below hi and streams records to the child
 *
 * Two pipes to the child. The record channel carries BUFFER messages: 64 KB
 * staging buffers of pre-encoded records, produced by the scan thread and by
 * the main thread's emit-ahead (forwarded by the thread every W buckets, or
 * sooner once the mailbox holds 1 MB, and at the end of each dict, in order). The header channel carries one KVOBJ message per
 * HYBSNAP_FORK key (a copy of the kvobj header; the child follows the value
 * pointer into its own snapshot), then END with both channels' message
 * counts.
 *
 * The child owns the output: RDB header, SELECTDB on a db change (or SELECT
 * in AOF command form), RESIZEDB/SLOT_INFO once per db, records, footer, fsync,
 * rename; or the replica sockets for a diskless sync. Completion and abort
 * both flow through the classic child machinery (checkChildrenDone -> the done
 * handler -> hybsnapOnChildEnd).
 */

static size_t hybsnap_last_retained_peak = 0;
static size_t hybsnap_last_queued_peak = 0;
static int64_t hybsnap_last_inplace_writes = 0;

static int64_t hybsnapSaveInplaceWrites(void) { return hybsnap_save ? hybsnap_save->inplace_writes : 0; }
static int64_t hybsnapSaveLastInplaceWrites(void) { return hybsnap_last_inplace_writes; }

int hybsnapIsEnabled(void) { return server.hybrid_snapshot; }

int hybsnapSaveIsInProgress(void) {
    return hybsnap_save != NULL && !hybsnap_save->aborted;
}

static size_t hybsnapSaveLastRetainedPeak(void) { return hybsnap_last_retained_peak; }

/* Main-thread emission (emit-ahead): bytes queued for the scan thread to
 * forward to the child (main-thread queue plus the thread's outbound queue),
 * and the peak of the two over the last save. */
/* What the running save holds in the parent that the classic child would hold
 * in its own process, for the eviction calculation (evict.c): the records
 * queued for the child, the buffers records are staged in on both threads
 * (with the pool of drained ones), and the fixed bookkeeping (the
 * per-slot size tables, the dict tables, the completion ring). Memory the
 * save holds for its duration and releases, not the dataset's: counting it
 * would evict keys during every save on an instance near its limit. */
size_t hybsnapSaveOverheadBytes(void) {
    hybsnapSave *sv = hybsnap_save;
    if (!sv) return 0;
    size_t bytes = hybsnapSaveQueuedBytes() + hybsnapScanTableBytes(sv);
    size_t idle, mstage;
    atomicGet(sv->idle_bytes, idle);
    atomicGet(sv->mstage_bytes, mstage);
    bytes += idle + mstage + sdsalloc(sv->mscratch);   /* mscratch is this thread's */
    bytes += (size_t)sv->dbnum * sizeof(hybsnapDbSizes);
    for (int j = 0; j < sv->dbnum; j++)
        bytes += (size_t)sv->sizes[j].nslots * 2 * sizeof(uint64_t);
    return bytes;
}

static size_t hybsnapSaveQueuedBytes(void) {
    if (!hybsnap_save) return 0;
    size_t n, o;
    atomicGet(hybsnap_save->mailbox_bytes, n);
    atomicGet(hybsnap_save->oq_bytes, o);
    return n + o;
}
static size_t hybsnapSaveLastQueuedPeak(void) { return hybsnap_last_queued_peak; }
static int64_t hybsnapSaveKeysStamped(void) { int64_t n = 0; if (hybsnap_save) atomicGet(hybsnap_save->keys_stamped, n); return n; }
static int64_t hybsnapSaveMainKeys(void) { int64_t n = 0; if (hybsnap_save) atomicGet(hybsnap_save->main_keys, n); return n; }


/* ---- INFO, DEBUG and the crash report (server.c, debug.c call these) ---- */

/* INFO memory: the arena's allocator statistics (sampled by cron next to the
 * default arena's) and its fork visibility. */
sds hybsnapInfoMemory(sds info) {
    return sdscatprintf(info, FMTARGS(
        "allocator_allocated_hybrid_arena:%zu\r\n", server.cron_malloc_stats.hybrid_arena_allocated,
        "allocator_active_hybrid_arena:%zu\r\n", server.cron_malloc_stats.hybrid_arena_active,
        "allocator_resident_hybrid_arena:%zu\r\n", server.cron_malloc_stats.hybrid_arena_resident,
        "allocator_frag_bytes_hybrid_arena:%zu\r\n", server.cron_malloc_stats.hybrid_arena_frag_smallbins_bytes,
        "hybrid_snapshot_arena_available:%d\r\n", hybsnapArenaExists(),
        "hybrid_snapshot_arena_forkable:%d\r\n", hybsnapArenaIsForkable(),
        "hybrid_snapshot_arena_full:%d\r\n", zmalloc_hybrid_arena_is_full()));
}

/* current_save_keys_processed during a hybrid save: the child sees only the
 * HYBSNAP_FORK keys, so the figure is what the scan thread and the main thread
 * dispatched so far; 'classic' otherwise. */
size_t hybsnapSaveKeysProcessed(size_t classic) {
    if (!hybsnapSaveIsInProgress()) return classic;
    long dicts_total, dicts_done;
    int64_t keys_nofork, keys_fork, bytes_sent;
    hybsnapSaveProgress(&dicts_total, &dicts_done, &keys_nofork, &keys_fork, &bytes_sent);
    return (size_t)(keys_nofork + keys_fork + hybsnapSaveMainKeys());
}

/* INFO persistence: what an operator watches. The running save's progress,
 * the memory it holds with the last save's peaks, and the counters across
 * saves. The diagnostic counters are DEBUG HYBRID-SNAPSHOT STATS. */
sds hybsnapInfoPersistence(sds info) {
    long dicts_total = 0, dicts_done = 0;
    int64_t keys_nofork = 0, keys_fork = 0, bytes_sent = 0;
    hybsnapSaveProgress(&dicts_total, &dicts_done, &keys_nofork, &keys_fork, &bytes_sent);
    return sdscatprintf(info, FMTARGS(
        "hybrid_snapshot_save_in_progress:%d\r\n", hybsnapSaveIsInProgress(),
        "hybrid_snapshot_save_dicts_total:%ld\r\n", dicts_total,
        "hybrid_snapshot_save_dicts_done:%ld\r\n", dicts_done,
        "hybrid_snapshot_save_keys_nofork:%" PRId64 "\r\n", keys_nofork,
        "hybrid_snapshot_save_keys_fork:%" PRId64 "\r\n", keys_fork,
        "hybrid_snapshot_last_save_retained_peak:%zu\r\n", hybsnapSaveLastRetainedPeak(),
        "hybrid_snapshot_save_queued_bytes:%zu\r\n", hybsnapSaveQueuedBytes(),
        "hybrid_snapshot_last_save_queued_peak:%zu\r\n", hybsnapSaveLastQueuedPeak(),
        "hybrid_snapshot_retained_limit_aborts:%lld\r\n", server.stat_hybsnap_retained_limit_aborts,
        "hybrid_snapshot_retained_limit_fallbacks:%lld\r\n", server.stat_hybsnap_retained_limit_fallbacks,
        "hybrid_snapshot_saves:%lld\r\n", server.stat_hybsnap_saves,
        "hybrid_snapshot_blocked_by:%s\r\n", moduleHybridSnapshotBlockedBy()));
}

/* DEBUG HYBRID-SNAPSHOT STATS: the diagnostic counters of the running or last
 * save (window, sections, main-thread work) and across saves, in
 * INFO's "name:value" form. For tests and benchmarks, not a stable interface. */
static sds hybsnapDebugStats(sds info) {
    long dicts_total = 0, dicts_done = 0;
    int64_t keys_nofork = 0, keys_fork = 0, bytes_sent = 0;
    hybsnapSaveProgress(&dicts_total, &dicts_done, &keys_nofork, &keys_fork, &bytes_sent);
    int64_t stalls, stall_us, pauses;
    size_t over_max;
    hybsnapScanWindowStats(hybsnap_save ? hybsnap_save : NULL, &stalls, &stall_us);
    hybsnapScanWaitStats(hybsnap_save ? hybsnap_save : NULL, &pauses, &over_max);
    info = sdscatprintf(info, FMTARGS(
        "hybrid_snapshot_abort_wakeups:%" PRId64 "\r\n", hybsnap_abort.wakeups,
        "hybrid_snapshot_last_abort_join_us:%" PRId64 "\r\n", hybsnap_abort.join_us,
        "hybrid_snapshot_save_window_pullbacks:%" PRId64 "\r\n", hybsnap_yield.pullbacks,
        "hybrid_snapshot_save_window_waits:%" PRId64 "\r\n", hybsnap_yield.waits,
        "hybrid_snapshot_save_window_waits_ahead:%" PRId64 "\r\n", hybsnap_yield.waits_ahead,
        "hybrid_snapshot_save_window_wait_us:%" PRId64 "\r\n", hybsnap_yield.wait_ns / 1000,
        "hybrid_snapshot_save_window_wait_max_us:%" PRId64 "\r\n", hybsnap_yield.wait_max_ns / 1000,
        "hybrid_snapshot_save_window_waits_lt_1us:%" PRId64 "\r\n", hybsnap_yield.hist[0],
        "hybrid_snapshot_save_window_waits_lt_10us:%" PRId64 "\r\n", hybsnap_yield.hist[1],
        "hybrid_snapshot_save_window_waits_lt_100us:%" PRId64 "\r\n", hybsnap_yield.hist[2],
        "hybrid_snapshot_save_window_waits_lt_1ms:%" PRId64 "\r\n", hybsnap_yield.hist[3],
        "hybrid_snapshot_save_window_waits_ge_1ms:%" PRId64 "\r\n", hybsnap_yield.hist[4],
        "hybrid_snapshot_save_scan_pauses:%" PRId64 "\r\n", pauses,
        "hybrid_snapshot_save_scan_queue_over_max:%zu\r\n", over_max));
    return sdscatprintf(info, FMTARGS(
        "hybrid_snapshot_save_bytes_sent:%" PRId64 "\r\n", bytes_sent,
        "hybrid_snapshot_save_scan_stalls:%" PRId64 "\r\n", stalls,
        "hybrid_snapshot_save_scan_stall_ms:%" PRId64 "\r\n", stall_us / 1000,
        "hybrid_snapshot_save_scan_stall_us:%" PRId64 "\r\n", stall_us,
        "hybrid_snapshot_save_sections:%" PRId64 "\r\n", hybsnap_sec.sections,
        "hybrid_snapshot_save_section_open_ms:%" PRId64 "\r\n", hybsnap_sec.open_us / 1000,
        "hybrid_snapshot_save_section_max_us:%" PRId64 "\r\n", hybsnap_sec.max_us,
        "hybrid_snapshot_save_section_buckets:%" PRId64 "\r\n", hybsnap_sec.buckets,
        "hybrid_snapshot_save_section_crossed:%" PRId64 "\r\n", hybsnap_sec.crossed,
        "hybrid_snapshot_save_main_keys:%" PRId64 "\r\n", hybsnapSaveMainKeys(),
        "hybrid_snapshot_save_scan_stamped_keys:%" PRId64 "\r\n", hybsnapSaveKeysStamped(),
        "hybrid_snapshot_save_inplace_writes:%" PRId64 "\r\n", hybsnapSaveInplaceWrites(),
        "hybrid_snapshot_last_save_inplace_writes:%" PRId64 "\r\n", hybsnapSaveLastInplaceWrites(),
        "hybrid_snapshot_inplace_writes_total:%lld\r\n", server.stat_hybsnap_inplace_writes,
        "hybrid_snapshot_arena_va_reserved:%zu\r\n", hybsnapArenaVaReserved(),
        "hybrid_snapshot_arena_va_used:%zu\r\n", hybsnapArenaVaUsed()));
}

/* The INFO sections a crash report may generate inside a child forked without
 * the keyspace (the hybrid save child, a REDISMODULE_FORK_NO_KEYSPACE module
 * fork: memory, keyspace, keysizes and hotkeys would fault); NULL in every
 * other process, meaning "all". */
const char *const *hybsnapCrashReportInfoSections(void) {
    static const char *const keep[] = {"server", "clients", "persistence", "stats", "replication", "threads",
                                       "cpu", "module_list", "errorstats", "cluster", NULL};
    return hybsnapIsChildNoKeyspace() ? keep : NULL;
}

static redisDb *hybsnapDebugDbArg(client *c) {
    if (c->argc == 3) return c->db;
    long long dbid;   /* getLongLongFromObjectOrReply */
    if (getLongLongFromObjectOrReply(c, c->argv[3], &dbid, NULL) != C_OK) return NULL;
    if (dbid < 0 || dbid >= server.dbnum) {
        addReplyError(c, "Out of range database");
        return NULL;
    }
    return &server.db[dbid];
}

/* DEBUG HYBRID-SNAPSHOT PLACEMENT [dbid] | DRIFT [dbid] | WINDOW-BUCKETS [n] | ARENA-LIMIT bytes | STATS.
 * Returns 1 when the command was DEBUG HYBRID-SNAPSHOT (and replied), 0 otherwise. */
int hybsnapDebugCommand(client *c) {
    if (strcasecmp(c->argv[1]->ptr, "hybrid-snapshot")) return 0;
    if (c->argc != 3 && c->argc != 4) {
        addReplyErrorObject(c, shared.syntaxerr);
        return 1;
    }
    const char *sub = c->argv[2]->ptr;
    if (!strcasecmp(sub, "stats") && c->argc == 3) {
        sds stats = hybsnapDebugStats(sdsempty());
        addReplyVerbatim(c, stats, sdslen(stats), "txt");
        sdsfree(stats);
        return 1;
    }
    if (!strcasecmp(sub, "placement")) {
        redisDb *db = hybsnapDebugDbArg(c);
        if (!db) return 1;
        hybsnapPlacementStats st;
        hybsnapPlacementScan(db, &st);
        addReplyMapLen(c, 11);
        addReplyBulkCString(c, "keys"); addReplyLongLong(c, st.keys);
        addReplyBulkCString(c, "dict_tables_in_arena"); addReplyLongLong(c, st.dict_tables_in_arena);
        addReplyBulkCString(c, "dict_tables_outside"); addReplyLongLong(c, st.dict_tables_outside);
        addReplyBulkCString(c, "arena_available"); addReplyLongLong(c, hybsnapArenaExists());
        addReplyBulkCString(c, "headers_in_arena"); addReplyLongLong(c, st.headers_in_arena);
        addReplyBulkCString(c, "headers_outside"); addReplyLongLong(c, st.headers_outside);
        addReplyBulkCString(c, "class_nofork"); addReplyLongLong(c, st.class_nofork);
        addReplyBulkCString(c, "class_fork"); addReplyLongLong(c, st.class_fork);
        addReplyBulkCString(c, "drift_nofork_outside"); addReplyLongLong(c, st.drift_nofork_outside);
        addReplyBulkCString(c, "drift_fork_inside"); addReplyLongLong(c, st.drift_fork_inside);
        addReplyBulkCString(c, "violations"); addReplyLongLong(c, st.violations);
        return 1;
    }
    if (!strcasecmp(sub, "drift")) {
        redisDb *db = hybsnapDebugDbArg(c);
        if (db) hybsnapPlacementDriftReply(c, db, 50);
        return 1;
    }
    if (!strcasecmp(sub, "arena-limit") && c->argc == 4) {
        long long n;
        if (getLongLongFromObjectOrReply(c, c->argv[3], &n, NULL) != C_OK) return 1;
        if (n <= 0 || !hybsnapArenaExists()) {
            addReplyError(c, "Out of range, or no hybrid arena");
            return 1;
        }
        zmalloc_hybrid_arena_set_va_limit((size_t)n);
        addReply(c, shared.ok);
        return 1;
    }
    if (!strcasecmp(sub, "window-buckets")) {
        if (c->argc == 4) {
            long long n;   /* getLongLongFromObjectOrReply */
            if (getLongLongFromObjectOrReply(c, c->argv[3], &n, NULL) != C_OK) return 1;
            if (n < 1 || n > HYBSNAP_WINDOW_BUCKETS_MAX) {
                addReplyError(c, "Out of range");
                return 1;
            }
            hybsnapSetWindowBuckets((unsigned long)n);
        }
        addReplyLongLong(c, (int64_t)hybsnapGetWindowBuckets());
        return 1;
    }
    addReplyErrorObject(c, shared.syntaxerr);
    return 1;
}

/* ---- Bucket position and main-thread emission (emit-ahead) ---- */

/* Main thread, inside a write section: where the thread is relative to
 * bucket (table, idx) of dict d of slot (s, didx). Below lo it has read the
 * bucket; at or above hi it cannot reach it before the main thread raises hi;
 * in between it may be reading it. A dict the save holds but has not paused
 * is beyond hi as a whole. For an inside bucket and a non-NULL 'pos', *pos is
 * its scan position. */
static hybsnapBucketZone hybsnapBucketPosition(hybsnapSave *sv, int s, int didx, dict *d, int table, unsigned long idx, uint64_t *pos) {
    hybsnapDictState st = hybsnapScanDictStateMain(sv, s, didx, d);
    if (st >= HYBSNAP_DICT_SCANNED) return HYBSNAP_ZONE_BEHIND;
    if (st == HYBSNAP_DICT_PENDING && !hybsnapDictPaused(d)) return HYBSNAP_ZONE_AHEAD;
    if (table == 1 && !hybsnapLayoutRehashing(d)) return HYBSNAP_ZONE_BEHIND;   /* made since the pause: not the save's */
    uint64_t base = HYBSNAP_POS(hybsnapOrd(sv, s, didx), 1 + table, 0);
    uint64_t p = base + idx;
    if (p < hybsnapPosLoLoad()) return HYBSNAP_ZONE_BEHIND;
    if (p >= hybsnapPosHiOwn()) return HYBSNAP_ZONE_AHEAD;
    if (pos) *pos = p;
    return HYBSNAP_ZONE_INSIDE;
}

/* A message buffer holding only the header space; the payload is appended
 * and the header filled in when the message is handed over. */
static sds hybsnapMsgNew(size_t payload) {
    sds m = sdsMakeRoomForNonGreedy(sdsempty(), sizeof(hybsnapMsgHdr) + payload);
    sdsIncrLen(m, sizeof(hybsnapMsgHdr));
    return m;
}

/* mailbox_lock held: complete message 'm' (header space + payload) and queue it as
 * it will go on the pipe, without another copy. */
static void hybsnapSaveMailboxPushLocked(hybsnapSave *sv, uint32_t type, int dbid, int slot, sds m, uint32_t robj_off, uint64_t src_addr) {
    hybsnapMsgHdr h = { type, dbid, slot, (uint32_t)(sdslen(m) - sizeof(hybsnapMsgHdr)), robj_off, src_addr };
    memcpy(m, &h, sizeof(h));
    listAddNodeTail(sv->mailbox, m);
    atomicIncr(sv->mailbox_bytes, sdsAllocSize(m));
}

/* Main thread, mailbox_lock held: hand the partial BUFFER over as a message. */
static void hybsnapSaveMainStageFlushLocked(hybsnapSave *sv) {
    if (sdslen(sv->mstage) <= sizeof(hybsnapMsgHdr)) return;
    hybsnapSaveMailboxPushLocked(sv, HYBSNAP_MSG_BUFFER, sv->mstage_dbid, sv->mstage_slot, sv->mstage, 0, 0);
    sv->mstage = hybsnapMsgNew(0);
    atomicSet(sv->mstage_bytes, sdsalloc(sv->mstage));
}

/* One record of 'kv' in the save's format, from any producer (main thread,
 * scan thread, child): the RDB key-value pair, or for an AOF rewrite without
 * the preamble the command form rewriteAppendOnlyFileRio writes per key
 * (per-type rewriter, PEXPIREAT, BLESS, module key metadata). 0 on success. */
static int hybsnapSaveWriteRecord(hybsnapSave *sv, rio *r, kvobj *kv, int dbid) {
    robj key;
    if (sv->slots_form) return slotSnapshotSaveKeyValuePair(r, kv, dbid) == C_OK ? 0 : -1;
    initStaticStringObject(key, kvobjGetKey(kv));
    if (sv->aof_cmd_form) return rewriteObject(r, &key, kv, dbid, kvobjGetExpire(kv)) == C_OK ? 0 : -1;
    return rdbSaveKeyValuePair(r, &key, kv, kvobjGetExpire(kv), dbid) == -1 ? -1 : 0;
}

/* Main thread: serialize fork-instant key 'kv' of slot (s, didx) as it is
 * now, i.e. still at its fork-instant state (a key pending save is never
 * written in place before this). */
static void hybsnapSaveEmitKey(hybsnapSave *sv, int s, int didx, kvobj *kv) {
    hybsnapValueClass cls = hybsnapKeyClass(kv);
    if (cls == HYBSNAP_NOFORK && getModuleMetaBits(kv->metabits)) cls = HYBSNAP_FORK;
    if (cls == HYBSNAP_FORK) {
        /* The child resolves kv->ptr in its own memory: it must be forkable. */
        char *alloc = kvobjGetAllocPtr(kv);
        debugServerAssert(kv->encoding == OBJ_ENCODING_INT || kv->encoding == OBJ_ENCODING_EMBSTR ||
                          !zmalloc_in_hybrid_arena(kv->ptr));
        size_t len = zmalloc_size(alloc);
        sds copy = hybsnapMsgNew(len);
        copy = sdscatlen(copy, alloc, len);
        pthread_mutex_lock(&sv->mailbox_lock);
        hybsnapSaveMailboxPushLocked(sv, HYBSNAP_MSG_KVOBJ, s, didx, copy, (uint32_t)((char *)kv - alloc), (uint64_t)(uintptr_t)alloc);
        pthread_mutex_unlock(&sv->mailbox_lock);
    } else {
        /* The record is written to mscratch (a rio over the sds appends to
         * it) and joins the stage under the lock. */
        sdsclear(sv->mscratch);
        rio r;
        rioInitWithBuffer(&r, sv->mscratch);
        r.flags |= sv->rio_cfg;
        if (hybsnapSaveWriteRecord(sv, &r, kv, s) != 0)
            serverPanic("Hybrid snapshot: failed to serialize a key on the main thread");
        sv->mscratch = r.io.buffer.ptr;
        pthread_mutex_lock(&sv->mailbox_lock);
        if (sv->mstage_dbid != s || (sv->slots_form && sv->mstage_slot != didx)) {
            hybsnapSaveMainStageFlushLocked(sv);
            sv->mstage_dbid = s;
            sv->mstage_slot = didx;
        }
        sv->mstage = sdscatlen(sv->mstage, sv->mscratch, sdslen(sv->mscratch));
        atomicSet(sv->mstage_bytes, sdsalloc(sv->mstage));
        /* mailbox_bytes counts the stage once, when it is handed over as a
         * message (hybsnapSaveMailboxPushLocked), not per record. */
        if (sdslen(sv->mstage) - sizeof(hybsnapMsgHdr) >= HYBSNAP_STAGE_BYTES) hybsnapSaveMainStageFlushLocked(sv);
        pthread_mutex_unlock(&sv->mailbox_lock);
    }
    atomicIncr(sv->main_keys, 1);
}

/* Scan thread: rdb-key-save-delay for 'keys' fork-instant keys. The classic
 * child sleeps it per key, so a save of N keys takes N delays; here the
 * thread sleeps it for every key of the fork instant whoever produced the
 * record (itself, the child it shipped a FORK value to, or the main thread's
 * emit-ahead, which must not slow the command that triggered it, so its
 * share is slept before END), in slices so an abort or CONFIG SET
 * rdb-key-save-delay 0 is seen within 10 ms. */
static int hybsnapSaveKeyDelay(hybsnapSave *sv, int64_t keys) {
    int slept = 0;
    while (keys-- > 0 && !hybsnapScanAborted(sv)) {
        int delay;
        atomicGet(sv->key_save_delay, delay);
        if (delay <= 0) return slept;
        slept = 1;
        while (delay > 0 && !hybsnapScanAborted(sv)) {
            int slice = delay > 10000 ? 10000 : delay;
            debugDelay(slice);
            delay -= slice;
        }
    }
    return slept;
}

/* Scan thread: the delay of one key it dispatched; with buckets announced,
 * at the next bucket boundary (hybsnapScanPause). */
static void hybsnapSaveKeyDelayOne(hybsnapSave *sv) {
    if (!sv->scan_claimed) {
        hybsnapSaveKeyDelay(sv, 1);
        return;
    }
    int delay;
    atomicGet(sv->key_save_delay, delay);
    if (delay <= 0) return;
    sv->delay_owed++;
    sv->pause_due = 1;
}

/* Scan thread, every W buckets or once the mailbox holds
 * HYBSNAP_MAILBOX_TAKE_BYTES, at the end of each dict and before END: forward
 * what the main thread emitted. */
static void hybsnapSaveWindowDone(hybsnapSave *sv) {
    if (sv->test_dispatch) return;
    list *ready = sv->mailbox_ready;   /* empty: drained by the previous call */
    pthread_mutex_lock(&sv->mailbox_lock);
    hybsnapSaveMainStageFlushLocked(sv);
    sv->mailbox_ready = sv->mailbox;
    sv->mailbox = ready;
    ready = sv->mailbox_ready;
    pthread_mutex_unlock(&sv->mailbox_lock);
    if (listLength(ready)) hybsnapStageFlush(sv);   /* this thread's partial buffer first (order is free anyway) */
    listNode *ln;
    while ((ln = listFirst(ready)) != NULL) {
        sds m = listNodeValue(ln);
        size_t a = sdsAllocSize(m);
        listDelNode(ready, ln);
        if (hybsnapScanAborted(sv)) {
            sdsfree(m);
            atomicDecr(sv->mailbox_bytes, a);
        } else {
            uint32_t type;
            memcpy(&type, m, sizeof(type));
            hybsnapOutEnqueue(sv, m, type);   /* the queue owns m now: it may be sent and freed already */
            atomicDecr(sv->mailbox_bytes, a);
        }
    }
}

/* The 'prepare' hook (privdata = the store's hybsnapGuardPriv): make the
 * bucket of 'key' writable in place. Inside the window: pull hi back to the
 * bucket, or wait until the thread is past it (hybsnapWindowYield). Ahead of
 * the thread, a key the save has not serialized yet is emitted first and gets
 * the save's epoch, so the thread skips it; the other keys of the bucket stay
 * for the thread, and a key the write adds is newer than the fork instant
 * (stamped at creation). Behind the thread, and for a key already stamped,
 * nothing is needed. */
static void hybsnapHookPrepare(void *privdata, int didx, dict *d, const void *key) {
    int s = ((struct hybsnapGuardPriv *)privdata)->s;
    hybsnapSave *sv = hybsnap_save;
    if (!sv || sv->aborted) return;
    int table;
    unsigned long idx;
    uint64_t win;
    dictKeyBucket(d, key, &table, &idx);
    hybsnapBucketZone pos = hybsnapBucketPosition(sv, s, didx, d, table, idx, &win);
    if (pos == HYBSNAP_ZONE_INSIDE) pos = hybsnapWindowYield(sv, win);   /* ahead or behind now */
    if (pos == HYBSNAP_ZONE_AHEAD) {
        /* The layout holds still for the decision (kvsSnapPrepare() pauses
         * rehashing), so the link stays valid. */
        dictEntryLink link = dictFindLink(d, key, NULL);
        if (link && kvobjGetEpoch(dictGetKV(*link)) < sv->epoch) {
            hybsnapSaveEmitKey(sv, s, didx, dictGetKV(*link));
            serverAssert(kvobjBits(dictGetKV(*link))->has_epoch);
            kvobjSetEpoch(dictGetKV(*link), sv->epoch);   /* the thread will skip it */
            return;
        }
    }
    sv->inplace_writes++;
    server.stat_hybsnap_inplace_writes++;
}

/* ---- Stores versus dbs (SWAPDB, FLUSHDB during a save) ---- */

/* Store index of a kvstore being scanned, -1 if the save does not own it
 * (a keyspace created after the fork, e.g. by a FLUSHDB during the save). */
static int hybsnapStoreIndexOf(hybsnapSave *sv, kvstore *kvs) {
    for (int s = 0; s < sv->dbnum; s++)
        if (sv->stores[s] && sv->stores[s] == kvs) return s;
    return -1;
}

/* FLUSHDB and SWAPDB during a save. A store is a kvstore the save is
 * scanning, identified by the db id it had at the fork instant. */
int hybsnapSaveOwnsKvstore(kvstore *kvs) {
    hybsnapSave *sv = hybsnap_save;
    if (!sv || sv->aborted) return 0;
    return hybsnapStoreIndexOf(sv, kvs) >= 0;
}

/* FLUSHDB during a save (db.c emptyDbStructure): the db swapped in fresh,
 * empty structures and hands its fork-instant ones to the save. The scan
 * thread keeps walking 'keys' (the live db is already empty for everyone
 * else); everything is freed on BIO when the store completes. Returns 1
 * when adopted, 0 when the caller must free them itself. */
int hybsnapSaveDetachDb(kvstore *keys, kvstore *expires, void *subexpires, dict *stream_idmp_keys, kvstore *blessed) {
    hybsnapSave *sv = hybsnap_save;
    if (!sv || sv->aborted) return 0;
    int s = hybsnapStoreIndexOf(sv, keys);
    if (s < 0 || sv->flushed[s].set) return 0;
    sv->flushed[s] = (hybsnapFlushedDb){ 1, keys, expires, blessed, subexpires, stream_idmp_keys };
    serverLog(LL_NOTICE, "Hybrid snapshot: db %d flushed during the save, its keyspace stays with the save until its slots complete", s);
    return 1;
}

static void hybsnapSaveFreeFlushed(hybsnapSave *sv, int s) {
    hybsnapFlushedDb *f = &sv->flushed[s];
    if (!f->set) return;
    f->set = 0;
    /* The store is gone for us from here on (INFO counters, store lookups). */
    sv->stores[s] = NULL;
    emptyDbDataAsync(f->keys, f->expires, f->subexpires, f->stream_idmp_keys, f->blessed, NULL, NULL);
}

/* Main thread: every dict of store s is DONE (completed or aborted). */
static void hybsnapSaveStoreDone(hybsnapSave *sv, int s) {
    if (sv->test_dispatch) return;
    hybsnapSaveFreeFlushed(sv, s);
}

/* Is 'kv' pending save (1): a fork-instant object the save has not serialized
 * yet, so it must not be mutated in place? True when its bucket is ahead of the
 * thread and it does not carry this save's epoch, or when the thread may be
 * reading the bucket. Per object, unlike the dict state PENDING.
 *
 * Opens the command's write section, so the answer holds until the command
 * ends: a 0 stays 0, a 1 can only turn stale in the safe direction. A read path
 * that may skip its mutation (lazy field expiry) skips it on 1; one that must
 * mutate calls hybsnapPrepareMutation() instead. */
int hybsnapKvobjIsPendingSave(redisDb *db, kvobj *kv) {
    hybsnapSave *sv = hybsnap_save;
    if (!sv || sv->aborted) return 0;
    int s = hybsnapStoreIndexOf(sv, db->keys);
    if (s < 0) return 0;   /* a keyspace created after the fork: nothing in it is pending save */
    sds key = kvobjGetKey(kv);
    int slot = server.cluster_enabled ? calculateKeySlot(key) : 0;
    dict *d = kvstoreGetDict(db->keys, slot);
    if (!d) return 0;
    hybsnapDictState st = hybsnapScanDictStateMain(sv, s, slot, d);
    if (st == HYBSNAP_DICT_SCANNED || st == HYBSNAP_DICT_DONE) return 0;
    hybsnapSectionOpen();   /* the cap: positions below lo stay behind, hi moves only by our hand */
    int table;
    unsigned long idx;
    dictKeyBucket(d, key, &table, &idx);
    if (hybsnapBucketPosition(sv, s, slot, d, table, idx, NULL) == HYBSNAP_ZONE_BEHIND) return 0;
    /* Emitted ahead of the thread (whatever the position now: hi may have
     * passed it since), or newer than the fork instant: the thread skips it. */
    if (kvobjGetEpoch(kv) >= sv->epoch) return 0;
    /* Ahead and not emitted, or being read: the frozen entry is pending save. */
    dictEntryLink l = dictFindLink(d, key, NULL);
    return l && dictGetKV(*l) == kv;
}

/* A read-path command about to write 'kv' in place (PFCOUNT's cache): if the
 * object is pending save, take the key through the write funnel (a write
 * lookup that emits it, or waits for the thread to pass its bucket)
 * and return the object to write, which may be a copy with the epoch; else
 * 'kv'. NULL only if the key is gone. */
kvobj *hybsnapPrepareMutation(redisDb *db, robj *key, kvobj *kv) {
    if (!hybsnapKvobjIsPendingSave(db, kv)) return kv;
    return lookupKeyWriteWithFlags(db, key, LOOKUP_NOTOUCH|LOOKUP_NONOTIFY|LOOKUP_NOSTATS|LOOKUP_NOEXPIRE);
}
/* Debug-build check at the write funnels: may 'kv' be changed in place, or
 * deleted, now? Yes unless it is pending save with a value that may move on
 * write. A HYBSNAP_FORK value whose top-level pointer never moves (stream,
 * hashtable, skiplist, quicklist, module type) may be written in place while
 * pending save: the child serializes its own fork-instant image, and a later
 * header copy still points at the same object (its LRU may be a little
 * stale). XACK/XACKDEL rely on this: they reach streams through a read
 * lookup. Single-allocation values (raw strings, listpacks, intsets) may move
 * and stay checked. */
int hybsnapKvobjIsWritable(redisDb *db, kvobj *kv) {
    if (kv->type == OBJ_STREAM || kv->type == OBJ_MODULE || kv->type == OBJ_BITMAP ||
        kv->encoding == OBJ_ENCODING_HT || kv->encoding == OBJ_ENCODING_SKIPLIST ||
        kv->encoding == OBJ_ENCODING_BTREE || kv->encoding == OBJ_ENCODING_QUICKLIST ||
        (kv->type == OBJ_SET && kv->encoding == OBJ_ENCODING_LISTPACK_EX))
        return 1;
    return !hybsnapKvobjIsPendingSave(db, kv);
}

/* CONFIG SET rdb-key-save-delay apply hook: reaches the running scan thread. */
void hybsnapSaveSetKeySaveDelay(int usec) {
    if (hybsnap_save) atomicSet(hybsnap_save->key_save_delay, usec);
}

/* The retained-limit fallback. A hybrid save to a file (RDB or AOF base) that was
 * aborted at the retained limit is not a failed save: the same save runs once more
 * as the classic fork child, which holds nothing in the parent and so cannot
 * hit the mark (it pays copy-on-write instead, what the save cost before this
 * feature). hybsnapOnChildEnd() records the kind; the next save of that kind
 * is classic (hybsnapSaveEligible), and hybsnapSaveCron() starts it
 * when nothing else did. The save after it is hybrid again. A transfer to
 * sockets is not covered: its replicas were dropped with the child and sync
 * again by themselves. */
#define HYBSNAP_FALLBACK_NONE (-1)
static int hybsnap_fallback = HYBSNAP_FALLBACK_NONE;   /* hybsnapSaveKind whose next save is classic */
static int hybsnap_fallback_start = 0;                 /* and hybsnapSaveCron() starts it */

/* hybsnapSaveEligible(): 1 when the last hybrid save of this kind was aborted
 * at the retained limit, so this one runs as the classic child. Consumes the
 * request. */
static int hybsnapTakeClassicFallback(hybsnapSaveKind kind) {
    if (hybsnap_fallback != (int)kind) return 0;
    hybsnap_fallback = HYBSNAP_FALLBACK_NONE;
    hybsnap_fallback_start = 0;
    server.stat_hybsnap_retained_limit_fallbacks++;
    serverLog(LL_NOTICE, "Hybrid snapshot: the last %s was aborted at the retained limit, this one runs as the classic fork child",
              kind == HYBSNAP_SAVE_AOF ? "AOF rewrite" : "BGSAVE");
    return 1;
}

/* serverCron, no child running: start the classic save that replaces the
 * aborted one. A failure to start is the classic save's own (it sets the
 * failure status); the request is dropped either way. */
static void hybsnapFallbackStart(void) {
    int aof = hybsnap_fallback == HYBSNAP_SAVE_AOF;
    hybsnap_fallback_start = 0;
    if (aof) {
        rewriteAppendOnlyFileBackground();
    } else {
        rdbSaveInfo rsi, *rsiptr = rdbPopulateSaveInfo(&rsi);
        rdbSaveBackground(SLAVE_REQ_NONE, server.rdb_filename, rsiptr, RDBFLAGS_NONE);
    }
    hybsnap_fallback = HYBSNAP_FALLBACK_NONE;   /* if the start failed before it took the request */
}

/* Main thread, serverCron: start a pending classic fallback. */
void hybsnapSaveCron(void) {
    if (hybsnap_fallback_start && !hybsnap_save && !hasActiveChildProcess() && !backupIsInProgress())
        hybsnapFallbackStart();
}

/* Main thread, beforeSleep: abort at the retained limit. Checked once per
 * event loop iteration, so the mailbox passes the limit by at most what one
 * iteration emits. */
void hybsnapSaveRetainedCheck(void) {
    if (!hybsnap_save || hybsnap_save->aborted) return;
    hybsnapSave *sv = hybsnap_save;
    size_t queued, staged;
    atomicGet(sv->mailbox_bytes, queued);
    atomicGet(sv->mstage_bytes, staged);
    /* What the main thread holds: its queue and the buffer it is filling.
     * The scan thread's queue waits for the child instead of growing. */
    queued += staged;
    if (queued > sv->retained_peak) sv->retained_peak = queued;
    if (server.hybrid_snapshot_max_retained_bytes && !sv->retained_limit_hit) {
        if (queued > server.hybrid_snapshot_max_retained_bytes) {
            sv->retained_limit_hit = 1;
            serverLog(LL_WARNING, "Hybrid snapshot: %zu bytes queued for the child on the main thread, past hybrid-snapshot-max-retained-bytes (%zu): aborting the save",
                      queued, server.hybrid_snapshot_max_retained_bytes);
        }
    }
    if (!sv->retained_limit_hit) return;
    hybsnap_save->failed = 1;
    server.stat_hybsnap_retained_limit_aborts++;
    killRDBChild();   /* -> hybsnapSaveAbort(); the done handler releases */
}

static void hybsnapSaveProgress(long *dicts_total, long *dicts_done, int64_t *keys_nofork,
                      int64_t *keys_fork, int64_t *bytes_sent)
{
    *dicts_total = *dicts_done = 0;
    *keys_nofork = *keys_fork = *bytes_sent = 0;
    if (!hybsnap_save || hybsnap_save->aborted) return;
    hybsnapScanProgress(hybsnap_save, dicts_total, NULL, dicts_done, NULL);
    atomicGet(hybsnap_save->keys_nofork, *keys_nofork);
    atomicGet(hybsnap_save->keys_fork, *keys_fork);
    atomicGet(hybsnap_save->bytes_sent, *bytes_sent);
}

static int hybsnapReadAll(int fd, void *p, size_t n) {
    char *c = p;
    while (n) {
        ssize_t r = read(fd, c, n);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) { errno = 0; return -1; }   /* EOF */
        c += r;
        n -= r;
    }
    return 0;
}

/* ---- Outbound queue to the child (scan thread only) ---- */

/* Scan thread: a message buffer with room for 'need' bytes. Allocation is
 * exact (no greedy doubling: these bytes are what the queue holds against the
 * bound and what used_memory reports) and the pool serves staging-sized
 * requests only, so a small KVOBJ or END message never pins a 64 KB buffer
 * in the queue with a few bytes in it. */
static sds hybsnapOutTake(hybsnapSave *sv, size_t need) {
    listNode *ln;
    if (need >= HYBSNAP_STAGE_BYTES && (ln = listFirst(sv->oq_pool)) != NULL) {
        sds m = listNodeValue(ln);
        listDelNode(sv->oq_pool, ln);
        sv->pool_alloc -= sdsAllocSize(m);
        atomicSet(sv->idle_bytes, sv->stage_alloc + sv->pool_alloc);
        return sdsMakeRoomForNonGreedy(m, need);
    }
    return sdsMakeRoomForNonGreedy(sdsempty(), need);
}

/* Scan thread: a drained message goes back to the pool when it is a staging
 * buffer, is freed otherwise. */
static void hybsnapOutRecycle(hybsnapSave *sv, sds m) {
    size_t a = sdsalloc(m);
    if (a >= HYBSNAP_STAGE_BYTES && a <= 4 * HYBSNAP_STAGE_BYTES && listLength(sv->oq_pool) < HYBSNAP_OUT_POOL_MAX) {
        sdsclear(m);
        listAddNodeTail(sv->oq_pool, m);
        sv->pool_alloc += sdsAllocSize(m);
        atomicSet(sv->idle_bytes, sv->stage_alloc + sv->pool_alloc);
    } else {
        sdsfree(m);
    }
}

static void hybsnapOutPublish(hybsnapSave *sv) {
    atomicSet(sv->shared->rec_queued, sv->rq_bytes);
}

/* Scan thread: write one channel's queued messages to its (non-blocking)
 * pipe. 0 = the list is empty, 1 = the pipe is full, -1 = broken (child gone). */
static int hybsnapOutDrainList(hybsnapSave *sv, list *l, int fd, size_t *head_off, int rec) {
    listNode *ln;
    while ((ln = listFirst(l)) != NULL) {
        sds m = listNodeValue(ln);
        size_t len = sdslen(m);
        ssize_t w = write(fd, m + *head_off, len - *head_off);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 1;
            return -1;
        }
        *head_off += w;
        if (*head_off == len) {
            size_t a = sdsAllocSize(m);
            atomicDecr(sv->oq_bytes, a);
            if (rec) {
                sv->rq_bytes -= a;
                hybsnapOutPublish(sv);
            }
            listDelNode(l, ln);
            hybsnapOutRecycle(sv, m);
            *head_off = 0;
        }
    }
    return 0;
}

/* Scan thread: push both pipes. Returns -1 when a pipe is broken (child
 * gone) or a BOUND wait saw an abort. */
static int hybsnapOutDrain(hybsnapSave *sv, hybsnapDrainMode mode, size_t target) {
    for (;;) {
        int rr = hybsnapOutDrainList(sv, sv->rq, sv->rec_wr, &sv->rq_head_off, 1);
        int rh = hybsnapOutDrainList(sv, sv->hq, sv->hdr_wr, &sv->hq_head_off, 0);
        if (rr < 0 || rh < 0) return -1;
        if (rr == 0 && rh == 0) return 0;
        if (mode == HYBSNAP_DRAIN_TRY) return 0;
        if (mode == HYBSNAP_DRAIN_BOUND) {
            size_t q;
            atomicGet(sv->oq_bytes, q);
            if (q <= target) return 0;
        }
        /* An aborted save must not wait for the child: the parent aborts
         * before it kills the child (killRDBChild), and a child blocked on
         * an rdb pipe nobody reads any more never drains our pipes (the
         * 'all replicas drop during rdb pipe' test hung here once the header
         * channel's 64 KB pipe was full of KVOBJ headers). What did not fit
         * is moot; the child dies on SIGUSR1 or sees the pipes close. */
        if (hybsnapScanAborted(sv)) return -1;
        struct pollfd pfd[3];
        int n = 0;
        if (rr == 1) pfd[n++] = (struct pollfd){ .fd = sv->rec_wr, .events = POLLOUT, .revents = 0 };
        if (rh == 1) pfd[n++] = (struct pollfd){ .fd = sv->hdr_wr, .events = POLLOUT, .revents = 0 };
        int pipes = n;
        /* An abort that comes during the wait ends it (hybsnapScanAbort); the timeout is a safety net. */
        if (sv->wake) pfd[n++] = (struct pollfd){ .fd = getReadEventFd(sv->wake), .events = POLLIN, .revents = 0 };
        int r = poll(pfd, n, 100);
        if (r < 0 && errno != EINTR) return -1;
        if (r > 0 && n > pipes && (pfd[pipes].revents & POLLIN)) {
            sv->woke = 1;
            return -1;
        }
        for (int i = 0; r > 0 && i < pipes; i++)
            if ((pfd[i].revents & (POLLERR | POLLHUP)) && !(pfd[i].revents & POLLOUT)) return -1;
    }
}

static void hybsnapOutClearList(list *l) {
    listNode *ln;
    while ((ln = listFirst(l)) != NULL) {
        sdsfree(listNodeValue(ln));
        listDelNode(l, ln);
    }
}

static void hybsnapOutClear(hybsnapSave *sv) {
    hybsnapOutClearList(sv->rq);
    hybsnapOutClearList(sv->hq);
    sv->rq_head_off = sv->hq_head_off = 0;
    sv->rq_bytes = 0;
    atomicSet(sv->oq_bytes, 0);
    hybsnapOutPublish(sv);
}

/* Scan thread: queue a complete message (header + payload in 'm', owned by
 * the queue from here on) on its channel and push the pipes. Past the bound
 * the thread waits for the child rather than growing further; it never aborts
 * for that (the main-thread retained limit covers what the main thread
 * queues). A broken pipe (child gone) aborts the scan. */
static int hybsnapOutEnqueue(hybsnapSave *sv, sds m, uint32_t type) {
    size_t n = sdslen(m);
    int hdr = (type == HYBSNAP_MSG_KVOBJ || type == HYBSNAP_MSG_END || type == HYBSNAP_MSG_ABORT);
    if (hdr) {
        listAddNodeTail(sv->hq, m);
        if (type == HYBSNAP_MSG_KVOBJ) sv->kv_seq++;
    } else {
        listAddNodeTail(sv->rq, m);
        sv->rq_bytes += sdsAllocSize(m);
        sv->rec_seq++;
        hybsnapOutPublish(sv);
    }
    size_t q, mbx, peak;
    atomicIncrGet(sv->oq_bytes, q, sdsAllocSize(m));   /* what the queues really hold */
    atomicGet(sv->mailbox_bytes, mbx);
    atomicGet(sv->queued_peak, peak);
    if (q + mbx > peak) atomicSet(sv->queued_peak, q + mbx);
    atomicIncr(sv->bytes_sent, (int64_t)n);
    int rc = hybsnapOutDrain(sv, HYBSNAP_DRAIN_TRY, 0);
    if (rc == 0 && sv->oq_limit) {
        atomicGet(sv->oq_bytes, q);
        if (q > sv->oq_limit) {
            /* Buckets announced: the wait for the child comes at the next bucket boundary. */
            if (sv->scan_claimed) sv->pause_due = 1;
            else rc = hybsnapOutDrain(sv, HYBSNAP_DRAIN_BOUND, sv->oq_limit);
        }
    }
    if (rc != 0) {
        hybsnapScanRequestAbort(sv);
        return -1;
    }
    return 0;
}

/* Scan thread, between two buckets ('lo' is the next one): the
 * waits put off while buckets were announced, i.e. the queue bound and
 * rdb-key-save-delay. Nothing is announced while it blocks. */
static void hybsnapScanPause(hybsnapSave *sv, uint64_t lo) {
    hybsnapScanUnclaim(sv, lo);
    sv->pause_due = 0;
    atomicIncr(sv->pauses, 1);
    size_t q, over;
    atomicGet(sv->oq_bytes, q);
    if (sv->oq_limit && q > sv->oq_limit) {
        atomicGet(sv->oq_over_max, over);
        if (q - sv->oq_limit > over) atomicSet(sv->oq_over_max, q - sv->oq_limit);
        if (hybsnapOutDrain(sv, HYBSNAP_DRAIN_BOUND, sv->oq_limit) != 0) hybsnapScanRequestAbort(sv);
    }
    if (sv->delay_owed) {
        hybsnapSaveKeyDelay(sv, sv->delay_owed);
        sv->delay_owed = 0;
    }
}

/* Scan thread: one message from a header and a payload it does not own. */
static int hybsnapSendMsg(hybsnapSave *sv, uint32_t type, int dbid, int slot,
                       const void *payload, uint32_t len, uint32_t robj_off, uint64_t src_addr)
{
    hybsnapMsgHdr h = { type, dbid, slot, len, robj_off, src_addr };
    sds m = hybsnapOutTake(sv, sizeof(h) + len);
    m = sdscatlen(m, &h, sizeof(h));
    if (len) m = sdscatlen(m, payload, len);
    return hybsnapOutEnqueue(sv, m, type);
}

/* The staging buffer is a BUFFER message in the making: its first
 * sizeof(hybsnapMsgHdr) bytes are reserved for the header, the records follow, and
 * the flush hands the whole buffer to the queue without a copy. */
static void hybsnapStageReset(hybsnapSave *sv) {
    sv->stage = hybsnapOutTake(sv, sizeof(hybsnapMsgHdr) + HYBSNAP_STAGE_BYTES + HYBSNAP_STAGE_SLACK);
    sdsIncrLen(sv->stage, sizeof(hybsnapMsgHdr));
    sv->stage_alloc = sdsAllocSize(sv->stage);   /* once per buffer; a record that outgrows it is not followed */
    atomicSet(sv->idle_bytes, sv->stage_alloc + sv->pool_alloc);
}

static void hybsnapStageFlush(hybsnapSave *sv) {
    if (sdslen(sv->stage) <= sizeof(hybsnapMsgHdr)) return;
    hybsnapMsgHdr h = { HYBSNAP_MSG_BUFFER, sv->stage_dbid, sv->stage_slot,
                     (uint32_t)(sdslen(sv->stage) - sizeof(hybsnapMsgHdr)), 0, 0 };
    memcpy(sv->stage, &h, sizeof(h));
    hybsnapOutEnqueue(sv, sv->stage, HYBSNAP_MSG_BUFFER);
    hybsnapStageReset(sv);
}

/* Scan thread: one fork-instant key. Read-only on the keyspace. */
static void hybsnapSaveDispatch(hybsnapSave *sv, int s, int didx, kvobj *kv) {
    /* A BUFFER holds one db. Only the slot snapshot form needs one slot per
     * BUFFER (its slot info goes before the slot's first record). */
    if (sv->stage_dbid != s || (sv->slots_form && sv->stage_slot != didx)) {
        hybsnapStageFlush(sv);
        sv->stage_dbid = s;
        sv->stage_slot = didx;
    }
    hybsnapValueClass cls = hybsnapKeyClass(kv);
    /* Module key metadata is serialized through module callbacks: child only. */
    if (cls == HYBSNAP_NOFORK && getModuleMetaBits(kv->metabits)) cls = HYBSNAP_FORK;

    if (cls == HYBSNAP_FORK) {
        hybsnapStageFlush(sv);   /* keep the child's stream in scan order */
        char *alloc = kvobjGetAllocPtr(kv);
        size_t len = zmalloc_size(alloc);
        /* The child resolves kv->ptr in its own memory: it must be forkable. */
        debugServerAssert(kv->encoding == OBJ_ENCODING_INT || kv->encoding == OBJ_ENCODING_EMBSTR ||
                          !zmalloc_in_hybrid_arena(kv->ptr));
        hybsnapSendMsg(sv, HYBSNAP_MSG_KVOBJ, s, didx, alloc, len, (uint32_t)((char *)kv - alloc), (uint64_t)(uintptr_t)alloc);
        atomicIncr(sv->keys_fork, 1);
        hybsnapSaveKeyDelayOne(sv);
    } else {
        rio r;
        rioInitWithBuffer(&r, sv->stage);
        r.flags |= sv->rio_cfg;
        if (hybsnapSaveWriteRecord(sv, &r, kv, s) != 0) {
            serverLog(LL_WARNING, "Hybrid snapshot: failed to serialize a key on the scan thread");
            atomicSet(sv->scan_failed, 1);
            hybsnapScanRequestAbort(sv);
        }
        sv->stage = r.io.buffer.ptr;
        atomicIncr(sv->keys_nofork, 1);
        /* Under rdb-key-save-delay the records stream one key at a time and
         * the delay follows the key, as the classic child does (write, flush,
         * sleep): tests pace a transfer with it and cancel it after the first
         * key arrived. */
        int delay;
        atomicGet(sv->key_save_delay, delay);
        if (delay > 0) {
            hybsnapStageFlush(sv);
            hybsnapSaveKeyDelayOne(sv);
        } else if (sdslen(sv->stage) + HYBSNAP_STAGE_SLACK > sdsalloc(sv->stage)) {
            hybsnapStageFlush(sv);
        }
    }
}


/* Scan thread: after the last dict (or on abort). */
static void hybsnapSaveThreadDone(hybsnapSave *sv, int aborted) {
    if (sv->test_dispatch) return;
    if (aborted) {
        /* Whatever is still queued is moot; the child must see ABORT (or die
         * first, which breaks the pipe and ends the wait). */
        hybsnapOutClear(sv);
        hybsnapSendMsg(sv, HYBSNAP_MSG_ABORT, -1, -1, NULL, 0, 0, 0);
        hybsnapOutDrain(sv, HYBSNAP_DRAIN_ALL, 0);
    } else {
        /* The delay due for the keys the main thread emitted ahead (their
         * records were forwarded as the thread went, so the drain was never
         * held back): slept here, before END, so a save of N fork-instant keys
         * still lasts N delays whoever produced the records. */
        int64_t mk;
        atomicGet(sv->main_keys, mk);
        if (mk > sv->delayed_main_keys) {
            hybsnapSaveKeyDelay(sv, mk - sv->delayed_main_keys);
            sv->delayed_main_keys = mk;
        }
        if (hybsnapScanAborted(sv)) return;
        hybsnapStageFlush(sv);
        /* END carries both channels' message counts: the child finishes when
         * it has consumed them. */
        if (hybsnapSendMsg(sv, HYBSNAP_MSG_END, -1, -1, NULL, 0, sv->kv_seq, sv->rec_seq) == 0 &&
            hybsnapOutDrain(sv, HYBSNAP_DRAIN_ALL, 0) != 0)
            hybsnapScanRequestAbort(sv);
    }
}

/* ---- child ---- */

/* Child: the PERSISTENCE module events around the save, as the classic child
 * of the same kind fires them. A slot snapshot's classic child
 * (slotSnapshotSaveRio) fires none. */
static void hybsnapChildStartSaving(hybsnapSave *sv) {
    if (!sv->slots_form) startSaving(sv->rdbflags);
}

static void hybsnapChildStopSaving(hybsnapSave *sv, int success) {
    if (!sv->slots_form) stopSaving(success);
}

static int hybsnapChildSelect(rio *rdb, hybsnapSave *sv, int dbid, int slot, int *cur_db, int *cur_slot) {
    if (sv->slots_form) {
        /* Slot snapshot stream: SELECT on a db change; the slot info once per
         * slot, before its first record, whichever producer delivers it (the
         * fork-instant sizes the save recorded, as the classic child reads them). */
        static uint8_t announced[CLUSTER_SLOTS / 8];
        if (dbid != *cur_db) {
            static const char selectcmd[] = "*2\r\n$6\r\nSELECT\r\n";
            if (rioWrite(rdb, selectcmd, sizeof(selectcmd) - 1) == 0) return -1;
            if (rioWriteBulkLongLong(rdb, dbid) == 0) return -1;
            *cur_db = dbid;
        }
        if (!(announced[slot >> 3] & (1u << (slot & 7)))) {
            if (slotSnapshotWriteSlotInfo(rdb, slot, sv->sizes[dbid].slot_keys[slot],
                                          sv->sizes[dbid].slot_expires[slot]) == C_ERR) return -1;
            announced[slot >> 3] |= 1u << (slot & 7);
        }
        *cur_slot = slot;
        return 0;
    }
    if (sv->aof_cmd_form) {
        /* AOF command form: SELECT on a db change only, whatever the order the
         * producers' records arrive in; no sizes, no slot info. */
        if (dbid != *cur_db) {
            static const char selectcmd[] = "*2\r\n$6\r\nSELECT\r\n";
            if (rioWrite(rdb, selectcmd, sizeof(selectcmd) - 1) == 0) return -1;
            if (rioWriteBulkLongLong(rdb, dbid) == 0) return -1;
            *cur_db = dbid;
        }
        *cur_slot = slot;
        return 0;
    }
    /* RDB form: SELECTDB on every db change, since the producers' records
     * arrive mixed. The size hints go once per db, at its first select:
     * RESIZEDB (the loader applies it at the next key, so not earlier) and in
     * cluster mode the SLOT_INFO of every non-empty slot, as the classic
     * child writes them, here ahead of all the db's keys. */
    if (dbid != *cur_db) {
        if (rdbSaveType(rdb, RDB_OPCODE_SELECTDB) == -1) return -1;
        if (rdbSaveLen(rdb, dbid) == -1) return -1;
        *cur_db = dbid;
        hybsnapDbSizes *z = &sv->sizes[dbid];
        if (!z->announced) {
            z->announced = 1;
            if (rdbSaveType(rdb, RDB_OPCODE_RESIZEDB) == -1) return -1;
            if (rdbSaveLen(rdb, z->keys) == -1) return -1;
            if (rdbSaveLen(rdb, z->expires) == -1) return -1;
            for (int i = 0; server.cluster_enabled && i < z->nslots; i++) {
                if (!z->slot_keys[i]) continue;
                if (rdbSaveType(rdb, RDB_OPCODE_SLOT_INFO) == -1) return -1;
                if (rdbSaveLen(rdb, i) == -1) return -1;
                if (rdbSaveLen(rdb, z->slot_keys[i]) == -1) return -1;
                if (rdbSaveLen(rdb, z->slot_expires[i]) == -1) return -1;
            }
        }
    }
    *cur_slot = slot;
    return 0;
}

/* Child: write the whole output: RDB, AOF command form or slot snapshot
 * stream. 'out' is the socket rio for a diskless sync (framed with the
 * diskless EOF mark, nothing on disk); NULL means a temp file renamed to
 * sv->filename at the end. */
static int hybsnapSaveChildWriteRio(hybsnapSave *sv, rio *out) {
    char tmpfile[256] = "";
    char eofmark[RDB_EOF_MARK_SIZE];
    char *err_op = "";
    int error = 0;
    char *payload = NULL;
    size_t payload_cap = 0;
    char *hdrbuf = NULL;               /* KVOBJ copies ('payload' takes the BUFFERs) */
    size_t hdrbuf_cap = 0;
    long key_counter = 0, msgs = 0;
    int64_t info_updated_time = 0;
    int cur_db = -1, cur_slot = -1;
    int aborted = 0;
    FILE *fp = NULL;
    rio filerio;
    rio *rdb = out;

    hybsnapChildStartSaving(sv);
    if (!out) {
        if (hybsnapIsAof(sv))
            snprintf(tmpfile, sizeof(tmpfile), "temp-rewriteaof-%d.aof", (int)getpid());   /* as rewriteAppendOnlyFile() */
        else
            snprintf(tmpfile, sizeof(tmpfile), "temp-%d.rdb", (int)getpid());
        fp = fopen(tmpfile, "w");
        if (!fp) {
            serverLog(LL_WARNING, "Hybrid snapshot: failed opening the temp RDB file %s: %s", tmpfile, strerror(errno));
            hybsnapChildStopSaving(sv, 0);
            return C_ERR;
        }
        rioInitWithFile(&filerio, fp);
        rdb = &filerio;
        if (hybsnapIsAof(sv) ? server.aof_rewrite_incremental_fsync : server.rdb_save_incremental_fsync) {
            rioSetAutoSync(rdb, REDIS_AUTOSYNC_BYTES);
            if (!(sv->rdbflags & RDBFLAGS_KEEP_CACHE)) rioSetReclaimCache(rdb, 1);
        }
    } else if (!sv->slots_form) {
        /* Diskless framing, as rdbSaveRioWithEOFMark(): the replica reads up
         * to the mark that follows the footer. */
        getRandomHexChars(eofmark, RDB_EOF_MARK_SIZE);
        if (rioWrite(rdb, "$EOF:", 5) == 0 || rioWrite(rdb, eofmark, RDB_EOF_MARK_SIZE) == 0 ||
            rioWrite(rdb, "\r\n", 2) == 0) { err_op = "eof mark"; goto werr; }
    }
    if (sv->slots_form) {
        /* A RESP stream, as slotSnapshotSaveRio() starts: module commands and FUNCTION RESTORE. */
        if (slotSnapshotWriteHeader(rdb) == C_ERR) { err_op = "slotSnapshotWriteHeader"; goto werr; }
    } else if (sv->aof_cmd_form) {
        /* Timestamp annotation and the functions, as rewriteAppendOnlyFileRio starts. */
        if (rewriteAppendOnlyFileHeader(rdb) == C_ERR) { err_op = "rewriteAppendOnlyFileHeader"; goto werr; }
    } else if (rdbSaveRioHeader(sv->req, rdb, &error, sv->rdbflags, sv->has_rsi ? &sv->rsi : NULL) == C_ERR) {
        err_op = "rdbSaveRioHeader";
        goto werr;
    }

    /* Two channels. Record: BUFFER messages in production order.
     * Header: KVOBJ (one FORK value each), then END (or ABORT).
     * Policy: the record channel while the parent reports a backlog of at
     * least HYBSNAP_RECORD_BACKLOG on it (or nothing waits on the header
     * channel), a FORK value otherwise. The bounded queue then never parks
     * the scan thread while we are inside a FORK value, and the FORK values
     * come up as soon as the record side is caught up (a single FIFO took the
     * FORK values handed ahead by the main thread back to back and lost the
     * overlap). END
     * carries both channels' message counts: we are done when both are
     * consumed. */
    uint64_t rec_total = 0, rec_seen = 0, kv_total = 0, kv_written = 0;
    int ended = 0;
    /* rdb channel: replicas seen hanging up. Like the classic connset writer the
     * transfer goes on for the others and fails only when none is left; the
     * rio skips a dead connection by itself at its next write. */
    char *conn_dead = zcalloc(sv->rdb_channel && sv->numconns ? sv->numconns : 1);
    int ndead = 0;
    for (;;) {
        hybsnapMsgHdr h;
        int src;   /* 0 = record channel, 1 = header channel */
        if (ended && rec_seen == rec_total) {
            break;
        } else {
            int rec_open = !(ended && rec_seen == rec_total);
            /* The two channels, then the replica connections we write
             * directly (rdb channel): a replica that hangs up is noticed here,
             * while we wait for the producers, not at our next write, which
             * may be a key-save delay away. The classic child learns it at its
             * next write too, but writes continuously. */
            int nconns = sv->rdb_channel ? sv->numconns : 0;
            struct pollfd pfd[2 + nconns];
            pfd[0] = (struct pollfd){ .fd = sv->rec_rd, .events = rec_open ? POLLIN : 0, .revents = 0 };
            pfd[1] = (struct pollfd){ .fd = sv->hdr_rd, .events = ended ? 0 : POLLIN, .revents = 0 };
#ifdef POLLRDHUP
            const short hup = POLLRDHUP;
#else
            const short hup = 0;
#endif
            for (int i = 0; i < nconns; i++)
                pfd[2 + i] = (struct pollfd){ .fd = conn_dead[i] ? -1 : sv->conns[i]->fd, .events = hup, .revents = 0 };
            /* About to wait for the producers: push what the socket rio
             * buffers in user space out now, so records reach the replica
             * (or a migration's destination) as they are produced, as the classic
             * child does when it flushes per key, rather than at END. */
            if (out && rioFlush(rdb) == 0) { err_op = "flush"; goto werr; }
            int pr = poll(pfd, 2 + nconns, -1);
            if (pr < 0) {
                if (errno == EINTR) continue;
                err_op = "channel poll";
                goto werr;
            }
            int newly_dead = 0;
            for (int i = 0; i < nconns; i++) {
                if (!conn_dead[i] && (pfd[2 + i].revents & (hup | POLLHUP | POLLERR))) {
                    conn_dead[i] = 1;
                    newly_dead = 1;
                    if (++ndead == nconns) {
                        errno = ECONNRESET;
                        err_op = "replica connection closed";
                        goto werr;
                    }
                }
            }
            int rec_ready = rec_open && (pfd[0].revents & POLLIN);
            int hdr_ready = !ended && (pfd[1].revents & POLLIN);
            if (!rec_ready && !hdr_ready) {
                if (newly_dead) continue;   /* woken by a replica hanging up only */
                errno = 0; err_op = "channel closed"; goto werr;
            }
            size_t backlog;
            atomicGet(sv->shared->rec_queued, backlog);
            if (!rec_ready && hdr_ready && rec_open && backlog >= HYBSNAP_RECORD_BACKLOG) {
                /* The parent holds a record backlog that the scan thread has
                 * not pushed into the pipe yet (it pushes at its own
                 * enqueues, about once a millisecond, a pipe's worth each
                 * time). Wait for it briefly rather than start a FORK value:
                 * measurements showed the child falling to the next FORK value at
                 * every such gap, the backlog growing to the bound for the
                 * whole value and the scan thread parked (29-36 s under
                 * writes against 21-24 with an unbounded overflow). */
                struct pollfd one = { .fd = sv->rec_rd, .events = POLLIN, .revents = 0 };
                int r = poll(&one, 1, HYBSNAP_RECORD_WAIT_MS);
                if (r > 0 && (one.revents & POLLIN)) rec_ready = 1;
            }
            src = (rec_ready && (backlog >= HYBSNAP_RECORD_BACKLOG || !hdr_ready)) ? 0 : 1;
        }
        if (src == 1) {
            if (hybsnapReadAll(sv->hdr_rd, &h, sizeof(h)) != 0) { err_op = "channel read (header)"; goto werr; }
            if (h.type == HYBSNAP_MSG_END) {
                ended = 1;
                kv_total = h.robj_off;
                rec_total = h.src_addr;
                if (kv_written != kv_total) { errno = EPROTO; err_op = "FORK value count"; goto werr; }
                continue;
            }
            if (h.type == HYBSNAP_MSG_ABORT) { aborted = 1; goto werr; }
            if (h.type != HYBSNAP_MSG_KVOBJ) { errno = EPROTO; err_op = "unknown message"; goto werr; }
            if (h.len > hdrbuf_cap) {
                hdrbuf = zrealloc(hdrbuf, h.len);
                hdrbuf_cap = h.len;
            }
            if (h.len && hybsnapReadAll(sv->hdr_rd, hdrbuf, h.len) != 0) { err_op = "channel read (payload)"; goto werr; }
            if (hybsnapChildSelect(rdb, sv, h.dbid, h.slot, &cur_db, &cur_slot) != 0) { err_op = "selectdb"; goto werr; }
            kvobj *kv = (kvobj *)(hdrbuf + h.robj_off);
            /* An embedded string value lives inside the kvobj allocation: its
             * pointer is the parent's address, relocate it into our copy. */
            if (kv->encoding == OBJ_ENCODING_EMBSTR)
                kv->ptr = hdrbuf + ((char *)kv->ptr - (char *)(uintptr_t)h.src_addr);
            size_t before = rdb->processed_bytes;
            if (hybsnapSaveWriteRecord(sv, rdb, kv, h.dbid) != 0) { err_op = "record"; goto werr; }
            key_counter++;
            kv_written++;
            /* As the classic child does after each key: drop the value's pages from
             * this process once written, so later parent writes to them do not
             * leave us a private copy. The value is the parent's forkable
             * allocation, mapped in our CoW view. */
            size_t dump_size = rdb->processed_bytes - before;
            if (dump_size > server.page_size / 2) dismissObject(kv, dump_size);
            goto progress;
        }
        /* Record channel, from the pipe. */
        if (hybsnapReadAll(sv->rec_rd, &h, sizeof(h)) != 0) { err_op = "channel read (header)"; goto werr; }
        rec_seen++;
        if (h.type != HYBSNAP_MSG_BUFFER) { errno = EPROTO; err_op = "unknown message"; goto werr; }
        if (h.len > payload_cap) {
            payload = zrealloc(payload, h.len);
            payload_cap = h.len;
        }
        if (h.len && hybsnapReadAll(sv->rec_rd, payload, h.len) != 0) { err_op = "channel read (payload)"; goto werr; }
        if (hybsnapChildSelect(rdb, sv, h.dbid, h.slot, &cur_db, &cur_slot) != 0) { err_op = "selectdb"; goto werr; }
        if (rioWrite(rdb, payload, h.len) == 0) { err_op = "write buffer"; goto werr; }
    progress:
        if ((msgs++ & 1023) == 0) {
            int64_t now = mstime();
            if (now - info_updated_time >= 1000) {
                sendChildInfo(CHILD_INFO_TYPE_CURRENT_INFO, key_counter, hybsnapIsAof(sv) ? "AOF rewrite" : "RDB");
                info_updated_time = now;
            }
        }
    }
    zfree(hdrbuf);
    hdrbuf = NULL;
    zfree(payload);
    payload = NULL;

    if (sv->slots_form) {
        if (slotSnapshotWriteEOF(rdb) == C_ERR) { err_op = "slotSnapshotWriteEOF"; goto werr; }
    } else if (!sv->aof_cmd_form && rdbSaveRioFooter(sv->req, rdb, &error) == C_ERR) { err_op = "rdbSaveRioFooter"; goto werr; }
    if (out) {
        if (!sv->slots_form && rioWrite(rdb, eofmark, RDB_EOF_MARK_SIZE) == 0) { err_op = "eof mark"; goto werr; }
        if (rioFlush(rdb) == 0) { err_op = "flush"; goto werr; }
        serverLog(LL_NOTICE, "Hybrid %s transfer done, %ld HYBSNAP_FORK keys serialized by the child, %zu bytes sent.",
                  sv->slots_form ? "slot snapshot" : "RDB", key_counter, rdb->processed_bytes);
        hybsnapChildStopSaving(sv, 1);
        return C_OK;
    }
    if (fflush(fp)) { err_op = "fflush"; goto werr; }
    if (fsync(fileno(fp))) { err_op = "fsync"; goto werr; }
    if (!(sv->rdbflags & RDBFLAGS_KEEP_CACHE) && reclaimFilePageCache(fileno(fp), 0, 0) == -1)
        serverLog(LL_NOTICE, "Unable to reclaim cache after saving RDB: %s", strerror(errno));
    if (fclose(fp)) { fp = NULL; err_op = "fclose"; goto werr; }
    fp = NULL;
    if (rename(tmpfile, sv->filename) == -1) {
        serverLog(LL_WARNING, "Hybrid snapshot: error moving temp DB file %s to %s: %s", tmpfile, sv->filename, strerror(errno));
        unlink(tmpfile);
        hybsnapChildStopSaving(sv, 0);
        return C_ERR;
    }
    if (hybsnapIsAof(sv)) {
        /* The parent's done handler renames it into the manifest and fsyncs the directory. */
        serverLog(LL_NOTICE, "Hybrid AOF rewrite done, %ld HYBSNAP_FORK keys serialized by the child, %zu bytes written to %s.",
                  key_counter, rdb->processed_bytes, sv->filename);
        hybsnapChildStopSaving(sv, 1);
        return C_OK;
    }
    if (fsyncFileDir(sv->filename) != 0) {
        serverLog(LL_WARNING, "Hybrid snapshot: failed to fsync directory: %s", strerror(errno));
        hybsnapChildStopSaving(sv, 0);
        return C_ERR;
    }
    serverLog(LL_NOTICE, "Hybrid snapshot done, %ld HYBSNAP_FORK keys serialized by the child, %zu bytes written.",
              key_counter, rdb->processed_bytes);
    hybsnapChildStopSaving(sv, 1);
    return C_OK;

werr:
    if (aborted)
        serverLog(LL_NOTICE, "Hybrid snapshot aborted by the parent.");
    else if (errno == 0)
        serverLog(LL_WARNING, "Hybrid snapshot: the parent closed the channel (%s)", err_op);
    else
        serverLog(LL_WARNING, "Hybrid snapshot: write error (%s): %s", err_op, strerror(errno));
    zfree(payload);
    zfree(hdrbuf);
    if (fp) fclose(fp);
    if (tmpfile[0]) unlink(tmpfile);
    hybsnapChildStopSaving(sv, 0);
    return aborted ? SERVER_CHILD_NOERROR_RETVAL : C_ERR;
}

static void hybsnapSaveChild(hybsnapSave *sv) {
    rio sock;
    char aofname[256];
    close(sv->rec_wr);
    close(sv->hdr_wr);
    if (hybsnapToSockets(sv)) {
        if (sv->rdb_channel) {
            rioInitWithConnset(&sock, sv->conns, sv->numconns);
        } else {
            rioInitWithFd(&sock, sv->rdb_pipe_write);
            /* Close the reading part, so that if the parent crashes, the child
             * will get a write error and exit. */
            close(server.rdb_pipe_read);
        }
        redisSetProcTitle("redis-rdb-to-slaves");
        /* Disable RDB compression and checksum in the fork child if requested.
         * The parent's configuration is not affected. (The records the parent
         * writes follow sv->rio_cfg, set from the same request at start.) */
        if (sv->req & SLAVE_REQ_RDB_NO_COMPRESS) server.rdb_compression = 0;
        if (sv->req & SLAVE_REQ_RDB_NO_CHECKSUM) server.rdb_checksum = 0;
    } else if (hybsnapIsAof(sv)) {
        /* The name backgroundRewriteDoneHandler and aofRemoveTempFile expect. */
        snprintf(aofname, sizeof(aofname), "temp-rewriteaof-bg-%d.aof", (int)getpid());
        sv->filename = aofname;
        redisSetProcTitle("redis-aof-rewrite");
        redisSetCpuAffinity(server.aof_rewrite_cpulist);
    } else {
        redisSetProcTitle("redis-rdb-bgsave");
    }
    if (!hybsnapIsAof(sv)) redisSetCpuAffinity(server.bgsave_cpulist);
    int retval = hybsnapSaveChildWriteRio(sv, hybsnapToSockets(sv) ? &sock : NULL);
    if (retval == C_OK) {
        if (hybsnapIsAof(sv)) sendChildCowInfo(CHILD_INFO_TYPE_AOF_COW_SIZE, "AOF rewrite");
        else sendChildCowInfo(CHILD_INFO_TYPE_RDB_COW_SIZE, "RDB");
    }
    if (hybsnapToSockets(sv)) {
        if (sv->rdb_channel) {
            rioFreeConnset(&sock);
        } else {
            rioFreeFd(&sock);
            /* wake up the reader, tell it we're done. */
            close(sv->rdb_pipe_write);
            close(server.rdb_child_exit_pipe); /* close write end so that we can detect the close on the parent. */
            /* hold exit until the parent tells us it's safe. we're not expecting
             * to read anything, just get the error when the pipe is closed. */
            char dummy;
            ssize_t r = read(sv->safe_to_exit_pipe, &dummy, 1);
            UNUSED(r);
        }
    }
    if (retval == C_OK) exitFromChild(0, 0);
    /* A parent-requested abort mirrors a SIGUSR1 kill (no error counted). */
    exitFromChild(retval == SERVER_CHILD_NOERROR_RETVAL ? SERVER_CHILD_NOERROR_RETVAL : 1, 0);
}

/* ---- parent ---- */

static void hybsnapSaveFree(hybsnapSave *sv) {
    if (sv->ae_registered)
        aeDeleteFileEvent(server.el, hybsnapScanReadEventFd(sv), AE_READABLE);
    hybsnapScanRelease(sv);
    if (sv->rq) {
        hybsnapOutClearList(sv->rq);
        listRelease(sv->rq);
    }
    if (sv->hq) {
        hybsnapOutClearList(sv->hq);
        listRelease(sv->hq);
    }
    if (sv->oq_pool) {
        listNode *ln;
        while ((ln = listFirst(sv->oq_pool)) != NULL) {
            sdsfree(listNodeValue(ln));
            listDelNode(sv->oq_pool, ln);
        }
        listRelease(sv->oq_pool);
    }
    if (sv->rec_wr != -1) close(sv->rec_wr);
    if (sv->rec_rd != -1) close(sv->rec_rd);
    if (sv->hdr_wr != -1) close(sv->hdr_wr);
    if (sv->hdr_rd != -1) close(sv->hdr_rd);
    if (sv->shared) munmap(sv->shared, sizeof(hybsnapShared));
    if (sv->sizes) {
        for (int j = 0; j < sv->dbnum; j++) zfree(sv->sizes[j].slot_keys);   /* slot_expires lives in the same block */
    }
    sdsfree(sv->stage);
    if (sv->mailbox) {
        hybsnapOutClearList(sv->mailbox);
        listRelease(sv->mailbox);
        hybsnapOutClearList(sv->mailbox_ready);
        listRelease(sv->mailbox_ready);
        pthread_mutex_destroy(&sv->mailbox_lock);
    }
    sdsfree(sv->mstage);
    sdsfree(sv->mscratch);
    /* Flushed dbs still held (every db of an AOF rewrite that saw FLUSHALL,
     * when the child ended before their slots completed): free them while
     * sv->stores is still there, hybsnapSaveFreeFlushed clears the entry. */
    for (int j = 0; j < sv->dbnum; j++) hybsnapSaveFreeFlushed(sv, j);   /* normally freed at store completion */
    zfree(sv->trim_slots);
    zfree(sv->tables);
    zfree(sv);
}

/* The store hooks of the server keyspace (privdata = the store's hybsnapGuardPriv). */
static void hybsnapHookEnter(void *privdata) { UNUSED(privdata); hybsnapSectionOpen(); }
static const kvstoreSnapshotHooks hybsnap_server_hooks = { .enter = hybsnapHookEnter, .prepare = hybsnapHookPrepare };

/* Main thread: the save object, its channel, queues and scan state for a
 * frozen-to-be keyspace. NULL on failure (logged). */
static hybsnapSave *hybsnapSaveCreate(hybsnapSaveKind kind, int req, char *filename, rdbSaveInfo *rsi, int rdbflags) {
    serverAssert(hybsnap_save == NULL);

    hybsnapSave *sv = zcalloc(sizeof(*sv));
    sv->rec_rd = sv->rec_wr = sv->hdr_rd = sv->hdr_wr = -1;
    sv->dbnum = server.dbnum;
    sv->kind = kind;
    sv->req = req;
    sv->rdbflags = rdbflags;
    sv->filename = filename;
    if (rsi) { sv->rsi = *rsi; sv->has_rsi = 1; }
    sv->tables = zcalloc((sizeof(kvstore *) + sizeof(hybsnapFlushedDb) + sizeof(hybsnapDbSizes)) * sv->dbnum);
    sv->stores = sv->tables;
    sv->flushed = (hybsnapFlushedDb *)(sv->stores + sv->dbnum);
    sv->sizes = (hybsnapDbSizes *)(sv->flushed + sv->dbnum);
    /* if ASM's slot snapshot: only the migrating slots */
    if (req & SLAVE_REQ_SLOTS_SNAPSHOT) { 
        sv->slots_form = 1;
        slotRangeArray *ranges = asmGetMigrateSlotRanges();
        if (!ranges || ranges->num_ranges == 0) {
            serverLog(LL_WARNING, "Hybrid snapshot: slot snapshot requested with no migrate task running");
            zfree(sv->tables); zfree(sv);
            return NULL;
        }
    }
    if (server.cluster_enabled && asmIsTrimInProgress()) {
        /* The fork-instant set of slots under a trim job (the classic child reads
         * its copy-on-write copy of the same jobs). */
        sv->trim_slots = zcalloc(CLUSTER_SLOTS / 8);
        for (int slot = 0; slot < CLUSTER_SLOTS; slot++)
            if (isSlotInTrimJob(slot)) sv->trim_slots[slot >> 3] |= 1u << (slot & 7);
    }
    for (int j = 0; j < sv->dbnum; j++) {
        redisDb *db = &server.db[j];
        sv->stores[j] = db->keys;
        sv->sizes[j].keys = kvstoreSize(db->keys);
        sv->sizes[j].expires = kvstoreSize(db->expires);
        if (server.cluster_enabled) {
            int n = kvstoreNumDicts(db->keys);
            sv->sizes[j].nslots = n;
            sv->sizes[j].slot_keys = zmalloc(sizeof(uint64_t) * 2 * n);   /* both tables, one block */
            sv->sizes[j].slot_expires = sv->sizes[j].slot_keys + n;
            for (int didx = 0; didx < n; didx++) {
                sv->sizes[j].slot_keys[didx] = kvstoreDictSize(db->keys, didx);
                sv->sizes[j].slot_expires[didx] = kvstoreDictSize(db->expires, didx);
            }
        }
    }
    /* Two pipes. The scan thread writes them non-blockingly and keeps what
     * does not fit in its own queues (bounded by hybrid-snapshot-max-queued-bytes);
     * the child's read ends stay blocking. Both pipes are deepened to 1 MB
     * (best effort). */
    int *ends[2] = { &sv->rec_rd, &sv->hdr_rd };
    int *wends[2] = { &sv->rec_wr, &sv->hdr_wr };
    for (int c = 0; c < 2; c++) {
        int fds[2];
        if (pipe(fds) != 0) {
            serverLog(LL_WARNING, "Hybrid snapshot: pipe() failed: %s", strerror(errno));
            hybsnapSaveFree(sv);
            return NULL;
        }
        *ends[c] = fds[0];
        *wends[c] = fds[1];
#ifdef F_SETPIPE_SZ
        fcntl(fds[1], F_SETPIPE_SZ, 1 << 20);   /* best effort, both channels: a dataset of many fork-class keys
                                                  * sends many small KVOBJ headers between two child reads */
#endif
        if (fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK) == -1) {
            serverLog(LL_WARNING, "Hybrid snapshot: fcntl(O_NONBLOCK) failed: %s", strerror(errno));
            hybsnapSaveFree(sv);
            return NULL;
        }
    }
    sv->shared = mmap(NULL, sizeof(hybsnapShared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sv->shared == MAP_FAILED) {
        sv->shared = NULL;
        serverLog(LL_WARNING, "Hybrid snapshot: mmap(MAP_SHARED) failed: %s", strerror(errno));
        hybsnapSaveFree(sv);
        return NULL;
    }
    atomicSet(sv->shared->rec_queued, 0);
    sv->rq = listCreate();
    sv->hq = listCreate();
    sv->oq_pool = listCreate();
    sv->oq_limit = server.hybrid_snapshot_max_queued_bytes;
    hybsnapStageReset(sv);
    sv->stage_dbid = sv->stage_slot = -1;
    pthread_mutex_init(&sv->mailbox_lock, NULL);
    sv->mailbox = listCreate();
    sv->mailbox_ready = listCreate();
    sv->mstage = hybsnapMsgNew(0);
    sv->mscratch = sdsempty();
    sv->mstage_dbid = sv->mstage_slot = -1;
    atomicSet(sv->key_save_delay, server.rdb_key_save_delay);
    /* The serializer's settings for the whole save: the scan thread and the
     * main thread's emit-ahead write records of one file, while CONFIG SET
     * may change the live values. A slot snapshot never compresses
     * (slotSnapshotWriteHeader). */
    sv->rio_cfg = RIO_FLAG_RDB_CFG;
    if (server.rdb_compression && !(req & (SLAVE_REQ_RDB_NO_COMPRESS | SLAVE_REQ_SLOTS_SNAPSHOT))) sv->rio_cfg |= RIO_FLAG_RDB_COMPRESS;
    if (server.maxmemory_policy & MAXMEMORY_FLAG_LRU) sv->rio_cfg |= RIO_FLAG_RDB_LRU;
    if (server.maxmemory_policy & MAXMEMORY_FLAG_LFU) sv->rio_cfg |= RIO_FLAG_RDB_LFU;
    server.stat_hybsnap_saves++;
    hybsnapScanInit(sv, sv->stores);
    sv->skip_stamped = 1;
    if (sv->slots_form) hybsnapScanSetSlotRanges(sv, asmGetMigrateSlotRanges());
    hybsnapScanSetHooks(sv, &hybsnap_server_hooks, NULL);
    return sv;
}

/* Main thread: FORK INSTANT. Freeze, fork the writer child, start the scan
 * thread. On a fork failure the keyspace is unfrozen and sv is freed; the
 * caller undoes its own state (replica states, pipes). */
static int hybsnapSaveLaunch(hybsnapSave *sv) {
    if (!hybsnapIsAof(sv)) {
        server.stat_rdb_saves++;
        server.dirty_before_bgsave = server.dirty;
        server.lastbgsave_try = time(NULL);
    }

    /* FORK INSTANT: freeze, then fork. */
    mstime_t freeze_lat;
    latencyStartMonitor(freeze_lat);
    hybsnapScanFreeze(sv);
    zfree(sv->trim_slots);   /* read by the freeze only */
    sv->trim_slots = NULL;
    latencyEndMonitor(freeze_lat);
    latencyAddSampleIfNeeded("hybrid-freeze", freeze_lat);
    pid_t childpid = redisFork(hybsnapIsAof(sv) ? CHILD_TYPE_AOF : CHILD_TYPE_RDB, REDIS_FORK_NO_KEYSPACE);
    if (childpid == 0) {
        hybsnapSaveChild(sv);   /* never returns */
    }
    if (childpid == -1) {
        if (hybsnapIsAof(sv)) server.aof_lastbgrewrite_status = C_ERR;
        else if (!hybsnapToSockets(sv)) server.lastbgsave_status = C_ERR;
        serverLog(LL_WARNING, "Can't save in background (hybrid): fork: %s", strerror(errno));
        hybsnapScanAbort(sv);   /* unfreeze; nothing was scanned */
        hybsnapSaveFree(sv);
        return C_ERR;
    }
    close(sv->rec_rd);
    sv->rec_rd = -1;
    close(sv->hdr_rd);
    sv->hdr_rd = -1;
    hybsnap_save = sv;
    /* The classic done handlers branch on it; an AOF rewrite leaves it NONE. */
    if (!hybsnapIsAof(sv)) server.rdb_child_type = hybsnapToSockets(sv) ? RDB_CHILD_TYPE_SOCKET : RDB_CHILD_TYPE_DISK;
    /* redisFork() defaults to all server keys. A slot snapshot saves only its slots. */
    if (sv->slots_form) server.stat_current_save_keys_total = asmMigratingTotalKeys();
    if (hybsnapScanStartThread(sv) != C_OK) {
        /* The child is waiting on the channel: kill it, unfreeze. */
        serverLog(LL_WARNING, "Hybrid snapshot: cannot start the scan thread; aborting the save");
        killRDBChild();   /* -> hybsnapSaveAbort() unfreezes; the done handler releases */
    } else {
        aeCreateFileEvent(server.el, hybsnapScanReadEventFd(sv), AE_READABLE, hybsnapScanAeHandler, sv);
        sv->ae_registered = 1;
    }
    if (hybsnapIsAof(sv)) {
        serverLog(LL_NOTICE, "Hybrid AOF rewrite started by pid %ld (scan thread streams the %s base file to the child)",
                  (long)childpid, sv->aof_cmd_form ? "AOF" : "RDB");
    } else {
        serverLog(LL_NOTICE, "Hybrid background saving started by pid %ld (scan thread streams to the child)", (long)childpid);
        server.rdb_save_time_start = time(NULL);
    }
    return C_OK;
}

/* BGREWRITEAOF through the hybrid save: the scan and child write the base file,
 * an RDB with aof-use-rdb-preamble, else AOF commands (records in command form,
 * the child emitting SELECT on db change). The caller has flushed the AOF and
 * opened the new INCR file, so the fork instant is where the INCR history
 * starts; backgroundRewriteDoneHandler handles the child's temp file as for the
 * classic child. */
int hybsnapStartRewriteAofBackground(void) {
    if (hasActiveChildProcess()) return C_ERR;
    hybsnapSave *sv = hybsnapSaveCreate(HYBSNAP_SAVE_AOF, SLAVE_REQ_NONE, NULL, NULL, RDBFLAGS_AOF_PREAMBLE);
    if (!sv) return C_ERR;
    sv->aof_cmd_form = !server.aof_use_rdb_preamble;
    return hybsnapSaveLaunch(sv);   /* the child names its own temp file */
}

/* Whether a save takes the hybrid path: the one decision for every fork-based
 * snapshot (rdbSaveBackground, startBgsaveForReplication,
 * rewriteAppendOnlyFileBackground). 1 when the switch is on, the request has
 * keyspace content (functions-only transfers keep the classic child) and every
 * relevant module has opted in (a blocking module is logged once); 0 when the
 * caller must run the classic child, which includes the one save that follows
 * a hybrid save of the same kind aborted at the retained limit. Not a pure query
 * for that reason: the caller starts the save right after asking.
 *
 * Entry points (hybrid unless noted; one child at a time, as always):
 *   BGSAVE, save points       the child writes the dump file; the previous
 *                             dump stays until the rename.
 *   SAVE, DEBUG RELOAD,       no fork: rdbSave() in the parent, which maps
 *     SHUTDOWN's save         everything.
 *   full sync, disk-based     through rdbSaveBackground().
 *   full sync, diskless       the child writes the replicas' sockets (rdb
 *                             channel) or a pipe the parent relays.
 *   functions-only transfer   classic child: no keyspace content.
 *   slot snapshot (atomic     over the migrating slots only; the child writes
 *     slot migration)         RESTORE commands to the rdb-channel connection.
 *   BGREWRITEAOF              the child writes the base file: an RDB, or
 *                             commands without aof-use-rdb-preamble. The INCR
 *                             file opens before the freeze.
 *   RedisModule_Fork,         classic child: the arena is made forkable
 *     Lua debugger            until no child is left.
 *   RedisModule_ForkWithFlags(REDISMODULE_FORK_NO_KEYSPACE)
 *                             forked as the hybrid child is: no keyspace.
 *
 * During a hybrid save:
 *   FLUSHALL                  the dbs are handed to the save, then the
 *                             caller's killRDBChild() ends it.
 *   FLUSHDB                   the db gets new empty structures; the
 *                             fork-instant ones stay with the save.
 *   DEBUG RELOAD / LOADAOF,   every db is handed to the save, which finishes
 *     CLUSTER RESET HARD,     with the fork-instant data.
 *     RM_ResetDataset
 *   SWAPDB                    the save scans kvstores, not db ids: a key is
 *                             saved under its fork-instant db id.
 *   rehash, resize            paused on a dict before hi may pass it.
 *   expiry, eviction          continue; their deletes go through the funnel.
 *   hash-field expiry         active expiry is suspended; lazy expiry and
 *                             HRANDFIELD do not delete on a key pending save.
 *   active defrag             off while a child exists (the classic rule).
 *   slot trim                 slots under a trim at the fork instant are not
 *                             saved; a background trim that starts later
 *                             waits for the save's dicts; SFLUSH deletes key
 *                             by key instead.
 *   SHUTDOWN, a killed or     killRDBChild() or the done handler aborts the
 *     crashed child           scan and joins the thread; the previous dump is
 *                             untouched.
 *   retained limit passed     the save is aborted; a save to a file runs once
 *                             more as the classic child.
 *   CONFIG SET                refused while a child or a save runs.
 *     hybrid-snapshot no */
int hybsnapSaveEligible(hybsnapSaveKind kind, int req) {
    if (hybsnapTakeClassicFallback(kind)) return 0;
    if (!hybsnapIsEnabled()) return 0;
    /* Found full: values may sit outside the arena by now, the classic child reads them all. */
    if (zmalloc_hybrid_arena_is_full()) return 0;
    /* A functions-only transfer has no keyspace content for the scan thread;
     * the classic child serves it (redisFork maps the arena). A slot snapshot
     * (atomic slot migration) is a hybrid save over the migrating slots. */
    if (req & SLAVE_REQ_RDB_EXCLUDE_DATA) return 0;
    if ((req & SLAVE_REQ_SLOTS_SNAPSHOT) && !asmMigrateInProgress()) return 0;
    /* Scan positions number every dict of every db in HYBSNAP_POS_ORD_BITS bits. */
    if ((int64_t)server.dbnum * (server.cluster_enabled ? CLUSTER_SLOTS : 1) >= (1LL << HYBSNAP_POS_ORD_BITS)) {
        static int logged = 0;
        if (!logged) serverLog(LL_NOTICE, "Hybrid snapshot: too many databases for the scan positions, the classic child serves the save");
        logged = 1;
        return 0;
    }
    if (!moduleAllModulesHandleHybridSnapshot()) {
        hybsnapFallbackLog();   /* a module's save callbacks need the keyspace */
        return 0;
    }
    return 1;
}

/* Start a hybrid background save: freeze the keyspace, fork the
 * writer child, spawn the scan thread. Same contract as rdbSaveBackground(). */
int hybsnapStartSaveBackground(int req, char *filename, rdbSaveInfo *rsi, int rdbflags) {
    if (hasActiveChildProcess()) return C_ERR;
    if (hybsnapArenaIsForkable()) {
        /* Only a Lua debugger session can leave the arena forkable with no
         * exclusive child around. The hybrid child never touches the arena, so
         * mapping it is harmless; it just pays copy-on-write on it meanwhile. */
        serverLog(LL_NOTICE, "Hybrid snapshot: the hybrid arena is forkable (debugger child); the save child will map it");
    }
    hybsnapSave *sv = hybsnapSaveCreate(HYBSNAP_SAVE_RDB, req, filename, rsi, rdbflags);
    if (!sv) return C_ERR;
    return hybsnapSaveLaunch(sv);
}

/* Diskless full sync through the hybrid save: a BGSAVE's scan and channels,
 * the child writing the replicas instead of a file. As in
 * rdbSaveToSlavesSockets(), replicas in WAIT_BGSAVE_START with this 'req' are
 * set up for full resync at the current offset just before the freeze, so the
 * offset is the snapshot's. With the rdb channel the child writes the replica
 * connections; otherwise it writes the rdb pipe the parent fans out and waits
 * on the safe-to-exit pipe. The classic socket done handler does the replica
 * bookkeeping. */
int hybsnapStartSaveToSlavesSockets(int req, rdbSaveInfo *rsi) {
    listIter li;
    listNode *ln;
    int pipefds[2];
    int rdb_channel = server.repl_rdb_channel && (req & SLAVE_REQ_RDB_CHANNEL);

    if (hasActiveChildProcess()) return C_ERR;
    /* Even if the previous fork child exited, don't start a new one until we
     * drained the pipe. */
    if (server.rdb_pipe_conns) return C_ERR;
    if (hybsnapArenaIsForkable())
        serverLog(LL_NOTICE, "Hybrid snapshot: the hybrid arena is forkable (debugger child); the save child will map it");

    hybsnapSave *sv = hybsnapSaveCreate(HYBSNAP_SAVE_SOCKETS, req, NULL, rsi, RDBFLAGS_REPLICATION);
    if (!sv) return C_ERR;
    sv->rdb_channel = rdb_channel;
    sv->rdb_pipe_write = sv->safe_to_exit_pipe = -1;

    if (!rdb_channel) {
        /* The child cannot write the sockets itself: with TLS the parent must
         * keep a continuous TLS state when it takes over after the child. */
        if (anetPipe(pipefds, O_NONBLOCK, 0) == -1) {
            hybsnapScanAbort(sv);
            hybsnapSaveFree(sv);
            return C_ERR;
        }
        server.rdb_pipe_read = pipefds[0];
        sv->rdb_pipe_write = pipefds[1];
        /* The parent tells the child through this pipe that it may exit. */
        if (anetPipe(pipefds, 0, 0) == -1) {
            close(sv->rdb_pipe_write);
            close(server.rdb_pipe_read);
            server.rdb_pipe_read = -1;
            hybsnapScanAbort(sv);
            hybsnapSaveFree(sv);
            return C_ERR;
        }
        sv->safe_to_exit_pipe = pipefds[0];
        server.rdb_child_exit_pipe = pipefds[1];
    }

    /* Collect the connections of the replicas we want to transfer the RDB to. */
    int numconns = 0;
    connection **conns = zmalloc(sizeof(*conns) * listLength(server.slaves));
    listRewind(server.slaves, &li);
    while ((ln = listNext(&li))) {
        client *slave = ln->value;
        if (slave->replstate != SLAVE_STATE_WAIT_BGSAVE_START) continue;
        if (slave->slave_req != req) continue;
        replicationSetupSlaveForFullResync(slave, getPsyncInitialOffset());
        conns[numconns++] = slave->conn;
        if (rdb_channel) {
            /* Put the socket in blocking mode to simplify RDB transfer. */
            connSendTimeout(slave->conn, server.repl_timeout * 1000);
            connBlock(slave->conn);
        }
    }
    sv->conns = conns;
    sv->numconns = numconns;
    if (!rdb_channel) {
        server.rdb_pipe_conns = conns;
        server.rdb_pipe_numconns = numconns;
        server.rdb_pipe_numconns_writing = 0;
    }

    /* The child's ends of the two pipes: sv is freed if the launch fails. */
    int child_pipe_write = sv->rdb_pipe_write, child_exit_read = sv->safe_to_exit_pipe;
    if (hybsnapSaveLaunch(sv) != C_OK) {
        /* Undo the state change. The caller will perform cleanup on all the
         * replicas in BGSAVE_START state, but the setup above turned them
         * into BGSAVE_END. */
        listRewind(server.slaves, &li);
        while ((ln = listNext(&li))) {
            client *slave = ln->value;
            if (slave->replstate == SLAVE_STATE_WAIT_BGSAVE_END)
                slave->replstate = SLAVE_STATE_WAIT_BGSAVE_START;
        }
        if (!rdb_channel) {
            close(child_pipe_write);
            close(child_exit_read);
            close(server.rdb_pipe_read);
            close(server.rdb_child_exit_pipe);
            server.rdb_pipe_read = server.rdb_child_exit_pipe = -1;
            server.rdb_pipe_conns = NULL;
            server.rdb_pipe_numconns = 0;
            server.rdb_pipe_numconns_writing = 0;
        }
        zfree(conns);
        return C_ERR;
    }
    /* sv is live from here (hybsnap_save); it does not own 'conns'. */
    sv->conns = NULL;
    serverLog(LL_NOTICE, "Background RDB transfer started by pid %ld to %s (hybrid: the scan thread streams to the child)",
              (long)server.child_pid, rdb_channel ? "replica socket" : "parent process pipe");
    if (!rdb_channel) {
        close(sv->rdb_pipe_write); /* close write in parent so that it can detect the close on the child. */
        sv->rdb_pipe_write = -1;
        close(sv->safe_to_exit_pipe);
        sv->safe_to_exit_pipe = -1;
        if (aeCreateFileEvent(server.el, server.rdb_pipe_read, AE_READABLE, rdbPipeReadHandler, NULL) == AE_ERR)
            serverPanic("Unrecoverable error creating server.rdb_pipe_read file event.");
    } else {
        zfree(conns);
    }
    return C_OK;
}

/* Stop the scan thread and complete every slot (main thread). Safe to call
 * when no hybrid save is running. Does not touch the child (see killRDBChild). */
void hybsnapSaveAbort(void) {
    if (!hybsnap_save || hybsnap_save->aborted) return;
    hybsnapSave *sv = hybsnap_save;
    sv->aborted = 1;
    /* Stops the thread within one cursor step, joins it, completes every slot.
     * A thread waiting for the child to read its pipes is woken by the save's
     * wake-up notifier (hybsnapOutDrain), not by its poll timeout. */
    hybsnapScanAbort(sv);
    /* Every slot is complete and every dict detached: the stores are not
     * ours to look at any more (the aborting FLUSHALL ASYNC or full-sync load
     * frees them on BIO while this save object waits for the child). */
    for (int s = 0; s < sv->dbnum; s++) sv->stores[s] = NULL;
    if (sv->ae_registered) {
        aeDeleteFileEvent(server.el, hybsnapScanReadEventFd(sv), AE_READABLE);
        sv->ae_registered = 0;
    }
    serverLog(LL_NOTICE, "Hybrid snapshot: scan aborted, keyspace unfrozen.");
}

/* The one child-end hook: called once for every child that ended, whatever
 * its type and whether it was reaped (checkChildrenDone) or killed
 * (killAppendOnlyChild), before the type's done handler runs. A no-op when
 * no hybrid save owns the child; otherwise stops the scan if the child failed
 * or the scan is unfinished, joins the thread, releases every state and
 * publishes the last save's peaks. */
void hybsnapOnChildEnd(int exitcode, int bysignal) {
    if (!hybsnap_save) return;
    hybsnapSave *sv = hybsnap_save;
    /* The child is gone. If the scan did not complete (or the thread stopped
     * on its own when the channel broke, leaving slots unfinished), stop it and
     * complete every remaining slot. Harmless after a clean finish. */
    if (!(!bysignal && exitcode == 0) || !hybsnapScanIsFinished(sv))
        hybsnapScanAbort(sv);
    if (sv->failed && !hybsnapToSockets(sv) && bysignal == SIGUSR1) {
        /* (A child that had finished cleanly when the mark was acted on left a
         * complete file: the done handler reports it, nothing to replace. A
         * child killAppendOnlyChild() reaped is not replaced either: its caller
         * turned AOF off or starts its own rewrite.)
         * Our own defined failure (retained limit): the child was ended with the
         * whitelisted SIGUSR1, which the done handlers do not count as a
         * failure. Neither do we: the save runs again as the classic child
         * (see hybsnapSaveEligible). An automatic rewrite cannot loop
         * on the mark either, since the classic rewrite does not have one.
         * A save with a replica's filter is not started again here: its
         * replicas were dropped by the done handler and ask again, and that
         * save is the classic one.
         * A socket transfer reports through the replicas, as the classic save. */
        hybsnap_fallback = sv->kind;
        hybsnap_fallback_start = hybsnapIsAof(sv) || sv->req == SLAVE_REQ_NONE;
    }
    int scan_failed;
    atomicGet(sv->scan_failed, scan_failed);
    if (scan_failed && !sv->failed && bysignal == SIGUSR1 && !hybsnapToSockets(sv)) {
        /* The scan thread gave up on its own and told the child to stop
         * (ABORT): the child left with the code of an intended abort, which
         * the done handlers do not count. This one is a failure: without the
         * status an automatic save would start again on every cron tick. */
        if (hybsnapIsAof(sv)) {
            server.aof_lastbgrewrite_status = C_ERR;
            server.stat_aofrw_consecutive_failures++;
        } else {
            server.lastbgsave_status = C_ERR;
            server.stat_rdb_consecutive_failures++;
        }
    }
    hybsnap_last_retained_peak = sv->retained_peak;
    atomicGet(sv->queued_peak, hybsnap_last_queued_peak);
    hybsnap_last_inplace_writes = sv->inplace_writes;
    if (!bysignal && exitcode == 0 && !sv->failed) {
        /* The classic end-of-save line, from the side that knows the counts: the
         * keys the scan thread and the main thread produced, and the keys of
         * slots under a trim job at the fork instant that were skipped. */
        int64_t nofork, fork, skipped, main;
        atomicGet(sv->keys_nofork, nofork);
        atomicGet(sv->keys_fork, fork);
        skipped = sv->keys_skipped;
        atomicGet(sv->main_keys, main);
        serverLog(LL_NOTICE, "%s done, %" PRId64 " keys saved, %" PRId64 " keys skipped.",
                  hybsnapIsAof(sv) ? "AOF rewrite" : sv->slots_form ? "Slot snapshot" : "BGSAVE",
                  nofork + fork + main, skipped);
    }
    hybsnap_save = NULL;
    hybsnapSaveFree(sv);   /* drains completions, joins, unregisters */
    serverLog(LL_NOTICE, "Hybrid snapshot: scan thread joined and keyspace unfrozen.");
}

/* ---- Unit tests ---------------------------------------------------------- */
#ifdef REDIS_TEST
/* Test helper: HYBSNAP_DICT_* of (store, dict), from either thread. DONE for a
 * slot the save holds nothing of (empty at the fork instant, created since, or
 * completed). */
static hybsnapDictState hybsnapScanDictState(hybsnapSave *sv, int store_idx, int didx) {
    if (sv->ended || !sv->store[store_idx].frozen) return HYBSNAP_DICT_DONE;
    dict *d = hybsnapTableDict(sv, store_idx, didx);
    if (!d) return HYBSNAP_DICT_DONE;
    return hybsnapDictStateOf(d);
}

/* Test helper: table dicts this save retained past their store. */
/* Test helpers: a save that is only its scan, over plain keys; 'dispatch' takes the place of hybsnapSaveDispatch(). */
static hybsnapSave *hybsnapTestScanCreate(kvstore **stores, int num_stores, hybsnapScanDispatchFn *dispatch,
                                          hybsnapScanDictDoneFn *dict_done, void *privdata) {
    hybsnapSave *sv = zcalloc(sizeof(*sv));
    sv->dbnum = num_stores;
    hybsnapScanInit(sv, stores);
    sv->test_dispatch = dispatch;
    sv->test_dict_done = dict_done;
    sv->test_priv = privdata;
    return sv;
}
static void hybsnapTestScanRelease(hybsnapSave *sv) {
    hybsnapScanRelease(sv);
    zfree(sv);
}


/* Test helper: freeze and spawn the thread in one call, with no fork in
 * between. On a failed spawn nothing was scanned: complete whatever was
 * attached as aborted and take the guards off (the save instead kills its
 * waiting child). */
static int hybsnapScanStart(hybsnapSave *sv) {
    hybsnapScanFreeze(sv);
    if (hybsnapScanStartThread(sv) != C_OK) {
        hybsnapScanFinishAll(sv);
        sv->frozen_all = 0;
        return C_ERR;
    }
    return C_OK;
}

/* Test helper: 1 while slot (store, dict) is not DONE. */
static int hybsnapScanDictNotDone(hybsnapSave *sv, int store_idx, int didx) {
    return hybsnapScanDictState(sv, store_idx, didx) != HYBSNAP_DICT_DONE;
}
#include "testhelp.h"
#include <sys/wait.h>
#include <time.h>

/* Test declarations. */
extern dictType KvstoreDictTestType;   /* kvstore.c (REDIS_TEST) */
extern kvstoreType KvstoreTestType;

#define HYBSNAP_TEST_STORES 2
#define HYBSNAP_TEST_DICT_BITS 2
#define HYBSNAP_TEST_DICTS (1 << HYBSNAP_TEST_DICT_BITS)
#define HYBSNAP_TEST_MAXKEYS 6000

struct hybsnapScanTestState {
    unsigned char seen[HYBSNAP_TEST_STORES][HYBSNAP_TEST_DICTS][HYBSNAP_TEST_MAXKEYS];
    int inserted[HYBSNAP_TEST_STORES][HYBSNAP_TEST_DICTS];
    redisAtomic long dispatched;
    redisAtomic long bad;             /* unparsable / out-of-range / duplicate */
    int done_calls[HYBSNAP_TEST_STORES][HYBSNAP_TEST_DICTS];
    int done_aborted[HYBSNAP_TEST_STORES][HYBSNAP_TEST_DICTS];
    int dispatch_sleep_us;
    redisAtomic int wrong_state;      /* dispatch saw its slot not SCANNING */
    hybsnapSave *sv;
    kvstore **stores;
    int rehashing_at_done;
};


/* Fork a child that writes one byte to 'p'. The child reports over a pipe
 * that it reached the write ('r') and that it survived it ('d'), so a crash
 * anywhere else (e.g. in jemalloc's post-fork handler) is not mistaken for a
 * fault on 'p'. Returns 1 if the child faulted exactly on the write (SIGSEGV
 * or SIGBUS after 'r' and no 'd'), 0 if it wrote fine and exited 0, and -1 on
 * any other outcome (printed). */
static int hybsnapTestChildWriteFaults(void *p) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        volatile char *c = p;
        if (write(fds[1], "r", 1) != 1) _exit(2);
        c[0] = 1;
        if (write(fds[1], "d", 1) != 1) _exit(2);
        _exit(0);
    }
    close(fds[1]);
    if (pid < 0) { close(fds[0]); return -1; }
    char buf[4] = {0};
    ssize_t n = 0, r;
    while (n < 2 && (r = read(fds[0], buf + n, 2 - n)) > 0) n += r;
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    int reached = (n >= 1 && buf[0] == 'r');
    int survived = (n >= 2 && buf[1] == 'd');
    if (reached && !survived && WIFSIGNALED(status) &&
        (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS))
        return 1;
    if (reached && survived && WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 0;
    printf("  (child outcome: reached=%d survived=%d signaled=%d sig=%d exited=%d code=%d)\n",
           reached, survived, WIFSIGNALED(status), WIFSIGNALED(status) ? WTERMSIG(status) : 0,
           WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return -1;
}

/* Fork a child that exercises the allocator (zmalloc + zmalloc_hybrid are both
 * forbidden/unmapped for the arena, so only the default arena is used) to
 * prove jemalloc's post-fork state is intact with the hybrid arena
 * present. Returns 1 on success. */
static int hybsnapTestChildAllocatorAlive(void) {
    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < 1000; i++) { void *x = zmalloc(64 + i); zfree(x); }
        void *big = zmalloc(3 * 1024 * 1024); memset(big, 1, 3 * 1024 * 1024); zfree(big);
        _exit(0);
    }
    if (pid < 0) return 0;
    int status = 0;
    waitpid(pid, &status, 0);
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0))
        printf("  (allocator child: signaled=%d sig=%d exited=%d code=%d)\n", WIFSIGNALED(status),
               WIFSIGNALED(status) ? WTERMSIG(status) : 0, WIFEXITED(status),
               WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* Look up the mapping containing 'p' in /proc/self/smaps and return 1 if its
 * VmFlags include "dc" (VM_DONTCOPY, i.e. MADV_DONTFORK), 0 if not, -1 if not
 * found. */
static int hybsnapTestMappingIsDontcopy(const void *p) {
    FILE *f = fopen("/proc/self/smaps", "r");
    if (!f) return -1;
    char line[1024];
    int in_range = 0, result = -1;
    unsigned long target = (unsigned long)p;
    while (fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        if (sscanf(line, "%lx-%lx ", &lo, &hi) == 2 && strchr(line, '-') && strchr(line, ' ') &&
            (strstr(line, " r") || strstr(line, " -")))
        {
            in_range = (target >= lo && target < hi);
            continue;
        }
        if (in_range && !strncmp(line, "VmFlags:", 8)) {
            result = strstr(line, " dc") != NULL;
            break;
        }
    }
    fclose(f);
    return result;
}

static int64_t hybsnapTestNowNs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int hybsnapTestCountMaps(void) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return -1;
    int n = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f)) n++;
    fclose(f);
    return n;
}

static void hybsnapTestPurgeArena(void) {
#ifdef HAVE_HYBRID_ARENA
    char buf[64];
    snprintf(buf, sizeof(buf), "arena.%u.purge", zmalloc_hybrid_arena_index());
    je_mallctl(buf, NULL, 0, NULL, 0);
    snprintf(buf, sizeof(buf), "arena.%u.decay", zmalloc_hybrid_arena_index());
    je_mallctl(buf, NULL, 0, NULL, 0);
#endif
}


/* ---- Scan tests ---- */


/* Test keys are aligned C strings owned by the dict (no_value dicts need
 * aligned stored keys; the real keyspace stores kvobj pointers). */
static char *hybsnapTestKey(int s, int didx, int i) {
    char buf[64];
    int len = snprintf(buf, sizeof(buf), "k:%d:%d:%d", s, didx, i);
    char *k = zmalloc(len + 1);
    memcpy(k, buf, len + 1);
    return k;
}

static void hybsnapTestDispatch(void *priv, int s, int didx, kvobj *kv) {
    struct hybsnapScanTestState *st = priv;
    const char *key = (const char*)kv;   /* test dict stores plain C strings */
    int ps, pd, pi;
    if (sscanf(key, "k:%d:%d:%d", &ps, &pd, &pi) != 3 || ps != s || pd != didx ||
        pi < 0 || pi >= st->inserted[s][didx] || st->seen[s][didx][pi])
    {
        atomicIncr(st->bad, 1);
    } else {
        st->seen[s][didx][pi] = 1;
    }
    if (st->sv && hybsnapScanDictState(st->sv, s, didx) != HYBSNAP_DICT_SCANNING) atomicSetWithSync(st->wrong_state, 1);
    atomicIncr(st->dispatched, 1);
    if (st->dispatch_sleep_us) usleep(st->dispatch_sleep_us);
}

static int hybsnapTestKeyCompare(dictCmpCache *cache, const void *k1, const void *k2) {
    UNUSED(cache);
    return strcmp(k1, k2) == 0;
}

/* Four bucket chains whatever the table size, so the buckets get child
 * buckets; the top byte, the tag of a key in its bucket, stays the key's. */
static uint64_t hybsnapTestFewBucketsHash(const void *key) {
    uint64_t h = dictGenHashFunction(key, strlen(key));
    return (h & 0xFF00000000000000ULL) | (h & 3);
}

static void hybsnapTestDictDone(void *priv, int s, int didx, int aborted) {
    struct hybsnapScanTestState *st = priv;
    st->done_calls[s][didx]++;
    st->done_aborted[s][didx] = aborted;
    /* The dict is still frozen here: record whether the mid-rehash dict is
     * still mid-rehash, i.e. the scan itself never rehashed it. */
    if (s == 0 && didx == 3 && st->stores) {
        dict *d = kvstoreGetDict(st->stores[0], 3);
        st->rehashing_at_done = d ? dictIsRehashing(d) : 0;   /* NULL once the store let go of it */
    }
}

static int hybsnapTestAllUnfrozen(kvstore **stores) {
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) {
            dict *d = kvstoreGetDict(stores[s], didx);
            if (d && (d->pauserehash != 0 || d->pauseAutoResize != 0)) return 0;
        }
    return 1;
}

static int hybsnapTestAllState(hybsnapSave *sv, hybsnapDictState state) {
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++)
            if (hybsnapScanDictState(sv, s, didx) != state) return 0;
    return 1;
}


/* Tests without a scan thread: put the window where a thread and a section's
 * cap would have it. */
static void hybsnapTestWindow(uint64_t lo, uint64_t hi) {
    __atomic_store_n(&hybsnap_lo, lo, __ATOMIC_SEQ_CST);
    __atomic_store_n(&hybsnap_hi, hi, __ATOMIC_SEQ_CST);
}

static void hybsnapScanTests(int accurate) {
    dictType noval = KvstoreDictTestType;
    noval.no_value = 1;
    noval.keyCompare = hybsnapTestKeyCompare;   /* the kvstore test type compares pointers */
    noval.pausedExpandAllowed = hybsnapDictPausedExpandAllowed;   /* as the keyspace */
    kvstore *stores[HYBSNAP_TEST_STORES];
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        stores[s] = kvstoreCreate(&KvstoreTestType, &noval, HYBSNAP_TEST_DICT_BITS, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);

    struct hybsnapScanTestState *st = zcalloc(sizeof(*st));
    st->stores = stores;

    /* Population: store 0: d0 = 1 key, d1 = empty (never allocated), d2 = 5000
     * keys, d3 = left mid-rehash. Store 1: d0..d2 = 100 keys each, d3 empty. */
    dictSetResizeEnabled(DICT_RESIZE_ENABLE);
    int plan[HYBSNAP_TEST_STORES][HYBSNAP_TEST_DICTS] = { {1, 0, 5000, -1}, {100, 100, 100, 0} };
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++) {
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) {
            int n = plan[s][didx];
            if (n == -1) {
                /* Insert until the dict is rehashing (expand just triggered). */
                int i = 0;
                while (i < HYBSNAP_TEST_MAXKEYS) {
                    serverAssert(kvstoreDictAddRaw(stores[s], didx, hybsnapTestKey(s, didx, i), NULL) != NULL);
                    i++;
                    if (i > 64 && dictIsRehashing(kvstoreGetDict(stores[s], didx))) break;
                }
                n = i;
            } else {
                for (int i = 0; i < n; i++)
                    serverAssert(kvstoreDictAddRaw(stores[s], didx, hybsnapTestKey(s, didx, i), NULL) != NULL);
            }
            st->inserted[s][didx] = n;
        }
    }
    long total_keys = 0;
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) total_keys += st->inserted[s][didx];
    test_cond("scan test: a dict was left mid-rehash at scan start",
              dictIsRehashing(kvstoreGetDict(stores[0], 3)));
    test_cond("scan test: an empty slot has no dict allocated", kvstoreGetDict(stores[0], 1) == NULL);

    /* ---- Full scan with concurrent main-thread reads ---- */
    hybsnapSave *sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    st->dispatch_sleep_us = 0;
    test_cond("scan: every slot is DONE before start", hybsnapTestAllState(sv, HYBSNAP_DICT_DONE));
    hybsnapScanFreeze(sv);   /* guard installed, no thread yet: the checks below are deterministic */
    {
        /* On-demand freeze: the freeze pauses nothing; the
         * first write-intent access to a slot the thread has not finished
         * pauses that dict (guard). A read of a dict the thread is not
         * reading does not. */
        dict *d = kvstoreGetDict(stores[0], 0);
        test_cond("scan: no dict is paused right after start", d->pauserehash == 0 && d->pauseAutoResize == 0);
        char *k0 = hybsnapTestKey(0, 0, 0);   /* store 0 dict 0 holds one key */
        dictEntryLink b = NULL;
        dictEntryLink l = kvstoreDictFindLink(stores[0], 0, k0, &b);
        test_cond("scan: a write-intent lookup on an unreached dict finds the key without pausing it",
                  l != NULL && d->pauserehash == 0 && d->pauseAutoResize == 0);
        zfree(k0);
        /* An unreached dict the save holds may grow and shrink: what the main
         * thread emits ahead is recorded in the keys, which move with them. */
        dict *big = kvstoreGetDict(stores[0], 2);   /* 5000 keys */
        while (dictIsRehashing(big)) dictRehash(big, 1000);   /* start from one table */
        char *kb = hybsnapTestKey(0, 2, 1);
        kvstoreDictFindLink(stores[0], 2, kb, &b);
        zfree(kb);
        unsigned long n0 = DICTHT_SIZE(big->ht_size_exp[0]);
        int r1 = dictExpand(big, n0 * DICT_BUCKET_SLOTS * 16);   /* allowed: not paused */
        unsigned long n1 = DICTHT_SIZE(big->ht_size_exp[1]);
        test_cond("scan: an unreached dict expands", r1 == DICT_OK && dictIsRehashing(big) && n1 >= n0 * 16);
        while (dictIsRehashing(big)) dictRehash(big, 1000);
        /* 5000 keys in 16 x their table: the fill ratio asks for a shrink. */
        int r2 = dictShrinkIfNeeded(big);
        while (dictIsRehashing(big)) dictRehash(big, 1000);
        test_cond("scan: an unreached dict the save holds shrinks", r2 == DICT_OK && DICTHT_SIZE(big->ht_size_exp[0]) < n1 &&
                  dictSize(big) == (unsigned long)st->inserted[0][2]);
        hybsnapSectionClose();   /* the accesses above opened a section: "command end" */
    }
    test_cond("scan: hybsnapScanStartThread() succeeds", hybsnapScanStartThread(sv) == C_OK);
    /* Concurrent reads from the owner thread while the scan runs. */
    long reads = 0, misses = 0;
    unsigned seed = 7;
    int completions = 0;
    while (!hybsnapScanIsFinished(sv)) {
        seed = seed * 1103515245u + 12345u;
        int s = (seed >> 8) % HYBSNAP_TEST_STORES, didx = (seed >> 12) % HYBSNAP_TEST_DICTS;
        if (st->inserted[s][didx] > 0) {
            int i = (seed >> 16) % st->inserted[s][didx];
            char *k = hybsnapTestKey(s, didx, i);
            if (kvstoreDictFind(stores[s], didx, k) == NULL) misses++;
            zfree(k);
            reads++;
            hybsnapSectionClose();   /* a read of a slot under scan opens a section: end the "command" */
        }
        completions += hybsnapScanHandleCompletions(sv);
    }
    completions += hybsnapScanHandleCompletions(sv);
    long dispatched, bad;
    atomicGet(st->dispatched, dispatched);
    atomicGet(st->bad, bad);
    int wrong_state;
    atomicGet(st->wrong_state, wrong_state);
    long all_seen = 1;
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++)
            for (int i = 0; i < st->inserted[s][didx]; i++) if (!st->seen[s][didx][i]) all_seen = 0;
    /* Slots empty at the fork instant have no dict (allocate on demand) and
     * are never completed; every populated one completes once through the ring. */
    int done_once = 1, empty_slots = 0;
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) {
            int expect = st->inserted[s][didx] > 0 ? 1 : 0;
            if (st->inserted[s][didx] == 0) empty_slots++;
            if (st->done_calls[s][didx] != expect || st->done_aborted[s][didx] != 0) done_once = 0;
        }
    printf("scan: %ld keys dispatched, %ld concurrent reads (%ld misses), %d completions\n",
           dispatched, reads, misses, completions);
    test_cond("scan: dispatched exactly the inserted key set (count)", dispatched == total_keys);
    test_cond("scan: every inserted key was dispatched exactly once", all_seen && bad == 0);
    test_cond("scan: dispatch always ran with its slot in SCANNING state", wrong_state == 0);
    test_cond("scan: concurrent owner-thread lookups all hit", reads > 0 && misses == 0);
    test_cond("scan: every populated slot completed exactly once, none aborted",
              done_once && completions == HYBSNAP_TEST_STORES * HYBSNAP_TEST_DICTS - empty_slots);
    test_cond("scan: all slots DONE at the end", hybsnapTestAllState(sv, HYBSNAP_DICT_DONE));
    test_cond("scan: every slot is DONE after completion", !hybsnapScanDictNotDone(sv, 0, 0) && !hybsnapScanDictNotDone(sv, 1, 3));
    test_cond("scan: all dicts unfrozen at the end", hybsnapTestAllUnfrozen(stores));
    /* With the on-demand freeze a dict left mid-rehash at start may finish
     * rehashing through main-thread reads before the thread reaches it (the
     * thread never rehashes: it only reads a layout that holds still). */
    printf("scan: mid-rehash dict %s mid-rehash when its slot completed\n", st->rehashing_at_done ? "still" : "no longer");
    {
        long t, sc, dn; int64_t kd;
        hybsnapScanProgress(sv, &t, &sc, &dn, &kd);
        printf("scan: progress total %ld scanned %ld done %ld keys %" PRId64 " (empty slots %d)\n", t, sc, dn, kd, empty_slots);
        test_cond("scan: progress counters consistent (the allocated dicts)",
                  t == HYBSNAP_TEST_STORES * HYBSNAP_TEST_DICTS - empty_slots && sc == t && dn == t && kd == total_keys);
    }
    hybsnapTestScanRelease(sv);

    /* ---- Abort mid-scan ---- */
    memset(st->seen, 0, sizeof(st->seen));
    memset(st->done_calls, 0, sizeof(st->done_calls));
    memset(st->done_aborted, 0, sizeof(st->done_aborted));
    atomicSet(st->dispatched, 0);
    atomicSet(st->bad, 0);
    st->dispatch_sleep_us = accurate ? 200 : 100;   /* 5000-key slot takes >= 0.5 s */
    sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    test_cond("abort: start", hybsnapScanStart(sv) == C_OK);
    /* Wait until the thread is inside the first big slot. */
    long d0;
    do { usleep(1000); atomicGet(st->dispatched, d0); } while (d0 < 50 && !hybsnapScanIsFinished(sv));
    int64_t t0 = hybsnapTestNowNs();
    hybsnapScanAbort(sv);
    int64_t abort_ms = (hybsnapTestNowNs() - t0) / 1000000;
    atomicGet(st->dispatched, dispatched);
    int aborted_slots = 0, normal_slots = 0, calls = 0, twice = 0;
    for (int s = 0; s < HYBSNAP_TEST_STORES; s++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) {
            calls += st->done_calls[s][didx];
            if (st->done_calls[s][didx] > 1) twice++;
            if (!st->done_calls[s][didx]) continue;   /* not reached: the save never touched it */
            if (st->done_aborted[s][didx]) aborted_slots++; else normal_slots++;
        }
    printf("abort: after %ld dispatched keys, abort took %" PRId64 " ms; %d slots aborted, %d completed normally\n",
           dispatched, abort_ms, aborted_slots, normal_slots);
    test_cond("abort: stopped well before the scan would have finished", dispatched < total_keys);
    test_cond("abort: returned promptly (< 500 ms)", abort_ms < 500);
    test_cond("abort: thread finished", hybsnapScanIsFinished(sv));
    test_cond("abort: no slot completed twice, the reached ones once", twice == 0 && calls == aborted_slots + normal_slots && calls <= HYBSNAP_TEST_STORES * HYBSNAP_TEST_DICTS);
    test_cond("abort: interrupted slots reported as aborted", aborted_slots >= 1);
    test_cond("abort: slots scanned before the abort completed normally", normal_slots >= 1);
    test_cond("abort: all slots DONE", hybsnapTestAllState(sv, HYBSNAP_DICT_DONE));
    test_cond("abort: all dicts unfrozen", hybsnapTestAllUnfrozen(stores));
    hybsnapTestScanRelease(sv);

    /* ---- Window: inside a section the thread reads only its window ---- */
    memset(st->seen, 0, sizeof(st->seen));
    memset(st->done_calls, 0, sizeof(st->done_calls));
    memset(st->done_aborted, 0, sizeof(st->done_aborted));
    atomicSet(st->dispatched, 0);
    atomicSet(st->bad, 0);
    st->dispatch_sleep_us = 0;
    unsigned long saved_w = hybsnapGetWindowBuckets();
    hybsnapSetWindowBuckets(64);
    sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    hybsnapSectionOpen();
    test_cond("window: start with a write section open", hybsnapScanStart(sv) == C_OK);
    int64_t stalls = 0;
    for (int i = 0; i < 2000 && stalls == 0; i++) { usleep(1000); atomicGet(sv->stalls, stalls); }
    long first;
    atomicGet(st->dispatched, first);
    usleep(20000);
    atomicGet(st->dispatched, dispatched);
    test_cond("window: the thread read its window and waits at hi (64 buckets: d0, then part of d2)",
              stalls == 1 && first > 0 && dispatched == first && first < total_keys && !hybsnapScanIsFinished(sv));
    uint64_t hi_open = hybsnapPosHiOwn();
    hybsnapSectionOpen();   /* a later hook of the same section: hi stays */
    usleep(20000);
    long same;
    atomicGet(st->dispatched, same);
    test_cond("window: a later hook of the same section does not raise hi",
              __atomic_load_n(&hybsnap_hi, __ATOMIC_SEQ_CST) == hi_open && same == first);
    hybsnapSectionClose();   /* no limit outside sections */
    while (!hybsnapScanIsFinished(sv)) usleep(100);
    hybsnapScanHandleCompletions(sv);
    atomicGet(st->dispatched, dispatched);
    atomicGet(st->bad, bad);
    atomicGet(sv->stalls, stalls);
    test_cond("window: after the section closed the thread ran to the end, every key once, no further wait",
              dispatched == total_keys && bad == 0 && stalls == 1);
    hybsnapTestScanRelease(sv);
    hybsnapSetWindowBuckets(saved_w);

    /* ---- Abort while the aborting command holds the section open ---- */
    atomicSet(st->dispatched, 0);
    sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    hybsnapSectionOpen();
    test_cond("abort-in-section: start", hybsnapScanStart(sv) == C_OK);
    usleep(5000);
    t0 = hybsnapTestNowNs();
    hybsnapScanAbort(sv);
    abort_ms = (hybsnapTestNowNs() - t0) / 1000000;
    test_cond("abort-in-section: abort returned promptly although the section is still open", abort_ms < 500 && hybsnapScanIsFinished(sv));
    test_cond("abort-in-section: all slots DONE, dicts unfrozen", hybsnapTestAllState(sv, HYBSNAP_DICT_DONE) && hybsnapTestAllUnfrozen(stores));
    hybsnapTestScanRelease(sv);
    hybsnapSectionClose();

    /* ---- Positions and the window's end (no thread) ---- */
    sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    for (int s2 = 0; s2 < HYBSNAP_TEST_STORES; s2++)
        for (int didx = 0; didx < HYBSNAP_TEST_DICTS; didx++) {
            dict *d = kvstoreGetDict(stores[s2], didx);
            while (d && dictIsRehashing(d)) dictRehash(d, 1000);   /* one table each, then one rehash set up below */
        }
    dict *r12 = kvstoreGetDict(stores[1], 2);   /* 100 keys */
    unsigned long r12n = DICTHT_SIZE(r12->ht_size_exp[0]);
    dictExpand(r12, r12n * DICT_BUCKET_SLOTS * 2);
    dictRehash(r12, 5);
    hybsnapScanFreeze(sv);
    {
        uint64_t o00 = hybsnapOrd(sv, 0, 0), o02 = hybsnapOrd(sv, 0, 2), o03 = hybsnapOrd(sv, 0, 3);
        uint64_t o10 = hybsnapOrd(sv, 1, 0), o11 = hybsnapOrd(sv, 1, 1), o12 = hybsnapOrd(sv, 1, 2);
        test_cond("positions: the scan order is integer order (layout, table 0, table 1; dicts; stores)",
                  HYBSNAP_POS(o02, 0, 0) < HYBSNAP_POS(o02, 1, 0) && HYBSNAP_POS(o02, 1, (1UL << HYBSNAP_POS_IDX_BITS) - 1) < HYBSNAP_POS(o02, 2, 0) &&
                  HYBSNAP_POS(o02, 2, (1UL << HYBSNAP_POS_IDX_BITS) - 1) < HYBSNAP_POS(o03, 0, 0) && HYBSNAP_POS(o03, 2, 0) < HYBSNAP_POS(o10, 0, 0) &&
                  sv->pos_end > HYBSNAP_POS(hybsnapOrd(sv, 1, 3), 2, 0));
        dict *d00 = kvstoreGetDict(stores[0], 0), *d02 = kvstoreGetDict(stores[0], 2), *d03 = kvstoreGetDict(stores[0], 3);
        unsigned long n00 = DICTHT_SIZE(d00->ht_size_exp[0]), n02 = DICTHT_SIZE(d02->ht_size_exp[0]);
        uint64_t h = hybsnapWindowAdvance(sv, HYBSNAP_POS(o00, 1, 0), n00 + 2);
        test_cond("window: the empty slot (no dict) is a gap: a window past dict 0 goes on in dict 2",
                  h == HYBSNAP_POS(o02, 1, 2) &&
                  d00->pauserehash == 1 && d02->pauserehash == 1 && d03->pauserehash == 0);
        h = hybsnapWindowAdvance(sv, HYBSNAP_POS(o02, 1, n02 - 3), 5);
        test_cond("window: a window crossing into the next dict pauses it first and counts from its table 0",
                  h == HYBSNAP_POS(o03, 1, 2) && d03->pauserehash == 1 && d02->pauserehash == 1);
        unsigned long rehashidx = (unsigned long)r12->rehashidx;
        h = hybsnapWindowAdvance(sv, HYBSNAP_POS(o12, 0, 0), (r12n - rehashidx) + 3);
        test_cond("window: a rehashing dict counts table 0 from rehashidx, then table 1",
                  rehashidx > 0 && dictIsRehashing(r12) && h == HYBSNAP_POS(o12, 2, 3) && r12->pauserehash == 1);
        /* The cap, with the thread found past the window (it ran free outside
         * sections and took store 1's dict 1). */
        dict *d11 = kvstoreGetDict(stores[1], 1);
        hybsnapStateStore(d11, HYBSNAP_DICT_SCANNING);
        __atomic_store_n(&hybsnap_lo, HYBSNAP_POS(o00, 1, 0), __ATOMIC_SEQ_CST);
        __atomic_store_n(&hybsnap_claim, HYBSNAP_POS(o11, 1, 5) + 1, __ATOMIC_SEQ_CST);   /* it may be on bucket 5 */
        unsigned long w = sv->window_buckets;
        sv->window_buckets = 8;   /* H stays in store 0, behind the thread */
        hybsnapWindowCap(sv);
        sv->window_buckets = w;
        uint64_t c1 = HYBSNAP_POS(o11, 1, 5) + 1;
        test_cond("cap: a thread found past H gets hi = claim, and the dict it is in is paused",
                  __atomic_load_n(&hybsnap_hi, __ATOMIC_SEQ_CST) == c1 && d11->pauserehash == 1);
        hybsnapSectionOpen();
        hybsnapBucketZone p_in = hybsnapBucketPosition(sv, 1, 1, d11, 0, 3, NULL);
        hybsnapBucketZone p_ahead = hybsnapBucketPosition(sv, 1, 1, d11, 0, 6, NULL);
        hybsnapSectionClose();
        test_cond("cap: below claim the bucket may be being read, at it the thread cannot be",
                  p_in == HYBSNAP_ZONE_INSIDE && p_ahead == HYBSNAP_ZONE_AHEAD);
        (void)o10;
    }
    hybsnapScanAbort(sv);   /* frozen, never started: unfreezes and unpauses */
    hybsnapTestScanRelease(sv);
    hybsnapWindowReset(NULL);

    /* ---- Bucket positions: ahead, inside and behind the window, and the
     * layout phase. Simulated, with no thread running. ---- */
    sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    hybsnapScanFreeze(sv);
    {
        dict *d = kvstoreGetDict(stores[0], 3);   /* populated */
        unsigned long size = DICTHT_SIZE(d->ht_size_exp[0]), mid = size / 2;
        uint64_t o = hybsnapOrd(sv, 0, 3), b0 = HYBSNAP_POS(o, 1, 0);
        test_cond("positions: test dict exists and has at least 8 buckets", d != NULL && size >= 8);
        hybsnapScanAttach(sv, 0, 3, d, 1);            /* the pause, as the guard would */
        hybsnapStateStore(d, HYBSNAP_DICT_SCANNING);   /* as the thread taking it would */
        hybsnapTestWindow(b0, b0 + mid);          /* the thread may read [0, mid) */
        hybsnapSectionOpen();                           /* a command opens its write section */
        hybsnapBucketZone p_ahead = hybsnapBucketPosition(sv, 0, 3, d, 0, mid + 1, NULL);
        hybsnapTestWindow(b0 + mid, b0 + size);   /* as a later section's window that covers it */
        hybsnapBucketZone p_after = hybsnapBucketPosition(sv, 0, 3, d, 0, mid + 1, NULL);
        hybsnapBucketZone p_behind = hybsnapBucketPosition(sv, 0, 3, d, 0, 0, NULL);
        hybsnapSectionClose();
        test_cond("positions: a bucket at or beyond hi is ahead", p_ahead == HYBSNAP_ZONE_AHEAD);
        test_cond("positions: the same bucket is inside once the window covers it", p_after == HYBSNAP_ZONE_INSIDE);
        test_cond("positions: a bucket below lo is behind", p_behind == HYBSNAP_ZONE_BEHIND);

        /* The layout phase: the thread has taken the dict and reads its table
         * sizes, no chain yet (hi just past the layout position). Every bucket
         * of every table is ahead of it. */
        hybsnapTestWindow(HYBSNAP_POS(o, 0, 0), HYBSNAP_POS(o, 0, 0) + 1);
        hybsnapSectionOpen();
        int layout_ahead = 1;
        for (int t = 0; t < 2; t++) {
            if (!d->ht_table[t]) continue;
            unsigned long tsize = DICTHT_SIZE(d->ht_size_exp[t]);
            unsigned long probe[3] = { 0, tsize / 2, tsize - 1 };
            for (int j = 0; j < 3; j++)
                if (hybsnapBucketPosition(sv, 0, 3, d, t, probe[j], NULL) != HYBSNAP_ZONE_AHEAD) layout_ahead = 0;
        }
        hybsnapSectionClose();
        hybsnapWindowReset(NULL);
        test_cond("positions: in the layout phase every bucket of every table is ahead of the window", layout_ahead);
    }
    hybsnapScanAbort(sv);   /* frozen, never started: unfreezes */
    hybsnapTestScanRelease(sv);

    /* ---- A held dict grows into a new table 1: refused while the thread may
     * still read the layout, then table 0 holds still, new keys go to table
     * 1, which is behind the thread and not in its window. Simulated, no
     * thread. ---- */
    {
        dict *d = kvstoreGetDict(stores[1], 0);   /* 100 keys */
        while (dictIsRehashing(d)) dictRehash(d, 1000);
        sv = hybsnapTestScanCreate(stores, HYBSNAP_TEST_STORES, hybsnapTestDispatch, hybsnapTestDictDone, st);
        st->sv = sv;
        hybsnapScanFreeze(sv);
        unsigned long size = DICTHT_SIZE(d->ht_size_exp[0]);
        dictBucket *t0 = d->ht_table[0];
        uint64_t o = hybsnapOrd(sv, 1, 0), lp = HYBSNAP_POS(o, 0, 0);
        hybsnapScanAttach(sv, 1, 0, d, 1);                                  /* the pause, as the guard would */
        hybsnapStateStore(d, HYBSNAP_DICT_SCANNING);  /* as the thread taking it would */
        hybsnapTestWindow(lp, lp + 1);   /* the thread may be reading the layout */
        hybsnapSectionOpen();
        int n = st->inserted[1][0];
        while ((unsigned long)n < size * DICT_BUCKET_SLOTS + 8)   /* past the fill that asks for an expand */
            serverAssert(kvstoreDictAddRaw(stores[1], 0, hybsnapTestKey(1, 0, n++), NULL) != NULL);
        int refused = !dictIsRehashing(d) && d->ht_used[0] == (unsigned long)n;
        hybsnapTestWindow(lp + 1, lp + 1);   /* the layout is read; no bucket inside the window */
        unsigned long used0 = d->ht_used[0];
        serverAssert(kvstoreDictAddRaw(stores[1], 0, hybsnapTestKey(1, 0, n++), NULL) != NULL);
        int grew = dictIsRehashing(d) && d->ht_table[0] == t0 && DICTHT_SIZE(d->ht_size_exp[0]) == size &&
                   DICTHT_SIZE(d->ht_size_exp[1]) > size && d->ht_used[0] == used0 && d->ht_used[1] == 1 &&
                   d->rehashidx == 0;
        for (int i = 0; i < 50; i++)
            serverAssert(kvstoreDictAddRaw(stores[1], 0, hybsnapTestKey(1, 0, n++), NULL) != NULL);
        int t1_only = d->ht_used[0] == used0 && d->ht_used[1] == 51 && d->rehashidx == 0;
        int t; unsigned long i1;
        char *knew = hybsnapTestKey(1, 0, n - 1);
        dictKeyBucket(d, knew, &t, &i1);
        zfree(knew);
        hybsnapBucketZone p1 = hybsnapBucketPosition(sv, 1, 0, d, 1, i1, NULL);
        hybsnapBucketZone p0 = hybsnapBucketPosition(sv, 1, 0, d, 0, size - 1, NULL);
        /* A window over the dict counts table 0 only, then moves to the next dict. */
        uint64_t h = hybsnapWindowAdvance(sv, HYBSNAP_POS(o, 1, 0), size + 3);
        hybsnapSectionClose();
        test_cond("expand while held: refused while the thread may be reading the layout", refused);
        test_cond("expand while held: once the layout is read, the dict grows a table 1 and table 0 holds still", grew);
        test_cond("expand while held: new keys go to table 1, none to table 0, no rehash step", t1_only && t == 1);
        test_cond("expand while held: table 1 is behind the thread, table 0 still the save's", p1 == HYBSNAP_ZONE_BEHIND && p0 == HYBSNAP_ZONE_AHEAD);
        test_cond("expand while held: the window counts table 0 only", HYBSNAP_POS_ORD(h) != o);
        hybsnapScanAbort(sv);   /* frozen, never started: unfreezes and unpauses */
        hybsnapTestScanRelease(sv);
        hybsnapWindowReset(NULL);
        while (dictIsRehashing(d)) dictRehash(d, 1000);
        int all = dictSize(d) == (unsigned long)n;
        for (int i = 0; i < n && all; i++) {
            char *k = hybsnapTestKey(1, 0, i);
            if (kvstoreDictFind(stores[1], 0, k) == NULL) all = 0;
            zfree(k);
        }
        st->inserted[1][0] = n;
        test_cond("expand while held: after the release the rehash completes and every key is found", all && !dictIsRehashing(d));
    }

    /* ---- Empty stores ---- */
    {
        kvstore *empty[2];
        empty[0] = kvstoreCreate(&KvstoreTestType, &noval, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        empty[1] = kvstoreCreate(&KvstoreTestType, &noval, 3, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        atomicSet(st->dispatched, 0);
        st->dispatch_sleep_us = 0;
        hybsnapSave *ectx = hybsnapTestScanCreate(empty, 2, hybsnapTestDispatch, NULL, st);
        st->sv = NULL;
        test_cond("empty: start", hybsnapScanStart(ectx) == C_OK);
        while (!hybsnapScanIsFinished(ectx)) usleep(100);
        hybsnapScanHandleCompletions(ectx);
        atomicGet(st->dispatched, dispatched);
        long et, esc, edn; int64_t ekd;
        hybsnapScanProgress(ectx, &et, &esc, &edn, &ekd);
        test_cond("empty: nothing to scan, nothing visited, zero dispatches", et == 0 && edn == 0 && esc == 0 && dispatched == 0);
        hybsnapTestScanRelease(ectx);
        kvstoreRelease(empty[0]);
        kvstoreRelease(empty[1]);
    }

    for (int s = 0; s < HYBSNAP_TEST_STORES; s++) kvstoreRelease(stores[s]);
    zfree(st);
}

/* ---- Placement / range-aware allocator tests ---- */
/* Take blocks of 'size' from the arena until it has none left of that size.
 * They stay in 'held'; the request that found it full latched the arena. */
static int hybsnapTestFillArena(size_t size, void **held, int n, int cap) {
    for (;;) {
        void *p = zmalloc_hybrid(size);
        if (!zmalloc_in_hybrid_arena(p)) {
            zfree(p);
            return n;
        }
        serverAssert(n < cap);
        held[n++] = p;
    }
}

/* Clear the latch (test aid) and open placement again; the arena still gets
 * no new address space. */
static void hybsnapTestArenaReopen(void) {
    zmalloc_hybrid_arena_set_va_limit(0);
    zmalloc_hybrid_arena_set_active(1);
    zmalloc_hybrid_arena_set_va_limit(1);
}

/* A full arena (zmalloc.h): the request gets forkable memory and placement is
 * latched off. Every entry point is tried on an arena reopened for it. */
static void hybsnapArenaFullTests(void) {
    enum { cap = 4096, big = 8 << 20 };
    void **held = zmalloc(sizeof(void *) * cap);
    int was_active = zmalloc_hybrid_arena_enabled();
    char *small = zmalloc_hybrid(64);   /* taken while the arena has room */
    memset(small, 's', 64);

    /* No new address space; use up the large free blocks the arena holds. */
    zmalloc_hybrid_arena_set_va_limit(1);
    int n = hybsnapTestFillArena(big, held, 0, cap);
    test_cond("full arena: the request that finds it full is served outside it, the arena is latched",
              zmalloc_hybrid_arena_is_full() && !zmalloc_hybrid_arena_enabled());
    zmalloc_hybrid_arena_set_active(1);
    void *q = zmalloc_hybrid(100);
    test_cond("full arena: the latch holds, placement cannot be turned on again",
              !zmalloc_hybrid_arena_enabled() && !zmalloc_in_hybrid_arena(q));
    zfree(q);

    hybsnapTestArenaReopen();
    char *z = zcalloc_hybrid(big);
    test_cond("full arena: zcalloc_hybrid() gives zeroed memory outside the arena",
              !zmalloc_in_hybrid_arena(z) && z[0] == 0 && z[big - 1] == 0 && zmalloc_hybrid_arena_is_full());
    zfree(z);

    hybsnapTestArenaReopen();
    void *t = ztrycalloc_hybrid(big);
    test_cond("full arena: ztrycalloc_hybrid() gives memory outside the arena",
              t != NULL && !zmalloc_in_hybrid_arena(t) && zmalloc_hybrid_arena_is_full());
    zfree(t);

#if defined(HAVE_HYBRID_ARENA) && defined(HAVE_DEFRAG)
    hybsnapTestArenaReopen();
    void *d = zmalloc_hybrid_arena_no_tcache(big);
    test_cond("full arena: the defrag request gets memory outside the arena",
              !zmalloc_in_hybrid_arena(d) && zmalloc_hybrid_arena_is_full());
    zfree_no_tcache(d);
#endif

    /* realloc of an arena block that cannot grow there. */
    hybsnapTestArenaReopen();
    size_t used = zmalloc_used_memory(), old_usable = zmalloc_size(small);
    small = zrealloc(small, big);
    test_cond("full arena: zrealloc() moves the block out, content and used memory right",
              !zmalloc_in_hybrid_arena(small) && small[0] == 's' && small[63] == 's' && zmalloc_hybrid_arena_is_full() &&
              zmalloc_used_memory() == used - old_usable + zmalloc_size(small));
    zfree(small);

    /* The test aid clears the latch: the tests go on with a working arena. */
    zmalloc_hybrid_arena_set_va_limit(0);
    zmalloc_hybrid_arena_set_active(was_active);
    for (int i = 0; i < n; i++) zfree(held[i]);
    zfree(held);
    void *r = zmalloc_hybrid(100);
    test_cond("room again: requests go to the arena", !zmalloc_hybrid_arena_is_full() && (!was_active || zmalloc_in_hybrid_arena(r)));
    zfree(r);
}

static void hybsnapPlacementTests(void) {
    if (!hybsnapArenaExists()) return;
    server.hybrid_snapshot_nofork_max_bytes = 4096;

    /* Generic allocator paths keep arena memory in the arena. */
    {
        char *p = zmalloc_hybrid(100);
        p = zrealloc(p, 5000);
        test_cond("zrealloc() of an arena pointer stays in the arena (grow)", zmalloc_in_hybrid_arena(p));
        p = zrealloc(p, 40);
        test_cond("zrealloc() of an arena pointer stays in the arena (shrink)", zmalloc_in_hybrid_arena(p));
        zfree(p);
        char *q = zmalloc(100);
        q = zrealloc(q, 5000);
        test_cond("zrealloc() of a default pointer stays outside the arena", !zmalloc_in_hybrid_arena(q));
        zfree(q);

        const int N = 2000;
        void **a = zmalloc(sizeof(void*) * N);
        for (int i = 0; i < N; i++) a[i] = zmalloc_hybrid(64);
        for (int i = 0; i < N; i++) zfree(a[i]);                     /* generic zfree */
        int leaked = 0;
        for (int i = 0; i < N; i++) { a[i] = zmalloc(64); if (zmalloc_in_hybrid_arena(a[i])) leaked++; }
        for (int i = 0; i < N; i++) zfree(a[i]);
        test_cond("arena blocks freed with plain zfree() never come back from zmalloc()", leaked == 0);
        for (int i = 0; i < N; i++) a[i] = zmalloc_hybrid(64);
        for (int i = 0; i < N; i++) zfree_with_size(a[i], 64);       /* sized generic free */
        leaked = 0;
        for (int i = 0; i < N; i++) { a[i] = zmalloc(64); if (zmalloc_in_hybrid_arena(a[i])) leaked++; }
        for (int i = 0; i < N; i++) zfree(a[i]);
        test_cond("arena blocks freed with zfree_with_size() never come back from zmalloc()", leaked == 0);
        zfree(a);
#if defined(HAVE_HYBRID_ARENA) && defined(HAVE_DEFRAG)
        void *nt = zmalloc_hybrid_arena_no_tcache(300);   /* the no-tcache entry points exist only with the arena and defrag */
        test_cond("zmalloc_hybrid_arena_no_tcache() allocates in the arena", zmalloc_in_hybrid_arena(nt));
        zfree_no_tcache(nt);
#endif
    }

    /* sds growth through the sds API keeps the arena. */
    {
        sds s = sdsnewlen("x", 1);
        sds t = hybsnapSdsMove(s, 1);
        test_cond("sds moved into the arena", zmalloc_in_hybrid_arena(sdsAllocPtr(t)));
        t = sdsMakeRoomFor(t, 20000);
        test_cond("sdsMakeRoomFor() on an arena sds stays in the arena", zmalloc_in_hybrid_arena(sdsAllocPtr(t)));
        sdsfree(t);
    }

    /* Classification table. */
    test_cond("classify: small raw string is NOFORK", hybsnapClassify(OBJ_STRING, OBJ_ENCODING_RAW, 100) == HYBSNAP_NOFORK);
    test_cond("classify: 4096-byte raw string is NOFORK", hybsnapClassify(OBJ_STRING, OBJ_ENCODING_RAW, 4096) == HYBSNAP_NOFORK);
    test_cond("classify: 4097-byte raw string is FORK", hybsnapClassify(OBJ_STRING, OBJ_ENCODING_RAW, 4097) == HYBSNAP_FORK);
    test_cond("classify: INT / EMBSTR are NOFORK regardless of size",
              hybsnapClassify(OBJ_STRING, OBJ_ENCODING_INT, 0) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_STRING, OBJ_ENCODING_EMBSTR, 100000) == HYBSNAP_NOFORK);
    test_cond("classify: small listpack hash/set/zset/list are NOFORK",
              hybsnapClassify(OBJ_HASH, OBJ_ENCODING_LISTPACK, 100) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_HASH, OBJ_ENCODING_LISTPACK_EX, 100) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_SET, OBJ_ENCODING_LISTPACK, 100) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_SET, OBJ_ENCODING_INTSET, 100) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_ZSET, OBJ_ENCODING_LISTPACK, 100) == HYBSNAP_NOFORK &&
              hybsnapClassify(OBJ_LIST, OBJ_ENCODING_LISTPACK, 100) == HYBSNAP_NOFORK);
    test_cond("classify: multi-allocation encodings and other types are FORK",
              hybsnapClassify(OBJ_HASH, OBJ_ENCODING_HT, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_SET, OBJ_ENCODING_HT, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_ZSET, OBJ_ENCODING_SKIPLIST, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_LIST, OBJ_ENCODING_QUICKLIST, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_STREAM, OBJ_ENCODING_STREAM, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_MODULE, OBJ_ENCODING_RAW, 10) == HYBSNAP_FORK &&
              hybsnapClassify(OBJ_ARRAY, OBJ_ENCODING_SLICED_ARRAY, 10) == HYBSNAP_FORK);

    /* Placement through kvobjSet(). */
    sds key = sdsnew("placement-key");
    char buf[20000];
    memset(buf, 'v', sizeof(buf));
    {
        kvobj *kv = kvobjSet(key, createRawStringObject(buf, 100), 0);
        test_cond("kvobj header (raw string) is in the arena", zmalloc_in_hybrid_arena(kv));
        test_cond("small raw string value moved into the arena", zmalloc_in_hybrid_arena(sdsAllocPtr(kv->ptr)) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        test_cond("value content preserved after the move", sdslen(kv->ptr) == 100 && memcmp(kv->ptr, buf, 100) == 0);
        /* Unbounded in-place growth keeps the arena; the policy hook moves it out. */
        kv->ptr = sdscatlen(kv->ptr, buf, 10000);
        test_cond("grown string still in the arena before the policy hook", zmalloc_in_hybrid_arena(sdsAllocPtr(kv->ptr)));
        hybsnapEnsureValueArena(kv);
        test_cond("hybsnapEnsureValueArena() moves a string over the threshold out of the arena",
                  !zmalloc_in_hybrid_arena(sdsAllocPtr(kv->ptr)) && zmalloc_in_hybrid_arena(kv) && hybsnapKeyClass(kv) == HYBSNAP_FORK);
        test_cond("content preserved after moving out", sdslen(kv->ptr) == 10100 && memcmp(kv->ptr, buf, 100) == 0);
        decrRefCount(kv);
    }
    {
        kvobj *kv = kvobjSet(key, createRawStringObject(buf, 10000), 0);
        test_cond("large raw string: header in arena, value outside, class FORK",
                  zmalloc_in_hybrid_arena(kv) && !zmalloc_in_hybrid_arena(sdsAllocPtr(kv->ptr)) && hybsnapKeyClass(kv) == HYBSNAP_FORK);
        decrRefCount(kv);
    }
    {
        kvobj *kv = kvobjSet(key, createStringObject("tiny", 4), 0);
        test_cond("embstr value: header in arena, class NOFORK",
                  kv->encoding == OBJ_ENCODING_EMBSTR && zmalloc_in_hybrid_arena(kv) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        decrRefCount(kv);
        kv = kvobjSet(key, createStringObjectFromLongLongForValue(1234567), 0);
        test_cond("int value: header in arena, class NOFORK",
                  kv->encoding == OBJ_ENCODING_INT && zmalloc_in_hybrid_arena(kv) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        decrRefCount(kv);
    }
    {
        robj *o = createObject(OBJ_HASH, lpNew(0));
        o->encoding = OBJ_ENCODING_LISTPACK;
        o->ptr = lpAppend(o->ptr, (unsigned char*)"field", 5);
        o->ptr = lpAppend(o->ptr, (unsigned char*)"value", 5);
        kvobj *kv = kvobjSet(key, o, 0);
        test_cond("small listpack hash moved into the arena", zmalloc_in_hybrid_arena(kv->ptr) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        unsigned char *p = lpFirst(kv->ptr);
        int64_t l; unsigned char *sv = lpGet(p, &l, NULL);
        test_cond("listpack content preserved", sv && l == 5 && memcmp(sv, "field", 5) == 0);
        /* Grow in place past the threshold: stays in the arena, class stays NOFORK by placement. */
        kv->ptr = lpAppend(kv->ptr, (unsigned char*)buf, 6000);
        test_cond("listpack grown in place stays in the arena", zmalloc_in_hybrid_arena(kv->ptr) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        hybsnapEnsureValueArena(kv);
        test_cond("policy hook moves an oversized listpack out", !zmalloc_in_hybrid_arena(kv->ptr) && hybsnapKeyClass(kv) == HYBSNAP_FORK);
        decrRefCount(kv);
    }
    {
        /* Listpack with field TTLs: struct and listpack go together, by the listpack's size. */
        robj *o = createObject(OBJ_HASH, lpNew(0));
        o->encoding = OBJ_ENCODING_LISTPACK;
        o->ptr = lpAppend(o->ptr, (unsigned char*)"field", 5);
        o->ptr = lpAppend(o->ptr, (unsigned char*)"value", 5);
        hashTypeConvert(NULL, o, OBJ_ENCODING_LISTPACK_EX);
        kvobj *kv = kvobjSet(key, o, 0);
        listpackEx *lpt = kv->ptr;
        test_cond("small listpackEx hash: struct and listpack in the arena, class NOFORK",
                  zmalloc_in_hybrid_arena(lpt) && zmalloc_in_hybrid_arena(lpt->lp) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK);
        lpt->lp = lpAppend(lpt->lp, (unsigned char*)buf, 6000);
        hybsnapEnsureValueArena(kv);
        lpt = kv->ptr;
        test_cond("policy hook moves an oversized listpackEx out, struct and listpack",
                  !zmalloc_in_hybrid_arena(lpt) && !zmalloc_in_hybrid_arena(lpt->lp) && hybsnapKeyClass(kv) == HYBSNAP_FORK);
        test_cond("listpackEx content and meta preserved", lpt->meta.trash == 1 && lpLength(lpt->lp) == 4);
        decrRefCount(kv);

        o = createObject(OBJ_HASH, lpNew(0));
        o->encoding = OBJ_ENCODING_LISTPACK;
        o->ptr = lpAppend(o->ptr, (unsigned char*)"field", 5);
        o->ptr = lpAppend(o->ptr, (unsigned char*)buf, 6000);
        hashTypeConvert(NULL, o, OBJ_ENCODING_LISTPACK_EX);
        lpt = o->ptr;
        test_cond("large listpack hash gaining field TTLs stays outside the arena, struct too",
                  !zmalloc_in_hybrid_arena(lpt) && !zmalloc_in_hybrid_arena(lpt->lp));
        decrRefCount(o);
    }
    {
        robj *o = createIntsetObject();
        uint8_t ok;
        for (int64_t i = 0; i < 50; i++) o->ptr = intsetAdd(o->ptr, i * 7, &ok);
        kvobj *kv = kvobjSet(key, o, 0);
        test_cond("intset moved into the arena", zmalloc_in_hybrid_arena(kv->ptr) && hybsnapKeyClass(kv) == HYBSNAP_NOFORK && intsetLen(kv->ptr) == 50);
        decrRefCount(kv);
    }
    {
        robj *o = createSetObject();   /* hashtable encoding */
        kvobj *kv = kvobjSet(key, o, 0);
        test_cond("hashtable set: header in arena, dict outside, class FORK",
                  zmalloc_in_hybrid_arena(kv) && !zmalloc_in_hybrid_arena(kv->ptr) && hybsnapKeyClass(kv) == HYBSNAP_FORK);
        decrRefCount(kv);
    }
    sdsfree(key);

    /* Keyspace-style dicts (hybrid_arena_alloc) put struct, tables and entry nodes in the arena. */
    {
        dictType nofork = KvstoreDictTestType;
        nofork.no_value = 1;
        nofork.hybrid_arena_alloc = 1;
        dictType plain = KvstoreDictTestType;
        plain.no_value = 1;
        kvstore *ks = kvstoreCreate(&KvstoreTestType, &nofork, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        kvstore *kp = kvstoreCreate(&KvstoreTestType, &plain, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        dictSetResizeEnabled(DICT_RESIZE_ENABLE);
        for (int i = 0; i < 3000; i++) {
            serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
            serverAssert(kvstoreDictAddRaw(kp, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        }
        dict *ds = kvstoreGetDict(ks, 0), *dp = kvstoreGetDict(kp, 0);
        while (dictIsRehashing(ds)) dictRehash(ds, 100);
        test_cond("hybrid_arena_alloc dict: kvstore struct, dict struct and bucket array are in the arena",
                  zmalloc_in_hybrid_arena(ks) && zmalloc_in_hybrid_arena(ds) && zmalloc_in_hybrid_arena(ds->ht_table[0]));
        test_cond("default dict: struct and bucket array are outside the arena",
                  !zmalloc_in_hybrid_arena(kp) && !zmalloc_in_hybrid_arena(dp) && !zmalloc_in_hybrid_arena(dp->ht_table[0]));
        /* Force another expand (rehash allocates a new table) and check it too. */
        for (int i = 3000; i < 9000; i++)
            serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        test_cond("hybrid_arena_alloc dict: table allocated by rehash is in the arena",
                  zmalloc_in_hybrid_arena(ds->ht_table[0]) && (ds->ht_table[1] == NULL || zmalloc_in_hybrid_arena(ds->ht_table[1])));
        kvstoreRelease(ks);
        kvstoreRelease(kp);
        /* Child buckets: a link is the address of a slot, so a key of a chain
         * tells where its bucket was allocated. */
        nofork.hashFunction = plain.hashFunction = hybsnapTestFewBucketsHash;
        nofork.keyCompare = plain.keyCompare = hybsnapTestKeyCompare;
        ks = kvstoreCreate(&KvstoreTestType, &nofork, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        kp = kvstoreCreate(&KvstoreTestType, &plain, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
        for (int i = 0; i < 200; i++) {
            serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
            serverAssert(kvstoreDictAddRaw(kp, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        }
        ds = kvstoreGetDict(ks, 0), dp = kvstoreGetDict(kp, 0);
        int in = 0, out = 0;
        for (int i = 0; i < 200; i++) {
            char *k = hybsnapTestKey(0, 0, i);
            in += zmalloc_in_hybrid_arena(dictFindLink(ds, k, NULL));
            out += !zmalloc_in_hybrid_arena(dictFindLink(dp, k, NULL));
            zfree(k);
        }
        test_cond("hybrid_arena_alloc dict: child buckets are in the arena, a default dict's are not",
                  dictChildBuckets(ds) > 20 && in == 200 && dictChildBuckets(dp) > 20 && out == 200);
        kvstoreRelease(ks);
        kvstoreRelease(kp);
    }
    hybsnapArenaFullTests();
}

/* ---- Store hook tests (kvstore level: entries are plain C strings) ---- */

struct hookTestState { int guards, enters, prepares; const char *last; };

static int hookTestGuard(void *priv, kvstore *kvs, int didx, int write) {
    struct hookTestState *h = priv;
    h->guards++;
    if (!write) return 0;
    kvstoreDictSnapshotAttach(kvs, didx);
    return 1;
}

static void hookTestEnter(void *priv) { ((struct hookTestState *)priv)->enters++; }

static void hookTestPrepare(void *priv, int didx, dict *d, const void *key) {
    UNUSED(didx); UNUSED(d);
    struct hookTestState *h = priv;
    h->prepares++;
    h->last = key;
}

/* The store's side of the contract (kvstore.h, SNAPSHOT HOOKS): which access
 * asks which hook, and that every structural write is prepared exactly once. */
static void hybsnapStoreHookTests(void) {
    dictType noval = KvstoreDictTestType;
    noval.no_value = 1;
    noval.keyCompare = hybsnapTestKeyCompare;
    kvstore *ks = kvstoreCreate(&KvstoreTestType, &noval, HYBSNAP_TEST_DICT_BITS, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
    for (int i = 0; i < 20; i++) serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
    struct hookTestState h = {0};
    kvstoreSnapshotHooks hooks = { .guard = hookTestGuard, .enter = hookTestEnter, .prepare = hookTestPrepare };
    kvstoreSetSnapshotHooks(ks, &hooks, &h);

    dictEntry *de = kvstoreDictFind(ks, 0, "k:0:0:5");
    test_cond("hooks: a read asks the guard, attaches nothing and prepares nothing",
              de && h.guards == 1 && h.prepares == 0 && !kvstoreDictSnapshotIsAttached(ks, 0));
    dictEntryLink bucket = NULL;
    dictEntryLink link = kvstoreDictFindLink(ks, 0, "k:0:0:5", &bucket);
    test_cond("hooks: a write lookup attaches the dict through the guard and prepares the key",
              link && h.guards == 2 && h.enters == 0 && h.prepares == 1 && !strcmp(h.last, "k:0:0:5") &&
              kvstoreDictSnapshotIsAttached(ks, 0));

    link = kvstoreDictFindLink(ks, 0, "k:0:0:new", &bucket);
    kvstoreDictSetAtLink(ks, 0, zstrdup("k:0:0:new"), &bucket, 1);
    test_cond("hooks: an add at the bucket of a write lookup is prepared once, by the lookup",
              link == NULL && h.prepares == 2 && !strcmp(h.last, "k:0:0:new") && kvstoreDictSize(ks, 0) == 21);
    kvstoreDictSetAtLink(ks, 0, zstrdup("k:0:0:new2"), NULL, 1);
    int after_set = h.prepares;
    serverAssert(kvstoreDictAddRaw(ks, 0, zstrdup("k:0:0:new3"), NULL) != NULL);
    test_cond("hooks: an add without a bucket is prepared",
              after_set == 3 && h.prepares == 4 && !strcmp(h.last, "k:0:0:new3") && kvstoreDictSize(ks, 0) == 23);

    int table;
    int miss_del = kvstoreDictDelete(ks, 0, "k:0:0:none");
    dictEntryLink miss_link = kvstoreDictTwoPhaseUnlinkFind(ks, 0, "k:0:0:none", &table);
    test_cond("hooks: deleting a key the dict lacks prepares nothing",
              miss_del == DICT_ERR && miss_link == NULL && h.prepares == 4);
    link = kvstoreDictTwoPhaseUnlinkFind(ks, 0, "k:0:0:7", &table);
    serverAssert(link != NULL);
    int after_find = h.prepares;
    kvstoreDictTwoPhaseUnlinkFree(ks, 0, link, table);
    int del = kvstoreDictDelete(ks, 0, "k:0:0:8");
    test_cond("hooks: a delete is prepared once, a two-phase unlink at its find",
              after_find == 5 && del == DICT_OK && h.prepares == 6 && kvstoreDictFind(ks, 0, "k:0:0:7") == NULL &&
              kvstoreDictSize(ks, 0) == 21 && kvstoreSize(ks) == 21);
    test_cond("hooks: every access to the attached dict took the enter hook, none the guard",
              h.guards == 2 && h.enters == 10);

    kvstoreDictSnapshotDetach(kvstoreGetDict(ks, 0));
    kvstoreSetSnapshotHooks(ks, NULL, NULL);
    serverAssert(kvstoreDictDelete(ks, 0, "k:0:0:9") == DICT_OK);
    test_cond("hooks: detached and off, no hook is called",
              !kvstoreDictSnapshotIsAttached(ks, 0) && h.guards == 2 && h.enters == 10 && h.prepares == 6 &&
              kvstoreDictSize(ks, 0) == 20);
    kvstoreRelease(ks);
}

/* Test 'prepare' hook of a scan over plain keys (no epoch): a key the dict
 * holds counts as dispatched before the write. Only for a write that deletes
 * the key, with the thread held away from its dict. */
static void hybsnapTestPrepareEmit(void *priv, int didx, dict *d, const void *key) {
    struct hybsnapGuardPriv *g = priv;
    struct hybsnapScanTestState *st = g->user;
    dictEntry *de = dictFind(d, key);
    int ps, pd, pi;
    if (!de || sscanf(dictGetKey(de), "k:%d:%d:%d", &ps, &pd, &pi) != 3) return;
    st->seen[g->s][didx][pi] = 1;
    atomicIncr(st->dispatched, 1);
}

/* The save holds a reference on every fork-instant dict and walks
 * its own table of them. One emptied during the save stays in its store
 * until the save completes it. */
static void hybsnapRefcountTests(void) {
    dictType noval = KvstoreDictTestType;
    noval.no_value = 1;
    noval.keyCompare = hybsnapTestKeyCompare;
    kvstore *stores[1];
    stores[0] = kvstoreCreate(&KvstoreTestType, &noval, HYBSNAP_TEST_DICT_BITS, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
    kvstore *ks = stores[0];
    /* dict 0 and 3: fork-instant content; dict 1: allocated but empty; dict 2: not allocated. */
    for (int i = 0; i < 50; i++) {
        serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        serverAssert(kvstoreDictAddRaw(ks, 3, hybsnapTestKey(0, 3, i), NULL) != NULL);
    }
    serverAssert(kvstoreDictAddRaw(ks, 1, hybsnapTestKey(0, 1, 0), NULL) != NULL);
    serverAssert(kvstoreDictDelete(ks, 1, "k:0:1:0") == DICT_OK);
    struct hybsnapScanTestState *st = zcalloc(sizeof(*st));
    st->inserted[0][0] = st->inserted[0][3] = 50;
    st->stores = stores;
    void *privs[1] = { st };
    kvstoreSnapshotHooks hooks = { .enter = hybsnapHookEnter, .prepare = hybsnapTestPrepareEmit };
    long dispatched, bad, t, sc, dn;
    int64_t kd;

    /* A window of one bucket: each save below starts inside a section, so the
     * thread reads a bucket of dict 0 per guard hook and never reaches dict 3
     * before the section closes. */
    unsigned long saved_w = hybsnapGetWindowBuckets();
    hybsnapSetWindowBuckets(1);

    /* ---- A: the table and the references ---- */
    hybsnapSave *sv = hybsnapTestScanCreate(stores, 1, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    hybsnapScanSetHooks(sv, &hooks, privs);
    hybsnapSectionOpen();   /* the thread starts capped */
    test_cond("refs: start with a section open", hybsnapScanStart(sv) == C_OK);
    dict *d0 = kvstoreGetDict(ks, 0), *d3 = kvstoreGetDict(ks, 3);
    test_cond("refs: the save holds one reference on every non-empty dict, none on an empty one",
              kvstoreDictRefcount(d0) == 2 && kvstoreDictRefcount(d3) == 2 && kvstoreDictRefcount(kvstoreGetDict(ks, 1)) == 1);
    test_cond("refs: an empty or missing dict holds nothing of the save: DONE from the start",
              hybsnapScanDictState(sv, 0, 3) == HYBSNAP_DICT_PENDING && hybsnapScanDictState(sv, 0, 1) == HYBSNAP_DICT_DONE &&
              !hybsnapScanDictNotDone(sv, 0, 2));
    serverAssert(kvstoreDictAddRaw(ks, 1, hybsnapTestKey(0, 1, 5), NULL) != NULL);   /* post-fork keys the dispatch would flag as bad */
    serverAssert(kvstoreDictAddRaw(ks, 2, hybsnapTestKey(0, 2, 5), NULL) != NULL);
    test_cond("refs: writes to dicts outside the table attach nothing",
              hybsnapScanDictState(sv, 0, 1) == HYBSNAP_DICT_DONE && hybsnapScanDictState(sv, 0, 2) == HYBSNAP_DICT_DONE &&
              !kvstoreDictSnapshotIsAttached(ks, 1) && !kvstoreDictSnapshotIsAttached(ks, 2) &&
              hybsnapMeta(kvstoreGetDict(ks, 1))->snapshot_priv == NULL && hybsnapMeta(kvstoreGetDict(ks, 2))->snapshot_priv == NULL);
    /* A write to a table dict the thread has not reached attaches it: the key is emitted, then deleted in place. */
    serverAssert(kvstoreDictDelete(ks, 3, "k:0:3:7") == DICT_OK);
    test_cond("refs: the write attached dict 3", kvstoreDictSnapshotIsAttached(ks, 3) && kvstoreDictSize(ks, 3) == 49);
    hybsnapSectionClose();
    while (!hybsnapScanIsFinished(sv)) { hybsnapScanHandleCompletions(sv); usleep(100); }
    hybsnapScanHandleCompletions(sv);
    atomicGet(st->dispatched, dispatched);
    atomicGet(st->bad, bad);
    hybsnapScanProgress(sv, &t, &sc, &dn, &kd);
    test_cond("refs: the fork-instant keys of both dicts were dispatched, the deleted one included; the post-fork ones never",
              dispatched == 100 && bad == 0 && kd == 99 && st->seen[0][3][7]);
    test_cond("refs: two table entries, both completed, both still their store's",
              t == 2 && sc == 2 && dn == 2 && st->done_calls[0][0] == 1 && st->done_calls[0][3] == 1 &&
              !hybsnapScanDictNotDone(sv, 0, 3) &&
              kvstoreGetDict(ks, 3) == d3 && kvstoreDictRefcount(d3) == 1 && kvstoreSize(ks) == 101);
    hybsnapTestScanRelease(sv);

    /* ---- B: a table dict that empties under the save, in a store that frees empty dicts ---- */
    kvstore *fs = kvstoreCreate(&KvstoreTestType, &noval, HYBSNAP_TEST_DICT_BITS, KVSTORE_ALLOCATE_DICTS_ON_DEMAND | KVSTORE_FREE_EMPTY_DICTS);
    kvstore *fstores[1] = { fs };
    serverAssert(kvstoreDictAddRaw(fs, 3, hybsnapTestKey(0, 3, 0), NULL) != NULL);
    for (int i = 0; i < 20; i++) serverAssert(kvstoreDictAddRaw(fs, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
    memset(st->seen, 0, sizeof(st->seen));
    memset(st->done_calls, 0, sizeof(st->done_calls));
    atomicSet(st->dispatched, 0);
    atomicSet(st->bad, 0);
    st->inserted[0][0] = 20;
    st->inserted[0][1] = st->inserted[0][2] = 0;
    st->inserted[0][3] = 1;
    st->stores = fstores;
    sv = hybsnapTestScanCreate(fstores, 1, hybsnapTestDispatch, hybsnapTestDictDone, st);
    st->sv = sv;
    hybsnapScanSetHooks(sv, &hooks, privs);
    hybsnapSectionOpen();
    test_cond("refs: second save starts", hybsnapScanStart(sv) == C_OK);
    dict *f3 = kvstoreGetDict(fs, 3);
    serverAssert(kvstoreDictDelete(fs, 3, "k:0:3:0") == DICT_OK);   /* emitted, then deleted in place: the dict is empty */
    kvstoreFreeDictIfNeeded(fs, 3);
    /* The save's reference keeps the emptied dict: it goes when the save completes it. */
    test_cond("refs: the emptied dict stays in its store until the save completes it",
              kvstoreGetDict(fs, 3) == f3 && kvstoreDictSize(fs, 3) == 0 && kvstoreDictRefcount(f3) == 2 &&
              hybsnapScanDictState(sv, 0, 3) == HYBSNAP_DICT_PENDING && kvstoreSize(fs) == 20);
    hybsnapSectionClose();
    while (!hybsnapScanIsFinished(sv)) { hybsnapScanHandleCompletions(sv); usleep(100); }
    hybsnapScanHandleCompletions(sv);
    atomicGet(st->dispatched, dispatched);
    atomicGet(st->bad, bad);
    test_cond("refs: its fork-instant key was dispatched before the delete; the dict is freed at completion",
              dispatched == 21 && bad == 0 && kvstoreGetDict(fs, 3) == NULL);
    hybsnapTestScanRelease(sv);
    hybsnapSetWindowBuckets(saved_w);
    kvstoreRelease(fs);
    kvstoreRelease(ks);
    zfree(st);
}

/* ---- Save epochs: the kvobj layout, and the scan skipping stamped keys ---- */

/* Is the epoch where the layout says, within the allocation, the key and the
 * embedded value intact, and the accounted size consistent? */
static int hybsnapTestEpochLayoutOk(kvobj *kv, const char *key, const char *val, uint32_t epoch) {
    char *alloc = kvobjGetAllocPtr(kv);
    size_t usable = zmalloc_size(alloc);
    if (strcmp(kvobjGetKey(kv), key) != 0) return 0;
    if (val && (kv->type != OBJ_STRING || strcmp(kv->ptr, val) != 0)) return 0;
    if (kvobjGetEpoch(kv) != (kvobjBits(kv)->has_epoch ? epoch : 0)) return 0;
    if (kvobjBits(kv)->has_epoch) {
        char *end;
        if (kv->encoding == OBJ_ENCODING_EMBSTR) end = (char *)kv->ptr + sdsalloc(kv->ptr) + 1 + sizeof(uint32_t);
        else end = kvobjGetKey(kv) + sdslen(kvobjGetKey(kv)) + 1 + sizeof(uint32_t);
        if (end > alloc + usable) return 0;
    }
    /* kvobjAllocSize adds the value's own allocation for a raw string: compare the header part only. */
    size_t hdr = kvobjAllocSize(kv) - (kv->encoding == OBJ_ENCODING_RAW ? sdsAllocSize(kv->ptr) : 0);
    return hdr <= usable;
}

static void hybsnapEpochLayoutTests(void) {
    int saved_on = server.hybrid_snapshot;
    uint32_t saved_stamp = hybsnap_epoch_stamp;
    hybsnap_epoch_stamp = 77;
    char longkey[201];
    memset(longkey, 'L', 200);
    longkey[200] = '\0';
    const char *keys[2] = { "k", longkey };
    int ok_layout = 1, ok_mode = 1, ok_set = 1, saw_embstr_epoch = 0, saw_raw_epoch = 0;
    char val[41];
    for (int on = 0; on < 2; on++) {
        server.hybrid_snapshot = on;
        for (int k = 0; k < 2; k++) {
            for (int vlen = 1; vlen <= 40; vlen++) {
                memset(val, 'a' + (vlen % 26), vlen);
                val[vlen] = '\0';
                sds key = sdsnew(keys[k]);
                /* EMBSTR when the key and value fit a cache line, else RAW. */
                kvobj *kv = kvobjSet(key, createStringObject(val, vlen), 0);
                int has = kvobjBits(kv)->has_epoch;
                if (has != on) ok_mode = 0;
                if (has && kv->encoding == OBJ_ENCODING_EMBSTR) saw_embstr_epoch = 1;
                if (has && kv->encoding == OBJ_ENCODING_RAW) saw_raw_epoch = 1;
                if (!hybsnapTestEpochLayoutOk(kv, keys[k], val, 77)) ok_layout = 0;
                if (has) {
                    kvobjSetEpoch(kv, 123);
                    if (kvobjGetEpoch(kv) != 123 || strcmp(kv->ptr, val) != 0) ok_set = 0;
                }
                decrRefCount(kv);
                sdsfree(key);
            }
        }
    }
    test_cond("epoch: none with the feature off, always one with it on, for EMBSTR and RAW, short and long keys", ok_mode && saw_embstr_epoch && saw_raw_epoch);
    test_cond("epoch: the epoch, the key and the embedded value fit the allocation; the accounted size too", ok_layout);
    test_cond("epoch: a stamp is written in place and leaves the value as it was", ok_set);
    server.hybrid_snapshot = saved_on;
    hybsnap_epoch_stamp = saved_stamp;
}

/* The accounted size (kvobjAllocSize, what MEMORY USAGE reports) with an
 * epoch: an EMBSTR accounts its whole allocation with or without one (its
 * value gives the 4 bytes up); any other kvobj accounts exactly 4 bytes more. */
static void hybsnapEpochAccountingTests(void) {
    int saved_on = server.hybrid_snapshot;
    uint32_t saved_stamp = hybsnap_epoch_stamp;
    hybsnap_epoch_stamp = 55;
    char longkey[201];
    memset(longkey, 'L', 200);
    longkey[200] = '\0';
    const char *keys[2] = { "k", longkey };
    int ok_embstr = 1, ok_other = 1, n_embstr = 0, n_other = 0;
    char val[41];
    for (int meta = 0; meta < 2; meta++) {
        uint32_t mbits = meta ? KEY_META_MASK_EXPIRE : 0;
        for (int k = 0; k < 2; k++) {
            for (int vlen = 0; vlen <= 41; vlen++) {
                sds key = sdsnew(keys[k]);
                kvobj *kv[2];
                for (int e = 0; e < 2; e++) {
                    server.hybrid_snapshot = e;
                    robj *v;
                    if (vlen == 41) {
                        v = createHashObject();   /* a separate value of another type */
                    } else {
                        memset(val, 'a' + (vlen % 26), vlen);
                        val[vlen] = '\0';
                        v = createStringObject(val, vlen);
                    }
                    kv[e] = kvobjSet(key, v, mbits);
                    if (meta) kv[e] = kvobjSetExpire(kv[e], 1234);
                }
                if (kvobjBits(kv[0])->has_epoch || !kvobjBits(kv[1])->has_epoch || kv[0]->encoding != kv[1]->encoding) ok_other = 0;
                if (kvobjGetExpire(kv[1]) != (meta ? 1234 : -1) || kvobjGetEpoch(kv[1]) != 55) ok_other = 0;
                if (kv[0]->encoding == OBJ_ENCODING_EMBSTR) {
                    n_embstr++;
                    for (int e = 0; e < 2; e++)
                        if (kvobjAllocSize(kv[e]) != zmalloc_size(kvobjGetAllocPtr(kv[e]))) ok_embstr = 0;
                } else {
                    n_other++;
                    if (kvobjAllocSize(kv[1]) != kvobjAllocSize(kv[0]) + sizeof(uint32_t)) ok_other = 0;
                }
                decrRefCount(kv[0]);
                decrRefCount(kv[1]);
                sdsfree(key);
            }
        }
    }
    test_cond("epoch: an EMBSTR accounts its whole allocation with and without an epoch", ok_embstr && n_embstr > 0);
    test_cond("epoch: RAW strings and other types account exactly 4 bytes more with an epoch, with and without an expire slot", ok_other && n_other > 0);
    server.hybrid_snapshot = saved_on;
    hybsnap_epoch_stamp = saved_stamp;
}

#define HYBSNAP_TEST_EPOCH_KEYS 300
struct hybsnapEpochTestState { int seen[HYBSNAP_TEST_EPOCH_KEYS + 1]; redisAtomic int bad, dispatched; };

static void hybsnapTestEpochDispatch(void *priv, int s, int didx, kvobj *kv) {
    UNUSED(s);
    UNUSED(didx);
    struct hybsnapEpochTestState *et = priv;
    int i;
    if (sscanf(kvobjGetKey(kv), "e:%d", &i) != 1 || i < 0 || i > HYBSNAP_TEST_EPOCH_KEYS || et->seen[i]) atomicIncr(et->bad, 1);
    else et->seen[i] = 1;
    atomicIncr(et->dispatched, 1);
}

/* The scan over kvobj keys: those with an older epoch are dispatched, those
 * stamped with the save's epoch (emitted ahead) and those created after the
 * freeze are not. */
static void hybsnapEpochScanTests(void) {
    int saved_on = server.hybrid_snapshot;
    dictType kvt = dbDictType;
    kvt.keyDestructor = NULL;   /* the keys are freed below */
    kvt.resizeAllowed = NULL;
    kvt.prefetchEntryValue = NULL;
    kvstore *ks[1] = { kvstoreCreate(&KvstoreTestType, &kvt, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND) };
    kvobj *kv[HYBSNAP_TEST_EPOCH_KEYS + 1];
    server.hybrid_snapshot = 1;   /* every key: an earlier save's epoch */
    for (int i = 0; i < HYBSNAP_TEST_EPOCH_KEYS; i++) {
        sds key = sdscatfmt(sdsempty(), "e:%i", i);
        kv[i] = kvobjCreate(OBJ_STRING, key, sdsnew("v"), 0);
        sdsfree(key);
        serverAssert(kvstoreDictAddRaw(ks[0], 0, kv[i], NULL) != NULL);
    }
    struct hybsnapEpochTestState *et = zcalloc(sizeof(*et));
    hybsnapSave *sv = hybsnapTestScanCreate(ks, 1, hybsnapTestEpochDispatch, NULL, et);
    sv->skip_stamped = 1;
    hybsnapScanFreeze(sv);
    /* Every third key is emitted ahead and stamped, as the prepare hook does. */
    dict *d = kvstoreGetDict(ks[0], 0);
    int stamped = 0, older = 1;
    for (int i = 0; i < HYBSNAP_TEST_EPOCH_KEYS; i += 3) {
        if (kvobjGetEpoch(kv[i]) >= sv->epoch) older = 0;
        kvobjSetEpoch(kv[i], sv->epoch);
        stamped++;
    }
    /* A key born after the fork instant. */
    sds key = sdscatfmt(sdsempty(), "e:%i", HYBSNAP_TEST_EPOCH_KEYS);
    kv[HYBSNAP_TEST_EPOCH_KEYS] = kvobjCreate(OBJ_STRING, key, sdsnew("v"), 0);
    sdsfree(key);
    serverAssert(dictAdd(d, kv[HYBSNAP_TEST_EPOCH_KEYS], NULL) == DICT_OK);
    test_cond("epoch: a key from before the freeze is older than the scan's epoch, a new kvobj gets it", older &&
              kvobjGetEpoch(kv[HYBSNAP_TEST_EPOCH_KEYS]) == sv->epoch);
    serverAssert(hybsnapScanStartThread(sv) == C_OK);
    while (!hybsnapScanIsFinished(sv)) usleep(100);
    hybsnapScanHandleCompletions(sv);
    int ok = 1;
    for (int i = 0; i <= HYBSNAP_TEST_EPOCH_KEYS; i++) {
        int expect = i < HYBSNAP_TEST_EPOCH_KEYS && i % 3 != 0;
        if (et->seen[i] != expect) ok = 0;
    }
    int bad, dispatched;
    int64_t skipped;
    atomicGet(et->bad, bad);
    atomicGet(et->dispatched, dispatched);
    atomicGet(sv->keys_stamped, skipped);
    test_cond("epoch: the thread dispatched the unstamped keys once (older epochs), skipped the stamped and the new",
              ok && bad == 0 && dispatched == HYBSNAP_TEST_EPOCH_KEYS - stamped && skipped == stamped + 1);
    hybsnapTestScanRelease(sv);
    kvstoreRelease(ks[0]);
    for (int i = 0; i <= HYBSNAP_TEST_EPOCH_KEYS; i++) decrRefCount(kv[i]);
    zfree(et);
    server.hybrid_snapshot = saved_on;
}

static uint64_t hybsnapTestOneBucketHash(const void *key) {
    UNUSED(key);
    return 0;
}

/* Emit-ahead is per key: several keys share one bucket ahead of the thread
 * (every key hashes to bucket 0, as in a swiss-table bucket), a write to one
 * of them makes the prepare hook emit and stamp only that key; a second write
 * to it and an insert into the bucket emit nothing; the thread then emits the
 * others, once each, and skips the stamped one. */
#define HYBSNAP_TEST_BUCKET_KEYS 6
static void hybsnapEpochEmitAheadTests(void) {
    int saved_on = server.hybrid_snapshot;
    dictType kvt = dbDictType;
    kvt.hashFunction = hybsnapTestOneBucketHash;
    kvt.keyDestructor = NULL;   /* the keys are freed below */
    kvt.resizeAllowed = NULL;
    kvt.prefetchEntryValue = NULL;
    kvstore *ks[1] = { kvstoreCreate(&KvstoreTestType, &kvt, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND) };
    server.hybrid_snapshot = 1;   /* fork-instant keys: an earlier save's epoch */
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) {
        sds key = sdscatfmt(sdsempty(), "e:%i", i);
        kvobj *kv = kvobjCreate(OBJ_STRING, key, sdsnew("v"), 0);
        sdsfree(key);
        serverAssert(kvstoreDictAddRaw(ks[0], 0, kv, NULL) != NULL);
    }
    dict *d = kvstoreGetDict(ks[0], 0);
    while (dictIsRehashing(d)) dictRehash(d, 100);
    sds k[HYBSNAP_TEST_BUCKET_KEYS + 1];   /* lookup keys: the dict compares sds */
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) k[i] = sdscatfmt(sdsempty(), "e:%i", i);
    k[HYBSNAP_TEST_BUCKET_KEYS] = sdsnew("e:new");
    int one_bucket = 1;
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) {
        int table;
        unsigned long idx;
        dictKeyBucket(d, k[i], &table, &idx);
        if (table != 0 || idx != 0) one_bucket = 0;
    }
    struct hybsnapEpochTestState *et = zcalloc(sizeof(*et));
    hybsnapSave *sv = hybsnapTestScanCreate(ks, 1, hybsnapTestEpochDispatch, NULL, et);
    sv->skip_stamped = 1;
    hybsnapScanFreeze(sv);
    /* The save's state the prepare hook touches: the main-thread stage. */
    sv->stores = ks;
    pthread_mutex_init(&sv->mailbox_lock, NULL);
    sv->mailbox = listCreate();
    sv->mstage = hybsnapMsgNew(0);
    sv->mstage_dbid = sv->mstage_slot = -1;
    sv->mscratch = sdsempty();
    hybsnap_save = sv;
    struct hybsnapGuardPriv gp = { sv, 0, NULL };
    const int w = 2;   /* the written key */
    hybsnapHookPrepare(&gp, 0, d, k[w]);
    int64_t emitted;
    atomicGet(sv->main_keys, emitted);
    /* One record: in the stage (a NOFORK value) or a header copy message (a fork-class value). */
    size_t staged = sdslen(sv->mstage);
    unsigned long msgs = listLength(sv->mailbox);
    int one_record = (staged > sizeof(hybsnapMsgHdr)) + (int)msgs == 1;
    int stamped_only_w = 1;
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) {
        dictEntryLink link = dictFindLink(d, k[i], NULL);
        serverAssert(link);
        int stamped = kvobjGetEpoch(dictGetKV(*link)) >= sv->epoch;
        if (stamped != (i == w)) stamped_only_w = 0;
    }
    test_cond("emit-ahead: the keys share one bucket, ahead of the thread", one_bucket &&
              hybsnapBucketPosition(sv, 0, 0, d, 0, 0, NULL) == HYBSNAP_ZONE_AHEAD);
    test_cond("emit-ahead: a write to one key of a multi-key bucket emits that key alone and stamps it",
              emitted == 1 && one_record && stamped_only_w);
    int64_t inplace0 = sv->inplace_writes;
    hybsnapHookPrepare(&gp, 0, d, k[w]);
    hybsnapHookPrepare(&gp, 0, d, k[HYBSNAP_TEST_BUCKET_KEYS]);   /* an insert */
    atomicGet(sv->main_keys, emitted);
    test_cond("emit-ahead: a second write to the stamped key and an insert into the bucket emit nothing",
              emitted == 1 &&
              sdslen(sv->mstage) == staged && listLength(sv->mailbox) == msgs && sv->inplace_writes == inplace0 + 2);
    serverAssert(hybsnapScanStartThread(sv) == C_OK);
    while (!hybsnapScanIsFinished(sv)) usleep(100);
    hybsnapScanHandleCompletions(sv);
    int ok = 1, bad, dispatched;
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++)
        if (et->seen[i] != (i != w)) ok = 0;
    int64_t skipped;
    atomicGet(et->bad, bad);
    atomicGet(et->dispatched, dispatched);
    atomicGet(sv->keys_stamped, skipped);
    test_cond("emit-ahead: the thread emits the bucket's other keys once each and skips the stamped one",
              ok && bad == 0 && dispatched == HYBSNAP_TEST_BUCKET_KEYS - 1 && skipped == 1);
    hybsnap_save = NULL;
    hybsnapScanRelease(sv);
    kvobj *kv[HYBSNAP_TEST_BUCKET_KEYS];
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) {
        dictEntryLink link = dictFindLink(d, k[i], NULL);
        kv[i] = dictGetKV(*link);
    }
    kvstoreRelease(ks[0]);
    for (int i = 0; i < HYBSNAP_TEST_BUCKET_KEYS; i++) decrRefCount(kv[i]);
    for (int i = 0; i <= HYBSNAP_TEST_BUCKET_KEYS; i++) sdsfree(k[i]);
    sdsfree(sv->mstage);
    sdsfree(sv->mscratch);
    listSetFreeMethod(sv->mailbox, sdsfreegeneric);
    listRelease(sv->mailbox);
    pthread_mutex_destroy(&sv->mailbox_lock);
    zfree(sv);
    zfree(et);
    server.hybrid_snapshot = saved_on;
}

/* As the save's dispatch: the key's rdb-key-save-delay is due on the thread. */
static void hybsnapTestDispatchDelay(void *priv, int s, int didx, kvobj *kv) {
    hybsnapTestDispatch(priv, s, didx, kv);
    hybsnapSaveKeyDelayOne(((struct hybsnapScanTestState *)priv)->sv);
}

/* A write inside the window waits at most for the bucket the thread is
 * reading, pulls hi back over one it has not announced, and never waits for a
 * thread stopped between two buckets. */
static void hybsnapWindowWaitTests(void) {
    dictType noval = KvstoreDictTestType;
    noval.no_value = 1;
    noval.keyCompare = hybsnapTestKeyCompare;
    kvstore *stores[1] = { kvstoreCreate(&KvstoreTestType, &noval, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND) };
    const int N = 4000;
    for (int i = 0; i < N; i++) serverAssert(kvstoreDictAddRaw(stores[0], 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
    dict *d = kvstoreGetDict(stores[0], 0);
    while (dictIsRehashing(d)) dictRehash(d, 1000);
    struct hybsnapScanTestState *st = zcalloc(sizeof(*st));
    st->inserted[0][0] = N;
    st->dispatch_sleep_us = 50;   /* a slow thread: about 0.2 ms a bucket */
    hybsnapSave *sv = hybsnapTestScanCreate(stores, 1, hybsnapTestDispatchDelay, NULL, st);
    st->sv = sv;
    hybsnapSectionClose();   /* whatever the tests before left open */
    hybsnapScanFreeze(sv);
    uint64_t base = HYBSNAP_POS(hybsnapOrd(sv, 0, 0), 1, 0);
    test_cond("window wait: with no scan thread a bucket inside the window is ahead, without a wait",
              hybsnapWindowYield(sv, base + 10) == HYBSNAP_ZONE_AHEAD && hybsnapPosHiOwn() == HYBSNAP_POS_INF);
    serverAssert(hybsnapScanStartThread(sv) == C_OK);
    while (hybsnapPosLoLoad() <= base) usleep(100);   /* the thread is reading the table */

    /* The bucket the thread is reading (its keys take 50 us each): the write
     * waits for it. A thread caught between two buckets gives the bucket up
     * instead, so try again in a new section. */
    uint64_t h0 = 0, p = 0;
    hybsnapBucketZone z = HYBSNAP_ZONE_AHEAD;
    int behind = 0;
    for (int tries = 0; tries < 200 && !behind; tries++) {
        hybsnapSectionOpen();
        h0 = hybsnapPosHiOwn();
        p = hybsnapPosLoLoad();
        z = hybsnapWindowYield(sv, p);
        behind = z == HYBSNAP_ZONE_BEHIND && hybsnapPosLoLoad() > p && hybsnapPosHiOwn() == h0;
        if (!behind) hybsnapSectionClose();
    }
    test_cond("window wait: a write to the bucket the thread is reading waits until the thread has read it",
              behind && p < h0 && hybsnap_yield.waits >= 1 && hybsnap_yield.wait_ns > 0);

    /* An announced bucket 8 buckets (about 2 ms) on: the thread gives it up
     * at its next bucket, reads up to it and stops. */
    int64_t w0 = hybsnap_yield.waits, a0 = hybsnap_yield.waits_ahead, pb0 = hybsnap_yield.pullbacks;
    for (;;) {
        p = hybsnapPosLoLoad() + 8;
        if (p < __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST)) break;
        usleep(200);
    }
    int inside = p < hybsnapPosHiOwn();
    z = hybsnapWindowYield(sv, p);
    int64_t wait_ns = hybsnap_yield.wait_max_ns;
    for (int i = 0; i < 50000 && hybsnapPosLoLoad() < p; i++) usleep(100);   /* it reads up to p */
    usleep(20000);                                                         /* and stays there */
    test_cond("window wait: a write to an announced bucket further on gets it back within a bucket; the thread stops there, claiming nothing",
              inside && z == HYBSNAP_ZONE_AHEAD && hybsnap_yield.waits == w0 + 1 && hybsnap_yield.waits_ahead == a0 + 1 &&
              hybsnap_yield.pullbacks == pb0 && wait_ns < 1000000 && hybsnapPosHiOwn() == p && hybsnapPosLoLoad() == p &&
              __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) == p);

    /* A bucket beyond the claim (a bucket and its lookahead: 17 buckets). */
    hybsnapSectionClose();
    hybsnapSectionOpen();
    uint64_t p2 = __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) + 200;
    inside = p2 < hybsnapPosHiOwn();
    z = hybsnapWindowYield(sv, p2);
    for (int i = 0; i < 50000 && hybsnapPosLoLoad() < p2; i++) usleep(100);   /* it reads up to p2 */
    usleep(20000);                                                          /* and stays there */
    test_cond("window wait: a write to a bucket the thread has not announced pulls hi back to it, without a wait; the thread stops there",
              inside && z == HYBSNAP_ZONE_AHEAD && hybsnap_yield.pullbacks == pb0 + 1 && hybsnap_yield.waits == w0 + 1 &&
              hybsnapPosHiOwn() == p2 && hybsnapPosLoLoad() == p2 &&
              __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) == p2);

    /* The thread sleeps a key's rdb-key-save-delay between two buckets: its
     * next bucket is inside the window and a write to it does not wait. */
    st->dispatch_sleep_us = 0;   /* the thread is waiting at hi: it reads this after the close */
    atomicSet(sv->key_save_delay, 200000);
    hybsnapSectionClose();
    int64_t pauses = 0;
    for (int i = 0; i < 50000 && pauses == 0; i++) {
        usleep(100);
        atomicGet(sv->pauses, pauses);
    }
    hybsnapSectionOpen();
    uint64_t p3 = hybsnapPosLoLoad();
    inside = p3 < hybsnapPosHiOwn() && __atomic_load_n(&hybsnap_claim, __ATOMIC_SEQ_CST) == p3;
    z = hybsnapWindowYield(sv, p3);
    test_cond("window wait: a write to the next bucket of a thread stopped between two buckets does not wait for it",
              pauses >= 1 && inside && z == HYBSNAP_ZONE_AHEAD && hybsnap_yield.pullbacks == pb0 + 2 && hybsnap_yield.waits == w0 + 1 &&
              hybsnapPosLoLoad() == p3);
    atomicSet(sv->key_save_delay, 0);
    hybsnapSectionClose();

    while (!hybsnapScanIsFinished(sv)) usleep(100);
    hybsnapScanHandleCompletions(sv);
    long dispatched, bad;
    int wrong;
    atomicGet(st->dispatched, dispatched);
    atomicGet(st->bad, bad);
    atomicGet(st->wrong_state, wrong);
    test_cond("window wait: the thread dispatched every key once", dispatched == N && bad == 0 && !wrong);
    hybsnapTestScanRelease(sv);
    kvstoreRelease(stores[0]);
    zfree(st);
}

/* ---- The walk the scan thread reads a dict with (dictWalkBucketRange), over
 * chains of child buckets, and what the main thread may do meanwhile to a dict
 * the save holds: no entry moves and no child bucket is freed. ---- */
#define HYBSNAP_TEST_WALK_KEYS 400

struct hybsnapWalkTest { unsigned char seen[HYBSNAP_TEST_WALK_KEYS]; unsigned long n; };

static void hybsnapTestWalkCb(void *priv, const dictEntry *de, dictEntryLink plink) {
    UNUSED(plink);
    struct hybsnapWalkTest *w = priv;
    w->seen[atoi(strrchr(dictGetKey(de), ':') + 1)]++;
    w->n++;
}

static void hybsnapTestNopScanCb(void *priv, const dictEntry *de, dictEntryLink plink) {
    UNUSED(priv); UNUSED(de); UNUSED(plink);
}

/* Walk as the scan does (table 0 from rehashidx, then table 1): did it visit
 * the keys of 'present', each once, and nothing else? */
static int hybsnapTestWalkMatches(dict *d, const unsigned char *present) {
    struct hybsnapWalkTest w;
    memset(&w, 0, sizeof(w));
    int rehashing = dictIsRehashing(d);
    for (int t = 0; t < (rehashing ? 2 : 1); t++) {
        unsigned long size = DICTHT_SIZE(d->ht_size_exp[t]);
        for (unsigned long i = (t == 0 && rehashing) ? (unsigned long)d->rehashidx : 0; i < size; i++) {
            dictWalkPrefetchAhead(d, t, i, size, NULL);
            dictWalkBucketRange(d, t, i, i + 1, hybsnapTestWalkCb, &w);
        }
    }
    return w.n == dictSize(d) && memcmp(w.seen, present, HYBSNAP_TEST_WALK_KEYS) == 0;
}

/* How many of the first n keys, if present, are no longer at the link recorded in 'links'. */
static int hybsnapTestMovedKeys(dict *d, const unsigned char *present, dictEntryLink *links, int n) {
    int moved = 0;
    for (int i = 0; i < n; i++) {
        if (!present[i]) continue;
        char *k = hybsnapTestKey(0, 0, i);
        if (dictFindLink(d, k, NULL) != links[i]) moved++;
        zfree(k);
    }
    return moved;
}

static void hybsnapDictWalkTests(void) {
    dictType noval = KvstoreDictTestType;
    noval.no_value = 1;
    noval.keyCompare = hybsnapTestKeyCompare;
    noval.hashFunction = hybsnapTestFewBucketsHash;
    kvstore *ks = kvstoreCreate(&KvstoreTestType, &noval, 0, KVSTORE_ALLOCATE_DICTS_ON_DEMAND);
    unsigned char present[HYBSNAP_TEST_WALK_KEYS] = {0};
    dictEntryLink links[HYBSNAP_TEST_WALK_KEYS];
    int n = 300;
    for (int i = 0; i < n; i++) {
        serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        present[i] = 1;
    }
    dict *d = kvstoreGetDict(ks, 0);
    while (dictIsRehashing(d)) dictRehash(d, 1000);
    test_cond("dict walk: every key of a chain of child buckets is visited once",
              dictChildBuckets(d) > 30 && hybsnapTestWalkMatches(d, present));

    /* Held as the save holds a dict it reads. */
    dictPauseRehashing(d);
    dictPauseAutoResize(d);
    for (int i = 0; i < n; i++) {
        char *k = hybsnapTestKey(0, 0, i);
        links[i] = dictFindLink(d, k, NULL);
        zfree(k);
    }
    unsigned long children = dictChildBuckets(d);
    for (int i = 0; i < n; i += 3) {
        char *k = hybsnapTestKey(0, 0, i);
        serverAssert(kvstoreDictDelete(ks, 0, k) == DICT_OK);
        zfree(k);
        present[i] = 0;
    }
    unsigned long cursor = 0;
    do cursor = dictScan(d, cursor, hybsnapTestNopScanCb, NULL); while (cursor);
    dictIterator *it = dictGetSafeIterator(d);
    while (dictNext(it)) {}
    dictReleaseIterator(it);
    {
        int ti;
        char *k = hybsnapTestKey(0, 0, n - 1);   /* 299: in the last bucket of its chain, or near it */
        dictEntryLink l = kvstoreDictTwoPhaseUnlinkFind(ks, 0, k, &ti);
        serverAssert(l == links[n - 1]);
        kvstoreDictTwoPhaseUnlinkFree(ks, 0, l, ti);
        zfree(k);
        present[n - 1] = 0;
    }
    test_cond("held dict: deletes, a scan, a safe iterator and a two-phase unlink move no key and free no child bucket",
              hybsnapTestMovedKeys(d, present, links, n) == 0 && dictChildBuckets(d) == children && d->pauserehash == 1);
    test_cond("dict walk: the holes that deletes leave in a held dict are skipped", hybsnapTestWalkMatches(d, present));

    /* A table 1 made while held: table 0 holds still, new keys go to table 1. */
    serverAssert(dictExpand(d, DICTHT_SIZE(d->ht_size_exp[0]) * DICT_BUCKET_SLOTS * 4) == DICT_OK);
    for (int i = n; i < HYBSNAP_TEST_WALK_KEYS; i++) {
        serverAssert(kvstoreDictAddRaw(ks, 0, hybsnapTestKey(0, 0, i), NULL) != NULL);
        present[i] = 1;
    }
    int t_old, t_new;
    unsigned long i_old, i_new;
    char *k_old = hybsnapTestKey(0, 0, 1), *k_new = hybsnapTestKey(0, 0, HYBSNAP_TEST_WALK_KEYS - 1);
    dictKeyBucket(d, k_old, &t_old, &i_old);
    dictKeyBucket(d, k_new, &t_new, &i_new);
    zfree(k_old);
    zfree(k_new);
    test_cond("dict walk: with a paused rehash, table 0 then table 1 hold every key once and table 0 holds still",
              dictIsRehashing(d) && d->rehashidx == 0 && d->ht_used[1] == (unsigned long)(HYBSNAP_TEST_WALK_KEYS - n) &&
              t_old == 0 && t_new == 1 && hybsnapTestMovedKeys(d, present, links, n) == 0 && hybsnapTestWalkMatches(d, present));

    /* Released: the same scan now compacts the chains (so the checks above can
     * tell), and the walk still finds each key once. */
    dictResumeRehashing(d);
    dictResumeAutoResize(d);
    children = dictChildBuckets(d);
    cursor = 0;
    do cursor = dictScan(d, cursor, hybsnapTestNopScanCb, NULL); while (cursor);
    int compacted = dictChildBuckets(d) < children && hybsnapTestWalkMatches(d, present);
    int moved = hybsnapTestMovedKeys(d, present, links, n);   /* its lookups also step the rehash */
    while (dictIsRehashing(d)) dictRehash(d, 1000);
    test_cond("dict walk: once released, a scan compacts the chains, keys move, and the walk still matches after the rehash",
              compacted && moved > 0 && hybsnapTestWalkMatches(d, present) && d->pauserehash == 0);
    kvstoreRelease(ks);
}

int hybsnapTest(int argc, char **argv, int flags) {
    UNUSED(argc);
    {
        union { uint8_t byte; kvBits bits; } w;
        w.byte = 0; w.bits.key_sds_type = 3; w.bits.no_evict = 1;
        test_cond("kvBits: key_sds_type and no_evict occupy bits 0-2", w.byte == 0x07);
        w.byte = 0; w.bits.has_epoch = 1;
        test_cond("kvBits: has_epoch is bit 3", w.byte == 0x08);
    }
    UNUSED(argv);
    int accurate = flags & REDIS_TEST_ACCURATE;
    int large = flags & REDIS_TEST_LARGE_MEMORY;

    /* Minimal server state so serverLog() works in test mode. */
    server.in_fork_child = CHILD_TYPE_NONE;
    server.logfile = "";
    server.verbosity = LL_DEBUG;
    server.hybrid_snapshot = 1;
    hybsnapArenaInit();

#ifdef HAVE_HYBRID_ARENA
    test_cond("Hybrid arena is available on Linux+jemalloc", hybsnapArenaExists());
#else
    test_cond("Hybrid arena reported unavailable on this platform", !hybsnapArenaExists());
    void *fb = zmalloc_hybrid(100);
    test_cond("fallback alloc goes to the default allocator", fb != NULL && !zmalloc_in_hybrid_arena(fb));
    zfree(fb);
    /* The background scan and the window do not depend on the arena. */
    hybsnapScanTests(accurate);
    hybsnapEpochLayoutTests();
    hybsnapEpochAccountingTests();
    hybsnapEpochScanTests();
    hybsnapEpochEmitAheadTests();
    hybsnapRefcountTests();
    hybsnapStoreHookTests();
    hybsnapWindowWaitTests();
    hybsnapDictWalkTests();
    test_report();
    return 0;
#endif

    /* 1. predicate */
    char *p = zmalloc_hybrid(100);
    char *q = zmalloc(100);
    memset(p, 'x', 100);
    test_cond("zmalloc_in_hybrid_arena() is true for an arena pointer", zmalloc_in_hybrid_arena(p));
    test_cond("zmalloc_in_hybrid_arena() is false for a zmalloc pointer", !zmalloc_in_hybrid_arena(q));
    test_cond("zmalloc_size() >= requested size", zmalloc_size(p) >= 100);

    /* 2. fork visibility */
    test_cond("HYBSNAP_NOFORK mapping carries the VM_DONTCOPY (dc) flag", hybsnapTestMappingIsDontcopy(p) == 1);
    test_cond("zmalloc mapping does not carry the dc flag", hybsnapTestMappingIsDontcopy(q) == 0);
    test_cond("fork child survives and can use the default allocator", hybsnapTestChildAllocatorAlive() == 1);
    test_cond("fork child faults when writing a HYBSNAP_NOFORK allocation", hybsnapTestChildWriteFaults(p) == 1);
    test_cond("fork child can write a zmalloc allocation", hybsnapTestChildWriteFaults(q) == 0);
    /* Fork visibility flip: one madvise over the reservation. */
    test_cond("arena is DONTFORK by default", !hybsnapArenaIsForkable());
    test_cond("flip: arena made forkable", hybsnapArenaSetForkable(1) && hybsnapArenaIsForkable());
    test_cond("flip: fork child can write a HYBSNAP_NOFORK allocation while forkable", hybsnapTestChildWriteFaults(p) == 0);
    test_cond("flip: arena back to DONTFORK", hybsnapArenaSetForkable(0) && !hybsnapArenaIsForkable());
    test_cond("flip: fork child faults again on the same allocation", hybsnapTestChildWriteFaults(p) == 1);

    /* Large (>= 2MB, multi-page-run) allocation is also DONTFORK. */
    char *big = zmalloc_hybrid(5 * 1024 * 1024);
    memset(big, 1, 5 * 1024 * 1024);
    test_cond("large HYBSNAP_NOFORK allocation is in the arena", zmalloc_in_hybrid_arena(big));
    test_cond("fork child faults on a large HYBSNAP_NOFORK allocation (first page)", hybsnapTestChildWriteFaults(big) == 1);
    test_cond("fork child faults on a large HYBSNAP_NOFORK allocation (last page)",
              hybsnapTestChildWriteFaults(big + 5 * 1024 * 1024 - 1) == 1);

    /* realloc keeps the class */
    p = zrealloc_hybrid(p, 5000);
    test_cond("zrealloc_hybrid() result stays in the arena", zmalloc_in_hybrid_arena(p));
    test_cond("fork child faults after realloc", hybsnapTestChildWriteFaults(p) == 1);
    zfree(p);
    zfree(q);
    zfree(big);

    /* 3. stress: mixed sizes, frees, purge/decay, then re-check the flag. */
    {
        const int N = accurate ? 200000 : 40000;
        void **ptrs = zmalloc(sizeof(void*) * N);
        unsigned seed = 12345;
        int bad_class = 0, bad_fork = 0;
        for (int round = 0; round < 4; round++) {
            for (int i = 0; i < N; i++) {
                seed = seed * 1103515245u + 12345u;
                size_t sz = 8 + (seed >> 8) % 8192;
                if (i % 5000 == 0) sz = 3 * 1024 * 1024 + (seed % 1024) * 1024;
                ptrs[i] = zmalloc_hybrid(sz);
                ((char*)ptrs[i])[0] = 1;
                ((char*)ptrs[i])[sz-1] = 1;
            }
            for (int i = 0; i < N; i += 2) { zfree(ptrs[i]); ptrs[i] = NULL; }
            hybsnapTestPurgeArena();
            for (int i = 1; i < N; i += 2) {
                seed = seed * 1103515245u + 12345u;
                ptrs[i] = zrealloc_hybrid(ptrs[i], 8 + (seed >> 8) % 16384);
            }
            hybsnapTestPurgeArena();
            for (int i = 1; i < N; i += (N / 32)) {
                if (!zmalloc_in_hybrid_arena(ptrs[i])) bad_class++;
                if (hybsnapTestChildWriteFaults(ptrs[i]) != 1) bad_fork++;
            }
            for (int i = 1; i < N; i += 2) zfree(ptrs[i]);
            hybsnapTestPurgeArena();
        }
        /* Fresh allocation after purge cycles must still be DONTFORK (commit path). */
        void *fresh = zmalloc_hybrid(4096 * 3);
        memset(fresh, 2, 4096 * 3);
        test_cond("mapping after purge cycles carries the dc flag", hybsnapTestMappingIsDontcopy(fresh) == 1);
        test_cond("stress: sampled live pointers are all in the arena", bad_class == 0);
        test_cond("stress: sampled live pointers all fault in the child after purge/decay/realloc cycles", bad_fork == 0);
        test_cond("allocation after purge cycles is still DONTFORK", hybsnapTestChildWriteFaults(fresh) == 1);
        zfree(fresh);
        zfree(ptrs);
    }

    /* 4. tcache isolation: freed HYBSNAP_NOFORK blocks must never be recycled into
     * default-arena allocations, and vice versa. */
    {
        const int N = 2000;
        void **a = zmalloc(sizeof(void*) * N);
        for (int i = 0; i < N; i++) a[i] = zmalloc_hybrid(64);
        for (int i = 0; i < N; i++) zfree(a[i]);
        int leaked = 0;
        for (int i = 0; i < N; i++) { a[i] = zmalloc(64); if (zmalloc_in_hybrid_arena(a[i])) leaked++; }
        for (int i = 0; i < N; i++) zfree(a[i]);
        test_cond("freed HYBSNAP_NOFORK blocks are never handed to zmalloc()", leaked == 0);

        for (int i = 0; i < N; i++) a[i] = zmalloc(64);
        for (int i = 0; i < N; i++) zfree(a[i]);
        int wrong = 0;
        for (int i = 0; i < N; i++) { a[i] = zmalloc_hybrid(64); if (!zmalloc_in_hybrid_arena(a[i])) wrong++; }
        for (int i = 0; i < N; i++) zfree(a[i]);
        test_cond("freed zmalloc blocks are never handed to zmalloc_hybrid()", wrong == 0);
        zfree(a);
    }

    /* 5. accounting */
    {
        size_t before = zmalloc_used_memory();
        void *x = zmalloc_hybrid(10000);
        size_t mid = zmalloc_used_memory();
        zfree_with_size(x, zmalloc_size(x));
        size_t after = zmalloc_used_memory();
        test_cond("zmalloc_hybrid allocations are counted in zmalloc_used_memory()", mid > before && after == before);
    }

    /* 6. microbenchmark (reported, not asserted) */
    {
        const int N = accurate ? 5000000 : 1000000;
        void **a = zmalloc(sizeof(void*) * N);
        int64_t t0, t1;

        t0 = hybsnapTestNowNs();
        for (int i = 0; i < N; i++) { void *x = zmalloc(64); zfree(x); }
        t1 = hybsnapTestNowNs();
        double z_pair = (double)(t1 - t0) / N;

        t0 = hybsnapTestNowNs();
        for (int i = 0; i < N; i++) { void *x = zmalloc_hybrid(64); zfree(x); }
        t1 = hybsnapTestNowNs();
        double s_pair = (double)(t1 - t0) / N;

        t0 = hybsnapTestNowNs();
        for (int i = 0; i < N; i++) a[i] = zmalloc(64);
        for (int i = 0; i < N; i++) zfree(a[i]);
        t1 = hybsnapTestNowNs();
        double z_bulk = (double)(t1 - t0) / N;

        t0 = hybsnapTestNowNs();
        for (int i = 0; i < N; i++) a[i] = zmalloc_hybrid(64);
        for (int i = 0; i < N; i++) zfree(a[i]);
        t1 = hybsnapTestNowNs();
        double s_bulk = (double)(t1 - t0) / N;

        t0 = hybsnapTestNowNs();
        for (int i = 0; i < N; i++) a[i] = zmalloc_hybrid(64);
        for (int i = 0; i < N; i++) zfree_with_size(a[i], 64);
        t1 = hybsnapTestNowNs();
        double s_bulk_sized = (double)(t1 - t0) / N;

        printf("BENCH alloc+free 64B, N=%d: zmalloc/zfree pair %.1f ns, zmalloc_hybrid pair %.1f ns; "
               "bulk zmalloc %.1f ns/op, bulk zmalloc_hybrid %.1f ns/op, bulk zmalloc_hybrid sized-free %.1f ns/op\n",
               N, z_pair, s_pair, z_bulk, s_bulk, s_bulk_sized);
        zfree(a);
        test_cond("microbenchmark ran", 1);
    }

    /* 7. VMA count proxy: many small arena allocations must not explode the
     * number of mappings (MADV_DONTFORK splits VMAs, but adjacent extents
     * with identical flags merge back). */
    {
        const int N = large ? 10000000 : 1000000;
        int maps_before = hybsnapTestCountMaps();
        void **a = zmalloc(sizeof(void*) * N);
        for (int i = 0; i < N; i++) { a[i] = zmalloc_hybrid(96); ((char*)a[i])[0] = 1; }
        int maps_after = hybsnapTestCountMaps();
        for (int i = 0; i < N; i++) zfree(a[i]);
        zfree(a);
        printf("VMA maps: before=%d after %d x 96B HYBSNAP_NOFORK allocations=%d (delta %d)\n",
               maps_before, N, maps_after, maps_after - maps_before);
        test_cond("VMA count stays far below vm.max_map_count default (65530)", maps_after < 10000);
    }

    hybsnapPlacementTests();
    hybsnapScanTests(accurate);
    hybsnapEpochLayoutTests();
    hybsnapEpochAccountingTests();
    hybsnapEpochScanTests();
    hybsnapEpochEmitAheadTests();
    hybsnapRefcountTests();
    hybsnapStoreHookTests();
    hybsnapWindowWaitTests();
    hybsnapDictWalkTests();

    test_report();
    return 0;
}
#endif
