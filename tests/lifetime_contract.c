/*
 * Lifetime tracking contract tests.
 *
 * Registered through `register_contract()` (called by `baseline/driver.c`)
 * via `contract_add()` from `baseline/contract.h`; this file has no `main`.
 *
 * The four groups are:
 *   - identity:   stable ids, interior addresses, kinds/sizes, snapshots;
 *   - realloc:    in-place retention, relocating transfer, NULL/0
 *                 semantics and failed realloc;
 *   - collection: prompt pruning after successful GC, aborted/incremental
 *                 attempts, conservative roots and finalizer queuing;
 *   - threads:    barrier-phased overlap of snapshots with concurrent
 *                 allocation/free/realloc and cross-thread identity
 *                 uniqueness (built only with GC_THREADS, i.e. the TLS
 *                 variant of `baseline/run.sh`).
 *
 * Scenarios are constructed for real (free-then-reuse, in-place and moving
 * realloc, GC before/after, aborted marking, barrier-synchronized threads);
 * assertions check known identities, addresses, sizes/kinds and the
 * immutable contents of older snapshots, not just counts.
 */

#include "contract.h"

#include "gc/gc.h"
#include "gc/gc_mark.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GC_THREADS
#  include <pthread.h>
#  include "gc/gc_pthread_redirects.h"
#endif

/* A value that cannot be a valid identity; used to prove lookup does not
 * touch `*id` on a miss. */
#define LT_SENTINEL UINT64_C(0x0123456789abcdef)

#if defined(__GNUC__) || defined(__clang__)
#  define LT_NOINLINE __attribute__((noinline))
#else
#  define LT_NOINLINE
#endif

/* ------------------------------------------------------------------ */
/* Small assertion/query helpers (all used from the test main thread). */
/* ------------------------------------------------------------------ */

static const GC_lifetime_record *
lt_snap_find(const GC_lifetime_snapshot *s, uint64_t id)
{
  size_t i;

  if (s == NULL)
    return NULL;
  for (i = 0; i < s->count; i++) {
    if (s->records[i].id == id)
      return &s->records[i];
  }
  return NULL;
}

/* Validate the global snapshot invariants: nonzero ids, ascending order
 * (which also proves absence of duplicate ids). */
static void
lt_expect_snapshot_invariants(const GC_lifetime_snapshot *s, const char *tag)
{
  size_t i;

  contract_expect(s != NULL, tag);
  if (s == NULL)
    return;
  contract_expect(s->count == 0 || s->records != NULL, tag);
  for (i = 0; i < s->count; i++) {
    contract_expect(s->records[i].id != 0, "snapshot record id is nonzero");
    if (i > 0) {
      contract_expect(s->records[i - 1].id < s->records[i].id,
                      "snapshot records sorted by ascending unique id");
    }
  }
}

static uint64_t
lt_expect_found(const void *p, const char *tag)
{
  uint64_t id = 0;
  int rc = GC_lifetime_lookup(p, &id);

  contract_expect(rc == 1, tag);
  contract_expect(id != 0, tag);
  return id;
}

static void
lt_expect_missing(const void *p, const char *tag)
{
  uint64_t id = LT_SENTINEL;
  int rc = GC_lifetime_lookup(p, &id);

  contract_expect(rc == 0, tag);
  contract_expect(id == LT_SENTINEL, "lookup miss leaves *id untouched");
}

/* Check a snapshot record against the live object and the values reported
 * by `GC_size()` / `GC_get_kind_and_size()`.  `want_kind < 0` skips the
 * exact kind check. */
static void
lt_expect_record(const GC_lifetime_record *r, const void *p, int want_kind,
                 const char *tag)
{
  size_t sz = 0;
  int kind = GC_get_kind_and_size(p, &sz);

  contract_expect(r != NULL, tag);
  if (r == NULL)
    return;
  contract_expect(r->id != 0, "record id nonzero");
  contract_expect(r->base == (uintptr_t)p, "record base is the object base");
  contract_expect(r->size == GC_size(p), "record size equals GC_size");
  contract_expect(r->size == sz, "record size equals GC_get_kind_and_size");
  contract_expect(r->kind == kind, "record kind equals GC_get_kind_and_size");
  if (want_kind >= 0)
    contract_expect(r->kind == want_kind, "record kind matches allocator");
}

static int
lt_take(GC_lifetime_snapshot **s, const char *tag)
{
  int rc = GC_take_lifetime_snapshot(s);

  contract_expect(rc == GC_SUCCESS, tag);
  if (rc == GC_SUCCESS)
    lt_expect_snapshot_invariants(*s, tag);
  return rc;
}

/* Overwrite a large chunk of the (stale) stack around the constructing
 * frames with zero words so the conservative stack scanner cannot retain
 * a dropped object through a leftover pointer.  This is the test-side
 * frame isolation required for the "metadata never keeps objects alive"
 * check; the collector itself stays conservative (as documented). */
#define LT_CLOBBER_BYTES (128u * 1024u)
static LT_NOINLINE void
lt_clobber_stack(void)
{
  volatile unsigned char buf[LT_CLOBBER_BYTES];
  unsigned i;

  for (i = 0; i < LT_CLOBBER_BYTES; i++)
    buf[i] = 0;
}

/* Observation box owned by ordinary system memory (never scanned by the
 * GC and never using the tracked allocator); it carries only integer
 * identity/address data out of an isolated construction frame. */
struct lt_box {
  uint64_t id;
  uintptr_t base;
};

/* Allocate an object that the caller does not keep a pointer to; report
 * only its identity and base through the libc-owned box.  The pointer
 * never escapes this noinline frame. */
static LT_NOINLINE void
lt_make_dead(struct lt_box *box, size_t sz, int which)
{
  void *p;
  uint64_t id = 0;

  if (which == 0)
    p = GC_malloc(sz);
  else if (which == 1)
    p = GC_malloc_atomic(sz);
  else
    p = GC_malloc_uncollectable(sz);
  if (p == NULL) {
    fprintf(stderr, "lifetime_contract: allocation of %u bytes failed\n",
            (unsigned)sz);
    exit(69);
  }
  memset(p, 0x5d, sz > 64 ? 64 : sz);
  if (!GC_lifetime_lookup(p, &id) || id == 0) {
    fprintf(stderr, "lifetime_contract: lookup of fresh allocation failed\n");
    exit(70);
  }
  box->id = id;
  box->base = (uintptr_t)p;
  p = NULL;
}

/* Quiet warning handler for the deterministic OOM/realloc-failure case. */
static void GC_CALLBACK
lt_quiet_warn(const char *msg, GC_word arg)
{
  (void)msg;
  (void)arg;
}

/* ------------------------------------------------------------------ */
/* Group: identity                                                    */
/* ------------------------------------------------------------------ */

static void
case_identity_basic(void)
{
  GC_lifetime_snapshot *before = NULL, *snap = NULL;
  uint64_t id_a, id_b, id_c, id_z;
  uint64_t id2;
  unsigned char *a, *b, *c, *z;
  unsigned offsets[] = {0, 1, 7, 13, 37, 63};
  unsigned i;
  int stack_var = 0;
  void *sysmem;
  uint64_t sentinel;

  contract_expect(GC_take_lifetime_snapshot(&before) == GC_SUCCESS,
                  "initial snapshot succeeds");
  lt_expect_snapshot_invariants(before, "initial snapshot invariants");

  a = (unsigned char *)GC_malloc(48);
  b = (unsigned char *)GC_malloc_atomic(64);
  c = (unsigned char *)GC_malloc_uncollectable(80);
  z = (unsigned char *)GC_malloc(0);
  contract_expect(a != NULL && b != NULL && c != NULL && z != NULL,
                  "three allocator entry points and zero-size alloc succeed");
  memset(a, 0x39, 48);
  memset(b, 0x6b, 64);
  memset(c, 0xc3, 80);

  id_a = lt_expect_found(a, "GC_malloc gets identity");
  id_b = lt_expect_found(b, "GC_malloc_atomic gets identity");
  id_c = lt_expect_found(c, "GC_malloc_uncollectable gets identity");
  id_z = lt_expect_found(z, "zero-size allocation gets identity");
  contract_expect(id_a != id_b && id_a != id_c && id_a != id_z
                      && id_b != id_c && id_b != id_z && id_c != id_z,
                  "fresh identities are distinct");
  contract_expect(id_a < id_b && id_b < id_c && id_c < id_z,
                  "identities are assigned in delivery order");

  /* Interior addresses resolve to the same identity as the base. */
  for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
    size_t off = offsets[i] % GC_size(a);
    contract_expect(GC_lifetime_lookup(a + off, &id2) == 1 && id2 == id_a,
                    "interior address of GC_malloc shares identity");
  }
  for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
    size_t off = offsets[i] % GC_size(b);
    contract_expect(GC_lifetime_lookup(b + off, &id2) == 1 && id2 == id_b,
                    "interior address of GC_malloc_atomic shares identity");
  }
  {
    size_t szc = GC_size(c);
    size_t offs_c[] = {0, 1, 9, szc / 2, szc - 1};
    for (i = 0; i < sizeof(offs_c) / sizeof(offs_c[0]); i++) {
      contract_expect(GC_lifetime_lookup(c + offs_c[i], &id2) == 1
                          && id2 == id_c,
                      "interior address of uncollectable shares identity");
    }
  }

  /* NULL and non-GC pointers are misses and leave the id untouched. */
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(NULL, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "NULL lookup is a miss without writing id");
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(&stack_var, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "stack address is not a tracked allocation");
  sysmem = malloc(32);
  contract_expect(sysmem != NULL, "system malloc works");
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(sysmem, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "libc heap address is not a tracked allocation");
  free(sysmem);

  contract_expect(lt_take(&snap, "snapshot after basic allocations")
                      == GC_SUCCESS,
                  "snapshot after allocations");
  lt_expect_record(lt_snap_find(snap, id_a), a, 1 /* NORMAL */,
                   "snapshot record for GC_malloc");
  lt_expect_record(lt_snap_find(snap, id_b), b, 0 /* PTRFREE */,
                   "snapshot record for GC_malloc_atomic");
  lt_expect_record(lt_snap_find(snap, id_c), c, 2 /* UNCOLLECTABLE */,
                   "snapshot record for GC_malloc_uncollectable");
  lt_expect_record(lt_snap_find(snap, id_z), z, 1,
                   "snapshot record for zero-size allocation");
  contract_expect(snap->count >= 4, "snapshot contains at least the four");

  /* The earlier snapshot is independent and must not contain the newer
   * identities; its own contents stay frozen. */
  contract_expect(lt_snap_find(before, id_a) == NULL
                      && lt_snap_find(before, id_b) == NULL
                      && lt_snap_find(before, id_c) == NULL,
                  "old snapshot is not rewritten by later allocations");
  lt_expect_snapshot_invariants(before, "old snapshot still valid");

  GC_free(a);
  GC_free(b);
  GC_free(c);
  GC_free(z);
  GC_free_lifetime_snapshot(snap);
  GC_free_lifetime_snapshot(before);
  GC_free_lifetime_snapshot(NULL); /* must be accepted */
}

static void
case_identity_reuse_new_id(void)
{
  GC_lifetime_snapshot *snap = NULL;
  void *p, *q;
  uint64_t id1, id2;
  uintptr_t addr;
  uint64_t sentinel;
  const GC_lifetime_record *r;

  /* The uncollectable kind is served by the global locked free list in
   * every build (it does not use the thread-local fast path), so this
   * constructs the classic free->same-address-reuse sequence
   * deterministically in both serial and TLS builds. */
  p = GC_malloc_uncollectable(48);
  contract_expect(p != NULL, "allocation for reuse scenario");
  id1 = lt_expect_found(p, "first identity before free");
  addr = (uintptr_t)p;

  GC_free(p);
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(p, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "freed identity no longer resolves");

  q = GC_malloc_uncollectable(48);
  contract_expect(q != NULL, "reallocation at reused address");
  contract_expect((uintptr_t)q == addr, "address is reused");
  id2 = lt_expect_found(q, "reused address gets a new identity");
  contract_expect(id2 != id1 && id2 != 0,
                  "reused address carries a fresh identity");

  contract_expect(lt_take(&snap, "snapshot after reuse") == GC_SUCCESS,
                  "snapshot after reuse");
  r = lt_snap_find(snap, id2);
  contract_expect(r != NULL && r->base == addr,
                  "new identity recorded at reused base");
  contract_expect(lt_snap_find(snap, id1) == NULL,
                  "terminated identity absent from new snapshot");
  /* The same address must not appear twice with two identities. */
  {
    size_t i;
    unsigned same_addr = 0;
    unsigned id2_hits = 0;
    for (i = 0; i < snap->count; i++) {
      if (snap->records[i].base == addr)
        same_addr++;
      if (snap->records[i].id == id2)
        id2_hits++;
    }
    contract_expect(same_addr == 1, "exactly one record at the reused address");
    contract_expect(id2_hits == 1, "new identity appears exactly once");
  }

  GC_free(q);
  GC_free_lifetime_snapshot(snap);
}

static void
case_identity_large_objects(void)
{
  GC_lifetime_snapshot *snap = NULL;
  unsigned char *la, *lb, *lc;
  uint64_t ida, idb, idc, id2;
  size_t sz;
  size_t offs[] = {4096 * 37, 123457, 262144 - 16};
  unsigned i;

  /* Well above MAXOBJBYTES (HBLKSIZE/2 == 2048 on this platform). */
  la = (unsigned char *)GC_malloc(262144);
  lb = (unsigned char *)GC_malloc_atomic(262144);
  lc = (unsigned char *)GC_malloc_uncollectable(262144);
  contract_expect(la != NULL && lb != NULL && lc != NULL,
                  "large allocations succeed");
  memset(la, 0x71, 262144);
  memset(lb, 0x72, 262144);
  memset(lc, 0x73, 262144);

  ida = lt_expect_found(la, "large GC_malloc identity");
  idb = lt_expect_found(lb, "large atomic identity");
  idc = lt_expect_found(lc, "large uncollectable identity");
  contract_expect(ida != idb && ida != idc && idb != idc,
                  "large identities distinct");

  sz = GC_size(la);
  contract_expect(sz >= 262144, "GC_size of large object covers request");
  for (i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
    size_t off = offs[i] < sz ? offs[i] : sz - 8;
    contract_expect(GC_lifetime_lookup(la + off, &id2) == 1 && id2 == ida,
                    "deep interior of large object shares identity");
  }
  contract_expect(GC_lifetime_lookup(lb + 200000, &id2) == 1 && id2 == idb,
                  "interior of large atomic shares identity");
  contract_expect(GC_lifetime_lookup(lc + 200000, &id2) == 1 && id2 == idc,
                  "interior of large uncollectable shares identity");

  contract_expect(lt_take(&snap, "large snapshot") == GC_SUCCESS,
                  "snapshot with large objects");
  lt_expect_record(lt_snap_find(snap, ida), la, 1, "large NORMAL record");
  lt_expect_record(lt_snap_find(snap, idb), lb, 0, "large PTRFREE record");
  lt_expect_record(lt_snap_find(snap, idc), lc, 2,
                   "large UNCOLLECTABLE record");

  GC_free(la);
  GC_free(lb);
  GC_free(lc);
  GC_free_lifetime_snapshot(snap);
}

/* ------------------------------------------------------------------ */
/* Group: realloc                                                     */
/* ------------------------------------------------------------------ */

static void
case_realloc_inplace(void)
{
  GC_lifetime_snapshot *snap = NULL;
  unsigned char *p, *q, *a, *qa;
  uint64_t id, ida, idq;
  const GC_lifetime_record *r;
  uintptr_t base_before;

  p = (unsigned char *)GC_malloc(48);
  contract_expect(p != NULL, "inplace: initial alloc");
  memset(p, 0x5a, 48);
  id = lt_expect_found(p, "inplace: identity before realloc");
  base_before = (uintptr_t)p;

  /* 48 -> 49 stays in the same granule size class and is well within the
   * in-place growth/shrink window (same sequence as baseline/current.c). */
  q = (unsigned char *)GC_realloc(p, 49);
  contract_expect(q == p, "48->49 realloc succeeds in place");
  idq = lt_expect_found(q, "inplace: identity after 48->49");
  contract_expect(idq == id, "in-place realloc retains identity");

  q = (unsigned char *)GC_realloc(q, 56);
  contract_expect(q == p, "56-byte request still served in place");
  contract_expect(GC_lifetime_lookup(q, &idq) == 1 && idq == id,
                  "identity retained across second in-place realloc");

  q = (unsigned char *)GC_realloc(q, 32);
  contract_expect(q == p, "shrink-to-half boundary stays in place");
  contract_expect(GC_lifetime_lookup(q, &idq) == 1 && idq == id,
                  "identity retained across in-place shrink");

  contract_expect(lt_take(&snap, "inplace snapshot") == GC_SUCCESS,
                  "snapshot after in-place reallocs");
  r = lt_snap_find(snap, id);
  lt_expect_record(r, q, 1, "inplace record refreshed");
  contract_expect(r != NULL && r->base == base_before,
                  "inplace record keeps the same base");

  /* Atomic variant. */
  a = (unsigned char *)GC_malloc_atomic(40);
  contract_expect(a != NULL, "atomic initial alloc");
  ida = lt_expect_found(a, "atomic identity");
  qa = (unsigned char *)GC_realloc(a, 41);
  contract_expect(qa == a, "atomic 40->41 in place");
  {
    uint64_t ida_after = 0;
    contract_expect(GC_lifetime_lookup(qa, &ida_after) == 1
                        && ida_after == ida,
                    "atomic in-place retains identity");
  }

  GC_free(q);
  GC_free(qa);
  GC_free_lifetime_snapshot(snap);
}

static void
case_realloc_move(void)
{
  GC_lifetime_snapshot *before = NULL, *after = NULL;
  unsigned char *p, *q;
  uint64_t id, idq;
  const GC_lifetime_record *rb, *ra;
  uint64_t sentinel;
  size_t i;

  p = (unsigned char *)GC_malloc(64);
  contract_expect(p != NULL, "move: initial alloc");
  for (i = 0; i < 64; i++)
    p[i] = (unsigned char)(0x70 + (i & 0x0f));
  id = lt_expect_found(p, "move: identity before");

  contract_expect(GC_take_lifetime_snapshot(&before) == GC_SUCCESS,
                  "pre-move snapshot");
  rb = lt_snap_find(before, id);
  contract_expect(rb != NULL && rb->base == (uintptr_t)p,
                  "pre-move snapshot records old base");

  /* Grow far beyond the small-object range: the library relocates. */
  q = (unsigned char *)GC_realloc(p, 32768);
  contract_expect(q != NULL, "move: large realloc succeeds");
  contract_expect(q != p, "32768-byte realloc relocates the object");
  {
    int ok = 1;
    for (i = 0; i < 64; i++) {
      if (q[i] != (unsigned char)(0x70 + (i & 0x0f)))
        ok = 0;
    }
    contract_expect(ok, "all 64 moved bytes preserved");
  }

  idq = lt_expect_found(q, "move: identity at new address");
  contract_expect(idq == id, "relocating realloc transfers the same identity");

  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(p, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "old address no longer resolves after move");

  contract_expect(lt_take(&after, "post-move snapshot") == GC_SUCCESS,
                  "post-move snapshot");
  ra = lt_snap_find(after, id);
  lt_expect_record(ra, q, 1, "post-move record at new base");
  contract_expect(ra != NULL && ra->base == (uintptr_t)q,
                  "identity now points at the new address");
  {
    size_t hits_id = 0, hits_old_base = 0;
    for (i = 0; i < after->count; i++) {
      if (after->records[i].id == id)
        hits_id++;
      if (after->records[i].base == (uintptr_t)p)
        hits_old_base++;
    }
    contract_expect(hits_id == 1, "moved identity appears exactly once");
    contract_expect(hits_old_base == 0, "no record left at old address");
  }

  /* The old snapshot keeps the identity at the old address forever. */
  rb = lt_snap_find(before, id);
  contract_expect(rb != NULL && rb->base == (uintptr_t)p,
                  "old snapshot content is frozen at the old base");
  lt_expect_snapshot_invariants(before, "old snapshot still ordered");

  GC_free(q);
  GC_free_lifetime_snapshot(after);
  GC_free_lifetime_snapshot(before);
}

static void
case_realloc_move_large_and_shrink(void)
{
  GC_lifetime_snapshot *snap = NULL;
  unsigned char *p, *q, *r, *s;
  uint64_t idp, idr, idq, ids;
  size_t i;
  int ok;

  /* Large -> larger relocation with content sampled across the block. */
  p = (unsigned char *)GC_malloc(200000);
  contract_expect(p != NULL, "large move: alloc");
  memset(p, 0x11, 200000);
  p[0] = 0xAA;
  p[100000] = 0xBB;
  p[199999] = 0xCC;
  idp = lt_expect_found(p, "large move: id");

  q = (unsigned char *)GC_realloc(p, 400000);
  contract_expect(q != NULL && q != p, "large growth relocates");
  contract_expect(q[0] == 0xAA && q[100000] == 0xBB && q[199999] == 0xCC,
                  "large move preserves sampled contents");
  contract_expect(GC_lifetime_lookup(q, &idq) == 1 && idq == idp,
                  "large move transfers identity");

  /* Small-class object shrunk far below half its size takes the move
   * branch (allocate/copy/free) as well. */
  r = (unsigned char *)GC_malloc(2000);
  contract_expect(r != NULL, "shrink move: alloc");
  for (i = 0; i < 64; i++)
    r[i] = (unsigned char)(0x80 + i);
  idr = lt_expect_found(r, "shrink move: id");
  s = (unsigned char *)GC_realloc(r, 16);
  contract_expect(s != NULL && s != r, "aggressive shrink relocates");
  ok = 1;
  for (i = 0; i < 16; i++)
    if (s[i] != (unsigned char)(0x80 + i))
      ok = 0;
  contract_expect(ok, "shrink move preserves copied prefix");
  contract_expect(GC_lifetime_lookup(s, &ids) == 1 && ids == idr,
                  "shrink move transfers identity");
  lt_expect_missing(r, "shrink old address gone");

  contract_expect(lt_take(&snap, "large/shrink snapshot") == GC_SUCCESS,
                  "snapshot");
  lt_expect_record(lt_snap_find(snap, idp), q, 1, "large moved record");
  lt_expect_record(lt_snap_find(snap, idr), s, 1, "shrunk moved record");

  GC_free(q);
  GC_free(s);
  GC_free_lifetime_snapshot(snap);
}

static void
case_realloc_null_and_zero(void)
{
  void *p = GC_realloc(NULL, 123);
  void *q;
  uint64_t idp, idq;
  uint64_t sentinel;

  contract_expect(p != NULL, "GC_realloc(NULL, n) allocates");
  idp = lt_expect_found(p, "GC_realloc(NULL, n) is a new tracked allocation");

  q = GC_malloc(64);
  contract_expect(q != NULL, "alloc for realloc(p, 0)");
  idq = lt_expect_found(q, "id before zero-size realloc");

  contract_expect(GC_realloc(q, 0) == NULL,
                  "GC_realloc(p, 0) follows the library free semantics");
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup(q, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "GC_realloc(p, 0) terminates the identity");

  /* The allocation produced via realloc(NULL, ...) is normally freed. */
  GC_free(p);
  (void)idp;
  (void)idq;
}

static void
case_realloc_failure_unchanged(void)
{
  GC_warn_proc old_warn = GC_get_warn_proc();
  unsigned char *p;
  uint64_t id;
  size_t sz_before;
  void *bad;
  GC_lifetime_snapshot *snap = NULL;
  const GC_lifetime_record *r;

  p = (unsigned char *)GC_malloc(64);
  contract_expect(p != NULL, "failure case: alloc");
  memset(p, 0x4d, 64);
  id = lt_expect_found(p, "failure case: id");
  sz_before = GC_size(p);

  /* Cap the heap below its current size so expansion cannot satisfy a
   * 64 MiB request; the allocator returns NULL through the OOM path
   * (default OOM handler returns NULL) without touching `p`. */
  GC_set_warn_proc(lt_quiet_warn);
  GC_set_max_heap_size(1);
  bad = GC_realloc(p, 64u * 1024u * 1024u);
  GC_set_max_heap_size(0); /* 0 means no limit */
  GC_set_warn_proc(old_warn);

  contract_expect(bad == NULL, "over-large realloc fails under heap cap");
  {
    uint64_t got = 0;
    contract_expect(GC_lifetime_lookup(p, &got) == 1 && got == id,
                    "failed realloc keeps the identity");
  }
  contract_expect(GC_size(p) == sz_before,
                  "failed realloc keeps the size");
  contract_expect(p[0] == 0x4d && p[63] == 0x4d,
                  "failed realloc leaves contents intact");

  contract_expect(lt_take(&snap, "failure snapshot") == GC_SUCCESS,
                  "snapshot after failed realloc");
  r = lt_snap_find(snap, id);
  contract_expect(r != NULL && r->base == (uintptr_t)p
                      && r->size == sz_before,
                  "record unchanged after failed realloc");

  GC_free(p);
  GC_free_lifetime_snapshot(snap);
}

/* ------------------------------------------------------------------ */
/* Group: collection                                                  */
/* ------------------------------------------------------------------ */

/* Stop functions match `GC_stop_func` (`int (*)(void)`).  The counted
 * variant uses file-scope state because the stop callback receives no
 * argument; collection cases run sequentially on the main thread. */
static unsigned lt_stop_calls;
static unsigned lt_stop_after;

static int GC_CALLBACK
lt_abort_stop(void)
{
  return 1; /* always request abort at the first poll */
}

static int GC_CALLBACK
lt_counted_stop(void)
{
  lt_stop_calls++;
  return lt_stop_calls > lt_stop_after ? 1 : 0;
}

static void
case_collection_aborted_attempts(void)
{
  GC_lifetime_snapshot *snap = NULL;
  void *p = GC_malloc(64);
  uint64_t id;
  int rc;

  contract_expect(p != NULL, "abort case: anchored alloc");
  id = lt_expect_found(p, "abort case: id");

  /* An immediately aborted GC_try_to_collect must not prune anything. */
  rc = GC_try_to_collect(lt_abort_stop);
  contract_expect(rc == 0, "GC_try_to_collect with abort stop returns 0");
  {
    uint64_t got = 0;
    contract_expect(GC_lifetime_lookup(p, &got) == 1 && got == id,
                    "aborted collection keeps the record");
  }
  contract_expect(lt_take(&snap, "snapshot after abort") == GC_SUCCESS,
                  "snapshot after aborted GC");
  contract_expect(lt_snap_find(snap, id) != NULL,
                  "record present after aborted GC_try_to_collect");
  GC_free_lifetime_snapshot(snap);
  snap = NULL;

  /* A stop function that aborts after a few polls (during reclaim setup
   * or stopped marking) is likewise not a completed collection.  A tiny
   * heap may finish marking within one mark step before the stop is polled
   * again; either outcome is acceptable, and a strongly rooted object
   * must keep its record in both cases. */
  lt_stop_calls = 0;
  lt_stop_after = 2;
  rc = GC_try_to_collect(lt_counted_stop);
  contract_expect(rc == 0 || rc == 1, "counted stop collection resolves");
  {
    uint64_t got = 0;
    contract_expect(GC_lifetime_lookup(p, &got) == 1 && got == id,
                    "record survives interrupted/completed attempt");
  }
  contract_expect(lt_take(&snap, "snapshot after counted attempt")
                      == GC_SUCCESS,
                  "snapshot after counted stop attempt");
  contract_expect(lt_snap_find(snap, id) != NULL,
                  "record still present");

  GC_free(p);
  GC_free_lifetime_snapshot(snap);
}

static void
case_collection_dead_pruned(void)
{
  GC_lifetime_snapshot *snap = NULL;
  struct lt_box *small_box = (struct lt_box *)malloc(sizeof(*small_box));
  struct lt_box *large_box = (struct lt_box *)malloc(sizeof(*large_box));
  uint64_t sentinel;

  contract_expect(small_box != NULL && large_box != NULL, "observation boxes");

  /* Construct the doomed objects in noinline frames; the boxes live in
   * system memory and hold only integers, so neither the test stack nor
   * the forensic table can root the objects.  The large zeroed stack
   * region afterwards wipes stale pointer words left by the returned
   * construction frames so the conservative scanner cannot extend the
   * objects' lives through a leftover reference. */
  lt_make_dead(small_box, 64, 0 /* GC_malloc, small */);
  /* A distinctive multi-MiB size not used by any other case forces a
   * fresh heap region, so no stale stack word left by earlier cases can
   * happen to reference this address after block reuse. */
  lt_make_dead(large_box, (size_t)3 * 1024 * 1024 + 777,
               1 /* GC_malloc_atomic, large */);
  lt_clobber_stack();

  GC_gcollect();
  lt_clobber_stack();
  GC_gcollect();
  lt_clobber_stack();
  GC_gcollect(); /* repeated completed cycles settle lazy state */

  /* Confirmed-dead records must already be gone after collection
   * completion, without waiting for lazy sweep to reach the page. */
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup((void *)small_box->base, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "small dead object unresolved after GC");
  sentinel = LT_SENTINEL;
  contract_expect(GC_lifetime_lookup((void *)large_box->base, &sentinel) == 0
                      && sentinel == LT_SENTINEL,
                  "large dead object unresolved after GC");

  contract_expect(lt_take(&snap, "post-GC snapshot") == GC_SUCCESS,
                  "snapshot after collection prune");
  contract_expect(lt_snap_find(snap, small_box->id) == NULL,
                  "small dead record removed at collection completion");
  contract_expect(lt_snap_find(snap, large_box->id) == NULL,
                  "large dead record removed at collection completion");
  GC_free_lifetime_snapshot(snap);

  free(small_box);
  free(large_box);
}

struct lt_fin_box {
  uint64_t obj_id;
  uintptr_t obj_base;
  volatile int called;
  uint64_t fin_alloc_id;
  uintptr_t fin_alloc_base;
};

static void GC_CALLBACK
lt_test_finalizer(void *obj, void *client_data)
{
  struct lt_fin_box *box = (struct lt_fin_box *)client_data;
  void *p;
  uint64_t id = 0;

  (void)obj;
  box->called = 1;

  /* Finalizers may allocate normally; the delivery gets an identity. */
  p = GC_malloc(96);
  if (p == NULL)
    abort();
  memset(p, 0xf1, 96);
  if (!GC_lifetime_lookup(p, &id) || id == 0)
    abort();
  box->fin_alloc_id = id;
  box->fin_alloc_base = (uintptr_t)p;
}

static LT_NOINLINE void
lt_make_finalizable(struct lt_fin_box *box)
{
  void *p = GC_malloc(128);
  uint64_t id = 0;

  if (p == NULL)
    abort();
  memset(p, 0x7f, 128);
  if (!GC_lifetime_lookup(p, &id) || id == 0)
    abort();
  box->obj_id = id;
  box->obj_base = (uintptr_t)p;
  GC_register_finalizer(p, lt_test_finalizer, box, NULL, NULL);
  p = NULL;
}

static void
case_collection_rooted_and_finalized(void)
{
  GC_lifetime_snapshot *snap = NULL;
  void *rooted = GC_malloc(128);
  uint64_t rooted_id;
  struct lt_fin_box *fbox = (struct lt_fin_box *)calloc(1, sizeof(*fbox));
  uint64_t id2;
  int fin_rc;

  contract_expect(rooted != NULL && fbox != NULL, "root/finalizer setup");
  memset(rooted, 0x2b, 128);
  rooted_id = lt_expect_found(rooted, "strongly rooted object id");

  lt_make_finalizable(fbox);
  lt_clobber_stack();

  /* This collection marks the unreachable-but-finalizable object, queues
   * it for finalization and re-marks it so it survives the sweep; our
   * reconciliation must keep its identity. */
  GC_gcollect();
  fin_rc = GC_invoke_finalizers();
  (void)fin_rc;
  contract_expect(fbox->called == 1, "finalizer ran after collection");
  contract_expect(fbox->fin_alloc_id != 0,
                  "allocation inside finalizer got an identity");
  contract_expect(GC_lifetime_lookup((void *)fbox->fin_alloc_base, &id2) == 1
                      && id2 == fbox->fin_alloc_id,
                  "finalizer allocation is queryable");

  contract_expect(GC_lifetime_lookup((void *)fbox->obj_base, &id2) == 1
                      && id2 == fbox->obj_id,
                  "finalizer-queued object keeps identity after GC");
  contract_expect(lt_take(&snap, "snapshot with finalizer queue")
                      == GC_SUCCESS,
                  "snapshot while finalizer object alive");
  contract_expect(lt_snap_find(snap, fbox->obj_id) != NULL,
                  "queued-for-finalization record retained");
  contract_expect(lt_snap_find(snap, rooted_id) != NULL,
                  "conservatively/strongly rooted record retained");
  GC_free_lifetime_snapshot(snap);
  snap = NULL;

  /* After the finalizer has run and no root remains, the next completed
   * collection proves the object dead and removes its record. */
  lt_clobber_stack();
  GC_gcollect();
  lt_clobber_stack();
  GC_gcollect();

  lt_expect_missing((void *)fbox->obj_base,
                    "finalized object resolved after next GC");
  contract_expect(lt_take(&snap, "post-finalization snapshot")
                      == GC_SUCCESS,
                  "snapshot after finalization cycle");
  contract_expect(lt_snap_find(snap, fbox->obj_id) == NULL,
                  "finalized dead record removed");
  contract_expect(lt_snap_find(snap, rooted_id) != NULL,
                  "still-rooted record survives the extra GCs");

  GC_free(rooted);
  GC_free_lifetime_snapshot(snap);
  free(fbox);
}

static void
case_collection_incremental_steps(void)
{
  GC_lifetime_snapshot *snap = NULL;
  void *anchors[16];
  uint64_t ids[16];
  struct lt_box *dead = (struct lt_box *)malloc(sizeof(*dead));
  int i;
  int in_progress;
  int steps = 0;

  contract_expect(dead != NULL, "incremental box");
  GC_enable_incremental();

  /* A linked-ish batch gives the incremental marker real work.  The array
   * itself is a strong root, so these stay live throughout. */
  for (i = 0; i < 16; i++) {
    anchors[i] = GC_malloc(256 + (size_t)i * 17);
    contract_expect(anchors[i] != NULL, "incremental anchors alloc");
    memset(anchors[i], (int)(0x30 + i), 64);
    ids[i] = lt_expect_found(anchors[i], "incremental anchor id");
  }
  lt_make_dead(dead, 96, 0);
  lt_clobber_stack();

  /* Drive incremental marking in steps; after every step (including ones
   * where a cycle is still in progress) all known live records must still
   * be present because reconciliation only runs at completion. */
  do {
    in_progress = GC_collect_a_little();
    steps++;
    contract_expect(steps < 100000, "incremental drain terminates");
    contract_expect(lt_take(&snap, "mid-incremental snapshot") == GC_SUCCESS,
                    "snapshot during incremental steps");
    for (i = 0; i < 16; i++) {
      contract_expect(lt_snap_find(snap, ids[i]) != NULL,
                      "anchor not deleted by intermediate marking step");
    }
    GC_free_lifetime_snapshot(snap);
    snap = NULL;
  } while (in_progress);

  /* A final full collection completes and prunes the isolated dead object. */
  GC_gcollect();
  {
    uint64_t sentinel = LT_SENTINEL;
    contract_expect(GC_lifetime_lookup((void *)dead->base, &sentinel) == 0
                        && sentinel == LT_SENTINEL,
                    "dead object pruned after incremental cycle completes");
  }
  contract_expect(lt_take(&snap, "post-incremental snapshot") == GC_SUCCESS,
                  "final incremental snapshot");
  contract_expect(lt_snap_find(snap, dead->id) == NULL,
                  "dead record removed after incremental completion");
  for (i = 0; i < 16; i++)
    contract_expect(lt_snap_find(snap, ids[i]) != NULL,
                    "anchors survive incremental collection");

  for (i = 0; i < 16; i++)
    GC_free(anchors[i]);
  GC_free_lifetime_snapshot(snap);
  free(dead);
}

/* ------------------------------------------------------------------ */
/* Group: threads (only built/run in the GC_THREADS/TLS variant)     */
/* ------------------------------------------------------------------ */

#ifdef GC_THREADS

#define LT_NWORK 4
#define LT_ROUNDS 6
#define LT_BURST 96
#define LT_REUSE_REPS 120

typedef struct {
  pthread_mutex_t lock;
  pthread_cond_t cond;
  unsigned participants;
  unsigned arrived;
  unsigned generation;
} lt_barrier;

static void
lt_barrier_init(lt_barrier *b, unsigned participants)
{
  pthread_mutex_init(&b->lock, NULL);
  pthread_cond_init(&b->cond, NULL);
  b->participants = participants;
  b->arrived = 0;
  b->generation = 0;
}

static void
lt_barrier_destroy(lt_barrier *b)
{
  pthread_mutex_destroy(&b->lock);
  pthread_cond_destroy(&b->cond);
}

static void
lt_barrier_wait(lt_barrier *b)
{
  unsigned gen;

  pthread_mutex_lock(&b->lock);
  gen = b->generation;
  b->arrived++;
  if (b->arrived == b->participants) {
    b->arrived = 0;
    b->generation++;
    pthread_cond_broadcast(&b->cond);
  } else {
    while (b->generation == gen)
      pthread_cond_wait(&b->cond, &b->lock);
  }
  pthread_mutex_unlock(&b->lock);
}

struct lt_worker_stat {
  long allocs;
  long frees;
  long reallocs;
  int errors;
};

struct lt_churn_arg {
  lt_barrier *start;
  lt_barrier *end;
  int wid;
  struct lt_worker_stat *st;
};

static void *
lt_churn_worker(void *arg)
{
  struct lt_churn_arg *a = (struct lt_churn_arg *)arg;
  void *live[8];
  int nlive = 0;
  int r, k;

  (void)a->wid;
  for (r = 0; r < LT_ROUNDS; r++) {
    lt_barrier_wait(a->start);
    for (k = 0; k < LT_BURST; k++) {
      int kind = (r + k) % 3;
      size_t sz = 32 + (size_t)((r * 13 + k * 7) % 4000);
      void *p;
      uint64_t id_before = 0, id_after = 0;
      int op = (r * 3 + k) % 5;

      if (kind == 0)
        p = GC_malloc(sz);
      else if (kind == 1)
        p = GC_malloc_atomic(sz);
      else
        p = GC_malloc_uncollectable(sz);
      if (p == NULL) {
        a->st->errors++;
        return NULL;
      }
      memset(p, (int)(0x40 + (k & 0x3f)), sz > 256 ? 256 : sz);
      if (!GC_lifetime_lookup(p, &id_before) || id_before == 0) {
        a->st->errors++;
        return NULL;
      }
      a->st->allocs++;

      if (op == 0) {
        GC_free(p);
        a->st->frees++;
      } else if (op == 4) {
        GC_freezero(p, sz);
        a->st->frees++;
      } else {
        void *q;
        if (op == 1) {
          q = GC_realloc(p, sz + 1); /* usually in place */
        } else if (op == 2) {
          q = GC_realloc(p, 65536 + (size_t)k * 1024); /* move */
        } else {
          q = p; /* keep until round end */
        }
        if (q == NULL) {
          a->st->errors++;
          return NULL;
        }
        if (op != 3) {
          if (!GC_lifetime_lookup(q, &id_after) || id_after != id_before) {
            /* Identity must be retained on in-place and transferred on
             * move, never changed. */
            a->st->errors++;
            return NULL;
          }
          a->st->reallocs++;
        }
        if (nlive < 8) {
          live[nlive++] = q;
        } else {
          GC_free(q);
          a->st->frees++;
        }
      }
    }
    while (nlive > 0)
      GC_free(live[--nlive]);
    lt_barrier_wait(a->end);
  }
  return NULL;
}

static void
case_threads_churn_snapshot(void)
{
  lt_barrier start_bar, end_bar;
  pthread_t threads[LT_NWORK];
  struct lt_churn_arg args[LT_NWORK];
  struct lt_worker_stat stats[LT_NWORK];
  void *anchors[8];
  uint64_t anchor_ids[8];
  GC_lifetime_snapshot *snap = NULL;
  int w, r, si, ai;
  long total_allocs = 0, total_frees = 0, total_reallocs = 0;

  for (ai = 0; ai < 8; ai++) {
    size_t sz = 64 + (size_t)ai * 4096;
    if (ai % 3 == 0)
      anchors[ai] = GC_malloc(sz);
    else if (ai % 3 == 1)
      anchors[ai] = GC_malloc_atomic(sz);
    else
      anchors[ai] = GC_malloc_uncollectable(sz);
    contract_expect(anchors[ai] != NULL, "thread case anchor alloc");
    memset(anchors[ai], 0xa0 + ai, 64);
    anchor_ids[ai] = lt_expect_found(anchors[ai], "thread anchor id");
  }

  lt_barrier_init(&start_bar, LT_NWORK + 1);
  lt_barrier_init(&end_bar, LT_NWORK + 1);
  for (w = 0; w < LT_NWORK; w++) {
    memset(&stats[w], 0, sizeof(stats[w]));
    args[w].start = &start_bar;
    args[w].end = &end_bar;
    args[w].wid = w;
    args[w].st = &stats[w];
    contract_expect(pthread_create(&threads[w], NULL, lt_churn_worker,
                                   &args[w]) == 0,
                    "churn worker created");
  }

  for (r = 0; r < LT_ROUNDS; r++) {
    lt_barrier_wait(&start_bar); /* release all workers into their burst */
    /* Several snapshots per round, taken while workers allocate/move/
     * free; the end barrier is reached only after these are done. */
    for (si = 0; si < 3; si++) {
      contract_expect(lt_take(&snap, "concurrent churn snapshot")
                          == GC_SUCCESS,
                      "snapshot during threaded churn");
      for (ai = 0; ai < 8; ai++) {
        const GC_lifetime_record *rec = lt_snap_find(snap, anchor_ids[ai]);
        contract_expect(rec != NULL,
                        "long-lived anchor visible in concurrent snapshot");
        if (rec != NULL) {
          contract_expect(rec->base == (uintptr_t)anchors[ai],
                          "anchor base stable under concurrent churn");
          contract_expect(rec->size == GC_size(anchors[ai]),
                          "anchor size stable under concurrent churn");
        }
      }
      GC_free_lifetime_snapshot(snap);
      snap = NULL;
    }
    lt_barrier_wait(&end_bar); /* all workers finished this round */
  }

  for (w = 0; w < LT_NWORK; w++)
    contract_expect(pthread_join(threads[w], NULL) == 0, "churn worker joined");

  for (w = 0; w < LT_NWORK; w++) {
    contract_expect(stats[w].errors == 0,
                    "worker observed consistent identity transitions");
    total_allocs += stats[w].allocs;
    total_frees += stats[w].frees;
    total_reallocs += stats[w].reallocs;
  }
  contract_expect(total_allocs >= LT_NWORK * LT_ROUNDS * LT_BURST,
                  "workers really performed concurrent allocations");
  contract_expect(total_reallocs > 0, "workers performed reallocs");
  contract_expect(total_frees > 0, "workers performed frees");

  /* Quiescent final snapshot: anchors still present and correct. */
  contract_expect(lt_take(&snap, "quiescent thread snapshot") == GC_SUCCESS,
                  "final snapshot after join");
  for (ai = 0; ai < 8; ai++) {
    lt_expect_record(lt_snap_find(snap, anchor_ids[ai]), anchors[ai], -1,
                     "anchor after threaded churn");
  }
  GC_free_lifetime_snapshot(snap);

  for (ai = 0; ai < 8; ai++)
    GC_free(anchors[ai]);
  lt_barrier_destroy(&start_bar);
  lt_barrier_destroy(&end_bar);
}

struct lt_reuse_iter {
  uint64_t old_id;
  uint64_t new_id;
  uintptr_t old_base;
  uintptr_t new_base;
};

struct lt_reuse_arg {
  lt_barrier *start;
  int wid;
  struct lt_reuse_iter *iters;
  int reps;
  int errors;
};

static void *
lt_reuse_worker(void *arg)
{
  struct lt_reuse_arg *a = (struct lt_reuse_arg *)arg;
  int i;

  (void)a->wid;
  lt_barrier_wait(a->start);
  for (i = 0; i < a->reps; i++) {
    void *p1 = GC_malloc_uncollectable(48);
    void *p2;
    uint64_t id1 = 0, id2 = 0;

    if (p1 == NULL || !GC_lifetime_lookup(p1, &id1) || id1 == 0) {
      a->errors++;
      return NULL;
    }
    a->iters[i].old_id = id1;
    a->iters[i].old_base = (uintptr_t)p1;
    GC_free(p1);

    p2 = GC_malloc_uncollectable(48);
    if (p2 == NULL || !GC_lifetime_lookup(p2, &id2) || id2 == 0) {
      a->errors++;
      return NULL;
    }
    a->iters[i].new_id = id2;
    a->iters[i].new_base = (uintptr_t)p2;
    /* Keep `p2` alive (uncollectable anyway) so the post-join snapshot can
     * check the new identity; the process is short-lived. */
  }
  return NULL;
}

static void
case_threads_reuse_identity(void)
{
  lt_barrier start_bar;
  pthread_t threads[LT_NWORK];
  struct lt_reuse_arg args[LT_NWORK];
  struct lt_reuse_iter iters[LT_NWORK][LT_REUSE_REPS];
  uint64_t all_ids[LT_NWORK * LT_REUSE_REPS * 2];
  GC_lifetime_snapshot *snap = NULL;
  int w, i, nids = 0;
  int si;

  lt_barrier_init(&start_bar, LT_NWORK + 1);
  for (w = 0; w < LT_NWORK; w++) {
    memset(iters[w], 0, sizeof(iters[w]));
    args[w].start = &start_bar;
    args[w].wid = w;
    args[w].iters = iters[w];
    args[w].reps = LT_REUSE_REPS;
    args[w].errors = 0;
    contract_expect(pthread_create(&threads[w], NULL, lt_reuse_worker,
                                    &args[w]) == 0,
                    "reuse worker created");
  }

  /* Release all workers at once and take overlapping snapshots. */
  lt_barrier_wait(&start_bar);
  for (si = 0; si < 6; si++) {
    contract_expect(lt_take(&snap, "concurrent reuse snapshot") == GC_SUCCESS,
                    "snapshot during concurrent reuse");
    GC_free_lifetime_snapshot(snap);
    snap = NULL;
  }

  for (w = 0; w < LT_NWORK; w++)
    contract_expect(pthread_join(threads[w], NULL) == 0, "reuse worker joined");
  lt_barrier_destroy(&start_bar);

  for (w = 0; w < LT_NWORK; w++) {
    contract_expect(args[w].errors == 0, "reuse worker had no errors");
    for (i = 0; i < LT_REUSE_REPS; i++) {
      struct lt_reuse_iter *it = &iters[w][i];
      contract_expect(it->old_id != 0 && it->new_id != 0,
                      "both reuse identities assigned");
      contract_expect(it->old_id != it->new_id,
                      "free+reuse always yields a new identity even under "
                      "cross-thread address reuse");
      all_ids[nids++] = it->old_id;
      all_ids[nids++] = it->new_id;
    }
  }

  /* Every identity observed across all threads and iterations is unique
   * process-wide. */
  {
    int a, b, duplicates = 0;
    for (a = 0; a < nids; a++) {
      for (b = a + 1; b < nids; b++) {
        if (all_ids[a] == all_ids[b])
          duplicates++;
      }
    }
    contract_expect(duplicates == 0,
                    "concurrent identities are globally unique");
  }

  /* After join: every surviving `new_id` is in the snapshot at its base;
   * every terminated `old_id` is absent. */
  contract_expect(lt_take(&snap, "post-reuse snapshot") == GC_SUCCESS,
                  "final reuse snapshot");
  for (w = 0; w < LT_NWORK; w++) {
    for (i = 0; i < LT_REUSE_REPS; i++) {
      struct lt_reuse_iter *it = &iters[w][i];
      const GC_lifetime_record *rn = lt_snap_find(snap, it->new_id);
      contract_expect(rn != NULL && rn->base == it->new_base,
                      "post-join new identity recorded at its base");
      contract_expect(lt_snap_find(snap, it->old_id) == NULL,
                      "terminated old identity absent after join");
    }
  }
  GC_free_lifetime_snapshot(snap);
}

#endif /* GC_THREADS */

/* ------------------------------------------------------------------ */
/* Registration entry point required by baseline/driver.c.             */
/* ------------------------------------------------------------------ */

void
register_contract(void)
{
  contract_add("identity", "identity_basic_lookup_snapshot",
                case_identity_basic);
  contract_add("identity", "identity_address_reuse_new_id",
                case_identity_reuse_new_id);
  contract_add("identity", "identity_large_objects",
                case_identity_large_objects);

  contract_add("realloc", "realloc_inplace_keeps_identity",
                case_realloc_inplace);
  contract_add("realloc", "realloc_move_transfers_identity",
                case_realloc_move);
  contract_add("realloc", "realloc_move_large_and_shrink",
                case_realloc_move_large_and_shrink);
  contract_add("realloc", "realloc_null_and_zero_semantics",
                case_realloc_null_and_zero);
  contract_add("realloc", "realloc_failure_unchanged",
                case_realloc_failure_unchanged);

  contract_add("collection", "collection_aborted_attempts_no_prune",
                case_collection_aborted_attempts);
  contract_add("collection", "collection_dead_pruned_promptly",
                case_collection_dead_pruned);
  contract_add("collection", "collection_rooted_and_finalized_kept",
                case_collection_rooted_and_finalized);
  contract_add("collection", "collection_incremental_steps",
                case_collection_incremental_steps);

#ifdef GC_THREADS
  contract_add("threads", "threads_churn_snapshot_overlap",
                case_threads_churn_snapshot);
  contract_add("threads", "threads_concurrent_reuse_unique_ids",
                case_threads_reuse_identity);
#endif
}
