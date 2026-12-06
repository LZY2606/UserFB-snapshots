#include <stdlib.h>
#include <stdint.h>
#include <string.h>
void safe(uint32_t n, const void *src) {
    if (n < 65537u || n > 65539u) return;
    size_t cap = (size_t)(unsigned short)n + 65536u;
    unsigned char *p = malloc(cap);
    if (!p) return;
    memcpy(p, src, (size_t)n);
    free(p);
}
