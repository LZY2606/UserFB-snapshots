/* ----------------------------------------------------------------------------
Structured audit window for release checks (implementation).

See `mimalloc/audit_stats.h` for the contract. The window is a fixed ring of
generation slots with a fixed table of heap rows per slot; all storage is
static so the recording path never allocates. Each settled check is submitted
exactly once (the per-invocation `settled` flag in the hook context makes this
structural), and rows are aggregated under a per-slot lock.

Locking note: the `mi_lock(lock) { ... }` macro releases the lock only when its
body runs to completion (the release is the loop increment), so this file never
`return`s or `break`s out of a `mi_lock` block; early exits use explicit
acquire/release with a single release label.
-----------------------------------------------------------------------------*/

#include "mimalloc.h"
#include "mimalloc/audit_stats.h"
#include "mimalloc/internal.h"          // mi_page_t / mi_heap_t, locks, process callbacks

#include <errno.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

typedef struct mi_audit_slot_row_s {
  uint64_t heap_id;                                   // library heap sequence (may be 0 for the main heap)
  int      occupied;                                  // row slot in use (heap_id 0 is a valid id)
  uint64_t checks[MI_AUDIT_CHECK_COUNT];
  uint64_t outcome[MI_AUDIT_OUTCOME_COUNT];
  uint64_t policy[MI_AUDIT_POLICY_COUNT];
  uint64_t saturated;
} mi_audit_slot_row_t;

typedef struct mi_audit_slot_s {
  mi_lock_t             lock;                         // protects this slot's rows
  uint64_t              gen;                          // generation number held (0 = empty)
  mi_audit_slot_row_t   rows[MI_AUDIT_HEAP_ROWS];
} mi_audit_slot_t;

static struct mi_audit_window_s {
  mi_lock_t          window_lock;                     // serializes boundaries and reads
  _Atomic(int)       open;                            // recording enabled
  _Atomic(uint64_t) active_gen;                       // generation currently receiving events
  _Atomic(uint64_t) sealed_gen;                      // highest sealed generation (cursor bound)
  _Atomic(uint64_t) saturated_total;
  _Atomic(uint64_t) dropped_total;
  mi_audit_slot_t    slots[MI_AUDIT_GEN_SLOTS];
} g_audit;

static mi_atomic_once_t g_audit_init_once = { MI_ATOMIC_VAR_INIT(0), MI_LOCK_INITIALIZER };

static uint32_t mi_audit_slot_index(uint64_t gen) {
  return (uint32_t)((gen - 1) % (uint64_t)MI_AUDIT_GEN_SLOTS);
}

/* Oldest generation still present in the ring given the current active gen.
   The ring holds at most MI_AUDIT_GEN_SLOTS generations (active included). */
static uint64_t mi_audit_oldest_retained(uint64_t active) {
  return (active <= (uint64_t)MI_AUDIT_GEN_SLOTS) ? 1 : (active - (uint64_t)MI_AUDIT_GEN_SLOTS + 1);
}

// ---------------------------------------------------------------------------
// Initialization / lifecycle
// ---------------------------------------------------------------------------

static void mi_audit_ensure_init(void) {
  if (_mi_atomic_once_enter(&g_audit_init_once)) {
    mi_lock_init(&g_audit.window_lock);
    for (unsigned i = 0; i < MI_AUDIT_GEN_SLOTS; i++) {
      mi_lock_init(&g_audit.slots[i].lock);
    }
    mi_atomic_store_relaxed(&g_audit.open, 0);
    mi_atomic_store_relaxed(&g_audit.active_gen, 1);
    mi_atomic_store_relaxed(&g_audit.sealed_gen, 0);
    mi_atomic_store_relaxed(&g_audit.saturated_total, 0);
    mi_atomic_store_relaxed(&g_audit.dropped_total, 0);
    _mi_atomic_once_release(&g_audit_init_once);
  }
}

MI_AUDIT_API void _mi_audit_stats_init(void) {
  mi_audit_ensure_init();
  (void)mi_audit_open();
}

MI_AUDIT_API unsigned mi_audit_generation_slots(void) {
  return (unsigned)MI_AUDIT_GEN_SLOTS;
}

MI_AUDIT_API mi_audit_status_t mi_audit_open(void) {
  mi_audit_ensure_init();
  mi_lock(&g_audit.window_lock) {
    for (unsigned i = 0; i < MI_AUDIT_GEN_SLOTS; i++) {
      mi_lock(&g_audit.slots[i].lock) {
        g_audit.slots[i].gen = 0;
        memset(g_audit.slots[i].rows, 0, sizeof(g_audit.slots[i].rows));
      }
    }
    mi_atomic_store_relaxed(&g_audit.active_gen, 1);
    mi_atomic_store_relaxed(&g_audit.sealed_gen, 0);
    mi_atomic_store_relaxed(&g_audit.saturated_total, 0);
    mi_atomic_store_relaxed(&g_audit.dropped_total, 0);
    mi_atomic_store_release(&g_audit.open, 1);
  }
  return MI_AUDIT_OK;
}

MI_AUDIT_API mi_audit_status_t mi_audit_close(void) {
  mi_audit_ensure_init();
  mi_atomic_store_release(&g_audit.open, 0);
  return MI_AUDIT_OK;
}

MI_AUDIT_API int mi_audit_is_open(void) {
  return mi_atomic_load_acquire(&g_audit.open) != 0;
}

MI_AUDIT_API mi_audit_cursor_t mi_audit_cursor_start(void) {
  mi_audit_cursor_t c;
  c.gen = 0; c.seq = 0; c.slot = 0; c.flags = 0;
  return c;
}

MI_AUDIT_API mi_audit_cursor_t mi_audit_boundary(void) {
  mi_audit_ensure_init();
  mi_audit_cursor_t c;
  c.flags = 0;
  mi_lock(&g_audit.window_lock) {
    const uint64_t sealed = mi_atomic_load_relaxed(&g_audit.active_gen);
    mi_audit_slot_t* const sealed_slot = &g_audit.slots[mi_audit_slot_index(sealed)];
    sealed_slot->gen = sealed;  // the sealed generation owns this slot

    mi_atomic_store_release(&g_audit.sealed_gen, sealed);

    const uint64_t next = sealed + 1;
    mi_audit_slot_t* const next_slot = &g_audit.slots[mi_audit_slot_index(next)];
    if (next_slot->gen != 0 && next_slot->gen != next) {
      // The ring is full: recycle the slot holding the oldest generation at this
      // position. Any later read covering that generation gets INTERVAL_EVICTED.
      mi_lock(&next_slot->lock) {
        next_slot->gen = 0;
        memset(next_slot->rows, 0, sizeof(next_slot->rows));
      }
    }
    next_slot->gen = next;
    mi_atomic_store_relaxed(&g_audit.active_gen, next);

    c.gen  = sealed;
    c.seq  = sealed;
    c.slot = mi_audit_slot_index(sealed);
  }
  return c;
}

MI_AUDIT_API uint64_t mi_audit_saturated_total(void) {
  return mi_atomic_load_relaxed(&g_audit.saturated_total);
}

MI_AUDIT_API uint64_t mi_audit_dropped_total(void) {
  return mi_atomic_load_relaxed(&g_audit.dropped_total);
}

MI_AUDIT_API uint64_t mi_audit_heap_id(const struct mi_heap_s* heap) {
  return (heap != NULL ? (uint64_t)heap->heap_seq : 0);
}

// ---------------------------------------------------------------------------
// Policy classification (pure)
// ---------------------------------------------------------------------------

MI_AUDIT_API mi_audit_policy_t mi_audit_classify_policy(int err,
                                                        int secure_build,
                                                        int has_custom_callback,
                                                        int static_termination_guaranteed) {
  if (err == 0) return MI_AUDIT_POLICY_NONE;
  // A static guarantee (notably the secure-build `EFAULT` abort after the
  // handler returns) wins over a registered callback: the recorded policy is
  // the built-in terminating strategy.
  if (static_termination_guaranteed) return MI_AUDIT_POLICY_BUILTIN_TERMINATE;
  if (err == EFAULT && secure_build) return MI_AUDIT_POLICY_BUILTIN_TERMINATE;
  if (has_custom_callback) return MI_AUDIT_POLICY_CALLBACK;
  return MI_AUDIT_POLICY_DEFAULT;
}

MI_AUDIT_API int mi_audit_build_secure(void) {
#if MI_SECURE
  return 1;
#else
  return 0;
#endif
}

MI_AUDIT_API int mi_audit_build_padding(void) {
#if MI_PADDING
  return 1;
#else
  return 0;
#endif
}

MI_AUDIT_API int mi_audit_default_terminates(int err) {
  // Mirror `mi_error_default` in src/util/options.c for the check error codes.
#if MI_DEBUG > 0
  if (err == EFAULT) return 1;
#endif
#if defined(MI_XMALLOC) && MI_XMALLOC
  if (err == ENOMEM || err == EOVERFLOW || err == EINVAL) return 1;
#endif
  (void)err;
  return 0;
}

static int mi_audit_custom_callback_installed(void) {
  const mi_process_sealed_t* const sealed = mi_process_get_sealed();
  void* arg = NULL;
  mi_error_fun* const handler =
    (mi_error_fun*)_mi_process_get_callback(&sealed->error_handler, &sealed->error_arg, &arg);
  return (handler != NULL);
}

static mi_audit_policy_t mi_audit_classify_live(int err) {
  const int secure = mi_audit_build_secure();
  const int has_cb = mi_audit_custom_callback_installed();
  // In secure builds `mi_error_message_va` unconditionally aborts on EFAULT
  // after the error handler returns (see options.c).
  const int guaranteed = (secure && err == EFAULT);
  return mi_audit_classify_policy(err, secure, has_cb, guaranteed);
}

// ---------------------------------------------------------------------------
// Aggregation
// ---------------------------------------------------------------------------

static void mi_audit_sat_add(uint64_t* counter, uint64_t n, uint64_t* row_saturated) {
  if (*counter >= UINT64_MAX - n) {
    *counter = UINT64_MAX;
    (*row_saturated)++;
    mi_atomic_increment_relaxed(&g_audit.saturated_total);
  }
  else {
    *counter += n;
  }
}

// Submit one settled event into the active generation. The caller has already
// classified the policy. Returns the status (DISABLED when recording is off).
static mi_audit_status_t mi_audit_submit(mi_audit_check_t check,
                                          mi_audit_outcome_t outcome,
                                          mi_audit_policy_t policy,
                                          uint64_t heap_id) {
  if (!mi_atomic_load_relaxed(&g_audit.open)) return MI_AUDIT_DISABLED;
  const uint64_t gen = mi_atomic_load_relaxed(&g_audit.active_gen);
  if (gen == 0) return MI_AUDIT_DISABLED;

  mi_audit_slot_t* const slot = &g_audit.slots[mi_audit_slot_index(gen)];
  mi_audit_slot_row_t* row = NULL;
  int table_full = 0;

  mi_lock(&slot->lock) {
    for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
      if (slot->rows[i].occupied && slot->rows[i].heap_id == heap_id) { row = &slot->rows[i]; break; }
    }
    if (row == NULL) {
      for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
        if (!slot->rows[i].occupied) {
          row = &slot->rows[i];
          row->occupied = 1;
          row->heap_id = heap_id;
          break;
        }
      }
      if (row == NULL) table_full = 1;
    }
    if (row != NULL) {
      mi_audit_sat_add(&row->checks[check], 1, &row->saturated);
      mi_audit_sat_add(&row->outcome[outcome], 1, &row->saturated);
      mi_audit_sat_add(&row->policy[policy], 1, &row->saturated);
    }
  }

  if (table_full) mi_atomic_increment_relaxed(&g_audit.dropped_total);
  return MI_AUDIT_OK;
}

MI_AUDIT_API mi_audit_status_t mi_audit_inject(mi_audit_check_t check,
                                               mi_audit_outcome_t outcome,
                                               int err,
                                               uint64_t heap_id,
                                               int has_custom_callback,
                                               int static_termination_guaranteed) {
  mi_audit_ensure_init();
  if (check <= MI_AUDIT_CHECK_NONE || check >= MI_AUDIT_CHECK_COUNT) return MI_AUDIT_ERR_ARG;
  if (outcome < 0 || outcome >= MI_AUDIT_OUTCOME_COUNT) return MI_AUDIT_ERR_ARG;
  const mi_audit_policy_t policy =
    mi_audit_classify_policy(err, mi_audit_build_secure(),
                             has_custom_callback ? 1 : 0,
                             static_termination_guaranteed ? 1 : 0);
  return mi_audit_submit(check, outcome, policy, heap_id);
}

MI_AUDIT_API uint64_t mi_audit_active_total(void) {
  mi_audit_ensure_init();
  const uint64_t gen = mi_atomic_load_relaxed(&g_audit.active_gen);
  if (gen == 0) return 0;
  mi_audit_slot_t* const slot = &g_audit.slots[mi_audit_slot_index(gen)];
  uint64_t total = 0;
  mi_lock(&slot->lock) {
    for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
      const mi_audit_slot_row_t* const row = &slot->rows[i];
      if (row->occupied) {
        for (int o = 0; o < MI_AUDIT_OUTCOME_COUNT; o++) total += row->outcome[o];
      }
    }
  }
  return total;
}

MI_AUDIT_API mi_audit_status_t mi_audit_test_prime_saturation(uint64_t heap_id) {
  mi_audit_ensure_init();
  const uint64_t gen = mi_atomic_load_relaxed(&g_audit.active_gen);
  if (gen == 0) return MI_AUDIT_ERR_ARG;
  mi_audit_slot_t* const slot = &g_audit.slots[mi_audit_slot_index(gen)];
  mi_audit_status_t result = MI_AUDIT_ERR_ARG;
  mi_lock_acquire(&slot->lock);
  for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
    mi_audit_slot_row_t* const row = &slot->rows[i];
    if (row->occupied && row->heap_id == heap_id) {
      row->outcome[MI_AUDIT_OUTCOME_PASS] = UINT64_MAX;
      result = MI_AUDIT_OK;
      break;
    }
  }
  mi_lock_release(&slot->lock);
  return result;
}

// ---------------------------------------------------------------------------
// Range reads
// ---------------------------------------------------------------------------

static size_t mi_audit_slot_row_count_locked(const mi_audit_slot_t* slot) {
  size_t n = 0;
  for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
    if (slot->rows[i].occupied) n++;
  }
  return n;
}

MI_AUDIT_API mi_audit_status_t mi_audit_read(mi_audit_cursor_t start,
                                             mi_audit_cursor_t end,
                                             mi_audit_row_t* rows,
                                             size_t max_rows,
                                             size_t* needed) {
  mi_audit_ensure_init();
  if (needed != NULL) *needed = 0;
  if (end.gen < start.gen) return MI_AUDIT_ERR_CURSOR;

  const uint64_t sealed0 = mi_atomic_load_acquire(&g_audit.sealed_gen);
  const uint64_t active0 = mi_atomic_load_relaxed(&g_audit.active_gen);
  if (end.gen > sealed0) return MI_AUDIT_ERR_CURSOR;  // end must be a returned boundary
  // A generation h lives in its slot until generation h + SLOTS is opened; the
  // oldest retained generation is `active - SLOTS + 1` (clamped to generation 1).
  if (start.gen + 1 < mi_audit_oldest_retained(active0)) {
    return MI_AUDIT_ERR_INTERVAL_EVICTED;
  }

  mi_audit_status_t status = MI_AUDIT_OK;
  size_t total = 0;

  mi_lock_acquire(&g_audit.window_lock);
  {
    // Re-check against the current rotation state while holding the window lock.
    const uint64_t sealed = mi_atomic_load_relaxed(&g_audit.sealed_gen);
    const uint64_t active = mi_atomic_load_relaxed(&g_audit.active_gen);
    if (end.gen > sealed) { status = MI_AUDIT_ERR_CURSOR; goto read_done; }
    if (start.gen + 1 < mi_audit_oldest_retained(active)) {
      status = MI_AUDIT_ERR_INTERVAL_EVICTED; goto read_done;
    }

    for (uint64_t gen = start.gen + 1; gen <= end.gen; gen++) {
      mi_audit_slot_t* const slot = &g_audit.slots[mi_audit_slot_index(gen)];
      mi_lock(&slot->lock) {
        total += mi_audit_slot_row_count_locked(slot);
      }
    }
    if (needed != NULL) *needed = total;
    if (total == 0) goto read_done;
    if (rows == NULL || max_rows < total) { status = MI_AUDIT_ERR_NEED_CAPACITY; goto read_done; }

    size_t out = 0;
    for (uint64_t gen = start.gen + 1; gen <= end.gen; gen++) {
      mi_audit_slot_t* const slot = &g_audit.slots[mi_audit_slot_index(gen)];
      mi_lock(&slot->lock) {
        for (unsigned i = 0; i < MI_AUDIT_HEAP_ROWS; i++) {
          const mi_audit_slot_row_t* const src = &slot->rows[i];
          if (!src->occupied) continue;
          mi_audit_row_t* const dst = &rows[out++];
          dst->heap_id = src->heap_id;
          dst->generation = gen;
          memcpy(dst->checks, src->checks, sizeof(dst->checks));
          memcpy(dst->outcome, src->outcome, sizeof(dst->outcome));
          memcpy(dst->policy, src->policy, sizeof(dst->policy));
          dst->saturated = src->saturated;
        }
      }
    }
    if (needed != NULL) *needed = out;
  }
read_done:
  mi_lock_release(&g_audit.window_lock);
  return status;
}

// ---------------------------------------------------------------------------
// Check-site hook (used by src/alloc/free.c)
// ---------------------------------------------------------------------------

MI_AUDIT_API void _mi_audit_check_begin(mi_audit_settle_t* s, int check, const void* page) {
  if (s == NULL) return;
  s->page = page;
  s->check = check;
  s->settled = 0;
  // Capture the recording state at check entry; the settlement itself resolves
  // the heap identity and generation at the moment the result is decided.
  s->active = mi_atomic_load_relaxed(&g_audit.open) != 0;
}

MI_AUDIT_API void _mi_audit_check_settle(mi_audit_settle_t* s, int outcome, int err) {
  if (s == NULL || !s->active || s->settled) return;
  s->settled = 1;  // exactly one result per entered check invocation

  if (s->check <= MI_AUDIT_CHECK_NONE || s->check >= MI_AUDIT_CHECK_COUNT) return;
  if (outcome < 0 || outcome >= MI_AUDIT_OUTCOME_COUNT) return;

  const mi_page_t* const page = (const mi_page_t* const)s->page;
  uint64_t heap_id = 0;
  if (page != NULL && page->heap != NULL) {
    heap_id = (uint64_t)page->heap->heap_seq;
  }

  const mi_audit_policy_t policy = mi_audit_classify_live(err);
  (void)mi_audit_submit((mi_audit_check_t)s->check,
                         (mi_audit_outcome_t)outcome, policy, heap_id);
}
