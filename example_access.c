/*
 * DUMA access-diagnostics example.
 *
 * Demonstrates why "which block contains this address now?" is not enough:
 * a stale reference to a freed block can point at the same address after the
 * allocator reuses it for a different object.  The capture/explain split freezes
 * the observation so later frees, reuse and slot growth cannot change it.
 *
 * This example only uses integer addresses; it never dereferences an address
 * under analysis, never touches a guard page or freed memory, and installs no
 * signal handler.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "duma.h"

static void print_segments(const struct duma_access_report *r)
{
    size_t i;
    for ( i = 0; i < r->segment_count; ++i )
    {
        const struct duma_access_segment *s = &r->segments[i];
        const char *kind;
        switch ( s->kind )
        {
        case DUMA_ACCESS_SEG_REQUEST:   kind = "request";   break;
        case DUMA_ACCESS_SEG_ALIGNMENT: kind = "alignment"; break;
        case DUMA_ACCESS_SEG_GUARD:     kind = "guard";     break;
        case DUMA_ACCESS_SEG_FREED:     kind = "freed";     break;
        case DUMA_ACCESS_SEG_UNKNOWN:   kind = "unknown";   break;
        case DUMA_ACCESS_SEG_INTERNAL:  kind = "internal";  break;
        case DUMA_ACCESS_SEG_FOREIGN:   kind = "foreign";   break;
        default:                        kind = "?";         break;
        }
        printf("  [0x%llx .. 0x%llx) %-9s owner=%llu\n",
               (unsigned long long)s->start,
               (unsigned long long)(s->start + s->length),
               kind, (unsigned long long)s->owner);
    }
}

static void explain(const char *title, const duma_access_event *e)
{
    struct duma_access_report r;
    if ( duma_access_explain(e, &r) != DUMA_ACCESS_OK )
    {
        printf("%s: explain failed\n", title);
        return;
    }
    printf("%s\n", title);
    printf("  kind=%s range=[0x%llx,+%zu) reference=%s\n",
           r.kind == DUMA_ACCESS_WRITE ? "write" : "read",
           (unsigned long long)r.address, r.length,
           r.unassociated ? "unassociated" : "associated");
    if ( !r.unassociated )
    {
        static const char *states[] = { "UNASSOCIATED", "LIVE", "FREED",
                                        "REALLOCATED" };
        printf("  ref identity=%llu state=%s transition_seq=%llu\n",
               (unsigned long long)r.ref_identity,
               states[(int)r.ref_state & 3],
               (unsigned long long)r.ref_transition_seq);
    }
    printf("  valid=%d out_of_bounds=%d stale_reference=%d reused_by_other=%d"
           " no_access=%d\n",
           r.valid, r.out_of_bounds, r.stale_reference, r.reused_by_other,
           r.no_access);
    {
        size_t i;
        for ( i = 0; i < r.fragment_count; ++i )
            printf("  fragment 0x%llx+%zu %s original request\n",
                   (unsigned long long)r.fragments[i].start,
                   r.fragments[i].length,
                   r.fragments[i].before_request ? "before" : "after");
    }
    print_segments(&r);
    printf("\n");
}

int main(void)
{
    unsigned char *p;
    uintptr_t address;
    duma_access_ref *ref;
    duma_access_event *e = 0, *e2 = 0;

    duma_init();

    p = malloc(32);
    if ( !p )
        return 2;
    address = (uintptr_t)p;

    /* Acquire an owning reference: unique identity + request + source. */
    ref = duma_access_acquire(address);
    if ( !ref )
        return 3;
    {
        struct duma_access_ref_facts f;
        duma_access_ref_facts(ref, &f);
        printf("acquired identity=%llu source=%s size=%zu\n\n",
               (unsigned long long)f.identity, f.source_name, f.size);
    }

    /* Observe while live. */
    if ( duma_access_capture(ref, address, 32, DUMA_ACCESS_WRITE, &e) !=
         DUMA_ACCESS_OK )
        return 4;
    explain("live, in-bounds write:", e);
    duma_access_event_release(e);

    /* One byte past the end: spatial violation, and readable alignment slack
     * would still count as out of bounds. */
    if ( duma_access_capture(ref, address + 32, 1, DUMA_ACCESS_WRITE, &e) !=
         DUMA_ACCESS_OK )
        return 5;
    explain("live, one byte past request:", e);
    duma_access_event_release(e);

    /* Free the user block while keeping the diagnostic reference.  The
     * reference does not delay protection or reuse. */
    free(p);

    if ( duma_access_capture(ref, address, 32, DUMA_ACCESS_READ, &e2) !=
         DUMA_ACCESS_OK )
        return 6;
    explain("after free, same reference:", e2);

    /* The frozen event must still explain byte-for-byte after reuse and
     * allocator churn elsewhere. */
    {
        void *churn[256];
        size_t i;
        for ( i = 0; i < 256; ++i )
            churn[i] = malloc(16);
        for ( i = 0; i < 256; ++i )
            free(churn[i]);
    }
    explain("frozen event after churn still says:", e2);

    duma_access_event_release(e2);
    duma_access_ref_release(ref);

    puts("This is why a current address lookup can misreport a stale access:");
    puts("the address may now be a live object with a different identity.");
    return 0;
}
