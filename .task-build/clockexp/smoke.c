#include "ltc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXS 400000
static unsigned char fwd[MAXS], rev[MAXS];
static size_t total;
static ltc_off_t fedge[8][81];
static int fsh[8];

static void build_forward(int NTAG, const int widths[80], int invert) {
    int level = invert ? 1 : 0;
    total = 0;
    for (int tag = 0; tag < NTAG; tag++) {
        unsigned char raw[10] = {0xa0,0x50,0x40,0x30,0x20,0x10,0x00,0xb0,0xfc,0xbf};
        raw[0] |= (unsigned char)tag;
        unsigned ones = 0;
        for (int bit = 0; bit < 80; bit++) ones += (raw[bit/8] >> (bit%8)) & 1;
        raw[3] |= (unsigned char)((ones & 1) << 3);
        fsh[tag] = -1;
        for (int bit = 0; bit < 80; bit++) {
            int w = widths[bit];
            int one = (raw[bit/8] >> (bit%8)) & 1;
            fedge[tag][bit] = (ltc_off_t)total;
            level = !level;
            if (bit == 0) fsh[tag] = (level ? 1 : 0);
            for (int j = 0; j < w; j++) {
                if (one && j == w/2) level = !level;
                int hi = invert ? 38 : 218, lo = invert ? 218 : 38;
                fwd[total++] = (unsigned char)(level ? hi : lo);
            }
        }
        fedge[tag][80] = (ltc_off_t)total;
    }
    level = !level;
    int hi = invert ? 38 : 218, lo = invert ? 218 : 38;
    for (int i = 0; i < 26; i++) fwd[total++] = (unsigned char)(level ? hi : lo);
}

static void feed(LTCDecoder *d, unsigned char *buf, size_t n, ltc_off_t origin, size_t chunk) {
    for (size_t at = 0; at < n; ) {
        size_t cn = chunk;
        if (cn > n - at) cn = n - at;
        ltc_decoder_write(d, buf + at, cn, origin + (ltc_off_t)at);
        at += cn;
    }
}

static int check_forward(const char *name, int invert, size_t chunk, ltc_off_t origin, const int widths[80]) {
    build_forward(6, widths, invert);
    LTCDecoder *d = ltc_decoder_create(1920, 16);
    feed(d, fwd, total, origin, chunk);
    LTCFrameExt f; LTCFrameClock c; int nf = 0, bad = 0;
    while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
        int tag = f.ltc.frame_units;
        double maxerr = 0;
        for (int b = 0; b <= 80; b++) {
            ltc_off_t exp = origin + fedge[tag][b];
            double e = (double)(c.edge[b] - exp); if (e < 0) e = -e;
            if (e > maxerr) maxerr = e;
        }
        int exp_sh = fwd[fedge[tag][0]] >= 128 ? 1 : 0;
        printf("[%s] fwd frame %d tag=%d valid=%d sh=%d exp_sh=%d maxerr=%.0f span=%lld\n",
               name, nf, tag, c.valid, c.start_high, exp_sh, maxerr,
               (long long)(c.edge[80]-c.edge[0]));
        if (!c.valid || maxerr != 0 || c.start_high != exp_sh) bad++;
        nf++;
    }
    printf("[%s] frames=%d bad=%d\n", name, nf, bad);
    ltc_decoder_free(d);
    return bad ? 1 : 0;
}

static int check_reverse(const char *name, size_t chunk, ltc_off_t origin, const int widths[80]) {
    build_forward(6, widths, 0);
    size_t N = total;
    for (size_t j = 0; j < N; j++) rev[j] = fwd[N-1-j];
    LTCDecoder *d = ltc_decoder_create(1920, 16);
    feed(d, rev, N, origin, chunk);
    LTCFrameExt f; LTCFrameClock c; int nf = 0, bad = 0;
    while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
        int tag = f.ltc.frame_units; /* normalized original tag */
        double maxerr = 0;
        /* expected R-axis grid: E_R[b] = N - fedge[tag][80-b] */
        for (int b = 0; b <= 80; b++) {
            ltc_off_t exp = origin + (ltc_off_t)(N - (size_t)fedge[tag][80-b]);
            double e = (double)(c.edge[b] - exp); if (e < 0) e = -e;
            if (e > maxerr) maxerr = e;
        }
        int exp_sh = -1;
        if (c.valid && c.edge[0] >= origin) {
            size_t e0local = (size_t)(c.edge[0] - origin);
            if (e0local < N) exp_sh = rev[e0local] >= 128 ? 1 : 0;
        }
        printf("[%s] rev frame %d tag=%d valid=%d sh=%d exp_sh=%d maxerr=%.0f e0=%lld\n",
               name, nf, tag, c.valid, c.start_high, exp_sh, maxerr,
               c.valid ? (long long)c.edge[0] : -1LL);
        fflush(stdout);
        if (!c.valid || maxerr != 0 || c.start_high != exp_sh) bad++;
        nf++;
    }
    printf("[%s] frames=%d bad=%d\n", name, nf, bad);
    ltc_decoder_free(d);
    return bad ? 1 : 0;
}

int main(void) {
    int w1[80], wvar[80];
    for (int b = 0; b < 80; b++) w1[b] = 22 + (b % 4) * 2;
    /* uneven 16..32 with adjacent diff <= 2, deterministic pseudo variation */
    int w = 20;
    for (int b = 0; b < 80; b++) {
        wvar[b] = w;
        int step = (b * 7 + 3) % 5 - 2; /* -2..2 */
        w += step;
        if (w < 16) w = 16; if (w > 32) w = 32;
    }
    const ltc_off_t origin = ((ltc_off_t)1 << 33) + 317;
    int rc = 0;
    rc |= check_forward("fwd-pat317", 0, 317, origin, w1);
    rc |= check_forward("fwd-var1", 0, 1, origin, wvar);
    rc |= check_forward("fwd-var1025inv", 1, 1025, origin, wvar);
    rc |= check_reverse("rev317", 317, origin, w1);
    rc |= check_reverse("rev-wvar-317", 317, origin, wvar);
    rc |= check_reverse("rev-w1-1", 1, origin, w1);
    rc |= check_reverse("rev-var1", 1, origin, wvar);
    printf("SMOKE_%s\n", rc ? "FAIL" : "OK");
    return rc;
}
