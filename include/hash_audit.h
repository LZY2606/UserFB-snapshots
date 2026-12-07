/*
 * hash_audit.h - registration-gated, read-only integrity audit for uthash.
 *
 * This is the production completeness entry that complements the internal
 * HASH_DEBUG HASH_FSCK checker. HASH_FSCK walks the live chains directly and
 * terminates the process (exit(-1)) on the first inconsistency; it also
 * trusts every chain pointer it follows. This entry is different:
 *
 *   1. The caller supplies a trusted registration for ONE index. The entry
 *      head, the table metadata, the bucket-array base and the valid bucket
 *      range are all compared against that registration before any traversal.
 *   2. The two chain reference spaces have separate registry lookups:
 *        - app order chain references are OBJECT addresses (hh.prev/hh.next);
 *        - bucket chain references are UT_hash_handle addresses
 *          (hh.hh_prev/hh.hh_next and bucket heads).
 *      A raw reference is used only as a comparison key. The engine never
 *      dereferences it and never converts it with ELMT_FROM_HH,
 *      HH_FROM_ELMT or a member offset before a lookup succeeds.
 *   3. Only a record returned by a successful, permitted lookup is read
 *      (through the provider's metered inspect callback) and submitted to
 *      the reverse-link, bucket-index, per-chain duplicate and member-set
 *      checks. An unconfirmable reference produces a finding and stops that
 *      chain; it is never dereferenced to build a "more complete" report.
 *   4. Reads are metered against a budget. When the budget is exhausted the
 *      report keeps the facts already established and marks the audit
 *      incomplete.
 *
 * The engine itself is backend-agnostic: the uthash adapter lives in
 * hash_audit_uthash.h and test doubles can drive the exact same judgments
 * with independent integer registrations and record doubles.
 *
 * The entry is pure read-only with respect to the audited table: it takes no
 * locks (the caller must hold the original table lock), mutates no table
 * state and only allocates small scratch sets for cycle/set bookkeeping.
 *
 * Report records contain only: business sequence number, index number,
 * fault class and bucket number. Unresolved references use HA_SEQ_UNKNOWN /
 * HA_BUCKET_NA placeholders; raw pointers are never written into reports.
 */
#ifndef HASH_AUDIT_H
#define HASH_AUDIT_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HA_BUDGET_UNLIMITED 0xFFFFFFFFu
#define HA_CAP_UNKNOWN      0xFFFFFFFFu
#define HA_SEQ_UNKNOWN      0xFFFFFFFFu
#define HA_BUCKET_NA        0xFFFFFFFFu

/* Fault classes carried by ha_finding_t.fault. */
enum ha_fault_class {
    HA_FAULT_NONE = 0,
    HA_FAULT_UNKNOWN_TABLE = 1,       /* table metadata not registered */
    HA_FAULT_UNKNOWN_BUCKETS = 2,      /* bucket array base not registered */
    HA_FAULT_BAD_RANGE = 3,            /* bucket count/range or capacity mismatch */
    HA_FAULT_UNKNOWN_ENTRY = 4,        /* entry head object not registered */
    HA_FAULT_UNKNOWN_ORDER_REF = 5,     /* order-chain object address unconfirmed */
    HA_FAULT_UNKNOWN_BUCKET_REF = 6,    /* bucket-chain handle address unconfirmed */
    HA_FAULT_PERMISSION_DENIED = 7,    /* registration grants no read permission */
    HA_FAULT_REVERSE_LINK = 8,         /* reverse chain relation inconsistent */
    HA_FAULT_BUCKET_INDEX = 9,         /* hashv does not map to the observed bucket */
    HA_FAULT_DUPLICATE = 10,           /* repeated member inside one chain */
    HA_FAULT_SET_MISMATCH = 11,        /* confirmed member set != registered set */
    HA_FAULT_BUCKET_COUNT = 12,        /* stored bucket count != walked chain length */
    HA_FAULT_BUDGET = 13,              /* read budget exhausted; report incomplete */
    HA_FAULT_AUDIT_RESOURCE = 14       /* audit scratch allocation failed */
};

typedef struct ha_finding {
    unsigned business_seq;  /* business number; HA_SEQ_UNKNOWN if unresolved */
    unsigned index_id;      /* index number this registration belongs to */
    unsigned fault;         /* one of enum ha_fault_class */
    unsigned bucket;        /* bucket number; HA_BUCKET_NA when not bucket-specific */
} ha_finding_t;

typedef struct ha_report {
    ha_finding_t *items;   /* caller-owned storage */
    unsigned capacity;
    unsigned count;        /* findings stored */
    unsigned dropped;      /* findings discarded because storage was full */
    unsigned reads_used;   /* metered approved record inspections */
    unsigned slot_reads;   /* registered bucket slots read */
    int complete;          /* 1 if every planned check ran to completion */
} ha_report_t;

/*
 * A record identity/snapshot. A lookup returns a provider-owned node whose
 * identity fields (business_seq, index_id, readable, object_key, handle_key,
 * opaque) are valid after a successful registry query. The inspect callback
 * fills the chain/hash fields from the authorized record.
 */
typedef struct ha_node {
    unsigned business_seq;
    unsigned index_id;
    int readable;
    uintptr_t object_key;   /* identity in the object-address space */
    uintptr_t handle_key;   /* identity in the UT_hash_handle-address space */
    uintptr_t order_prev;   /* app order hh.prev, an object key; 0 == NULL */
    uintptr_t order_next;   /* app order hh.next, an object key; 0 == NULL */
    uintptr_t bucket_prev; /* bucket hh_prev, a handle key; 0 == NULL */
    uintptr_t bucket_next; /* bucket hh_next, a handle key; 0 == NULL */
    unsigned hashv;         /* handle hash value used for the bucket-index check */
    void *opaque;           /* provider-private record handle */
} ha_node_t;

/*
 * Registry lookup in one identity space. `key` is the raw chain reference
 * used strictly as a comparison key; the implementation must not dereference
 * it. Returns the registered record node, or NULL when the value is unknown
 * to this index's registration.
 */
typedef const ha_node_t *(*ha_lookup_fn)(void *ctx, uintptr_t key);

/*
 * Metered read of a record that a successful lookup authorized. Fills *out
 * with the chain snapshot. Returns 0 on success, nonzero if the read is
 * refused. The provider may append the access to its permitted-access log.
 */
typedef int (*ha_inspect_fn)(void *ctx, const ha_node_t *rec, ha_node_t *out);

/* Read one slot of the registered bucket array (only for verified ranges). */
typedef int (*ha_bucket_fn)(void *ctx, unsigned bucket,
                           uintptr_t *head_handle_key, unsigned *stored_count);

/* Trusted registered member-set enumeration (business sequence numbers). */
typedef unsigned (*ha_count_fn)(void *ctx);
typedef unsigned (*ha_seq_fn)(void *ctx, unsigned member_index);

/*
 * One trusted registration for exactly one index plus the provider operations
 * that give the engine controlled access to its records.
 */
typedef struct ha_registration {
    unsigned index_id;
    unsigned budget;                 /* max approved record inspections; HA_BUDGET_UNLIMITED */

    /* Trusted anchor values held by the caller's registration. */
    uintptr_t anchor_head;           /* registered entry head object address */
    uintptr_t anchor_table;          /* registered UT_hash_table address */
    uintptr_t anchor_buckets;        /* registered bucket array base */
    unsigned anchor_num_buckets;     /* registered valid bucket count */
    unsigned anchor_capacity;        /* registered allocated capacity in buckets;
                                        HA_CAP_UNKNOWN when the caller cannot state it */

    void *ctx;
    ha_lookup_fn lookup_object;      /* order-chain references (object addresses) */
    ha_lookup_fn lookup_handle;      /* bucket-chain references (handle addresses) */
    ha_inspect_fn inspect;           /* gated, metered record read */
    ha_bucket_fn read_bucket;        /* registered bucket slot read */
    ha_count_fn reg_count;           /* trusted member-set size */
    ha_seq_fn reg_seq;               /* trusted member business sequence */
} ha_registration_t;

/* Live values observed by the caller while holding the original table lock.
 * The audit engine compares these with the registration before reading. */
typedef struct ha_input {
    uintptr_t head_key;
    uintptr_t table_key;
    uintptr_t buckets_key;
    unsigned num_buckets;
} ha_input_t;

static inline void ha_report_init(ha_report_t *r, ha_finding_t *storage,
                                  unsigned capacity)
{
    memset(r, 0, sizeof(*r));
    r->items = storage;
    r->capacity = capacity;
    r->complete = 1;
}

static inline int ha_report_add(ha_report_t *r, unsigned seq, unsigned index_id,
                                unsigned fault, unsigned bucket)
{
    if (r == NULL || r->items == NULL) {
        return 0; /* no sink: evidence is discarded by the caller contract */
    }
    if (r->count >= r->capacity) {
        r->dropped++;
        return 0;
    }
    r->items[r->count].business_seq = seq;
    r->items[r->count].index_id = index_id;
    r->items[r->count].fault = fault;
    r->items[r->count].bucket = bucket;
    r->count++;
    return 1;
}

static inline unsigned ha_report_count_fault(const ha_report_t *r, unsigned fault)
{
    unsigned i, n = 0;
    for (i = 0; i < r->count; ++i) {
        if (r->items[i].fault == fault) {
            n++;
        }
    }
    return n;
}

/* Return the first finding matching fault/seq/bucket (HA_*_NA wildcards are
 * honored when the corresponding argument is the placeholder), or NULL. */
static inline const ha_finding_t *ha_report_find(const ha_report_t *r,
                                                 unsigned fault, unsigned seq,
                                                 unsigned bucket)
{
    unsigned i;
    for (i = 0; i < r->count; ++i) {
        const ha_finding_t *f = &r->items[i];
        if (f->fault != fault) {
            continue;
        }
        if (seq != HA_SEQ_UNKNOWN && f->business_seq != seq) {
            continue;
        }
        if (bucket != HA_BUCKET_NA && f->bucket != bucket) {
            continue;
        }
        return f;
    }
    return NULL;
}

static inline int ha_key_list_contains(const uintptr_t *keys, unsigned n,
                                       uintptr_t key)
{
    unsigned i;
    for (i = 0; i < n; ++i) {
        if (keys[i] == key) {
            return 1;
        }
    }
    return 0;
}

static inline int ha_seq_list_contains(const unsigned *seqs, unsigned n,
                                       unsigned seq)
{
    unsigned i;
    for (i = 0; i < n; ++i) {
        if (seqs[i] == seq) {
            return 1;
        }
    }
    return 0;
}

/* Compare a confirmed sequence set against the trusted registration set and
 * emit SET_MISMATCH findings for every missing/extra business number. */
static inline void ha_compare_member_set(const ha_registration_t *R,
                                         ha_report_t *REP,
                                         const unsigned *found, unsigned found_n)
{
    unsigned m = R->reg_count ? R->reg_count(R->ctx) : 0;
    unsigned i, j;
    for (i = 0; i < m; ++i) {
        unsigned seq = R->reg_seq(R->ctx, i);
        if (!ha_seq_list_contains(found, found_n, seq)) {
            ha_report_add(REP, seq, R->index_id, HA_FAULT_SET_MISMATCH,
                          HA_BUCKET_NA);
        }
    }
    for (j = 0; j < found_n; ++j) {
        unsigned seq = found[j];
        int known = 0;
        for (i = 0; i < m; ++i) {
            if (R->reg_seq(R->ctx, i) == seq) {
                known = 1;
                break;
            }
        }
        if (!known) {
            ha_report_add(REP, seq, R->index_id, HA_FAULT_SET_MISMATCH,
                          HA_BUCKET_NA);
        }
    }
}

/*
 * Run the registered audit. This is the read-only entry point. All judgments
 * (reverse links, bucket index, per-chain duplicates, member-set equality)
 * are implemented here once; real uthash and integer double providers both
 * drive this same function.
 */
static inline void hash_audit_run(const ha_registration_t *R,
                                  const ha_input_t *IN, ha_report_t *REP)
{
    unsigned m = R->reg_count ? R->reg_count(R->ctx) : 0;
    uintptr_t *seen = NULL;
    unsigned *order_seqs = NULL;
    unsigned *bucket_seqs = NULL;
    unsigned order_n = 0, bucket_n = 0;
    unsigned order_status = 0; /* 0 skipped, 1 complete, 2 aborted */
    unsigned bucket_status = 0;
    int fatal_budget = 0;
    int incomplete = 0;      /* an anchor check failed, so coverage is partial */
    unsigned b;
    unsigned hard_cap = m + 2u;

    if (R == NULL || IN == NULL || REP == NULL ||
        R->lookup_object == NULL || R->lookup_handle == NULL ||
        R->inspect == NULL || R->read_bucket == NULL ||
        R->reg_count == NULL || R->reg_seq == NULL) {
        ha_report_add(REP ? REP : NULL, HA_SEQ_UNKNOWN,
                      R ? R->index_id : 0, HA_FAULT_AUDIT_RESOURCE,
                      HA_BUCKET_NA);
        if (REP) {
            REP->complete = 0;
        }
        return;
    }

    seen = (uintptr_t *)malloc((size_t)(m + 1u) * sizeof(uintptr_t));
    order_seqs = (unsigned *)malloc((size_t)(m + 1u) * sizeof(unsigned));
    bucket_seqs = (unsigned *)malloc((size_t)(m + 1u) * sizeof(unsigned));
    if (seen == NULL || order_seqs == NULL || bucket_seqs == NULL) {
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_AUDIT_RESOURCE, HA_BUCKET_NA);
        REP->complete = 0;
        free(seen);
        free(order_seqs);
        free(bucket_seqs);
        return;
    }

    /* ---- Phase 0: verify the four entry anchors against registration ---- */
    if (IN->table_key != R->anchor_table) {
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_UNKNOWN_TABLE, HA_BUCKET_NA);
        incomplete = 1;
    }
    if (IN->buckets_key != R->anchor_buckets) {
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_UNKNOWN_BUCKETS, HA_BUCKET_NA);
        incomplete = 1;
    }
    if (IN->head_key != R->anchor_head) {
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_UNKNOWN_ENTRY, HA_BUCKET_NA);
        incomplete = 1;
    }
    if (IN->num_buckets != R->anchor_num_buckets) {
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_BAD_RANGE, HA_BUCKET_NA);
        incomplete = 1;
    }
    if (R->anchor_capacity != HA_CAP_UNKNOWN &&
        IN->num_buckets > R->anchor_capacity) {
        /* Bucket count exceeds the registered allocation: never extend reads. */
        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                      HA_FAULT_BAD_RANGE, HA_BUCKET_NA);
        incomplete = 1;
    }

    /* ---- Phase 1: app order chain (object-address identity space) ---- */
    if (IN->head_key == R->anchor_head && IN->head_key != 0) {
        uintptr_t key = IN->head_key;
        uintptr_t expected_prev = 0;
        unsigned seen_n = 0;
        unsigned steps = 0;
        order_status = 1;
        while (key != 0) {
            const ha_node_t *rec;
            ha_node_t snap;
            if (++steps > hard_cap) {
                ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                              HA_FAULT_DUPLICATE, HA_BUCKET_NA);
                order_status = 2;
                break;
            }
            rec = R->lookup_object(R->ctx, key);
            if (rec == NULL) {
                /* Unknown object reference: evidence only, never dereference. */
                ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                              HA_FAULT_UNKNOWN_ORDER_REF, HA_BUCKET_NA);
                order_status = 2;
                break;
            }
            if (!rec->readable) {
                ha_report_add(REP, rec->business_seq, R->index_id,
                              HA_FAULT_PERMISSION_DENIED, HA_BUCKET_NA);
                order_status = 2;
                break;
            }
            if (R->budget != HA_BUDGET_UNLIMITED &&
                REP->reads_used >= R->budget) {
                ha_report_add(REP, rec->business_seq, R->index_id,
                              HA_FAULT_BUDGET, HA_BUCKET_NA);
                fatal_budget = 1;
                order_status = 2;
                break;
            }
            memset(&snap, 0, sizeof(snap));
            if (R->inspect(R->ctx, rec, &snap) != 0) {
                ha_report_add(REP, rec->business_seq, R->index_id,
                              HA_FAULT_PERMISSION_DENIED, HA_BUCKET_NA);
                order_status = 2;
                break;
            }
            REP->reads_used++;
            if (ha_key_list_contains(seen, seen_n, key)) {
                ha_report_add(REP, snap.business_seq, R->index_id,
                              HA_FAULT_DUPLICATE, HA_BUCKET_NA);
                order_status = 2;
                break;
            }
            seen[seen_n++] = key;
            if (snap.order_prev != expected_prev) {
                ha_report_add(REP, snap.business_seq, R->index_id,
                              HA_FAULT_REVERSE_LINK, HA_BUCKET_NA);
            }
            if (order_n < m + 1u) {
                order_seqs[order_n++] = snap.business_seq;
            }
            expected_prev = key;
            key = snap.order_next;
        }
    }

    if (fatal_budget) {
        REP->complete = 0;
        free(seen);
        free(order_seqs);
        free(bucket_seqs);
        return;
    }

    /* ---- Phase 2: bucket chains (handle-address identity space) ---- */
    {
        int range_ok = (IN->table_key == R->anchor_table &&
                        IN->buckets_key == R->anchor_buckets &&
                        IN->num_buckets == R->anchor_num_buckets &&
                        (R->anchor_capacity == HA_CAP_UNKNOWN ||
                         IN->num_buckets <= R->anchor_capacity));
        if (range_ok && IN->num_buckets != 0) {
            bucket_status = 1;
            for (b = 0; b < IN->num_buckets; ++b) {
                uintptr_t head_key = 0;
                unsigned stored_count = 0;
                uintptr_t key;
                uintptr_t expected_prev = 0;
                unsigned seen_n = 0;
                unsigned walked = 0;
                unsigned steps = 0;
                if (!R->read_bucket(R->ctx, b, &head_key, &stored_count)) {
                    ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                                  HA_FAULT_UNKNOWN_BUCKETS, b);
                    bucket_status = 2;
                    break;
                }
                REP->slot_reads++;
                key = head_key;
                while (key != 0) {
                    const ha_node_t *rec;
                    ha_node_t snap;
                    if (++steps > hard_cap) {
                        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                                      HA_FAULT_DUPLICATE, b);
                        bucket_status = 2;
                        break;
                    }
                    rec = R->lookup_handle(R->ctx, key);
                    if (rec == NULL) {
                        /* Unknown handle reference: report with bucket number
                         * and stop this chain; do not dereference key. */
                        ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                                      HA_FAULT_UNKNOWN_BUCKET_REF, b);
                        bucket_status = 2;
                        break;
                    }
                    if (!rec->readable) {
                        ha_report_add(REP, rec->business_seq, R->index_id,
                                      HA_FAULT_PERMISSION_DENIED, b);
                        bucket_status = 2;
                        break;
                    }
                    if (R->budget != HA_BUDGET_UNLIMITED &&
                        REP->reads_used >= R->budget) {
                        ha_report_add(REP, rec->business_seq, R->index_id,
                                      HA_FAULT_BUDGET, b);
                        fatal_budget = 1;
                        bucket_status = 2;
                        break;
                    }
                    memset(&snap, 0, sizeof(snap));
                    if (R->inspect(R->ctx, rec, &snap) != 0) {
                        ha_report_add(REP, rec->business_seq, R->index_id,
                                      HA_FAULT_PERMISSION_DENIED, b);
                        bucket_status = 2;
                        break;
                    }
                    REP->reads_used++;
                    walked++;
                    if (ha_key_list_contains(seen, seen_n, key)) {
                        ha_report_add(REP, snap.business_seq, R->index_id,
                                      HA_FAULT_DUPLICATE, b);
                        bucket_status = 2;
                        break;
                    }
                    seen[seen_n++] = key;
                    if (snap.bucket_prev != expected_prev) {
                        ha_report_add(REP, snap.business_seq, R->index_id,
                                      HA_FAULT_REVERSE_LINK, b);
                    }
                    if ((snap.hashv & (IN->num_buckets - 1u)) != b) {
                        ha_report_add(REP, snap.business_seq, R->index_id,
                                      HA_FAULT_BUCKET_INDEX, b);
                    }
                    if (bucket_n < m + 1u) {
                        bucket_seqs[bucket_n++] = snap.business_seq;
                    }
                    expected_prev = key;
                    key = snap.bucket_next;
                }
                if (fatal_budget) {
                    break;
                }
                if (bucket_status == 1 && walked != stored_count) {
                    ha_report_add(REP, HA_SEQ_UNKNOWN, R->index_id,
                                  HA_FAULT_BUCKET_COUNT, b);
                }
            }
        }
    }

    if (fatal_budget) {
        REP->complete = 0;
        free(seen);
        free(order_seqs);
        free(bucket_seqs);
        return;
    }

    /* ---- Phase 3: member-set completeness against the registration ---- */
    if (bucket_status == 1) {
        ha_compare_member_set(R, REP, bucket_seqs, bucket_n);
        if (order_status == 1) {
            unsigned i;
            for (i = 0; i < order_n; ++i) {
                if (!ha_seq_list_contains(bucket_seqs, bucket_n,
                                          order_seqs[i])) {
                    ha_report_add(REP, order_seqs[i], R->index_id,
                                  HA_FAULT_SET_MISMATCH, HA_BUCKET_NA);
                }
            }
            for (i = 0; i < bucket_n; ++i) {
                if (!ha_seq_list_contains(order_seqs, order_n,
                                          bucket_seqs[i])) {
                    ha_report_add(REP, bucket_seqs[i], R->index_id,
                                  HA_FAULT_SET_MISMATCH, HA_BUCKET_NA);
                }
            }
        }
    } else if (order_status == 1) {
        ha_compare_member_set(R, REP, order_seqs, order_n);
    }

    REP->complete = (!incomplete && order_status != 2 && bucket_status != 2);
    free(seen);
    free(order_seqs);
    free(bucket_seqs);
}

#ifdef __cplusplus
}
#endif

#endif /* HASH_AUDIT_H */
