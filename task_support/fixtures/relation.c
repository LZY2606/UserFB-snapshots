#include <stdlib.h>
#include <stdint.h>
#include <string.h>
void missing(uint32_t n, const void *src) {
    if (n < 65537u || n > 65539u) return;
    unsigned short cap = n;
    unsigned char *p = malloc(cap);
    if (!p) return;
    memcpy(p, src, (size_t)n);
    free(p);
}
