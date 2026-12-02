/*  SPDX-License-Identifier: MIT */
/*
 * tests/copy_constraint_audit.c
 *
 * Constraint / cleanup / callback audit for the fixed-length copy entry
 * points of the Safe C Library:
 *
 *     memcpy_s   / memmove_s   (8-bit units, byte counts)
 *     memcpy16_s / memmove16_s (16-bit units)
 *     memcpy32_s / memmove32_s (32-bit units)
 *
 * The regression is built against the real production static library produced
 * by task_support/run.sh (no re-implementation of the entry points).  Every
 * example is made from a real physical array plus an aligned sub-view; a
 * non-empty declared view is always checked with integer offsets against the
 * size of its physical array before the entry point is called, so no
 * out-of-range declaration is ever dereferenced.
 *
 * Independent expectations are computed with integer offsets only.  The test
 * never compares two pointers of unknown provenance to decide overlap; the
 * overlap decision used as the oracle is a pure interval model over the known
 * offset tables (mirroring the check order in safeclib/memcpy_s.c and
 * safeclib/memmove_s.c).
 *
 * The recording constraint handler stores only the business sample number,
 * the notification count and the return category.  While the notification is
 * in flight it additionally takes a small snapshot of the declared target,
 * which proves the production dmax-wide clearing has already completed before
 * the handler is invoked.  Independent non-zero sentinels outside the
 * declared target are checked after every call, including cases where source
 * and destination are sub-views of the same physical array.
 *
 * Registered with the shared driver in task_support/driver.c through
 * task_cases / task_case_count.  Required groups:
 *   copy_rejections, move_ranges, callback_order.
 */

#include "task_support/check.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#include "safe_mem_lib.h"   /* all six copy/move entries and handler API */

/* ------------------------------------------------------------------ */
/* Small constants                                                     */
/* ------------------------------------------------------------------ */

#define AUDIT_POOL_UNITS   16u   /* element units per physical pool    */
#define AUDIT_SNAP_CAP     64u   /* max bytes snapshotted in a handler */
#define AUDIT_REC_CAP      8u    /* records retained per probe         */
#define AUDIT_POOL_BYTES_MAX (AUDIT_POOL_UNITS * 4u)

/* Stable business sample numbers used by the dedicated callback cases. */
enum {
    SAMPLE_COMBINED_A      = 1101,
    SAMPLE_COMBINED_B      = 1102,
    SAMPLE_CB_PAIR_FIRST   = 9001,
    SAMPLE_CB_PAIR_SECOND  = 9002,
    SAMPLE_CB_ISOLATION    = 9003
};

/*
 * In this userspace production build safeclib_private.h defines
 * RCNEGATE(x) as (x), so the errno_t returned by the entries is the
 * positive category (ESNULLP=400, ESZEROL=401, ESLEMAX=403,
 * ESOVRLP=404, EOK=0).  The handler receives the same positive category
 * as its error argument at every invoke site.
 */

/* ------------------------------------------------------------------ */
/* Recording callback probes                                           */
/* ------------------------------------------------------------------ */

/* The business-facing callback record: exactly the three requested facts. */
struct cb_record {
    int sample_id;     /* business sample number */
    unsigned times;    /* notification ordinal for this observation */
    int category;     /* errno category delivered to the handler */
};

/*
 * Per-registration probe.  The log holds only cb_record entries; the snapshot
 * is separate observation machinery used to verify cleanup ordering.
 */
struct cb_probe {
    int sample_id;
    unsigned calls;
    struct cb_record rec[AUDIT_REC_CAP];
    unsigned rec_n;
    const unsigned char *target;   /* declared target view start */
    size_t decl_bytes;             /* dmax expressed in bytes */
    unsigned char snap[AUDIT_SNAP_CAP];
    size_t snap_len;
    int snap_taken;
};

static void cb_probe_reset(struct cb_probe *p, int sample_id,
                           unsigned unit_bytes,
                           const unsigned char *target, size_t decl_units)
{
    memset(p, 0, sizeof(*p));
    p->sample_id = sample_id;
    p->target = target;
    p->decl_bytes = decl_units * (size_t)unit_bytes;
}

/* Runs inside the library notification, after the production clear. */
static void cb_probe_capture(struct cb_probe *p, errno_t error)
{
    ++p->calls;
    if (p->rec_n < AUDIT_REC_CAP) {
        p->rec[p->rec_n].sample_id = p->sample_id;
        p->rec[p->rec_n].times = p->calls;
        p->rec[p->rec_n].category = (int)error;
        ++p->rec_n;
    }

    /* Small in-handler snapshot of the whole declared target (our examples
       keep it <= 40 bytes).  The clear happens before the handler call. */
    p->snap_taken = 1;
    p->snap_len = (p->decl_bytes <= sizeof(p->snap))
                      ? p->decl_bytes : sizeof(p->snap);
    if (p->target != NULL && p->snap_len != 0u) {
        memcpy(p->snap, p->target, p->snap_len);
    }
}

static struct cb_probe g_matrix_probe;
static struct cb_probe g_comb_probe;
static struct cb_probe g_pair_probe_one;
static struct cb_probe g_pair_probe_two;
static struct cb_probe g_iso_probe;

static void matrix_handler(const char *msg, void *ptr, errno_t error)
{
    (void)msg; (void)ptr;
    cb_probe_capture(&g_matrix_probe, error);
}

static void comb_handler(const char *msg, void *ptr, errno_t error)
{
    (void)msg; (void)ptr;
    cb_probe_capture(&g_comb_probe, error);
}

static void pair_handler_one(const char *msg, void *ptr, errno_t error)
{
    (void)msg; (void)ptr;
    cb_probe_capture(&g_pair_probe_one, error);
}

static void pair_handler_two(const char *msg, void *ptr, errno_t error)
{
    (void)msg; (void)ptr;
    cb_probe_capture(&g_pair_probe_two, error);
}

static void iso_handler(const char *msg, void *ptr, errno_t error)
{
    (void)msg; (void)ptr;
    cb_probe_capture(&g_iso_probe, error);
}

/* ------------------------------------------------------------------ */
/* Byte helpers                                                        */
/* ------------------------------------------------------------------ */

static int bytes_all_zero(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        if (p[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static int bytes_equal(const unsigned char *a, const unsigned char *b, size_t n)
{
    return memcmp(a, b, n) == 0;
}

/*
 * Fill a physical pool with independent, always-non-zero sentinel bytes.
 * The pattern is deterministic per row seed so a modified byte is detectable
 * against a pre-call copy.
 */
static void fill_sentinel(unsigned char *p, size_t n, unsigned seed)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        p[i] = (unsigned char)(0x40u + ((i * 37u + seed * 13u) & 0x3Fu));
    }
}

/* Uniform non-zero sentinel for cases that assert literal outside bytes. */
static void fill_constant(unsigned char *p, size_t n, unsigned char value)
{
    memset(p, value, n);
}

/* ------------------------------------------------------------------ */
/* Width descriptors and type-safe wrappers around the real entries    */
/* ------------------------------------------------------------------ */

typedef errno_t (*audit_copy_fn)(void *dest, rsize_t dmax,
                                 const void *src, rsize_t smax);

static errno_t wrap_memcpy8(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memcpy_s(d, dm, s, sm);
}

static errno_t wrap_memmove8(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memmove_s(d, dm, s, sm);
}

static errno_t wrap_memcpy16(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memcpy16_s((uint16_t *)d, dm, (const uint16_t *)s, sm);
}

static errno_t wrap_memmove16(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memmove16_s((uint16_t *)d, dm, (const uint16_t *)s, sm);
}

static errno_t wrap_memcpy32(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memcpy32_s((uint32_t *)d, dm, (const uint32_t *)s, sm);
}

static errno_t wrap_memmove32(void *d, rsize_t dm, const void *s, rsize_t sm)
{
    return memmove32_s((uint32_t *)d, dm, (const uint32_t *)s, sm);
}

struct width {
    const char *tag;         /* "byte" / "u16" / "u32" */
    unsigned unit_bytes;     /* element size in bytes */
    rsize_t max_units;       /* RSIZE_MAX_MEM{,16,32} (documentation) */
    audit_copy_fn copy_fn;   /* memcpy-family real entry */
    audit_copy_fn move_fn;   /* memmove-family real entry */
    const char *copy_name;
    const char *move_name;
    void *dst_pool;          /* real aligned physical array */
    void *src_pool;          /* real aligned physical array */
    unsigned sample_base;    /* business sample id base for matrix rows */
};

/* Real arrays: uint16_t / uint32_t declarations give aligned sub-views. */
static unsigned char g_m8_dst[AUDIT_POOL_UNITS];
static unsigned char g_m8_src[AUDIT_POOL_UNITS];
static uint16_t      g_m16_dst[AUDIT_POOL_UNITS];
static uint16_t      g_m16_src[AUDIT_POOL_UNITS];
static uint32_t      g_m32_dst[AUDIT_POOL_UNITS];
static uint32_t      g_m32_src[AUDIT_POOL_UNITS];

static const struct width w_byte = {
    "byte", 1u, RSIZE_MAX_MEM,
    wrap_memcpy8, wrap_memmove8,
    "memcpy_s", "memmove_s",
    g_m8_dst, g_m8_src, 2100u
};

static const struct width w_u16 = {
    "u16", 2u, RSIZE_MAX_MEM16,
    wrap_memcpy16, wrap_memmove16,
    "memcpy16_s", "memmove16_s",
    g_m16_dst, g_m16_src, 2200u
};

static const struct width w_u32 = {
    "u32", 4u, RSIZE_MAX_MEM32,
    wrap_memcpy32, wrap_memmove32,
    "memcpy32_s", "memmove32_s",
    g_m32_dst, g_m32_src, 2300u
};

/* Dedicated arrays for the callback / combined cases. */
static unsigned char g_cb8[16];
static uint16_t      g_cb16[16];
static unsigned char g_iso8[16];
static unsigned char g_comb8[16];
static uint32_t      g_comb32_dst[8];
static uint32_t      g_comb32_src[8];

/* ------------------------------------------------------------------ */
/* Integer-offset scenario geometry and independent decision model     */
/* ------------------------------------------------------------------ */

struct scenario {
    const char *id;
    int doff;          /* dest sub-view offset in element units */
    int dmax;          /* declared dest capacity in element units */
    int soff;          /* src sub-view offset in element units */
    int smax;          /* requested copy length in element units */
    unsigned src_in_dst:1;  /* src aliases the destination physical array */
    unsigned src_null:1;    /* pass NULL as src */
};

/*
 * Geometry shared by the memcpy and memmove matrix runs.  Every declared
 * non-empty range is kept inside AUDIT_POOL_UNITS of its physical array.
 */
static const struct scenario k_scenarios[] = {
    { "dmax_zero_no_cleanup",          2,  0, 0, 4, 0, 0 },
    { "smax_zero_clean_dmax",          3,  6, 0, 0, 0, 0 },
    { "smax_gt_dmax_clean_dmax",        2,  5, 0, 6, 0, 0 },
    { "null_src_clean_dmax",            2,  6, 0, 4, 0, 1 },
    { "overlap_dest_inside_src",        4,  8, 0, 8, 1, 0 },
    { "overlap_src_inside_dest",       0,  8, 4, 8, 1, 0 },
    { "adjacent_dst_after_src",        4,  4, 0, 4, 1, 0 },
    { "adjacent_src_after_dst",        0,  4, 4, 4, 1, 0 },
    { "disjoint_tail_preserved",        2,  8, 1, 4, 0, 0 },
    { "partial_overlap_dcopy_full_decl", 2, 10, 0, 6, 1, 0 },
    { "partial_overlap_rcopy_full_decl", 0, 10, 2, 6, 1, 0 }
};

#define SCENARIO_COUNT (sizeof(k_scenarios) / sizeof(k_scenarios[0]))

/* Model verdict categories. */
enum model_verdict {
    MODEL_MALFORMED = -1,   /* declared view escapes its physical array */
    MODEL_OK = EOK,
    MODEL_CLEAN_DMAX = 1     /* violation path zeroes the whole dmax view */
};

/*
 * Independent oracle.  Coordinates are integer element offsets into the
 * known arrays; the overlap test is interval arithmetic with the same
 * strict-boundary convention as the production predicates:
 *   (doff > soff && doff < soff + smax) ||
 *   (soff > doff && soff < doff + dmax)
 * Returns the expected errno category; *clean_units is the number of
 * declared target units the production clear must cover (0 when no clear
 * happens); *overlap reports the integer-model overlap flag.
 */
static int model_decide(const struct scenario *sc, int is_copy_entry,
                        int *clean_units, int *overlap)
{
    *clean_units = 0;
    *overlap = 0;

    /* Step 1: is the target view usable against its physical array? */
    if (sc->doff < 0 || sc->dmax < 0 ||
        (size_t)sc->doff + (size_t)sc->dmax > AUDIT_POOL_UNITS) {
        return MODEL_MALFORMED;
    }
    if (!sc->src_null) {
        if (sc->soff < 0 || sc->smax < 0 ||
            (size_t)sc->soff + (size_t)sc->smax > AUDIT_POOL_UNITS) {
            return MODEL_MALFORMED;
        }
    }

    /* Step 2: walk the original entry check order. */
    if (sc->dmax == 0) {
        return ESZEROL;   /* returns before any clearing */
    }
    /* dmax > RSIZE_MAX_MEM* is not exercised with oversized declarations;
       all examples keep dmax inside the real arrays (and far below MAX). */

    if (sc->smax == 0) {
        *clean_units = sc->dmax;
        return ESZEROL;
    }
    if (sc->smax > sc->dmax) {
        *clean_units = sc->dmax;
        return ESLEMAX;
    }
    if (sc->src_null) {
        *clean_units = sc->dmax;
        return ESNULLP;
    }

    if (sc->src_in_dst) {
        if ((sc->doff > sc->soff && sc->doff < sc->soff + sc->smax) ||
            (sc->soff > sc->doff && sc->soff < sc->doff + sc->dmax)) {
            *overlap = 1;
        }
    }

    /* Step 3: memcpy-family rejects overlap and clears the full declared
       target; memmove-family performs the overlapping move. */
    if (is_copy_entry && *overlap) {
        *clean_units = sc->dmax;
        return ESOVRLP;
    }
    return EOK;
}

/* ------------------------------------------------------------------ */
/* Shared width matrix runner (one registered case per width/family)    */
/* ------------------------------------------------------------------ */

static int run_width_matrix(const struct width *w, int is_copy_family)
{
    unsigned char *dst_base = (unsigned char *)w->dst_pool;
    unsigned char *src_base = (unsigned char *)w->src_pool;
    const size_t pool_bytes = (size_t)AUDIT_POOL_UNITS * w->unit_bytes;

    unsigned char before_dst[AUDIT_POOL_BYTES_MAX];
    unsigned char before_src[AUDIT_POOL_BYTES_MAX];
    unsigned char src_orig[AUDIT_POOL_BYTES_MAX];

    constraint_handler_t prev_handler;
    unsigned r;

    TASK_CHECK(pool_bytes <= sizeof(before_dst));

    /* One recording registration for the whole width case; each row resets
       the probe context.  Every violation notification is observed through
       matrix_handler. */
    prev_handler = set_mem_constraint_handler_s(matrix_handler);

    for (r = 0; r < SCENARIO_COUNT; ++r) {
        const struct scenario *sc = &k_scenarios[r];
        const int sample_id = (int)(w->sample_base + r);
        int clean_units = 0, overlap = 0;
        int model_rc;
        unsigned char *dst_view;
        unsigned char *src_view = NULL;
        const void *src_arg;
        size_t dst_off_bytes, dst_decl_bytes, copy_bytes;
        errno_t rc;
        size_t i;

        /* Independent expectation from integer offsets, computed first. */
        model_rc = model_decide(sc, is_copy_family, &clean_units, &overlap);
        TASK_CHECK(model_rc != MODEL_MALFORMED);

        /* Explicit view-usability gate (integer offsets vs physical size). */
        TASK_CHECK((size_t)sc->doff + (size_t)sc->dmax <= AUDIT_POOL_UNITS);
        if (!sc->src_null) {
            TASK_CHECK((size_t)sc->soff + (size_t)sc->smax <= AUDIT_POOL_UNITS);
        }

        /* Materialize real arrays and independent non-zero sentinels. */
        fill_sentinel(dst_base, pool_bytes, (unsigned char)(r * 7u + 1u));
        if (!sc->src_in_dst) {
            fill_sentinel(src_base, pool_bytes, (unsigned char)(r * 7u + 9u));
        }
        memcpy(before_dst, dst_base, pool_bytes);
        if (!sc->src_in_dst) {
            memcpy(before_src, src_base, pool_bytes);
        }

        dst_off_bytes = (size_t)sc->doff * w->unit_bytes;
        dst_decl_bytes = (size_t)sc->dmax * w->unit_bytes;
        copy_bytes = (size_t)sc->smax * w->unit_bytes;
        dst_view = dst_base + dst_off_bytes;

        if (sc->src_null) {
            src_arg = NULL;
        } else {
            unsigned char *sb = sc->src_in_dst ? dst_base : src_base;
            src_view = sb + (size_t)sc->soff * w->unit_bytes;
            src_arg = src_view;
            /* Independent oracle: preserve the ORIGINAL source contents
               before any overlapping move can mutate them. */
            memcpy(src_orig, src_view, copy_bytes);
        }

        cb_probe_reset(&g_matrix_probe, sample_id, w->unit_bytes,
                       dst_view, (size_t)sc->dmax);

        rc = (is_copy_family ? w->copy_fn : w->move_fn)(
                 (void *)dst_view, (rsize_t)sc->dmax,
                 src_arg, (rsize_t)sc->smax);

        /* 1) Return category matches the integer-offset model. */
        TASK_CHECK(rc == (errno_t)model_rc);

        /* 2) Callback record timing and content. */
        if (model_rc == EOK) {
            TASK_CHECK(g_matrix_probe.rec_n == 0);
            TASK_CHECK(g_matrix_probe.calls == 0);
        } else {
            TASK_CHECK(g_matrix_probe.rec_n == 1);
            TASK_CHECK(g_matrix_probe.rec[0].sample_id == sample_id);
            TASK_CHECK(g_matrix_probe.rec[0].times == 1u);
            TASK_CHECK(g_matrix_probe.rec[0].category == model_rc);
            TASK_CHECK(g_matrix_probe.snap_taken == 1);
        }

        /* 3) In-handler snapshot proves cleanup finished before notice;
              post-call inspection re-checks the whole declared target. */
        if (clean_units > 0) {
            size_t snap_expect = (size_t)clean_units * w->unit_bytes;
            TASK_CHECK(g_matrix_probe.snap_len == snap_expect);
            TASK_CHECK(bytes_all_zero(g_matrix_probe.snap,
                                      g_matrix_probe.snap_len));
            TASK_CHECK(bytes_all_zero(dst_view, dst_decl_bytes));
        } else if (sc->dmax == 0) {
            /* dmax==0 is rejected before the clear path: no target write. */
            TASK_CHECK(g_matrix_probe.snap_len == 0u);
            TASK_CHECK(bytes_equal(dst_base, before_dst, pool_bytes));
        }

        /* 4) Successful copy: destination prefix equals the original source
              (critical for overlapping memmove); the unwritten tail of the
              declared target keeps its pre-call sentinel. */
        if (model_rc == EOK) {
            TASK_CHECK(bytes_equal(dst_view, src_orig, copy_bytes));
            if (dst_decl_bytes > copy_bytes) {
                TASK_CHECK(bytes_equal(
                    dst_view + copy_bytes,
                    before_dst + dst_off_bytes + copy_bytes,
                    dst_decl_bytes - copy_bytes));
            }
        }

        /* 5) Every byte OUTSIDE the originally declared target retains its
              independent sentinel -- including the rest of the same physical
              array when src and dst alias it. */
        for (i = 0; i < pool_bytes; ++i) {
            int inside_decl = (i >= dst_off_bytes &&
                               i < dst_off_bytes + dst_decl_bytes);
            if (!inside_decl) {
                TASK_CHECK(dst_base[i] == before_dst[i]);
            }
        }

        /* A separate source array must never be modified. */
        if (!sc->src_in_dst && !sc->src_null) {
            TASK_CHECK(bytes_equal(src_base, before_src, pool_bytes));
        }

        printf("AUDIT width=%s entry=%s sample=%d row=%u scenario=%s "
               "expect=%d overlap=%d clean_units=%d rc=%d cb_records=%u "
               "snap_zero=%d target_zero=%d outside_sentinel=1 verdict=PASS\n",
               w->tag,
               is_copy_family ? w->copy_name : w->move_name,
               sample_id, r, sc->id, model_rc, overlap, clean_units,
               (int)rc, g_matrix_probe.rec_n,
               (clean_units > 0 &&
                bytes_all_zero(g_matrix_probe.snap,
                               g_matrix_probe.snap_len)) ? 1 : 0,
               (clean_units > 0 &&
                bytes_all_zero(dst_view, dst_decl_bytes)) ? 1 : 0);
    }

    /* Restore the previous handler and prove our registration was the one
       being replaced. */
    {
        constraint_handler_t restored =
            set_mem_constraint_handler_s(prev_handler);
        TASK_CHECK(restored == matrix_handler);
    }

    printf("COVER entry=%s width=%s rows=%u criteria="
           "dmax_zero_no_cleanup|smax_zero_clean_dmax|"
           "smax_gt_dmax_clean_dmax|null_src_clean_dmax|"
           "partial_overlap_reject_full_decl|adjacent_pair_ok|"
           "disjoint_tail_ok|overlap_move_original_source|"
           "outside_declared_sentinels|callback_snapshot_timing\n",
           is_copy_family ? w->copy_name : w->move_name,
           w->tag, (unsigned)SCENARIO_COUNT);
    return 0;
}

/* ------------------------------------------------------------------ */
/* copy_rejections case 4: multi-constraint first diagnostic ordering   */
/* plus a different-unit successful copy with target-tail check         */
/* ------------------------------------------------------------------ */

static int run_combined_order(void)
{
    unsigned char before32[sizeof(g_comb32_dst)];
    constraint_handler_t prev;
    errno_t rc;

    /* ---- Phase A: valid byte target, source params violate several
       constraints at once.  Current production order fixes the first
       diagnostic: smax > dmax (memcpy_s.c order) before src == NULL. ---- */
    fill_constant(g_comb8, sizeof(g_comb8), 0x7Eu);

    cb_probe_reset(&g_comb_probe, SAMPLE_COMBINED_A, 1u, g_comb8 + 2, 8u);
    prev = set_mem_constraint_handler_s(comb_handler);

    /* dmax=8 is a valid declared view g_comb8[2..10); smax=9 exceeds it
       while src is also NULL: two source-side constraints fail together. */
    rc = memcpy_s(g_comb8 + 2, 8, NULL, 9);

    TASK_CHECK(rc == ESLEMAX);                 /* first production diagnostic */
    TASK_CHECK(g_comb_probe.rec_n == 1);
    TASK_CHECK(g_comb_probe.rec[0].sample_id == SAMPLE_COMBINED_A);
    TASK_CHECK(g_comb_probe.rec[0].times == 1u);
    TASK_CHECK(g_comb_probe.rec[0].category == ESLEMAX);
    TASK_CHECK(g_comb_probe.snap_taken == 1);
    TASK_CHECK(g_comb_probe.snap_len == 8u);
    TASK_CHECK(bytes_all_zero(g_comb_probe.snap, 8u));  /* clear done in handler */
    TASK_CHECK(bytes_all_zero(g_comb8 + 2, 8u));       /* full declared target */
    TASK_CHECK(g_comb8[0] == 0x7Eu && g_comb8[1] == 0x7Eu);
    TASK_CHECK(g_comb8[10] == 0x7Eu && g_comb8[15] == 0x7Eu);
    {
        int k;
        for (k = 10; k < 16; ++k) {
            TASK_CHECK(g_comb8[k] == 0x7Eu);
        }
        for (k = 0; k < 2; ++k) {
            TASK_CHECK(g_comb8[k] == 0x7Eu);
        }
    }
    printf("AUDIT combined phase=multi_constraint unit=byte sample=%d "
           "constraints=smax_gt_dmax+null_src first_diagnostic=%d "
           "rc=%d cleanup_range=declared_dmax8 snapshot_at_callback=zero "
           "outside_sentinel=kept verdict=PASS\n",
           SAMPLE_COMBINED_A, ESLEMAX, (int)rc);

    /* ---- Phase B: smax==0 together with NULL src; the zero-length check
       precedes the NULL-source check in the same production order. ---- */
    fill_constant(g_comb8, sizeof(g_comb8), 0x7Eu);
    cb_probe_reset(&g_comb_probe, SAMPLE_COMBINED_B, 1u, g_comb8 + 2, 8u);

    rc = memcpy_s(g_comb8 + 2, 8, NULL, 0);

    TASK_CHECK(rc == ESZEROL);
    TASK_CHECK(g_comb_probe.rec_n == 1);
    TASK_CHECK(g_comb_probe.rec[0].sample_id == SAMPLE_COMBINED_B);
    TASK_CHECK(g_comb_probe.rec[0].category == ESZEROL);
    TASK_CHECK(bytes_all_zero(g_comb_probe.snap, g_comb_probe.snap_len));
    TASK_CHECK(bytes_all_zero(g_comb8 + 2, 8u));
    TASK_CHECK(g_comb8[0] == 0x7Eu && g_comb8[15] == 0x7Eu);
    printf("AUDIT combined phase=multi_constraint unit=byte sample=%d "
           "constraints=smax_zero+null_src first_diagnostic=%d "
           "rc=%d cleanup_range=declared_dmax8 verdict=PASS\n",
           SAMPLE_COMBINED_B, ESZEROL, (int)rc);

    {
        constraint_handler_t restored =
            set_mem_constraint_handler_s(prev);
        TASK_CHECK(restored == comb_handler);
    }

    /* ---- Phase C: a successful copy in a DIFFERENT unit width (32-bit)
       after the rejection sequence; only smax units are written, so the
       tail of the declared target and all outside sentinels stay intact. ---- */
    {
        size_t i;
        const uint32_t tail_sentinel = 0x778899AAu;
        for (i = 0; i < sizeof(g_comb32_dst) / sizeof(g_comb32_dst[0]); ++i) {
            g_comb32_dst[i] = tail_sentinel;
            g_comb32_src[i] = (uint32_t)(0x01020304u + (uint32_t)i * 0x01010101u);
        }
        memcpy(before32, g_comb32_dst, sizeof(before32));

        /* dest view = g_comb32_dst+1, dmax=4 units ([1,5));
           copy smax=2 units from g_comb32_src[0..2). */
        rc = memcpy32_s(g_comb32_dst + 1, 4, g_comb32_src, 2);
        TASK_CHECK(rc == EOK);
        TASK_CHECK(g_comb32_dst[1] == g_comb32_src[0]);
        TASK_CHECK(g_comb32_dst[2] == g_comb32_src[1]);
        /* unwritten tail inside the declared view: absolute indices 3,4 */
        TASK_CHECK(g_comb32_dst[3] == tail_sentinel);
        TASK_CHECK(g_comb32_dst[4] == tail_sentinel);
        /* outside the declared view: index 0 and [5,8) */
        TASK_CHECK(g_comb32_dst[0] == tail_sentinel);
        TASK_CHECK(g_comb32_dst[5] == tail_sentinel);
        TASK_CHECK(g_comb32_dst[6] == tail_sentinel);
        TASK_CHECK(g_comb32_dst[7] == tail_sentinel);

        /* Whole-array byte-exact check against the pre-call image: the
           copied byte window [4,12) equals the source, everything else
           equals the pre-call sentinel image. */
        for (i = 0; i < sizeof(g_comb32_dst); ++i) {
            int copied_window = (i >= 4u && i < 12u);
            if (copied_window) {
                TASK_CHECK(((const unsigned char *)g_comb32_dst)[i] ==
                           ((const unsigned char *)g_comb32_src)[i - 4u]);
            } else {
                TASK_CHECK(((const unsigned char *)g_comb32_dst)[i] ==
                           before32[i]);
            }
        }
        printf("AUDIT combined phase=cross_unit_success unit=u32 "
               "entry=memcpy32_s rc=%d copied_units=2 dmax_units=4 "
               "target_tail_unchanged=1 outside_sentinel=1 verdict=PASS\n",
               (int)rc);
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* callback_order case 1: two consecutive register/restore cycles with  */
/* distinct handlers, samples and categories, cross-compared            */
/* ------------------------------------------------------------------ */

static int run_callback_pair(void)
{
    constraint_handler_t prev_one, prev_two;
    errno_t rc1, rc2;
    uint16_t cb16_before[16];
    int k;

    /* ---- Cycle 1: byte entry, partial overlap -> ESOVRLP + full clear ---- */
    fill_constant(g_cb8, sizeof(g_cb8), 0x5Au);
    cb_probe_reset(&g_pair_probe_one, SAMPLE_CB_PAIR_FIRST, 1u,
                    g_cb8 + 2, 6u);

    prev_one = set_mem_constraint_handler_s(pair_handler_one);
    TASK_CHECK(prev_one != pair_handler_one);

    /* dest view g_cb8+2 dmax=6 ([2,8)); src g_cb8+0 smax=6 ([0,6)):
       integer interval model flags overlap (2 < 6). */
    rc1 = memcpy_s(g_cb8 + 2, 6, g_cb8, 6);

    TASK_CHECK(set_mem_constraint_handler_s(prev_one) == pair_handler_one);

    TASK_CHECK(rc1 == ESOVRLP);
    TASK_CHECK(g_pair_probe_one.rec_n == 1);
    TASK_CHECK(g_pair_probe_one.rec[0].sample_id == SAMPLE_CB_PAIR_FIRST);
    TASK_CHECK(g_pair_probe_one.rec[0].times == 1u);
    TASK_CHECK(g_pair_probe_one.rec[0].category == ESOVRLP);
    TASK_CHECK(g_pair_probe_one.snap_taken == 1);
    TASK_CHECK(g_pair_probe_one.snap_len == 6u);
    TASK_CHECK(bytes_all_zero(g_pair_probe_one.snap, 6u));
    TASK_CHECK(bytes_all_zero(g_cb8 + 2, 6u));
    for (k = 0; k < 2; ++k) {
        TASK_CHECK(g_cb8[k] == 0x5Au);
    }
    for (k = 8; k < 16; ++k) {
        TASK_CHECK(g_cb8[k] == 0x5Au);
    }
    printf("AUDIT callback_cycle=1 handler=pair_handler_one sample=%d "
           "entry=memcpy_s category=%d rc=%d times=%u snapshot_at_notice=zero "
           "restore_verified=1 verdict=PASS\n",
           SAMPLE_CB_PAIR_FIRST, ESOVRLP, (int)rc1,
           g_pair_probe_one.rec[0].times);

    /* ---- Cycle 2: 16-bit entry, smax > dmax with valid target ->
       ESLEMAX + dmax-wide clear in uint16 units. ---- */
    fill_sentinel((unsigned char *)g_cb16, sizeof(g_cb16), 0x6Au);
    memcpy(cb16_before, g_cb16, sizeof(g_cb16));
    cb_probe_reset(&g_pair_probe_two, SAMPLE_CB_PAIR_SECOND, 2u,
                    (const unsigned char *)(g_cb16 + 1), 4u);

    prev_two = set_mem_constraint_handler_s(pair_handler_two);
    TASK_CHECK(prev_two != pair_handler_two);

    /* dest view g_cb16+1 dmax=4 ([1,5) units); src g_cb16+0 smax=5. */
    rc2 = memcpy16_s(g_cb16 + 1, 4, g_cb16, 5);

    TASK_CHECK(set_mem_constraint_handler_s(prev_two) == pair_handler_two);

    TASK_CHECK(rc2 == ESLEMAX);
    TASK_CHECK(g_pair_probe_two.rec_n == 1);
    TASK_CHECK(g_pair_probe_two.rec[0].sample_id == SAMPLE_CB_PAIR_SECOND);
    TASK_CHECK(g_pair_probe_two.rec[0].times == 1u);
    TASK_CHECK(g_pair_probe_two.rec[0].category == ESLEMAX);
    TASK_CHECK(g_pair_probe_two.snap_taken == 1);
    TASK_CHECK(g_pair_probe_two.snap_len == 8u);  /* 4 uint16 units */
    TASK_CHECK(bytes_all_zero(g_pair_probe_two.snap, 8u));
    TASK_CHECK(bytes_all_zero((const unsigned char *)(g_cb16 + 1), 8u));
    /* Outside declared u16 target [1,5) units: index 0 and [5,16) keep
       their independent non-zero sentinels. */
    TASK_CHECK(g_cb16[0] == cb16_before[0]);
    for (k = 5; k < 16; ++k) {
        TASK_CHECK(g_cb16[k] == cb16_before[k]);
    }
    printf("AUDIT callback_cycle=2 handler=pair_handler_two sample=%d "
           "entry=memcpy16_s category=%d rc=%d times=%u snapshot_at_notice=zero "
           "restore_verified=1 verdict=PASS\n",
           SAMPLE_CB_PAIR_SECOND, ESLEMAX, (int)rc2,
           g_pair_probe_two.rec[0].times);

    /* ---- Consecutive cross-comparison: the second cycle's notification
       must not alter the first cycle's record, count or snapshot. ---- */
    TASK_CHECK(g_pair_probe_one.calls == 1u);
    TASK_CHECK(g_pair_probe_one.rec_n == 1);
    TASK_CHECK(g_pair_probe_one.rec[0].sample_id == SAMPLE_CB_PAIR_FIRST);
    TASK_CHECK(g_pair_probe_one.rec[0].category == ESOVRLP);
    TASK_CHECK(bytes_all_zero(g_pair_probe_one.snap,
                              g_pair_probe_one.snap_len));
    TASK_CHECK(g_pair_probe_two.calls == 1u);
    TASK_CHECK(g_pair_probe_two.rec[0].sample_id == SAMPLE_CB_PAIR_SECOND);
    TASK_CHECK(g_pair_probe_two.rec[0].category == ESLEMAX);
    TASK_CHECK(g_pair_probe_one.rec[0].category !=
               g_pair_probe_two.rec[0].category);

    printf("AUDIT callback_pair compare=two_register_restore_cycles "
           "first_sample=%d first_category=%d second_sample=%d "
           "second_category=%d cross_talk=none verdict=PASS\n",
           SAMPLE_CB_PAIR_FIRST, ESOVRLP,
           SAMPLE_CB_PAIR_SECOND, ESLEMAX);
    return 0;
}

/* ------------------------------------------------------------------ */
/* callback_order case 2: standalone registration/restore isolation    */
/* and verification that the first callback case's observations survived */
/* ------------------------------------------------------------------ */

static int run_callback_isolation(void)
{
    constraint_handler_t prev;
    errno_t rc;
    int k;

    fill_constant(g_iso8, sizeof(g_iso8), 0x3Cu);

    cb_probe_reset(&g_iso_probe, SAMPLE_CB_ISOLATION, 1u, g_iso8 + 3, 5u);
    prev = set_mem_constraint_handler_s(iso_handler);
    TASK_CHECK(prev != iso_handler);

    /* Valid byte target dmax=5 ([3,8)); smax=2 is within capacity but the
       source pointer is NULL: the src-NULL convention fires ESNULLP and
       the full declared target is cleared before the notification. */
    rc = memmove_s(g_iso8 + 3, 5, NULL, 2);

    TASK_CHECK(set_mem_constraint_handler_s(prev) == iso_handler);

    TASK_CHECK(rc == ESNULLP);
    TASK_CHECK(g_iso_probe.rec_n == 1);
    TASK_CHECK(g_iso_probe.rec[0].sample_id == SAMPLE_CB_ISOLATION);
    TASK_CHECK(g_iso_probe.rec[0].times == 1u);
    TASK_CHECK(g_iso_probe.rec[0].category == ESNULLP);
    TASK_CHECK(g_iso_probe.snap_taken == 1);
    TASK_CHECK(g_iso_probe.snap_len == 5u);
    TASK_CHECK(bytes_all_zero(g_iso_probe.snap, 5u));
    TASK_CHECK(bytes_all_zero(g_iso8 + 3, 5u));
    for (k = 0; k < 3; ++k) {
        TASK_CHECK(g_iso8[k] == 0x3Cu);
    }
    for (k = 8; k < 16; ++k) {
        TASK_CHECK(g_iso8[k] == 0x3Cu);
    }
    printf("AUDIT callback_case=isolation handler=iso_handler sample=%d "
           "entry=memmove_s category=%d rc=%d times=%u restore_verified=1 "
           "own_log_only=1 verdict=PASS\n",
           SAMPLE_CB_ISOLATION, ESNULLP, (int)rc,
           g_iso_probe.rec[0].times);

    /* The second registered callback case runs after the pair case in the
       driver's case order.  Its own registration/error must not have touched
       the first case's independent probes: the first cycle's ESOVRLP record
       and the second cycle's ESLEMAX record are still exactly as recorded. */
    TASK_CHECK(g_pair_probe_one.rec_n == 1);
    TASK_CHECK(g_pair_probe_one.rec[0].sample_id == SAMPLE_CB_PAIR_FIRST);
    TASK_CHECK(g_pair_probe_one.rec[0].times == 1u);
    TASK_CHECK(g_pair_probe_one.rec[0].category == ESOVRLP);
    TASK_CHECK(bytes_all_zero(g_pair_probe_one.snap,
                              g_pair_probe_one.snap_len));
    TASK_CHECK(g_pair_probe_two.rec_n == 1);
    TASK_CHECK(g_pair_probe_two.rec[0].sample_id == SAMPLE_CB_PAIR_SECOND);
    TASK_CHECK(g_pair_probe_two.rec[0].times == 1u);
    TASK_CHECK(g_pair_probe_two.rec[0].category == ESLEMAX);
    TASK_CHECK(bytes_all_zero(g_pair_probe_two.snap,
                              g_pair_probe_two.snap_len));

    /* The isolation probe log contains only this case's single record. */
    TASK_CHECK(g_iso_probe.rec_n == 1);
    TASK_CHECK(g_iso_probe.rec[0].sample_id == SAMPLE_CB_ISOLATION);

    printf("AUDIT callback_isolation prior_case_records_intact=1 "
           "second_case_error_not_leaked_to_first=1 verdict=PASS\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registered cases (task_support/driver.c supplies main)              */
/* ------------------------------------------------------------------ */

static int case_copy_rej_byte(void)  { return run_width_matrix(&w_byte, 1); }
static int case_copy_rej_u16(void)   { return run_width_matrix(&w_u16, 1); }
static int case_copy_rej_u32(void)   { return run_width_matrix(&w_u32, 1); }
static int case_combined_order(void)  { return run_combined_order(); }

static int case_move_ranges_byte(void) { return run_width_matrix(&w_byte, 0); }
static int case_move_ranges_u16(void)  { return run_width_matrix(&w_u16, 0); }
static int case_move_ranges_u32(void)  { return run_width_matrix(&w_u32, 0); }

static int case_callback_pair(void)      { return run_callback_pair(); }
static int case_callback_isolation(void)  { return run_callback_isolation(); }

const struct task_case task_cases[] = {
    { "copy_rejections", "memcpy_s_byte_cleanup_audit",
      case_copy_rej_byte },
    { "copy_rejections", "memcpy16_s_u16_cleanup_audit",
      case_copy_rej_u16 },
    { "copy_rejections", "memcpy32_s_u32_cleanup_audit",
      case_copy_rej_u32 },
    { "copy_rejections", "combined_first_diagnostic_then_cross_unit_ok",
      case_combined_order },

    { "move_ranges", "memmove_s_byte_overlap_audit",
      case_move_ranges_byte },
    { "move_ranges", "memmove16_s_u16_overlap_audit",
      case_move_ranges_u16 },
    { "move_ranges", "memmove32_s_u32_overlap_audit",
      case_move_ranges_u32 },

    { "callback_order", "handler_register_restore_two_cycles",
      case_callback_pair },
    { "callback_order", "callback_case_isolation_and_ledger_guard",
      case_callback_isolation }
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
