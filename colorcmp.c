/*
 *
 * honggfuzz - Parent-side differential coloring scheduler and candidate queue
 * --------------------------------------------------------------------------
 *
 * See colorcmp.h for the full protocol. This file is pure parent-side logic
 * over the versioned trace arenas produced by the real comparison hooks; it
 * does not parse hand-fed records and does not depend on the subprocess
 * layer: target execution is supplied through color_exec_fn so the same
 * scheduler drives the in-process regression targets and the production
 * subprocess/persistent adapters.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 */

#include "colorcmp.h"

#include <stdlib.h>
#include <string.h>

#include "libhfcommon/common.h"

/* ------------------------------------------------------------------ */
/* Coloring mask                                                       */
/* ------------------------------------------------------------------ */

uint8_t color_mask_byte(size_t absolute_offset) {
    return (uint8_t)(1U + ((absolute_offset * 131U + 0xa4U) % 255U));
}

void color_config_default(color_config_t* cfg) {
    if (cfg == NULL) {
        return;
    }
    cfg->max_executions = HF_COLOR_SESSION_MAX_EXECS;
}

/* ------------------------------------------------------------------ */
/* Candidate descriptors and queue                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t slot;
    uint32_t pos;
    uint8_t  side;     /* 0 left, 1 right */
    uint8_t  endian;   /* 0 LE, 1 BE */
    uint8_t  width;
    uint8_t  _pad;
    size_t   offset;
    uint8_t  replacement[8]; /* Replacement value encoded in `endian` order */
} color_cand_desc_t;

struct color_queue {
    uint8_t*            snapshot;
    size_t              snapshot_len;
    color_cand_desc_t*  desc;
    uint32_t            count;       /* Kept candidates (<= HF_COLOR_CANDIDATE_MAX) */
    uint32_t            cursor;      /* mangle claim cursor */
    uint32_t            unique_total;
    bool                truncated;
    color_stats_t       stats;
};

uint32_t color_queue_count(const color_queue_t* q) {
    return (q != NULL) ? q->count : 0;
}

bool color_queue_truncated(const color_queue_t* q) {
    return (q != NULL) && q->truncated;
}

const color_stats_t* color_queue_stats(const color_queue_t* q) {
    return (q != NULL) ? &q->stats : NULL;
}

const uint8_t* color_queue_snapshot(const color_queue_t* q, size_t* len) {
    if (q == NULL) {
        if (len) {
            *len = 0;
        }
        return NULL;
    }
    if (len) {
        *len = q->snapshot_len;
    }
    return q->snapshot;
}

bool color_queue_info(const color_queue_t* q, uint32_t idx, color_cand_info_t* info) {
    if (q == NULL || info == NULL || idx >= q->count) {
        return false;
    }
    const color_cand_desc_t* d = &q->desc[idx];
    info->slot     = d->slot;
    info->position = d->pos;
    info->side     = d->side;
    info->endian   = d->endian;
    info->width    = d->width;
    info->offset   = d->offset;
    return true;
}

size_t color_queue_materialize(
    const color_queue_t* q, uint32_t idx, uint8_t* out, size_t cap) {
    if (q == NULL || out == NULL || idx >= q->count) {
        return 0;
    }
    if (cap < q->snapshot_len) {
        return 0;
    }
    /* Always start from the untouched original snapshot: candidates are
     * independent single-span replacements, never deltas on a prior claim. */
    memcpy(out, q->snapshot, q->snapshot_len);
    const color_cand_desc_t* d = &q->desc[idx];
    memcpy(out + d->offset, d->replacement, d->width);
    return q->snapshot_len;
}

void color_queue_destroy(color_queue_t* q) {
    if (q == NULL) {
        return;
    }
    free(q->desc);
    free(q->snapshot);
    free(q);
}

void color_run_attach_queue(run_t* run, color_queue_t* q) {
    if (run != NULL) {
        run->colorQueue = q;
    }
}

bool color_mangleClaim(run_t* run) {
    if (run == NULL || run->global == NULL || run->dynfile == NULL) {
        return false;
    }
    /* Explicit opt-in switch only; the legacy path is unchanged otherwise. */
    if (!run->global->color.enable) {
        return false;
    }
    color_queue_t* q = run->colorQueue;
    if (q == NULL || q->cursor >= q->count) {
        return false; /* Queue exhausted (or absent): resume existing logic */
    }

    uint32_t idx = q->cursor;
    size_t   cap = run->global->mutate.maxInputSz;
    if (cap < q->snapshot_len) {
        /* Tests and lightweight embeddings may provide a smaller explicit
         * capacity; the dynfile buffer itself must still hold the snapshot. */
        cap = q->snapshot_len;
    }
    size_t n = color_queue_materialize(q, idx, run->dynfile->data, cap);
    if (n == 0) {
        return false;
    }
    q->cursor++;
    run->dynfile->size   = n;
    run->mutationTiers   = 0; /* This round is a pure color candidate: no stacked mutation */
    return true;
}

/* ------------------------------------------------------------------ */
/* Encoding / sorting / deduplication                                  */
/* ------------------------------------------------------------------ */

static void color_encode_uint(uint64_t value, uint8_t width, int endian, uint8_t out[8]) {
    for (uint8_t i = 0; i < width; i++) {
        unsigned shift = (endian == 0 /* LE */) ? (unsigned)8 * i : (unsigned)8 * (width - 1 - i);
        out[i] = (uint8_t)((value >> shift) & 0xffU);
    }
}

static int color_desc_cmp(const void* pa, const void* pb) {
    const color_cand_desc_t* a = (const color_cand_desc_t*)pa;
    const color_cand_desc_t* b = (const color_cand_desc_t*)pb;
    if (a->slot != b->slot) {
        return a->slot < b->slot ? -1 : 1;
    }
    if (a->pos != b->pos) {
        return a->pos < b->pos ? -1 : 1;
    }
    if (a->side != b->side) {
        return a->side < b->side ? -1 : 1; /* left (0) before right (1) */
    }
    if (a->endian != b->endian) {
        return a->endian < b->endian ? -1 : 1; /* LE (0) before BE (1) */
    }
    if (a->offset != b->offset) {
        return a->offset < b->offset ? -1 : 1;
    }
    return 0;
}

static uint64_t color_fnv1a64(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static bool color_signature_equal(
    const hf_color_arena_t* a, const hf_color_arena_t* b) {
    for (uint32_t slot = 0; slot < HF_COLOR_SLOTS_MAX; slot++) {
        const hf_color_slot_t* sa = &a->slots[slot];
        const hf_color_slot_t* sb = &b->slots[slot];
        if (sa->count != sb->count) {
            return false;
        }
        for (uint32_t i = 0; i < sa->count; i++) {
            const hf_color_rec_t* ra = &sa->recs[i];
            const hf_color_rec_t* rb = &sb->recs[i];
            if (ra->pc != rb->pc || ra->width != rb->width || ra->seq != rb->seq) {
                return false;
            }
            /* Left/right equality relation must be preserved item by item. */
            if ((ra->a == ra->b) != (rb->a == rb->b)) {
                return false;
            }
        }
    }
    return true;
}

/*
 * Build the sorted/deduped/capped queue from a matched original/colored
 * trace pair and the corresponding original and last-accepted colored
 * input bytes.
 */
color_result_t color_extract_candidates(const uint8_t* original, size_t len,
    const hf_color_arena_t* original_arena, const hf_color_arena_t* colored_arena,
    const uint8_t* colored, size_t colored_len, color_queue_t** outq) {
    if (original == NULL || colored == NULL || len == 0 || colored_len != len ||
        original_arena == NULL || colored_arena == NULL || outq == NULL) {
        return COLOR_ERR_BADARG;
    }
    if (!hf_color_arena_compatible(original_arena) ||
        !hf_color_arena_compatible(colored_arena)) {
        return COLOR_ERR_VERSION;
    }

    color_cand_desc_t* descs = NULL;
    size_t             ndesc = 0, capdesc = 0;

    for (uint32_t slot = 0; slot < HF_COLOR_SLOTS_MAX; slot++) {
        const hf_color_slot_t* so = &original_arena->slots[slot];
        const hf_color_slot_t* sc = &colored_arena->slots[slot];
        if (so->count != sc->count) {
            continue; /* Sequences do not correspond: no candidates for this slot */
        }
        for (uint32_t pos = 0; pos < so->count; pos++) {
            const hf_color_rec_t* ro = &so->recs[pos];
            const hf_color_rec_t* rc = &sc->recs[pos];
            if (ro->pc != rc->pc || ro->width != rc->width || ro->seq != rc->seq) {
                continue; /* Item correspondence broken */
            }
            uint8_t w = (uint8_t)ro->width;
            if (w != 1U && w != 2U && w != 4U && w != 8U) {
                continue;
            }

            for (uint8_t side = 0; side < 2U; side++) {
                uint64_t source_orig = (side == 0) ? ro->a : ro->b;
                uint64_t source_col  = (side == 0) ? rc->a : rc->b;
                uint64_t other_orig  = (side == 0) ? ro->b : ro->a;
                uint64_t other_col   = (side == 0) ? rc->b : rc->a;

                /* The attributed operand must actually change... */
                if (source_orig == source_col) {
                    continue;
                }
                /* ...and the counterpart must stay unchanged across rounds. */
                if (other_orig != other_col) {
                    continue;
                }

                for (uint8_t endian = 0; endian < 2U; endian++) {
                    uint8_t pat[8], cpat[8], repl[8];
                    color_encode_uint(source_orig, w, endian, pat);
                    color_encode_uint(source_col, w, endian, cpat);
                    color_encode_uint(other_orig, w, endian, repl);

                    for (size_t off = 0; off + w <= len; off++) {
                        /* All complete matches of the original operand encoding. */
                        if (memcmp(original + off, pat, w) != 0) {
                            continue;
                        }
                        /* The same span in the last accepted colored input must
                         * equal the colored operand encoding exactly. This is
                         * what disambiguates two fields holding equal values. */
                        if (memcmp(colored + off, cpat, w) != 0) {
                            continue;
                        }
                        /* Replacement must actually alter the bytes. */
                        if (memcmp(original + off, repl, w) == 0) {
                            continue;
                        }

                        if (ndesc == capdesc) {
                            size_t nc = capdesc ? capdesc * 2 : 64;
                            color_cand_desc_t* nd =
                                realloc(descs, nc * sizeof(*nd));
                            if (nd == NULL) {
                                free(descs);
                                return COLOR_ERR_NOMEM;
                            }
                            descs   = nd;
                            capdesc = nc;
                        }
                        color_cand_desc_t* d = &descs[ndesc++];
                        memset(d, 0, sizeof(*d));
                        d->slot    = slot;
                        d->pos     = pos;
                        d->side    = side;
                        d->endian  = endian;
                        d->width   = w;
                        d->offset  = off;
                        memcpy(d->replacement, repl, w);
                    }
                }
            }
        }
    }

    qsort(descs, ndesc, sizeof(*descs), color_desc_cmp);

    /* Deduplicate by final input bytes while preserving attribution order.
     * A small FNV hash table accelerates lookup; every hash hit is verified
     * with an exact byte comparison of the materialized candidates. */
    color_cand_desc_t* unique = NULL;
    size_t             nunique = 0, ucapp = 0;
    uint8_t*           tmp_a = malloc(len);
    uint8_t*           tmp_b = malloc(len);
    if (tmp_a == NULL || tmp_b == NULL) {
        free(tmp_a);
        free(tmp_b);
        free(descs);
        return COLOR_ERR_NOMEM;
    }

    size_t hcap = 1;
    while (hcap < (ndesc * 2U + 1U)) {
        hcap <<= 1;
    }
    typedef struct {
        uint64_t hash;
        size_t   idx;
        int      used;
    } dedup_entry_t;
    dedup_entry_t* ht = calloc(hcap, sizeof(*ht));
    if (ht == NULL) {
        free(tmp_a);
        free(tmp_b);
        free(descs);
        free(unique);
        return COLOR_ERR_NOMEM;
    }

    for (size_t i = 0; i < ndesc; i++) {
        const color_cand_desc_t* d = &descs[i];
        memcpy(tmp_a, original, len);
        memcpy(tmp_a + d->offset, d->replacement, d->width);
        uint64_t h = color_fnv1a64(tmp_a, len);

        size_t   mask = hcap - 1;
        size_t   p    = h & mask;
        bool     duplicate = false;
        for (;;) {
            dedup_entry_t* e = &ht[p];
            if (!e->used) {
                if (nunique == ucapp) {
                    size_t nc = ucapp ? ucapp * 2 : 64;
                    color_cand_desc_t* nu = realloc(unique, nc * sizeof(*nu));
                    if (nu == NULL) {
                        free(ht);
                        free(tmp_a);
                        free(tmp_b);
                        free(descs);
                        free(unique);
                        return COLOR_ERR_NOMEM;
                    }
                    unique = nu;
                    ucapp  = nc;
                }
                unique[nunique] = *d;
                e->used  = 1;
                e->hash  = h;
                e->idx   = nunique;
                nunique++;
                break;
            }
            if (e->hash == h) {
                const color_cand_desc_t* kd = &unique[e->idx];
                memcpy(tmp_b, original, len);
                memcpy(tmp_b + kd->offset, kd->replacement, kd->width);
                if (memcmp(tmp_a, tmp_b, len) == 0) {
                    duplicate = true;
                    break;
                }
            }
            p = (p + 1) & mask;
        }
        if (duplicate) {
            continue;
        }
    }

    free(ht);
    free(tmp_a);
    free(tmp_b);
    free(descs);

    color_queue_t* q = calloc(1, sizeof(*q));
    if (q == NULL) {
        free(unique);
        return COLOR_ERR_NOMEM;
    }
    q->snapshot = malloc(len);
    if (q->snapshot == NULL) {
        free(unique);
        free(q);
        return COLOR_ERR_NOMEM;
    }
    memcpy(q->snapshot, original, len);
    q->snapshot_len  = len;
    q->unique_total  = (uint32_t)HF_MIN(nunique, UINT32_MAX);
    q->truncated     = nunique > HF_COLOR_CANDIDATE_MAX;
    q->count         = (uint32_t)HF_MIN(nunique, HF_COLOR_CANDIDATE_MAX);
    if (q->count > 0) {
        q->desc = calloc(q->count, sizeof(*q->desc));
        if (q->desc == NULL) {
            free(unique);
            color_queue_destroy(q);
            return COLOR_ERR_NOMEM;
        }
        memcpy(q->desc, unique, q->count * sizeof(*q->desc));
    }
    q->stats.descriptors       = (uint64_t)ndesc;
    q->stats.unique_candidates = (uint64_t)nunique;
    q->stats.candidates_kept   = q->count;
    q->stats.truncated         = q->truncated;

    free(unique);
    *outq = q;
    return COLOR_OK;
}

/* ------------------------------------------------------------------ */
/* Session scheduler                                                   */
/* ------------------------------------------------------------------ */

struct color_session {
    color_config_t     cfg;
    hf_color_arena_t*  arena;
    uint8_t*           original;
    size_t             original_len;
    uint8_t*           work;   /* Last accepted colored version */
    uint8_t*           probe;  /* Scratch probe buffer */
    hf_color_arena_t*  base;   /* Original round trace snapshot */
    hf_color_arena_t*  best;   /* Last accepted colored round trace snapshot */
    color_exec_fn      exec;
    void*              exec_ctx;
    color_stats_t      stats;
    color_queue_t*     queue;
    bool               finished;
};

static void color_session_fail(color_session_t* s, color_result_t err, const char* reason) {
    s->stats.fatal        = err;
    s->stats.fatal_reason = reason;
    if (s->queue != NULL) {
        color_queue_destroy(s->queue);
        s->queue = NULL;
    }
}

color_session_t* color_session_create(
    const color_config_t* cfg, hf_color_arena_t* arena, color_result_t* err) {
    color_config_t def;
    if (cfg == NULL) {
        color_config_default(&def);
        cfg = &def;
    }
    hf_color_arena_t* ar = (arena != NULL) ? arena : hf_color_arena_get();
    if (!hf_color_arena_compatible(ar)) {
        if (err != NULL) {
            *err = COLOR_ERR_VERSION;
        }
        return NULL;
    }

    color_session_t* s = calloc(1, sizeof(*s));
    if (s == NULL) {
        if (err != NULL) {
            *err = COLOR_ERR_NOMEM;
        }
        return NULL;
    }
    s->cfg = *cfg;
    if (s->cfg.max_executions == 0) {
        s->cfg.max_executions = HF_COLOR_SESSION_MAX_EXECS;
    }
    if (s->cfg.max_executions > HF_COLOR_SESSION_MAX_EXECS) {
        s->cfg.max_executions = HF_COLOR_SESSION_MAX_EXECS;
    }
    s->arena           = ar;
    s->stats.budget    = s->cfg.max_executions;
    s->stats.fatal     = COLOR_OK;
    s->stats.fatal_reason = "ok";
    if (err != NULL) {
        *err = COLOR_OK;
    }
    return s;
}

static bool color_run_round(color_session_t* s, const uint8_t* data, size_t len) {
    hf_color_roundBegin();
    int      rc   = s->exec(s->exec_ctx, data, len);
    uint32_t mask = hf_color_roundEnd();
    s->stats.executions++;

    if (rc == COLOR_EXEC_CRASH) {
        color_session_fail(s, COLOR_ERR_EXEC_ABNORMAL, "target exited abnormally");
        return false;
    }
    if (rc == COLOR_EXEC_TIMEOUT) {
        color_session_fail(s, COLOR_ERR_EXEC_TIMEOUT, "probe timed out");
        return false;
    }
    if (rc != COLOR_EXEC_OK) {
        color_session_fail(s, COLOR_ERR_EXEC_ABNORMAL, "target execution failed");
        return false;
    }
    if (mask & HF_COLOR_ROUND_OVERFLOW) {
        color_session_fail(s, COLOR_ERR_ROUND_OVERFLOW,
            "comparison trace exceeded the per-slot record bound");
        return false;
    }
    if (mask & HF_COLOR_ROUND_UNBOUND) {
        color_session_fail(s, COLOR_ERR_ROUND_UNBOUND,
            "an unbound worker thread appeared during the probe");
        return false;
    }
    if (mask & HF_COLOR_ROUND_SLOT) {
        color_session_fail(s, COLOR_ERR_ROUND_SLOT,
            "thread slot limit exceeded or a slot was shared by threads");
        return false;
    }
    return true;
}

static bool color_try_interval(color_session_t* s, size_t l, size_t r) {
    if (s->stats.executions >= s->stats.budget) {
        s->stats.budget_exhausted = true;
        return false;
    }

    memcpy(s->probe, s->work, s->original_len);
    for (size_t off = l; off < r; off++) {
        s->probe[off] = s->original[off] ^ color_mask_byte(off);
    }
    s->stats.coloring_attempts++;

    if (!color_run_round(s, s->probe, s->original_len)) {
        return false;
    }

    if (color_signature_equal(s->arena, s->base)) {
        /* Accept the interval: retain the coloring in the working version
         * and snapshot the trace that corresponds to it. */
        for (size_t off = l; off < r; off++) {
            s->work[off] = s->original[off] ^ color_mask_byte(off);
        }
        memcpy(s->best, s->arena, sizeof(*s->best));
        s->stats.intervals_accepted++;
        return true;
    }

    /* Signature mismatch: revert (probe was a separate buffer, work is
     * untouched) and let the caller bisect. */
    s->stats.intervals_rejected++;
    return false;
}

static void color_recurse(color_session_t* s, size_t l, size_t r) {
    if (s->stats.fatal != COLOR_OK) {
        return;
    }
    if (s->stats.executions >= s->stats.budget) {
        s->stats.budget_exhausted = true;
        return;
    }

    if (r - l == 1) {
        /* Single byte: try it once; on failure there is nothing to split. */
        (void)color_try_interval(s, l, r);
        return;
    }

    if (color_try_interval(s, l, r)) {
        return; /* Whole interval accepted as-is */
    }

    size_t mid = l + (r - l) / 2; /* Left-half-first recursion */
    color_recurse(s, l, mid);
    color_recurse(s, mid, r);
}

color_result_t color_session_run(color_session_t* s, const uint8_t* original, size_t len,
    color_exec_fn exec, void* exec_ctx) {
    if (s == NULL || original == NULL || len == 0 || exec == NULL) {
        return COLOR_ERR_BADARG;
    }
    if (s->finished) {
        return COLOR_ERR_BADARG;
    }
    s->finished = true;
    s->exec     = exec;
    s->exec_ctx = exec_ctx;

    s->original = malloc(len);
    s->work     = malloc(len);
    s->probe    = malloc(len);
    s->base     = calloc(1, sizeof(*s->base));
    s->best     = calloc(1, sizeof(*s->best));
    if (s->original == NULL || s->work == NULL || s->probe == NULL ||
        s->base == NULL || s->best == NULL) {
        color_session_fail(s, COLOR_ERR_NOMEM, "out of memory");
        return COLOR_ERR_NOMEM;
    }
    s->original_len = len;
    memcpy(s->original, original, len);
    memcpy(s->work, original, len);

    /* Execution #1: the untouched original input. */
    if (!color_run_round(s, s->original, len)) {
        return s->stats.fatal;
    }
    memcpy(s->base, s->arena, sizeof(*s->base));
    /* The last accepted version starts as the original itself. */
    memcpy(s->best, s->arena, sizeof(*s->best));

    color_recurse(s, 0, len);
    if (s->stats.fatal != COLOR_OK) {
        return s->stats.fatal;
    }

    for (size_t i = 0; i < len; i++) {
        if (s->work[i] != s->original[i]) {
            s->stats.colored_bytes++;
        }
    }

    color_result_t r = color_extract_candidates(
        s->original, len, s->base, s->best, s->work, len, &s->queue);
    if (r != COLOR_OK) {
        color_session_fail(s, r, "candidate extraction failed");
        return r;
    }

    /* Carry the session budget statistics into the queue for reporting. */
    color_stats_t qs = s->stats;
    qs.descriptors       = s->queue->stats.descriptors;
    qs.unique_candidates = s->queue->stats.unique_candidates;
    qs.candidates_kept   = s->queue->stats.candidates_kept;
    qs.truncated         = s->queue->stats.truncated;
    s->queue->stats       = qs;
    s->stats.candidates_kept = qs.candidates_kept;
    s->stats.truncated       = qs.truncated;
    return COLOR_OK;
}

const color_stats_t* color_session_stats(const color_session_t* s) {
    return (s != NULL) ? &s->stats : NULL;
}

color_queue_t* color_session_take_queue(color_session_t* s) {
    if (s == NULL) {
        return NULL;
    }
    color_queue_t* q = s->queue;
    s->queue = NULL;
    return q;
}

void color_session_cancel(color_session_t* s) {
    if (s == NULL) {
        return;
    }
    if (s->queue != NULL) {
        color_queue_destroy(s->queue);
        s->queue = NULL;
    }
    s->stats.fatal        = COLOR_ERR_BADARG;
    s->stats.fatal_reason = "session cancelled";
}

void color_session_destroy(color_session_t* s) {
    if (s == NULL) {
        return;
    }
    if (s->queue != NULL) {
        color_queue_destroy(s->queue);
        s->queue = NULL;
    }
    free(s->original);
    free(s->work);
    free(s->probe);
    free(s->base);
    free(s->best);
    free(s);
}
