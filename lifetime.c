/*
 * Copyright (c) 2026 Ivan Maidanski
 *
 * THIS MATERIAL IS PROVIDED AS IS, WITH ABSOLUTELY NO WARRANTY EXPRESSED
 * OR IMPLIED.  ANY USE IS AT YOUR OWN RISK.
 *
 * Permission is hereby granted to use or copy this program
 * for any purpose, provided the above notices are retained on all copies.
 * Permission to modify the code and to distribute modified code is granted,
 * provided the above notices are retained, and a notice that the code was
 * modified is included with the above copyright notice.
 */

/*
 * Optional allocation lifetime forensics.
 *
 * The module maintains a table of the allocations delivered through
 * GC_malloc(), GC_malloc_atomic() and GC_malloc_uncollectable() together
 * with a process-unique, nonzero, never-reused (within the process)
 * `uint64_t` identity assigned at delivery time.  The table is keyed by
 * the current base address of each tracked allocation and supports:
 *
 *   - GC_lifetime_lookup(): base/interior address -> identity;
 *   - GC_take_lifetime_snapshot(): a consistent, independently owned copy
 *     of all live records sorted by identity;
 *   - hooks invoked from the allocator and from the end of a successful
 *     collection for free, in-place realloc, relocating realloc and
 *     post-collection reconciliation.
 *
 * Consistency model: every mutation of the table and every snapshot copy
 * happen under `LT_lock`.  A snapshot therefore observes one complete
 * table state; a realloc move is published as a single remove-old/
 * insert-new operation carrying the same identity (never a temporary new
 * identity).  The lock ordering is allocator lock (`GC_lock`) ->
 * `LT_lock` (free/reconcile paths); all other paths take `LT_lock` alone,
 * so no lock cycle with the allocator lock, collection or user callbacks
 * is possible.
 *
 * The metadata is allocated with the ordinary system allocator (libc
 * `malloc`/`free`), never with the tracked GC allocator, and stores only
 * integer addresses/ids.  It is not part of the GC root sets and thus can
 * never keep a recorded object alive or associate a stale bare address
 * with a later reuse.
 *
 * If metadata allocation fails or the identity counter is exhausted, the
 * forensic state is latched as unavailable (`lt_fatal`); the original
 * allocator entry points keep their usual return contracts and subsequent
 * snapshots fail explicitly instead of reporting an incomplete set.
 */

#include "private/gc_priv.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef GC_LIFETIME_TRACKING

#  if defined(GC_THREADS)
#    include <pthread.h>
#  endif

/* Number of hash buckets for the base-address -> entry map.  Must be a
 * power of two. */
#  define LT_BUCKET_BITS 10
#  define LT_BUCKETS (1u << LT_BUCKET_BITS)
#  define LT_BUCKET_MASK (LT_BUCKETS - 1u)

struct lt_entry {
  uint64_t id;
  uintptr_t base;
  size_t size; /*< current size in the `GC_size()` sense */
  int kind;   /*< value returned by `GC_get_kind_and_size()` */
  unsigned seen; /*< reconciliation generation marker */
  struct lt_entry *next; /*< hash chain */
};

static struct lt_entry *lt_buckets[LT_BUCKETS];

/* Next identity to assign; starts at 1 so 0 is never a valid identity. */
static uint64_t lt_next_id = 1;

/* Latched once forensic bookkeeping can no longer represent the complete
 * tracked set (metadata OOM or identity exhaustion). */
static int lt_fatal;

#  if defined(GC_THREADS)
static pthread_mutex_t LT_lock = PTHREAD_MUTEX_INITIALIZER;
#    define LT_LOCK() pthread_mutex_lock(&LT_lock)
#    define LT_UNLOCK() pthread_mutex_unlock(&LT_lock)
#  else
/* The library is built single-threaded; no synchronization is needed. */
#    define LT_LOCK() (void)0
#    define LT_UNLOCK() (void)0
#  endif

/* Hash an address into a bucket index (pointer-mixing finalizer). */
static unsigned
lt_hash_addr(uintptr_t addr)
{
  uint64_t x = (uint64_t)addr;

  x ^= x >> 33;
  x *= UINT64_C(0xff51afd7ed558ccd);
  x ^= x >> 33;
  x *= UINT64_C(0xc4ceb9fe1a85ec53);
  x ^= x >> 33;
  return (unsigned)(x & LT_BUCKET_MASK);
}

/* Find the entry keyed by `base`; caller holds `LT_lock`. */
static struct lt_entry *
lt_find_locked(uintptr_t base)
{
  struct lt_entry *e = lt_buckets[lt_hash_addr(base)];

  for (; e != NULL; e = e->next) {
    if (e->base == base)
      return e;
  }
  return NULL;
}

/* Unlink and release `e` from its hash bucket; caller holds `LT_lock`. */
static void
lt_remove_entry_locked(struct lt_entry *e)
{
  unsigned bucket = lt_hash_addr(e->base);
  struct lt_entry **pp = &lt_buckets[bucket];

  while (*pp != e) {
    GC_ASSERT(*pp != NULL);
    pp = &(*pp)->next;
  }
  *pp = e->next;
  free(e);
}

/* Allocate the next process-unique identity; returns 0 and latches the
 * fatal state on exhaustion; caller holds `LT_lock`. */
static uint64_t
lt_alloc_id_locked(void)
{
  uint64_t id;

  if (lt_fatal || 0 == lt_next_id) {
    lt_fatal = 1;
    return 0;
  }
  id = lt_next_id;
  lt_next_id = (UINT64_MAX == id) ? 0 : id + 1;
  return id;
}

GC_INNER void
GC_lifetime_note_new(void *p)
{
  struct lt_entry *e;
  size_t sz = 0;
  int kind;
  uint64_t id;
  unsigned bucket;

  if (UNLIKELY(NULL == p))
    return;

  /* Header fields are stable for a delivered object; this is a lock-free
   * read of the block header. */
  kind = GC_get_kind_and_size(p, &sz);

  LT_LOCK();
  if (UNLIKELY(lt_fatal)) {
    LT_UNLOCK();
    return;
  }
  id = lt_alloc_id_locked();
  if (UNLIKELY(0 == id)) {
    LT_UNLOCK();
    return;
  }

  /* Defensive: if the address still has a record (which should have been
   * terminated by the free/reconcile/move hooks), the old identity is
   * dead and the new delivery supersedes it.  This also prevents two
   * records from sharing a key. */
  e = lt_find_locked((uintptr_t)p);
  if (LIKELY(e == NULL)) {
    e = (struct lt_entry *)malloc(sizeof(struct lt_entry));
    if (UNLIKELY(NULL == e)) {
      lt_fatal = 1;
      LT_UNLOCK();
      return;
    }
  } else {
    lt_remove_entry_locked(e);
    e = (struct lt_entry *)malloc(sizeof(struct lt_entry));
    if (UNLIKELY(NULL == e)) {
      lt_fatal = 1;
      LT_UNLOCK();
      return;
    }
  }

  e->id = id;
  e->base = (uintptr_t)p;
  e->size = sz;
  e->kind = kind;
  e->seen = 0;
  bucket = lt_hash_addr(e->base);
  e->next = lt_buckets[bucket];
  lt_buckets[bucket] = e;
  LT_UNLOCK();
}

GC_INNER void
GC_lifetime_note_free(void *base)
{
  struct lt_entry *e;

  if (UNLIKELY(NULL == base))
    return;

  LT_LOCK();
  e = lt_find_locked((uintptr_t)base);
  if (LIKELY(e != NULL))
    lt_remove_entry_locked(e);
  LT_UNLOCK();
}

GC_INNER void
GC_lifetime_note_realloc_inplace(void *p)
{
  struct lt_entry *e;
  size_t sz = 0;
  int kind;

  if (UNLIKELY(NULL == p))
    return;

  kind = GC_get_kind_and_size(p, &sz);

  LT_LOCK();
  e = lt_find_locked((uintptr_t)p);
  if (LIKELY(e != NULL)) {
    e->size = sz;
    e->kind = kind;
  }
  LT_UNLOCK();
}

GC_INNER void
GC_lifetime_note_realloc_move(void *old_base, void *new_base)
{
  struct lt_entry *e;
  struct lt_entry **pp;
  unsigned old_bucket, new_bucket;
  size_t sz = 0;
  int kind;

  if (UNLIKELY(NULL == old_base || NULL == new_base))
    return;

  kind = GC_get_kind_and_size(new_base, &sz);

  LT_LOCK();
  e = lt_find_locked((uintptr_t)old_base);
  if (UNLIKELY(NULL == e)) {
    /* The old allocation was not tracked (e.g. a non-covered allocator
     * path); nothing to transfer. */
    LT_UNLOCK();
    return;
  }

  /* Publish the move atomically: unlink the old key and reinsert under
   * the new key with the very same identity.  No intermediate record
   * with a fresh identity is ever visible to a snapshot. */
  old_bucket = lt_hash_addr(e->base);
  pp = &lt_buckets[old_bucket];
  while (*pp != e) {
    GC_ASSERT(*pp != NULL);
    pp = &(*pp)->next;
  }
  *pp = e->next;

  e->base = (uintptr_t)new_base;
  e->size = sz;
  e->kind = kind;
  new_bucket = lt_hash_addr(e->base);
  e->next = lt_buckets[new_bucket];
  lt_buckets[new_bucket] = e;
  LT_UNLOCK();
}

/* Enumeration callback for the post-collection reconciliation.  Runs with
 * the allocator lock held (by `GC_finish_collection`) and with `LT_lock`
 * held; marks the record of every visited reachable object. */
static void GC_CALLBACK
lt_mark_reachable(void *obj, size_t bytes, void *client_data)
{
  struct lt_entry *e;

  (void)client_data;
  e = lt_find_locked((uintptr_t)obj);
  if (e != NULL) {
    e->seen = 1;
    /* `bytes` is the block object size (`hhdr->hb_sz`), i.e. exactly the
     * `GC_size()` value for the object. */
    e->size = bytes;
    e->kind = HDR((ptr_t)obj)->hb_obj_kind;
  }
}

GC_INNER void
GC_lifetime_reconcile_after_collection(void)
{
  unsigned b;

  /* If bookkeeping is already latched unavailable, snapshots fail anyway;
   * do not touch the (possibly incomplete) table. */
  if (UNLIKELY(lt_fatal))
    return;

  LT_LOCK();

  /* Clear the per-cycle seen marker. */
  for (b = 0; b < LT_BUCKETS; b++) {
    struct lt_entry *e = lt_buckets[b];

    for (; e != NULL; e = e->next)
      e->seen = 0;
  }

  /* After a successful collection the mark state is authoritative:
   * reachable objects (including conservatively rooted ones and objects
   * queued for finalization, which were re-marked by `GC_finalize`) are
   * visited; dead objects are not.  Uncollectable kinds keep their mark
   * bits and are visited as well.  Blocks already released by the sweep
   * setup are skipped by the block walk. */
  GC_enumerate_reachable_objects_inner(lt_mark_reachable, NULL);

  /* Drop records whose objects were proven dead.  This happens at
   * collection completion, without waiting for lazy sweeping to reach
   * the object's page. */
  for (b = 0; b < LT_BUCKETS; b++) {
    struct lt_entry **pp = &lt_buckets[b];

    while (*pp != NULL) {
      struct lt_entry *e = *pp;

      if (!e->seen) {
        *pp = e->next;
        free(e);
      } else {
        pp = &e->next;
      }
    }
  }

  LT_UNLOCK();
}

GC_API int GC_CALL
GC_lifetime_lookup(const void *p, uint64_t *id)
{
  struct lt_entry *e;

  if (UNLIKELY(NULL == p || NULL == id))
    return 0;

  LT_LOCK();
  e = lt_find_locked((uintptr_t)p);
  if (NULL == e) {
    /* Interior pointer: resolve to the object base the way `GC_base`
     * does, then look up the base. */
    void *base = GC_base((void *)p);

    if (base != NULL)
      e = lt_find_locked((uintptr_t)base);
  }
  if (NULL == e) {
    LT_UNLOCK();
    return 0;
  }
  *id = e->id;
  LT_UNLOCK();
  return 1;
}

static int
lt_record_id_cmp(const void *a, const void *b)
{
  const GC_lifetime_record *ra = (const GC_lifetime_record *)a;
  const GC_lifetime_record *rb = (const GC_lifetime_record *)b;

  if (ra->id < rb->id)
    return -1;
  if (ra->id > rb->id)
    return 1;
  return 0;
}

GC_API int GC_CALL
GC_take_lifetime_snapshot(GC_lifetime_snapshot **out)
{
  GC_lifetime_snapshot *snap;
  GC_lifetime_record *recs;
  size_t count = 0;
  size_t i;
  unsigned b;
  struct lt_entry *e;

  if (UNLIKELY(NULL == out))
    return GC_NO_MEMORY;

  LT_LOCK();
  if (UNLIKELY(lt_fatal)) {
    LT_UNLOCK();
    return GC_NO_MEMORY;
  }

  for (b = 0; b < LT_BUCKETS; b++) {
    for (e = lt_buckets[b]; e != NULL; e = e->next)
      count++;
  }

  recs = (GC_lifetime_record *)malloc((count == 0 ? 1 : count)
                                      * sizeof(GC_lifetime_record));
  if (UNLIKELY(NULL == recs)) {
    lt_fatal = 1;
    LT_UNLOCK();
    return GC_NO_MEMORY;
  }

  i = 0;
  for (b = 0; b < LT_BUCKETS; b++) {
    for (e = lt_buckets[b]; e != NULL; e = e->next) {
      recs[i].id = e->id;
      recs[i].base = e->base;
      recs[i].size = e->size;
      recs[i].kind = e->kind;
      i++;
    }
  }
  LT_UNLOCK();

  qsort(recs, count, sizeof(GC_lifetime_record), lt_record_id_cmp);

  snap = (GC_lifetime_snapshot *)malloc(sizeof(GC_lifetime_snapshot));
  if (UNLIKELY(NULL == snap)) {
    free(recs);
    return GC_NO_MEMORY;
  }
  snap->records = recs;
  snap->count = count;

  /* Publish only after the whole snapshot is built; on any failure above
   * `*out` is left untouched. */
  *out = snap;
  return GC_SUCCESS;
}

GC_API void GC_CALL
GC_free_lifetime_snapshot(GC_lifetime_snapshot *snapshot)
{
  if (UNLIKELY(NULL == snapshot))
    return;
  free((void *)snapshot->records);
  free(snapshot);
}

#else /* !GC_LIFETIME_TRACKING */

/* Feature compiled out: the public entry points still exist so that
 * client code and the hook call sites link unchanged; lookups always miss
 * and snapshots report the feature as unimplemented. */

GC_API int GC_CALL
GC_lifetime_lookup(const void *p, uint64_t *id)
{
  (void)p;
  (void)id;
  return 0;
}

GC_API int GC_CALL
GC_take_lifetime_snapshot(GC_lifetime_snapshot **out)
{
  (void)out;
  return GC_UNIMPLEMENTED;
}

GC_API void GC_CALL
GC_free_lifetime_snapshot(GC_lifetime_snapshot *snapshot)
{
  (void)snapshot;
}

GC_INNER void
GC_lifetime_note_new(void *p)
{
  (void)p;
}

GC_INNER void
GC_lifetime_note_free(void *base)
{
  (void)base;
}

GC_INNER void
GC_lifetime_note_realloc_inplace(void *p)
{
  (void)p;
}

GC_INNER void
GC_lifetime_note_realloc_move(void *old_base, void *new_base)
{
  (void)old_base;
  (void)new_base;
}

GC_INNER void
GC_lifetime_reconcile_after_collection(void)
{
}

#endif /* !GC_LIFETIME_TRACKING */
