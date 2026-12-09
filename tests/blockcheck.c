/*
    blockcheck - decode raw Lizard block-API streams (Lizard_compress output)
    and report what Lizard_decompress_safe() does with them.
    Each file is decoded twice, into a zero-filled and a 0xA5-filled buffer,
    so that results depending on stale buffer contents become visible.
    GPL v2 License (same as the other programs in tests/)
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lizard_compress.h"
#include "lizard_decompress.h"

static unsigned long long fnv1a(const unsigned char* p, long n)
{
    unsigned long long h = 1469598103934665603ULL;
    long i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

int main(int argc, char** argv)
{
    long cap = 1 << 20;
    int i, first = 1, unstable = 0;
    if (argc > 2 && !strcmp(argv[1], "-c")) { cap = atol(argv[2]); first = 3; }
    if (first >= argc) { fprintf(stderr, "usage: %s [-c capacity] file.liz...\n", argv[0]); return 1; }
    for (i = first; i < argc; i++) {
        FILE* f = fopen(argv[i], "rb");
        long n;
        unsigned char* in;
        char *o1, *o2;
        int r1, r2, same;
        if (!f) { perror(argv[i]); return 1; }
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        in = (unsigned char*)malloc(n ? n : 1);
        if (fread(in, 1, n, f) != (size_t)n) { fclose(f); return 1; }
        fclose(f);
        o1 = (char*)malloc(cap); o2 = (char*)malloc(cap);
        memset(o1, 0, cap); memset(o2, 0xA5, cap);
        printf("%s: ", argv[i]); fflush(stdout);
        r1 = Lizard_decompress_safe((const char*)in, o1, (int)n, (int)cap);
        r2 = Lizard_decompress_safe((const char*)in, o2, (int)n, (int)cap);
        same = (r1 == r2) && (r1 <= 0 || fnv1a((unsigned char*)o1, r1) == fnv1a((unsigned char*)o2, r1));
        if (!same) unstable++;
        printf("ret=%d/%d %s\n", r1, r2, same ? "stable" : "DEPENDS-ON-BUFFER");
        free(in); free(o1); free(o2);
    }
    return unstable ? 2 : 0;
}
