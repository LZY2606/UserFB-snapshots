/*
 * DUMA - Red-Zone memory allocator.
 * Offline, allocation-identity aware access diagnostics.
 *
 * This module owns its own storage and never routes through the observed
 * allocation path.  It keeps a compact identity ledger, retained-freed
 * mapping facts and owning references/events; none of them pin, unprotect
 * or otherwise delay real user memory.  The real allocator adapter in duma.c
 * supplies trusted facts while holding DUMA's lock; the interpreter here
 * never reads allocList or the slot table.
 *
 * All addresses are integers.  Nothing here dereferences a caller-supplied
 * address and no signal handler is installed.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/mman.h>
#include "duma.h"
#include "duma_access_internal.h"
#include "duma_sem.h"

/* ------------------------------------------------------------------------- */
/* Direct OS storage.  Never touches malloc()/free().                        */
/* ------------------------------------------------------------------------- */

struct _access_chunk
{
    void                * base;
    size_t                bytes;
    struct _access_chunk* next;
};

static struct _access_chunk * _access_chunks;
static size_t                 _access_chunk_count;
static size_t                 _access_alloc_failures;

static void * _access_raw_alloc(size_t bytes)
{
    void * p;
    size_t rounded;
    struct _access_chunk * chunk;

    if ( !bytes )
        return 0;
    if ( bytes > (size_t)-1 - 4095 )
        return 0;
    rounded = (bytes + 4095) & ~(size_t)4095;

    chunk = (struct _access_chunk *)mmap(0, sizeof(*chunk),
                                         PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ( chunk == (void *)-1 )
    {
        ++_access_alloc_failures;
        return 0;
    }
    p = mmap(0, rounded, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ( p == (void *)-1 )
    {
        munmap(chunk, sizeof(*chunk));
        ++_access_alloc_failures;
        return 0;
    }
    chunk->base = p;
    chunk->bytes = rounded;
    chunk->next = _access_chunks;
    _access_chunks = chunk;
    ++_access_chunk_count;
    return p;
}


/* ------------------------------------------------------------------------- */
/* Ledger records                                                            */
/* ------------------------------------------------------------------------- */

#define DUMA_ACCESS_STATIC_IDENTITIES 256
#define DUMA_ACCESS_STATIC_FRAGS 256

#define ACCESS_HISTORY_KEEP 128

struct duma_identity_record
{
    duma_alloc_identity identity;
    uintptr_t           request_start;
    size_t              request_size;
    unsigned            source;
    enum duma_access_ref_state state;
    unsigned long long  transition_seq;

    uintptr_t           map_start;
    size_t              map_size;         /* current mapping size, 0 = unmapped */
    uintptr_t           guard_start;
    size_t              guard_size;
    uintptr_t           slack_before_start;
    size_t              slack_before_size;
    uintptr_t           slack_after_start;
    size_t              slack_after_size;

    unsigned            refs;             /* owning references to this identity */
    int                 retained;         /* freed mapping still mapped */
    int                 in_use;
};

struct duma_frag_record
{
    uintptr_t start;
    size_t    size;
    int       in_use;
};

static struct duma_identity_record _access_static_identities[DUMA_ACCESS_STATIC_IDENTITIES];
static struct duma_frag_record     _access_static_frags[DUMA_ACCESS_STATIC_FRAGS];

static struct duma_identity_record * _access_idents = _access_static_identities;
static size_t                        _access_ident_cap = DUMA_ACCESS_STATIC_IDENTITIES;
static size_t                        _access_ident_used;

static struct duma_frag_record *     _access_frags = _access_static_frags;
static size_t                        _access_frag_cap = DUMA_ACCESS_STATIC_FRAGS;
static size_t                        _access_frag_used;

/* Stable pools: returned pointers must never move. */
#define DUMA_ACCESS_REF_POOL_ITEMS 256
#define DUMA_ACCESS_EVENT_POOL_ITEMS 256

struct duma_access_ref
{
    duma_alloc_identity identity;
    unsigned            source;
    uintptr_t           start;
    size_t              size;
    int                 in_use;
};

/* Facts about one identity, frozen with the observation. */
struct duma_access_event
{
    struct duma_access_report report;
    struct duma_access_ref_facts ref_facts;   /* zero identity if unassociated */
    int                       in_use;
};

struct _access_ref_pool
{
    struct duma_access_ref       items[DUMA_ACCESS_REF_POOL_ITEMS];
    struct _access_ref_pool    * next;
};

struct _access_event_pool
{
    struct duma_access_event     items[DUMA_ACCESS_EVENT_POOL_ITEMS];
    struct _access_event_pool  * next;
};

static struct _access_ref_pool   * _access_ref_pools;
static struct _access_event_pool * _access_event_pools;
static size_t                    _access_ref_live;
static size_t                    _access_event_live;

static int                          _access_enabled;    /* after duma_init */
static int                          _access_disabled;   /* latched off */
static int                          _access_txn_depth;
static unsigned long long           _access_next_identity = 1;
static unsigned long long           _access_next_seq = 1;
static size_t                       _access_allocs_total; /* identities ever made */

static size_t                       _access_ident_live;
static size_t                       _access_freed_mapped;

static int _access_inited;

static void _access_init_once(void)
{
    if ( _access_inited )
        return;
    _access_inited = 1;

    _access_idents = _access_static_identities;
    _access_ident_cap = DUMA_ACCESS_STATIC_IDENTITIES;
    _access_ident_used = 0;
    _access_frags = _access_static_frags;
    _access_frag_cap = DUMA_ACCESS_STATIC_FRAGS;
    _access_frag_used = 0;
    if ( _access_ref_pools )
    {
        struct _access_ref_pool *rp;
        for ( rp = _access_ref_pools; rp; rp = rp->next )
            memset(rp, 0, sizeof(*rp));
    }
    if ( _access_event_pools )
    {
        struct _access_event_pool *ep;
        for ( ep = _access_event_pools; ep; ep = ep->next )
            memset(ep, 0, sizeof(*ep));
    }
    _access_ref_pools = 0;
    _access_event_pools = 0;
    _access_ref_live = 0;
    _access_event_live = 0;
    _access_ident_live = 0;
    _access_freed_mapped = 0;
    _access_txn_depth = 0;
    _access_next_identity = 1;
    _access_next_seq = 1;
    _access_alloc_failures = 0;
    _access_chunk_count = 0;
    _access_chunks = 0;
}

void _duma_access_enable(void)
{
    _access_init_once();
    _access_enabled = 1;
}

static int _access_ready(void)
{
    return _access_enabled && !_access_disabled;
}

static void _access_latch_disabled(void)
{
    _access_disabled = 1;
}

void _duma_access_txn_begin(void)
{
    ++_access_txn_depth;
}

void _duma_access_txn_end(void)
{
    if ( _access_txn_depth > 0 )
        --_access_txn_depth;
}

/* Grow the identity ledger.  Only identity records move; no external pointer
 * refers to them (references store identity values). */
static int _access_grow_idents(void)
{
    size_t newcap = _access_ident_cap * 2;
    struct duma_identity_record * fresh;

    if ( newcap < _access_ident_cap )
        return 0;
    fresh = (struct duma_identity_record *)
        _access_raw_alloc(newcap * sizeof(*fresh));
    if ( !fresh )
        return 0;
    memcpy(fresh, _access_idents, _access_ident_used * sizeof(*fresh));
    _access_idents = fresh;
    _access_ident_cap = newcap;
    return 1;
}

static int _access_grow_frags(void)
{
    size_t newcap = _access_frag_cap * 2;
    struct duma_frag_record * fresh;

    if ( newcap < _access_frag_cap )
        return 0;
    fresh = (struct duma_frag_record *)
        _access_raw_alloc(newcap * sizeof(*fresh));
    if ( !fresh )
        return 0;
    memcpy(fresh, _access_frags, _access_frag_used * sizeof(*fresh));
    _access_frags = fresh;
    _access_frag_cap = newcap;
    return 1;
}

static struct duma_identity_record * _access_find_identity(duma_alloc_identity id)
{
    size_t i;
    if ( !id )
        return 0;
    for ( i = 0; i < _access_ident_used; ++i )
        if ( _access_idents[i].in_use && _access_idents[i].identity == id )
            return &_access_idents[i];
    return 0;
}

/* Exact live request start only: never guess a nearby block. */
static struct duma_identity_record * _access_find_live_owner(uintptr_t addr)
{
    size_t i;
    for ( i = 0; i < _access_ident_used; ++i )
    {
        struct duma_identity_record * r = &_access_idents[i];
        if ( r->in_use && r->state == DUMA_ACCESS_LIVE
             && r->request_size && r->request_start == addr )
            return r;
    }
    return 0;
}


/* Drop retained-fragment facts belonging to a record's mapping. */
/* Does any frozen event still depend on this identity's facts? */

/* Events already store every fact they report, so identity history does not
 * need to live as long as an event.  This predicate is used only for the
 * bounded-capacity fallback below. */

static void _access_frag_drop(uintptr_t map_start, size_t map_size)
{
    size_t i, w = 0;
    for ( i = 0; i < _access_frag_used; ++i )
    {
        struct duma_frag_record * f = &_access_frags[i];
        if ( f->in_use && f->start >= map_start
             && f->start <= map_start + map_size )
        {
            f->in_use = 0;
            if ( _access_freed_mapped > 0 )
                --_access_freed_mapped;
            continue;
        }
        if ( w != i )
            _access_frags[w] = _access_frags[i];
        ++w;
    }
    _access_frag_used = w;
}

/* Drop dead identities not pinned by an owning reference or a live event. */

/*
 * Reclaim history.  Live blocks and blocks with an owning reference are
 * never dropped.  Dead records without a retained mapping are dropped at
 * once; among retained freed mappings, only the most recent HISTORY_KEEP are
 * remembered so a huge protected set still cannot grow the ledger without
 * bound.  Anything dropped becomes physically UNKNOWN to later captures.
 */
static void _access_gc(void)
{
    size_t i, w = 0;
    size_t retained_seen = 0;
    size_t retained_total = 0;

    for ( i = 0; i < _access_ident_used; ++i )
        if ( _access_idents[i].in_use && _access_idents[i].state != DUMA_ACCESS_LIVE
             && _access_idents[i].retained && _access_idents[i].refs == 0 )
            ++retained_total;

    for ( i = 0; i < _access_ident_used; ++i )
    {
        struct duma_identity_record * r = &_access_idents[i];
        int drop = 0;

        if ( r->in_use && r->state != DUMA_ACCESS_LIVE && r->refs == 0 )
        {
            if ( !r->retained )
                drop = 1;
            else if ( retained_total > ACCESS_HISTORY_KEEP
                      && retained_seen < retained_total - ACCESS_HISTORY_KEEP )
            {
                /* Oldest retained mapping facts (first come, first out) do
                 * not need to exist any longer; physical protection is
                 * untouched, only diagnostics forget the old bytes. */
                drop = 1;
                if ( r->map_size )
                    _access_frag_drop(r->map_start, r->map_size);
            }
            if ( r->retained )
                ++retained_seen;
        }
        if ( drop )
            continue;
        if ( w != i )
            _access_idents[w] = _access_idents[i];
        ++w;
    }
    _access_ident_used = w;
}

/* ------------------------------------------------------------------------- */
/* Adapter notifications (called with DUMA's lock held)                      */
/* ------------------------------------------------------------------------- */

duma_alloc_identity _duma_access_note_alloc(uintptr_t request_start,
                                            size_t request_size,
                                            unsigned source,
                                            uintptr_t map_start,
                                            size_t map_size,
                                            uintptr_t guard_start,
                                            size_t guard_size,
                                            uintptr_t slack_before_start,
                                            size_t slack_before_size,
                                            uintptr_t slack_after_start,
                                            size_t slack_after_size)
{
    struct duma_identity_record * rec;
    duma_alloc_identity id;

    if ( !_access_ready() || request_size == 0 )
        return 0;

    if ( _access_ident_used == _access_ident_cap && !_access_grow_idents() )
    {
        _access_latch_disabled();
        return 0;
    }

    id = (duma_alloc_identity)_access_next_identity++;
    rec = &_access_idents[_access_ident_used++];
    memset(rec, 0, sizeof(*rec));
    rec->identity = id;
    rec->request_start = request_start;
    rec->request_size = request_size;
    rec->source = source;
    rec->state = DUMA_ACCESS_LIVE;
    rec->transition_seq = _access_next_seq++;
    rec->map_start = map_start;
    rec->map_size = map_size;
    rec->guard_start = guard_start;
    rec->guard_size = guard_size;
    rec->slack_before_start = slack_before_start;
    rec->slack_before_size = slack_before_size;
    rec->slack_after_start = slack_after_start;
    rec->slack_after_size = slack_after_size;
    rec->in_use = 1;
    ++_access_ident_live;
    ++_access_allocs_total;
    if ( _access_ident_used == _access_ident_cap && _access_ident_cap >= ACCESS_HISTORY_KEEP )
        _access_gc();

    /* Any other identity with the same exact request range is impossible
     * while this allocation is live; it also cannot be reused by another. */
    return id;
}

void _duma_access_note_free(duma_alloc_identity identity, int retained_map)
{
    struct duma_identity_record * rec;
    if ( !identity || !_access_ready() )
        return;
    rec = _access_find_identity(identity);
    if ( !rec )
        return;
    if ( rec->state == DUMA_ACCESS_LIVE )
    {
        rec->state = DUMA_ACCESS_FREED;
        rec->transition_seq = _access_next_seq++;
        if ( _access_ident_live > 0 )
            --_access_ident_live;
    }
    if ( retained_map && rec->map_size )
    {
        if ( rec->retained )
            _access_frag_drop(rec->map_start, rec->map_size);
        if ( _access_frag_used == _access_frag_cap && !_access_grow_frags() )
        {
            _access_latch_disabled();
            return;
        }
        rec->retained = 1;
        _access_frags[_access_frag_used].start = rec->map_start;
        _access_frags[_access_frag_used].size = rec->map_size;
        _access_frags[_access_frag_used].in_use = 1;
        ++_access_frag_used;
        ++_access_freed_mapped;
    }
    else
        rec->retained = 0;
    _access_gc();
}

void _duma_access_note_reallocated(duma_alloc_identity identity)
{
    struct duma_identity_record * rec;
    if ( !identity || !_access_ready() )
        return;
    rec = _access_find_identity(identity);
    if ( !rec )
        return;
    if ( rec->state == DUMA_ACCESS_LIVE )
    {
        rec->state = DUMA_ACCESS_REALLOCATED;
        rec->transition_seq = _access_next_seq++;
        if ( _access_ident_live > 0 )
            --_access_ident_live;
    }
}

void _duma_access_note_shrink(duma_alloc_identity identity,
                              uintptr_t map_start, size_t map_size)
{
    struct duma_identity_record * rec;
    if ( !identity || !_access_ready() )
        return;
    rec = _access_find_identity(identity);
    if ( !rec || rec->state == DUMA_ACCESS_LIVE )
        return;
    if ( rec->retained )
        _access_frag_drop(rec->map_start, rec->map_size);
    rec->map_start = map_start;
    rec->map_size = map_size;
    if ( map_size )
    {
        if ( _access_frag_used == _access_frag_cap && !_access_grow_frags() )
        {
            _access_latch_disabled();
            return;
        }
        _access_frags[_access_frag_used].start = map_start;
        _access_frags[_access_frag_used].size = map_size;
        _access_frags[_access_frag_used].in_use = 1;
        ++_access_frag_used;
        ++_access_freed_mapped;
        rec->retained = 1;
    }
    else
        rec->retained = 0;
}

void _duma_access_note_unmapped(duma_alloc_identity identity)
{
    struct duma_identity_record * rec;
    if ( !identity || !_access_ready() )
        return;
    rec = _access_find_identity(identity);
    if ( !rec )
        return;
    if ( rec->retained )
        _access_frag_drop(rec->map_start, rec->map_size);
    rec->retained = 0;
    rec->map_size = 0;
    rec->guard_size = 0;
    rec->slack_before_size = 0;
    rec->slack_after_size = 0;
    _access_gc();
}

void _duma_access_note_slot_cleared(duma_alloc_identity identity)
{
    /* Identity facts persist independently of the slot table. */
    (void)identity;
}

/* ------------------------------------------------------------------------- */
/* Stable reference and event pools                                          */
/* ------------------------------------------------------------------------- */

static struct duma_access_ref * _access_new_ref_slot(void)
{
    struct _access_ref_pool * p;
    int i;

    if ( !_access_ref_pools )
    {
        _access_ref_pools = (struct _access_ref_pool *)
            _access_raw_alloc(sizeof(struct _access_ref_pool));
        if ( !_access_ref_pools )
            return 0;
        memset(_access_ref_pools, 0, sizeof(*_access_ref_pools));
    }
    for ( p = _access_ref_pools; p; p = p->next )
        for ( i = 0; i < DUMA_ACCESS_REF_POOL_ITEMS; ++i )
            if ( !p->items[i].in_use )
                return &p->items[i];

    /* all full: chain a new pool */
    {
        struct _access_ref_pool * np = (struct _access_ref_pool *)
            _access_raw_alloc(sizeof(struct _access_ref_pool));
        struct _access_ref_pool * tail;
        if ( !np )
            return 0;
        memset(np, 0, sizeof(*np));
        for ( tail = _access_ref_pools; tail->next; tail = tail->next ) ;
        tail->next = np;
        return &np->items[0];
    }
}

static struct duma_access_event * _access_new_event_slot(void)
{
    struct _access_event_pool * p;
    int i;

    if ( !_access_event_pools )
    {
        _access_event_pools = (struct _access_event_pool *)
            _access_raw_alloc(sizeof(struct _access_event_pool));
        if ( !_access_event_pools )
            return 0;
        memset(_access_event_pools, 0, sizeof(*_access_event_pools));
    }
    for ( p = _access_event_pools; p; p = p->next )
        for ( i = 0; i < DUMA_ACCESS_EVENT_POOL_ITEMS; ++i )
            if ( !p->items[i].in_use )
                return &p->items[i];

    {
        struct _access_event_pool * np = (struct _access_event_pool *)
            _access_raw_alloc(sizeof(struct _access_event_pool));
        struct _access_event_pool * tail;
        if ( !np )
            return 0;
        memset(np, 0, sizeof(*np));
        for ( tail = _access_event_pools; tail->next; tail = tail->next ) ;
        tail->next = np;
        return &np->items[0];
    }
}

/* ------------------------------------------------------------------------- */
/* Acquire / release                                                         */
/* ------------------------------------------------------------------------- */

duma_access_ref * duma_access_acquire(uintptr_t user_start)
{
    struct duma_identity_record * rec;
    struct duma_access_ref * ref;

    _access_init_once();
    if ( !_access_ready() || user_start == 0 )
        return 0;

    DUMA_GET_SEMAPHORE();
    rec = _access_find_live_owner(user_start);
    if ( !rec )
    {
        DUMA_RELEASE_SEMAPHORE(0);
        return 0;
    }
    ref = _access_new_ref_slot();
    if ( !ref )
    {
        _access_latch_disabled();
        DUMA_RELEASE_SEMAPHORE(0);
        return 0;
    }
    memset(ref, 0, sizeof(*ref));
    ref->identity = rec->identity;
    ref->source = rec->source;
    ref->start = rec->request_start;
    ref->size = rec->request_size;
    ref->in_use = 1;
    ++rec->refs;
    ++_access_ref_live;
    DUMA_RELEASE_SEMAPHORE(0);
    return ref;
}

int duma_access_ref_facts(const duma_access_ref *ref,
                          struct duma_access_ref_facts *out)
{
    if ( !ref || !out || !ref->in_use )
        return DUMA_ACCESS_EINVAL;
    out->identity = ref->identity;
    out->start = ref->start;
    out->size = ref->size;
    out->source = ref->source;
    out->source_name = "unknown";
    switch ( ref->source )
    {
    case DUMA_ACCESS_SRC_MALLOC:         out->source_name = "malloc"; break;
    case DUMA_ACCESS_SRC_CALLOC:         out->source_name = "calloc"; break;
    case DUMA_ACCESS_SRC_MEMALIGN:       out->source_name = "memalign"; break;
    case DUMA_ACCESS_SRC_POSIX_MEMALIGN: out->source_name = "posix_memalign"; break;
    case DUMA_ACCESS_SRC_REALLOC:        out->source_name = "realloc"; break;
    case DUMA_ACCESS_SRC_VALLOC:         out->source_name = "valloc"; break;
    case DUMA_ACCESS_SRC_STRDUP:         out->source_name = "strdup"; break;
    case DUMA_ACCESS_SRC_INTERNAL:       out->source_name = "internal"; break;
    default: break;
    }
    return DUMA_ACCESS_OK;
}

void duma_access_ref_release(duma_access_ref *ref)
{
    struct duma_identity_record * rec;
    if ( !ref )
        return;
    if ( !ref->in_use )
        return;
    DUMA_GET_SEMAPHORE();
    rec = _access_find_identity(ref->identity);
    if ( rec && rec->refs > 0 )
        --rec->refs;
    ref->in_use = 0;
    if ( _access_ref_live > 0 )
        --_access_ref_live;
    if ( rec && rec->state != DUMA_ACCESS_LIVE && !rec->retained && rec->refs == 0 )
        _access_gc();   /* reclaim now that the last owning reference is gone */
    DUMA_RELEASE_SEMAPHORE(0);
}

void duma_access_event_release(duma_access_event *event)
{
    if ( !event )
        return;
    if ( !event->in_use )
        return;
    DUMA_GET_SEMAPHORE();
    event->in_use = 0;
    if ( _access_event_live > 0 )
        --_access_event_live;
    _access_gc();   /* last holder may have disappeared */
    DUMA_RELEASE_SEMAPHORE(0);
}

const char * duma_access_source_name(unsigned source)
{
    switch ( source )
    {
    case DUMA_ACCESS_SRC_MALLOC:         return "malloc";
    case DUMA_ACCESS_SRC_CALLOC:         return "calloc";
    case DUMA_ACCESS_SRC_MEMALIGN:       return "memalign";
    case DUMA_ACCESS_SRC_POSIX_MEMALIGN: return "posix_memalign";
    case DUMA_ACCESS_SRC_REALLOC:        return "realloc";
    case DUMA_ACCESS_SRC_VALLOC:         return "valloc";
    case DUMA_ACCESS_SRC_STRDUP:         return "strdup";
    case DUMA_ACCESS_SRC_INTERNAL:       return "internal";
    default: return "unknown";
    }
}

/* ------------------------------------------------------------------------- */
/* Shared interpreter                                                        */
/*                                                                           */
/* A capture snapshots trusted facts into these non-overlapping plain arrays  */
/* (no pointers escape, no allocList access) and then runs the same logic    */
/* for real and synthetic input.                                             */
/* ------------------------------------------------------------------------- */

#define SNAP_MAX_IDENT  4096
#define SNAP_MAX_SEG    8192

struct snap_ident
{
    duma_alloc_identity identity;
    uintptr_t           request_start;
    size_t              request_size;
    unsigned            source;
    enum duma_access_ref_state state;
    unsigned long long  transition_seq;
};

struct snap_seg
{
    uintptr_t                  start;
    size_t                     size;
    enum duma_access_segment_kind kind;
    duma_alloc_identity        owner;
};

struct snap_view
{
    struct snap_ident idents[SNAP_MAX_IDENT];
    size_t            ident_count;
    struct snap_seg   segs[SNAP_MAX_SEG];
    size_t            seg_count;
    int               overflow;
};

static struct snap_view _access_snap;   /* guarded by DUMA semaphore */

/*
 * Events must remain explainable from their own frozen data alone.  The
 * report carries, for every referenced or owner identity, the facts needed
 * to validate consistency.  This query tells the interpreter that identity
 * facts are available even when the window snapshot was trimmed for capacity.
 */
static const struct snap_ident * _snap_find(const struct snap_view *v,
                                            duma_alloc_identity id)
{
    size_t i;
    if ( !id )
        return 0;
    for ( i = 0; i < v->ident_count; ++i )
        if ( v->idents[i].identity == id )
            return &v->idents[i];
    return 0;
}

/* Range helpers, all integer.  A half-open range is [a,b). */
static int _range_wraps(uintptr_t start, size_t size)
{
    /* Half-open [start, start+size).  Wrap at the top of the integer address
     * space, including the end address itself when size is huge. */
    if ( !size )
        return 0;
    return start >= (uintptr_t)-1 - (uintptr_t)size + 1;
}

static int _range_overlap(uintptr_t a, size_t asz, uintptr_t b, size_t bsz)
{
    return a < b + bsz && b < a + asz;   /* b+bsz / a+asz pre-validated */
}

static void _snap_add_seg(struct snap_view *v, uintptr_t start, size_t size,
                          enum duma_access_segment_kind kind,
                          duma_alloc_identity owner)
{
    if ( !size )
        return;
    if ( v->seg_count >= SNAP_MAX_SEG )
    {
        v->overflow = 1;
        return;
    }
    v->segs[v->seg_count].start = start;
    v->segs[v->seg_count].size = size;
    v->segs[v->seg_count].kind = kind;
    v->segs[v->seg_count].owner = owner;
    ++v->seg_count;
}


/* Emit one record's physical facts into the snapshot. */
static void _snap_emit_record(struct snap_view *v,
                              const struct duma_identity_record *r)
{
    if ( r->state == DUMA_ACCESS_LIVE )
    {
        _snap_add_seg(v, r->request_start, r->request_size,
                      DUMA_ACCESS_SEG_REQUEST, r->identity);
        _snap_add_seg(v, r->guard_start, r->guard_size,
                      DUMA_ACCESS_SEG_GUARD, r->identity);
        _snap_add_seg(v, r->slack_before_start, r->slack_before_size,
                      DUMA_ACCESS_SEG_ALIGNMENT, r->identity);
        _snap_add_seg(v, r->slack_after_start, r->slack_after_size,
                      DUMA_ACCESS_SEG_ALIGNMENT, r->identity);
    }
    else if ( r->retained && r->map_size )
    {
        /* A freed mapping may survive after partial withdrawal.  Split the
         * surviving mapping at guard and request boundaries so the pieces
         * never overlap. */
        uintptr_t cut[6];
        size_t ncut = 0, ci;
        uintptr_t ms = r->map_start;
        uintptr_t me = r->map_start + r->map_size;

        cut[ncut++] = ms;
        if ( r->guard_size && r->guard_start > ms && r->guard_start < me )
            cut[ncut++] = r->guard_start;
        if ( r->guard_size && r->guard_start + r->guard_size > ms
             && r->guard_start + r->guard_size < me )
            cut[ncut++] = r->guard_start + r->guard_size;
        if ( r->request_size && r->request_start > ms && r->request_start < me )
            cut[ncut++] = r->request_start;
        if ( r->request_size && r->request_start + r->request_size > ms
             && r->request_start + r->request_size < me )
            cut[ncut++] = r->request_start + r->request_size;
        cut[ncut++] = me;

        for ( ci = 0; ci + 1 < ncut && v->seg_count < SNAP_MAX_SEG; ++ci )
        {
            uintptr_t a = cut[ci], b = cut[ci + 1];
            int in_guard;
            if ( a >= b )
                continue;
            in_guard = r->guard_size && a >= r->guard_start
                       && a < r->guard_start + r->guard_size;
            _snap_add_seg(v, a, (size_t)(b - a),
                          in_guard ? DUMA_ACCESS_SEG_GUARD
                                   : DUMA_ACCESS_SEG_FREED,
                          r->identity);
        }
    }
    /* Fully unmapped or reallocated-end identities contribute no physical
     * segment: their old bytes are unknown now. */
}

/* Does a record have physical facts intersecting [lo,hi)? */
static int _record_intersects(const struct duma_identity_record *r,
                              uintptr_t lo, uintptr_t hi)
{
    uintptr_t a, b;
    if ( r->state != DUMA_ACCESS_LIVE && !(r->retained && r->map_size) )
        return 0;
    if ( r->state == DUMA_ACCESS_LIVE )
    {
        a = r->request_start; b = a + r->request_size;
        if ( a < hi && lo < b ) return 1;
        a = r->guard_start; b = a + r->guard_size;
        if ( r->guard_size && a < hi && lo < b ) return 1;
        a = r->slack_before_start; b = a + r->slack_before_size;
        if ( r->slack_before_size && a < hi && lo < b ) return 1;
        a = r->slack_after_start; b = a + r->slack_after_size;
        if ( r->slack_after_size && a < hi && lo < b ) return 1;
        return 0;
    }
    a = r->map_start; b = a + r->map_size;
    return a < hi && lo < b;
}

/* Snapshot the ledger facts relevant to an access window.  Called with the
 * DUMA semaphore held.  Only records whose layout intersects the window are
 * copied, so the snapshot size scales with the observation, not with the
 * allocator's protected set.  The referenced identity is always included. */
static void _snap_from_ledger(struct snap_view *v, duma_alloc_identity must,
                              uintptr_t lo, uintptr_t hi)
{
    size_t i;

    v->ident_count = 0;
    v->seg_count = 0;
    v->overflow = 0;

    if ( must )
    {
        struct duma_identity_record * mr = _access_find_identity(must);
        if ( mr && v->ident_count < SNAP_MAX_IDENT )
        {
            struct snap_ident * si = &v->idents[v->ident_count++];
            si->identity = mr->identity;
            si->request_start = mr->request_start;
            si->request_size = mr->request_size;
            si->source = mr->source;
            si->state = mr->state;
            si->transition_seq = mr->transition_seq;
            _snap_emit_record(v, mr);
        }
    }

    for ( i = 0; i < _access_ident_used; ++i )
    {
        struct duma_identity_record * r = &_access_idents[i];
        struct snap_ident * si;

        if ( !r->in_use )
            continue;
        if ( must && r->identity == must )
            continue;               /* already copied */
        if ( !_record_intersects(r, lo, hi) )
            continue;
        if ( v->ident_count >= SNAP_MAX_IDENT || v->seg_count >= SNAP_MAX_SEG )
        {
            v->overflow = 1;        /* refuse rather than publish partial */
            break;
        }
        si = &v->idents[v->ident_count++];
        si->identity = r->identity;
        si->request_start = r->request_start;
        si->request_size = r->request_size;
        si->source = r->source;
        si->state = r->state;
        si->transition_seq = r->transition_seq;
        _snap_emit_record(v, r);
    }
}

/* Add a report segment, clipping to the access window. */
static void _rep_add_seg(struct duma_access_report *rep,
                         uintptr_t s, size_t size,
                         enum duma_access_segment_kind kind,
                         duma_alloc_identity owner,
                         uintptr_t acc, size_t acc_len,
                         const struct snap_view *v)
{
    const struct snap_ident * oi;
    uintptr_t a2, b, e;

    if ( rep->segment_count >= DUMA_ACCESS_MAX_SEGMENTS )
        return;                          /* caller detects truncation */
    if ( !size || _range_wraps(s, size) )
        return;
    a2 = s > acc ? s : acc;
    e = s + size;
    b = acc + acc_len;
    if ( e > b )
        e = b;
    if ( a2 >= e )
        return;
    rep->segments[rep->segment_count].start = a2;
    rep->segments[rep->segment_count].length = (size_t)(e - a2);
    rep->segments[rep->segment_count].kind = kind;
    rep->segments[rep->segment_count].owner = owner;
    rep->segments[rep->segment_count].owner_start = 0;
    rep->segments[rep->segment_count].owner_size = 0;
    rep->segments[rep->segment_count].owner_live = 0;
    if ( owner && (oi = _snap_find(v, owner)) != 0 )
    {
        rep->segments[rep->segment_count].owner_start = oi->request_start;
        rep->segments[rep->segment_count].owner_size = oi->request_size;
        rep->segments[rep->segment_count].owner_live =
            (oi->state == DUMA_ACCESS_LIVE);
    }
    ++rep->segment_count;
}

static int _seg_cmp(const void *pa, const void *pb)
{
    const struct duma_access_segment *a = pa, *b = pb;
    if ( a->start < b->start ) return -1;
    if ( a->start > b->start ) return 1;
    return 0;
}

/*
 * Cut the access window at every known physical boundary and record each
 * piece, filling unprotected gaps with UNKNOWN.  Overlapping physical facts
 * (which synthetic input rejects and the real layout never produces) are
 * trimmed so the report stays a non-overlapping partition.
 */
static int _build_segments(struct duma_access_report *rep,
                           const struct snap_view *v,
                           uintptr_t acc, size_t acc_len)
{
    uintptr_t end;
    uintptr_t cursor;
    size_t i;

    rep->segment_count = 0;
    if ( !acc_len )
        return DUMA_ACCESS_OK;
    end = acc + acc_len;
    cursor = acc;

    /* Copy clipped known pieces into the report, then sort by start. */
    {
        size_t candidates = 0;
        for ( i = 0; i < v->seg_count; ++i )
        {
            const struct snap_seg *sg = &v->segs[i];
            uintptr_t s = sg->start;
            size_t sz = sg->size;
            if ( !sz || _range_wraps(s, sz) )
                continue;
            if ( s >= end || s + sz <= acc )
                continue;
            if ( ++candidates > DUMA_ACCESS_MAX_SEGMENTS )
                return DUMA_ACCESS_ECOMPLEX;
            _rep_add_seg(rep, s, sz, sg->kind, sg->owner, acc, acc_len, v);
        }
    }

    if ( rep->segment_count > 1 )
        qsort(rep->segments, rep->segment_count,
              sizeof(rep->segments[0]), _seg_cmp);

    /* Walk the window: emit unknown gaps, trim overlaps.  We rebuild in
     * place using a second pass over sorted pieces. */
    {
        struct duma_access_segment out[DUMA_ACCESS_MAX_SEGMENTS];
        size_t nout = 0, k;
        cursor = acc;
        for ( k = 0; k < rep->segment_count; ++k )
        {
            struct duma_access_segment *sg = &rep->segments[k];
            uintptr_t se = sg->start + sg->length;
            if ( sg->start < cursor )
            {
                if ( se <= cursor )
                    continue;
                sg->length = (size_t)(se - cursor);
                sg->start = cursor;
            }
            if ( nout >= DUMA_ACCESS_MAX_SEGMENTS )
                return DUMA_ACCESS_ECOMPLEX;
            if ( sg->start > cursor )
            {
                out[nout].start = cursor;
                out[nout].length = (size_t)(sg->start - cursor);
                out[nout].kind = DUMA_ACCESS_SEG_UNKNOWN;
                out[nout].owner = 0;
                out[nout].owner_start = 0;
                out[nout].owner_size = 0;
                out[nout].owner_live = 0;
                if ( out[nout].length && !_range_wraps(out[nout].start, out[nout].length) )
                    ++nout;
            }
            out[nout++] = *sg;
            cursor = sg->start + sg->length;
        }
        if ( cursor < end )
        {
            if ( nout >= DUMA_ACCESS_MAX_SEGMENTS )
                return DUMA_ACCESS_ECOMPLEX;
            out[nout].start = cursor;
            out[nout].length = (size_t)(end - cursor);
            out[nout].kind = DUMA_ACCESS_SEG_UNKNOWN;
            out[nout].owner = 0;
            out[nout].owner_start = 0;
            out[nout].owner_size = 0;
            out[nout].owner_live = 0;
            ++nout;
        }
        for ( k = 0; k < nout; ++k )
            rep->segments[k] = out[k];
        rep->segment_count = nout;
    }
    return DUMA_ACCESS_OK;
}

/* ------------------------------------------------------------------------- */
/* Interpreter: lifecycle + spatial facts                                    */
/* ------------------------------------------------------------------------- */

static void _compute_fragments(struct duma_access_report *rep,
                               uintptr_t req_start, size_t req_size)
{
    uintptr_t req_end;
    uintptr_t acc_start = rep->address;
    uintptr_t acc_end = rep->address + rep->length;

    rep->fragment_count = 0;
    if ( !req_size || _range_wraps(req_start, req_size) || rep->no_access )
        return;
    req_end = req_start + req_size;
    if ( acc_start < req_start )
    {
        rep->fragments[rep->fragment_count].start = acc_start;
        rep->fragments[rep->fragment_count].length =
            (size_t)((acc_end < req_start ? acc_end : req_start) - acc_start);
        rep->fragments[rep->fragment_count].before_request = 1;
        ++rep->fragment_count;
    }
    if ( acc_end > req_end )
    {
        rep->fragments[rep->fragment_count].start =
            acc_start > req_end ? acc_start : req_end;
        rep->fragments[rep->fragment_count].length =
            (size_t)(acc_end - rep->fragments[rep->fragment_count].start);
        rep->fragments[rep->fragment_count].before_request = 0;
        ++rep->fragment_count;
    }
}

/*
 * Run the shared interpretation.  This function is used for real captures
 * and for synthetic integer input so the two cannot disagree.
 */
static int _access_interpret(const struct snap_view *v,
                             int has_ref, duma_alloc_identity ref_id,
                             uintptr_t addr, size_t len,
                             enum duma_access_kind kind,
                             struct duma_access_report *rep)
{
    const struct snap_ident *ref_ident = 0;
    int rc;

    if ( v->overflow )
        return DUMA_ACCESS_ECOMPLEX;
    memset(rep, 0, sizeof(*rep));
    rep->kind = kind;
    rep->address = addr;
    rep->length = len;
    rep->has_reference = has_ref;

    if ( kind != DUMA_ACCESS_READ && kind != DUMA_ACCESS_WRITE )
        return DUMA_ACCESS_EINVAL;
    if ( !has_ref )
        rep->unassociated = 1;
    else
    {
        ref_ident = _snap_find(v, ref_id);
        if ( !ref_ident )
            return DUMA_ACCESS_ESTATE;
        rep->ref_identity = ref_ident->identity;
        rep->ref_source = ref_ident->source;
        rep->ref_state = ref_ident->state;
        rep->ref_transition_seq = ref_ident->transition_seq;
    }

    if ( len == 0 )
    {
        rep->no_access = 1;
        if ( has_ref && ref_ident )
        {
            if ( ref_ident->state != DUMA_ACCESS_LIVE )
                rep->stale_reference = 1;
            _compute_fragments(rep, ref_ident->request_start,
                               ref_ident->request_size);
        }
        return DUMA_ACCESS_OK;
    }

    if ( _range_wraps(addr, len) )
    {
        rep->overflowed = 1;
        return DUMA_ACCESS_EOVERFLOW;
    }

    rc = _build_segments(rep, v, addr, len);
    if ( rc != DUMA_ACCESS_OK )
        return rc;

    if ( !has_ref )
        return DUMA_ACCESS_OK;   /* physical facts only */

    /* Lifecycle and spatial facts are computed independently. */
    if ( ref_ident->state == DUMA_ACCESS_LIVE )
    {
        uintptr_t req_end = ref_ident->request_start + ref_ident->request_size;
        uintptr_t acc_end = addr + len;
        if ( !(addr >= ref_ident->request_start && acc_end <= req_end) )
            rep->out_of_bounds = 1;
        else
            rep->valid = 1;
    }
    else
        rep->stale_reference = 1;

    /* A range wholly or partially covered by a *different* live identity
     * means the old reference now points at somebody else's live object. */
    {
        uintptr_t acc_end = addr + len;
        size_t i;
        for ( i = 0; i < v->ident_count; ++i )
        {
            const struct snap_ident *oi = &v->idents[i];
            if ( oi->identity == ref_ident->identity )
                continue;
            if ( oi->state != DUMA_ACCESS_LIVE || !oi->request_size )
                continue;
            if ( oi->request_start < acc_end
                 && oi->request_start + oi->request_size > addr )
            {
                if ( ref_ident->state != DUMA_ACCESS_LIVE )
                    rep->reused_by_other = 1;
                break;
            }
        }
    }

    _compute_fragments(rep, ref_ident->request_start,
                       ref_ident->request_size);

    /* valid requires a live reference and a fully in-request, non-empty
     * access; anything else is not a valid access. */
    if ( rep->valid && (rep->out_of_bounds || rep->stale_reference) )
        rep->valid = 0;
    return DUMA_ACCESS_OK;
}

/* ------------------------------------------------------------------------- */
/* Public capture / explain                                                  */
/* ------------------------------------------------------------------------- */

int duma_access_capture(duma_access_ref *ref,
                        uintptr_t address,
                        size_t length,
                        enum duma_access_kind kind,
                        duma_access_event **out_event)
{
    struct duma_access_event * ev;
    struct duma_access_report report;
    struct duma_identity_record * ref_rec = 0;
    duma_alloc_identity ref_id = 0;
    int rc;

    if ( !out_event )
        return DUMA_ACCESS_EINVAL;
    *out_event = 0;
    if ( kind != DUMA_ACCESS_READ && kind != DUMA_ACCESS_WRITE )
        return DUMA_ACCESS_EINVAL;
    if ( _range_wraps(address, length) )
        return DUMA_ACCESS_EOVERFLOW;
    _access_init_once();
    if ( !_access_ready() )
        return DUMA_ACCESS_EDISABLED;

    if ( ref )
    {
        if ( !ref->in_use )
            return DUMA_ACCESS_EINVAL;
        ref_id = ref->identity;
    }

    ev = _access_new_event_slot();
    if ( !ev )
    {
        _access_latch_disabled();
        return DUMA_ACCESS_EDISABLED;
    }

    DUMA_GET_SEMAPHORE();
    _snap_from_ledger(&_access_snap, ref_id, address, address + length);
    rc = _access_interpret(&_access_snap, ref != 0, ref_id, address,
                           length, kind, &report);
    if ( rc != DUMA_ACCESS_OK )
    {
        DUMA_RELEASE_SEMAPHORE(0);
        return rc;   /* no event published */
    }
    /* Copy the reference facts while still holding the lock; the ledger
     * record must not be touched after the lock is released. */
    memset(ev, 0, sizeof(*ev));
    ev->report = report;
    if ( ref )
    {
        ref_rec = _access_find_identity(ref_id);
        if ( !ref_rec )
        {
            DUMA_RELEASE_SEMAPHORE(0);
            return DUMA_ACCESS_ESTATE;
        }
        ev->ref_facts.identity = ref_rec->identity;
        ev->ref_facts.start = ref_rec->request_start;
        ev->ref_facts.size = ref_rec->request_size;
        ev->ref_facts.source = ref_rec->source;
        ev->ref_facts.source_name = duma_access_source_name(ref_rec->source);
    }
    DUMA_RELEASE_SEMAPHORE(0);

    ev->in_use = 1;
    ++_access_event_live;
    *out_event = ev;
    return DUMA_ACCESS_OK;
}

int duma_access_explain(const duma_access_event *event,
                        struct duma_access_report *out_report)
{
    if ( !event || !out_report || !event->in_use )
        return DUMA_ACCESS_EINVAL;
    *out_report = event->report;
    return DUMA_ACCESS_OK;
}

/* ------------------------------------------------------------------------- */
/* Synthetic integer-address input                                           */
/* ------------------------------------------------------------------------- */

static int _synthetic_has_ident(const struct duma_access_input *in)
{
    size_t i;
    for ( i = 0; i < in->identity_count; ++i )
        if ( in->identities[i].identity == in->ref_identity )
            return 1;
    return 0;
}

static int _synthetic_validate(const struct duma_access_input *in)
{
    size_t i, j;

    if ( !in || !in->kind )
        return 0;
    if ( in->identity_count == 0 || !in->identities )
        return 0;   /* the reference needs a declared identity */
    if ( in->identity_count && !in->identities )
        return 0;
    if ( in->segment_count && !in->segments )
        return 0;
    if ( in->identity_count > SNAP_MAX_IDENT || in->segment_count > SNAP_MAX_SEG )
        return 0;
    if ( in->has_reference && in->ref_identity == 0 )
        return 0;

    for ( i = 0; i < in->identity_count; ++i )
    {
        const struct duma_access_identity_fact *a = &in->identities[i];
        if ( !a->identity )
            return 0;
        if ( a->state != DUMA_ACCESS_LIVE && a->state != DUMA_ACCESS_FREED
             && a->state != DUMA_ACCESS_REALLOCATED )
            return 0;
        if ( a->state == DUMA_ACCESS_LIVE && a->request_size == 0 )
            return 0;
        if ( _range_wraps(a->request_start, a->request_size) )
            return 0;
        for ( j = 0; j < i; ++j )
        {
            const struct duma_access_identity_fact *b = &in->identities[j];
            if ( a->identity == b->identity )
                return 0;            /* duplicate identity */
            if ( (a->state == DUMA_ACCESS_LIVE && b->state == DUMA_ACCESS_LIVE)
                 && a->request_size && b->request_size
                 && _range_overlap(a->request_start, a->request_size,
                                   b->request_start, b->request_size) )
                return 0;            /* two live owners of one range */
        }
    }

    for ( i = 0; i < in->segment_count; ++i )
    {
        const struct duma_access_layout_segment *a = &in->segments[i];
        if ( !a->length )
            return 0;
        if ( _range_wraps(a->start, a->length) )
            return 0;
        if ( a->kind > DUMA_ACCESS_SEG_FOREIGN )
            return 0;
        if ( a->owner )
        {
            int found = 0;
            int k;
            for ( k = 0; k < (int)in->identity_count; ++k )
            {
                const struct duma_access_identity_fact *o = &in->identities[k];
                if ( o->identity == a->owner )
                {
                    found = 1;
                    /* A REQUEST segment is live user bytes and must belong to
                     * its live owner's original request. */
                    if ( a->kind == DUMA_ACCESS_SEG_REQUEST
                         && (o->state != DUMA_ACCESS_LIVE
                             || o->request_start != a->start
                             || o->request_size != a->length) )
                        return 0;
                }
            }
            if ( !found )
                return 0;            /* dangling owner */
        }
        for ( j = 0; j < i; ++j )
        {
            const struct duma_access_layout_segment *b = &in->segments[j];
            if ( b->start < a->start + a->length
                 && a->start < b->start + b->length )
                return 0;            /* overlapping layout */
        }
    }
    if ( in->has_reference && !_synthetic_has_ident(in))
        return 0;
    return 1;
}

int duma_access_synthetic_capture(const struct duma_access_input *input,
                                  duma_access_event **out_event)
{
    struct snap_view *v = &_access_snap;
    struct duma_access_report report;
    struct duma_access_event *ev;
    int rc;
    size_t i, j;

    if ( !out_event )
        return DUMA_ACCESS_EINVAL;
    *out_event = 0;
    if ( !input )
        return DUMA_ACCESS_EINVAL;
    if ( input->kind != DUMA_ACCESS_READ && input->kind != DUMA_ACCESS_WRITE )
        return DUMA_ACCESS_EINVAL;
    if ( _range_wraps(input->address, input->length) )
        return DUMA_ACCESS_EOVERFLOW;
    _access_init_once();
    if ( _access_disabled )
        return DUMA_ACCESS_EDISABLED;

    /* Reject illegal synthetic facts before touching storage. */
    if ( !_synthetic_validate(input) )
        return DUMA_ACCESS_ESTATE;

    ev = _access_new_event_slot();
    if ( !ev )
        return DUMA_ACCESS_EDISABLED;

    DUMA_GET_SEMAPHORE();
    v->overflow = 0;
    v->ident_count = input->identity_count;
    for ( i = 0; i < input->identity_count; ++i )
    {
        v->idents[i].identity = input->identities[i].identity;
        v->idents[i].request_start = input->identities[i].request_start;
        v->idents[i].request_size = input->identities[i].request_size;
        v->idents[i].source = DUMA_ACCESS_SRC_UNKNOWN;
        v->idents[i].state = input->identities[i].state;
        v->idents[i].transition_seq = input->identities[i].transition_seq;
    }
    v->seg_count = input->segment_count;
    for ( j = 0; j < input->segment_count; ++j )
    {
        v->segs[j].start = input->segments[j].start;
        v->segs[j].size = input->segments[j].length;
        v->segs[j].kind = input->segments[j].kind;
        v->segs[j].owner = input->segments[j].owner;
    }
    rc = _access_interpret(v, input->has_reference, input->ref_identity,
                           input->address, input->length, input->kind,
                           &report);
    /* Clear the snapshot immediately: events never hold pointers into it. */
    v->ident_count = 0;
    v->seg_count = 0;
    DUMA_RELEASE_SEMAPHORE(0);

    if ( rc != DUMA_ACCESS_OK )
        return rc;

    memset(ev, 0, sizeof(*ev));
    ev->report = report;
    if ( input->has_reference )
        for ( i = 0; i < input->identity_count; ++i )
            if ( input->identities[i].identity == input->ref_identity )
            {
                ev->ref_facts.identity = input->identities[i].identity;
                ev->ref_facts.start = input->identities[i].request_start;
                ev->ref_facts.size = input->identities[i].request_size;
                ev->ref_facts.source = DUMA_ACCESS_SRC_UNKNOWN;
                ev->ref_facts.source_name = "unknown";
                break;
            }
    ev->in_use = 1;
    ++_access_event_live;
    *out_event = ev;
    return DUMA_ACCESS_OK;
}

int duma_access_stats(struct duma_access_stats *out)
{
    if ( !out )
        return DUMA_ACCESS_EINVAL;
    _access_init_once();
    memset(out, 0, sizeof(*out));
    DUMA_GET_SEMAPHORE();
    out->identities = _access_ident_used;
    out->live = _access_ident_live;
    out->freed_mapped = _access_freed_mapped;
    out->refs = _access_ref_live;
    out->events = _access_event_live;
    out->chunks = _access_chunk_count;
    out->allocation_failures = _access_alloc_failures;
    out->allocs_total = _access_allocs_total;
    out->disabled = _access_disabled;
    DUMA_RELEASE_SEMAPHORE(0);
    return DUMA_ACCESS_OK;
}

/* ------------------------------------------------------------------------- */
/* Test/diagnostic utility: reset accounting between independently built     */
/* scenarios.  Not part of the public header.                                */
/* ------------------------------------------------------------------------- */
void _duma_access_test_latch(void)
{
    _access_latch_disabled();
}
