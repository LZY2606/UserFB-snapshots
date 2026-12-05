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

#ifndef UTHASH_AUDIT_H
#define UTHASH_AUDIT_H

/*
 * uthash_audit.h - read-only, non-fatal integrity audit for uthash tables.
 *
 * Unlike the internal HASH_FSCK (which trusts every chain pointer and
 * exits on the first inconsistency), this audit never dereferences a
 * pointer that has not first been authenticated through the caller's
 * registry.  The caller owns the registry and decides which objects,
 * hash handles, tables and bucket arrays may be read; the audit only
 * supplies comparison keys.  An unconfirmed reference is reported as
 * evidence and the branch stops there - it is never chased.
 *
 * The audit performs no writes and never calls exit().  It is safe to
 * invoke while holding the lock that normally protects the table, as
 * long as the registry itself is consistent with that lock.
 *
 * Design constraints enforced here:
 *   - table metadata is only read after the table address is registered;
 *   - bucket storage is bounded by the registered valid bucket range,
 *     never by an allocation capacity guessed from anything else;
 *   - application-order links carry object addresses and are looked up
 *     through the object registry; bucket links carry UT_hash_handle
 *     addresses and are looked up through the handle registry;
 *   - ELMT_FROM_HH / HH_FROM_ELMT / member-offset arithmetic are never
 *     used to obtain an address that is then read: every readable
 *     address comes from a successful registry lookup;
 *   - each confirmed record is charged against a read budget; when the
 *     budget is exhausted the audit reports the facts gathered so far
 *     plus the unfinished portion and stops.
 */

#include "uthash.h"
#include <stddef.h>   /* NULL, size_t */

#ifdef __cplusplus
extern "C" {
#endif

/* Fault classes.  Reports carry only business id, index id, class and
 * (where applicable) bucket number. */
typedef enum uthash_audit_fault {
    UT_AUDIT_FAULT_NONE = 0,
    UT_AUDIT_FAULT_UNKNOWN_TABLE,        /* table header not registered       */
    UT_AUDIT_FAULT_UNKNOWN_BUCKETS,      /* bucket array base not registered  */
    UT_AUDIT_FAULT_BUCKET_RANGE,         /* registered range disagrees with
                                            the table's bucket count          */
    UT_AUDIT_FAULT_UNKNOWN_ORDER_REF,    /* unregistered app-order object     */
    UT_AUDIT_FAULT_UNKNOWN_BUCKET_REF,   /* unregistered bucket-chain handle  */
    UT_AUDIT_FAULT_REVERSE_LINK,         /* back link does not match          */
    UT_AUDIT_FAULT_BUCKET_INDEX,         /* handle sits in the wrong bucket   */
    UT_AUDIT_FAULT_DUPLICATE,            /* same member twice on one chain    */
    UT_AUDIT_FAULT_MEMBERSHIP,           /* order and bucket chains are not
                                            the same member set               */
    UT_AUDIT_FAULT_COUNT,                /* stored count disagrees with the
                                            handles actually walked           */
    UT_AUDIT_FAULT_BUDGET,               /* read budget exhausted             */
    UT_AUDIT_FAULT__COUNT
} uthash_audit_fault_t;

/* One piece of evidence.  business and index are caller-supplied ids;
 * bucket is UTHASH_AUDIT_NO_BUCKET for faults that do not name a bucket. */
#define UTHASH_AUDIT_NO_BUCKET ((unsigned)-1)

typedef struct uthash_audit_report {
    unsigned long       business; /* business serial number, or 0       */
    unsigned            index;    /* index id supplied to the audit     */
    uthash_audit_fault_t fault;
    unsigned            bucket;
} uthash_audit_report_t;

/* A confirmed handle record, handed over only after a registry lookup
 * succeeds.  The audit reads the members through hh itself; it never
 * reconstructs the object address via the table's handle offset. */
typedef struct uthash_audit_record {
    void                     *object;   /* readable enclosing object       */
    struct UT_hash_handle    *hh;       /* exact handle for this index      */
    unsigned long             business; /* business serial number           */
    int                       readable; /* nonzero if reads are permitted   */
} uthash_audit_record_t;

/* Return values of the registry's lookup_table callback, so an unknown
 * table header, an unknown bucket array and a bucket-range mismatch can
 * be reported as distinct fault classes. */
typedef enum uthash_audit_table_status {
    UT_AUDIT_TABLE_OK = 0,
    UT_AUDIT_TABLE_UNKNOWN_TABLE,
    UT_AUDIT_TABLE_UNKNOWN_BUCKETS,
    UT_AUDIT_TABLE_RANGE_MISMATCH
} uthash_audit_table_status_t;

/*
 * Caller-supplied registry.  Every callback receives the registry state
 * as its first argument so multiple tables can share one implementation.
 * Unknown values are pure comparison keys: the callback must not read
 * through them.  A successful lookup fills *out and returns 1; an
 * unknown value returns 0 and leaves *out untouched.
 */
typedef struct uthash_audit_registry {
    /* Authenticate the table header reached through the confirmed head
     * handle.  On OK the registry itself reads the header metadata (it
     * is the party that registered this table) and hands back the
     * trusted bucket base and trusted bucket count, which must agree
     * with the registered bucket-array range.  The audit never reads a
     * bucket through any other base or beyond this count.  The three
     * failure kinds stay distinguishable. */
    uthash_audit_table_status_t (*lookup_table)(void *state,
                         const struct UT_hash_table *table,
                         unsigned index,
                         const struct UT_hash_bucket **trusted_base,
                         unsigned *trusted_num_buckets);

    /* Resolve an application-order reference (an object address, as
     * stored in UT_hash_handle.prev / .next). */
    int  (*lookup_object)(void *state,
                          const void *object_key,
                          unsigned index,
                          uthash_audit_record_t *out);

    /* Resolve a bucket-chain reference (a UT_hash_handle address, as
     * stored in hh_prev / hh_next). */
    int  (*lookup_handle)(void *state,
                          const struct UT_hash_handle *handle_key,
                          unsigned index,
                          uthash_audit_record_t *out);
} uthash_audit_registry_t;

typedef struct uthash_audit_result {
    unsigned              index;        /* index that was audited            */
    unsigned              items;        /* distinct members confirmed        */
    unsigned              buckets_seen; /* bucket headers actually read      */
    size_t                reads_used;   /* confirmed records charged         */
    size_t                reads_limit;  /* budget handed in by the caller    */
    int                   truncated;    /* nonzero: budget stopped the audit */
    int                   order_done;   /* order-chain walk completed        */
    int                   buckets_done; /* whole bucket array walked         */
    int                   membership_done; /* set comparison completed      */
    size_t                reports_count;
    uthash_audit_report_t *reports;     /* caller-owned array                */
    size_t                reports_cap;
} uthash_audit_result_t;

/*
 * Audit one index.  head is the table head element (its hh.tbl names the
 * table header); index is the caller's index id; registry authenticates
 * every reference; budget bounds the number of confirmed record reads;
 * reports/reports_cap collect evidence and result holds the summary.
 *
 * The function is read-only and always returns normally: all findings
 * are delivered through *result and the reports array.
 */
void uthash_audit_run(void *head,
                      unsigned index,
                      const uthash_audit_registry_t *registry,
                      void *registry_state,
                      size_t budget,
                      uthash_audit_report_t *reports,
                      size_t reports_cap,
                      uthash_audit_result_t *result);

const char *uthash_audit_fault_str(uthash_audit_fault_t fault);

#ifdef __cplusplus
}
#endif

#endif /* UTHASH_AUDIT_H */
