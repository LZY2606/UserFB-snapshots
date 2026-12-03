/* ----------------------------------------------------------------------------
Structured audit window for the release checks (optional, privacy preserving).

The window records *actually executed* release checks only:

  - MI_AUDIT_CHECK_PADDING: the padding/canary check in `mi_check_padding_on_free`
    (compiled with `MI_PADDING`; guarded blocks take the direct skip path and are
    not recorded).
  - MI_AUDIT_CHECK_FREELIST_DF: the legacy secure-level free-list chain
    double-free check (`MI_SECURE>=3 && !MI_PADDING`); a free that only passes the
    quick link filter without entering the chain is not recorded.

Every entered single check settles exactly one result bucket
(pass / explicit reject / indeterminate). Rejection is classified together with
the disposition policy that is known at record time (before the error callback
runs). Rows contain only the library-assigned heap number, the audit generation
and classified counters -- never addresses or message contents.

The ring of fixed generation slots is statically allocated; the recording hot
path never allocates. Sampling boundaries are driven explicitly; each boundary
returns an immutable upper-bound cursor.
-----------------------------------------------------------------------------*/
#ifndef MI_AUDIT_STATS_H
#define MI_AUDIT_STATS_H

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define MI_AUDIT_API __attribute__((visibility("default")))
#else
#define MI_AUDIT_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed number of generation slots in the ring window. */
#ifndef MI_AUDIT_GEN_SLOTS
#define MI_AUDIT_GEN_SLOTS 8
#endif

/* Maximum distinct library heap numbers tracked per generation slot without
   allocating. Beyond this the events are counted as dropped (see
   `mi_audit_dropped_total`); the regression stays well below this bound. */
#ifndef MI_AUDIT_HEAP_ROWS
#define MI_AUDIT_HEAP_ROWS 64
#endif

/* Which real release check settled. Index 0 is reserved (NONE). */
typedef enum mi_audit_check_e {
  MI_AUDIT_CHECK_NONE        = 0,
  MI_AUDIT_CHECK_PADDING     = 1,  /* padding/canary check (MI_PADDING) */
  MI_AUDIT_CHECK_FREELIST_DF = 2,  /* legacy free-list chain double-free check */
  MI_AUDIT_CHECK_COUNT       = 3
} mi_audit_check_t;

/* The three separate settlement results. */
typedef enum mi_audit_outcome_e {
  MI_AUDIT_OUTCOME_PASS          = 0,  /* check completed and accepted the free */
  MI_AUDIT_OUTCOME_REJECT        = 1,  /* check explicitly rejected (EAGAIN/EFAULT) */
  MI_AUDIT_OUTCOME_INDETERMINATE = 2,  /* entered check whose result could not be settled */
  MI_AUDIT_OUTCOME_COUNT         = 3
} mi_audit_outcome_t;

/* Disposition policy known at the moment the result is recorded. */
typedef enum mi_audit_policy_e {
  MI_AUDIT_POLICY_NONE               = 0, /* no error dispatch (e.g. a pass) */
  MI_AUDIT_POLICY_BUILTIN_TERMINATE  = 1, /* built-in policy terminates (secure EFAULT) */
  MI_AUDIT_POLICY_DEFAULT            = 2, /* marked with the actual default policy */
  MI_AUDIT_POLICY_CALLBACK           = 3, /* a custom callback decides the disposition */
  MI_AUDIT_POLICY_COUNT              = 4
} mi_audit_policy_t;

typedef enum mi_audit_status_e {
  MI_AUDIT_OK                    = 0,
  MI_AUDIT_DISABLED              = 1,  /* recording is closed */
  MI_AUDIT_ERR_ARG               = 2,
  MI_AUDIT_ERR_NEED_CAPACITY     = 3,  /* *needed holds the required row count */
  MI_AUDIT_ERR_INTERVAL_EVICTED  = 4,  /* a requested generation was recycled */
  MI_AUDIT_ERR_CURSOR            = 5    /* malformed or unknown cursor pair */
} mi_audit_status_t;

/* Immutable upper-bound cursor returned by `mi_audit_boundary`.
   `gen` is the highest sealed generation; the range read covers (start.gen, end.gen]. */
typedef struct mi_audit_cursor_s {
  uint64_t gen;    /* sealed generation number (0 for the initial lower bound) */
  uint64_t seq;    /* monotonic boundary sequence */
  uint32_t slot;   /* ring slot that held the sealed generation */
  uint32_t flags;
} mi_audit_cursor_t;

/* One external row: only a library heap number, its generation, and classified
   counts. There are no pointers, strings, or error payloads. */
typedef struct mi_audit_row_s {
  uint64_t heap_id;                                      /* library-assigned heap sequence */
  uint64_t generation;                                   /* generation at decision time */
  uint64_t checks[MI_AUDIT_CHECK_COUNT];                /* settlements per check kind */
  uint64_t outcome[MI_AUDIT_OUTCOME_COUNT];             /* pass / reject / indeterminate */
  uint64_t policy[MI_AUDIT_POLICY_COUNT];                /* policy snapshot at record time */
  uint64_t saturated;                                   /* lost increments from saturation */
} mi_audit_row_t;

/* ---- lifecycle ---- */

/* Fixed generation slot count of the process-wide window. */
MI_AUDIT_API unsigned mi_audit_generation_slots(void);

/* Open (or reset and open) the window. The fixed ring is static storage, so
   this never allocates. Returns MI_AUDIT_OK. */
MI_AUDIT_API mi_audit_status_t mi_audit_open(void);

/* Stop recording. Checks and error dispatch are unchanged; later settlements
   are not counted. The retained window data is left untouched until the next
   `mi_audit_open`. */
MI_AUDIT_API mi_audit_status_t mi_audit_close(void);

MI_AUDIT_API int mi_audit_is_open(void);

/* Initial lower-bound cursor (generation 0). */
MI_AUDIT_API mi_audit_cursor_t mi_audit_cursor_start(void);

/* Actively divide a sampling boundary: seal the current generation, advance
   the ring, and return an immutable upper-bound cursor for the sealed window. */
MI_AUDIT_API mi_audit_cursor_t mi_audit_boundary(void);

/* Read the rows for the interval `(start.gen, end.gen]`.
   With `rows == NULL` (or `max_rows < *needed`) the call returns
   MI_AUDIT_ERR_NEED_CAPACITY and sets `*needed` to the number of rows required;
   no state or cursor is consumed. While every requested generation is still
   retained, repeated reads of the same cursor pair return identical rows.
   If a requested generation was already recycled, returns
   MI_AUDIT_ERR_INTERVAL_EVICTED. */
MI_AUDIT_API mi_audit_status_t mi_audit_read(mi_audit_cursor_t start,
                                             mi_audit_cursor_t end,
                                             mi_audit_row_t* rows,
                                             size_t max_rows,
                                             size_t* needed);

/* Total number of counter increments lost to uint64 saturation. */
MI_AUDIT_API uint64_t mi_audit_saturated_total(void);

/* Total settlements dropped because a generation table had no free heap row. */
MI_AUDIT_API uint64_t mi_audit_dropped_total(void);

/* Library-assigned number of a heap handle (`mi_heap_t` sequence). */
struct mi_heap_s;
MI_AUDIT_API uint64_t mi_audit_heap_id(const struct mi_heap_s* heap);

/* Pure policy classification used by the recording path and by the in-layer
   recording double in the regression. The arguments are finite build/runtime
   facts so every policy branch can be exercised without corrupting memory. */
MI_AUDIT_API mi_audit_policy_t mi_audit_classify_policy(int err,
                                                        int secure_build,
                                                        int has_custom_callback,
                                                        int static_termination_guaranteed);

/* Compile-time build facts of the linked library. */
MI_AUDIT_API int mi_audit_build_secure(void);   /* MI_SECURE != 0 */
MI_AUDIT_API int mi_audit_build_padding(void);  /* MI_PADDING != 0 */

/* Whether the built-in default error handler terminates for `err`, replicating
   the conditions in `src/util/options.c` (debug EFAULT abort, xmalloc aborts). */
MI_AUDIT_API int mi_audit_default_terminates(int err);

/* Pure recording seam: submit one finite enum settlement through the real
   window aggregation and classification path. This is the "in-layer pure
   recording double" used by the regression; it never touches allocator memory.
   `has_custom_callback` / `static_termination_guaranteed` are explicit enum
   inputs for the policy classification; the secure build fact comes from the
   linked library. */
MI_AUDIT_API mi_audit_status_t mi_audit_inject(mi_audit_check_t check,
                                               mi_audit_outcome_t outcome,
                                               int err,
                                               uint64_t heap_id,
                                               int has_custom_callback,
                                               int static_termination_guaranteed);

/* Number of settled events currently held in the active (unsealed) generation.
   Used by the regression to prove recording completed before an error callback. */
MI_AUDIT_API uint64_t mi_audit_active_total(void);

/* Test seam: force the PASS counter of the active-generation row for `heap_id`
   to UINT64_MAX so the next increment reports saturation. Returns MI_AUDIT_OK
   when the row exists. */
MI_AUDIT_API mi_audit_status_t mi_audit_test_prime_saturation(uint64_t heap_id);

/* ---- internal hook used by the release check sites in `src/alloc/free.c` ---- */

/* Per-invocation settlement context. A single check invocation creates one of
   these on its stack; the first settle wins so a chain check that already
   dispatched an EFAULT rejection cannot accumulate a later pass. */
typedef struct mi_audit_settle_s {
  const void* page;   /* const mi_page_t* (opaque in this header) */
  int         check;  /* mi_audit_check_t */
  int         active; /* recording was enabled when the check started */
  int         settled;
} mi_audit_settle_t;

/* One-time window initialization, called from process initialization. */
MI_AUDIT_API void _mi_audit_stats_init(void);

/* Begin a single entered check invocation (captures the check kind and the
   recording state). The page identity is resolved at settle time, i.e. when the
   result is decided. */
MI_AUDIT_API void _mi_audit_check_begin(mi_audit_settle_t* s, int check, const void* page);

/* Settle the one result of this invocation. Safe to call from every rejection
   site immediately before the existing `_mi_error_message` dispatch so the
   record is complete before the error callback runs. Subsequent calls for the
   same context are ignored. */
MI_AUDIT_API void _mi_audit_check_settle(mi_audit_settle_t* s, int outcome, int err);

#ifdef __cplusplus
}
#endif

#endif /* MI_AUDIT_STATS_H */
