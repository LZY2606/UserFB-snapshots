#include "ltc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Hand-built BMC source with recorded exact boundaries, continuous tags. */
static unsigned char audio[400000];
static size_t total;
static ltc_off_t edges[8][81]; /* per constructed tag, local axis */
static int start_high[8];

int main(void) {
    const ltc_off_t origin = ((ltc_off_t)1 << 33) + 317;
    const int widths[4] = {22,24,26,24};
    int level = 0;

    for (int tag = 0; tag < 6; tag++) {
        unsigned char raw[10] = {0xa0,0x50,0x40,0x30,0x20,0x10,0x00,0xb0,0xfc,0xbf};
        raw[0] |= (unsigned char)tag;
        unsigned ones = 0;
        for (int bit = 0; bit < 80; bit++) ones += (raw[bit/8] >> (bit%8)) & 1;
        raw[3] |= (unsigned char)((ones & 1) << 3);

        start_high[tag] = -1;
        for (int bit = 0; bit < 80; bit++) {
            int w = widths[bit%4];
            int one = (raw[bit/8] >> (bit%8)) & 1;
            edges[tag][bit] = (ltc_off_t)total;
            level = !level; /* boundary transition; first sample of bit is new level */
            if (bit == 0) start_high[tag] = level;
            for (int j = 0; j < w; j++) {
                if (one && j == w/2) level = !level;
                audio[total++] = (unsigned char)(level ? 218 : 38);
            }
        }
        edges[tag][80] = (ltc_off_t)total;
    }
    /* extra boundary after last tag */
    level = !level;
    for (int i = 0; i < 26; i++) audio[total++] = (unsigned char)(level ? 218 : 38);

    LTCDecoder *d = ltc_decoder_create(1920, 16);
    for (size_t at = 0; at < total; ) {
        size_t n = 317;
        if (n > total - at) n = total - at;
        ltc_decoder_write(d, audio + at, n, origin + (ltc_off_t)at);
        at += n;
    }
    LTCFrameExt f;
    int nf = 0;
    while (ltc_decoder_read(d, &f)) {
        printf("FRAME %d tag=%u off_start=%lld off_end=%lld reverse=%d\n", nf,
               f.ltc.frame_units, (long long)f.off_start, (long long)f.off_end, f.reverse);
        nf++;
    }
    printf("total samples=%zu frames=%d\n", total, nf);
    for (int t = 0; t < 2; t++) {
        printf("EXACT tag %d edge0_abs=%lld edge80_abs=%lld start_high=%d span=%lld\n", t,
               (long long)(origin + edges[t][0]), (long long)(origin + edges[t][80]),
               start_high[t], (long long)(edges[t][80] - edges[t][0]));
    }
    ltc_decoder_free(d);
    return 0;
}
