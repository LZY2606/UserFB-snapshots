/*
 * tests/hash_audit.c - regression tests for the read-only uthash audit.
 *
 * Three registered groups (see task_support/README.md):
 *   dual_index     - real additions drive both indexes of the same
 *                    objects; both audits stay clean and handle
 *                    identity is scoped per index;
 *   rollback       - a controlled bucket-expansion allocation failure
 *                    on one index rolls back cleanly, the other index
 *                    is untouched, and expansion succeeds again once
 *                    the resource is restored;
 *   unknown_records- unregistered references, range disagreement,
 *                    reverse links, wrong bucket placement, duplicates,
 *                    membership divergence and budget exhaustion are
 *                    driven through integer-keyed stand-in records.
 *
 * The stand-in fixtures live entirely in test memory: no production
 * table's links are ever modified to manufacture a fault.  A ledger
 * records every reference the registry granted, so each case can
 * prove an unknown reference was never dereferenced.
 */

#define HASH_NONFATAL_OOM 1

#include "uthash.h"
#include "uthash_audit.h"
#include "task_support/check.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#define IDX_FIRST  1u
#define IDX_SECOND 2u
#define IDX_SYNTH  9u

typedef struct element {
    int id;
    int oom;
    UT_hash_handle hh;
    UT_hash_handle hh2;
} element_t;

/* --- controlled allocation: fail one expansion on demand --------------- */

static int arm_fail;
static int oom_seen;
static size_t fail_size;

static void *audit_malloc(size_t sz)
{
    /* Only the next bucket-array request of the exact expansion size is
     * denied; element storage (a different size) is never mistaken for
     * an expansion request. */
    if (arm_fail && sz == fail_size) {
        arm_fail = 0;
        oom_seen = 1;
        return NULL;
    }
    return malloc(sz);
}

static void audit_free(void *ptr, size_t sz)
{
    (void)sz;
    free(ptr);
}

#undef uthash_malloc
#undef uthash_free
#undef uthash_nonfatal_oom
#define uthash_malloc(sz) audit_malloc(sz)
#define uthash_free(ptr, sz) audit_free((ptr), (sz))
#define uthash_nonfatal_oom(e) do { ((element_t *)(e))->oom = 1; } while (0)

/* --- test registry ------------------------------------------------------ */

struct reg_entry {
    unsigned               index;
    void                  *object;
    UT_hash_handle        *hh;
    unsigned long          business;
    int                    readable;
};

struct tbl_entry {
    unsigned                     index;
    const UT_hash_table         *tbl;
    const UT_hash_bucket        *base;
    unsigned                     num_buckets;
    int                          deny_buckets;
    int                          present;
};

struct ledger_line {
    int                  kind; /* 0 object, 1 handle */
    const void          *key;
    unsigned             index;
};

#define REG_MAX    4096
#define LEDGER_MAX 8192

typedef struct registry {
    struct reg_entry   entries[REG_MAX];
    size_t             entry_n;
    struct tbl_entry   tables[REG_MAX];
    size_t             table_n;
    struct ledger_line ledger[LEDGER_MAX];
    size_t             ledger_n;
} registry;

static void reg_reset(registry *r)
{
    memset(r, 0, sizeof(*r));
}

static void reg_add(registry *r, unsigned index, void *object,
                    UT_hash_handle *hh, unsigned long business, int readable)
{
    struct reg_entry *e;
    if (r->entry_n == REG_MAX) abort();
    e = &r->entries[r->entry_n++];
    e->index = index;
    e->object = object;
    e->hh = hh;
    e->business = business;
    e->readable = readable;
}

static void reg_add_table(registry *r, unsigned index,
                          const UT_hash_table *tbl,
                          const UT_hash_bucket *base,
                          unsigned num_buckets, int deny_buckets)
{
    struct tbl_entry *t;
    size_t i;
    /* Upsert by index + table header, so a successful expansion that
     * replaces the bucket array can be re-registered in place. */
    for (i = 0; i < r->table_n; ++i) {
        if (r->tables[i].present && r->tables[i].index == index &&
            r->tables[i].tbl == tbl) {
            t = &r->tables[i];
            t->base = base;
            t->num_buckets = num_buckets;
            t->deny_buckets = deny_buckets;
            return;
        }
    }
    if (r->table_n == REG_MAX) abort();
    t = &r->tables[r->table_n++];
    t->index = index;
    t->tbl = tbl;
    t->base = base;
    t->num_buckets = num_buckets;
    t->deny_buckets = deny_buckets;
    t->present = 1;
}

static void ledger_log(registry *r, int kind, const void *key, unsigned index)
{
    if (r->ledger_n == LEDGER_MAX) abort();
    r->ledger[r->ledger_n].kind = kind;
    r->ledger[r->ledger_n].key = key;
    r->ledger[r->ledger_n].index = index;
    r->ledger_n++;
}

static int ledger_granted(registry *r, const void *key)
{
    size_t i;
    for (i = 0; i < r->ledger_n; ++i) {
        if (r->ledger[i].key == key) return 1;
    }
    return 0;
}

static int ledger_all_index(registry *r, size_t mark, unsigned index)
{
    size_t i;
    for (i = mark; i < r->ledger_n; ++i) {
        if (r->ledger[i].index != index) return 0;
    }
    return 1;
}

static uthash_audit_table_status_t cb_table(void *state,
                                            const UT_hash_table *tbl,
                                            unsigned index,
                                            const UT_hash_bucket **trusted_base,
                                            unsigned *trusted_num_buckets)
{
    registry *r = (registry *)state;
    const struct tbl_entry *t = NULL;
    const UT_hash_bucket *live_base;
    unsigned live_num;
    size_t i;

    for (i = 0; i < r->table_n; ++i) {
        if (r->tables[i].present && r->tables[i].index == index &&
            r->tables[i].tbl == tbl) {
            t = &r->tables[i];
            break;
        }
    }
    if (!t) return UT_AUDIT_TABLE_UNKNOWN_TABLE;
    if (t->deny_buckets) return UT_AUDIT_TABLE_UNKNOWN_BUCKETS;

    /* The registry is the trusted reader of the registered header. */
    live_base = tbl->buckets;
    live_num = tbl->num_buckets;
    if (t->base != live_base) return UT_AUDIT_TABLE_UNKNOWN_BUCKETS;
    if (t->num_buckets != live_num) return UT_AUDIT_TABLE_RANGE_MISMATCH;

    *trusted_base = live_base;
    *trusted_num_buckets = live_num;
    return UT_AUDIT_TABLE_OK;
}

static int cb_object(void *state, const void *key, unsigned index,
                     uthash_audit_record_t *out)
{
    registry *r = (registry *)state;
    size_t i;

    for (i = 0; i < r->entry_n; ++i) {
        struct reg_entry *e = &r->entries[i];
        if (e->index == index && e->object == key) {
            if (!e->readable) return 0;
            out->object = e->object;
            out->hh = e->hh;
            out->business = e->business;
            out->readable = e->readable;
            ledger_log(r, 0, key, index);
            return 1;
        }
    }
    return 0;
}

static int cb_handle(void *state, const UT_hash_handle *key, unsigned index,
                     uthash_audit_record_t *out)
{
    registry *r = (registry *)state;
    size_t i;

    for (i = 0; i < r->entry_n; ++i) {
        struct reg_entry *e = &r->entries[i];
        if (e->index == index && e->hh == key) {
            if (!e->readable) return 0;
            out->object = e->object;
            out->hh = e->hh;
            out->business = e->business;
            out->readable = e->readable;
            ledger_log(r, 1, (const void *)key, index);
            return 1;
        }
    }
    return 0;
}

static const uthash_audit_registry_t audit_cbs = {
    cb_table, cb_object, cb_handle
};

#define REPORT_CAP 64

static void run_audit(void *head, unsigned index, registry *r, size_t budget,
                      uthash_audit_result_t *res,
                      uthash_audit_report_t *reports)
{
    memset(reports, 0, sizeof(uthash_audit_report_t) * REPORT_CAP);
    memset(res, 0, sizeof(*res));
    uthash_audit_run(head, index, &audit_cbs, r, budget,
                     reports, REPORT_CAP, res);
}

static int first_fault(const uthash_audit_report_t *reports, size_t n)
{
    return n ? (int)reports[0].fault : (int)UT_AUDIT_FAULT_NONE;
}

/* --- real table helpers -------------------------------------------------- */

#define REAL_COUNT 400

static element_t *new_element(int id)
{
    element_t *el = (element_t *)malloc(sizeof(element_t));
    if (!el) return NULL;
    memset(el, 0, sizeof(*el));
    el->id = id;
    return el;
}

static void register_real(registry *r, element_t *el)
{
    /* The same business object registers two distinct handles, each in
     * its own index.  Exact address + index is the only authorization. */
    reg_add(r, IDX_FIRST, el, &el->hh, (unsigned long)el->id, 1);
    reg_add(r, IDX_SECOND, el, &el->hh2, (unsigned long)el->id, 1);
}

/* --- synthetic stand-in fixtures (no production table is modified) ------ */

#define SYNTH_BUCKETS 8u
#define SYNTH_MEMBERS 4

struct synth {
    UT_hash_table   tbl;
    UT_hash_bucket  bk[SYNTH_BUCKETS];
    UT_hash_handle  h[SYNTH_MEMBERS];
    char            obj[SYNTH_MEMBERS][16];
};

static void synth_build_clean(registry *r, struct synth *s)
{
    unsigned i;
    memset(s, 0, sizeof(*s));
    s->tbl.num_buckets = SYNTH_BUCKETS;
    s->tbl.buckets = s->bk;
    s->tbl.num_items = SYNTH_MEMBERS;

    for (i = 0; i < SYNTH_MEMBERS; ++i) {
        s->h[i].tbl = &s->tbl;
        s->h[i].hashv = 0u; /* HASH_TO_BKT(0, 8) == 0 */
        s->h[i].prev = (i == 0) ? NULL : (void *)s->obj[i - 1];
        s->h[i].next = (i + 1 == SYNTH_MEMBERS) ? NULL : (void *)s->obj[i + 1];
        reg_add(r, IDX_SYNTH, s->obj[i], &s->h[i], 5001ul + i, 1);
    }
    /* bucket 0 holds all four handles, reverse links intact */
    for (i = 0; i < SYNTH_MEMBERS; ++i) {
        s->h[i].hh_prev = (i == 0) ? NULL : &s->h[i - 1];
        s->h[i].hh_next = (i + 1 == SYNTH_MEMBERS) ? NULL : &s->h[i + 1];
    }
    s->bk[0].hh_head = &s->h[0];
    s->bk[0].count = SYNTH_MEMBERS;
    reg_add_table(r, IDX_SYNTH, &s->tbl, s->bk, SYNTH_BUCKETS, 0);
}

/* ============================ dual_index ================================= */

static int case_dual_index_clean(void)
{
    registry r;
    element_t *head1 = NULL, *head2 = NULL;
    element_t *held[REAL_COUNT];
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;
    uthash_audit_record_t rec;
    int i;

    reg_reset(&r);
    for (i = 0; i < REAL_COUNT; ++i) {
        element_t *el = new_element(i);
        TASK_CHECK(el != NULL);
        held[i] = el;
        HASH_ADD(hh, head1, id, sizeof(int), el);
        HASH_ADD(hh2, head2, id, sizeof(int), el);
        TASK_CHECK(el->oom == 0);
        register_real(&r, el);
    }
    TASK_CHECK(HASH_COUNT(head1) == REAL_COUNT);
    TASK_CHECK(HASH_COUNT(head2) == REAL_COUNT);
    /* real additions really did expand the tables */
    TASK_CHECK(head1->hh.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);
    TASK_CHECK(head2->hh.tbl->num_buckets > HASH_INITIAL_NUM_BUCKETS);

    reg_add_table(&r, IDX_FIRST, head1->hh.tbl,
                  head1->hh.tbl->buckets, head1->hh.tbl->num_buckets, 0);
    reg_add_table(&r, IDX_SECOND, head2->hh2.tbl,
                  head2->hh2.tbl->buckets, head2->hh2.tbl->num_buckets, 0);

    {
        size_t mark = r.ledger_n;
        run_audit(head1, IDX_FIRST, &r, 100000, &res, reps);
        TASK_CHECK(res.reports_count == 0);
        TASK_CHECK(res.items == REAL_COUNT);
        TASK_CHECK(res.order_done && res.buckets_done &&
                   res.membership_done);
        TASK_CHECK(!res.truncated);
        TASK_CHECK(ledger_all_index(&r, mark, IDX_FIRST));
        /* every charged read is either a granted record or a registered
         * bucket header */
        TASK_CHECK(r.ledger_n - mark + res.buckets_seen ==
                   res.reads_used);
    }

    {
        size_t mark = r.ledger_n;
        run_audit(head2, IDX_SECOND, &r, 100000, &res, reps);
        TASK_CHECK(res.reports_count == 0);
        TASK_CHECK(res.items == REAL_COUNT);
        TASK_CHECK(res.order_done && res.buckets_done &&
                   res.membership_done);
        TASK_CHECK(ledger_all_index(&r, mark, IDX_SECOND));
    }

    /* a legal handle from the other index is not authorization here */
    TASK_CHECK(cb_handle(&r, &held[0]->hh2, IDX_FIRST, &rec) == 0);
    TASK_CHECK(cb_handle(&r, &held[0]->hh, IDX_SECOND, &rec) == 0);
    TASK_CHECK(cb_object(&r, held[0], IDX_FIRST, &rec) == 1);
    TASK_CHECK(rec.hh == &held[0]->hh);
    TASK_CHECK(cb_object(&r, held[0], IDX_SECOND, &rec) == 1);
    TASK_CHECK(rec.hh == &held[0]->hh2);

    HASH_CLEAR(hh, head1);
    HASH_CLEAR(hh2, head2);
    for (i = 0; i < REAL_COUNT; ++i) free(held[i]);
    return 0;
}

/* ============================== rollback ================================= */

#define ROLLBACK_TARGET 200
#define ROLLBACK_MAX 800

static int case_rollback_expansion(void)
{
    registry r;
    element_t *head1 = NULL, *head2 = NULL;
    element_t *held[ROLLBACK_MAX];
    element_t *failed = NULL;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;
    unsigned buckets_at_failure;
    int n = 0;
    int i;

    reg_reset(&r);
    arm_fail = 0;
    oom_seen = 0;

    for (i = 0; i < ROLLBACK_TARGET; ++i) {
        element_t *el = new_element(i);
        TASK_CHECK(el != NULL);
        held[n++] = el;
        HASH_ADD(hh, head1, id, sizeof(int), el);
        HASH_ADD(hh2, head2, id, sizeof(int), el);
        TASK_CHECK(el->oom == 0);
        register_real(&r, el);
    }

    /* Arm exactly one expansion allocation: the next bucket array must
     * be twice the currently registered bucket count. */
    fail_size = (size_t)head1->hh.tbl->num_buckets * 2U *
                sizeof(UT_hash_bucket);
    arm_fail = 1;
    oom_seen = 0;
    while (!oom_seen && i < ROLLBACK_MAX) {
        element_t *el = new_element(i);
        TASK_CHECK(el != NULL);
        HASH_ADD(hh, head1, id, sizeof(int), el);
        if (oom_seen) {
            failed = el;
            break;
        }
        held[n++] = el;
        HASH_ADD(hh2, head2, id, sizeof(int), el);
        register_real(&r, el);
        ++i;
    }
    TASK_CHECK(failed != NULL);            /* a real expansion was denied */
    TASK_CHECK(arm_fail == 0);
    TASK_CHECK(failed->hh.tbl == NULL);    /* production rollback result   */
    TASK_CHECK(failed->oom == 1);
    TASK_CHECK(HASH_COUNT(head1) == (unsigned)n);
    buckets_at_failure = head1->hh.tbl->num_buckets;

    /* every previously accepted member remains findable in both indexes */
    for (i = 0; i < n; ++i) {
        element_t *found = NULL;
        int want = held[i]->id;
        HASH_FIND_INT(head1, &want, found);
        TASK_CHECK(found == held[i]);
        HASH_FIND(hh2, head2, &want, sizeof(int), found);
        TASK_CHECK(found == held[i]);
    }

    /* refresh registration against the live (post-rollback) metadata */
    reg_add_table(&r, IDX_FIRST, head1->hh.tbl,
                  head1->hh.tbl->buckets, head1->hh.tbl->num_buckets, 0);
    reg_add_table(&r, IDX_SECOND, head2->hh2.tbl,
                  head2->hh2.tbl->buckets, head2->hh2.tbl->num_buckets, 0);

    /* failed index: full member universe still matches after rollback */
    run_audit(head1, IDX_FIRST, &r, 100000, &res, reps);
    TASK_CHECK(res.reports_count == 0);
    TASK_CHECK(res.items == (unsigned)n);
    TASK_CHECK(res.order_done && res.buckets_done && res.membership_done);

    /* the other table, sharing the objects, was never affected */
    TASK_CHECK(HASH_COUNT(head2) == (unsigned)n);
    run_audit(head2, IDX_SECOND, &r, 100000, &res, reps);
    TASK_CHECK(res.reports_count == 0);
    TASK_CHECK(res.items == (unsigned)n);
    TASK_CHECK(res.order_done && res.buckets_done && res.membership_done);

    /* restore the resource: re-add the rolled-back member and keep
     * growing until a real expansion succeeds on the first index */
    failed->oom = 0;
    HASH_ADD(hh, head1, id, sizeof(int), failed);
    TASK_CHECK(failed->oom == 0);
    TASK_CHECK(failed->hh.tbl != NULL);
    HASH_ADD(hh2, head2, id, sizeof(int), failed);
    held[n++] = failed;
    register_real(&r, failed);

    while (i + 1 < ROLLBACK_MAX &&
           head1->hh.tbl->num_buckets == buckets_at_failure) {
        element_t *el;
        ++i;
        el = new_element(i);
        TASK_CHECK(el != NULL);
        HASH_ADD(hh, head1, id, sizeof(int), el);
        HASH_ADD(hh2, head2, id, sizeof(int), el);
        TASK_CHECK(el->oom == 0);
        held[n++] = el;
        register_real(&r, el);
    }
    TASK_CHECK(head1->hh.tbl->num_buckets > buckets_at_failure);
    TASK_CHECK(HASH_COUNT(head1) == (unsigned)n);
    TASK_CHECK(HASH_COUNT(head2) == (unsigned)n);

    /* expansion replaced the bucket arrays: re-register before auditing */
    reg_add_table(&r, IDX_FIRST, head1->hh.tbl,
                  head1->hh.tbl->buckets, head1->hh.tbl->num_buckets, 0);
    reg_add_table(&r, IDX_SECOND, head2->hh2.tbl,
                  head2->hh2.tbl->buckets, head2->hh2.tbl->num_buckets, 0);

    run_audit(head1, IDX_FIRST, &r, 100000, &res, reps);
    TASK_CHECK(res.reports_count == 0);
    TASK_CHECK(res.items == (unsigned)n);
    TASK_CHECK(res.order_done && res.buckets_done && res.membership_done);
    run_audit(head2, IDX_SECOND, &r, 100000, &res, reps);
    TASK_CHECK(res.reports_count == 0);
    TASK_CHECK(res.items == (unsigned)n);
    TASK_CHECK(res.order_done && res.buckets_done && res.membership_done);

    HASH_CLEAR(hh, head1);
    HASH_CLEAR(hh2, head2);
    for (i = 0; i < n; ++i) free(held[i]);
    return 0;
}

/* =========================== unknown_records ============================ */

static int case_unknown_table(void)
{
    registry r;
    struct synth s;
    UT_hash_table rogue;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    memset(&rogue, 0, sizeof(rogue));
    s.h[0].tbl = &rogue; /* head names a table that was never registered */

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_UNKNOWN_TABLE);
    TASK_CHECK(res.buckets_seen == 0);
    TASK_CHECK(res.reads_used == 1);
    TASK_CHECK(!ledger_granted(&r, (const void *)&rogue));
    return 0;
}

static int case_unknown_bucket_array(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;
    size_t i;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* registry knows the table but refuses this bucket array */
    for (i = 0; i < r.table_n; ++i) r.tables[i].deny_buckets = 1;

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_UNKNOWN_BUCKETS);
    TASK_CHECK(res.buckets_seen == 0);
    TASK_CHECK(!ledger_granted(&r, (const void *)s.bk));
    return 0;
}

static int case_bucket_range_mismatch(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;
    size_t i;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* registered range is smaller than what the table claims: the audit
     * must stop, never extend its reads to the claimed capacity */
    for (i = 0; i < r.table_n; ++i) r.tables[i].num_buckets = 4u;

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_BUCKET_RANGE);
    TASK_CHECK(res.buckets_seen == 0);
    TASK_CHECK(res.order_done == 0 && res.buckets_done == 0);
    return 0;
}

static int case_unknown_order_reference(void)
{
    registry r;
    struct synth s;
    const void *bogus = (const void *)(uintptr_t)0x77770001u;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.h[SYNTH_MEMBERS - 1].next = (void *)bogus; /* unregistered object */

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_UNKNOWN_ORDER_REF);
    TASK_CHECK(res.buckets_seen == 0);
    TASK_CHECK(!ledger_granted(&r, bogus));
    /* the denied final step is charged as an attempted read but granted
     * nothing, so grants plus bucket headers cannot exceed the budget */
    TASK_CHECK(r.ledger_n + res.buckets_seen <= res.reads_used);
    return 0;
}

static int case_unknown_bucket_reference(void)
{
    registry r;
    struct synth s;
    const UT_hash_handle *bogus =
        (const UT_hash_handle *)(uintptr_t)0x77770002u;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.h[SYNTH_MEMBERS - 1].hh_next = (UT_hash_handle *)bogus;

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_UNKNOWN_BUCKET_REF);
    TASK_CHECK(reps[0].bucket == 0);
    TASK_CHECK(!ledger_granted(&r, (const void *)bogus));
    TASK_CHECK(r.ledger_n + res.buckets_seen <= res.reads_used);
    return 0;
}

static int case_unreadable_record(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;
    size_t i;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* permission withdrawn for one registered member: same outcome as
     * an unknown reference, and its members are never read */
    for (i = 0; i < r.entry_n; ++i) {
        if (r.entries[i].object == s.obj[2]) r.entries[i].readable = 0;
    }

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_UNKNOWN_ORDER_REF);
    TASK_CHECK(!ledger_granted(&r, s.obj[2]));
    TASK_CHECK(r.ledger_n <= res.reads_used);
    return 0;
}

static int case_reverse_order_link(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* registered but wrong back reference */
    s.h[1].prev = (void *)s.obj[2];

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_REVERSE_LINK);
    TASK_CHECK(reps[0].business == 5002ul);
    return 0;
}

static int case_reverse_bucket_link(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.h[1].hh_prev = &s.h[2];

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_REVERSE_LINK);
    TASK_CHECK(reps[0].bucket == 0);
    return 0;
}

static int case_wrong_bucket_index(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.h[1].hashv = 3u; /* belongs in bucket 3, but is chained in bucket 0 */

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_BUCKET_INDEX);
    TASK_CHECK(reps[0].bucket == 0);
    TASK_CHECK(reps[0].business == 5002ul);
    return 0;
}

static int case_duplicate_order_member(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* loop back to the first member without touching a production table */
    s.h[1].next = (void *)s.obj[0];

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_DUPLICATE);
    return 0;
}

static int case_duplicate_bucket_member(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.h[0].hh_next = &s.h[0]; /* same handle twice on one bucket chain */

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_DUPLICATE);
    TASK_CHECK(reps[0].bucket == 0);
    return 0;
}

static int case_membership_divergence(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    /* order chain keeps all four; bucket chain silently drops member 1 */
    s.bk[0].hh_head = &s.h[0];
    s.h[0].hh_next = &s.h[2];
    s.h[2].hh_prev = &s.h[0];
    s.bk[0].count = 3;
    s.tbl.num_items = 3;

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_MEMBERSHIP);
    /* equal counts would not save us: order walked 4, buckets walked 3 */
    TASK_CHECK(res.items == 4);
    return 0;
}

static int case_bucket_count_mismatch(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    s.bk[0].count = 99; /* header lies; only four handles are chained */

    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_COUNT);
    TASK_CHECK(reps[0].bucket == 0);
    return 0;
}

static int case_budget_exhausted(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);

    /* only three approved reads: head authentication, then two order
     * members; facts gathered stay, the rest is reported unfinished */
    run_audit(s.obj[0], IDX_SYNTH, &r, 3, &res, reps);
    TASK_CHECK(res.truncated);
    TASK_CHECK(first_fault(reps, res.reports_count) ==
               UT_AUDIT_FAULT_BUDGET);
    TASK_CHECK(res.reads_used == 3);
    TASK_CHECK(res.items == 2);
    TASK_CHECK(!res.order_done);
    TASK_CHECK(!res.buckets_done);
    TASK_CHECK(!res.membership_done);
    TASK_CHECK(r.ledger_n <= res.reads_used);
    return 0;
}

static int case_clean_synth_passes(void)
{
    registry r;
    struct synth s;
    uthash_audit_report_t reps[REPORT_CAP];
    uthash_audit_result_t res;

    reg_reset(&r);
    synth_build_clean(&r, &s);
    run_audit(s.obj[0], IDX_SYNTH, &r, 100000, &res, reps);
    TASK_CHECK(res.reports_count == 0);
    TASK_CHECK(res.items == SYNTH_MEMBERS);
    TASK_CHECK(res.buckets_seen == SYNTH_BUCKETS);
    TASK_CHECK(res.order_done && res.buckets_done && res.membership_done);
    return 0;
}

/* --- registration -------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "dual_index", "clean_dual_index",       case_dual_index_clean },
    { "rollback", "controlled_expand_fail",   case_rollback_expansion },
    { "unknown_records", "clean_synth",       case_clean_synth_passes },
    { "unknown_records", "unknown_table",     case_unknown_table },
    { "unknown_records", "unknown_buckets",   case_unknown_bucket_array },
    { "unknown_records", "bucket_range",      case_bucket_range_mismatch },
    { "unknown_records", "unknown_order_ref", case_unknown_order_reference },
    { "unknown_records", "unknown_bucket_ref",case_unknown_bucket_reference },
    { "unknown_records", "unreadable_record", case_unreadable_record },
    { "unknown_records", "reverse_order",     case_reverse_order_link },
    { "unknown_records", "reverse_bucket",    case_reverse_bucket_link },
    { "unknown_records", "bucket_index",      case_wrong_bucket_index },
    { "unknown_records", "duplicate_order",   case_duplicate_order_member },
    { "unknown_records", "duplicate_bucket",  case_duplicate_bucket_member },
    { "unknown_records", "membership",        case_membership_divergence },
    { "unknown_records", "count_mismatch",    case_bucket_count_mismatch },
    { "unknown_records", "budget",            case_budget_exhausted },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
