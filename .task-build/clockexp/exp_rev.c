#include "ltc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXS 400000
static unsigned char fwd[MAXS], rev[MAXS];
static size_t total;
static ltc_off_t fedge[8][81];
static int fstart[8];

int main(void) {
    const ltc_off_t origin = ((ltc_off_t)1 << 33) + 317;
    const int widths[4] = {22,24,26,24};
    int level = 0;
    int NTAG = 6;

    for (int tag = 0; tag < NTAG; tag++) {
        unsigned char raw[10] = {0xa0,0x50,0x40,0x30,0x20,0x10,0x00,0xb0,0xfc,0xbf};
        raw[0] |= (unsigned char)tag;
        unsigned ones = 0;
        for (int bit = 0; bit < 80; bit++) ones += (raw[bit/8] >> (bit%8)) & 1;
        raw[3] |= (unsigned char)((ones & 1) << 3);
        fstart[tag] = -1;
        for (int bit = 0; bit < 80; bit++) {
            int w = widths[bit%4];
            int one = (raw[bit/8] >> (bit%8)) & 1;
            fedge[tag][bit] = (ltc_off_t)total;
            level = !level;
            if (bit == 0) fstart[tag] = level;
            for (int j = 0; j < w; j++) {
                if (one && j == w/2) level = !level;
                fwd[total++] = (unsigned char)(level ? 218 : 38);
            }
        }
        fedge[tag][80] = (ltc_off_t)total;
    }
    level = !level;
    for (int i = 0; i < 26; i++) fwd[total++] = (unsigned char)(level ? 218 : 38);

    for (size_t j = 0; j < total; j++) rev[j] = fwd[total - 1 - j];

    LTCDecoder *d = ltc_decoder_create(1920, 16);
    for (size_t at = 0; at < total; ) {
        size_t n = 317;
        if (n > total - at) n = total - at;
        ltc_decoder_write(d, rev + at, n, origin + (ltc_off_t)at);
        at += n;
    }
    LTCFrameExt f;
    int nf = 0;
    while (ltc_decoder_read(d, &f)) {
        printf("FRAME %d tag=%u u1=%u u8=%u off_start=%lld off_end=%lld reverse=%d\n", nf,
               f.ltc.frame_units, f.ltc.user1, f.ltc.user8,
               (long long)f.off_start, (long long)f.off_end, f.reverse);
        nf++;
    }
    printf("total=%zu frames=%d\n", total, nf);
    /* mapped reverse-axis grids: R index of fwd edge sample x -> total-1-x (sample);
       cell-boundary convention mapping printed for inspection */
    for (int t = 0; t < NTAG; t++) {
        printf("FWD tag %d E0=%lld E80=%lld sh=%d\n", t,
               (long long)fedge[t][0], (long long)fedge[t][80], fstart[t]);
    }
    ltc_decoder_free(d);
    return 0;
}
