/*
 * hash_audit_uthash.h - uthash backend for the registration-gated audit.
 *
 * This adapter is the trusted registration bridge for a REAL uthash index.
 * The caller builds one ha_uthash_member_t per registered business object for
 * the ONE index being audited:
 *   - object_key is the business object address (identity of order-chain
 *     references hh.prev/hh.next);
 *   - handle_key is the exact UT_hash_handle address used by THIS index
 *     (identity of bucket-chain references hh.hh_prev/hh.hh_next and bucket
 *     heads).
 * The two lookup tables are exact key matches over the registration arrays.
 * A handle belonging to another index of the same business object (a second
 * UT_hash_handle in the same struct) is simply absent from this registration
 * and is reported as an unknown bucket reference; offsets and the other
 * handle are never used as authorization.
 *
 * The engine (hash_audit.h) never calls ELMT_FROM_HH/HH_FROM_ELMT here; the
 * adapter reads the already-bound exact handle only after a lookup succeeds.
 */
#ifndef HASH_AUDIT_UTHASH_H
#define HASH_AUDIT_UTHASH_H

#include "hash_audit.h"
#include "uthash.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ha_uthash_member {
    uintptr_t object_key;   /* (uintptr_t)business object */
    uintptr_t handle_key;   /* (uintptr_t)&object->hh_for_this_index */
    unsigned business_seq;  /* business number reported by the audit */
    int readable;           /* read permission granted by the registration */
    void *object;           /* typed business object pointer (backend use) */
    UT_hash_handle *hh;     /* exact handle bound to this index */
    ha_node_t record;       /* provider-owned lookup node */
} ha_uthash_member_t;

typedef struct ha_uthash_reg {
    ha_registration_t audit;     /* engine-facing registration (must be first) */
    unsigned index_id;
    UT_hash_table *tbl;         /* verified table metadata for this index */
    ha_uthash_member_t *members;
    unsigned count;

    /* Optional permitted-access log: stores the exact handle address read
     * for every authorized inspection. The test uses it to prove that only
     * registered objects/handles were accessed. */
    uintptr_t *access_log;
    unsigned access_log_cap;
    unsigned access_log_count;
} ha_uthash_reg_t;

static inline const ha_node_t *ha_uthash_lookup_object(void *ctx, uintptr_t key)
{
    ha_uthash_reg_t *r = (ha_uthash_reg_t *)ctx;
    unsigned i;
    for (i = 0; i < r->count; ++i) {
        ha_uthash_member_t *m = &r->members[i];
        if (m->object_key == key) {
            m->record.business_seq = m->business_seq;
            m->record.index_id = r->index_id;
            m->record.readable = m->readable;
            m->record.object_key = m->object_key;
            m->record.handle_key = m->handle_key;
            m->record.opaque = m;
            return &m->record;
        }
    }
    return NULL; /* unknown object reference: comparison key only */
}

static inline const ha_node_t *ha_uthash_lookup_handle(void *ctx, uintptr_t key)
{
    ha_uthash_reg_t *r = (ha_uthash_reg_t *)ctx;
    unsigned i;
    for (i = 0; i < r->count; ++i) {
        ha_uthash_member_t *m = &r->members[i];
        if (m->handle_key == key) {
            m->record.business_seq = m->business_seq;
            m->record.index_id = r->index_id;
            m->record.readable = m->readable;
            m->record.object_key = m->object_key;
            m->record.handle_key = m->handle_key;
            m->record.opaque = m;
            return &m->record;
        }
    }
    return NULL; /* unknown handle reference (including another index's handle) */
}

static inline int ha_uthash_inspect(void *ctx, const ha_node_t *rec,
                                   ha_node_t *out)
{
    ha_uthash_reg_t *r = (ha_uthash_reg_t *)ctx;
    ha_uthash_member_t *m = (ha_uthash_member_t *)rec->opaque;
    UT_hash_handle *h;
    if (m == NULL || m->hh == NULL || !m->readable) {
        return 1;
    }
    h = m->hh; /* the exact, registered handle for this index */

    if (r->access_log != NULL && r->access_log_count < r->access_log_cap) {
        r->access_log[r->access_log_count++] = (uintptr_t)(void *)h;
    }

    memset(out, 0, sizeof(*out));
    out->business_seq = m->business_seq;
    out->index_id = r->index_id;
    out->readable = m->readable;
    out->object_key = m->object_key;
    out->handle_key = m->handle_key;
    /* Order-chain references are object (element) addresses. */
    out->order_prev = (uintptr_t)(void *)h->prev;
    out->order_next = (uintptr_t)(void *)h->next;
    /* Bucket-chain references are UT_hash_handle addresses. */
    out->bucket_prev = (uintptr_t)(void *)h->hh_prev;
    out->bucket_next = (uintptr_t)(void *)h->hh_next;
    out->hashv = h->hashv;
    out->opaque = m;
    return 0;
}

static inline int ha_uthash_read_bucket(void *ctx, unsigned bucket,
                                        uintptr_t *head_handle_key,
                                        unsigned *stored_count)
{
    ha_uthash_reg_t *r = (ha_uthash_reg_t *)ctx;
    UT_hash_bucket *bk;
    if (r->tbl == NULL || r->tbl->buckets == NULL) {
        return 0;
    }
    bk = &r->tbl->buckets[bucket]; /* engine only calls within verified range */
    *head_handle_key = (uintptr_t)(void *)bk->hh_head;
    *stored_count = bk->count;
    return 1;
}

static inline unsigned ha_uthash_reg_count(void *ctx)
{
    return ((ha_uthash_reg_t *)ctx)->count;
}

static inline unsigned ha_uthash_reg_seq(void *ctx, unsigned i)
{
    return ((ha_uthash_reg_t *)ctx)->members[i].business_seq;
}

/*
 * Initialize a registration for one index. `head` is the live table head
 * pointer (the first business object of that index) and `capacity_buckets`
 * is the registered allocated bucket capacity (normally tbl->num_buckets for
 * an uncorrupted uthash table). The member array must outlive the audit call.
 */
static inline void ha_uthash_reg_init(ha_uthash_reg_t *r, unsigned index_id,
                                      void *head, UT_hash_table *tbl,
                                      ha_uthash_member_t *members,
                                      unsigned count,
                                      unsigned capacity_buckets,
                                      unsigned budget)
{
    memset(r, 0, sizeof(*r));
    r->index_id = index_id;
    r->tbl = tbl;
    r->members = members;
    r->count = count;

    r->audit.index_id = index_id;
    r->audit.budget = budget;
    r->audit.anchor_head = (uintptr_t)(void *)head;
    r->audit.anchor_table = (uintptr_t)(void *)tbl;
    r->audit.anchor_buckets = (uintptr_t)(void *)(tbl ? tbl->buckets : NULL);
    r->audit.anchor_num_buckets = tbl ? tbl->num_buckets : 0;
    r->audit.anchor_capacity = capacity_buckets;
    r->audit.ctx = r;
    r->audit.lookup_object = ha_uthash_lookup_object;
    r->audit.lookup_handle = ha_uthash_lookup_handle;
    r->audit.inspect = ha_uthash_inspect;
    r->audit.read_bucket = ha_uthash_read_bucket;
    r->audit.reg_count = ha_uthash_reg_count;
    r->audit.reg_seq = ha_uthash_reg_seq;
}

static inline ha_input_t ha_uthash_live_input(void *head, UT_hash_table *tbl)
{
    ha_input_t in;
    memset(&in, 0, sizeof(in));
    in.head_key = (uintptr_t)(void *)head;
    in.table_key = (uintptr_t)(void *)tbl;
    in.buckets_key = (uintptr_t)(void *)(tbl ? tbl->buckets : NULL);
    in.num_buckets = tbl ? tbl->num_buckets : 0;
    return in;
}

#ifdef __cplusplus
}
#endif

#endif /* HASH_AUDIT_UTHASH_H */
