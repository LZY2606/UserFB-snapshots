/*
 * tests/hash_audit.c - regression for the registration-gated uthash audit.
 *
 * Registered with task_support/driver.c via task_cases/task_case_count.
 *
 * Coverage (groups required by task_support/README.md):
 *   dual_index     - real HASH_ADD build of one business object with two
 *                    UT_hash_handle fields into two independent indexes; the
 *                    new read-only entry audits both through per-index trusted
 *                    registrations, and the permitted-access logs prove that
 *                    only the exact registered handle of each index is read.
 *   rollback       - only index A's normal bucket expansion allocation is
 *                    made to fail in a controlled way (HASH_NONFATAL_OOM);
 *                    index B and the rolled-back member set of A are verified
 *                    through the audit and through the real find/iterate path;
 *                    after the failure is lifted, A expands normally again.
 *   unknown_records- diagnostic classes (unknown table/bucket array/entry/
 *                    order reference/bucket reference, reverse link, bucket
 *                    index, duplicate, set mismatch, budget) are driven with
 *                    independent integer registrations and record doubles
 *                    through the SAME hash_audit_run judgment; every permitted
 *                    access is logged to prove unknown references are never
 *                    dereferenced. No real table links are modified.
 *
 * The allocator hooks below route every uthash allocation through a
 * controllable wrapper; the audit engine's own scratch uses plain malloc.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

/* ---- controlled uthash allocator (must be configured before uthash.h) ---- */
typedef struct ha_alloc_ctl {
    int armed;                 /* one-shot injection armed */
    size_t fail_size;          /* allocation size that must fail */
    int fired;                 /* number of injected failures */
    int oom_events;            /* uthash_nonfatal_oom callbacks */
    unsigned long total_allocs;
    unsigned long total_frees;
} ha_alloc_ctl_t;

static ha_alloc_ctl_t g_ha_ctl;

static void *ha_test_malloc(size_t sz)
{
    g_ha_ctl.total_allocs++;
    if (g_ha_ctl.armed && sz == g_ha_ctl.fail_size) {
        g_ha_ctl.armed = 0;
        g_ha_ctl.fired++;
        return NULL; /* controlled expansion allocation failure */
    }
    return malloc(sz);
}

static void ha_test_free(void *p, size_t sz)
{
    (void)sz;
    g_ha_ctl.total_frees++;
    free(p);
}

static void ha_test_oom(void *obj)
{
    (void)obj;
    g_ha_ctl.oom_events++;
}

#define HASH_NONFATAL_OOM 1
#define HASH_DEBUG 1 /* keep the old HASH_FSCK active on the real add paths */
#define uthash_malloc(sz) ha_test_malloc(sz)
#define uthash_free(p, sz) ha_test_free(p, sz)
#define uthash_nonfatal_oom(obj) ha_test_oom(obj)

#include "task_support/check.h"
#include "hash_audit.h"
#include "hash_audit_uthash.h"

/* ---- shared business object: same object, two handles, two indexes ---- */
typedef struct ha_biz {
    unsigned seq;       /* business sequence number (report identity) */
    int key_a;          /* key for index 0 (handle hh_a) */
    int key_b;          /* key for index 1 (handle hh_b) */
    UT_hash_handle hh_a;
    UT_hash_handle hh_b;
} ha_biz_t;

static unsigned ha_int_hash(int k)
{
    unsigned h = 0;
    HASH_JEN(&k, (unsigned)sizeof(k), h);
    return h;
}

/* Find an integer key whose JEN hash maps to `bucket` under `nb` buckets. */
static int ha_collision_key(int start, unsigned nb, unsigned bucket)
{
    long k;
    for (k = start; k < start + 4000000L; ++k) {
        int kk = (int)k;
        if ((ha_int_hash(kk) & (nb - 1u)) == bucket) {
            return kk;
        }
    }
    return start;
}

static void ha_fill_member(ha_uthash_member_t *m, ha_biz_t *o,
                           unsigned index_id)
{
    memset(m, 0, sizeof(*m));
    m->object_key = (uintptr_t)(void *)o;
    m->business_seq = o->seq;
    m->readable = 1;
    m->object = o;
    if (index_id == 0) {
        m->handle_key = (uintptr_t)(void *)&o->hh_a;
        m->hh = &o->hh_a;
    } else {
        m->handle_key = (uintptr_t)(void *)&o->hh_b;
        m->hh = &o->hh_b;
    }
}

/* ====================================================================== */
/* Group dual_index: both indexes of the same objects run the real add    */
/* process and pass the registered read-only audit.                       */
/* ====================================================================== */
static int case_dual_index_both(void)
{
    enum { BASE = 40, PRESS = 14, TOTAL = BASE + PRESS };
    static ha_biz_t objs[TOTAL];
    ha_uthash_member_t mem_a[TOTAL], mem_b[TOTAL];
    uintptr_t log_a[2u * TOTAL + 8u], log_b[2u * TOTAL + 8u];
    ha_uthash_reg_t ra, rb;
    ha_report_t rep_a, rep_b;
    ha_finding_t fa[64], fb[64];
    ha_biz_t *A = NULL, *B = NULL;
    unsigned i, k;

    memset(&g_ha_ctl, 0, sizeof(g_ha_ctl));

    /* Real adds: 40 shared objects into both indexes with independent keys. */
    for (i = 0; i < BASE; ++i) {
        objs[i].seq = 1000u + i;
        objs[i].key_a = (int)i;
        objs[i].key_b = 1000 + (int)i;
        HASH_ADD(hh_a, A, key_a, sizeof(int), &objs[i]);
        HASH_ADD(hh_b, B, key_b, sizeof(int), &objs[i]);
    }

    /* Force a real expansion of index A via keys colliding in bucket 0 at
     * the initial 32-bucket range. The same objects also join index B using
     * their own independent key_b (the two handles are never conflated). */
    unsigned nb_a0 = A->hh_a.tbl->num_buckets;
    int cand = 50000;
    unsigned added = 0;
    while (added < PRESS) {
        int key = cand++;
        if ((ha_int_hash(key) & (nb_a0 - 1u)) != 0) {
            continue;
        }
        ha_biz_t *o = &objs[BASE + added];
        o->seq = 2000u + added;
        o->key_a = key;
        o->key_b = 7000 + (int)added;
        HASH_ADD(hh_a, A, key_a, sizeof(int), o);
        HASH_ADD(hh_b, B, key_b, sizeof(int), o);
        ++added;
    }

    TASK_CHECK(HASH_CNT(hh_a, A) == TOTAL);
    TASK_CHECK(HASH_CNT(hh_b, B) == TOTAL);
    TASK_CHECK(A->hh_a.tbl->num_buckets >= 64u); /* real expansion ran */

    for (i = 0; i < TOTAL; ++i) {
        ha_fill_member(&mem_a[i], &objs[i], 0);
        ha_fill_member(&mem_b[i], &objs[i], 1);
    }

    ha_uthash_reg_init(&ra, 0u, A, A->hh_a.tbl, mem_a, TOTAL,
                       A->hh_a.tbl->num_buckets, HA_BUDGET_UNLIMITED);
    ra.access_log = log_a;
    ra.access_log_cap = (unsigned)(sizeof(log_a) / sizeof(log_a[0]));

    ha_uthash_reg_init(&rb, 1u, B, B->hh_b.tbl, mem_b, TOTAL,
                       B->hh_b.tbl->num_buckets, HA_BUDGET_UNLIMITED);
    rb.access_log = log_b;
    rb.access_log_cap = (unsigned)(sizeof(log_b) / sizeof(log_b[0]));

    ha_report_init(&rep_a, fa, (unsigned)(sizeof(fa) / sizeof(fa[0])));
    ha_input_t in_a = ha_uthash_live_input(A, A->hh_a.tbl);
    hash_audit_run(&ra.audit, &in_a, &rep_a);

    ha_report_init(&rep_b, fb, (unsigned)(sizeof(fb) / sizeof(fb[0])));
    ha_input_t in_b = ha_uthash_live_input(B, B->hh_b.tbl);
    hash_audit_run(&rb.audit, &in_b, &rep_b);

    /* Both indexes audit cleanly and every member was inspected in both
     * chain views (order + bucket): 2*TOTAL approved record reads. */
    TASK_CHECK(rep_a.count == 0);
    TASK_CHECK(rep_b.count == 0);
    TASK_CHECK(rep_a.complete && rep_b.complete);
    TASK_CHECK(rep_a.reads_used == 2u * TOTAL);
    TASK_CHECK(rep_b.reads_used == 2u * TOTAL);
    TASK_CHECK(rep_a.slot_reads == A->hh_a.tbl->num_buckets);
    TASK_CHECK(rep_b.slot_reads == B->hh_b.tbl->num_buckets);

    /* Permitted-access proof for index A: every logged handle is exactly one
     * of the hh_a handles; no hh_b handle and no unknown value is accessed;
     * the distinct logged handles cover the whole registered set. */
    TASK_CHECK(ra.access_log_count == 2u * TOTAL);
    {
        int all_registered_a = 1, saw_hh_b = 0, covers_all = 1;
        unsigned j, kk;
        for (j = 0; j < ra.access_log_count; ++j) {
            uintptr_t h = log_a[j];
            int hit_a = 0;
            for (kk = 0; kk < TOTAL; ++kk) {
                if (h == (uintptr_t)(void *)&objs[kk].hh_a) {
                    hit_a = 1;
                }
                if (h == (uintptr_t)(void *)&objs[kk].hh_b) {
                    saw_hh_b = 1;
                }
            }
            if (!hit_a) {
                all_registered_a = 0;
            }
        }
        for (kk = 0; kk < TOTAL; ++kk) {
            uintptr_t want = (uintptr_t)(void *)&objs[kk].hh_a;
            unsigned c = 0;
            for (j = 0; j < ra.access_log_count; ++j) {
                if (log_a[j] == want) {
                    ++c;
                }
            }
            if (c == 0) {
                covers_all = 0;
            }
        }
        TASK_CHECK(all_registered_a && !saw_hh_b && covers_all);
    }
    /* Symmetric proof for index B. */
    TASK_CHECK(rb.access_log_count == 2u * TOTAL);
    {
        int all_registered_b = 1, saw_hh_a = 0, covers_all = 1;
        unsigned j, kk;
        for (j = 0; j < rb.access_log_count; ++j) {
            uintptr_t h = log_b[j];
            int hit_b = 0;
            for (kk = 0; kk < TOTAL; ++kk) {
                if (h == (uintptr_t)(void *)&objs[kk].hh_b) {
                    hit_b = 1;
                }
                if (h == (uintptr_t)(void *)&objs[kk].hh_a) {
                    saw_hh_a = 1;
                }
            }
            if (!hit_b) {
                all_registered_b = 0;
            }
        }
        for (kk = 0; kk < TOTAL; ++kk) {
            uintptr_t want = (uintptr_t)(void *)&objs[kk].hh_b;
            unsigned c = 0;
            for (j = 0; j < rb.access_log_count; ++j) {
                if (log_b[j] == want) {
                    ++c;
                }
            }
            if (c == 0) {
                covers_all = 0;
            }
        }
        TASK_CHECK(all_registered_b && !saw_hh_a && covers_all);
    }

    /* Authorization isolation: a legal handle of the SAME object belonging
     * to the other index is an unknown key for this registration; the object
     * lookup yields this index's exact handle and sequence only. */
    {
        const ha_node_t *node;
        node = ra.audit.lookup_handle(ra.audit.ctx,
                                      (uintptr_t)(void *)&objs[0].hh_b);
        TASK_CHECK(node == NULL);
        node = rb.audit.lookup_handle(rb.audit.ctx,
                                      (uintptr_t)(void *)&objs[0].hh_a);
        TASK_CHECK(node == NULL);
        node = ra.audit.lookup_handle(ra.audit.ctx,
                                      (uintptr_t)(void *)&objs[0].hh_a);
        TASK_CHECK(node != NULL && node->readable &&
                  node->business_seq == objs[0].seq &&
                  node->handle_key == (uintptr_t)(void *)&objs[0].hh_a);
        node = ra.audit.lookup_object(ra.audit.ctx,
                                      (uintptr_t)(void *)&objs[0]);
        TASK_CHECK(node != NULL &&
                  node->object_key == (uintptr_t)(void *)&objs[0] &&
                  node->handle_key == (uintptr_t)(void *)&objs[0].hh_a &&
                  node->business_seq == objs[0].seq);
        node = rb.audit.lookup_object(rb.audit.ctx,
                                      (uintptr_t)(void *)&objs[0]);
        TASK_CHECK(node != NULL &&
                  node->handle_key == (uintptr_t)(void *)&objs[0].hh_b);
    }

    /* Real production results: every member reachable through the library. */
    {
        int ok = 1;
        for (k = 0; k < TOTAL; ++k) {
            ha_biz_t *g = NULL;
            int ka = objs[k].key_a, kb = objs[k].key_b;
            HASH_FIND(hh_a, A, &ka, sizeof(int), g);
            if (g == NULL || g->seq != objs[k].seq) {
                ok = 0;
            }
            g = NULL;
            HASH_FIND(hh_b, B, &kb, sizeof(int), g);
            if (g == NULL || g->seq != objs[k].seq) {
                ok = 0;
            }
        }
        TASK_CHECK(ok);
    }

    HASH_CLEAR(hh_a, A);
    HASH_CLEAR(hh_b, B);
    return 0;
}

/* ====================================================================== */
/* Group rollback: controlled expansion OOM on index A only, rollback set  */
/* verification, untouched index B, then successful continued expansion.  */
/* ====================================================================== */
static int case_rollback_expansion_oom(void)
{
    enum { FILL = 9, RECOVER = 60, POOL = FILL + RECOVER + 8 };
    static ha_biz_t pool[POOL];
    ha_uthash_member_t mem_a[POOL], mem_b[POOL];
    uintptr_t log_a[2u * POOL + 8u], log_b[2u * POOL + 8u];
    ha_uthash_reg_t ra, rb;
    ha_report_t rep_a, rep_b, rep_a2, rep_b2, rep_a3, rep_b3;
    ha_finding_t fa[64], fb[64], fa2[64], fb2[64], fa3[64], fb3[64];
    ha_biz_t *A = NULL, *B = NULL;
    unsigned i, total;

    memset(&g_ha_ctl, 0, sizeof(g_ha_ctl));

    /* Nine shared objects whose key_a all collide in bucket 0 of the initial
     * 32-bucket table: bucket 0 reaches count 9, so the next colliding add
     * crosses the HASH_BKT_CAPACITY_THRESH (10) and triggers expansion. */
    int ci = 0, made = 0;
    while (made < FILL) {
        int key = 40000 + ci++;
        if ((ha_int_hash(key) & 31u) != 0) {
            continue;
        }
        ha_biz_t *o = &pool[made];
        o->seq = 3000u + made;
        o->key_a = key;
        o->key_b = 6000 + (int)made;
        HASH_ADD(hh_a, A, key_a, sizeof(int), o);
        HASH_ADD(hh_b, B, key_b, sizeof(int), o);
        ++made;
    }
    TASK_CHECK(HASH_CNT(hh_a, A) == FILL);
    TASK_CHECK(A->hh_a.tbl->num_buckets == 32u);
    TASK_CHECK(A->hh_a.tbl->buckets[0].count == FILL);
    TASK_CHECK(HASH_CNT(hh_b, B) == FILL);

    for (i = 0; i < FILL; ++i) {
        ha_fill_member(&mem_a[i], &pool[i], 0);
        ha_fill_member(&mem_b[i], &pool[i], 1);
    }
    ha_uthash_reg_init(&ra, 0u, A, A->hh_a.tbl, mem_a, FILL, 32u,
                       HA_BUDGET_UNLIMITED);
    ra.access_log = log_a;
    ra.access_log_cap = (unsigned)(sizeof(log_a) / sizeof(log_a[0]));
    ha_uthash_reg_init(&rb, 1u, B, B->hh_b.tbl, mem_b, FILL,
                       B->hh_b.tbl->num_buckets, HA_BUDGET_UNLIMITED);
    rb.access_log = log_b;
    rb.access_log_cap = (unsigned)(sizeof(log_b) / sizeof(log_b[0]));

    ha_report_init(&rep_a, fa, (unsigned)(sizeof(fa) / sizeof(fa[0])));
    ha_input_t in_a = ha_uthash_live_input(A, A->hh_a.tbl);
    hash_audit_run(&ra.audit, &in_a, &rep_a);
    ha_report_init(&rep_b, fb, (unsigned)(sizeof(fb) / sizeof(fb[0])));
    ha_input_t in_b = ha_uthash_live_input(B, B->hh_b.tbl);
    hash_audit_run(&rb.audit, &in_b, &rep_b);
    TASK_CHECK(rep_a.count == 0 && rep_a.complete);
    TASK_CHECK(rep_b.count == 0 && rep_b.complete);
    TASK_CHECK(ra.access_log_count == 2u * FILL);

    /* Arm the one-shot failure for exactly A's next expansion allocation
     * (sizeof(UT_hash_bucket) * 32 * 2 == 1024 bytes). */
    size_t fail_size = sizeof(UT_hash_bucket) *
                       (size_t)A->hh_a.tbl->num_buckets * 2u;
    g_ha_ctl.armed = 1;
    g_ha_ctl.fail_size = fail_size;

    /* The trigger is an A-only business object (never added to B); its key
     * collides in bucket 0 and pushes the count from 9 to 10. */
    int trig_key = 70000;
    while ((ha_int_hash(trig_key) & 31u) != 0) {
        ++trig_key;
    }
    ha_biz_t *trig = (ha_biz_t *)calloc(1, sizeof(ha_biz_t));
    TASK_CHECK(trig != NULL);
    trig->seq = 99999u;
    trig->key_a = trig_key;
    trig->key_b = -1;
    HASH_ADD(hh_a, A, key_a, sizeof(int), trig);

    /* Controlled failure fired exactly once and the non-fatal OOM rollback
     * restored A to the pre-trigger member set and range. */
    TASK_CHECK(g_ha_ctl.fired == 1);
    TASK_CHECK(g_ha_ctl.oom_events == 1);
    TASK_CHECK(!g_ha_ctl.armed);
    TASK_CHECK(HASH_CNT(hh_a, A) == FILL);
    TASK_CHECK(A->hh_a.tbl->num_buckets == 32u); /* no self-extend */
    TASK_CHECK(A->hh_a.tbl->buckets[0].count == FILL);
    TASK_CHECK(trig->hh_a.tbl == NULL);
    {
        ha_biz_t *f = NULL;
        int kk = trig_key;
        HASH_FIND(hh_a, A, &kk, sizeof(int), f);
        TASK_CHECK(f == NULL); /* rolled-back member is absent */
    }
    /* Index B never participated in the failing expansion. */
    TASK_CHECK(HASH_CNT(hh_b, B) == FILL);
    TASK_CHECK(B->hh_b.tbl->num_buckets >= 32u);

    /* Re-run the registered audit on A against the same 9-member registration:
     * the rollback must have restored reverse/bucket/set relations. */
    ra.access_log_count = 0;
    ha_report_init(&rep_a2, fa2, (unsigned)(sizeof(fa2) / sizeof(fa2[0])));
    in_a = ha_uthash_live_input(A, A->hh_a.tbl);
    hash_audit_run(&ra.audit, &in_a, &rep_a2);
    TASK_CHECK(rep_a2.count == 0);
    TASK_CHECK(rep_a2.complete);
    TASK_CHECK(rep_a2.reads_used == 2u * FILL);
    TASK_CHECK(ra.access_log_count == 2u * FILL);
    {
        int ok = 1;
        unsigned j;
        for (j = 0; j < ra.access_log_count; ++j) {
            uintptr_t h = log_a[j];
            int hit = 0;
            for (i = 0; i < FILL; ++i) {
                if (h == (uintptr_t)(void *)&pool[i].hh_a) {
                    hit = 1;
                }
            }
            if (!hit) {
                ok = 0;
            }
        }
        TASK_CHECK(ok);
    }

    /* Re-audit B and verify the full member sets of both tables through the
     * real library find/iterate paths (production results). */
    rb.access_log_count = 0;
    ha_report_init(&rep_b2, fb2, (unsigned)(sizeof(fb2) / sizeof(fb2[0])));
    in_b = ha_uthash_live_input(B, B->hh_b.tbl);
    hash_audit_run(&rb.audit, &in_b, &rep_b2);
    TASK_CHECK(rep_b2.count == 0 && rep_b2.complete);
    {
        int ok = 1;
        unsigned ac = 0, bc = 0;
        ha_biz_t *it, *tmp;
        for (i = 0; i < FILL; ++i) {
            int ka = pool[i].key_a, kb = pool[i].key_b;
            ha_biz_t *g = NULL;
            HASH_FIND(hh_a, A, &ka, sizeof(int), g);
            if (g == NULL || g->seq != pool[i].seq) {
                ok = 0;
            }
            g = NULL;
            HASH_FIND(hh_b, B, &kb, sizeof(int), g);
            if (g == NULL || g->seq != pool[i].seq) {
                ok = 0;
            }
        }
        HASH_ITER(hh_a, A, it, tmp) { ++ac; }
        HASH_ITER(hh_b, B, it, tmp) { ++bc; }
        TASK_CHECK(ok && ac == FILL && bc == FILL);
    }

    /* Resource recovery: the injection is one-shot and already consumed.
     * Repeat the exact threshold step that failed earlier: A is back to its
     * nine bucket-0 colliders (count 9, 32 buckets), so one more bucket-0
     * collider pushes the count to 10 and requests the same expansion size
     * that was injected; with the allocator normal this must succeed and grow
     * A deterministically 32 -> 64 buckets. The same object joins B too. */
    {
        int rec_key = ha_collision_key(71000, 32u, 0u);
        ha_biz_t *o = &pool[FILL + RECOVER];
        o->seq = 4500u;
        o->key_a = rec_key;
        o->key_b = 9100;
        HASH_ADD(hh_a, A, key_a, sizeof(int), o);
        HASH_ADD(hh_b, B, key_b, sizeof(int), o);
        TASK_CHECK(g_ha_ctl.fired == 1); /* only the earlier injection fired */
        TASK_CHECK(A->hh_a.tbl->num_buckets == 64u);
        TASK_CHECK(HASH_CNT(hh_a, A) == FILL + 1);
        TASK_CHECK(HASH_CNT(hh_b, B) == FILL + 1);
    }

    /* Normal growth batch to both indexes; every allocation succeeds and the
     * final audits cover the resulting larger, possibly re-expanded tables. */
    for (i = 0; i < RECOVER; ++i) {
        ha_biz_t *o = &pool[FILL + i];
        o->seq = 4000u + i;
        o->key_a = 80000 + (int)i;
        o->key_b = 9000 + (int)i;
        HASH_ADD(hh_a, A, key_a, sizeof(int), o);
        HASH_ADD(hh_b, B, key_b, sizeof(int), o);
    }
    total = FILL + 1 + RECOVER;
    TASK_CHECK(A->hh_a.tbl->num_buckets >= 64u);
    TASK_CHECK(HASH_CNT(hh_a, A) == total);
    TASK_CHECK(HASH_CNT(hh_b, B) == total);

    /* Rebuild both registrations over the confirmed full set and audit again. */
    for (i = 0; i < total; ++i) {
        ha_fill_member(&mem_a[i], &pool[i], 0);
        ha_fill_member(&mem_b[i], &pool[i], 1);
    }
    ha_uthash_reg_init(&ra, 0u, A, A->hh_a.tbl, mem_a, total,
                       A->hh_a.tbl->num_buckets, HA_BUDGET_UNLIMITED);
    ra.access_log = log_a;
    ra.access_log_cap = (unsigned)(sizeof(log_a) / sizeof(log_a[0]));
    ha_uthash_reg_init(&rb, 1u, B, B->hh_b.tbl, mem_b, total,
                       B->hh_b.tbl->num_buckets, HA_BUDGET_UNLIMITED);
    rb.access_log = log_b;
    rb.access_log_cap = (unsigned)(sizeof(log_b) / sizeof(log_b[0]));

    ha_report_init(&rep_a3, fa3, (unsigned)(sizeof(fa3) / sizeof(fa3[0])));
    in_a = ha_uthash_live_input(A, A->hh_a.tbl);
    hash_audit_run(&ra.audit, &in_a, &rep_a3);
    ha_report_init(&rep_b3, fb3, (unsigned)(sizeof(fb3) / sizeof(fb3[0])));
    in_b = ha_uthash_live_input(B, B->hh_b.tbl);
    hash_audit_run(&rb.audit, &in_b, &rep_b3);
    TASK_CHECK(rep_a3.count == 0 && rep_a3.complete);
    TASK_CHECK(rep_b3.count == 0 && rep_b3.complete);
    TASK_CHECK(rep_a3.reads_used == 2u * total);
    TASK_CHECK(rep_b3.reads_used == 2u * total);
    {
        int ok = 1;
        for (i = 0; i < total; ++i) {
            int ka = pool[i].key_a, kb = pool[i].key_b;
            ha_biz_t *g = NULL;
            HASH_FIND(hh_a, A, &ka, sizeof(int), g);
            if (g == NULL || g->seq != pool[i].seq) {
                ok = 0;
            }
            g = NULL;
            HASH_FIND(hh_b, B, &kb, sizeof(int), g);
            if (g == NULL || g->seq != pool[i].seq) {
                ok = 0;
            }
        }
        TASK_CHECK(ok);
    }

    /* All successful uthash allocations were released by HASH_CLEAR/expansion
     * frees; the one injected failure returned NULL and is the only alloc
     * without a matching free. */
    HASH_CLEAR(hh_a, A);
    HASH_CLEAR(hh_b, B);
    free(trig);
    TASK_CHECK(g_ha_ctl.total_allocs - (unsigned long)g_ha_ctl.fired ==
               g_ha_ctl.total_frees);
    return 0;
}

/* ====================================================================== */
/* Group unknown_records: integer registrations + record doubles driving   */
/* the same hash_audit_run judgment.                                      */
/* ====================================================================== */

/* Independent integer record double: identity tokens stand in for the two
 * address spaces; link fields are plain integers (0 == NULL). */
typedef struct ha_drec {
    unsigned seq;
    uintptr_t obj_key;
    uintptr_t hh_key;
    int readable;
    uintptr_t o_prev, o_next;
    uintptr_t b_prev, b_next;
    unsigned hashv;
    ha_node_t record;
} ha_drec_t;

typedef struct ha_dbl {
    unsigned index_id;
    ha_drec_t *recs;
    unsigned n;
    uintptr_t *slot_head;
    unsigned *slot_count;
    unsigned nb;
    uintptr_t *lookup_log;
    unsigned *lookup_space; /* 0 = object lookup, 1 = handle lookup */
    unsigned lookup_cap, lookup_n;
    uintptr_t *access_log; /* permitted inspects: exact handle token */
    unsigned access_cap, access_n;
    /* Optional independent trusted member-set enumeration. When
     * reg_override_n > 0 it replaces the record seq list, allowing a
     * same-count / different-membership set judgment to be driven. */
    unsigned reg_override[16];
    unsigned reg_override_n;
} ha_dbl_t;

typedef struct ha_dw {
    ha_dbl_t d;
    ha_registration_t R;
    ha_report_t rep;
    ha_finding_t buf[64];
    ha_drec_t recs[16];
    uintptr_t sh[8];
    unsigned sc[8];
    uintptr_t lk[128];
    unsigned lsp[128];
    uintptr_t ac[128];
} ha_dw_t;

static void ha_dbl_log_lookup(ha_dbl_t *d, unsigned space, uintptr_t key)
{
    if (d->lookup_n < d->lookup_cap) {
        d->lookup_log[d->lookup_n] = key;
        d->lookup_space[d->lookup_n] = space;
        ++d->lookup_n;
    }
}

static const ha_node_t *ha_dbl_lookup_object(void *ctx, uintptr_t key)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    unsigned i;
    ha_dbl_log_lookup(d, 0, key);
    for (i = 0; i < d->n; ++i) {
        ha_drec_t *r = &d->recs[i];
        if (r->obj_key == key) {
            memset(&r->record, 0, sizeof(r->record));
            r->record.business_seq = r->seq;
            r->record.index_id = d->index_id;
            r->record.readable = r->readable;
            r->record.object_key = r->obj_key;
            r->record.handle_key = r->hh_key;
            r->record.opaque = r;
            return &r->record;
        }
    }
    return NULL; /* unknown integer reference: comparison key only */
}

static const ha_node_t *ha_dbl_lookup_handle(void *ctx, uintptr_t key)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    unsigned i;
    ha_dbl_log_lookup(d, 1, key);
    for (i = 0; i < d->n; ++i) {
        ha_drec_t *r = &d->recs[i];
        if (r->hh_key == key) {
            memset(&r->record, 0, sizeof(r->record));
            r->record.business_seq = r->seq;
            r->record.index_id = d->index_id;
            r->record.readable = r->readable;
            r->record.object_key = r->obj_key;
            r->record.handle_key = r->hh_key;
            r->record.opaque = r;
            return &r->record;
        }
    }
    return NULL;
}

static int ha_dbl_inspect(void *ctx, const ha_node_t *rec, ha_node_t *out)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    ha_drec_t *r = (ha_drec_t *)rec->opaque;
    if (r == NULL || !r->readable) {
        return 1;
    }
    /* Record every permitted object access. */
    if (d->access_n < d->access_cap) {
        d->access_log[d->access_n++] = r->hh_key;
    }
    memset(out, 0, sizeof(*out));
    out->business_seq = r->seq;
    out->index_id = d->index_id;
    out->readable = r->readable;
    out->object_key = r->obj_key;
    out->handle_key = r->hh_key;
    out->order_prev = r->o_prev;
    out->order_next = r->o_next;
    out->bucket_prev = r->b_prev;
    out->bucket_next = r->b_next;
    out->hashv = r->hashv;
    out->opaque = r;
    return 0;
}

static int ha_dbl_read_bucket(void *ctx, unsigned bucket,
                             uintptr_t *head_handle_key,
                             unsigned *stored_count)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    if (bucket >= d->nb) {
        return 0;
    }
    *head_handle_key = d->slot_head[bucket];
    *stored_count = d->slot_count[bucket];
    return 1;
}

static unsigned ha_dbl_reg_count(void *ctx)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    return d->reg_override_n ? d->reg_override_n : d->n;
}

static unsigned ha_dbl_reg_seq(void *ctx, unsigned i)
{
    ha_dbl_t *d = (ha_dbl_t *)ctx;
    if (d->reg_override_n) {
        return d->reg_override[i];
    }
    return d->recs[i].seq;
}

static void ha_dw_init(ha_dw_t *w, unsigned index_id, unsigned budget,
                       uintptr_t head, uintptr_t table, uintptr_t buckets,
                       unsigned nb, unsigned capacity)
{
    memset(w, 0, sizeof(*w));
    w->d.index_id = index_id;
    w->d.recs = w->recs;
    w->d.n = 0;
    w->d.slot_head = w->sh;
    w->d.slot_count = w->sc;
    w->d.nb = nb;
    w->d.lookup_log = w->lk;
    w->d.lookup_space = w->lsp;
    w->d.lookup_cap = (unsigned)(sizeof(w->lk) / sizeof(w->lk[0]));
    w->d.access_log = w->ac;
    w->d.access_cap = (unsigned)(sizeof(w->ac) / sizeof(w->ac[0]));

    memset(&w->R, 0, sizeof(w->R));
    w->R.index_id = index_id;
    w->R.budget = budget;
    w->R.anchor_head = head;
    w->R.anchor_table = table;
    w->R.anchor_buckets = buckets;
    w->R.anchor_num_buckets = nb;
    w->R.anchor_capacity = capacity;
    w->R.ctx = &w->d;
    w->R.lookup_object = ha_dbl_lookup_object;
    w->R.lookup_handle = ha_dbl_lookup_handle;
    w->R.inspect = ha_dbl_inspect;
    w->R.read_bucket = ha_dbl_read_bucket;
    w->R.reg_count = ha_dbl_reg_count;
    w->R.reg_seq = ha_dbl_reg_seq;

    ha_report_init(&w->rep, w->buf, (unsigned)(sizeof(w->buf) / sizeof(w->buf[0])));
}

static ha_drec_t *ha_dw_add(ha_dw_t *w, unsigned seq, uintptr_t obj_key,
                            uintptr_t hh_key, int readable, unsigned hashv)
{
    ha_drec_t *r = &w->recs[w->d.n++];
    memset(r, 0, sizeof(*r));
    r->seq = seq;
    r->obj_key = obj_key;
    r->hh_key = hh_key;
    r->readable = readable;
    r->hashv = hashv;
    return r;
}

static ha_input_t ha_dw_input(const ha_dw_t *w, uintptr_t head, uintptr_t table,
                             uintptr_t buckets, unsigned nb)
{
    ha_input_t in;
    memset(&in, 0, sizeof(in));
    in.head_key = head;
    in.table_key = table;
    in.buckets_key = buckets;
    in.num_buckets = nb;
    (void)w;
    return in;
}

static int ha_log_has_key(const uintptr_t *log, unsigned n, uintptr_t key)
{
    unsigned i;
    for (i = 0; i < n; ++i) {
        if (log[i] == key) {
            return 1;
        }
    }
    return 0;
}

/* Unknown table / bucket array / entry / range each reported on its own. */
static int case_double_unknown_anchors(void)
{
    unsigned scenario;
    for (scenario = 0; scenario < 5; ++scenario) {
        ha_dw_t w;
        ha_input_t in;
        ha_dw_init(&w, 7u, HA_BUDGET_UNLIMITED,
                   0u /* no order entry */, 9001u, 9002u, 4u, 4u);
        in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
        if (scenario == 0) {
            in.table_key = 9991u; /* unknown table metadata */
        } else if (scenario == 1) {
            in.buckets_key = 9992u; /* unknown bucket array base */
        } else if (scenario == 2) {
            in.head_key = 1099u; /* unknown entry head */
        } else if (scenario == 3) {
            in.num_buckets = 8u; /* claimed range differs from registration */
        } else {
            w.R.anchor_capacity = 2u; /* count 4 exceeds allocated capacity 2 */
        }
        hash_audit_run(&w.R, &in, &w.rep);

        if (scenario == 0) {
            TASK_CHECK(w.rep.count == 1);
            TASK_CHECK(w.rep.items[0].fault == HA_FAULT_UNKNOWN_TABLE);
            TASK_CHECK(w.rep.items[0].index_id == 7u);
            TASK_CHECK(w.rep.items[0].business_seq == HA_SEQ_UNKNOWN);
            TASK_CHECK(w.rep.items[0].bucket == HA_BUCKET_NA);
            TASK_CHECK(w.rep.slot_reads == 0);
        } else if (scenario == 1) {
            TASK_CHECK(w.rep.count == 1);
            TASK_CHECK(w.rep.items[0].fault == HA_FAULT_UNKNOWN_BUCKETS);
            TASK_CHECK(w.rep.items[0].bucket == HA_BUCKET_NA);
            TASK_CHECK(w.rep.slot_reads == 0);
        } else if (scenario == 2) {
            TASK_CHECK(w.rep.count == 1);
            TASK_CHECK(w.rep.items[0].fault == HA_FAULT_UNKNOWN_ENTRY);
            TASK_CHECK(w.rep.items[0].index_id == 7u);
        } else if (scenario == 3) {
            TASK_CHECK(ha_report_count_fault(&w.rep, HA_FAULT_BAD_RANGE) >= 1);
            TASK_CHECK(w.rep.slot_reads == 0);
        } else {
            TASK_CHECK(w.rep.count == 1);
            TASK_CHECK(w.rep.items[0].fault == HA_FAULT_BAD_RANGE);
            TASK_CHECK(w.rep.slot_reads == 0); /* never extend past capacity */
        }
    }
    return 0;
}

/* Unknown order/bucket references and an in-chain duplicate in one integer
 * world; the access log proves unknown tokens are never read. */
static int case_double_unknown_refs_and_duplicate(void)
{
    ha_dw_t w;
    ha_input_t in;
    ha_drec_t *r1, *r2, *r3, *r4;
    unsigned i;

    ha_dw_init(&w, 7u, HA_BUDGET_UNLIMITED, 1001u, 9001u, 9002u, 4u, 4u);

    r1 = ha_dw_add(&w, 101u, 1001u, 2001u, 1, 0x00000001u); /* bucket 1 */
    r2 = ha_dw_add(&w, 102u, 1002u, 2002u, 1, 0x00000005u); /* bucket 1 */
    r3 = ha_dw_add(&w, 103u, 1003u, 2003u, 1, 0x00000003u); /* bucket 3 */
    r4 = ha_dw_add(&w, 104u, 1004u, 2004u, 1, 0x00000007u); /* bucket 3 */

    /* Order chain: 1001 -> 1002 -> unknown object token 7777. */
    r1->o_prev = 0; r1->o_next = 1002u;
    r2->o_prev = 1001u; r2->o_next = 7777u;
    /* r3/r4 have no order-chain reachability in this double world. */

    /* Bucket 1: clean reverse-consistent chain 2001 <-> 2002. */
    w.sh[1] = 2001u; w.sc[1] = 2;
    r1->b_prev = 0; r1->b_next = 2002u;
    r2->b_prev = 2001u; r2->b_next = 0;

    /* Bucket 2: head is an unregistered handle token 8888. */
    w.sh[2] = 8888u; w.sc[2] = 1;

    /* Bucket 3: chain 2003 -> 2004 -> 2003 repeats 2003 (duplicate). */
    w.sh[3] = 2003u; w.sc[3] = 2;
    r3->b_prev = 0; r3->b_next = 2004u;
    r4->b_prev = 2003u; r4->b_next = 2003u;

    in = ha_dw_input(&w, 1001u, 9001u, 9002u, 4u);
    hash_audit_run(&w.R, &in, &w.rep);

    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_UNKNOWN_ORDER_REF,
                             HA_SEQ_UNKNOWN, HA_BUCKET_NA) != NULL);
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_UNKNOWN_BUCKET_REF,
                             HA_SEQ_UNKNOWN, 2u) != NULL);
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_DUPLICATE, 103u, 3u) != NULL);
    TASK_CHECK(!w.rep.complete);

    /* The unknown tokens were used only as lookup comparison keys. */
    TASK_CHECK(ha_log_has_key(w.d.lookup_log, w.d.lookup_n, 7777u));
    TASK_CHECK(ha_log_has_key(w.d.lookup_log, w.d.lookup_n, 8888u));
    TASK_CHECK(w.d.lookup_space != NULL);
    {
        int saw_obj_unknown = 0, saw_hnd_unknown = 0;
        for (i = 0; i < w.d.lookup_n; ++i) {
            if (w.d.lookup_log[i] == 7777u && w.d.lookup_space[i] == 0) {
                saw_obj_unknown = 1;
            }
            if (w.d.lookup_log[i] == 8888u && w.d.lookup_space[i] == 1) {
                saw_hnd_unknown = 1;
            }
        }
        TASK_CHECK(saw_obj_unknown && saw_hnd_unknown);
    }

    /* Every permitted access logged is a registered handle token; the unknown
     * references were never inspected/dereferenced. */
    TASK_CHECK(w.d.access_n == 7u);
    {
        int all_registered = 1, touched_unknown = 0;
        for (i = 0; i < w.d.access_n; ++i) {
            uintptr_t h = w.d.access_log[i];
            if (h == 2001u || h == 2002u || h == 2003u || h == 2004u) {
                continue;
            }
            all_registered = 0;
        }
        if (ha_log_has_key(w.d.access_log, w.d.access_n, 7777u) ||
            ha_log_has_key(w.d.access_log, w.d.access_n, 8888u)) {
            touched_unknown = 1;
        }
        TASK_CHECK(all_registered && !touched_unknown);
    }
    return 0;
}

/* Reverse-link, bucket-index and read-permission judgments on doubles. */
static int case_double_chain_judgments(void)
{
    /* Scenario A: wrong reverse pointer and wrong bucket index in bucket 0. */
    {
        ha_dw_t w;
        ha_input_t in;
        ha_drec_t *r1, *r2;
        ha_dw_init(&w, 11u, HA_BUDGET_UNLIMITED, 0u, 9001u, 9002u, 4u, 4u);
        r1 = ha_dw_add(&w, 201u, 1001u, 2001u, 1, 0x00000000u);
        r2 = ha_dw_add(&w, 202u, 1002u, 2002u, 1, 0x00000001u); /* maps to b1 */
        w.sh[0] = 2001u; w.sc[0] = 2;
        r1->b_prev = 0; r1->b_next = 2002u;
        r2->b_prev = 2099u; /* not the actual predecessor 2001 */
        r2->b_next = 0;
        in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
        hash_audit_run(&w.R, &in, &w.rep);
        TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_REVERSE_LINK, 202u, 0u) != NULL);
        TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_BUCKET_INDEX, 202u, 0u) != NULL);
        TASK_CHECK(ha_report_count_fault(&w.rep, HA_FAULT_UNKNOWN_BUCKET_REF) == 0);
        TASK_CHECK(w.rep.complete);
        TASK_CHECK(w.d.access_n == 2u);
    }

    /* Scenario B: a registered record without read permission is refused and
     * never inspected. */
    {
        ha_dw_t w;
        ha_input_t in;
        ha_drec_t *r1;
        ha_dw_init(&w, 12u, HA_BUDGET_UNLIMITED, 0u, 9001u, 9002u, 4u, 4u);
        r1 = ha_dw_add(&w, 301u, 1001u, 3001u, 0 /* no read permission */,
                       0x00000000u);
        w.sh[0] = 3001u; w.sc[0] = 1;
        r1->b_prev = 0; r1->b_next = 0;
        in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
        hash_audit_run(&w.R, &in, &w.rep);
        TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_PERMISSION_DENIED, 301u, 0u) != NULL);
        TASK_CHECK(w.d.access_n == 0u);
        TASK_CHECK(ha_log_has_key(w.d.lookup_log, w.d.lookup_n, 3001u));
    }
    return 0;
}

/* A repeated record inside one bucket chain is a duplicate, driven by the
 * double; the repeated authorized access is still logged. */
static int case_double_duplicate_chain(void)
{
    ha_dw_t w;
    ha_input_t in;
    ha_drec_t *r1;
    ha_dw_init(&w, 13u, HA_BUDGET_UNLIMITED, 0u, 9001u, 9002u, 4u, 4u);
    r1 = ha_dw_add(&w, 401u, 1401u, 2401u, 1, 0x00000000u);
    w.sh[0] = 2401u; w.sc[0] = 2;
    r1->b_prev = 0;
    r1->b_next = 2401u; /* chain revisits the same handle */
    in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
    hash_audit_run(&w.R, &in, &w.rep);
    TASK_CHECK(w.rep.count == 1);
    TASK_CHECK(w.rep.items[0].fault == HA_FAULT_DUPLICATE);
    TASK_CHECK(w.rep.items[0].business_seq == 401u);
    TASK_CHECK(w.rep.items[0].bucket == 0u);
    TASK_CHECK(!w.rep.complete);
    TASK_CHECK(w.d.access_n == 2u);
    TASK_CHECK(ha_log_has_key(w.d.access_log, w.d.access_n, 2401u));
    return 0;
}

/* Equal counts are not equal sets: registration lists four members but the
 * chains only confirm three; the missing business number is reported. */
static int case_double_set_mismatch(void)
{
    ha_dw_t w;
    ha_input_t in;
    ha_drec_t *r1, *r2, *r3;
    ha_dw_init(&w, 14u, HA_BUDGET_UNLIMITED, 1501u, 9001u, 9002u, 4u, 4u);
    r1 = ha_dw_add(&w, 501u, 1501u, 2501u, 1, 0u);
    r2 = ha_dw_add(&w, 502u, 1502u, 2502u, 1, 0u);
    r3 = ha_dw_add(&w, 503u, 1503u, 2503u, 1, 0u);
    (void)ha_dw_add(&w, 504u, 1504u, 2504u, 1, 0u); /* registered, unreachable */

    r1->o_prev = 0; r1->o_next = 1502u;
    r2->o_prev = 1501u; r2->o_next = 1503u;
    r3->o_prev = 1502u; r3->o_next = 0;

    w.sh[0] = 2501u; w.sc[0] = 3;
    r1->b_prev = 0; r1->b_next = 2502u;
    r2->b_prev = 2501u; r2->b_next = 2503u;
    r3->b_prev = 2502u; r3->b_next = 0;

    in = ha_dw_input(&w, 1501u, 9001u, 9002u, 4u);
    hash_audit_run(&w.R, &in, &w.rep);
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_SET_MISMATCH, 504u,
                             HA_BUCKET_NA) != NULL);
    TASK_CHECK(ha_report_count_fault(&w.rep, HA_FAULT_SET_MISMATCH) == 1);
    TASK_CHECK(w.rep.complete);
    TASK_CHECK(w.rep.count == 1);
    return 0;
}

/* Two chains confirm exactly two members and the registration lists exactly
 * two business numbers, but the identities differ: equal counts must not be
 * accepted as the same set. Membership comparison reports both discrepancies. */
static int case_double_equal_count_different_set(void)
{
    ha_dw_t w;
    ha_input_t in;
    ha_drec_t *r1, *r2;
    ha_dw_init(&w, 16u, HA_BUDGET_UNLIMITED, 0u, 9001u, 9002u, 4u, 4u);
    r1 = ha_dw_add(&w, 701u, 1701u, 2701u, 1, 0u);
    r2 = ha_dw_add(&w, 702u, 1702u, 2702u, 1, 0u);
    w.sh[0] = 2701u; w.sc[0] = 2;
    r1->b_prev = 0; r1->b_next = 2702u;
    r2->b_prev = 2701u; r2->b_next = 0;
    /* Trusted member enumeration has the same count (2) but seq 702 is bound
     * to a different business number 799 in the registration. */
    w.d.reg_override[0] = 701u;
    w.d.reg_override[1] = 799u;
    w.d.reg_override_n = 2;
    in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
    hash_audit_run(&w.R, &in, &w.rep);
    TASK_CHECK(ha_report_count_fault(&w.rep, HA_FAULT_SET_MISMATCH) == 2);
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_SET_MISMATCH, 799u,
                             HA_BUCKET_NA) != NULL); /* registered but unconfirmed */
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_SET_MISMATCH, 702u,
                             HA_BUCKET_NA) != NULL); /* confirmed but not registered */
    TASK_CHECK(w.rep.complete); /* traversal itself was fully consistent */
    TASK_CHECK(w.d.access_n == 2u);
    return 0;
}

/* Budget metering: only the first three approved records are read; the audit
 * stops with a BUDGET finding and keeps the facts already established. */
static int case_double_budget(void)
{
    ha_dw_t w;
    ha_input_t in;
    ha_drec_t *rs[6];
    unsigned i;
    ha_dw_init(&w, 15u, 3u /* budget of 3 record reads */,
               0u, 9001u, 9002u, 4u, 4u);
    w.sh[0] = 2601u; w.sc[0] = 6;
    for (i = 0; i < 6; ++i) {
        uintptr_t hk = 2601u + i;
        rs[i] = ha_dw_add(&w, 601u + i, 1601u + i, hk, 1, 0u);
        rs[i]->b_prev = (i == 0) ? 0u : (2601u + i - 1u);
        rs[i]->b_next = (i == 5) ? 0u : (2601u + i + 1u);
    }
    in = ha_dw_input(&w, 0u, 9001u, 9002u, 4u);
    hash_audit_run(&w.R, &in, &w.rep);
    TASK_CHECK(ha_report_find(&w.rep, HA_FAULT_BUDGET, 604u, 0u) != NULL);
    TASK_CHECK(w.rep.reads_used == 3u);
    TASK_CHECK(w.d.access_n == 3u);
    TASK_CHECK(ha_log_has_key(w.d.access_log, w.d.access_n, 2601u));
    TASK_CHECK(ha_log_has_key(w.d.access_log, w.d.access_n, 2603u));
    TASK_CHECK(!ha_log_has_key(w.d.access_log, w.d.access_n, 2604u));
    TASK_CHECK(!ha_log_has_key(w.d.access_log, w.d.access_n, 2606u));
    TASK_CHECK(!w.rep.complete);
    return 0;
}

/* ---- task_support registration (groups enforced by driver.c) ---- */
const struct task_case task_cases[] = {
    { "dual_index", "both_indexes_audited_from_real_adds",
      case_dual_index_both },
    { "rollback", "controlled_expansion_oom_rollback_and_recover",
      case_rollback_expansion_oom },
    { "unknown_records", "unknown_anchor_classes_separately_reported",
      case_double_unknown_anchors },
    { "unknown_records", "unknown_refs_and_duplicate_integer_doubles",
      case_double_unknown_refs_and_duplicate },
    { "unknown_records", "reverse_index_permission_judgments",
      case_double_chain_judgments },
    { "unknown_records", "duplicate_chain_record_double",
      case_double_duplicate_chain },
    { "unknown_records", "member_set_mismatch_not_count_equality",
      case_double_set_mismatch },
    { "unknown_records", "equal_count_different_set_membership",
      case_double_equal_count_different_set },
    { "unknown_records", "budget_caps_approved_record_reads",
      case_double_budget },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
