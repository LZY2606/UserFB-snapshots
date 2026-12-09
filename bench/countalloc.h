/* Counting allocator for the rax benchmarks. rax.c picks it up through
 * -DRAX_MALLOC_INCLUDE="bench/countalloc.h" (see the Makefile). */
#ifndef RAX_ALLOC_H
#define RAX_ALLOC_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t mallocs, reallocs, frees;
    uint64_t requested_bytes;  /* sum of sizes passed to malloc/realloc */
    uint64_t live_bytes, peak_bytes, phase_peak;
} countalloc_stats;

extern countalloc_stats ca_stats;
void *ca_malloc(size_t size);
void *ca_realloc(void *ptr, size_t size);
void ca_free(void *ptr);
void ca_reset_counters(void);

#define rax_malloc ca_malloc
#define rax_realloc ca_realloc
#define rax_free ca_free
#endif
