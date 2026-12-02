/*
 *
 * honggfuzz - Regression tests for the differential color-comparison path
 * -----------------------------------------------------------------------
 *
 * Uses the task_support/check.h case table (no main() here; task_support/
 * driver.c provides it). The four groups exercise the real production
 * chain:
 *
 *   capture      - real __sanitizer_cov_trace_cmp{1,2,4,8} /
 *                  __sanitizer_cov_trace_const_cmp{1,2,4,8} hooks and the
 *                  bounded per-thread color trace arena
 *   color        - mask formula, structure version gate, offline extraction
 *                  rules, budget-bounded bisection, fatal-round handling
 *   candidates   - sorting, LE/BE matching, deduplication, 1024 cap and
 *                  per-candidate snapshot materialization independence
 *   integration  - real target functions driving the real hooks through a
 *                  parent probe session, candidate claim via
 *                  mangle_mangleContent(), persistent round boundary and
 *                  the mode-off legacy path
 *
 * Every COLOR_DEMO line is evidence for the phenomena required by the task;
 * the TASK_CHECK assertions are the actual regression.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 */

#include "task_support/check.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "colorcmp.h"
#include "honggfuzz.h"
#include "mangle.h"
#include "libhfuzz/colortrace.h"

/* Real comparison hook entry points defined in libhfuzz/instrument.c. */
extern void __sanitizer_cov_trace_cmp1(uint8_t Arg1, uint8_t Arg2);
extern void __sanitizer_cov_trace_cmp2(uint16_t Arg1, uint16_t Arg2);
extern void __sanitizer_cov_trace_cmp4(uint32_t Arg1, uint32_t Arg2);
extern void __sanitizer_cov_trace_cmp8(uint64_t Arg1, uint64_t Arg2);
extern void __sanitizer_cov_trace_const_cmp1(uint8_t Arg1, uint8_t Arg2);
extern void __sanitizer_cov_trace_const_cmp2(uint16_t Arg1, uint16_t Arg2);
extern void __sanitizer_cov_trace_const_cmp4(uint32_t Arg1, uint32_t Arg2);
extern void __sanitizer_cov_trace_const_cmp8(uint64_t Arg1, uint64_t Arg2);
extern void hfuzz_trace_cmp1(uintptr_t pc, uint8_t Arg1, uint8_t Arg2);
extern void hfuzz_trace_cmp2(uintptr_t pc, uint16_t Arg1, uint16_t Arg2);
extern void hfuzz_trace_cmp4(uintptr_t pc, uint32_t Arg1, uint32_t Arg2);
extern void hfuzz_trace_cmp8(uintptr_t pc, uint64_t Arg1, uint64_t Arg2);

#define COLOR_DEMO(...)                                                                          \
    do {                                                                                         \
        printf("COLOR_DEMO ");                                                                   \
        printf(__VA_ARGS__);                                                                     \
        printf("\n");                                                                            \
    } while (0)

/* Keep regression output line-visible even if a later production path aborts. */
__attribute__((constructor)) static void color_cmp_init_unbuffered(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
}

static void demof(const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("COLOR_DEMO %s: ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static void store_le(uint8_t* p, uint64_t v, unsigned w) {
    for (unsigned i = 0; i < w; i++) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xffU);
    }
}

/* ------------------------------------------------------------------ */
/* Canonical 32-byte target seed and target function                   */
/* ------------------------------------------------------------------ */

#define CANON_LEN 32U
#define CANON_MAGIC 0x11223344U
#define CANON_K1    0xDEADBEEFU
#define CANON_K2    0xCAFEBABEU
#define CANON_K3    0xABCDU
#define CANON_K4    0xAAAABBBBCCCCDDDDULL
#define CANON_Q_BE  0x12345678U
#define CANON_U16   0x1234U
#define CANON_U64   0x0102030405060708ULL

/*
 * Layout:
 *   off 0  : uint32 LE MAGIC (first copy of the duplicate value)
 *   off 4  : 4 padding bytes (never compared)
 *   off 8  : uint32 LE MAGIC (second identical copy - the attributed field)
 *   off 12 : 4 padding bytes
 *   off 16 : uint32 BE 0x12345678 (big-endian attribution)
 *   off 20 : uint16 LE 0x1234
 *   off 22 : 2 padding bytes
 *   off 24 : uint64 LE 0x0102030405060708
 */
static const uint8_t CANON_SEED[CANON_LEN] = {
    0x44, 0x33, 0x22, 0x11, /* 0..3   MAGIC LE copy A */
    0x00, 0x00, 0x00, 0x00, /* 4..7   padding */
    0x44, 0x33, 0x22, 0x11, /* 8..11  MAGIC LE copy B (same value) */
    0x00, 0x00, 0x00, 0x00, /* 12..15 padding */
    0x12, 0x34, 0x56, 0x78, /* 16..19 BE field */
    0x34, 0x12,             /* 20..21 LE u16 */
    0x00, 0x00,             /* 22..23 padding */
    0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01 /* 24..31 LE u64 */
};

static uint32_t load_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static uint32_t load_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}
static uint16_t load_le16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint64_t load_le64(const uint8_t* p) {
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

/*
 * Real target: straight-line integer comparisons at five distinct call
 * sites. The calls go through the production __sanitizer_cov_trace_cmp*
 * hooks, so the recorder captures the genuine return PC and operands.
 */
__attribute__((noinline)) static void color_target_canonical(const uint8_t* in, size_t len) {
    if (len < CANON_LEN) {
        return;
    }
    __sanitizer_cov_trace_cmp4(load_le32(in + 0), CANON_MAGIC);
    __sanitizer_cov_trace_cmp4(load_le32(in + 8), CANON_K1);
    __sanitizer_cov_trace_const_cmp4(load_be32(in + 16), CANON_K2);
    __sanitizer_cov_trace_cmp2(load_le16(in + 20), CANON_K3);
    __sanitizer_cov_trace_const_cmp8(load_le64(in + 24), CANON_K4);
    /* Keep the final hook call a real call site so the hook's return PC
     * stays the comparison site in this target (no tail-call folding). */
    __asm__ volatile("" ::: "memory");
}

struct canon_exec_ctx {
    unsigned calls;
};

static int canon_exec(void* ctx, const uint8_t* data, size_t len) {
    struct canon_exec_ctx* c = (struct canon_exec_ctx*)ctx;
    c->calls++;
    color_target_canonical(data, len);
    return COLOR_EXEC_OK;
}

/* Run the full canonical session with an explicit budget (0 = default 64). */
static color_queue_t* run_canonical_session(uint32_t budget, color_stats_t* out_stats,
                                            color_result_t* out_err, unsigned* out_exec_calls) {
    hf_color_traceReset();
    color_config_t cfg;
    color_config_default(&cfg);
    if (budget != 0U) {
        cfg.max_executions = budget;
    }
    color_result_t       cerr = COLOR_OK;
    color_session_t*     s    = color_session_create(&cfg, NULL, &cerr);
    if (s == NULL) {
        if (out_err) {
            *out_err = cerr;
        }
        return NULL;
    }
    struct canon_exec_ctx ctx = {0};
    color_result_t       r   = color_session_run(s, CANON_SEED, CANON_LEN, canon_exec, &ctx);
    if (out_stats) {
        *out_stats = *color_session_stats(s);
    }
    if (out_exec_calls) {
        *out_exec_calls = ctx.calls;
    }
    color_queue_t* q = color_session_take_queue(s);
    color_session_destroy(s);
    if (out_err) {
        *out_err = r;
    }
    return q;
}

/* Crafted versioned arena for offline extraction unit tests. */
static hf_color_arena_t* make_test_arena(void) {
    hf_color_arena_t* a = (hf_color_arena_t*)calloc(1, sizeof(*a));
    if (a == NULL) {
        return NULL;
    }
    a->magic       = HF_COLOR_MAGIC;
    a->version     = HF_COLOR_VERSION;
    a->arena_size  = (uint32_t)sizeof(hf_color_arena_t);
    a->slots_max   = HF_COLOR_SLOTS_MAX;
    a->recs_max    = HF_COLOR_RECS_PER_SLOT;
    return a;
}

static void arena_add(hf_color_arena_t* a, uint32_t slot, uint32_t pos, uint64_t pc,
                      uint32_t width, uint32_t seq, uint64_t aa, uint64_t bb) {
    hf_color_slot_t* s = &a->slots[slot];
    hf_color_rec_t*  r = &s->recs[pos];
    r->pc    = pc;
    r->width = width;
    r->seq   = seq;
    r->a     = aa;
    r->b     = bb;
    s->count = pos + 1;
}

/* ------------------------------------------------------------------ */
/* capture group                                                      */
/* ------------------------------------------------------------------ */

static int tc_capture_hook_families(void) {
    hf_color_traceReset();
    hf_color_roundBegin();

    /* Real compiler-style hook entries, both trace_cmp and trace_const_cmp,
     * for every supported integer width. */
    __sanitizer_cov_trace_cmp1(0x11U, 0x22U);
    __sanitizer_cov_trace_const_cmp1(0x33U, 0x33U);
    __sanitizer_cov_trace_cmp2(0x1122U, 0x3344U);
    __sanitizer_cov_trace_const_cmp2(0x5566U, 0x5566U);
    __sanitizer_cov_trace_cmp4(0x11223344U, 0xDEADBEEFU);
    __sanitizer_cov_trace_const_cmp4(0xCAFEBABEU, 0x12345678U);
    __sanitizer_cov_trace_cmp8(0x0102030405060708ULL, 0xAAAABBBBCCCCDDDDULL);
    __sanitizer_cov_trace_const_cmp8(UINT64_MAX, 0x0ULL);

    /* Explicit-PC production entries: full 64-bit PC and exact operands. */
    const uintptr_t pc1 = 0x00007F0000000001ULL;
    const uintptr_t pc2 = 0x00007F0000000002ULL;
    const uintptr_t pc4 = 0x00007F0000000004ULL;
    const uintptr_t pc8 = 0x00007F0000000008ULL;
    hfuzz_trace_cmp1(pc1, 0xA1U, 0xB2U);
    hfuzz_trace_cmp2(pc2, 0xC3D4U, 0xD4C3U);
    hfuzz_trace_cmp4(pc4, 0x12345678U, 0x87654321U);
    hfuzz_trace_cmp8(pc8, 0x1111222233334444ULL, 0x5555666677778888ULL);

    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask == HF_COLOR_ROUND_OK);

    hf_color_arena_t* ar = hf_color_arena_get();
    hf_color_slot_t*  s0 = &ar->slots[0];
    TASK_CHECK(s0->count == 12U);

    /* First two records are the genuine cmp1 hook calls at their real PCs. */
    TASK_CHECK(s0->recs[0].width == 1U);
    TASK_CHECK(s0->recs[0].a == 0x11U && s0->recs[0].b == 0x22U);
    TASK_CHECK(s0->recs[0].pc != 0);
    TASK_CHECK(s0->recs[0].seq == 1U);
    TASK_CHECK(s0->recs[1].width == 1U);
    TASK_CHECK(s0->recs[1].a == 0x33U && s0->recs[1].b == 0x33U);
    TASK_CHECK(s0->recs[7].width == 8U);
    TASK_CHECK(s0->recs[7].a == UINT64_MAX && s0->recs[7].b == 0);

    unsigned per_width[9] = {0};
    bool     found_pc4 = false;
    for (uint32_t i = 0; i < s0->count; i++) {
        per_width[s0->recs[i].width]++;
        if (s0->recs[i].pc == pc4) {
            found_pc4 = true;
            TASK_CHECK(s0->recs[i].width == 4U);
            TASK_CHECK(s0->recs[i].a == 0x12345678U);
            TASK_CHECK(s0->recs[i].b == 0x87654321U);
            TASK_CHECK(s0->recs[i].seq == 1U);
        }
        if (s0->recs[i].pc == pc8) {
            TASK_CHECK(s0->recs[i].a == 0x1111222233334444ULL);
        }
    }
    TASK_CHECK(found_pc4);
    TASK_CHECK(per_width[1] == 3U); /* trace_cmp1, const_cmp1, explicit */
    TASK_CHECK(per_width[2] == 3U);
    TASK_CHECK(per_width[4] == 3U);
    TASK_CHECK(per_width[8] == 3U);

    demof("capture_hooks",
           "real trace_cmp/trace_const_cmp 1/2/4/8 recorded records=%u "
           "first_pc=0x%016" PRIxPTR,
           s0->count, (uintptr_t)s0->recs[0].pc);
    return 0;
}

static int tc_capture_occurrence_sequence(void) {
    hf_color_traceReset();
    hf_color_roundBegin();
    const uintptr_t pc_site = 0x000000010000A000ULL;
    const uintptr_t pc_other = 0x000000010000B000ULL;

    hfuzz_trace_cmp4(pc_site, 10, 20);
    hfuzz_trace_cmp4(pc_site, 30, 40);
    hfuzz_trace_cmp4(pc_site, 50, 60);
    hfuzz_trace_cmp2(pc_site, 1, 2); /* same PC, different width: own ordinal */
    hfuzz_trace_cmp4(pc_other, 1, 2);

    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask == HF_COLOR_ROUND_OK);
    hf_color_slot_t* s = &hf_color_arena_get()->slots[0];
    TASK_CHECK(s->count == 5U);
    TASK_CHECK(s->recs[0].pc == pc_site && s->recs[0].seq == 1U);
    TASK_CHECK(s->recs[1].seq == 2U && s->recs[1].a == 30U);
    TASK_CHECK(s->recs[2].seq == 3U && s->recs[2].a == 50U);
    TASK_CHECK(s->recs[3].width == 2U && s->recs[3].seq == 1U);
    TASK_CHECK(s->recs[4].pc == pc_other && s->recs[4].seq == 1U);

    COLOR_DEMO("duplicate_site pc=0x%016" PRIxPTR
               " width=4 occurrence_seq=1,2,3 (same call site, same round)",
               (uintptr_t)pc_site);
    return 0;
}

static int tc_capture_overflow_round(void) {
    hf_color_traceReset();
    hf_color_roundBegin();
    const uintptr_t pc_ovf = 0x000000010000C000ULL;
    for (unsigned i = 0; i < HF_COLOR_RECS_PER_SLOT + 1U; i++) {
        hfuzz_trace_cmp1(pc_ovf, (uint8_t)i, (uint8_t)(i + 1U));
    }
    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask & HF_COLOR_ROUND_OVERFLOW);
    hf_color_slot_t* s = &hf_color_arena_get()->slots[0];
    TASK_CHECK(s->count == HF_COLOR_RECS_PER_SLOT);
    TASK_CHECK(s->overflow == 1U);

    COLOR_DEMO("overflow_deprecated slot0 records=%u+1 bound=%u mask=0x%x "
               "-> round unusable, no truncated-prefix candidates",
               s->count, HF_COLOR_RECS_PER_SLOT, mask);
    return 0;
}

struct tc_thread_arg {
    uint32_t logical;
    uintptr_t pc;
    uint32_t n;
    uint64_t tag;
    bool     bind_ok;
};

static void* tc_thread_worker(void* p) {
    struct tc_thread_arg* a = (struct tc_thread_arg*)p;
    a->bind_ok = hf_color_bindThread(a->logical);
    for (uint32_t i = 0; i < a->n; i++) {
        hfuzz_trace_cmp4(a->pc, a->tag + i, a->tag + 0x100U + i);
    }
    return NULL;
}

static int tc_capture_thread_slots(void) {
    hf_color_traceReset();
    hf_color_roundBegin();

    /* Main thread keeps the implicit stable slot 0. */
    hfuzz_trace_cmp8(0x000000010000D001ULL, 1, 2);
    hfuzz_trace_cmp8(0x000000010000D002ULL, 3, 4);

    struct tc_thread_arg a1 = {1U, 0x000000010000E001ULL, 3U, 0x1000ULL, false};
    struct tc_thread_arg a15 = {15U, 0x000000010000E00FULL, 2U, 0x2000ULL, false};
    pthread_t t1, t15;
    TASK_CHECK(pthread_create(&t1, NULL, tc_thread_worker, &a1) == 0);
    TASK_CHECK(pthread_create(&t15, NULL, tc_thread_worker, &a15) == 0);
    TASK_CHECK(pthread_join(t1, NULL) == 0);
    TASK_CHECK(pthread_join(t15, NULL) == 0);

    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask == HF_COLOR_ROUND_OK);
    hf_color_arena_t* ar = hf_color_arena_get();
    TASK_CHECK(a1.bind_ok && a15.bind_ok);
    TASK_CHECK(ar->slots[0].count == 2U);
    TASK_CHECK(ar->slots[1].bound == 1U && ar->slots[1].count == 3U);
    TASK_CHECK(ar->slots[15].bound == 1U && ar->slots[15].count == 2U);
    for (uint32_t i = 0; i < 3U; i++) {
        const hf_color_rec_t* r = &ar->slots[1].recs[i];
        TASK_CHECK(r->pc == a1.pc && r->width == 4U && r->seq == i + 1U);
        TASK_CHECK(r->a == a1.tag + i && r->b == a1.tag + 0x100U + i);
    }
    for (uint32_t i = 0; i < 2U; i++) {
        const hf_color_rec_t* r = &ar->slots[15].recs[i];
        TASK_CHECK(r->pc == a15.pc && r->seq == i + 1U);
    }

    COLOR_DEMO("thread_slots stable logical ids main=0 worker=1 worker=15 "
               "sequences independent (records slot1=%u slot15=%u)",
               ar->slots[1].count, ar->slots[15].count);
    return 0;
}

static void* tc_unbound_worker(void* arg) {
    (void)arg;
    __sanitizer_cov_trace_cmp4(0x11111111U, 0x22222222U);
    return NULL;
}

static int tc_capture_unbound_worker(void) {
    hf_color_traceReset();
    hf_color_roundBegin();
    pthread_t t;
    TASK_CHECK(pthread_create(&t, NULL, tc_unbound_worker, NULL) == 0);
    TASK_CHECK(pthread_join(t, NULL) == 0);
    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask & HF_COLOR_ROUND_UNBOUND);
    return 0;
}

static void* tc_bind_other_thread(void* arg) {
    bool* ok = (bool*)arg;
    *ok = hf_color_bindThread(3U); /* slot 3 is already owned by main */
    return NULL;
}

static int tc_capture_slot_binding_rules(void) {
    hf_color_traceReset();
    hf_color_roundBegin();

    TASK_CHECK(!hf_color_bindThread(HF_COLOR_SLOTS_MAX)); /* 16 out of range */
    TASK_CHECK(!hf_color_bindThread(HF_COLOR_SLOT_MAIN)); /* 0 is main-only */
    TASK_CHECK(hf_color_bindThread(3U));                   /* main binds slot 3 */
    /* The main thread's TLS now routes records to slot 3. */
    hfuzz_trace_cmp1(0x000000010000F003ULL, 7, 8);

    bool     worker_bind = true;
    pthread_t t;
    TASK_CHECK(pthread_create(&t, NULL, tc_bind_other_thread, &worker_bind) == 0);
    TASK_CHECK(pthread_join(t, NULL) == 0);
    TASK_CHECK(!worker_bind);

    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask & HF_COLOR_ROUND_SLOT);
    hf_color_arena_t* ar = hf_color_arena_get();
    TASK_CHECK(ar->slots[3].collision == 1U);
    TASK_CHECK(ar->slots[3].count == 1U);
    TASK_CHECK(ar->slots[3].recs[0].pc == 0x000000010000F003ULL);
    return 0;
}

/* ------------------------------------------------------------------ */
/* color group                                                         */
/* ------------------------------------------------------------------ */

static int tc_color_mask_formula(void) {
    TASK_CHECK(color_mask_byte(0) == (uint8_t)(1U + ((0U * 131U + 0xa4U) % 255U)));
    TASK_CHECK(color_mask_byte(0) == 165U);
    TASK_CHECK(color_mask_byte(8) == 193U);
    TASK_CHECK(color_mask_byte(31) == 146U);
    for (size_t off = 0; off < 256; off++) {
        uint8_t m = color_mask_byte(off);
        TASK_CHECK(m >= 1U && m <= 255U);
        /* XOR with the same mask restores the original byte. */
        uint8_t b = (uint8_t)off;
        TASK_CHECK((uint8_t)(b ^ m ^ m) == b);
    }
    return 0;
}

static int tc_color_version_gate(void) {
    color_config_t cfg;
    color_config_default(&cfg);
    color_result_t err = COLOR_OK;

    hf_color_arena_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.magic = 0xDEADBEEFU;
    color_session_t* s = color_session_create(&cfg, &bad, &err);
    TASK_CHECK(s == NULL);
    TASK_CHECK(err == COLOR_ERR_VERSION);

    hf_color_arena_t wrong_version = *hf_color_arena_get();
    wrong_version.version = HF_COLOR_VERSION + 1U;
    s = color_session_create(&cfg, &wrong_version, &err);
    TASK_CHECK(s == NULL);
    TASK_CHECK(err == COLOR_ERR_VERSION);

    /* The real target-library arena is accepted and a session can be made. */
    s = color_session_create(&cfg, NULL, &err);
    TASK_CHECK(s != NULL);
    TASK_CHECK(err == COLOR_OK);
    color_session_destroy(s);

    COLOR_DEMO("version_gate incompatible target/parent layout rejected "
               "(magic/version/size); legacy mode stays available");
    return 0;
}

static int tc_color_extract_duplicate_fields(void) {
    const size_t N = 16;
    uint8_t orig[16], colored[16];
    memset(orig, 0, sizeof(orig));
    memset(colored, 0, sizeof(colored));
    const uint32_t V = CANON_MAGIC;        /* 0x11223344 */
    const uint32_t VP = 0x12345678U;       /* colored operand value */
    const uint32_t K = CANON_K1;           /* unchanged counterpart */

    store_le(orig + 0, V, 4);   /* first copy at offset 0 */
    store_le(orig + 8, V, 4);   /* identical second copy at offset 8 */
    memcpy(colored, orig, N);
    store_le(colored + 8, VP, 4); /* only the second copy changed */

    hf_color_arena_t* oa = make_test_arena();
    hf_color_arena_t* ca = make_test_arena();
    TASK_CHECK(oa != NULL && ca != NULL);
    const uintptr_t pc = 0x0000000100010000ULL;
    arena_add(oa, 0, 0, pc, 4, 1, V, K);
    arena_add(ca, 0, 0, pc, 4, 1, VP, K);

    color_queue_t* q = NULL;
    color_result_t r = color_extract_candidates(orig, N, oa, ca, colored, N, &q);
    TASK_CHECK(r == COLOR_OK);
    TASK_CHECK(q != NULL && color_queue_count(q) == 1U);

    color_cand_info_t info;
    TASK_CHECK(color_queue_info(q, 0, &info));
    TASK_CHECK(info.slot == 0U && info.position == 0U);
    TASK_CHECK(info.side == 0U && info.endian == 0U && info.width == 4U);
    TASK_CHECK(info.offset == 8U); /* the second copy, NOT offset 0 */

    uint8_t mat[16];
    TASK_CHECK(color_queue_materialize(q, 0, mat, sizeof(mat)) == N);
    uint8_t expect[16];
    memcpy(expect, orig, N);
    store_le(expect + 8, K, 4);
    TASK_CHECK(memcmp(mat, expect, N) == 0);

    size_t snap_len = 0;
    const uint8_t* snap = color_queue_snapshot(q, &snap_len);
    TASK_CHECK(snap != NULL && snap_len == N && memcmp(snap, orig, N) == 0);

    COLOR_DEMO("same_value_two_fields V=0x%08x at off0 and off8: colored-span "
               "verification selects off=8 only; off=0 gets no candidate", V);

    color_queue_destroy(q);
    free(oa);
    free(ca);
    return 0;
}

static int tc_color_extract_reject_rules(void) {
    const size_t N = 32;
    uint8_t orig[32], colored[32];
    memset(orig, 0, sizeof(orig));
    memset(colored, 0, sizeof(colored));

    hf_color_arena_t* oa = make_test_arena();
    hf_color_arena_t* ca = make_test_arena();
    TASK_CHECK(oa != NULL && ca != NULL);

    /* pos0: both operands change -> no candidate. */
    arena_add(oa, 0, 0, 0x1000, 4, 1, 0x11111111U, 0x22222222U);
    arena_add(ca, 0, 0, 0x1000, 4, 1, 0x33333333U, 0x44444444U);
    /* pos1: source value unchanged -> no candidate. */
    arena_add(oa, 0, 1, 0x1001, 4, 1, 0x55555555U, 0x66666666U);
    arena_add(ca, 0, 1, 0x1001, 4, 1, 0x55555555U, 0x66666666U);
    /* pos2: sequence correspondence broken (PC differs) -> skipped. */
    arena_add(oa, 0, 2, 0x1002, 4, 1, 0xAAAAAAAAU, 0xBBBBBBBBU);
    arena_add(ca, 0, 2, 0x1099, 4, 1, 0xCCCCCCCCU, 0xDDDDDDDDU);
    /* pos3: replacement would not change bytes (counterpart == source orig). */
    const uint32_t NOOP_V = 0xAABBCCDDU;
    arena_add(oa, 0, 3, 0x1003, 4, 1, NOOP_V, NOOP_V);
    arena_add(ca, 0, 3, 0x1003, 4, 1, 0x11223344U, NOOP_V);
    store_le(orig + 0, NOOP_V, 4);
    store_le(colored + 0, 0x11223344U, 4);
    /* pos4: valid w16 attribution at offset 16. */
    const uint16_t GOOD_V = 0x1234U, GOOD_VP = 0x5678U, GOOD_K = 0xABCDU;
    arena_add(oa, 0, 4, 0x1004, 2, 1, GOOD_V, GOOD_K);
    arena_add(ca, 0, 4, 0x1004, 2, 1, GOOD_VP, GOOD_K);
    store_le(orig + 16, GOOD_V, 2);
    store_le(colored + 16, GOOD_VP, 2);

    color_queue_t* q = NULL;
    color_result_t r = color_extract_candidates(orig, N, oa, ca, colored, N, &q);
    TASK_CHECK(r == COLOR_OK);
    TASK_CHECK(q != NULL && color_queue_count(q) == 1U);
    color_cand_info_t info;
    TASK_CHECK(color_queue_info(q, 0, &info));
    TASK_CHECK(info.width == 2U && info.offset == 16U && info.endian == 0U);

    color_queue_destroy(q);
    free(oa);
    free(ca);
    return 0;
}

static int tc_color_budget_interrupt(void) {
    color_stats_t st13, st6;
    color_result_t r13 = COLOR_OK, r6 = COLOR_OK;
    unsigned calls13 = 0, calls6 = 0;

    color_queue_t* q13 = run_canonical_session(13U, &st13, &r13, &calls13);
    TASK_CHECK(r13 == COLOR_OK);
    TASK_CHECK(q13 != NULL);
    TASK_CHECK(st13.executions == 13U); /* original counts; no extra probe */
    TASK_CHECK(calls13 == 13U);       /* callback invoked once per execution */
    TASK_CHECK(st13.budget == 13U);
    TASK_CHECK(st13.budget_exhausted);
    TASK_CHECK(st13.intervals_accepted == 2U);
    TASK_CHECK(st13.intervals_rejected == 10U);
    TASK_CHECK(color_queue_count(q13) == 1U);
    color_cand_info_t info;
    TASK_CHECK(color_queue_info(q13, 0, &info));
    TASK_CHECK(info.offset == 8U && info.width == 4U && info.endian == 0U);
    COLOR_DEMO("budget_interrupted budget=13 execs=%llu/13 probes=%u accepted=%llu "
               "using last accepted version (off=8 candidate only)",
               (unsigned long long)st13.executions, calls13,
               (unsigned long long)st13.intervals_accepted);
    color_queue_destroy(q13);

    color_queue_t* q6 = run_canonical_session(6U, &st6, &r6, &calls6);
    TASK_CHECK(r6 == COLOR_OK);
    TASK_CHECK(q6 != NULL);
    TASK_CHECK(st6.executions == 6U);
    TASK_CHECK(calls6 == 6U);
    TASK_CHECK(st6.budget_exhausted);
    TASK_CHECK(st6.intervals_accepted == 0U);
    TASK_CHECK(color_queue_count(q6) == 0U); /* no accepted coloring -> no candidates */
    color_queue_destroy(q6);

    /* The hard cap cannot be exceeded through configuration. */
    color_config_t cfg;
    color_config_default(&cfg);
    cfg.max_executions = 999U;
    color_result_t err = COLOR_OK;
    color_session_t* s = color_session_create(&cfg, NULL, &err);
    TASK_CHECK(s != NULL);
    TASK_CHECK(color_session_stats(s)->budget == HF_COLOR_SESSION_MAX_EXECS);
    color_session_destroy(s);
    return 0;
}

static int exec_overflow_4097(void* ctx, const uint8_t* data, size_t len) {
    (void)ctx;
    (void)data;
    (void)len;
    for (unsigned i = 0; i < HF_COLOR_RECS_PER_SLOT + 1U; i++) {
        hfuzz_trace_cmp1(0x0000000100020000ULL, (uint8_t)i, (uint8_t)(i + 1U));
    }
    return COLOR_EXEC_OK;
}

static int exec_crash(void* ctx, const uint8_t* data, size_t len) {
    (void)ctx;
    (void)data;
    (void)len;
    return COLOR_EXEC_CRASH;
}

static int exec_timeout(void* ctx, const uint8_t* data, size_t len) {
    (void)ctx;
    (void)data;
    (void)len;
    return COLOR_EXEC_TIMEOUT;
}

static void* tc_unbound_exec_worker(void* arg) {
    (void)arg;
    __sanitizer_cov_trace_cmp8(0x0102030405060708ULL, 0x0807060504030201ULL);
    return NULL;
}

static int exec_unbound_thread(void* ctx, const uint8_t* data, size_t len) {
    (void)ctx;
    (void)data;
    (void)len;
    pthread_t t;
    if (pthread_create(&t, NULL, tc_unbound_exec_worker, NULL) == 0) {
        pthread_join(t, NULL);
    }
    return COLOR_EXEC_OK;
}

static color_result_t run_fatal_case(color_exec_fn exec, color_result_t want) {
    hf_color_traceReset();
    color_config_t cfg;
    color_config_default(&cfg);
    color_result_t cerr = COLOR_OK;
    color_session_t* s = color_session_create(&cfg, NULL, &cerr);
    if (s == NULL) {
        return cerr;
    }
    color_result_t r = color_session_run(s, CANON_SEED, CANON_LEN, exec, NULL);
    color_queue_t* q = color_session_take_queue(s);
    TASK_CHECK(q == NULL); /* incomplete probe must not produce candidates */
    const color_stats_t* st = color_session_stats(s);
    TASK_CHECK(st->fatal == want);
    TASK_CHECK(st->executions == 1U); /* fails on the original round */
    color_session_destroy(s);
    return r;
}

static int tc_color_fatal_rounds(void) {
    TASK_CHECK(run_fatal_case(exec_overflow_4097, COLOR_ERR_ROUND_OVERFLOW) ==
               COLOR_ERR_ROUND_OVERFLOW);
    TASK_CHECK(run_fatal_case(exec_crash, COLOR_ERR_EXEC_ABNORMAL) ==
               COLOR_ERR_EXEC_ABNORMAL);
    TASK_CHECK(run_fatal_case(exec_timeout, COLOR_ERR_EXEC_TIMEOUT) ==
               COLOR_ERR_EXEC_TIMEOUT);
    TASK_CHECK(run_fatal_case(exec_unbound_thread, COLOR_ERR_ROUND_UNBOUND) ==
               COLOR_ERR_ROUND_UNBOUND);
    COLOR_DEMO("fatal_rounds overflow/crash/timeout/unbound-thread each cancel "
               "the session with zero candidates");
    return 0;
}

/* ------------------------------------------------------------------ */
/* candidates group                                                    */
/* ------------------------------------------------------------------ */

static int tc_candidates_cap_and_dedup(void) {
    const size_t N = 1200;
    uint8_t* orig = (uint8_t*)malloc(N);
    uint8_t* colored = (uint8_t*)malloc(N);
    TASK_CHECK(orig != NULL && colored != NULL);
    memset(orig, 0x01, N);   /* width-1 source operand value 0x01 at every offset */
    memset(colored, 0x03, N); /* colored source operand 0x03 at every position */

    hf_color_arena_t* oa = make_test_arena();
    hf_color_arena_t* ca = make_test_arena();
    TASK_CHECK(oa != NULL && ca != NULL);
    arena_add(oa, 0, 0, 0x2000, 1, 1, 0x01U, 0x02U); /* counterpart unchanged = 0x02 */
    arena_add(ca, 0, 0, 0x2000, 1, 1, 0x03U, 0x02U);

    color_queue_t* q = NULL;
    color_result_t r = color_extract_candidates(orig, N, oa, ca, colored, N, &q);
    TASK_CHECK(r == COLOR_OK);
    TASK_CHECK(q != NULL);
    TASK_CHECK(color_queue_count(q) == HF_COLOR_CANDIDATE_MAX);
    TASK_CHECK(color_queue_truncated(q));
    const color_stats_t* st = color_queue_stats(q);
    TASK_CHECK(st->unique_candidates == N); /* LE+BE descriptors collapse by final bytes */
    TASK_CHECK(st->truncated);

    color_cand_info_t i0, iLast;
    TASK_CHECK(color_queue_info(q, 0, &i0));
    TASK_CHECK(i0.width == 1U && i0.endian == 0U && i0.offset == 0U);
    TASK_CHECK(color_queue_info(q, HF_COLOR_CANDIDATE_MAX - 1U, &iLast));
    TASK_CHECK(iLast.offset == HF_COLOR_CANDIDATE_MAX - 1U);

    uint8_t mat[1200];
    TASK_CHECK(color_queue_materialize(q, 0, mat, sizeof(mat)) == N);
    TASK_CHECK(mat[0] == 0x02U && mat[1] == 0x01U && mat[N - 1] == 0x01U);
    TASK_CHECK(color_queue_materialize(q, 1023, mat, sizeof(mat)) == N);
    TASK_CHECK(mat[1023] == 0x02U && mat[0] == 0x01U);
    TASK_CHECK(color_queue_materialize(q, 1024, mat, sizeof(mat)) == 0);
    TASK_CHECK(color_queue_materialize(q, 0, mat, 16) == 0); /* capacity too small */

    COLOR_DEMO("candidate_cap unique=1200 kept=1024 truncated=yes (report flag set)");

    color_queue_destroy(q);
    free(oa);
    free(ca);
    free(orig);
    free(colored);
    return 0;
}

static int tc_candidates_canonical_queue(void) {
    color_stats_t st;
    color_result_t r;
    color_queue_t* q = run_canonical_session(0U, &st, &r, NULL);
    TASK_CHECK(r == COLOR_OK);
    TASK_CHECK(q != NULL);
    TASK_CHECK(color_queue_count(q) == 4U);
    TASK_CHECK(!color_queue_truncated(q));
    TASK_CHECK(st.executions == 14U); /* original + 13 recursion probes */
    TASK_CHECK(st.coloring_attempts == 13U);
    TASK_CHECK(st.intervals_accepted == 3U);
    TASK_CHECK(st.intervals_rejected == 10U);
    TASK_CHECK(st.colored_bytes == 28U); /* offsets 4..31 */

    static const struct {
        uint32_t pos;
        uint8_t endian, width;
        size_t off;
        uint8_t repl[8];
        size_t repl_len;
    } expect[4] = {
        {1, 0 /*LE*/, 4, 8, {0xef, 0xbe, 0xad, 0xde}, 4},
        {2, 1 /*BE*/, 4, 16, {0xca, 0xfe, 0xba, 0xbe}, 4},
        {3, 0 /*LE*/, 2, 20, {0xcd, 0xab}, 2},
        {4, 0 /*LE*/, 8, 24, {0xdd, 0xdd, 0xcc, 0xcc, 0xbb, 0xbb, 0xaa, 0xaa}, 8},
    };

    for (uint32_t i = 0; i < 4; i++) {
        color_cand_info_t info;
        TASK_CHECK(color_queue_info(q, i, &info));
        TASK_CHECK(info.slot == 0U);
        TASK_CHECK(info.position == expect[i].pos);
        TASK_CHECK(info.side == 0U); /* left-first */
        TASK_CHECK(info.endian == expect[i].endian);
        TASK_CHECK(info.width == expect[i].width);
        TASK_CHECK(info.offset == expect[i].off);

        uint8_t mat[CANON_LEN];
        memset(mat, 0xAA, sizeof(mat)); /* dirty destination must be fully rebuilt */
        TASK_CHECK(color_queue_materialize(q, i, mat, sizeof(mat)) == CANON_LEN);
        TASK_CHECK(memcmp(mat, CANON_SEED, expect[i].off) == 0);
        TASK_CHECK(memcmp(mat + expect[i].off + expect[i].repl_len,
                          CANON_SEED + expect[i].off + expect[i].repl_len,
                          CANON_LEN - expect[i].off - expect[i].repl_len) == 0);
        TASK_CHECK(memcmp(mat + expect[i].off, expect[i].repl, expect[i].repl_len) == 0);
    }

    /* Repeated materialization of the same candidate is stable and never
     * builds on a previous candidate. */
    uint8_t a[CANON_LEN], b[CANON_LEN];
    TASK_CHECK(color_queue_materialize(q, 0, a, sizeof(a)) == CANON_LEN);
    TASK_CHECK(color_queue_materialize(q, 0, b, sizeof(b)) == CANON_LEN);
    TASK_CHECK(memcmp(a, b, CANON_LEN) == 0);

    COLOR_DEMO("endian le@off8 repl=de ad be ef | be@off16 repl=ca fe ba be | "
               "le16@off20 | le64@off24; sorted slot,pos,left,LE,offset");

    color_queue_destroy(q);
    return 0;
}

static int tc_candidates_snapshot_ownership(void) {
    color_result_t r;
    color_queue_t* q = run_canonical_session(0U, NULL, &r, NULL);
    TASK_CHECK(r == COLOR_OK && q != NULL);
    size_t len = 0;
    const uint8_t* snap = color_queue_snapshot(q, &len);
    TASK_CHECK(snap != NULL && len == CANON_LEN);

    /* Materializing candidates must not mutate the held snapshot. */
    uint8_t snap_before[CANON_LEN];
    memcpy(snap_before, snap, CANON_LEN);
    uint8_t mat[CANON_LEN];
    for (uint32_t i = 0; i < color_queue_count(q); i++) {
        TASK_CHECK(color_queue_materialize(q, i, mat, sizeof(mat)) == CANON_LEN);
    }
    TASK_CHECK(memcmp(snap, snap_before, CANON_LEN) == 0);

    /* Destroying the queue frees its snapshot; no further use is attempted. */
    color_queue_destroy(q);
    return 0;
}

/* ------------------------------------------------------------------ */
/* integration group                                                   */
/* ------------------------------------------------------------------ */

static int tc_integration_two_real_hook_runs(void) {
    hf_color_traceReset();

    /* Run 1: original seed through the real target + real hooks. */
    hf_color_roundBegin();
    color_target_canonical(CANON_SEED, CANON_LEN);
    uint32_t m1 = hf_color_roundEnd();
    TASK_CHECK(m1 == HF_COLOR_ROUND_OK);
    hf_color_arena_t* ar = hf_color_arena_get();
    hf_color_rec_t orig[8];
    TASK_CHECK(ar->slots[0].count == 5U);
    memcpy(orig, ar->slots[0].recs, 5 * sizeof(hf_color_rec_t));

    /* Run 2: only the second 32-bit copy region (offsets 8..15) is
     * XOR-colored with the prescribed per-offset mask. */
    uint8_t colored[CANON_LEN];
    memcpy(colored, CANON_SEED, CANON_LEN);
    for (size_t off = 8; off < 16; off++) {
        colored[off] = CANON_SEED[off] ^ color_mask_byte(off);
    }
    hf_color_roundBegin();
    color_target_canonical(colored, CANON_LEN);
    uint32_t m2 = hf_color_roundEnd();
    TASK_CHECK(m2 == HF_COLOR_ROUND_OK);
    TASK_CHECK(ar->slots[0].count == 5U);
    hf_color_rec_t col[8];
    memcpy(col, ar->slots[0].recs, 5 * sizeof(hf_color_rec_t));

    /* Sequences correspond site-by-site; the off=8 operand (position 1)
     * changes while its constant counterpart stays fixed. */
    for (unsigned i = 0; i < 5; i++) {
        TASK_CHECK(orig[i].pc == col[i].pc);
        TASK_CHECK(orig[i].width == col[i].width);
        TASK_CHECK(orig[i].seq == col[i].seq);
        TASK_CHECK((orig[i].a == orig[i].b) == (col[i].a == col[i].b));
    }
    TASK_CHECK(orig[1].a == CANON_MAGIC);
    TASK_CHECK(col[1].a != CANON_MAGIC);
    TASK_CHECK(orig[1].b == CANON_K1 && col[1].b == CANON_K1);
    TASK_CHECK(orig[0].a == CANON_MAGIC && col[0].a == CANON_MAGIC); /* off0 untouched */

    demof("hook_two_executions",
           "original and colored target both ran through real trace_cmp hooks "
           "records=5/5 site_pc=0x%016" PRIxPTR " off8 operand "
           "0x%08" PRIx32 " -> 0x%08" PRIx32 " counterpart=0x%08" PRIx32 " unchanged",
           (uintptr_t)orig[1].pc, (uint32_t)orig[1].a, (uint32_t)col[1].a,
           (uint32_t)col[1].b);
    return 0;
}

static int tc_integration_full_chain_mangle(void) {
    color_stats_t st;
    color_result_t r;
    color_queue_t* q = run_canonical_session(0U, &st, &r, NULL);
    TASK_CHECK(r == COLOR_OK && q != NULL);
    TASK_CHECK(color_queue_count(q) == 4U);

    honggfuzz_t* h = (honggfuzz_t*)calloc(1, sizeof(*h));
    TASK_CHECK(h != NULL);
    h->color.enable          = true; /* explicit opt-in switch */
    h->color.maxExecs        = HF_COLOR_SESSION_MAX_EXECS;
    h->mutate.maxInputSz     = 8192U;
    h->timing.lastCovUpdate  = time(NULL);
    /* Production parent maps a zeroed cmp-feedback structure; the legacy
     * random mutators read it when their turn comes after queue drain. */
    fuzz_data_t* cmpfb = (fuzz_data_t*)calloc(1, sizeof(*cmpfb));
    TASK_CHECK(cmpfb != NULL);
    h->feedback.cmpFeedbackMap = cmpfb;

    uint8_t buf[8192];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, CANON_SEED, CANON_LEN);
    dynfile_t d;
    memset(&d, 0, sizeof(d));
    d.data = buf;
    d.size = CANON_LEN;

    run_t run;
    memset(&run, 0, sizeof(run));
    run.global          = h;
    run.dynfile         = &d;
    run.mutationsPerRun = 0; /* claim path must work even with no random budget */
    color_run_attach_queue(&run, q);

    /* Claim every candidate through the production mangle entry. Each call
     * must materialize one independent span replacement from the snapshot;
     * scribbling the run buffer between claims proves no cumulative edits. */
    for (uint32_t i = 0; i < color_queue_count(q); i++) {
        buf[0] ^= 0xFFU; /* corrupt the live buffer; claim rebuilds from snapshot */
        mangle_mangleContent(&run);
        TASK_CHECK(run.dynfile->size == CANON_LEN);
        TASK_CHECK(run.mutationTiers == 0U); /* no stacked random mutation */

        uint8_t expected[CANON_LEN];
        TASK_CHECK(color_queue_materialize(q, i, expected, sizeof(expected)) == CANON_LEN);
        TASK_CHECK(memcmp(buf, expected, CANON_LEN) == 0);
    }
    COLOR_DEMO("candidate_independence 4 claims via mangle_mangleContent: each "
               "candidate materialized alone from the original snapshot "
               "(scribble-before-claim verified)");

    /* Queue exhausted: the entry returns to the existing logic. With
     * mutationsPerRun=0 the established early return leaves the last
     * candidate intact. */
    mangle_mangleContent(&run);
    uint8_t last[CANON_LEN];
    TASK_CHECK(color_queue_materialize(q, 3, last, sizeof(last)) == CANON_LEN);
    TASK_CHECK(memcmp(buf, last, CANON_LEN) == 0);

    /* Probe/claim path never updates mutation reward counters. */
    for (unsigned t = 0; t < 4; t++) {
        TASK_CHECK(h->mutate.stats[t].tries == 0U);
        TASK_CHECK(h->mutate.stats[t].successes == 0U);
    }
    TASK_CHECK(h->io.dynfileqCnt == 0U); /* probes never enter the corpus */

    /* One real random mutation round after exhaustion exercises the legacy
     * mangle loop and its reward accounting. */
    h->timing.lastCovUpdate = time(NULL);
    run.mutationsPerRun = 1;
    mangle_mangleContent(&run);
    uint64_t total_tries = 0;
    for (unsigned t = 0; t < 4; t++) {
        total_tries += h->mutate.stats[t].tries;
    }
    TASK_CHECK(run.mutationTiers != 0U);
    TASK_CHECK(total_tries >= 1U);

    color_run_attach_queue(&run, NULL);
    color_queue_destroy(q);
    free(cmpfb);
    free(h);
    return 0;
}

static int tc_integration_seed_switch(void) {
    /* A second, distinct seed (same target layout, changed padding and
     * trailing fields) must produce a queue bound to its own snapshot;
     * offsets from the first seed are never carried over. */
    uint8_t seed_b[CANON_LEN];
    memcpy(seed_b, CANON_SEED, CANON_LEN);
    seed_b[4]  = 0x5A; /* changed padding byte */
    seed_b[5]  = 0xA5;
    store_le(seed_b + 20, 0x5678U, 2);
    store_le(seed_b + 24, 0x1122334455667788ULL, 8);

    hf_color_traceReset();
    color_config_t cfg;
    color_config_default(&cfg);
    color_result_t cerr = COLOR_OK;
    color_session_t* s = color_session_create(&cfg, NULL, &cerr);
    TASK_CHECK(s != NULL);
    struct canon_exec_ctx seed_ctx = {0};
    color_result_t r = color_session_run(
        s, seed_b, CANON_LEN, canon_exec, &seed_ctx);
    TASK_CHECK(r == COLOR_OK);
    TASK_CHECK(seed_ctx.calls == 14U); /* original + 13 bisection probes */
    color_queue_t* qb = color_session_take_queue(s);
    color_session_destroy(s);
    TASK_CHECK(qb != NULL && color_queue_count(qb) >= 1U);

    /* Find the off=8 attribution candidate in seed B's queue. */
    uint32_t idx8 = UINT32_MAX;
    for (uint32_t i = 0; i < color_queue_count(qb); i++) {
        color_cand_info_t info;
        if (color_queue_info(qb, i, &info) && info.offset == 8U && info.width == 4U) {
            idx8 = i;
            break;
        }
    }
    TASK_CHECK(idx8 != UINT32_MAX);

    uint8_t mat[CANON_LEN];
    TASK_CHECK(color_queue_materialize(qb, idx8, mat, sizeof(mat)) == CANON_LEN);
    uint8_t want8[4];
    store_le(want8, CANON_K1, 4);
    TASK_CHECK(memcmp(mat + 8, want8, 4) == 0);
    TASK_CHECK(mat[4] == 0x5A && mat[5] == 0xA5); /* seed B untouched bytes preserved */
    TASK_CHECK(mat[0] == CANON_SEED[0]);          /* off0 magic unchanged */

    /* The canonical queue's snapshot is independent (its padding is zero). */
    color_result_t ra = COLOR_OK;
    color_queue_t* qa = run_canonical_session(0U, NULL, &ra, NULL);
    TASK_CHECK(ra == COLOR_OK && qa != NULL);
    const uint8_t* snap_a = color_queue_snapshot(qa, NULL);
    TASK_CHECK(snap_a != NULL && snap_a[4] == 0x00);
    TASK_CHECK(seed_b[4] == 0x5A);

    /* Claiming seed B's queue through the mangle entry writes B-derived bytes. */
    honggfuzz_t* h = (honggfuzz_t*)calloc(1, sizeof(*h));
    TASK_CHECK(h != NULL);
    h->color.enable      = true;
    h->mutate.maxInputSz = 8192U;
    fuzz_data_t* cmpfb   = (fuzz_data_t*)calloc(1, sizeof(*cmpfb));
    h->feedback.cmpFeedbackMap = cmpfb;

    uint8_t buf[8192];
    memcpy(buf, seed_b, CANON_LEN);
    dynfile_t d;
    memset(&d, 0, sizeof(d));
    d.data = buf;
    d.size = CANON_LEN;
    run_t run;
    memset(&run, 0, sizeof(run));
    run.global          = h;
    run.dynfile         = &d;
    run.mutationsPerRun = 0;
    color_run_attach_queue(&run, qb);
    mangle_mangleContent(&run);
    uint8_t first[CANON_LEN];
    TASK_CHECK(color_queue_materialize(qb, 0, first, sizeof(first)) == CANON_LEN);
    TASK_CHECK(memcmp(buf, first, CANON_LEN) == 0);

    color_run_attach_queue(&run, NULL);
    color_queue_destroy(qb);
    color_queue_destroy(qa);
    free(cmpfb);
    free(h);

    COLOR_DEMO("seed_switch distinct seeds keep private snapshots; offsets are "
               "recomputed per session, no cross-seed offset reuse");
    return 0;
}

static int tc_integration_persistent_round_boundary(void) {
    hf_color_traceReset();

    /* Persistent target loop: one LLVMFuzzerTestOneInput() == one round,
     * and HonggfuzzRunOneInput() calls hf_color_roundBoundary() per input. */
    hf_color_roundBegin();
    color_target_canonical(CANON_SEED, CANON_LEN);
    TASK_CHECK(hf_color_arena_get()->slots[0].count == 5U);

    /* Simulate the boundary at the start of the next persistent input while
     * a color session has the arena armed. */
    hf_color_roundBoundary();
    TASK_CHECK(hf_color_arena_get()->round_id == 2U);
    TASK_CHECK(hf_color_arena_get()->slots[0].count == 0U);
    color_target_canonical(CANON_SEED, CANON_LEN);
    TASK_CHECK(hf_color_arena_get()->slots[0].count == 5U);

    uint32_t mask = hf_color_roundEnd();
    TASK_CHECK(mask == HF_COLOR_ROUND_OK);
    TASK_CHECK(hf_color_arena_get()->slots[0].count == 5U); /* no cross-round append */

    /* Boundary while unarmed is a no-op (normal fuzzing overhead path). */
    hf_color_roundBoundary();
    TASK_CHECK(hf_color_arena_get()->slots[0].count == 5U);

    COLOR_DEMO("persistent_round_boundary two inputs -> two independent "
               "5-record rounds via hf_color_roundBoundary()");
    return 0;
}

static int tc_integration_mode_off_legacy(void) {
    honggfuzz_t* h = (honggfuzz_t*)calloc(1, sizeof(*h));
    TASK_CHECK(h != NULL);
    h->mutate.maxInputSz = 4096U;
    /* h->color.enable stays false: the new path must be fully inert. */

    uint8_t buf[64];
    memcpy(buf, CANON_SEED, CANON_LEN);
    dynfile_t d;
    memset(&d, 0, sizeof(d));
    d.data = buf;
    d.size = CANON_LEN;
    run_t run;
    memset(&run, 0, sizeof(run));
    run.global          = h;
    run.dynfile         = &d;
    run.mutationsPerRun = 0;

    mangle_mangleContent(&run); /* legacy early return, input untouched */
    TASK_CHECK(memcmp(buf, CANON_SEED, CANON_LEN) == 0);

    /* Enabled switch but no attached queue: same legacy behavior. */
    h->color.enable = true;
    mangle_mangleContent(&run);
    TASK_CHECK(memcmp(buf, CANON_SEED, CANON_LEN) == 0);
    TASK_CHECK(color_mangleClaim(&run) == false);

    free(h);
    COLOR_DEMO("mode_off color disabled / queue absent: mangle_mangleContent "
               "follows the existing dictionary+random mutation flow");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case table (consumed by task_support/driver.c)                      */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    /* capture */
    {"capture", "hook_families_widths", tc_capture_hook_families},
    {"capture", "occurrence_sequence", tc_capture_occurrence_sequence},
    {"capture", "overflow_round_deprecated", tc_capture_overflow_round},
    {"capture", "thread_slots_independent", tc_capture_thread_slots},
    {"capture", "unbound_worker_invalidates", tc_capture_unbound_worker},
    {"capture", "slot_binding_rules", tc_capture_slot_binding_rules},

    /* color */
    {"color", "mask_formula", tc_color_mask_formula},
    {"color", "version_compatibility_gate", tc_color_version_gate},
    {"color", "extract_duplicate_fields", tc_color_extract_duplicate_fields},
    {"color", "extract_reject_rules", tc_color_extract_reject_rules},
    {"color", "budget_interrupt", tc_color_budget_interrupt},
    {"color", "fatal_rounds_cancel_session", tc_color_fatal_rounds},

    /* candidates */
    {"candidates", "cap_1024_and_dedup", tc_candidates_cap_and_dedup},
    {"candidates", "canonical_queue_order_and_bytes", tc_candidates_canonical_queue},
    {"candidates", "snapshot_ownership_independence", tc_candidates_snapshot_ownership},

    /* integration */
    {"integration", "two_real_hook_runs", tc_integration_two_real_hook_runs},
    {"integration", "full_chain_mangle_claim", tc_integration_full_chain_mangle},
    {"integration", "persistent_round_boundary", tc_integration_persistent_round_boundary},
    {"integration", "seed_switch_snapshot_isolation", tc_integration_seed_switch},
    {"integration", "mode_off_legacy_path", tc_integration_mode_off_legacy},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
