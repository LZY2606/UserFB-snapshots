#ifndef MSGPACK_TOOLS_ALLOC_METER_STATS_H
#define MSGPACK_TOOLS_ALLOC_METER_STATS_H
#include <stddef.h>
typedef struct {
    size_t live;       /* bytes currently allocated by library code */
    size_t peak;       /* high-water mark of live */
    size_t allocated;  /* total bytes ever requested */
    size_t allocs;
    size_t frees;
    size_t copied;     /* bytes moved by memcpy/memmove/realloc */
} am_stats;
void am_reset_peak(void);
void am_reset_all(void);
am_stats am_get(void);
void* am_raw_malloc(size_t n);
void  am_raw_free(void* p);
#endif
