#include <stdlib.h>
#include <string.h>
#include <stdint.h>
size_t hq_cur, hq_peak, hq_total, hq_calls;
#define HDR 16
static void note(size_t n){ hq_cur += n; hq_total += n; hq_calls++; if (hq_cur > hq_peak) hq_peak = hq_cur; }
void *hq_malloc(size_t n){ unsigned char *p = malloc(n + HDR); if(!p) return NULL; *(size_t*)p = n; note(n); return p + HDR; }
void *hq_calloc(size_t a, size_t b){ if (b && a > SIZE_MAX / b) return NULL; size_t n = a*b; void *p = hq_malloc(n); if(p) memset(p,0,n); return p; }
void hq_free(void *q){ if(!q) return; unsigned char *p = (unsigned char*)q - HDR; hq_cur -= *(size_t*)p; free(p); }
void *hq_realloc(void *q, size_t n){ if(!q) return hq_malloc(n); unsigned char *p = (unsigned char*)q - HDR; size_t o = *(size_t*)p;
  unsigned char *r = realloc(p, n + HDR); if(!r) return NULL; *(size_t*)r = n; hq_cur -= o; note(n); return r + HDR; }
char *hq_strdup(const char *s){ size_t n = strlen(s)+1; char *p = hq_malloc(n); if(p) memcpy(p,s,n); return p; }
