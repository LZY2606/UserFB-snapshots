#include <stdlib.h>
#include <string.h>
#include "countalloc.h"

/* Every block carries a 16 byte header with the requested size, so that
 * live/peak bytes reflect what rax asked for, independent of libc. */
#define CA_HDR 16

countalloc_stats ca_stats;

static void ca_account(int64_t delta) {
    ca_stats.live_bytes += delta;
    if (ca_stats.live_bytes > ca_stats.peak_bytes)
        ca_stats.peak_bytes = ca_stats.live_bytes;
    if (ca_stats.live_bytes > ca_stats.phase_peak)
        ca_stats.phase_peak = ca_stats.live_bytes;
}

void *ca_malloc(size_t size) {
    unsigned char *p = malloc(size + CA_HDR);
    if (p == NULL) return NULL;
    memcpy(p, &size, sizeof(size));
    ca_stats.mallocs++;
    ca_stats.requested_bytes += size;
    ca_account((int64_t)size);
    return p + CA_HDR;
}

void *ca_realloc(void *ptr, size_t size) {
    if (ptr == NULL) return ca_malloc(size);
    unsigned char *p = (unsigned char*)ptr - CA_HDR;
    size_t old;
    memcpy(&old, p, sizeof(old));
    p = realloc(p, size + CA_HDR);
    if (p == NULL) return NULL;
    memcpy(p, &size, sizeof(size));
    ca_stats.reallocs++;
    ca_stats.requested_bytes += size;
    ca_account((int64_t)size - (int64_t)old);
    return p + CA_HDR;
}

void ca_free(void *ptr) {
    if (ptr == NULL) return;
    unsigned char *p = (unsigned char*)ptr - CA_HDR;
    size_t old;
    memcpy(&old, p, sizeof(old));
    ca_stats.frees++;
    ca_account(-(int64_t)old);
    free(p);
}

void ca_reset_counters(void) {
    ca_stats.mallocs = ca_stats.reallocs = ca_stats.frees = 0;
    ca_stats.requested_bytes = 0;
    ca_stats.phase_peak = ca_stats.live_bytes;
}
