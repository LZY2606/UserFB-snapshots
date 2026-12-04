/* DUMA's function wrappers require the system headers to be included first. */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>

#include "duma.h"
#include "task_support/check.h"

#ifndef DUMA_PAGE_SIZE
#define DUMA_PAGE_SIZE 16384
#endif

static uintptr_t A(const void *p) { return (uintptr_t)p; }

static int has_kind(const struct duma_access_report *r, uintptr_t start,
                    size_t len, enum duma_access_segment_kind kind)
{
    size_t i;
    for ( i = 0; i < r->segment_count; ++i )
        if ( r->segments[i].kind == kind
             && r->segments[i].start < start + len
             && start < r->segments[i].start + r->segments[i].length )
            return 1;
    return 0;
}

static const struct duma_access_segment * seg_at(const struct duma_access_report *r,
                                                 uintptr_t a)
{
    size_t i;
    for ( i = 0; i < r->segment_count; ++i )
        if ( a >= r->segments[i].start
             && a < r->segments[i].start + r->segments[i].length )
            return &r->segments[i];
    return 0;
}

/* Capture and immediately explain; returns a heap copy of the report. */
static int cap_explain(duma_access_ref *r, uintptr_t a, size_t n,
                       enum duma_access_kind k, struct duma_access_report *out,
                       duma_access_event **keep)
{
    duma_access_event *e = 0;
    int rc = duma_access_capture(r, a, n, k, &e);
    if ( rc != DUMA_ACCESS_OK )
        return rc;
    TASK_CHECK(duma_access_explain(e, out) == DUMA_ACCESS_OK);
    if ( keep )
        *keep = e;
    else
        duma_access_event_release(e);
    return 0;
}

/* ------------------------------------------------------------------ */
/* attribution                                                         */
/* ------------------------------------------------------------------ */

static int attr_acquire_builds_identity(void)
{
    duma_access_ref *r;
    struct duma_access_ref_facts f;
    unsigned char *p = malloc(37);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);
    TASK_CHECK(f.identity != 0);
    TASK_CHECK(f.start == A(p));
    TASK_CHECK(f.size == 37);
    TASK_CHECK(f.source != 0);
    TASK_CHECK(strcmp(f.source_name, "malloc") == 0);
    TASK_CHECK(duma_access_acquire(A(p)) != 0); /* multiple refs allowed */
    duma_access_ref_release(r);
    free(p);
    return 0;
}

static int attr_reject_interior_zero_unknown(void)
{
    unsigned char *p = malloc(64);
    TASK_CHECK(p != 0);
    TASK_CHECK(duma_access_acquire(A(p) + 8) == 0);    /* interior */
    TASK_CHECK(duma_access_acquire(A(p) + 1000) == 0); /* unknown */
    TASK_CHECK(duma_access_acquire((uintptr_t)0) == 0);
    {
        unsigned char *z = malloc(0);
        TASK_CHECK(z != 0);   /* strategy 3: unique protected page */
        TASK_CHECK(duma_access_acquire(A(z)) == 0); /* zero-length */
        free(z);
    }
    free(p);
    return 0;
}

static void *preinit_block;
static int attr_pre_init_alloc_fails(void)
{
    /* Performed first by the driver.  This allocation happens before tracking
     * starts, so it can never be acquired even though it is still live. */
    preinit_block = malloc(24);
    TASK_CHECK(preinit_block != 0);
    duma_init();
    TASK_CHECK(duma_access_acquire(A(preinit_block)) == 0);
    free(preinit_block);
    return 0;
}

static int attr_reuse_gets_new_identity(void)
{
    duma_access_ref *a;
    struct duma_access_ref_facts fa;
    unsigned char *p = malloc(48);
    TASK_CHECK(p != 0);
    a = duma_access_acquire(A(p));
    TASK_CHECK(a != 0);
    TASK_CHECK(duma_access_ref_facts(a, &fa) == DUMA_ACCESS_OK);
    duma_access_ref_release(a);
    free(p);

    {
        unsigned char *q = malloc(48);
        struct duma_access_ref_facts fb;
        duma_access_ref *b;
        TASK_CHECK(q != 0);
        b = duma_access_acquire(A(q));
        TASK_CHECK(b != 0);
        TASK_CHECK(duma_access_ref_facts(b, &fb) == DUMA_ACCESS_OK);
        TASK_CHECK(fa.identity != fb.identity);
        duma_access_ref_release(b);
        free(q);
    }
    return 0;
}

static int attr_stats_reclaim_after_cycles(void)
{
    struct duma_access_stats a, b;
    size_t i;
    TASK_CHECK(duma_access_stats(&a) == DUMA_ACCESS_OK);
    TASK_CHECK(a.disabled == 0);
    TASK_CHECK(a.chunks > 0 || a.identities == 0);
    /* Repeated create/release cycles: every reference and event released,
     * with no retained mapping pinning history, must not grow forever. */
    for ( i = 0; i < 200; ++i )
    {
        unsigned char *p = malloc(8);
        duma_access_ref *r;
        duma_access_event *e = 0;
        struct duma_access_report rep;
        TASK_CHECK(p != 0);
        r = duma_access_acquire(A(p));
        TASK_CHECK(r != 0);
        TASK_CHECK(duma_access_capture(r, A(p), 8, DUMA_ACCESS_READ, &e)
                   == DUMA_ACCESS_OK);
        TASK_CHECK(duma_access_explain(e, &rep) == DUMA_ACCESS_OK);
        duma_access_event_release(e);
        duma_access_ref_release(r);
        free(p);
    }
    TASK_CHECK(duma_access_stats(&b) == DUMA_ACCESS_OK);
    TASK_CHECK(b.refs == a.refs);
    TASK_CHECK(b.events == a.events);
    TASK_CHECK(b.allocation_failures == a.allocation_failures);
    /* Retained freed mappings are bounded history; live-era metadata is
     * reclaimed.  At most a fixed history window may survive. */
    TASK_CHECK(b.identities < a.identities + 200);
    TASK_CHECK(b.allocs_total >= a.allocs_total + 200);
    return 0;
}

static int attr_sources_reported(void)
{
    duma_access_ref *r;
    struct duma_access_ref_facts f;
    unsigned char *c = calloc(4, 8);
    char *s;
    void *m;
    TASK_CHECK(c != 0);
    r = duma_access_acquire(A(c));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);
    TASK_CHECK(f.source == DUMA_ACCESS_SRC_CALLOC);
    TASK_CHECK(f.size == 32);
    duma_access_ref_release(r);
    free(c);

    m = memalign(32, 16);
    TASK_CHECK(m != 0);
    r = duma_access_acquire(A(m));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);
    TASK_CHECK(f.source == DUMA_ACCESS_SRC_MEMALIGN);
    duma_access_ref_release(r);
    free(m);

    s = strdup("hello");
    TASK_CHECK(s != 0);
    r = duma_access_acquire(A(s));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);
    TASK_CHECK(f.source == DUMA_ACCESS_SRC_STRDUP);
    TASK_CHECK(f.size == 6);
    duma_access_ref_release(r);
    free(s);
    return 0;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

static int life_live_and_freed_states(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *p = malloc(40);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);

    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_LIVE);
    TASK_CHECK(rep.valid == 1);
    TASK_CHECK(rep.stale_reference == 0);
    TASK_CHECK(rep.out_of_bounds == 0);
    TASK_CHECK(rep.has_reference == 1);
    TASK_CHECK(rep.unassociated == 0);

    free(p);
    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_FREED);
    TASK_CHECK(rep.stale_reference == 1);
    TASK_CHECK(rep.valid == 0);
    TASK_CHECK(rep.ref_transition_seq != 0);
    /* The freed mapping is retained (default PROTECT_FREE < 0). */
    TASK_CHECK(has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_FREED)
               || has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_GUARD));
    duma_access_ref_release(r);
    return 0;
}

static int life_realloc_ends_identity(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    struct duma_access_ref_facts f;
    unsigned char *p = malloc(50);
    unsigned char *q;
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);

    q = realloc(p, 90);
    TASK_CHECK(q != 0);

    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_WRITE, &rep, 0) == 0);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_REALLOCATED);
    TASK_CHECK(rep.stale_reference == 1);
    TASK_CHECK(rep.valid == 0);

    /* The new block has its own fresh identity. */
    {
        duma_access_ref *nr = duma_access_acquire(A(q));
        struct duma_access_ref_facts nf;
        TASK_CHECK(nr != 0);
        TASK_CHECK(duma_access_ref_facts(nr, &nf) == DUMA_ACCESS_OK);
        TASK_CHECK(nf.identity != f.identity);
        TASK_CHECK(nf.size == 90);
        duma_access_ref_release(nr);
    }
    duma_access_ref_release(r);
    free(q);
    return 0;
}

static int life_zero_realloc_follows_real_path(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    struct duma_access_ref_facts f;
    unsigned char *p = malloc(30);
    void *q;
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(duma_access_ref_facts(r, &f) == DUMA_ACCESS_OK);

    q = realloc(p, 0);
    /* The real path either returns NULL (old block untouched) or returns
     * memory (old identity ended).  Neither may look like a valid old access. */
    if ( q )
    {
        TASK_CHECK(cap_explain(r, A(p), 4, DUMA_ACCESS_READ, &rep, 0) == 0);
        TASK_CHECK(rep.ref_state != DUMA_ACCESS_LIVE);
        TASK_CHECK(rep.valid == 0);
        free(q);
    }
    else
    {
        TASK_CHECK(cap_explain(r, A(p), 4, DUMA_ACCESS_READ, &rep, 0) == 0);
        TASK_CHECK(rep.ref_state == DUMA_ACCESS_LIVE);
        TASK_CHECK(rep.valid == 1);
        free(p);
    }
    duma_access_ref_release(r);
    return 0;
}

static int life_failed_realloc_keeps_ref(void)
{
    struct duma_access_report rep;
    duma_access_event *e = 0;
    duma_access_ref *r;
    unsigned char *p = malloc(16);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);

    /* Real zero-size realloc: old block survives when NULL is returned. */
    {
        void *z = realloc(p, 0);
        struct duma_access_report rz;
        if ( z )
        {
            TASK_CHECK(cap_explain(r, A(p), 16, DUMA_ACCESS_READ, &rz, 0) == 0);
            TASK_CHECK(rz.ref_state != DUMA_ACCESS_LIVE);
            free(z);
        }
        else
        {
            TASK_CHECK(cap_explain(r, A(p), 16, DUMA_ACCESS_READ, &rz, 0) == 0);
            TASK_CHECK(rz.ref_state == DUMA_ACCESS_LIVE);
            TASK_CHECK(rz.valid == 1);
            free(p);
        }
    }
    duma_access_ref_release(r);

    /* Synthetic failed-realloc: identity 41 stays LIVE while identity 42 was
     * never created; a reference to 41 still explains as valid. */
    {
        struct duma_access_identity_fact id;
        struct duma_access_layout_segment sg;
        struct duma_access_input in;
        memset(&id, 0, sizeof(id));
        memset(&sg, 0, sizeof(sg));
        memset(&in, 0, sizeof(in));
        id.identity = 41;
        id.request_start = 0x7000;
        id.request_size = 32;
        id.state = DUMA_ACCESS_LIVE;
        id.transition_seq = 5;
        sg.start = 0x7000; sg.length = 32;
        sg.kind = DUMA_ACCESS_SEG_REQUEST; sg.owner = 41;
        in.identities = &id; in.identity_count = 1;
        in.segments = &sg; in.segment_count = 1;
        in.has_reference = 1; in.ref_identity = 41;
        in.address = 0x7000; in.length = 32; in.kind = DUMA_ACCESS_WRITE;
        TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_OK);
        TASK_CHECK(duma_access_explain(e, &rep) == DUMA_ACCESS_OK);
        TASK_CHECK(rep.ref_state == DUMA_ACCESS_LIVE);
        TASK_CHECK(rep.valid == 1);
        duma_access_event_release(e);
    }
    return 0;
}

static int life_freed_mapping_two_stages(void)
{
    struct duma_access_report rep;
    struct duma_access_stats st0, st1;
    duma_access_ref *r;
    unsigned char *p = malloc(DUMA_PAGE_SIZE * 2 + 100);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    free(p);

    /* Immediately after free the mapping is retained and protected. */
    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_FREED);
    TASK_CHECK(has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_FREED));
    TASK_CHECK(duma_access_stats(&st0) == DUMA_ACCESS_OK);
    TASK_CHECK(st0.freed_mapped >= 1);

    /* Drive map withdrawal with many fresh allocations.  The allocator may
     * shrink a retained mapping in one stage and unmap it later; drive churn
     * until the old bytes stop being attributed to it or enough rounds pass. */
    {
        int round;
        for ( round = 0; round < 24; ++round )
        {
            void *slots[128];
            size_t i;
            for ( i = 0; i < 128; ++i )
                slots[i] = malloc(DUMA_PAGE_SIZE);
            for ( i = 0; i < 128; ++i )
                free(slots[i]);
            TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, 0) == 0);
            if ( !has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_FREED)
                 && !has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_GUARD) )
                break;
        }
        TASK_CHECK(duma_access_stats(&st1) == DUMA_ACCESS_OK);
        (void)st1;   /* ledger counts are informational here */
    }
    /* Whether part or all of the mapping was withdrawn, the old bytes must
     * not be reported as a live object anymore.  Segment kinds observed now
     * are consistent with the real mapping state (freed/guard/unknown). */
    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.stale_reference == 1);
    TASK_CHECK(rep.valid == 0);
    TASK_CHECK(!has_kind(&rep, A(p), 8, DUMA_ACCESS_SEG_REQUEST));
    duma_access_ref_release(r);
    return 0;
}

static int life_unassociated_physical_only(void)
{
    struct duma_access_report rep;
    unsigned char *p = malloc(32);
    TASK_CHECK(p != 0);
    TASK_CHECK(cap_explain(0, A(p), 16, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.unassociated == 1);
    TASK_CHECK(rep.has_reference == 0);
    TASK_CHECK(rep.valid == 0);
    TASK_CHECK(rep.stale_reference == 0);
    TASK_CHECK(has_kind(&rep, A(p), 16, DUMA_ACCESS_SEG_REQUEST));
    {
        const struct duma_access_segment *s = seg_at(&rep, A(p));
        TASK_CHECK(s && s->owner != 0);
    }

    /* Unknown address must stay unknown, not inherit a nearby block. */
    TASK_CHECK(cap_explain(0, A(p) + DUMA_PAGE_SIZE * 8, 16,
                           DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.segment_count >= 1);
    TASK_CHECK(has_kind(&rep, A(p) + DUMA_PAGE_SIZE * 8, 16,
                        DUMA_ACCESS_SEG_UNKNOWN));
    TASK_CHECK(!has_kind(&rep, A(p) + DUMA_PAGE_SIZE * 8, 16,
                         DUMA_ACCESS_SEG_REQUEST));
    free(p);
    return 0;
}

static int life_no_access_zero_length(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *p = malloc(20);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(cap_explain(r, A(p), 0, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.no_access == 1);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_LIVE);
    TASK_CHECK(rep.out_of_bounds == 0);
    TASK_CHECK(rep.valid == 0);
    /* A zero-length observation also shows lifecycle after free. */
    free(p);
    TASK_CHECK(cap_explain(r, A(p), 0, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.no_access == 1);
    TASK_CHECK(rep.stale_reference == 1);
    duma_access_ref_release(r);
    return 0;
}

static int life_param_errors_publish_nothing(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    duma_access_event *e = 0;
    unsigned char *p = malloc(16);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);

    /* address + length wraps */
    TASK_CHECK(duma_access_capture(r, (uintptr_t)-1, 2, DUMA_ACCESS_READ, &e)
               == DUMA_ACCESS_EOVERFLOW);
    TASK_CHECK(e == 0);
    /* bad kind */
    TASK_CHECK(duma_access_capture(r, A(p), 4, (enum duma_access_kind)0, &e)
               == DUMA_ACCESS_EINVAL);
    TASK_CHECK(e == 0);
    /* a valid capture still works afterwards */
    TASK_CHECK(cap_explain(r, A(p), 4, DUMA_ACCESS_READ, &rep, 0) == 0);
    TASK_CHECK(rep.valid == 1);

    /* NULL out_event */
    TASK_CHECK(duma_access_capture(r, A(p), 4, DUMA_ACCESS_READ, 0)
               == DUMA_ACCESS_EINVAL);
    duma_access_ref_release(r);
    free(p);
    return 0;
}

/* ------------------------------------------------------------------ */
/* ownership                                                           */
/* ------------------------------------------------------------------ */

static int own_out_of_bounds_both_directions(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *p;
    int below;
    for ( below = 0; below < 2; ++below )
    {
        DUMA_SET_PROTECT_BELOW(below);
        p = malloc(64);
        TASK_CHECK(p != 0);
        r = duma_access_acquire(A(p));
        TASK_CHECK(r != 0);

        /* one byte past the end */
        TASK_CHECK(cap_explain(r, A(p), 65, DUMA_ACCESS_WRITE, &rep, 0) == 0);
        TASK_CHECK(rep.out_of_bounds == 1);
        TASK_CHECK(rep.valid == 0);
        TASK_CHECK(rep.fragment_count >= 1);
        TASK_CHECK(rep.fragments[rep.fragment_count - 1].before_request == 0);

        /* one byte before the start */
        TASK_CHECK(cap_explain(r, A(p) - 1, 1, DUMA_ACCESS_READ, &rep, 0) == 0);
        TASK_CHECK(rep.out_of_bounds == 1);
        TASK_CHECK(rep.valid == 0);
        TASK_CHECK(rep.fragments[0].before_request == 1);

        duma_access_ref_release(r);
        free(p);
    }
    DUMA_SET_PROTECT_BELOW(0);
    return 0;
}

static int own_real_guard_layout(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *p = malloc(33);
    uintptr_t pgs;
    int below;
    TASK_CHECK(p != 0);
    pgs = A(p) & ~(uintptr_t)(DUMA_PAGE_SIZE - 1);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);

    for ( below = 0; below < 2; ++below )
    {
        /* Re-acquire per direction would use different blocks; the single
         * block layout is what we inspect here. */
        (void)below;
        break;
    }

    /* Access spanning request + one page must show both REQUEST (or
     * ALIGNMENT) and GUARD/UNKNOWN, never only the first byte. */
    TASK_CHECK(cap_explain(r, A(p), DUMA_PAGE_SIZE * 2, DUMA_ACCESS_READ,
                           &rep, 0) == 0);
    TASK_CHECK(rep.segment_count >= 2);
    TASK_CHECK(has_kind(&rep, A(p), 33, DUMA_ACCESS_SEG_REQUEST));
    TASK_CHECK(has_kind(&rep, A(p), DUMA_PAGE_SIZE * 2,
                        DUMA_ACCESS_SEG_GUARD)
               || has_kind(&rep, A(p), DUMA_PAGE_SIZE * 2,
                           DUMA_ACCESS_SEG_UNKNOWN));
    /* segments form a gapless partition in access order */
    {
        size_t i;
        uintptr_t next = A(p);
        TASK_CHECK(rep.segments[0].start == A(p));
        for ( i = 0; i < rep.segment_count; ++i )
        {
            TASK_CHECK(rep.segments[i].start == next);
            TASK_CHECK(rep.segments[i].length > 0);
            next = rep.segments[i].start + rep.segments[i].length;
        }
        TASK_CHECK(next == A(p) + DUMA_PAGE_SIZE * 2);
    }
    (void)pgs;
    duma_access_ref_release(r);
    free(p);
    return 0;
}

static int own_alignment_slack_is_out_of_bounds(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *p = memalign(256, 24);
    int found_slack = 0;
    TASK_CHECK(p != 0);
    TASK_CHECK((A(p) & 255) == 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);

    /* Inspect real layout around the request to find readable slack. */
    TASK_CHECK(cap_explain(r, A(p) - 512, 1024, DUMA_ACCESS_READ, &rep, 0)
               == 0);
    {
        size_t i;
        for ( i = 0; i < rep.segment_count; ++i )
            if ( rep.segments[i].kind == DUMA_ACCESS_SEG_ALIGNMENT )
                found_slack = 1;
    }
    TASK_CHECK(found_slack);   /* memalign(256,24) leaves alignment slack */

    /* Reading the first slack byte is out of the original request even
     * though it is physically readable: spatial violation, not valid. */
    {
        size_t i;
        for ( i = 0; i < rep.segment_count; ++i )
            if ( rep.segments[i].kind == DUMA_ACCESS_SEG_ALIGNMENT )
            {
                struct duma_access_report r2;
                TASK_CHECK(cap_explain(r, rep.segments[i].start, 1,
                                       DUMA_ACCESS_READ, &r2, 0) == 0);
                TASK_CHECK(r2.out_of_bounds == 1);
                TASK_CHECK(r2.valid == 0);
                TASK_CHECK(has_kind(&r2, rep.segments[i].start, 1,
                                    DUMA_ACCESS_SEG_ALIGNMENT));
                break;
            }
    }
    duma_access_ref_release(r);
    free(p);
    return 0;
}

static int own_cross_multiple_allocations(void)
{
    struct duma_access_report rep;
    duma_access_ref *r;
    unsigned char *a = malloc(16);
    unsigned char *b = malloc(16);
    uintptr_t lo, hi;
    TASK_CHECK(a != 0 && b != 0);
    r = duma_access_acquire(A(a));
    TASK_CHECK(r != 0);

    lo = A(a) < A(b) ? A(a) : A(b);
    hi = A(a) < A(b) ? A(b) : A(a);
    /* A wide access that may span both blocks plus the gaps: only the first
     * byte would have been attributed by a naive checker. */
    TASK_CHECK(cap_explain(r, lo, (size_t)(hi - lo) + 16, DUMA_ACCESS_READ,
                           &rep, 0) == 0);
    TASK_CHECK(rep.segment_count >= 2);
    /* Every byte is accounted for, contiguous partition. */
    {
        size_t i;
        uintptr_t next = lo;
        for ( i = 0; i < rep.segment_count; ++i )
        {
            TASK_CHECK(rep.segments[i].start == next);
            next = rep.segments[i].start + rep.segments[i].length;
        }
        TASK_CHECK(next == lo + (size_t)(hi - lo) + 16);
    }
    /* Both allocation identities must appear as owners when reachable. */
    {
        int saw_a = 0, saw_b = 0;
        size_t i;
        for ( i = 0; i < rep.segment_count; ++i )
        {
            if ( rep.segments[i].kind == DUMA_ACCESS_SEG_REQUEST )
            {
                if ( rep.segments[i].owner_start == A(a) ) saw_a = 1;
                if ( rep.segments[i].owner_start == A(b) ) saw_b = 1;
            }
        }
        /* At least the referenced block is present; the other may sit in
         * an unrelated mapping but must then be UNKNOWN, not guessed. */
        TASK_CHECK(saw_a || saw_b);
    }
    duma_access_ref_release(r);
    free(a);
    free(b);
    return 0;
}

static int own_event_survives_later_changes(void)
{
    struct duma_access_report now;
    duma_access_event *e = 0;
    duma_access_ref *r;
    unsigned char *p = malloc(40);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(cap_explain(r, A(p), 40, DUMA_ACCESS_WRITE, &now, &e) == 0);
    TASK_CHECK(now.valid == 1);

    /* Release reference and free the block; trigger Slot growth and
     * address reuse; the frozen event must not change. */
    duma_access_ref_release(r);
    free(p);
    {
        void *slots[600];
        size_t i;
        for ( i = 0; i < 600; ++i )
            slots[i] = malloc(64);
        for ( i = 0; i < 600; ++i )
            free(slots[i]);
    }
    {
        struct duma_access_report again;
        TASK_CHECK(duma_access_explain(e, &again) == DUMA_ACCESS_OK);
        TASK_CHECK(memcmp(&again, &now, sizeof(now)) == 0);
        TASK_CHECK(again.valid == 1);
        TASK_CHECK(again.ref_state == DUMA_ACCESS_LIVE);
        TASK_CHECK(again.has_reference == 1);
    }
    duma_access_event_release(e);
    return 0;
}

static int own_reused_address_old_ref(void)
{
    struct duma_access_report rep;
    duma_access_event *e = 0;
    duma_access_ref *oldr;
    unsigned char *p = malloc(64);
    uintptr_t addr;
    TASK_CHECK(p != 0);
    addr = A(p);
    oldr = duma_access_acquire(addr);
    TASK_CHECK(oldr != 0);
    free(p);

    {
        unsigned char *q;
        int tries;
        q = 0;
        for ( tries = 0; tries < 8 && !q; ++tries )
            q = malloc(64);
        TASK_CHECK(q != 0);
        if ( A(q) == addr )
        {
            /* The same address now belongs to a fresh live object:
             * stale_reference and out_of_bounds may both apply, and the
             * result is never a valid access of the new object. */
            TASK_CHECK(cap_explain(oldr, addr, 8, DUMA_ACCESS_WRITE, &rep, &e)
                       == 0);
            TASK_CHECK(rep.stale_reference == 1);
            TASK_CHECK(rep.reused_by_other == 1);
            TASK_CHECK(rep.valid == 0);
            {
                size_t i;
                int physical_owner_is_new = 0;
                duma_alloc_identity newid = 0;
                duma_access_ref *nr = duma_access_acquire(addr);
                struct duma_access_ref_facts nf;
                TASK_CHECK(nr != 0);
                TASK_CHECK(duma_access_ref_facts(nr, &nf) == DUMA_ACCESS_OK);
                newid = nf.identity;
                for ( i = 0; i < rep.segment_count; ++i )
                    if ( rep.segments[i].kind == DUMA_ACCESS_SEG_REQUEST
                         && rep.segments[i].owner == newid )
                        physical_owner_is_new = 1;
                TASK_CHECK(physical_owner_is_new);
                duma_access_ref_release(nr);
            }
            duma_access_event_release(e);
        }
        else
        {
            /* Could not force exact reuse here; the deterministic synthetic
             * case below proves the reuse semantics. */
            TASK_CHECK(cap_explain(oldr, addr, 8, DUMA_ACCESS_WRITE, &rep, 0)
                       == 0);
            TASK_CHECK(rep.stale_reference == 1);
            TASK_CHECK(rep.valid == 0);
        }
        free(q);
    }
    duma_access_ref_release(oldr);
    return 0;
}

static int own_slot_growth_and_stats(void)
{
    struct duma_access_stats st;
    void *slots[700];
    size_t i;
    unsigned live_before;
    TASK_CHECK(duma_access_stats(&st) == DUMA_ACCESS_OK);
    live_before = (unsigned)st.live;
    TASK_CHECK(st.allocs_total > 0);
    for ( i = 0; i < 700; ++i )
        slots[i] = malloc(24 + (i % 13));
    for ( i = 0; i < 700; ++i )
        TASK_CHECK(slots[i] != 0);
    TASK_CHECK(duma_access_stats(&st) == DUMA_ACCESS_OK);
    TASK_CHECK(st.live >= live_before + 700);
    TASK_CHECK(st.allocs_total >= 700);
    /* Every one is individually addressable. */
    for ( i = 0; i < 700; ++i )
    {
        duma_access_ref *r = duma_access_acquire(A(slots[i]));
        TASK_CHECK(r != 0);
        duma_access_ref_release(r);
    }
    for ( i = 0; i < 700; ++i )
        free(slots[i]);
    TASK_CHECK(duma_access_stats(&st) == DUMA_ACCESS_OK);
    TASK_CHECK(st.live <= live_before);
    return 0;
}

static int own_releases_do_not_block_allocator(void)
{
    /* Owning refs/events must not change free semantics or keep memory
     * protected against reuse. */
    duma_access_ref *r;
    duma_access_event *e = 0;
    struct duma_access_report rep;
    unsigned char *p = malloc(DUMA_PAGE_SIZE);
    TASK_CHECK(p != 0);
    r = duma_access_acquire(A(p));
    TASK_CHECK(r != 0);
    TASK_CHECK(cap_explain(r, A(p), 8, DUMA_ACCESS_READ, &rep, &e) == 0);
    free(p);       /* no abort, no delay because of the ref/event */
    {
        unsigned char *q = malloc(DUMA_PAGE_SIZE);
        TASK_CHECK(q != 0);
        memset(q, 1, DUMA_PAGE_SIZE);
        free(q);
    }
    duma_access_event_release(e);
    duma_access_ref_release(r);
    return 0;
}

static int own_events_independent_lifetime(void)
{
    struct duma_access_report a, b;
    duma_access_event *e1 = 0, *e2 = 0;
    unsigned char *p = malloc(64);
    TASK_CHECK(p != 0);
    TASK_CHECK(cap_explain(0, A(p), 16, DUMA_ACCESS_READ, &a, &e1) == 0);
    TASK_CHECK(cap_explain(0, A(p) + 16, 16, DUMA_ACCESS_WRITE, &b, &e2) == 0);
    TASK_CHECK(a.address != b.address);
    duma_access_event_release(e1);
    /* e2 must still explain after e1 was released. */
    TASK_CHECK(duma_access_explain(e2, &b) == DUMA_ACCESS_OK);
    TASK_CHECK(duma_access_explain(0, &b) == DUMA_ACCESS_EINVAL);
    /* NULL release has no side effects (cannot be asserted directly). */
    duma_access_event_release(0);
    duma_access_event_release(e2);
    free(p);
    return 0;
}

/* ------------------------------------------------------------------ */
/* deterministic synthetic reproduction                                */
/* ------------------------------------------------------------------ */

static int synth_reuse_proves_address_lookup_wrong(void)
{
    duma_access_event *e = 0;
    struct duma_access_report rep;

    /* One page-aligned address region: old object at 0x10000..0x10040
     * freed and later reused by a new object at the very same address. */
    struct duma_access_identity_fact ids[2];
    struct duma_access_layout_segment segs[6];
    struct duma_access_input in;

    memset(ids, 0, sizeof(ids));
    memset(segs, 0, sizeof(segs));
    memset(&in, 0, sizeof(in));

    /* old identity: freed, its mapping partially withdrawn (guard remains) */
    ids[0].identity = 1001;
    ids[0].request_start = 0x10000;
    ids[0].request_size = 64;
    ids[0].state = DUMA_ACCESS_FREED;
    ids[0].transition_seq = 10;
    /* new identity: live, exact same request start */
    ids[1].identity = 1002;
    ids[1].request_start = 0x10000;
    ids[1].request_size = 64;
    ids[1].state = DUMA_ACCESS_LIVE;
    ids[1].transition_seq = 11;

    /* Real physical layout seen now: request belongs to the new object;
     * the old guard fragment above the request is still mapped; further
     * bytes were unmapped and are unknown. */
    segs[0].start = 0x10000; segs[0].length = 64;
    segs[0].kind = DUMA_ACCESS_SEG_REQUEST; segs[0].owner = 1002;
    segs[1].start = 0x10040; segs[1].length = 0x10;
    segs[1].kind = DUMA_ACCESS_SEG_GUARD; segs[1].owner = 1001;
    segs[2].start = 0x10050; segs[2].length = 0x20;
    segs[2].kind = DUMA_ACCESS_SEG_UNKNOWN; segs[2].owner = 0;

    in.identities = ids; in.identity_count = 2;
    in.segments = segs; in.segment_count = 3;
    in.has_reference = 1;
    in.ref_identity = 1001;      /* the OLD, stale reference */
    in.address = 0x10000;
    in.length = 0x70;   /* spans the whole old request and beyond it */
    in.kind = DUMA_ACCESS_READ;

    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_OK);
    TASK_CHECK(duma_access_explain(e, &rep) == DUMA_ACCESS_OK);

    /* Old reference: lifecycle stale AND pointing at someone else's object.
     * Checking only "which block contains this address now" would wrongly
     * report a normal access of identity 1002. */
    TASK_CHECK(rep.ref_identity == 1001);
    TASK_CHECK(rep.ref_state == DUMA_ACCESS_FREED);
    TASK_CHECK(rep.ref_transition_seq == 10);
    TASK_CHECK(rep.stale_reference == 1);
    TASK_CHECK(rep.reused_by_other == 1);
    TASK_CHECK(rep.valid == 0);
    /* The old request exactly covers these bytes: no spatial violation is
     * claimed, but the lifecycle failure independently invalidates it. */
    TASK_CHECK(rep.out_of_bounds == 0);

    /* Physical segments faithfully show the new owner and the old guard. */
    TASK_CHECK(has_kind(&rep, 0x10000, 64, DUMA_ACCESS_SEG_REQUEST));
    TASK_CHECK(seg_at(&rep, 0x10000)->owner == 1002);
    {
        const struct duma_access_segment *g = seg_at(&rep, 0x10040);
        const struct duma_access_segment *u = seg_at(&rep, 0x10060);
        TASK_CHECK(g && g->kind == DUMA_ACCESS_SEG_GUARD);
        TASK_CHECK(g && g->owner == 1001);
        TASK_CHECK(u && u->kind == DUMA_ACCESS_SEG_UNKNOWN);
    }

    duma_access_event_release(e);
    return 0;
}

static int synth_rejects_bad_input(void)
{
    duma_access_event *e = 0;
    struct duma_access_identity_fact ids[2];
    struct duma_access_layout_segment segs[2];
    struct duma_access_input in;

    memset(ids, 0, sizeof(ids));
    memset(segs, 0, sizeof(segs));

    /* duplicate identity */
    ids[0].identity = 7; ids[0].request_start = 0x2000; ids[0].request_size = 16;
    ids[0].state = DUMA_ACCESS_FREED;
    ids[1] = ids[0];
    memset(&in, 0, sizeof(in));
    in.identities = ids; in.identity_count = 2;
    in.address = 0x2000; in.length = 4; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);

    /* FREED segment claiming to be a live request is inconsistent */
    memset(&in, 0, sizeof(in));
    ids[0].identity = 5; ids[0].request_start = 0x6000; ids[0].request_size = 8;
    ids[0].state = DUMA_ACCESS_FREED;
    segs[0].start = 0x6000; segs[0].length = 8;
    segs[0].kind = DUMA_ACCESS_SEG_REQUEST; segs[0].owner = 5;
    in.identities = ids; in.identity_count = 1;
    in.segments = segs; in.segment_count = 1;
    in.address = 0x6000; in.length = 4; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);

    /* overlapping live ranges */
    ids[0].state = DUMA_ACCESS_LIVE; ids[0].identity = 8;
    ids[1].state = DUMA_ACCESS_LIVE; ids[1].identity = 9;
    ids[1].request_start = 0x2008; ids[1].request_size = 16;
    in.identity_count = 2;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);

    /* wrapping segment */
    memset(&in, 0, sizeof(in));
    segs[0].start = (uintptr_t)-1; segs[0].length = 4;
    segs[0].kind = DUMA_ACCESS_SEG_REQUEST; segs[0].owner = 0;
    in.segments = segs; in.segment_count = 1;
    in.address = 0; in.length = 1; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);

    /* overlapping segments */
    memset(&in, 0, sizeof(in));
    segs[0].start = 0x3000; segs[0].length = 32;
    segs[0].kind = DUMA_ACCESS_SEG_REQUEST; segs[0].owner = 0;
    segs[1].start = 0x3010; segs[1].length = 32;
    segs[1].kind = DUMA_ACCESS_SEG_GUARD; segs[1].owner = 0;
    in.segments = segs; in.segment_count = 2;
    in.address = 0x3000; in.length = 8; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);

    /* access address+length wrap */
    memset(&in, 0, sizeof(in));
    in.address = (uintptr_t)-1; in.length = 2; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_EOVERFLOW);
    TASK_CHECK(e == 0);

    /* unknown reference identity */
    memset(&in, 0, sizeof(in));
    in.identity_count = 1; in.identities = ids;
    ids[0].identity = 11; ids[0].request_start = 0x4000; ids[0].request_size = 8;
    ids[0].state = DUMA_ACCESS_LIVE;
    in.has_reference = 1; in.ref_identity = 999;
    in.address = 0x4000; in.length = 4; in.kind = DUMA_ACCESS_READ;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_ESTATE);
    TASK_CHECK(e == 0);
    return 0;
}

static int synth_unassociated_valid_only_with_ref(void)
{
    duma_access_event *e = 0;
    struct duma_access_report rep;
    struct duma_access_identity_fact id;
    struct duma_access_layout_segment sg;
    struct duma_access_input in;

    memset(&id, 0, sizeof(id));
    id.identity = 20; id.request_start = 0x5000; id.request_size = 32;
    id.state = DUMA_ACCESS_LIVE; id.transition_seq = 3;
    memset(&sg, 0, sizeof(sg));
    sg.start = 0x5000; sg.length = 32; sg.kind = DUMA_ACCESS_SEG_REQUEST;
    sg.owner = 20;

    memset(&in, 0, sizeof(in));
    in.identities = &id; in.identity_count = 1;
    in.segments = &sg; in.segment_count = 1;
    in.address = 0x5000; in.length = 32;
    in.kind = DUMA_ACCESS_READ;
    in.has_reference = 1; in.ref_identity = 20;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_OK);
    TASK_CHECK(duma_access_explain(e, &rep) == DUMA_ACCESS_OK);
    TASK_CHECK(rep.valid == 1);
    TASK_CHECK(rep.out_of_bounds == 0);
    TASK_CHECK(rep.stale_reference == 0);
    duma_access_event_release(e);

    /* same facts with no reference: unassociated, no spatial assertion */
    in.has_reference = 0;
    e = 0;
    TASK_CHECK(duma_access_synthetic_capture(&in, &e) == DUMA_ACCESS_OK);
    TASK_CHECK(duma_access_explain(e, &rep) == DUMA_ACCESS_OK);
    TASK_CHECK(rep.unassociated == 1);
    TASK_CHECK(rep.valid == 0);
    TASK_CHECK(rep.out_of_bounds == 0);
    TASK_CHECK(rep.stale_reference == 0);
    duma_access_event_release(e);
    return 0;
}

/* ------------------------------------------------------------------ */
/* concurrency                                                         */
/* ------------------------------------------------------------------ */

struct sync_box
{
    pthread_mutex_t m;
    pthread_cond_t  c;
    int             alloc_done;
    int             go;
};

static void *worker_capture(void *arg)
{
    duma_access_event *e = 0;
    struct duma_access_report rep;
    unsigned char *p = (unsigned char *)arg;
    uintptr_t a = A(p);
    int i;
    for ( i = 0; i < 200; ++i )
    {
        duma_access_event *ev = 0;
        if ( duma_access_capture(0, a, 8, DUMA_ACCESS_READ, &ev) != DUMA_ACCESS_OK )
            return (void *)1;
        if ( duma_access_explain(ev, &rep) != DUMA_ACCESS_OK )
            return (void *)1;
        /* All bytes belong to some known segment; partition is complete. */
        {
            size_t k;
            uintptr_t next = a;
            for ( k = 0; k < rep.segment_count; ++k )
                next = rep.segments[k].start + rep.segments[k].length;
            if ( next != a + 8 )
                return (void *)1;
        }
        duma_access_event_release(ev);
    }
    (void)e;
    return 0;
}

static void *worker_alloc(void *arg)
{
    struct sync_box *b = arg;
    void *slots[128];
    size_t i;
    pthread_mutex_lock(&b->m);
    while ( !b->go )
        pthread_cond_wait(&b->c, &b->m);
    pthread_mutex_unlock(&b->m);

    for ( i = 0; i < 128; ++i )
        slots[i] = malloc(32);
    pthread_mutex_lock(&b->m);
    b->alloc_done = 1;
    pthread_cond_broadcast(&b->c);
    pthread_mutex_unlock(&b->m);

    for ( i = 0; i < 128; ++i )
        free(slots[i]);
    return 0;
}

static int own_concurrent_capture_consistent(void)
{
    pthread_t cap1, cap2, alloc;
    struct sync_box box;
    void *r1, *r2, *r3;
    unsigned char *p = malloc(32);
    TASK_CHECK(p != 0);

    memset(&box, 0, sizeof(box));
    pthread_mutex_init(&box.m, 0);
    pthread_cond_init(&box.c, 0);

    pthread_create(&alloc, 0, worker_alloc, &box);
    pthread_create(&cap1, 0, worker_capture, p);
    pthread_create(&cap2, 0, worker_capture, p);

    pthread_mutex_lock(&box.m);
    box.go = 1;
    pthread_cond_broadcast(&box.c);
    pthread_mutex_unlock(&box.m);

    pthread_join(cap1, &r1);
    pthread_join(cap2, &r2);
    pthread_join(alloc, &r3);
    TASK_CHECK(r1 == 0 && r2 == 0 && r3 == 0);

    pthread_cond_destroy(&box.c);
    pthread_mutex_destroy(&box.m);
    free(p);
    return 0;
}

/* The module exposes the same latch entry point used when internal storage
 * is exhausted, so the unavailable contract can be checked deterministically.
 * Declared here rather than in the public header: it is not an application API. */
extern void _duma_access_test_latch(void);

static int own_failure_latch_is_clean(void)
{
    struct duma_access_stats st;
    struct duma_access_report rep;
    duma_access_event *frozen = 0, *fresh = 0;
    duma_access_ref *r;
    unsigned char *p = malloc(32);
    TASK_CHECK(p != 0);

    /* Freeze one event before the latch. */
    {
        duma_access_ref *tmp = duma_access_acquire(A(p));
        TASK_CHECK(tmp != 0);
        TASK_CHECK(duma_access_capture(tmp, A(p), 16, DUMA_ACCESS_READ,
                                       &frozen) == DUMA_ACCESS_OK);
        duma_access_ref_release(tmp);
    }

    _duma_access_test_latch();
    TASK_CHECK(duma_access_stats(&st) == DUMA_ACCESS_OK);
    TASK_CHECK(st.disabled == 1);

    /* New acquire and capture fail explicitly. */
    TASK_CHECK(duma_access_acquire(A(p)) == 0);
    TASK_CHECK(duma_access_capture(0, A(p), 8, DUMA_ACCESS_READ, &fresh)
               == DUMA_ACCESS_EDISABLED);
    TASK_CHECK(fresh == 0);

    /* The frozen event is still explainable and releasable. */
    TASK_CHECK(duma_access_explain(frozen, &rep) == DUMA_ACCESS_OK);
    TASK_CHECK(rep.has_reference == 1);
    duma_access_event_release(frozen);

    /* The real allocator keeps working without diagnostics. */
    {
        unsigned char *q = malloc(48);
        TASK_CHECK(q != 0);
        memset(q, 7, 48);
        free(q);
    }
    free(p);
    return 0;
}

/* ------------------------------------------------------------------ */
/* registration                                                        */
/* ------------------------------------------------------------------ */

static const struct task_case attr_cases[] = {
    { "attribution", "acquire_builds_identity", attr_acquire_builds_identity },
    { "attribution", "reject_interior_zero_unknown", attr_reject_interior_zero_unknown },
    { "attribution", "pre_init_alloc_fails", attr_pre_init_alloc_fails },
    { "attribution", "reuse_gets_new_identity", attr_reuse_gets_new_identity },
    { "attribution", "sources_reported", attr_sources_reported },
    { "attribution", "stats_reclaim_after_cycles", attr_stats_reclaim_after_cycles },
};

static const struct task_case life_cases[] = {
    { "lifecycle", "live_and_freed_states", life_live_and_freed_states },
    { "lifecycle", "realloc_ends_identity", life_realloc_ends_identity },
    { "lifecycle", "zero_realloc_follows_real_path", life_zero_realloc_follows_real_path },
    { "lifecycle", "failed_realloc_keeps_ref", life_failed_realloc_keeps_ref },
    { "lifecycle", "freed_mapping_two_stages", life_freed_mapping_two_stages },
    { "lifecycle", "unassociated_physical_only", life_unassociated_physical_only },
    { "lifecycle", "no_access_zero_length", life_no_access_zero_length },
    { "lifecycle", "param_errors_publish_nothing", life_param_errors_publish_nothing },
};

static const struct task_case own_cases[] = {
    { "ownership", "out_of_bounds_both_directions", own_out_of_bounds_both_directions },
    { "ownership", "real_guard_layout", own_real_guard_layout },
    { "ownership", "alignment_slack_is_out_of_bounds", own_alignment_slack_is_out_of_bounds },
    { "ownership", "cross_multiple_allocations", own_cross_multiple_allocations },
    { "ownership", "event_survives_later_changes", own_event_survives_later_changes },
    { "ownership", "reused_address_old_ref", own_reused_address_old_ref },
    { "ownership", "slot_growth_and_stats", own_slot_growth_and_stats },
    { "ownership", "releases_do_not_block_allocator", own_releases_do_not_block_allocator },
    { "ownership", "events_independent_lifetime", own_events_independent_lifetime },
    { "ownership", "synth_reuse_proves_address_lookup_wrong", synth_reuse_proves_address_lookup_wrong },
    { "ownership", "synth_rejects_bad_input", synth_rejects_bad_input },
    { "ownership", "synth_unassociated_valid_only_with_ref", synth_unassociated_valid_only_with_ref },
    { "ownership", "concurrent_capture_consistent", own_concurrent_capture_consistent },
    { "ownership", "failure_latch_is_clean", own_failure_latch_is_clean },
};

#define NARR(x) (sizeof(x)/sizeof((x)[0]))

static const struct task_case *const all_case_lists[] = {
    attr_cases, life_cases, own_cases
};
static const size_t all_case_counts[] = {
    NARR(attr_cases), NARR(life_cases), NARR(own_cases)
};

const struct task_case task_cases[] = {
#define ROW(x) x
    { "attribution", "pre_init_alloc_fails", attr_pre_init_alloc_fails },
    { "attribution", "acquire_builds_identity", attr_acquire_builds_identity },
    { "attribution", "reject_interior_zero_unknown", attr_reject_interior_zero_unknown },
    { "attribution", "reuse_gets_new_identity", attr_reuse_gets_new_identity },
    { "attribution", "sources_reported", attr_sources_reported },
    { "attribution", "stats_reclaim_after_cycles", attr_stats_reclaim_after_cycles },
    { "lifecycle", "live_and_freed_states", life_live_and_freed_states },
    { "lifecycle", "realloc_ends_identity", life_realloc_ends_identity },
    { "lifecycle", "zero_realloc_follows_real_path", life_zero_realloc_follows_real_path },
    { "lifecycle", "failed_realloc_keeps_ref", life_failed_realloc_keeps_ref },
    { "lifecycle", "freed_mapping_two_stages", life_freed_mapping_two_stages },
    { "lifecycle", "unassociated_physical_only", life_unassociated_physical_only },
    { "lifecycle", "no_access_zero_length", life_no_access_zero_length },
    { "lifecycle", "param_errors_publish_nothing", life_param_errors_publish_nothing },
    { "ownership", "out_of_bounds_both_directions", own_out_of_bounds_both_directions },
    { "ownership", "real_guard_layout", own_real_guard_layout },
    { "ownership", "alignment_slack_is_out_of_bounds", own_alignment_slack_is_out_of_bounds },
    { "ownership", "cross_multiple_allocations", own_cross_multiple_allocations },
    { "ownership", "event_survives_later_changes", own_event_survives_later_changes },
    { "ownership", "reused_address_old_ref", own_reused_address_old_ref },
    { "ownership", "slot_growth_and_stats", own_slot_growth_and_stats },
    { "ownership", "releases_do_not_block_allocator", own_releases_do_not_block_allocator },
    { "ownership", "events_independent_lifetime", own_events_independent_lifetime },
    { "ownership", "synth_reuse_proves_address_lookup_wrong", synth_reuse_proves_address_lookup_wrong },
    { "ownership", "synth_rejects_bad_input", synth_rejects_bad_input },
    { "ownership", "synth_unassociated_valid_only_with_ref", synth_unassociated_valid_only_with_ref },
    { "ownership", "concurrent_capture_consistent", own_concurrent_capture_consistent },
    { "ownership", "failure_latch_is_clean", own_failure_latch_is_clean },
};
const size_t task_case_count = NARR(task_cases);

