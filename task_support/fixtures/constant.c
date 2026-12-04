#include <stdlib.h>
#include <string.h>
void constant(const void *src) {
    unsigned char *p = malloc(4);
    if (!p) return;
    memcpy(p, src, 8);
    free(p);
}
