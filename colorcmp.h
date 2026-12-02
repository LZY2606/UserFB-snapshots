/*
 *
 * honggfuzz - Parent-side differential color-comparison path
 * ----------------------------------------------------------
 *
 * Explicitly enabled, budget-bounded attribution between comparison
 * operands captured by the target library (libhfuzz/colortrace.c) and the
 * bytes of the seed input:
 *
 *   1. A probe session saves the original input bytes and runs the target
 *      once on the original input (execution #1).
 *   2. It recursively tries XOR-coloring intervals, left half first; each
 *      interval byte is transformed as
 *          colored[off] = original[off] ^ (1 + ((off*131 + 0xa4) % 255))
 *      and accepted colorings are retained.
 *   3. A coloring is accepted only when the target completes normally and
 *      every thread slot's complete sequence matches the original on
 *      (PC, width, per-site occurrence ordinal, left/right equality).
 *      A mismatch reverts the interval and triggers bisection; a single
 *      failing byte is not split further.
 *   4. The session is capped at HF_COLOR_SESSION_MAX_EXECS (64) target
 *      executions including the original; when the budget is spent the last
 *      accepted version is used and no extra probe is run.
 *   5. Original and last-accepted colored sequences are paired item by
 *      item. A changed operand whose byte pattern is found (LE and BE) in
 *      the original input and whose colored span matches the colored
 *      operand, with the other operand unchanged, yields a replacement
 *      candidate built from the unchanged counterpart.
 *   6. Candidates are sorted by (slot, sequence position, left-first,
 *      LE-first, input offset), deduplicated by final input bytes and
 *      capped at HF_COLOR_CANDIDATE_MAX (1024), with truncation reported.
 *
 * The candidate queue holds the original snapshot; every claim materializes
 * exactly one single-span replacement from that snapshot. Candidates are
 * claimed through mangle_mangleContent() (color_mangleClaim()), after which
 * the existing mutation logic resumes.
 *
 * Probe executions never enter the corpus, never update coverage/reward
 * state and are never treated as crashes by this module.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 */

#ifndef _HF_COLORCMP_H_
#define _HF_COLORCMP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "honggfuzz.h"
#include "libhfuzz/colortrace.h"

#define HF_COLOR_CANDIDATE_MAX 1024U

/* Status returned by the target execution callback. */
typedef enum {
    COLOR_EXEC_OK      = 0, /* Target completed normally */
    COLOR_EXEC_CRASH   = 1, /* Target exited abnormally / signalled */
    COLOR_EXEC_TIMEOUT = 2  /* Probe timed out */
} color_exec_status_t;

/*
 * Execution seam: in the offline regression this invokes the real test
 * target function (which drives the real comparison hooks); in production
 * this adapter runs the fuzzed target (one-shot subprocess or persistent
 * round) and reports normal/abnormal/timeout. The scheduler itself never
 * fabricates records.
 */
typedef int (*color_exec_fn)(void* ctx, const uint8_t* data, size_t len);

typedef enum {
    COLOR_OK = 0,
    COLOR_ERR_BADARG,
    COLOR_ERR_VERSION,
    COLOR_ERR_NOMEM,
    COLOR_ERR_ROUND_OVERFLOW,
    COLOR_ERR_ROUND_UNBOUND,
    COLOR_ERR_ROUND_SLOT,
    COLOR_ERR_EXEC_ABNORMAL,
    COLOR_ERR_EXEC_TIMEOUT
} color_result_t;

typedef struct {
    /* Per-session execution cap; 0 selects HF_COLOR_SESSION_MAX_EXECS.
     * Values above the hard cap are clamped. */
    uint32_t max_executions;
} color_config_t;

void color_config_default(color_config_t* cfg);

typedef struct {
    uint64_t executions;       /* Target executions actually performed (original incl.) */
    uint64_t budget;           /* Effective cap for this session */
    uint64_t coloring_attempts;/* Coloring interval attempts (excluding original) */
    uint64_t intervals_accepted;
    uint64_t intervals_rejected;
    uint64_t colored_bytes;     /* Bytes of the last accepted version differing from orig */
    uint64_t descriptors;      /* Attribution descriptors before deduplication */
    uint64_t unique_candidates;/* Distinct final inputs after byte dedup */
    uint32_t candidates_kept;  /* Candidates stored in the queue (<= 1024) */
    bool     budget_exhausted; /* Stopped because the execution budget was reached */
    bool     truncated;        /* More than HF_COLOR_CANDIDATE_MAX unique candidates */
    color_result_t fatal;      /* COLOR_OK when the session produced a (possibly empty) queue */
    const char* fatal_reason;  /* Stable human-readable reason for `fatal` */
} color_stats_t;

typedef struct color_session color_session_t;
typedef struct color_queue   color_queue_t;

/*
 * Create a session against `arena` (NULL = the target-library default
 * arena shared with the hooks). Returns NULL and sets *err (when non-NULL)
 * when the target/parent structure versions are incompatible or args bad.
 * The old mutation path remains fully usable when this fails.
 */
color_session_t* color_session_create(
    const color_config_t* cfg, hf_color_arena_t* arena, color_result_t* err);

/*
 * Run the full probe + bisection + attribution pipeline for one seed.
 * On a fatal round/execution problem the session is cancelled and any
 * queue is discarded; the returned color_result_t describes the reason.
 * A signature mismatch on a coloring attempt is NOT fatal: that interval
 * is rejected and bisected.
 */
color_result_t color_session_run(color_session_t* s, const uint8_t* original, size_t len,
    color_exec_fn exec, void* exec_ctx);

const color_stats_t* color_session_stats(const color_session_t* s);

/* Transfer ownership of the candidate queue to the caller. The session
 * still owns its stats; destroying the session afterwards is safe.
 * Returns NULL when the session was cancelled/failed or produced none. */
color_queue_t* color_session_take_queue(color_session_t* s);

/* Cancel a running/finished session and release all state (no candidates). */
void color_session_cancel(color_session_t* s);

void color_session_destroy(color_session_t* s);

/* Queue accessors. */
uint32_t color_queue_count(const color_queue_t* q);
bool     color_queue_truncated(const color_queue_t* q);
const color_stats_t* color_queue_stats(const color_queue_t* q);
const uint8_t* color_queue_snapshot(const color_queue_t* q, size_t* len);

/* Materialize candidate idx as a fresh single-span replacement built from
 * the queue's original snapshot into `out` (capacity `cap`). Returns the
 * materialized length (== snapshot length) or 0 on error. Every call
 * starts from the untouched snapshot, never from a previous candidate. */
size_t color_queue_materialize(
    const color_queue_t* q, uint32_t idx, uint8_t* out, size_t cap);

/* Attribution ordering metadata for candidate idx (sort-key inspection). */
typedef struct {
    uint32_t slot;
    uint32_t position; /* Sequence position inside the slot */
    uint8_t  side;     /* 0 = left operand, 1 = right operand */
    uint8_t  endian;   /* 0 = little-endian match, 1 = big-endian */
    uint8_t  width;    /* 1, 2, 4 or 8 */
    size_t   offset;   /* Matched span offset in the original snapshot */
} color_cand_info_t;
bool color_queue_info(const color_queue_t* q, uint32_t idx, color_cand_info_t* info);

void color_queue_destroy(color_queue_t* q);

/* Attach a queue to a run so mangle_mangleContent() claims from it.
 * Pass NULL to detach (seed switch / session cancel). The run does not
 * own the queue; the caller keeps it alive until detached/destroyed. */
void color_run_attach_queue(run_t* run, color_queue_t* q);

/*
 * Production mangle entry hook. Called at the top of
 * mangle_mangleContent(): when run->global->color.enable is set and the
 * run has an attached non-exhausted queue, materialize the next candidate
 * into run->dynfile and return true (no stacked random mutation this
 * round). Returns false otherwise so the existing mangle logic runs.
 */
bool color_mangleClaim(run_t* run);

/* Deterministic per-byte coloring mask used by the bisection probes. */
uint8_t color_mask_byte(size_t absolute_offset);

/*
 * Offline extraction routine over two versioned trace arenas (the original
 * round and the last accepted colored round) plus the corresponding original
 * and last-accepted colored input bytes. Used by the session and by the
 * offline regression routines; it never calls the target. On success
 * *outq holds the sorted/deduped/capped queue (possibly with count 0).
 */
color_result_t color_extract_candidates(const uint8_t* original, size_t len,
    const hf_color_arena_t* original_arena, const hf_color_arena_t* colored_arena,
    const uint8_t* colored, size_t colored_len, color_queue_t** outq);

#endif /* _HF_COLORCMP_H_ */
