/* Dev-only CAVLC round-trip diagnostic (not part of deliverable). */
#include <stdio.h>
#include <string.h>
#include "h264bsd_cavlc.h"
#include "h264bsd_stream.h"

#include "../../tests/sp_switch_cases.c"

static void run_one(const char *name, const int *lev, int n, int cls, int nc)
{
    unsigned char buf[4096];
    TW w; w.b = buf; w.cap = sizeof buf; w.bit = 0;
    cavlc_block(&w, lev, n, cls, 0);
    size_t nb = (w.bit + 7) / 8;
    static unsigned char stream[8192];
    memcpy(stream, buf, nb);
    memset(stream + nb, 0, 32);
    strmData_t s;
    memset(&s, 0, sizeof s);
    s.pStrmBuffStart = stream;
    s.pStrmCurrPos = stream;
    s.bitPosInWord = 0;
    s.strmBuffSize = (u32)nb;
    s.strmBuffReadBits = 0;
    i32 out[16];
    memset(out, 0, sizeof out);
    u32 r = h264bsdDecodeResidualBlockCavlc(&s, out, nc, (u32)n);
    u32 total = (r >> 4) & 0xFF;
    printf("[%s] ret=0x%08x total=%u writerBits=%zu decoderReadBits=%u\n",
           name, r, total, w.bit, s.strmBuffReadBits);
    printf("  in :"); for (int i = 0; i < n; i++) printf(" %d", lev[i]); printf("\n");
    printf("  out:"); for (int i = 0; i < n; i++) printf(" %d", out[i]); printf("\n");
}

int main(void)
{
    int lev0[16];
    for (int k = 0; k < 16; k++) {
        int v = ((0 * 7 + k * 13 + (k == 0 ? 3 : 0)) % 5) - 2;
        if (k >= 13) v = (k & 1) ? -1 : 1;
        lev0[k] = v;
    }
    run_one("block0 cls1 nc0", lev0, 16, 1, 0);

    int lev1[16];
    for (int k = 0; k < 16; k++) {
        int v = ((1 * 7 + k * 13 + 0) % 5) - 2;
        if (k >= 13) v = (k & 1) ? -1 : 1;
        lev1[k] = v;
    }
    run_one("block1 cls4 nc16", lev1, 16, 4, 16);

    int sparse[16] = {3,0,0,-2,0,1,0,0,0,0,0,0,0,0,-1,1};
    run_one("sparse cls1 nc0", sparse, 16, 1, 0);
    return 0;
}
