/* scratch extraction of a single VOP payload (test-aid only, not the answer) */
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/decoder.h"
#include <stdio.h>
#include <stdlib.h>

int xvid_global(void *, int, void *, void *);

int main(void)
{
    FILE *f = fopen(".task-build/baseline.m4v", "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc(n);
    fread(buf, 1, n, f); fclose(f);

    xvid_gbl_init_t g = {0}; g.version = XVID_VERSION; g.cpu_flags = XVID_CPU_FORCE;
    if (xvid_global(NULL, XVID_GBL_INIT, &g, NULL) != 0) return 2;

    DECODER *dec = calloc(1, sizeof(*dec));
    dec->mpeg_quant_matrices = calloc(8 * 64, sizeof(uint16_t));
    dec->width = 0; dec->height = 0;

    /* find first S frame offset */
    static const unsigned char sac[3] = {0, 0, 1};
    long offs[64]; int nv = 0;
    for (long i = 0; i + 4 <= n; i++)
        if (buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1 && buf[i+3] == 0xb6 && nv < 64)
            offs[nv++] = i;
    (void)sac;
    if (!nv) return 3;
    long off = offs[2]; /* third VOP = first S */
    fprintf(stderr, "vop count=%d off=%ld\n", nv, off);

    Bitstream bs;
    BitstreamInit(&bs, buf + off, (int)(n - off));
    /* skip start code and coding_type (P/S) */
    BitstreamSkip(&bs, 32);
    int ct = BitstreamGetBits(&bs, 2);
    fprintf(stderr, "coding_type=%d\n", ct);
    return 0;
}
