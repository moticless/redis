/* zmalloc - total amount of allocated memory aware version of malloc()
 *
 * Copyright (c) 2009-Present, Redis Ltd.
 * All rights reserved.
 * 
 * Copyright (c) 2024-present, Valkey contributors.
 * All rights reserved.
 *
 * Licensed under your choice of (a) the Redis Source Available License 2.0
 * (RSALv2); or (b) the Server Side Public License v1 (SSPLv1); or (c) the
 * GNU Affero General Public License v3 (AGPLv3).
 *
 *
 * WHAT IS ZMALLOC?
 * ----------------
 * Redis's allocator front end. zmalloc/zcalloc/zrealloc/zfree (and their
 * ztry and usable variants) wrap the allocator picked at build time (jemalloc,
 * tcmalloc, the Apple allocator or libc) and keep a count of the bytes in use
 * (used_memory, via zmalloc_used_memory()), per thread so the hot path takes no
 * lock. Where the allocator can report an allocation's real size
 * (HAVE_MALLOC_SIZE, zmalloc_size()) the count is exact and callers can use
 * the slack ('usable'). The rest is process and allocator introspection: RSS,
 * private dirty pages, system memory size, jemalloc arena statistics, purge
 * and background thread control, and the helpers active defrag needs.
 * Out of memory aborts the server, unless a caller uses a ztry variant.
 *
 *
 * ZMALLOC HYBRID ARENA
 * --------------------
 * Keeps memory out of fork children (hybrid snapshot, hybrid_snapshot.h).
 * A dedicated jemalloc arena takes all its extents from ONE reserved address
 * range (64 GB to 16 TB, PROT_NONE, MAP_NORESERVE) marked MADV_DONTFORK, so a
 * child never maps it: no page-table copy at fork(), no copy-on-write. 64-bit
 * Linux with jemalloc only (HAVE_HYBRID_ARENA); elsewhere zmalloc_hybrid*()
 * are the default allocators and the hybrid save runs without an arena.
 *
 * - Ownership is an address test (zmalloc_in_hybrid_arena): zfree() and
 *   zrealloc() keep an arena block there; sds, listpack, dict never know.
 * - A full arena (its range used up, no free block of the size) is not an
 *   error: the request gets a default-arena block, forkable like any other,
 *   and placement goes off until restart (zmalloc_hybrid_arena_is_full).
 * - New arena allocations come only from zmalloc_hybrid*(), and only while
 *   hybrid-snapshot is on (zmalloc_hybrid_arena_enabled); off, plain zmalloc().
 * - DONTFORK is a flag on the mapping; the extent hooks never unmap or remap:
 *   dalloc fails (extent retained), decommit is unsupported (jemalloc's
 *   mmap(MAP_FIXED) would drop the flag); purge (MADV_DONTNEED/FREE) keeps it.
 * - Per-thread tcache for the arena, flushed by serverCron once a second.
 * - Around any other fork (classic child, module fork, Lua debugger) the range
 *   is flipped to MADV_DOFORK and back (zmalloc_hybrid_arena_set_forkable).
 * - The hybrid child re-reserves the range PROT_NONE first thing, so the
 *   address test still means "arena" there.
 */

#ifndef __ZMALLOC_H
#define __ZMALLOC_H

/* Double expansion needed for stringification of macro values. */
#define __xstr(s) __str(s)
#define __str(s) #s

#if defined(USE_TCMALLOC)
#define ZMALLOC_LIB ("tcmalloc-" __xstr(TC_VERSION_MAJOR) "." __xstr(TC_VERSION_MINOR))
#include <google/tcmalloc.h>
#if (TC_VERSION_MAJOR == 1 && TC_VERSION_MINOR >= 6) || (TC_VERSION_MAJOR > 1)
#define HAVE_MALLOC_SIZE 1
#define zmalloc_size(p) tc_malloc_size(p)
#else
#error "Newer version of tcmalloc required"
#endif

#elif defined(USE_JEMALLOC)
#define ZMALLOC_LIB ("jemalloc-" __xstr(JEMALLOC_VERSION_MAJOR) "." __xstr(JEMALLOC_VERSION_MINOR) "." __xstr(JEMALLOC_VERSION_BUGFIX))
#include <jemalloc/jemalloc.h>
#if (JEMALLOC_VERSION_MAJOR == 2 && JEMALLOC_VERSION_MINOR >= 1) || (JEMALLOC_VERSION_MAJOR > 2)
#define HAVE_MALLOC_SIZE 1
#define zmalloc_size(p) je_malloc_usable_size(p)
#else
#error "Newer version of jemalloc required"
#endif

#elif defined(__APPLE__)
#include <malloc/malloc.h>
#define HAVE_MALLOC_SIZE 1
#define zmalloc_size(p) malloc_size(p)
#endif

#include <limits.h>
#include "config.h"   /* likely / unlikely */

/* On native libc implementations, we should still do our best to provide a
 * HAVE_MALLOC_SIZE capability. This can be set explicitly as well:
 *
 * NO_MALLOC_USABLE_SIZE disables it on all platforms, even if they are
 *      known to support it.
 * USE_MALLOC_USABLE_SIZE forces use of malloc_usable_size() regardless
 *      of platform.
 */
#ifndef ZMALLOC_LIB
#define ZMALLOC_LIB "libc"

#if !defined(NO_MALLOC_USABLE_SIZE) && \
    (defined(__GLIBC__) || defined(__FreeBSD__) || \
     defined(__DragonFly__) || defined(__HAIKU__) || \
     defined(USE_MALLOC_USABLE_SIZE))

/* Includes for malloc_usable_size() */
#ifdef __FreeBSD__
#include <malloc_np.h>
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <malloc.h>
#endif

#define HAVE_MALLOC_SIZE 1
#define zmalloc_size(p) malloc_usable_size(p)

#endif
#endif

/* We can enable the Redis defrag capabilities only if we are using Jemalloc
 * and the version used is our special version modified for Redis having
 * the ability to return per-allocation fragmentation hints. */
#if (defined(USE_JEMALLOC) && defined(JEMALLOC_FRAG_HINT)) || defined(DEBUG_DEFRAG_FORCE)
#define HAVE_DEFRAG
#endif

/* We can enable allocation with usable size capabilities only if we are using Jemalloc
 * and the version used is our special version modified for Redis having
 * the ability to return usable size during allocation or deallocation. */
#if defined(USE_JEMALLOC) && defined(JEMALLOC_ALLOC_WITH_USIZE)
#define HAVE_ALLOC_WITH_USIZE
#endif

#include <time.h>

/* 'noinline' attribute is intended to prevent the `-Wstringop-overread` warning
 * when using gcc-12 later with LTO enabled. It may be removed once the
 * bug[https://gcc.gnu.org/bugzilla/show_bug.cgi?id=96503] is fixed. */
__attribute__((malloc,alloc_size(1),noinline)) void *zmalloc(size_t size);
__attribute__((malloc,alloc_size(1),noinline)) void *zcalloc(size_t size);
__attribute__((malloc,alloc_size(1,2),noinline)) void *zcalloc_num(size_t num, size_t size);
__attribute__((alloc_size(2),noinline)) void *zrealloc(void *ptr, size_t size);
__attribute__((malloc,alloc_size(1),noinline)) void *ztrymalloc(size_t size);
__attribute__((malloc,alloc_size(1),noinline)) void *ztrycalloc(size_t size);
__attribute__((alloc_size(2),noinline)) void *ztryrealloc(void *ptr, size_t size);
void zfree(void *ptr);
void zfree_usable(void *ptr, size_t *usable);
void zfree_with_size(void *ptr, size_t size);
void *zmalloc_usable(size_t size, size_t *usable);
void *zcalloc_usable(size_t size, size_t *usable);
void *zrealloc_usable(void *ptr, size_t size, size_t *usable, size_t *old_usable);
void *ztrymalloc_usable(size_t size, size_t *usable);
void *ztrycalloc_usable(size_t size, size_t *usable);
void *ztryrealloc_usable(void *ptr, size_t size, size_t *usable, size_t *old_usable);
__attribute__((malloc)) char *zstrdup(const char *s);
__attribute__((malloc)) char *zstrdup_usable(const char *s, size_t *usable);
size_t zmalloc_used_memory(void);
void zmalloc_reserve_thread_slots(int n);
void zmalloc_register_reserved_slot(void);
size_t zmalloc_get_peak_memory(void);
time_t zmalloc_get_peak_memory_time(void);
void zmalloc_set_oom_handler(void (*oom_handler)(size_t));
size_t zmalloc_get_rss(void);
int zmalloc_get_allocator_info(int refresh_stats, size_t *allocated, size_t *active, size_t *resident,
                               size_t *retained, size_t *muzzy, size_t *frag_smallbins_bytes);
int zmalloc_get_allocator_info_by_arena(unsigned int arena, int refresh_stats, size_t *allocated,
                                        size_t *active, size_t *resident, size_t *frag_smallbins_bytes);
void set_jemalloc_bg_thread(int enable);
int jemalloc_purge(void);
size_t zmalloc_get_private_dirty(long pid);
size_t zmalloc_get_smap_bytes_by_field(char *field, long pid);
size_t zmalloc_get_memory_size(void);
void zlibc_free(void *ptr);
void zmadvise_dontneed(void *ptr);

#if defined(USE_JEMALLOC)
void *zmalloc_with_flags(size_t size, int flags);
void *zrealloc_with_flags(void *ptr, size_t size, int flags);
void zfree_with_flags(void *ptr, int flags);
#endif

/* ---- Hybrid arena: see "HYBRID ARENA" at the top of this file. ---- */
#if defined(USE_JEMALLOC) && defined(__linux__) && (UINTPTR_MAX > 0xffffffffUL)
#define HAVE_HYBRID_ARENA 1
/* Three globals exported for the two inline hot-path checks below only (per
 * free one load and one compare while there is no arena, two of each when one
 * exists; one load per placement); no other code reads
 * them. Cold callers use zmalloc_hybrid_arena_range(). */
extern char *zmalloc_hybrid_arena_lo;    /* [lo, hi) reserved range; both NULL when unavailable. */
extern char *zmalloc_hybrid_arena_hi;
extern int zmalloc_hybrid_arena_active;  /* 1 while NEW HYBSNAP_NOFORK requests go to the arena: on, and not found full */
/* hi is NULL while there is no arena: the first compare decides. */
static inline int zmalloc_in_hybrid_arena(const void *p) {
    return (const char *)p < zmalloc_hybrid_arena_hi && (const char *)p >= zmalloc_hybrid_arena_lo;
}
/* Placement gate for new allocations (hybrid-snapshot on). */
static inline int zmalloc_hybrid_arena_enabled(void) { return zmalloc_hybrid_arena_active; }
void zmalloc_hybrid_arena_set_active(int active);       /* follows CONFIG hybrid-snapshot; no-op without an arena */
int zmalloc_hybrid_arena_init(void);                    /* 1 on success, 0 if unavailable */
int zmalloc_hybrid_arena_set_forkable(int forkable);    /* MADV_DOFORK (1) / MADV_DONTFORK (0) on the range; 1 on success */
int zmalloc_hybrid_arena_is_forkable(void);             /* 1 while a fork child would map the arena */
void zmalloc_hybrid_arena_tcache_flush(void);           /* return this thread's cached arena regions to the bins */
unsigned zmalloc_hybrid_arena_index(void);              /* UINT_MAX if unavailable */
int zmalloc_hybrid_arena_range(void **lo, size_t *len); /* the reserved range; 0 (and NULL/0) when unavailable */
/* The arena entry points: with no arena they ARE the default allocators (one
 * predictable branch, inlined), so a server with hybrid-snapshot off pays nothing. */
__attribute__((malloc)) void *zmalloc_hybrid_slow(size_t size);
__attribute__((malloc)) void *zcalloc_hybrid_slow(size_t size);
void *zmalloc_hybrid_usable_slow(size_t size, size_t *usable);
static inline void *zmalloc_hybrid(size_t size) {
    return unlikely(zmalloc_hybrid_arena_enabled()) ? zmalloc_hybrid_slow(size) : zmalloc(size);
}
static inline void *zcalloc_hybrid(size_t size) {
    return unlikely(zmalloc_hybrid_arena_enabled()) ? zcalloc_hybrid_slow(size) : zcalloc(size);
}
static inline void *zmalloc_hybrid_usable(size_t size, size_t *usable) {
    return unlikely(zmalloc_hybrid_arena_enabled()) ? zmalloc_hybrid_usable_slow(size, usable) : zmalloc_usable(size, usable);
}
void *zrealloc_hybrid(void *ptr, size_t size);   /* zrealloc, which keeps an arena block in the arena; NULL allocates in the arena */
__attribute__((malloc)) void *zmalloc_hybrid_arena_no_tcache(size_t size);
void *ztrycalloc_hybrid(size_t size);           /* NULL on OOM */
void zmalloc_hybrid_arena_va_stats(size_t *reserved, size_t *used);
int zmalloc_hybrid_arena_is_full(void);                 /* latched until restart: a request found the arena full */
void zmalloc_hybrid_arena_set_va_limit(size_t bytes);   /* test aid: no new extent past 'bytes' (0: whole range, latch cleared) */
/* Allocate 'size' bytes in the same arena as 'like' (default or HYBSNAP_NOFORK),
 * for containers that replace a buffer instead of reallocating it in place. */
static inline void *zmalloc_usable_like(const void *like, size_t size, size_t *usable) {
    return zmalloc_in_hybrid_arena(like) ? zmalloc_hybrid_usable(size, usable) : zmalloc_usable(size, usable);
}
#else
static inline int zmalloc_in_hybrid_arena(const void *p) { (void)p; return 0; }
static inline void *zmalloc_usable_like(const void *like, size_t size, size_t *usable) {
    (void)like;
    return zmalloc_usable(size, usable);
}
/* No arena on this platform: the HYBSNAP_NOFORK entry points are the defaults. */
#define zmalloc_hybrid(size) zmalloc(size)
#define zcalloc_hybrid(size) zcalloc(size)
#define zmalloc_hybrid_usable(size, usable) zmalloc_usable(size, usable)
#define zrealloc_hybrid(ptr, size) zrealloc(ptr, size)
#define ztrycalloc_hybrid(size) ztrycalloc(size)
static inline int zmalloc_hybrid_arena_enabled(void) { return 0; }
static inline unsigned zmalloc_hybrid_arena_index(void) { return UINT_MAX; }
static inline int zmalloc_hybrid_arena_is_full(void) { return 0; }
static inline void zmalloc_hybrid_arena_set_va_limit(size_t bytes) { (void)bytes; }
void zmalloc_hybrid_arena_set_active(int active);   /* no-op stubs in zmalloc.c: nothing to gate, no arena tcache to flush */
void zmalloc_hybrid_arena_tcache_flush(void);
#endif

#if (defined(USE_JEMALLOC) && defined(HAVE_DEFRAG))
void zfree_no_tcache(void *ptr);
__attribute__((malloc)) void *zmalloc_no_tcache(size_t size);
#endif

#ifndef HAVE_MALLOC_SIZE
size_t zmalloc_size(void *ptr);
size_t zmalloc_usable_size(void *ptr);
#else
/* If we use 'zmalloc_usable_size()' to obtain additional available memory size
 * and manipulate it, we need to call 'extend_to_usable()' afterwards to ensure
 * the compiler recognizes this extra memory. However, if we use the pointer
 * obtained from z[*]_usable() family functions, there is no need for this step. */
#define zmalloc_usable_size(p) zmalloc_size(p)

/* derived from https://github.com/systemd/systemd/pull/25688
 * We use zmalloc_usable_size() everywhere to use memory blocks, but that is an abuse since the
 * malloc_usable_size() isn't meant for this kind of use, it is for diagnostics only. That is also why the
 * behavior is flaky when built with _FORTIFY_SOURCE, the compiler can sense that we reach outside
 * the allocated block and SIGABRT.
 * We use a dummy allocator function to tell the compiler that the new size of ptr is newsize.
 * The implementation returns the pointer as is; the only reason for its existence is as a conduit for the
 * alloc_size attribute. This cannot be a static inline because gcc then loses the attributes on the function.
 * See: https://gcc.gnu.org/bugzilla/show_bug.cgi?id=96503 */
__attribute__((alloc_size(2),noinline)) void *extend_to_usable(void *ptr, size_t size);
#endif

int get_proc_stat_ll(int i, long long *res);

#ifdef REDIS_TEST
int zmalloc_test(int argc, char **argv, int flags);
#endif

#endif /* __ZMALLOC_H */
