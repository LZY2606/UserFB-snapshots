#ifndef HEAP_COUNT_H
#define HEAP_COUNT_H
#include <stdlib.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
void *hq_malloc(size_t n);
void *hq_calloc(size_t a, size_t b);
void *hq_realloc(void *p, size_t n);
void hq_free(void *p);
char *hq_strdup(const char *s);
#ifdef __cplusplus
}
#endif
#define malloc(n) hq_malloc(n)
#define calloc(a, b) hq_calloc(a, b)
#define realloc(p, n) hq_realloc(p, n)
#define free(p) hq_free(p)
#define strdup(s) hq_strdup(s)
#endif
