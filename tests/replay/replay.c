/*
 * Replay / benchmark driver for the rANS-Nx16 codec.
 *
 *   replay decode FILE...   decode each rANS-Nx16 stream and report the result
 *   replay bench [SECS]     encode synthetic quality/flag/base tracks with the
 *                           CRAM-style transform combinations, then time decoding
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/time.h>
#include <sys/resource.h>

#include "htscodecs/rANS_static4x16.h"

static unsigned char *slurp(const char *fn, unsigned int *len) {
    FILE *fp = fopen(fn, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    unsigned char *buf = malloc(n ? n : 1);
    if (buf && fread(buf, 1, n, fp) != (size_t)n) { free(buf); buf = NULL; }
    fclose(fp);
    *len = (unsigned int)n;
    return buf;
}

/* Size recorded in the stream header (STRIPE or plain), or -1 if absent. */
static long declared_size(const unsigned char *in, unsigned int len) {
    unsigned int i = 1, shift = 0;
    uint32_t v = 0;
    if (len < 2 || (!(in[0] & RANS_ORDER_STRIPE) && (in[0] & RANS_ORDER_NOSZ)))
        return -1;
    for (; i < len && i < 6; i++) {
        v = (v << 7) | (in[i] & 0x7f);
        if (!(in[i] & 0x80)) return v;
        shift += 7;
    }
    return -1;
}

static int do_decode(int argc, char **argv) {
    int i, bad = 0;
    for (i = 0; i < argc; i++) {
        unsigned int len, olen = 0;
        unsigned char *in = slurp(argv[i], &len);
        if (!in) { printf("%s: cannot read\n", argv[i]); bad++; continue; }
        long decl = declared_size(in, len);
        unsigned char *out = rans_uncompress_4x16(in, len, &olen);
        if (!out)
            printf("%s: %u bytes in, rejected\n", argv[i], len);
        else if (decl >= 0 && (long)olen != decl) {
            printf("%s: %u bytes in, decoded %u bytes but header says %ld\n",
                   argv[i], len, olen, decl);
            bad++;
        } else
            printf("%s: %u bytes in, decoded %u bytes\n", argv[i], len, olen);
        free(out);
        free(in);
    }
    return bad ? 1 : 0;
}

/* ---- synthetic CRAM-like tracks ---- */
static uint64_t rng = 88172645463325252ULL;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }

/* Illumina-style binned qualities: 8 symbols, runs of the top bin. */
static void gen_qual(unsigned char *b, unsigned int n) {
    static const char bins[8] = {'#', '(', '-', '7', '<', 'A', 'F', 'J'};
    unsigned int i = 0;
    while (i < n) {
        unsigned int r = rnd() % 100;
        unsigned char q = r < 55 ? 'J' : bins[rnd() % 8];
        unsigned int run = q == 'J' ? 1 + rnd() % 12 : 1;
        while (run-- && i < n) b[i++] = q;
    }
}
/* Two-valued strand / flag track. */
static void gen_flags(unsigned char *b, unsigned int n) {
    unsigned int i;
    for (i = 0; i < n; i++) b[i] = (rnd() % 100) < 70 ? 0x63 : 0x93;
}
/* Bases. */
static void gen_bases(unsigned char *b, unsigned int n) {
    static const char acgt[4] = {'A', 'C', 'G', 'T'};
    unsigned int i;
    for (i = 0; i < n; i++) b[i] = acgt[rnd() & 3];
}

struct track { const char *name; void (*gen)(unsigned char *, unsigned int); int order; };

static double cpu_now(void) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6
         + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

static int do_bench(int argc, char **argv) {
    double secs = argc > 0 ? atof(argv[0]) : 2.0;
    const unsigned int n = 4 << 20;
    struct track tr[] = {
        {"qual  pack       ", gen_qual,  RANS_ORDER_PACK},
        {"qual  pack+rle   ", gen_qual,  RANS_ORDER_PACK | RANS_ORDER_RLE},
        {"qual  stripe+pack", gen_qual,  RANS_ORDER_STRIPE | RANS_ORDER_PACK | 1},
        {"flags pack       ", gen_flags, RANS_ORDER_PACK},
        {"bases stripe+pack", gen_bases, RANS_ORDER_STRIPE | RANS_ORDER_PACK},
    };
    int t, nt = sizeof(tr) / sizeof(*tr), wrong = 0;
    unsigned char *raw = malloc(n);
    double tot_bytes = 0, tot_cpu = 0;

    for (t = 0; t < nt; t++) {
        unsigned int clen = 0, olen = 0;
        tr[t].gen(raw, n);
        unsigned char *comp = rans_compress_4x16(raw, n, &clen, tr[t].order);
        if (!comp) { printf("%s: compress failed\n", tr[t].name); wrong++; continue; }
        unsigned char *out = rans_uncompress_4x16(comp, clen, &olen);
        if (!out || olen != n || memcmp(out, raw, n) != 0) {
            printf("%s: round trip FAILED\n", tr[t].name);
            wrong++;
            free(out); free(comp);
            continue;
        }
        free(out);
        int iters = 0;
        double t0 = cpu_now(), t1;
        do {
            out = rans_uncompress_4x16(comp, clen, &olen);
            free(out);
            iters++;
            t1 = cpu_now();
        } while (t1 - t0 < secs / nt);
        printf("%s: %8u -> %7u bytes, decode %7.1f MB/s\n", tr[t].name, n, clen,
               (double)n * iters / (t1 - t0) / 1e6);
        tot_bytes += (double)n * iters;
        tot_cpu += t1 - t0;
        free(comp);
    }
    printf("overall decode %.1f MB/s (cpu time), %d tracks wrong\n",
           tot_bytes / tot_cpu / 1e6, wrong);
    free(raw);
    return wrong ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "decode") == 0)
        return do_decode(argc - 2, argv + 2);
    if (argc >= 2 && strcmp(argv[1], "bench") == 0)
        return do_bench(argc - 2, argv + 2);
    fprintf(stderr, "usage: replay decode FILE... | replay bench [SECS]\n");
    return 2;
}
