/*
 * tests/hash_audit.c - regression for the registration-gated read-only
 * uthash audit entry (src/hash_audit.h).
 *
 * Groups required by task_support/README.md:
 *   dual_index     : real objects carrying two indexes (two handles), both
 *                    added through the real HASH_ADD path and audited clean;
 *   rollback       : one index's normal expansion allocation fails once in a
 *                    controlled way; the other index and the post-rollback
 *                    member universe are verified, then resources are
 *                    restored and normal expansion continues;
 *   unknown_records: unknown table / bucket array / range / order reference /
 *                    bucket reference / reverse links / bucket number /
 *                    duplicates / set mismatch / budget, driven ONLY by
 *                    independent integer registrations and record doubles
 *                    through the same judgment core.
 *
 * The real table links are never modified to create faults.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

/* The rollback case needs the non-fatal OOM path, and HASH_DEBUG gives the
 * stock HASH_FSCK (unchanged) as an extra production cross-check of every
 * add/delete, including the rolled-back expansion. */
#define HASH_NONFATAL_OOM 1
#define HASH_DEBUG 1

/* Controlled allocation-failure injection for the rollback case. The
 * override is in place before uthash.h is pulled in by hash_audit.h. */
static int           g_inject_armed = 0;
static size_t        g_inject_size = 0;
static int           g_inject_hits = 0;
static int           g_oom_hooks = 0;
static void         *g_oom_obj = NULL;

static void *task_uthash_malloc(size_t sz) {
    if (g_inject_armed && sz == g_inject_size) {
        g_inject_armed = 0;          /* one-shot, then resources are restored */
        g_inject_hits++;
        return NULL;
    }
    return malloc(sz);
}
static void task_uthash_free(void *p, size_t sz) { (void)sz; free(p); }

#define uthash_malloc(sz) task_uthash_malloc(sz)
#define uthash_free(p, sz) task_uthash_free(p, sz)
#define uthash_nonfatal_oom(obj) do { g_oom_hooks++; g_oom_obj = (obj); } while (0)

#include "task_support/check.h"
#include "hash_audit.h"

/* ------------------------------------------------------------------ */
/* Small shared helpers                                                */
/* ------------------------------------------------------------------ */

static void ha_test_opts(ha_audit_opts_t *o,
                         ha_report_t *rep, size_t rep_cap,
                         unsigned long *acc, size_t acc_cap,
                         unsigned long *sb, size_t sb_cap,
                         unsigned long *so, size_t so_cap,
                         ha_key_t *ck, size_t ck_cap,
                         ha_result_t *res, unsigned long budget) {
    memset(o, 0, sizeof(*o));
    o->reports = rep;
    o->report_cap = rep_cap;
    o->budget = budget;
    o->accessed = acc;
    o->accessed_cap = acc_cap;
    o->seen_bucket = sb;
    o->seen_bucket_cap = sb_cap;
    o->seen_order = so;
    o->seen_order_cap = so_cap;
    o->chain_keys = ck;
    o->chain_keys_cap = ck_cap;
    o->result = res;
    memset(res, 0, sizeof(*res));
}

static const ha_report_t *ha_find_fault(const ha_report_t *r, size_t n,
                                        int fault) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (r[i].fault == fault) return &r[i];
    return NULL;
}

static size_t ha_count_fault(const ha_report_t *r, size_t n, int fault) {
    size_t i, c = 0;
    for (i = 0; i < n; ++i)
        if (r[i].fault == fault) ++c;
    return c;
}

/* Every business serial 1..expect_n must appear exactly twice in the access
 * log (one permitted visit per chain family), and no out-of-range value may
 * ever have been granted. */
static int ha_access_twice_exact(const unsigned long *acc, size_t n,
                                  unsigned long expect_n) {
    unsigned long *freq;
    size_t i;
    int ok = 1;
    freq = (unsigned long *)calloc(expect_n + 1U, sizeof(*freq));
    if (freq == NULL) return 0;
    for (i = 0; i < n; ++i) {
        if (acc[i] == HA_BIZ_UNKNOWN || acc[i] == 0UL || acc[i] > expect_n) {
            ok = 0;
            break;
        }
        freq[acc[i]]++;
    }
    if (ok)
        for (i = 1; i <= expect_n; ++i)
            if (freq[i] != 2UL) { ok = 0; break; }
    free(freq);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Real production objects: one business object, two indexes          */
/* ------------------------------------------------------------------ */

#define REAL_N 260

struct audit_obj {
    unsigned id;
    UT_hash_handle hh_idx0;   /* index 0 handle */
    UT_hash_handle hh_idx1;   /* index 1 handle */
};

static void real_fill_registry(ha_registry_t *reg, unsigned index,
                               ha_member_t *members, size_t n,
                               struct audit_obj *objs, int which) {
    size_t i;
    memset(reg, 0, sizeof(*reg));
    for (i = 0; i < n; ++i) {
        members[i].business = (unsigned long)(i + 1); /* business serial */
        members[i].object = &objs[i];                 /* order identity   */
        members[i].hh = (which == 0) ? &objs[i].hh_idx0
                                     : &objs[i].hh_idx1; /* bucket id */
    }
    reg->index = index;
    reg->members = members;
    reg->member_count = n;
    if (which == 0) reg->table = objs[0].hh_idx0.tbl;
    else            reg->table = objs[0].hh_idx1.tbl;
    reg->buckets = reg->table->buckets;
    reg->num_buckets = reg->table->num_buckets;
    reg->bucket_capacity = reg->num_buckets; /* applied allocation size */
}

/* group dual_index -------------------------------------------------- */

static int case_dual_index(void) {
    static struct audit_obj objs[REAL_N];
    static ha_member_t members0[REAL_N], members1[REAL_N];
    static ha_report_t reports[256];
    static unsigned long accessed[REAL_N * 4 + 32];
    static unsigned long seen_b[REAL_N + 8], seen_o[REAL_N + 8];
    static ha_key_t chain_keys[REAL_N + 8];

    ha_registry_t reg0, reg1;
    ha_audit_opts_t opts;
    ha_result_t res;
    struct audit_obj *head0 = NULL, *head1 = NULL;
    size_t i;
    int n0, n1;

    memset(objs, 0, sizeof(objs));
    g_inject_armed = 0;
    g_inject_hits = 0;
    g_oom_hooks = 0;

    /* Real addition path: the same objects enter both indexes, which each
     * perform their own normal bucket expansions. */
    for (i = 0; i < REAL_N; ++i) {
        objs[i].id = (unsigned)i;
        HASH_ADD(hh_idx0, head0, id, sizeof(objs[i].id), &objs[i]);
        HASH_ADD(hh_idx1, head1, id, sizeof(objs[i].id), &objs[i]);
    }
    TASK_CHECK(HASH_CNT(hh_idx0, head0) == REAL_N);
    TASK_CHECK(HASH_CNT(hh_idx1, head1) == REAL_N);
    TASK_CHECK(head0->hh_idx0.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);
    TASK_CHECK(head1->hh_idx1.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);

    real_fill_registry(&reg0, 0, members0, REAL_N, objs, 0);
    real_fill_registry(&reg1, 1, members1, REAL_N, objs, 1);

    /* The two identity indexes are separate authorizations: a legal handle
     * of the sibling index, or a guessable offset to it, is unknown here. */
    TASK_CHECK(ha_registry_lookup_handle(&reg0,
                    (ha_key_t)&objs[0].hh_idx1) == NULL);
    TASK_CHECK(ha_registry_lookup_handle(&reg1,
                    (ha_key_t)&objs[0].hh_idx0) == NULL);
    TASK_CHECK(ha_registry_lookup_handle(&reg0,
                    (ha_key_t)((const char *)&objs[0] +
                               offsetof(struct audit_obj, hh_idx1))) == NULL);
    TASK_CHECK(ha_registry_lookup_object(&reg0,
                    (ha_key_t)&objs[0]) == &members0[0]);
    TASK_CHECK(ha_registry_lookup_object(&reg1,
                    (ha_key_t)&objs[0]) == &members1[0]);
    /* An arbitrary unknown value is only a comparison key. */
    TASK_CHECK(ha_registry_lookup_handle(&reg0, (ha_key_t)0x0123456789abcdefUL)
               == NULL);

    /* Audit index 0. */
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    n0 = ha_audit_run(&reg0, head0, &head0->hh_idx0, &opts);
    TASK_CHECK(n0 == 0);
    TASK_CHECK(res.complete == 1);
    TASK_CHECK(res.anchors_ok == 1);
    TASK_CHECK(res.buckets_complete == 1);
    TASK_CHECK(res.order_complete == 1);
    TASK_CHECK(res.set_match == 1);
    TASK_CHECK(res.budget_stopped == 0);
    TASK_CHECK(res.reads == 2UL * REAL_N);
    TASK_CHECK(res.grants == 2UL + 2UL * REAL_N);
    TASK_CHECK(res.accessed_n == 2UL * REAL_N);
    TASK_CHECK(ha_access_twice_exact(accessed, res.accessed_n, REAL_N));

    /* Audit index 1 with the same scratch storage (counts restart). */
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    n1 = ha_audit_run(&reg1, head1, &head1->hh_idx1, &opts);
    TASK_CHECK(n1 == 0);
    TASK_CHECK(res.complete == 1);
    TASK_CHECK(res.reads == 2UL * REAL_N);
    TASK_CHECK(ha_access_twice_exact(accessed, res.accessed_n, REAL_N));

    /* Real production lookup confirms every member of both indexes. */
    for (i = 0; i < REAL_N; ++i) {
        unsigned key = objs[i].id;
        struct audit_obj *f0 = NULL, *f1 = NULL;
        HASH_FIND(hh_idx0, head0, &key, sizeof(key), f0);
        HASH_FIND(hh_idx1, head1, &key, sizeof(key), f1);
        TASK_CHECK(f0 == &objs[i]);
        TASK_CHECK(f1 == &objs[i]);
    }
    return 0;
}

/* group rollback ----------------------------------------------------- */

#define ROLL_N 260

static int case_rollback(void) {
    static struct audit_obj objs[ROLL_N];
    static ha_member_t members_a[ROLL_N], members_b[ROLL_N];
    static ha_report_t reports[256];
    static unsigned long accessed[ROLL_N * 4 + 32];
    static unsigned long seen_b[ROLL_N + 8], seen_o[ROLL_N + 8];
    static ha_key_t chain_keys[ROLL_N + 8];

    ha_registry_t reg_a, reg_b;
    ha_audit_opts_t opts;
    ha_result_t res;
    struct audit_obj *head_a = NULL, *head_b = NULL;
    size_t i;
    int failed = -1;
    int na, nb, na2;

    memset(objs, 0, sizeof(objs));

    /* First build the sibling index completely with the normal allocator;
     * the controlled failure is aimed only at index A's first expansion. */
    for (i = 0; i < ROLL_N; ++i) {
        objs[i].id = (unsigned)i;
        HASH_ADD(hh_idx1, head_b, id, sizeof(objs[i].id), &objs[i]);
    }
    TASK_CHECK(HASH_CNT(hh_idx1, head_b) == ROLL_N);
    TASK_CHECK(head_b->hh_idx1.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);

    g_inject_size = sizeof(UT_hash_bucket) * HASH_INITIAL_NUM_BUCKETS * 2U;
    g_inject_armed = 1;
    g_inject_hits = 0;
    g_oom_hooks = 0;
    g_oom_obj = NULL;

    for (i = 0; i < ROLL_N; ++i) {
        objs[i].id = (unsigned)i;
        HASH_ADD(hh_idx0, head_a, id, sizeof(objs[i].id), &objs[i]);
        if (g_oom_hooks != 0) { failed = (int)i; break; }
    }

    TASK_CHECK(failed >= 0);
    TASK_CHECK(g_inject_hits == 1);          /* exactly one failed apply */
    TASK_CHECK(g_inject_armed == 0);         /* one-shot consumed         */
    TASK_CHECK(g_oom_obj == &objs[failed]);
    TASK_CHECK(HASH_CNT(hh_idx0, head_a) == (unsigned)failed);
    TASK_CHECK(head_a->hh_idx0.tbl->num_buckets == HASH_INITIAL_NUM_BUCKETS);
    TASK_CHECK(head_a->hh_idx0.tbl->buckets != NULL);

    /* Production result of the rollback: members before the trigger are
     * present, the trigger object itself was rolled back. */
    for (i = 0; i < (size_t)failed; ++i) {
        unsigned key = (unsigned)i;
        struct audit_obj *f = NULL;
        HASH_FIND(hh_idx0, head_a, &key, sizeof(key), f);
        TASK_CHECK(f == &objs[i]);
    }
    {
        unsigned key = (unsigned)failed;
        struct audit_obj *f = NULL;
        HASH_FIND(hh_idx0, head_a, &key, sizeof(key), f);
        TASK_CHECK(f == NULL);
    }

    /* The other index is unaffected and still has its full member set. */
    TASK_CHECK(HASH_CNT(hh_idx1, head_b) == ROLL_N);
    for (i = 0; i < ROLL_N; ++i) {
        unsigned key = objs[i].id;
        struct audit_obj *f = NULL;
        HASH_FIND(hh_idx1, head_b, &key, sizeof(key), f);
        TASK_CHECK(f == &objs[i]);
    }

    /* Audit index A against the trusted registration of the post-rollback
     * universe (the failed trigger is not a registered member yet). */
    real_fill_registry(&reg_a, 0, members_a, (size_t)failed, objs, 0);
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    na = ha_audit_run(&reg_a, head_a, &head_a->hh_idx0, &opts);
    TASK_CHECK(na == 0);
    TASK_CHECK(res.complete == 1);
    TASK_CHECK(res.reads == 2UL * (unsigned long)failed);
    TASK_CHECK(ha_access_twice_exact(accessed, res.accessed_n,
                                     (unsigned long)failed));

    /* Audit the untouched sibling index with its full registered universe. */
    real_fill_registry(&reg_b, 1, members_b, ROLL_N, objs, 1);
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    nb = ha_audit_run(&reg_b, head_b, &head_b->hh_idx1, &opts);
    TASK_CHECK(nb == 0);
    TASK_CHECK(res.complete == 1);
    TASK_CHECK(res.reads == 2UL * ROLL_N);
    TASK_CHECK(ha_access_twice_exact(accessed, res.accessed_n, ROLL_N));

    /* Restore resources and continue: re-add the rolled-back object; the
     * normal expansion now succeeds, then finish the remaining members. */
    g_inject_armed = 0;
    g_inject_hits = 0;
    g_oom_hooks = 0;
    HASH_ADD(hh_idx0, head_a, id, sizeof(objs[failed].id), &objs[failed]);
    TASK_CHECK(HASH_CNT(hh_idx0, head_a) == (unsigned)(failed + 1));
    TASK_CHECK(head_a->hh_idx0.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);
    for (i = (size_t)failed + 1; i < ROLL_N; ++i) {
        HASH_ADD(hh_idx0, head_a, id, sizeof(objs[i].id), &objs[i]);
    }
    TASK_CHECK(HASH_CNT(hh_idx0, head_a) == ROLL_N);
    for (i = 0; i < ROLL_N; ++i) {
        unsigned key = objs[i].id;
        struct audit_obj *f = NULL;
        HASH_FIND(hh_idx0, head_a, &key, sizeof(key), f);
        TASK_CHECK(f == &objs[i]);
    }

    /* Re-register the final expanded index A and audit the full universe. */
    real_fill_registry(&reg_a, 0, members_a, ROLL_N, objs, 0);
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    na2 = ha_audit_run(&reg_a, head_a, &head_a->hh_idx0, &opts);
    TASK_CHECK(na2 == 0);
    TASK_CHECK(res.complete == 1);
    TASK_CHECK(res.reads == 2UL * ROLL_N);
    TASK_CHECK(ha_access_twice_exact(accessed, res.accessed_n, ROLL_N));

    /* The sibling table still audits clean after the whole episode. */
    ha_test_opts(&opts, reports, sizeof(reports) / sizeof(reports[0]),
                 accessed, sizeof(accessed) / sizeof(accessed[0]),
                 seen_b, sizeof(seen_b) / sizeof(seen_b[0]),
                 seen_o, sizeof(seen_o) / sizeof(seen_o[0]),
                 chain_keys, sizeof(chain_keys) / sizeof(chain_keys[0]),
                 &res, HA_BUDGET_UNLIMITED);
    nb = ha_audit_run(&reg_b, head_b, &head_b->hh_idx1, &opts);
    TASK_CHECK(nb == 0);
    TASK_CHECK(res.complete == 1);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Integer registration + record doubles driving the same judgment    */
/* ------------------------------------------------------------------ */

#define DBL_NB 4
#define DBL_K 6

typedef struct {
    ha_drecord_t rec[DBL_K];
    ha_key_t heads[DBL_NB];
    unsigned counts[DBL_NB];
    ha_key_t qlog[DBL_K * 8];
    ha_report_t rep[64];
    unsigned long acc[DBL_K * 4];
    unsigned long sb[DBL_K + 2], so[DBL_K + 2];
    ha_key_t ck[DBL_K + 2];
    ha_result_t res;
    ha_audit_opts_t opts;
    ha_dworld_t w;
} dbl_fix_t;

/* Build a fully consistent integer world. bkt[j] is the bucket of record j;
 * with DBL_NB=4 the hashv is set to the bucket so the mask check agrees. */
static void dbl_canonical(dbl_fix_t *f, unsigned index,
                           const unsigned *bkt, size_t k) {
    size_t j, b, q;
    memset(f, 0, sizeof(*f));
    for (j = 0; j < k; ++j) {
        f->rec[j].business = 100UL + (unsigned long)j;
        f->rec[j].object_key = 0x1000UL + (ha_key_t)j * 0x10UL;
        f->rec[j].handle_key = 0x2000UL + (ha_key_t)j * 0x10UL;
        f->rec[j].hashv = bkt[j];
    }
    for (j = 0; j < k; ++j) {
        f->rec[j].order_prev = (j == 0) ? HA_KEY_NULL
                                        : f->rec[j - 1].object_key;
        f->rec[j].order_next = (j + 1 < k) ? f->rec[j + 1].object_key
                                           : HA_KEY_NULL;
    }
    for (b = 0; b < DBL_NB; ++b) {
        size_t members[DBL_K], m = 0;
        for (j = 0; j < k; ++j)
            if (bkt[j] == b) members[m++] = j;
        f->heads[b] = (m != 0) ? f->rec[members[0]].handle_key : HA_KEY_NULL;
        f->counts[b] = (unsigned)m;
        for (q = 0; q < m; ++q) {
            j = members[q];
            f->rec[j].bucket_prev = (q == 0) ? HA_KEY_NULL
                                            : f->rec[members[q - 1]].handle_key;
            f->rec[j].bucket_next = (q + 1 < m)
                ? f->rec[members[q + 1]].handle_key : HA_KEY_NULL;
        }
    }
    f->w.index = index;
    f->w.records = f->rec;
    f->w.record_count = k;
    f->w.entry_object_key = f->rec[0].object_key;
    f->w.entry_handle_key = f->rec[0].handle_key;
    f->w.reg_table_key = 0x4000UL;
    f->w.live_table_key = 0x4000UL;
    f->w.reg_buckets_key = 0x4100UL;
    f->w.live_buckets_key = 0x4100UL;
    f->w.reg_num_buckets = DBL_NB;
    f->w.live_num_buckets = DBL_NB;
    f->w.bucket_capacity = DBL_NB;
    f->w.bucket_heads = f->heads;
    f->w.bucket_counts = f->counts;
    f->w.query_log = f->qlog;
    f->w.query_log_cap = sizeof(f->qlog) / sizeof(f->qlog[0]);
}

static int dbl_run(dbl_fix_t *f, unsigned long budget) {
    ha_test_opts(&f->opts, f->rep, sizeof(f->rep) / sizeof(f->rep[0]),
                 f->acc, sizeof(f->acc) / sizeof(f->acc[0]),
                 f->sb, sizeof(f->sb) / sizeof(f->sb[0]),
                 f->so, sizeof(f->so) / sizeof(f->so[0]),
                 f->ck, sizeof(f->ck) / sizeof(f->ck[0]),
                 &f->res, budget);
    return ha_audit_run_doubles(&f->w, &f->opts);
}

static int case_dbl_canonical_clean(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    int n;
    dbl_canonical(&f, 7, bkt, 3);
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 0);
    TASK_CHECK(f.res.complete == 1);
    TASK_CHECK(f.res.reads == 6UL);
    TASK_CHECK(f.res.accessed_n == 6UL);
    /* Each double was permitted and inspected exactly twice (two chains). */
    TASK_CHECK(f.rec[0].accesses == 2);
    TASK_CHECK(f.rec[1].accesses == 2);
    TASK_CHECK(f.rec[2].accesses == 2);
    return 0;
}

static int case_dbl_unknown_table(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *r;
    int n;
    dbl_canonical(&f, 3, bkt, 3);
    f.w.live_table_key = 0x9999UL; /* not the registered table */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_UNKNOWN_TABLE);
    TASK_CHECK(r->index == 3);
    TASK_CHECK(r->business == 100UL); /* entry member was confirmed */
    TASK_CHECK(r->bucket == HA_BUCKET_NA);
    TASK_CHECK(f.res.anchors_ok == 0);
    TASK_CHECK(f.res.complete == 0);
    /* No member record was read after the anchor rejection. */
    TASK_CHECK(f.rec[0].accesses == 0);
    TASK_CHECK(f.rec[1].accesses == 0);
    TASK_CHECK(f.rec[2].accesses == 0);
    return 0;
}

static int case_dbl_unknown_buckets(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *r;
    int n;
    dbl_canonical(&f, 4, bkt, 3);
    f.w.live_buckets_key = 0x9998UL; /* bucket array base unknown */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_UNKNOWN_BUCKETS);
    TASK_CHECK(r->index == 4);
    TASK_CHECK(r->business == 100UL);
    TASK_CHECK(r->bucket == HA_BUCKET_NA);
    TASK_CHECK(f.res.anchors_ok == 0);
    TASK_CHECK(f.rec[0].accesses == 0);
    return 0;
}

static int case_dbl_bucket_range(void) {
    dbl_fix_t f, f2;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *r;
    int n;

    /* live bucket count disagrees with the registered valid range and the
     * applied capacity: the engine must not extend its read. */
    dbl_canonical(&f, 5, bkt, 3);
    f.w.live_num_buckets = 8;
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_BUCKET_RANGE);
    TASK_CHECK(r->index == 5);
    TASK_CHECK(r->bucket == HA_BUCKET_NA);
    TASK_CHECK(f.res.anchors_ok == 0);
    TASK_CHECK(f.rec[0].accesses == 0);

    /* Registered range itself exceeds the applied allocation capacity. */
    dbl_canonical(&f2, 5, bkt, 3);
    f2.w.bucket_capacity = 2;
    n = dbl_run(&f2, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    TASK_CHECK(f2.rep[0].fault == HA_FAULT_BUCKET_RANGE);
    TASK_CHECK(f2.rec[0].accesses == 0);
    return 0;
}

static int case_dbl_unknown_order_ref(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *r;
    ha_key_t unknown = 0xDEADBEEFUL;
    int n;
    dbl_canonical(&f, 11, bkt, 3);
    f.rec[2].order_next = unknown; /* trailing order reference unknown */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_UNKNOWN_ORDER_REF);
    TASK_CHECK(r->index == 11);
    TASK_CHECK(r->business == HA_BIZ_UNKNOWN);
    TASK_CHECK(r->bucket == HA_BUCKET_NA);
    TASK_CHECK(f.res.buckets_complete == 1);
    TASK_CHECK(f.res.order_complete == 0);
    TASK_CHECK(f.res.complete == 0);
    /* The unknown value reached the resolver only as a comparison key. */
    TASK_CHECK(ha_find_fault(f.rep, (size_t)n, HA_FAULT_UNKNOWN_ORDER_REF) != NULL);
    {
        int seen_key = 0; size_t q;
        for (q = 0; q < f.w.query_log_n; ++q)
            if (f.w.query_log[q] == unknown) seen_key = 1;
        TASK_CHECK(seen_key == 1);
    }
    /* The three registered doubles were inspected twice; the unknown target
     * has no record and was never read. */
    TASK_CHECK(f.rec[0].accesses == 2);
    TASK_CHECK(f.rec[1].accesses == 2);
    TASK_CHECK(f.rec[2].accesses == 2);
    return 0;
}

static int case_dbl_unknown_bucket_ref(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *r;
    ha_key_t unknown = 0xCAFEBABEUL;
    int n;
    dbl_canonical(&f, 12, bkt, 3);
    f.rec[2].bucket_next = unknown; /* trailing bucket reference unknown */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_UNKNOWN_BUCKET_REF);
    TASK_CHECK(r->index == 12);
    TASK_CHECK(r->business == HA_BIZ_UNKNOWN);
    TASK_CHECK(r->bucket == 0U);
    TASK_CHECK(f.res.buckets_complete == 0);
    TASK_CHECK(f.res.order_complete == 1);
    {
        int seen_key = 0; size_t q;
        for (q = 0; q < f.w.query_log_n; ++q)
            if (f.w.query_log[q] == unknown) seen_key = 1;
        TASK_CHECK(seen_key == 1);
    }
    TASK_CHECK(f.rec[0].accesses == 2);
    TASK_CHECK(f.rec[1].accesses == 2);
    TASK_CHECK(f.rec[2].accesses == 2);
    return 0;
}

static int case_dbl_chain_judgments(void) {
    dbl_fix_t f;
    unsigned bkt[4] = {0, 1, 2, 3}; /* one member per bucket */
    const ha_report_t *ro, *rb, *bn, *bc;
    int n;

    dbl_canonical(&f, 13, bkt, 4);
    /* Corrupt the middle record's two reverse links and its bucket mapping. */
    f.rec[1].order_prev = f.rec[2].object_key;   /* order back-pointer */
    f.rec[1].bucket_prev = f.rec[0].handle_key;  /* bucket back-pointer */
    f.rec[1].hashv = 3U;                          /* maps to bucket 3, sits in 1 */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(n >= 3);
    ro = ha_find_fault(f.rep, (size_t)n, HA_FAULT_REVERSE_ORDER);
    rb = ha_find_fault(f.rep, (size_t)n, HA_FAULT_REVERSE_BUCKET);
    bn = ha_find_fault(f.rep, (size_t)n, HA_FAULT_BUCKET_NUMBER);
    TASK_CHECK(ro != NULL);
    TASK_CHECK(ro->business == 101UL);
    TASK_CHECK(ro->bucket == HA_BUCKET_NA);
    TASK_CHECK(rb != NULL);
    TASK_CHECK(rb->business == 101UL);
    TASK_CHECK(rb->bucket == 1U);
    TASK_CHECK(bn != NULL);
    TASK_CHECK(bn->business == 101UL);
    TASK_CHECK(bn->bucket == 1U);
    /* The walks and set comparison finished; the corruption is evidence,
     * not an early abort. */
    TASK_CHECK(f.res.complete == 1);
    TASK_CHECK(f.res.buckets_complete == 1);
    TASK_CHECK(f.res.order_complete == 1);
    TASK_CHECK(f.res.set_match == 1);
    TASK_CHECK(n == 3);

    /* Bucket metadata count disagrees with the counted chain length. */
    dbl_canonical(&f, 14, bkt, 4);
    f.counts[1] = 99U;
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    bc = ha_find_fault(f.rep, (size_t)n, HA_FAULT_BUCKET_COUNT);
    TASK_CHECK(bc != NULL);
    TASK_CHECK(bc->bucket == 1U);
    TASK_CHECK(bc->business == HA_BIZ_UNKNOWN);
    return 0;
}

static int case_dbl_duplicate(void) {
    dbl_fix_t f;
    unsigned bkt[3] = {0, 0, 0};
    const ha_report_t *d;
    int n;

    /* Two distinct identities registered under the same business serial in
     * the same bucket chain: a duplicate member. */
    dbl_canonical(&f, 15, bkt, 3);
    f.rec[2].business = 100UL;
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    d = ha_find_fault(f.rep, (size_t)n, HA_FAULT_DUPLICATE);
    TASK_CHECK(d != NULL);
    TASK_CHECK(d->business == 100UL);
    TASK_CHECK(d->bucket == 0U);
    TASK_CHECK(ha_count_fault(f.rep, (size_t)n, HA_FAULT_DUPLICATE) >= 1);

    /* A handle key repeated inside one chain (cycle) is caught and the walk
     * stops at the repeat instead of looping or dereferencing onward. */
    dbl_canonical(&f, 16, bkt, 2);
    f.rec[1].bucket_next = f.rec[0].handle_key; /* h0 -> h1 -> h0 */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(ha_count_fault(f.rep, (size_t)n, HA_FAULT_DUPLICATE) == 1);
    d = ha_find_fault(f.rep, (size_t)n, HA_FAULT_DUPLICATE);
    TASK_CHECK(d != NULL);
    TASK_CHECK(d->bucket == 0U);
    TASK_CHECK(f.res.buckets_complete == 0);
    return 0;
}

static int case_dbl_member_set(void) {
    dbl_fix_t f;
    unsigned bkt[4] = {0, 0, 0, 0};
    int n;

    /* Registered universe has a fourth member that neither chain confirms. */
    dbl_canonical(&f, 17, bkt, 3);
    f.rec[3].business = 199UL;
    f.rec[3].object_key = 0x1300UL;
    f.rec[3].handle_key = 0x2300UL;
    f.rec[3].order_prev = f.rec[3].order_next = HA_KEY_NULL;
    f.rec[3].bucket_prev = f.rec[3].bucket_next = HA_KEY_NULL;
    f.rec[3].hashv = 0U;
    f.w.record_count = 4;
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(ha_count_fault(f.rep, (size_t)n, HA_FAULT_MEMBER_SET) == 2);
    TASK_CHECK(ha_find_fault(f.rep, (size_t)n, HA_FAULT_MEMBER_SET) != NULL);
    {
        int has_199 = 0; size_t i;
        for (i = 0; i < (size_t)n; ++i)
            if (f.rep[i].fault == HA_FAULT_MEMBER_SET &&
                f.rep[i].business == 199UL) has_199 = 1;
        TASK_CHECK(has_199 == 1);
    }
    TASK_CHECK(f.res.set_match == 0);
    TASK_CHECK(f.rec[3].accesses == 0);

    /* Equal chain sizes but different id sets must still be detected:
     * bucket chain confirms {100,101,102}, order chain {100,101,103}. */
    dbl_canonical(&f, 18, bkt, 4);
    f.heads[0] = f.rec[0].handle_key;
    f.counts[0] = 3U;
    f.rec[2].bucket_next = HA_KEY_NULL;   /* bucket chain ends at rec2 */
    f.rec[3].bucket_prev = HA_KEY_NULL;   /* rec3 excluded from bucket chain */
    f.rec[1].order_next = f.rec[3].object_key;
    f.rec[3].order_prev = f.rec[1].object_key;
    f.rec[3].order_next = HA_KEY_NULL;   /* order chain ends at rec3 */
    n = dbl_run(&f, HA_BUDGET_UNLIMITED);
    TASK_CHECK(ha_count_fault(f.rep, (size_t)n, HA_FAULT_MEMBER_SET) == 4);
    {
        int has_102 = 0, has_103 = 0; size_t i;
        for (i = 0; i < (size_t)n; ++i) {
            if (f.rep[i].fault != HA_FAULT_MEMBER_SET) continue;
            if (f.rep[i].business == 102UL) has_102 = 1;
            if (f.rep[i].business == 103UL) has_103 = 1;
        }
        TASK_CHECK(has_102 == 1);
        TASK_CHECK(has_103 == 1);
    }
    return 0;
}

static int case_dbl_budget(void) {
    dbl_fix_t f;
    unsigned bkt[5] = {0, 0, 0, 0, 0};
    const ha_report_t *r;
    int n;
    dbl_canonical(&f, 19, bkt, 5);
    n = dbl_run(&f, 3UL); /* only three approved record reads */
    TASK_CHECK(n == 1);
    r = &f.rep[0];
    TASK_CHECK(r->fault == HA_FAULT_BUDGET);
    TASK_CHECK(r->index == 19);
    TASK_CHECK(r->bucket == 0U);
    TASK_CHECK(r->business == 103UL); /* 4th record, resolved but not read */
    TASK_CHECK(f.res.budget_stopped == 1);
    TASK_CHECK(f.res.reads == 3UL);
    TASK_CHECK(f.res.accessed_n == 3UL);
    TASK_CHECK(f.res.complete == 0);
    TASK_CHECK(f.acc[0] == 100UL);
    TASK_CHECK(f.acc[1] == 101UL);
    TASK_CHECK(f.acc[2] == 102UL);
    /* Records beyond the budget were never inspected. */
    TASK_CHECK(f.rec[0].accesses == 1);
    TASK_CHECK(f.rec[1].accesses == 1);
    TASK_CHECK(f.rec[2].accesses == 1);
    TASK_CHECK(f.rec[3].accesses == 0);
    TASK_CHECK(f.rec[4].accesses == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration consumed by task_support/driver.c                      */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"dual_index",      "same_object_two_indexes_audit", case_dual_index},
    {"rollback",        "expansion_oom_controlled_rollback", case_rollback},
    {"unknown_records", "double_canonical_clean",        case_dbl_canonical_clean},
    {"unknown_records", "unknown_table",                  case_dbl_unknown_table},
    {"unknown_records", "unknown_buckets",                case_dbl_unknown_buckets},
    {"unknown_records", "bucket_range_vs_capacity",      case_dbl_bucket_range},
    {"unknown_records", "unknown_order_reference",       case_dbl_unknown_order_ref},
    {"unknown_records", "unknown_bucket_reference",       case_dbl_unknown_bucket_ref},
    {"unknown_records", "reverse_links_and_bucket_no",   case_dbl_chain_judgments},
    {"unknown_records", "duplicate_members_and_cycle",   case_dbl_duplicate},
    {"unknown_records", "member_set_mismatch_by_id",     case_dbl_member_set},
    {"unknown_records", "budget_stops_and_reports",      case_dbl_budget},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
