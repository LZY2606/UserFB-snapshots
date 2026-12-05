/*
Copyright (c) 2003-2026, Troy D. Hanson  https://troydhanson.github.io/uthash/
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "uthash_audit.h"

#include <stdlib.h>   /* realloc, free */

/*
 * Every pointer chased by this audit is first authenticated through the
 * caller registry.  The audit never computes an object or handle address
 * from the table's handle offset (ELMT_FROM_HH / HH_FROM_ELMT, or any
 * member-offset arithmetic, are not used here): readable addresses only
 * ever come from a successful registry lookup.  It never reads past the
 * registered bucket range and never treats a stored allocation capacity
 * as permission to read more.
 */

/* A confirmed member remembered for the final membership comparison. */
typedef struct audit_member {
    void                  *object;
    UT_hash_handle        *hh;
    unsigned long          business;
    unsigned               bucket;      /* NO_BUCKET until seen in one    */
    int                    on_order;
    int                    on_bucket;
} audit_member_t;

#define AUDIT_NO_BUCKET UTHASH_AUDIT_NO_BUCKET

struct audit_ctx {
    unsigned                       index;
    const uthash_audit_registry_t *registry;
    void                          *state;
    uthash_audit_report_t         *reports;
    size_t                         reports_cap;
    size_t                         reports_count;
    size_t                         reads_used;
    size_t                         reads_limit;
    int                            truncated;
    audit_member_t                *members;
    size_t                         members_count;
    size_t                         members_cap;
};

static void audit_report(struct audit_ctx *ctx,
                         uthash_audit_fault_t fault,
                         unsigned long business,
                         unsigned bucket)
{
    uthash_audit_report_t *rep;
    if (ctx->reports_count >= ctx->reports_cap) return;
    rep = &ctx->reports[ctx->reports_count++];
    rep->business = business;
    rep->index = ctx->index;
    rep->fault = fault;
    rep->bucket = bucket;
}

static int audit_grow_members(struct audit_ctx *ctx)
{
    audit_member_t *grown;
    size_t new_cap = ctx->members_cap ? ctx->members_cap * 2U : 16U;
    if (new_cap <= ctx->members_cap) return 0; /* overflow */
    grown = (audit_member_t *)realloc(ctx->members,
                                      new_cap * sizeof(audit_member_t));
    if (!grown) return 0;
    ctx->members = grown;
    ctx->members_cap = new_cap;
    return 1;
}

/* Handle identity is unique within one index. */
static audit_member_t *audit_find_member(struct audit_ctx *ctx,
                                         const UT_hash_handle *hh)
{
    size_t i;
    for (i = 0; i < ctx->members_count; ++i) {
        if (ctx->members[i].hh == hh) return &ctx->members[i];
    }
    return NULL;
}

/* Returns 0 only on internal allocation failure; duplicate membership is
 * recorded through the flags and detected by the caller. */
static int audit_remember(struct audit_ctx *ctx,
                          const uthash_audit_record_t *rec,
                          unsigned bucket,
                          int on_order,
                          int on_bucket)
{
    audit_member_t *m = audit_find_member(ctx, rec->hh);
    if (m) {
        m->on_order |= on_order;
        m->on_bucket |= on_bucket;
        if (bucket != AUDIT_NO_BUCKET) m->bucket = bucket;
        return 1;
    }
    if (ctx->members_count == ctx->members_cap && !audit_grow_members(ctx)) {
        return 0;
    }
    m = &ctx->members[ctx->members_count++];
    m->object = rec->object;
    m->hh = rec->hh;
    m->business = rec->business;
    m->bucket = bucket;
    m->on_order = on_order;
    m->on_bucket = on_bucket;
    return 1;
}

/* Charge one approved record read against the budget. */
static int audit_charge(struct audit_ctx *ctx)
{
    if (ctx->reads_used >= ctx->reads_limit) {
        ctx->truncated = 1;
        audit_report(ctx, UT_AUDIT_FAULT_BUDGET, 0, AUDIT_NO_BUCKET);
        return 0;
    }
    ctx->reads_used++;
    return 1;
}

/*
 * Resolve an application-order reference (an object address, as stored
 * in UT_hash_handle.prev / .next).  Unknown keys stay comparison keys:
 * the registry compares, this code never dereferences key.  A confirmed
 * record without read permission, or one whose object does not name the
 * key itself, is treated as unconfirmed.
 */
static int audit_resolve_object(struct audit_ctx *ctx,
                                const void *key,
                                uthash_audit_record_t *out)
{
    if (!key) return 0;
    if (!ctx->registry->lookup_object(ctx->state, key, ctx->index, out)) {
        return 0;
    }
    return out->readable != 0 && out->object == key && out->hh != NULL;
}

/* Resolve a bucket-chain reference (a UT_hash_handle address, as stored
 * in hh_prev / hh_next). */
static int audit_resolve_handle(struct audit_ctx *ctx,
                                const UT_hash_handle *key,
                                uthash_audit_record_t *out)
{
    if (!key) return 0;
    if (!ctx->registry->lookup_handle(ctx->state, key, ctx->index, out)) {
        return 0;
    }
    return out->readable != 0 && out->hh == key && out->object != NULL;
}

/*
 * Walk the application-order doubly linked list starting at head.
 * Order links are object addresses, so every step goes through the
 * object registry.  Per member it checks:
 *   - the member is registered for THIS index and readable;
 *   - its prev link equals the object previously walked (reverse link);
 *   - an unregistered prev/next is reported as an unknown order
 *     reference and the branch stops without dereferencing it;
 *   - no member appears twice on the order chain.
 * Returns 1 if the chain was walked to its end, 0 if it had to stop.
 */
static int audit_walk_order(struct audit_ctx *ctx, void *head)
{
    void *cur_obj = head;
    void *prev_obj = NULL;

    while (cur_obj) {
        uthash_audit_record_t rec;
        audit_member_t *existing;
        UT_hash_handle *hh;
        void *prev_key;
        void *next_key;

        if (!audit_charge(ctx)) return 0;
        if (!audit_resolve_object(ctx, cur_obj, &rec)) {
            audit_report(ctx, UT_AUDIT_FAULT_UNKNOWN_ORDER_REF,
                         0, AUDIT_NO_BUCKET);
            return 0;
        }
        hh = rec.hh;
        existing = audit_find_member(ctx, hh);
        if (existing && existing->on_order) {
            audit_report(ctx, UT_AUDIT_FAULT_DUPLICATE,
                         rec.business, AUDIT_NO_BUCKET);
            return 0;
        }
        if (!audit_remember(ctx, &rec, AUDIT_NO_BUCKET, 1, 0)) {
            audit_report(ctx, UT_AUDIT_FAULT_DUPLICATE,
                         rec.business, AUDIT_NO_BUCKET);
            return 0;
        }
        /* Link members are read only through the confirmed handle. */
        prev_key = hh->prev;
        next_key = hh->next;
        if (prev_key != prev_obj) {
            uthash_audit_record_t back;
            if (!audit_resolve_object(ctx, prev_key, &back)) {
                audit_report(ctx, UT_AUDIT_FAULT_UNKNOWN_ORDER_REF,
                             rec.business, AUDIT_NO_BUCKET);
                return 0;
            }
            audit_report(ctx, UT_AUDIT_FAULT_REVERSE_LINK,
                         rec.business, AUDIT_NO_BUCKET);
            return 0;
        }
        prev_obj = cur_obj;
        cur_obj = next_key;
    }
    return 1;
}

/*
 * Walk one bucket chain.  Bucket links are handle addresses, so every
 * step goes through the handle registry.  Per handle it checks:
 *   - the handle is registered for THIS index and readable;
 *   - hh_prev equals the handle previously walked (reverse bucket link);
 *   - an unregistered hh_prev/hh_next is reported as an unknown bucket
 *     reference and the branch stops without dereferencing it;
 *   - HASH_TO_BKT(hh->hashv) names the bucket holding the handle;
 *   - the handle does not occur twice on bucket chains.
 * Returns 1 if the chain was walked to its end, 0 if it had to stop.
 */
static int audit_walk_bucket_chain(struct audit_ctx *ctx,
                                   unsigned bucket_index,
                                   unsigned num_buckets,
                                   const UT_hash_handle *first_key,
                                   unsigned *walked)
{
    const UT_hash_handle *cur_key = first_key;
    const UT_hash_handle *prev_key = NULL;

    *walked = 0;
    while (cur_key) {
        uthash_audit_record_t rec;
        audit_member_t *existing;
        UT_hash_handle *hh;
        const UT_hash_handle *back_key;
        const UT_hash_handle *next_key;
        unsigned expected;

        if (!audit_charge(ctx)) return 0;
        if (!audit_resolve_handle(ctx, cur_key, &rec)) {
            audit_report(ctx, UT_AUDIT_FAULT_UNKNOWN_BUCKET_REF,
                         0, bucket_index);
            return 0;
        }
        hh = rec.hh;
        existing = audit_find_member(ctx, hh);
        if (existing && existing->on_bucket) {
            audit_report(ctx, UT_AUDIT_FAULT_DUPLICATE,
                         rec.business, bucket_index);
            return 0;
        }
        if (!audit_remember(ctx, &rec, bucket_index, 0, 1)) {
            audit_report(ctx, UT_AUDIT_FAULT_DUPLICATE,
                         rec.business, bucket_index);
            return 0;
        }
        HASH_TO_BKT(hh->hashv, num_buckets, expected);
        if (expected != bucket_index) {
            audit_report(ctx, UT_AUDIT_FAULT_BUCKET_INDEX,
                         rec.business, bucket_index);
            return 0;
        }
        back_key = hh->hh_prev;
        next_key = hh->hh_next;
        if (back_key != prev_key) {
            uthash_audit_record_t back;
            if (!audit_resolve_handle(ctx, back_key, &back)) {
                audit_report(ctx, UT_AUDIT_FAULT_UNKNOWN_BUCKET_REF,
                             rec.business, bucket_index);
                return 0;
            }
            audit_report(ctx, UT_AUDIT_FAULT_REVERSE_LINK,
                         rec.business, bucket_index);
            return 0;
        }
        (*walked)++;
        prev_key = cur_key;
        cur_key = next_key;
    }
    return 1;
}

/*
 * Full-set comparison of the order chain and the bucket chains.
 * Equal counts are deliberately not trusted: every confirmed member
 * must carry both memberships.  Runs only after both walks completed.
 */
static void audit_check_membership(struct audit_ctx *ctx,
                                   unsigned stored_items)
{
    size_t i;
    for (i = 0; i < ctx->members_count; ++i) {
        const audit_member_t *m = &ctx->members[i];
        if (m->on_order != m->on_bucket) {
            audit_report(ctx, UT_AUDIT_FAULT_MEMBERSHIP,
                         m->business,
                         m->on_bucket ? m->bucket : AUDIT_NO_BUCKET);
            return;
        }
    }
    if ((unsigned)ctx->members_count != stored_items) {
        audit_report(ctx, UT_AUDIT_FAULT_COUNT, 0, AUDIT_NO_BUCKET);
    }
}

void uthash_audit_run(void *head,
                      unsigned index,
                      const uthash_audit_registry_t *registry,
                      void *registry_state,
                      size_t budget,
                      uthash_audit_report_t *reports,
                      size_t reports_cap,
                      uthash_audit_result_t *result)
{
    struct audit_ctx ctx;
    uthash_audit_record_t head_rec;
    UT_hash_table *tbl;
    const UT_hash_bucket *bucket_base;
    unsigned num_buckets;
    uthash_audit_table_status_t table_status;
    unsigned b;
    int order_done = 0;
    int buckets_done = 0;
    int membership_done = 0;

    result->index = index;
    result->items = 0;
    result->buckets_seen = 0;
    result->reads_used = 0;
    result->reads_limit = budget;
    result->truncated = 0;
    result->order_done = 0;
    result->buckets_done = 0;
    result->membership_done = 0;
    result->reports_count = 0;
    result->reports = reports;
    result->reports_cap = reports_cap;

    if (!head || !reports || !registry || !registry->lookup_table ||
        !registry->lookup_object || !registry->lookup_handle) {
        /* Nothing readable to audit; mark every phase complete. */
        result->order_done = 1;
        result->buckets_done = 1;
        result->membership_done = 1;
        return;
    }

    ctx.index = index;
    ctx.registry = registry;
    ctx.state = registry_state;
    ctx.reports = reports;
    ctx.reports_cap = reports_cap;
    ctx.reports_count = 0;
    ctx.reads_used = 0;
    ctx.reads_limit = budget;
    ctx.truncated = 0;
    ctx.members = NULL;
    ctx.members_count = 0;
    ctx.members_cap = 0;

    /*
     * Phase 0: authenticate the head.  The head object is an
     * application-order reference; only its confirmed handle for THIS
     * index may name the table header.  No handle-offset arithmetic.
     */
    if (!audit_charge(&ctx)) goto out;
    if (!audit_resolve_object(&ctx, head, &head_rec)) {
        audit_report(&ctx, UT_AUDIT_FAULT_UNKNOWN_ORDER_REF,
                     0, AUDIT_NO_BUCKET);
        goto out;
    }
    tbl = head_rec.hh->tbl;
    if (!tbl) {
        audit_report(&ctx, UT_AUDIT_FAULT_UNKNOWN_TABLE,
                     0, AUDIT_NO_BUCKET);
        goto out;
    }

    /*
     * Phase 0b: authenticate table header and bucket storage.  The
     * registry itself reads the registered header and hands back the
     * trusted bucket base and bucket count.  Unknown table, unknown
     * bucket array and a range disagreement are separate findings and
     * each stops the audit before bucket memory is touched.
     */
    bucket_base = NULL;
    num_buckets = 0;
    table_status = registry->lookup_table(registry_state, tbl, index,
                                          &bucket_base, &num_buckets);
    if (table_status == UT_AUDIT_TABLE_UNKNOWN_TABLE) {
        audit_report(&ctx, UT_AUDIT_FAULT_UNKNOWN_TABLE,
                     0, AUDIT_NO_BUCKET);
        goto out;
    }
    if (table_status == UT_AUDIT_TABLE_UNKNOWN_BUCKETS) {
        audit_report(&ctx, UT_AUDIT_FAULT_UNKNOWN_BUCKETS,
                     0, AUDIT_NO_BUCKET);
        goto out;
    }
    if (table_status != UT_AUDIT_TABLE_OK || !bucket_base ||
        num_buckets == 0U) {
        audit_report(&ctx, UT_AUDIT_FAULT_BUCKET_RANGE,
                     0, AUDIT_NO_BUCKET);
        goto out;
    }

    /* Phase 1: application-order chain (object-identity lookups).  Any
     * fault here - an unconfirmable reference above all - ends the
     * audit: the facts gathered so far are reported and no other chain
     * is dereferenced to make the report more complete. */
    order_done = audit_walk_order(&ctx, head);
    if (!order_done) goto out;

    /*
     * Phase 2: bucket chains (handle-identity lookups), bounded strictly
     * by the registered bucket range.  As with the order chain, any
     * fault or budget stop ends the audit immediately.
     */
    for (b = 0; b < num_buckets; ++b) {
        const UT_hash_bucket *bk = &bucket_base[b];
        const UT_hash_handle *first_key;
        unsigned stored_count;
        unsigned walked = 0;

        if (!audit_charge(&ctx)) goto out;
        first_key = bk->hh_head;       /* bucket header read, charged */
        stored_count = bk->count;
        result->buckets_seen++;
        if (!audit_walk_bucket_chain(&ctx, b, num_buckets,
                                     first_key, &walked)) {
            goto out;
        }
        if (walked != stored_count) {
            audit_report(&ctx, UT_AUDIT_FAULT_COUNT, 0, b);
            goto out;
        }
    }
    buckets_done = 1;

    /* Phase 3: member-universe comparison, never count-based. */
    audit_check_membership(&ctx, tbl->num_items);
    membership_done = 1;

out:
    result->items = (unsigned)ctx.members_count;
    result->reads_used = ctx.reads_used;
    result->truncated = ctx.truncated;
    result->order_done = order_done;
    result->buckets_done = buckets_done;
    result->membership_done = membership_done;
    result->reports_count = ctx.reports_count;
    free(ctx.members);
}

const char *uthash_audit_fault_str(uthash_audit_fault_t fault)
{
    switch (fault) {
    case UT_AUDIT_FAULT_NONE:               return "none";
    case UT_AUDIT_FAULT_UNKNOWN_TABLE:      return "unknown_table";
    case UT_AUDIT_FAULT_UNKNOWN_BUCKETS:    return "unknown_buckets";
    case UT_AUDIT_FAULT_BUCKET_RANGE:       return "bucket_range";
    case UT_AUDIT_FAULT_UNKNOWN_ORDER_REF:  return "unknown_order_ref";
    case UT_AUDIT_FAULT_UNKNOWN_BUCKET_REF: return "unknown_bucket_ref";
    case UT_AUDIT_FAULT_REVERSE_LINK:       return "reverse_link";
    case UT_AUDIT_FAULT_BUCKET_INDEX:       return "bucket_index";
    case UT_AUDIT_FAULT_DUPLICATE:          return "duplicate";
    case UT_AUDIT_FAULT_MEMBERSHIP:         return "membership";
    case UT_AUDIT_FAULT_COUNT:              return "count";
    case UT_AUDIT_FAULT_BUDGET:             return "budget";
    default:                                return "unknown_fault";
    }
}
