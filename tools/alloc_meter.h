/*
 * Heap accounting used by the replay tool.  Force-included (-include) into
 * every translation unit that is linked as "library code", so that each
 * malloc/calloc/realloc/free and each memcpy/memmove issued by the library is
 * counted.  realloc is modelled as allocate-new + copy + free-old so the
 * figures do not depend on whether the system allocator happens to grow a
 * block in place.
 */
#ifndef MSGPACK_TOOLS_ALLOC_METER_H
#define MSGPACK_TOOLS_ALLOC_METER_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

void* am_malloc(size_t n);
void* am_calloc(size_t c, size_t n);
void* am_realloc(void* p, size_t n);
void  am_free(void* p);
void* am_memcpy(void* d, const void* s, size_t n);
void* am_memmove(void* d, const void* s, size_t n);

#ifdef __cplusplus
}
#endif

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef memcpy
#undef memmove
#define malloc(n)        am_malloc(n)
#define calloc(c, n)     am_calloc((c), (n))
#define realloc(p, n)    am_realloc((p), (n))
#define free(p)          am_free(p)
#define memcpy(d, s, n)  am_memcpy((d), (s), (n))
#define memmove(d, s, n) am_memmove((d), (s), (n))

#endif
