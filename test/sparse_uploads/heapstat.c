/* Heap accounting shim for sparse_check (macOS dyld interposing).
 * Tracks live bytes handed out by malloc/calloc/realloc and their peak. */
#include <malloc/malloc.h>
#include <stdlib.h>

static size_t cur_bytes, peak_bytes;

size_t heapstat_current(void) { return cur_bytes; }
size_t heapstat_peak(void) { return peak_bytes; }
void heapstat_reset_peak(void) { peak_bytes = cur_bytes; }

static void track_alloc(void *p)
{
    if ( p ) {
        cur_bytes += malloc_size(p);
        if ( cur_bytes > peak_bytes )
            peak_bytes = cur_bytes;
    }
}
static void *hs_malloc(size_t n) { void *p = malloc(n); track_alloc(p); return p; }
static void *hs_calloc(size_t a, size_t b) { void *p = calloc(a, b); track_alloc(p); return p; }
static void *hs_realloc(void *o, size_t n)
{
    size_t old = o ? malloc_size(o) : 0;
    void *p = realloc(o, n);
    if ( p ) {
        cur_bytes -= old;
        track_alloc(p);
    } else if ( n == 0 && o ) {
        cur_bytes -= old;
    }
    return p;
}
static void hs_free(void *p) { if ( p ) cur_bytes -= malloc_size(p); free(p); }

#define INTERPOSE(r, o)                                                                  \
    __attribute__((used)) static struct { const void *a; const void *b; } ip_##o          \
        __attribute__((section("__DATA,__interpose"))) = {(const void *)&r, (const void *)&o};
INTERPOSE(hs_malloc, malloc)
INTERPOSE(hs_calloc, calloc)
INTERPOSE(hs_realloc, realloc)
INTERPOSE(hs_free, free)
