/*
 * hash_audit.h - read-only, registration-gated integrity audit for uthash.
 *
 * This is the production investigation entry requested for uthash: it can be
 * called while the caller already holds the original table lock. It never
 * mutates a table and it never calls exit()/abort(); every inconsistency is
 * returned as ha_report_t evidence records.
 *
 * Trust model
 * -----------
 * The caller supplies ONE trusted ha_registry_t for ONE index. The registry
 * knows, for that index only:
 *   - the trusted table metadata address and bucket-array base/range,
 *   - the registered members, each with its business serial number, its
 *     object address (the identity used by the app-order chain) and its exact
 *     UT_hash_handle address (the identity used by the bucket chains).
 *
 * Every pointer-like value read out of the live chains is first handed to
 * the registry as a bare comparison key. A lookup that misses produces an
 * UNKNOWN_* report and the engine never dereferences that value and never
 * follows the branch through it. Only after a successful lookup does the
 * engine receive the registered object / exact handle / business number and
 * read the confirmed record's fields. In particular this header never uses
 * ELMT_FROM_HH / HH_FROM_ELMT or any member offset to turn a reference into
 * an object or handle: the registry is the sole authority for that pairing.
 *
 * The judgment itself lives in ha_audit_run_core() against a ha_source_t
 * vtable. The uthash adapter (ha_audit_run) and the independent integer
 * record-double driver (ha_audit_run_doubles) both feed that same core, so
 * the diagnostic categories are judged identically for real tables and for
 * standalone integer registrations.
 *
 * C99, header-only. Include "uthash.h" first (this header includes it).
 */
#ifndef HASH_AUDIT_H
#define HASH_AUDIT_H

#include "uthash.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An identity key: a raw address carried as an integer, or an arbitrary
 * integer identity in the record-double world. Keys are only ever compared
 * against registered identities; an unknown key is never dereferenced. */
typedef unsigned long ha_key_t;

#define HA_KEY_NULL        ((ha_key_t)0)
#define HA_BIZ_UNKNOWN     ((unsigned long)~0UL)
#define HA_BUCKET_NA       0xFFFFFFFFU
#define HA_BUDGET_UNLIMITED ((unsigned long)~0UL)

/* Fault classes carried in every evidence report. */
typedef enum ha_fault {
    HA_FAULT_NONE = 0,
    HA_FAULT_UNKNOWN_TABLE = 1,       /* live table != registered table      */
    HA_FAULT_UNKNOWN_BUCKETS = 2,     /* bucket array base not registered    */
    HA_FAULT_BUCKET_RANGE = 3,        /* bucket count/range/capacity mismatch*/
    HA_FAULT_UNKNOWN_ORDER_REF = 4,   /* order-chain object identity unknown */
    HA_FAULT_UNKNOWN_BUCKET_REF = 5,  /* bucket-chain handle identity unknown*/
    HA_FAULT_REVERSE_ORDER = 6,       /* app-order back pointer mismatch     */
    HA_FAULT_REVERSE_BUCKET = 7,      /* bucket-chain back pointer mismatch  */
    HA_FAULT_BUCKET_NUMBER = 8,       /* hashv does not map to chain bucket  */
    HA_FAULT_BUCKET_COUNT = 9,        /* bucket.count != counted chain length*/
    HA_FAULT_DUPLICATE = 10,          /* repeated member/key in a chain/set  */
    HA_FAULT_MEMBER_SET = 11,         /* confirmed member universe mismatch   */
    HA_FAULT_BUDGET = 12,             /* read budget exhausted; incomplete   */
    HA_FAULT_REGISTRY = 13            /* two identity indexes disagree       */
} ha_fault_t;

/* One evidence record. Reports contain ONLY these four facts. */
typedef struct ha_report {
    unsigned long business;  /* business serial; HA_BIZ_UNKNOWN if unconfirmed */
    unsigned      index;     /* index number supplied by the registration      */
    int           fault;     /* ha_fault_t                                     */
    unsigned      bucket;    /* bucket number; HA_BUCKET_NA when not applicable */
} ha_report_t;

/* Outcome counters / completion flags. */
typedef struct ha_result {
    unsigned long grants;        /* successful identity lookups through the gate */
    unsigned long reads;         /* approved record visits charged to budget     */
    size_t        reports;       /* reports actually stored                     */
    unsigned long accessed_n;    /* entries written to the access log            */
    unsigned long report_overflow;/* reports that did not fit the caller array  */
    int anchors_ok;              /* entry/table/buckets/range all verified       */
    int buckets_complete;        /* every bucket chain walked without a break   */
    int order_complete;          /* app-order chain walked to its terminator     */
    int set_match;               /* confirmed universe equals the registration   */
    int budget_stopped;          /* run stopped because the read budget ran out  */
    int complete;                /* all phases finished with no fault/budget stop */
} ha_result_t;

/* Caller-owned storage and policy for one audit run. */
typedef struct ha_audit_opts {
    ha_report_t *reports;                 /* required, report_cap entries      */
    size_t       report_cap;
    unsigned long budget;                 /* HA_BUDGET_UNLIMITED for no cap     */

    /* Every permitted (registered) object visit is appended here with its
     * business serial. This is the access evidence: an entry exists only for
     * a lookup that succeeded and whose read was charged. NULL disables. */
    unsigned long *accessed;
    size_t          accessed_cap;

    /* Scratch sets of business ids confirmed by each chain family. Required
     * for the member-set comparison; capacities must be >= member count. */
    unsigned long *seen_bucket;
    size_t          seen_bucket_cap;
    unsigned long *seen_order;
    size_t          seen_order_cap;

    /* Scratch per-chain visited identity keys for duplicate/cycle detection;
     * capacity must be >= registered member count + 1. */
    ha_key_t      *chain_keys;
    size_t         chain_keys_cap;

    ha_result_t   *result;                /* may be NULL */
} ha_audit_opts_t;

/* Opaque resolved record token: a ha_member_t* for the uthash backend or a
 * ha_drecord_t* for the double backend. The core never inspects the token
 * except through the source callbacks. */
typedef const void *ha_token_t;

/* Backend interface. The core performs all gating/ordering/judgment; a
 * backend only resolves bare keys and reads fields of resolved tokens. */
typedef struct ha_source {
    void *ctx;
    unsigned index;

    /* Raw entry identities passed to the audit entry. */
    ha_key_t entry_object_key;
    ha_key_t entry_handle_key;

    /* Trusted anchor facts from the registration. */
    ha_key_t reg_table_key;
    ha_key_t reg_buckets_key;
    unsigned reg_num_buckets;
    unsigned bucket_capacity;

    /* Approved anchor reads (invoked only after entry gating succeeds). */
    ha_key_t (*entry_table)(void *ctx, ha_token_t entry);
    ha_key_t (*table_buckets)(void *ctx, ha_key_t table);
    unsigned (*table_num_buckets)(void *ctx, ha_key_t table);

    /* Confirmed bucket-array reads within the validated range. */
    ha_key_t  (*bucket_head)(void *ctx, unsigned b);
    unsigned  (*bucket_count)(void *ctx, unsigned b); /* may be NULL */

    /* Identity gates: raw comparison key -> registered token, or NULL.
     * Implementations must not dereference the key. */
    ha_token_t (*resolve_object)(void *ctx, ha_key_t key);
    ha_token_t (*resolve_handle)(void *ctx, ha_key_t key);

    /* Facts and approved field reads of a resolved token. */
    unsigned long (*token_business)(void *ctx, ha_token_t t);
    ha_key_t      (*order_prev)(void *ctx, ha_token_t t);   /* object key */
    ha_key_t      (*order_next)(void *ctx, ha_token_t t);   /* object key */
    ha_key_t      (*bucket_prev)(void *ctx, ha_token_t t);  /* handle key */
    ha_key_t      (*bucket_next)(void *ctx, ha_token_t t);  /* handle key */
    unsigned      (*hashv)(void *ctx, ha_token_t t);
    void          (*on_access)(void *ctx, ha_token_t t);    /* may be NULL */

    /* Registered membership for the full-set comparison. */
    size_t       (*member_count)(void *ctx);
    ha_token_t  (*member_at)(void *ctx, size_t i);
} ha_source_t;

/* ------------------------------------------------------------------ */
/* Generic judgment core                                               */
/* ------------------------------------------------------------------ */

typedef struct ha_session {
    unsigned index;
    ha_report_t *rep;
    size_t rep_cap, rep_n, rep_overflow;
    unsigned long budget, reads, grants;
    unsigned long *acc;
    size_t acc_cap, acc_n;
    unsigned long *sb; size_t sb_cap, sb_n;
    unsigned long *so; size_t so_cap, so_n;
    ha_key_t *ck; size_t ck_cap;
    int anchors_ok, bucket_ok, order_ok, set_ok, budget_stop;
} ha_session_t;

static void ha_emit(ha_session_t *s, unsigned long business, int fault,
                    unsigned bucket) {
    if (s->rep_n < s->rep_cap) {
        ha_report_t *r = &s->rep[s->rep_n++];
        r->business = business;
        r->index = s->index;
        r->fault = fault;
        r->bucket = bucket;
    } else {
        s->rep_overflow++;
    }
}

static int ha_set_contains(const unsigned long *set, size_t n,
                           unsigned long value) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (set[i] == value) return 1;
    return 0;
}

/* Returns 1 when the read is charged; 0 when the budget is exhausted (the
 * BUDGET evidence record has already been emitted). */
static int ha_charge(ha_session_t *s) {
    if (s->budget != HA_BUDGET_UNLIMITED && s->reads >= s->budget) {
        s->budget_stop = 1;
        return 0;
    }
    s->reads++;
    return 1;
}

static void ha_log_access(ha_session_t *s, unsigned long business) {
    if (s->acc != NULL && s->acc_n < s->acc_cap)
        s->acc[s->acc_n++] = business;
}

/*
 * Run the shared judgment. Returns the number of evidence reports stored
 * (>= 0), or -1 for invalid arguments / undersized caller scratch.
 */
static int ha_audit_run_core(const ha_source_t *src, const ha_audit_opts_t *o) {
    ha_session_t s;
    size_t mc;
    size_t i;

    if (src == NULL || o == NULL || o->reports == NULL || o->report_cap == 0)
        return -1;
    if (src->resolve_object == NULL || src->resolve_handle == NULL ||
        src->entry_table == NULL || src->table_buckets == NULL ||
        src->table_num_buckets == NULL || src->bucket_head == NULL ||
        src->token_business == NULL || src->order_prev == NULL ||
        src->order_next == NULL || src->bucket_prev == NULL ||
        src->bucket_next == NULL || src->hashv == NULL ||
        src->member_count == NULL || src->member_at == NULL)
        return -1;
    if (o->seen_bucket == NULL || o->seen_order == NULL ||
        o->chain_keys == NULL)
        return -1;

    mc = src->member_count(src->ctx);
    if (o->seen_bucket_cap < mc || o->seen_order_cap < mc ||
        o->chain_keys_cap < mc + 1U)
        return -1;

    memset(&s, 0, sizeof(s));
    s.index = src->index;
    s.rep = o->reports;
    s.rep_cap = o->report_cap;
    s.budget = o->budget;
    s.acc = o->accessed;
    s.acc_cap = o->accessed_cap;
    s.sb = o->seen_bucket;
    s.sb_cap = o->seen_bucket_cap;
    s.so = o->seen_order;
    s.so_cap = o->seen_order_cap;
    s.ck = o->chain_keys;
    s.ck_cap = o->chain_keys_cap;
    s.bucket_ok = 1;
    s.order_ok = 1;
    s.set_ok = 1;

    /* ---- Phase 0: verify entry head, table, bucket base and range ---- */
    {
        ha_token_t te = src->resolve_object(src->ctx, src->entry_object_key);
        ha_token_t th;
        unsigned long entry_biz;
        ha_key_t live_table, live_buckets;
        unsigned live_nb;

        if (te == NULL) {
            ha_emit(&s, HA_BIZ_UNKNOWN, HA_FAULT_UNKNOWN_ORDER_REF,
                    HA_BUCKET_NA);
            goto ha_audit_done;
        }
        th = src->resolve_handle(src->ctx, src->entry_handle_key);
        s.grants += 2;
        if (th == NULL) {
            ha_emit(&s, src->token_business(src->ctx, te),
                    HA_FAULT_UNKNOWN_BUCKET_REF, HA_BUCKET_NA);
            goto ha_audit_done;
        }
        if (te != th) {
            ha_emit(&s, HA_BIZ_UNKNOWN, HA_FAULT_REGISTRY, HA_BUCKET_NA);
            goto ha_audit_done;
        }
        entry_biz = src->token_business(src->ctx, th);

        /* These reads happen only through the identity just confirmed. */
        live_table = src->entry_table(src->ctx, th);
        if (live_table != src->reg_table_key) {
            ha_emit(&s, entry_biz, HA_FAULT_UNKNOWN_TABLE, HA_BUCKET_NA);
            goto ha_audit_done;
        }
        live_buckets = src->table_buckets(src->ctx, live_table);
        if (live_buckets != src->reg_buckets_key) {
            ha_emit(&s, entry_biz, HA_FAULT_UNKNOWN_BUCKETS, HA_BUCKET_NA);
            goto ha_audit_done;
        }
        live_nb = src->table_num_buckets(src->ctx, live_table);
        if (live_nb == 0U || live_nb != src->reg_num_buckets ||
            live_nb > src->bucket_capacity ||
            src->reg_num_buckets > src->bucket_capacity) {
            /* Count/range vs applied capacity disagreement: never extend
             * the read on our own. */
            ha_emit(&s, entry_biz, HA_FAULT_BUCKET_RANGE, HA_BUCKET_NA);
            goto ha_audit_done;
        }
        s.anchors_ok = 1;

        /* ---- Phase 1: every real bucket chain (handle identities) ---- */
        for (i = 0; i < live_nb; ++i) {
            unsigned b = (unsigned)i;
            size_t chain_n = 0;
            unsigned chain_len = 0;
            ha_key_t cur = src->bucket_head(src->ctx, b);
            ha_key_t prev_key = HA_KEY_NULL;

            while (cur != HA_KEY_NULL) {
                ha_token_t t = src->resolve_handle(src->ctx, cur);
                unsigned long biz;
                ha_key_t bp, bn;
                unsigned hv;
                int repeat = 0;
                size_t k;

                s.grants++;
                if (t == NULL) {
                    /* Unknown bucket reference: evidence only, do not
                     * dereference cur and do not follow its branch. */
                    ha_emit(&s, HA_BIZ_UNKNOWN,
                            HA_FAULT_UNKNOWN_BUCKET_REF, b);
                    s.bucket_ok = 0;
                    break;
                }
                if (!ha_charge(&s)) {
                    ha_emit(&s, src->token_business(src->ctx, t),
                            HA_FAULT_BUDGET, b);
                    goto ha_audit_done;
                }
                if (src->on_access != NULL)
                    src->on_access(src->ctx, t);
                biz = src->token_business(src->ctx, t);
                ha_log_access(&s, biz);

                for (k = 0; k < chain_n; ++k)
                    if (s.ck[k] == cur) { repeat = 1; break; }
                if (repeat) {
                    ha_emit(&s, biz, HA_FAULT_DUPLICATE, b);
                    s.bucket_ok = 0;
                    break;
                }
                s.ck[chain_n++] = cur;
                chain_len++;

                if (ha_set_contains(s.sb, s.sb_n, biz)) {
                    ha_emit(&s, biz, HA_FAULT_DUPLICATE, b);
                    s.bucket_ok = 0;
                } else if (s.sb_n < s.sb_cap) {
                    s.sb[s.sb_n++] = biz;
                }

                bp = src->bucket_prev(src->ctx, t);
                bn = src->bucket_next(src->ctx, t);
                hv = src->hashv(src->ctx, t);

                if (bp != prev_key)
                    ha_emit(&s, biz, HA_FAULT_REVERSE_BUCKET, b);
                if ((hv & (live_nb - 1U)) != b)
                    ha_emit(&s, biz, HA_FAULT_BUCKET_NUMBER, b);

                prev_key = cur;
                cur = bn;
            }

            if (src->bucket_count != NULL) {
                unsigned bc = src->bucket_count(src->ctx, b);
                if (bc != chain_len)
                    ha_emit(&s, HA_BIZ_UNKNOWN, HA_FAULT_BUCKET_COUNT, b);
            }
        }

        /* ---- Phase 2: app-order chain (object identities) ---- */
        {
            size_t chain_n = 0;
            ha_key_t cur = src->entry_object_key;
            ha_key_t prev_key = HA_KEY_NULL;

            while (cur != HA_KEY_NULL) {
                ha_token_t t = src->resolve_object(src->ctx, cur);
                unsigned long biz;
                ha_key_t op, on;
                int repeat = 0;
                size_t k;

                s.grants++;
                if (t == NULL) {
                    ha_emit(&s, HA_BIZ_UNKNOWN,
                            HA_FAULT_UNKNOWN_ORDER_REF, HA_BUCKET_NA);
                    s.order_ok = 0;
                    break;
                }
                if (!ha_charge(&s)) {
                    ha_emit(&s, src->token_business(src->ctx, t),
                            HA_FAULT_BUDGET, HA_BUCKET_NA);
                    goto ha_audit_done;
                }
                if (src->on_access != NULL)
                    src->on_access(src->ctx, t);
                biz = src->token_business(src->ctx, t);
                ha_log_access(&s, biz);

                for (k = 0; k < chain_n; ++k)
                    if (s.ck[k] == cur) { repeat = 1; break; }
                if (repeat) {
                    ha_emit(&s, biz, HA_FAULT_DUPLICATE, HA_BUCKET_NA);
                    s.order_ok = 0;
                    break;
                }
                s.ck[chain_n++] = cur;

                if (ha_set_contains(s.so, s.so_n, biz)) {
                    ha_emit(&s, biz, HA_FAULT_DUPLICATE, HA_BUCKET_NA);
                    s.order_ok = 0;
                } else if (s.so_n < s.so_cap) {
                    s.so[s.so_n++] = biz;
                }

                op = src->order_prev(src->ctx, t);
                on = src->order_next(src->ctx, t);

                if (op != prev_key)
                    ha_emit(&s, biz, HA_FAULT_REVERSE_ORDER, HA_BUCKET_NA);

                prev_key = cur;
                cur = on;
            }
        }

        /* ---- Phase 3: full member-set match (ids, not counts) ---- */
        for (i = 0; i < mc; ++i) {
            ha_token_t m = src->member_at(src->ctx, i);
            unsigned long biz = src->token_business(src->ctx, m);
            if (!ha_set_contains(s.sb, s.sb_n, biz)) {
                ha_emit(&s, biz, HA_FAULT_MEMBER_SET, HA_BUCKET_NA);
                s.set_ok = 0;
            }
            if (!ha_set_contains(s.so, s.so_n, biz)) {
                ha_emit(&s, biz, HA_FAULT_MEMBER_SET, HA_BUCKET_NA);
                s.set_ok = 0;
            }
        }
        for (i = 0; i < s.sb_n; ++i) {
            if (!ha_set_contains(s.so, s.so_n, s.sb[i])) {
                ha_emit(&s, s.sb[i], HA_FAULT_MEMBER_SET, HA_BUCKET_NA);
                s.set_ok = 0;
            }
        }
        for (i = 0; i < s.so_n; ++i) {
            if (!ha_set_contains(s.sb, s.sb_n, s.so[i])) {
                ha_emit(&s, s.so[i], HA_FAULT_MEMBER_SET, HA_BUCKET_NA);
                s.set_ok = 0;
            }
        }
    }

ha_audit_done:
    if (o->result != NULL) {
        ha_result_t *r = o->result;
        memset(r, 0, sizeof(*r));
        r->grants = s.grants;
        r->reads = s.reads;
        r->reports = s.rep_n;
        r->accessed_n = s.acc_n;
        r->report_overflow = s.rep_overflow;
        r->anchors_ok = s.anchors_ok;
        r->buckets_complete = s.bucket_ok;
        r->order_complete = s.order_ok;
        r->set_match = s.set_ok;
        r->budget_stopped = s.budget_stop;
        r->complete = s.anchors_ok && s.bucket_ok && s.order_ok &&
                       s.set_ok && !s.budget_stop && s.rep_overflow == 0;
    }
    return (int)s.rep_n;
}

/* ================================================================== */
/* Backend 1: trusted per-index uthash registration                    */
/* ================================================================== */

/* One registered member of ONE index. The pairing of object address and
 * exact handle is supplied by the caller's registration, never derived via
 * ELMT_FROM_HH/HH_FROM_ELMT or offsets. */
typedef struct ha_member {
    unsigned long          business;  /* caller-assigned business serial */
    const void            *object;    /* object base address (order id)   */
    const UT_hash_handle  *hh;        /* exact handle (bucket id)         */
} ha_member_t;

/* Trusted registration for a single index. */
typedef struct ha_registry {
    unsigned                index;
    const ha_member_t      *members;
    size_t                  member_count;
    const UT_hash_table    *table;          /* trusted table metadata addr  */
    const UT_hash_bucket   *buckets;         /* trusted bucket array base    */
    unsigned                num_buckets;    /* trusted valid bucket range   */
    unsigned                bucket_capacity;/* applied allocation capacity  */
} ha_registry_t;

/* Registration lookup by object identity (order-chain references). The key
 * is compared as a bare value; an unknown key returns NULL and is never
 * dereferenced. */
static const ha_member_t *
ha_registry_lookup_object(const ha_registry_t *r, ha_key_t key) {
    size_t i;
    if (r == NULL || r->members == NULL) return NULL;
    for (i = 0; i < r->member_count; ++i) {
        if ((ha_key_t)r->members[i].object == key)
            return &r->members[i];
    }
    return NULL;
}

/* Registration lookup by exact handle identity (bucket-chain references). */
static const ha_member_t *
ha_registry_lookup_handle(const ha_registry_t *r, ha_key_t key) {
    size_t i;
    if (r == NULL || r->members == NULL) return NULL;
    for (i = 0; i < r->member_count; ++i) {
        if ((ha_key_t)r->members[i].hh == key)
            return &r->members[i];
    }
    return NULL;
}

/* --- uthash source callbacks --- */

static ha_token_t ha_reg_resolve_object(void *ctx, ha_key_t key) {
    return (ha_token_t)ha_registry_lookup_object((const ha_registry_t *)ctx, key);
}
static ha_token_t ha_reg_resolve_handle(void *ctx, ha_key_t key) {
    return (ha_token_t)ha_registry_lookup_handle((const ha_registry_t *)ctx, key);
}
static unsigned long ha_reg_business(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_member_t *)t)->business;
}
static ha_key_t ha_reg_entry_table(void *ctx, ha_token_t t) {
    (void)ctx;
    return (ha_key_t)((const ha_member_t *)t)->hh->tbl;
}
static ha_key_t ha_reg_table_buckets(void *ctx, ha_key_t table) {
    (void)ctx;
    return (ha_key_t)((const UT_hash_table *)table)->buckets;
}
static unsigned ha_reg_table_num(void *ctx, ha_key_t table) {
    (void)ctx;
    return ((const UT_hash_table *)table)->num_buckets;
}
static ha_key_t ha_reg_bucket_head(void *ctx, unsigned b) {
    const ha_registry_t *r = (const ha_registry_t *)ctx;
    return (ha_key_t)r->buckets[b].hh_head;
}
static unsigned ha_reg_bucket_count(void *ctx, unsigned b) {
    const ha_registry_t *r = (const ha_registry_t *)ctx;
    return r->buckets[b].count;
}
static ha_key_t ha_reg_order_prev(void *ctx, ha_token_t t) {
    (void)ctx;
    return (ha_key_t)((const ha_member_t *)t)->hh->prev;
}
static ha_key_t ha_reg_order_next(void *ctx, ha_token_t t) {
    (void)ctx;
    return (ha_key_t)((const ha_member_t *)t)->hh->next;
}
static ha_key_t ha_reg_bucket_prev(void *ctx, ha_token_t t) {
    (void)ctx;
    return (ha_key_t)((const ha_member_t *)t)->hh->hh_prev;
}
static ha_key_t ha_reg_bucket_next(void *ctx, ha_token_t t) {
    (void)ctx;
    return (ha_key_t)((const ha_member_t *)t)->hh->hh_next;
}
static unsigned ha_reg_hashv(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_member_t *)t)->hh->hashv;
}
static size_t ha_reg_member_count(void *ctx) {
    return ((const ha_registry_t *)ctx)->member_count;
}
static ha_token_t ha_reg_member_at(void *ctx, size_t i) {
    const ha_registry_t *r = (const ha_registry_t *)ctx;
    return (ha_token_t *)&r->members[i];
}

/*
 * Read-only audit entry for a real uthash index.
 *
 * reg          : trusted registration for THIS index only.
 * live_head    : the current head element pointer passed to HASH_* (object
 *                address of the first app-order member).
 * live_entry_hh: the exact UT_hash_handle used for that head in this index
 *                (i.e. &live_head-><this index's handle field>).
 * opts         : report storage, budget and scratch (see ha_audit_opts_t).
 *
 * The caller must hold the lock protecting the table for the duration.
 * Returns the number of evidence reports, or -1 on bad arguments.
 */
static int ha_audit_run(const ha_registry_t *reg,
                        const void *live_head,
                        const UT_hash_handle *live_entry_hh,
                        const ha_audit_opts_t *opts) {
    ha_source_t src;
    if (reg == NULL || live_head == NULL || live_entry_hh == NULL ||
        opts == NULL || reg->members == NULL || reg->member_count == 0 ||
        reg->table == NULL || reg->buckets == NULL)
        return -1;

    memset(&src, 0, sizeof(src));
    src.ctx = (void *)reg;
    src.index = reg->index;
    src.entry_object_key = (ha_key_t)live_head;
    src.entry_handle_key = (ha_key_t)live_entry_hh;
    src.reg_table_key = (ha_key_t)reg->table;
    src.reg_buckets_key = (ha_key_t)reg->buckets;
    src.reg_num_buckets = reg->num_buckets;
    src.bucket_capacity = reg->bucket_capacity;
    src.entry_table = ha_reg_entry_table;
    src.table_buckets = ha_reg_table_buckets;
    src.table_num_buckets = ha_reg_table_num;
    src.bucket_head = ha_reg_bucket_head;
    src.bucket_count = ha_reg_bucket_count;
    src.resolve_object = ha_reg_resolve_object;
    src.resolve_handle = ha_reg_resolve_handle;
    src.token_business = ha_reg_business;
    src.order_prev = ha_reg_order_prev;
    src.order_next = ha_reg_order_next;
    src.bucket_prev = ha_reg_bucket_prev;
    src.bucket_next = ha_reg_bucket_next;
    src.hashv = ha_reg_hashv;
    src.on_access = NULL;
    src.member_count = ha_reg_member_count;
    src.member_at = ha_reg_member_at;

    return ha_audit_run_core(&src, opts);
}

/* ================================================================== */
/* Backend 2: independent integer registration + record doubles      */
/* ================================================================== */

/* A record double: all chain relationships are plain integer keys. The
 * engine never dereferences these keys as addresses in this backend. */
typedef struct ha_drecord {
    unsigned long business;
    ha_key_t object_key;   /* identity seen on the order chain */
    ha_key_t handle_key;   /* identity seen on the bucket chain */
    ha_key_t order_prev;
    ha_key_t order_next;
    ha_key_t bucket_prev;
    ha_key_t bucket_next;
    unsigned hashv;
    unsigned accesses;     /* instrumentation: charged inspections */
} ha_drecord_t;

/* Integer world describing one index for the shared judgment. */
typedef struct ha_dworld {
    unsigned index;
    ha_drecord_t *records;
    size_t record_count;

    ha_key_t entry_object_key;
    ha_key_t entry_handle_key;

    ha_key_t reg_table_key;
    ha_key_t live_table_key;
    ha_key_t reg_buckets_key;
    ha_key_t live_buckets_key;
    unsigned reg_num_buckets;
    unsigned live_num_buckets;
    unsigned bucket_capacity;

    ha_key_t *bucket_heads;   /* [live_num_buckets] */
    unsigned *bucket_counts;  /* optional [live_num_buckets] */

    /* Optional log of every raw key handed to a resolver (comparison keys). */
    ha_key_t *query_log;
    size_t query_log_cap;
    size_t query_log_n;
} ha_dworld_t;

static ha_token_t ha_d_resolve_object(void *ctx, ha_key_t key) {
    ha_dworld_t *w = (ha_dworld_t *)ctx;
    size_t i;
    if (w->query_log != NULL && w->query_log_n < w->query_log_cap)
        w->query_log[w->query_log_n++] = key;
    for (i = 0; i < w->record_count; ++i)
        if (w->records[i].object_key == key)
            return (ha_token_t *)&w->records[i];
    return NULL;
}
static ha_token_t ha_d_resolve_handle(void *ctx, ha_key_t key) {
    ha_dworld_t *w = (ha_dworld_t *)ctx;
    size_t i;
    if (w->query_log != NULL && w->query_log_n < w->query_log_cap)
        w->query_log[w->query_log_n++] = key;
    for (i = 0; i < w->record_count; ++i)
        if (w->records[i].handle_key == key)
            return (ha_token_t *)&w->records[i];
    return NULL;
}
static unsigned long ha_d_business(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->business;
}
static ha_key_t ha_d_entry_table(void *ctx, ha_token_t t) {
    (void)t;
    return ((const ha_dworld_t *)ctx)->live_table_key;
}
static ha_key_t ha_d_table_buckets(void *ctx, ha_key_t table) {
    (void)table;
    return ((const ha_dworld_t *)ctx)->live_buckets_key;
}
static unsigned ha_d_table_num(void *ctx, ha_key_t table) {
    (void)table;
    return ((const ha_dworld_t *)ctx)->live_num_buckets;
}
static ha_key_t ha_d_bucket_head(void *ctx, unsigned b) {
    const ha_dworld_t *w = (const ha_dworld_t *)ctx;
    return w->bucket_heads[b];
}
static unsigned ha_d_bucket_count(void *ctx, unsigned b) {
    const ha_dworld_t *w = (const ha_dworld_t *)ctx;
    return w->bucket_counts[b];
}
static ha_key_t ha_d_order_prev(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->order_prev;
}
static ha_key_t ha_d_order_next(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->order_next;
}
static ha_key_t ha_d_bucket_prev(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->bucket_prev;
}
static ha_key_t ha_d_bucket_next(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->bucket_next;
}
static unsigned ha_d_hashv(void *ctx, ha_token_t t) {
    (void)ctx;
    return ((const ha_drecord_t *)t)->hashv;
}
static void ha_d_on_access(void *ctx, ha_token_t t) {
    (void)ctx;
    ((ha_drecord_t *)t)->accesses++;
}
static size_t ha_d_member_count(void *ctx) {
    return ((const ha_dworld_t *)ctx)->record_count;
}
static ha_token_t ha_d_member_at(void *ctx, size_t i) {
    return (ha_token_t *)&((ha_dworld_t *)ctx)->records[i];
}

/* Drive the identical judgment core with an integer registration and
 * record doubles. Returns the report count, or -1 on bad arguments. */
static int ha_audit_run_doubles(const ha_dworld_t *w,
                                const ha_audit_opts_t *opts) {
    ha_source_t src;
    if (w == NULL || opts == NULL || w->records == NULL ||
        w->record_count == 0 || w->bucket_heads == NULL)
        return -1;

    memset(&src, 0, sizeof(src));
    src.ctx = (void *)w;
    src.index = w->index;
    src.entry_object_key = w->entry_object_key;
    src.entry_handle_key = w->entry_handle_key;
    src.reg_table_key = w->reg_table_key;
    src.reg_buckets_key = w->reg_buckets_key;
    src.reg_num_buckets = w->reg_num_buckets;
    src.bucket_capacity = w->bucket_capacity;
    src.entry_table = ha_d_entry_table;
    src.table_buckets = ha_d_table_buckets;
    src.table_num_buckets = ha_d_table_num;
    src.bucket_head = ha_d_bucket_head;
    src.bucket_count = w->bucket_counts != NULL ? ha_d_bucket_count : NULL;
    src.resolve_object = ha_d_resolve_object;
    src.resolve_handle = ha_d_resolve_handle;
    src.token_business = ha_d_business;
    src.order_prev = ha_d_order_prev;
    src.order_next = ha_d_order_next;
    src.bucket_prev = ha_d_bucket_prev;
    src.bucket_next = ha_d_bucket_next;
    src.hashv = ha_d_hashv;
    src.on_access = ha_d_on_access;
    src.member_count = ha_d_member_count;
    src.member_at = ha_d_member_at;

    return ha_audit_run_core(&src, opts);
}

#ifdef __cplusplus
}
#endif

#endif /* HASH_AUDIT_H */
