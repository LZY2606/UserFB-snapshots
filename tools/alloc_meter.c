/* Counting allocator behind alloc_meter.h.  Not force-included itself. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "alloc_meter_stats.h"

#define AM_HDR 16

static am_stats g_st;

void am_reset_peak(void) { g_st.peak = g_st.live; }
void am_reset_all(void) { memset(&g_st, 0, sizeof(g_st)); }
am_stats am_get(void) { return g_st; }

static void account_alloc(size_t n)
{
    g_st.live += n;
    g_st.allocated += n;
    g_st.allocs += 1;
    if (g_st.live > g_st.peak) g_st.peak = g_st.live;
}

void* am_malloc(size_t n)
{
    unsigned char* p;
    if (n > SIZE_MAX - AM_HDR) return NULL;
    p = (unsigned char*)malloc(n + AM_HDR);
    if (p == NULL) return NULL;
    *(size_t*)p = n;
    account_alloc(n);
    return p + AM_HDR;
}

void* am_calloc(size_t c, size_t n)
{
    void* p;
    if (n != 0 && c > SIZE_MAX / n) return NULL;
    p = am_malloc(c * n);
    if (p) memset(p, 0, c * n);
    return p;
}

void am_free(void* q)
{
    unsigned char* p;
    if (q == NULL) return;
    p = (unsigned char*)q - AM_HDR;
    g_st.live -= *(size_t*)p;
    g_st.frees += 1;
    free(p);
}

void* am_realloc(void* q, size_t n)
{
    size_t old;
    void* r;
    if (q == NULL) return am_malloc(n);
    old = *(size_t*)((unsigned char*)q - AM_HDR);
    r = am_malloc(n);
    if (r == NULL) return NULL;
    memcpy(r, q, old < n ? old : n);
    g_st.copied += old < n ? old : n;
    am_free(q);
    return r;
}

void* am_memcpy(void* d, const void* s, size_t n)
{
    g_st.copied += n;
    return memcpy(d, s, n);
}

void* am_memmove(void* d, const void* s, size_t n)
{
    g_st.copied += n;
    return memmove(d, s, n);
}

void* am_raw_malloc(size_t n) { return malloc(n); }
void  am_raw_free(void* p) { free(p); }
