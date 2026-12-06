/* Offline mono encoder for standard Nintendo DSP ADPCM (".dsp") files.
 *
 * Every 14 samples become one 8-byte frame: a header byte (predictor number
 * in the high nibble, scale exponent 0..15 in the low nibble) followed by 7
 * bytes of signed 4-bit codes, high nibble first. For each frame all 8
 * predictors and all 16 scales are tried from the same committed entry
 * history; each sample enumerates all 16 codes and keeps the one with the
 * smallest saturated reconstruction error (ties: smaller unsigned nibble).
 * The candidate with the smallest frame SSE wins (ties: smaller predictor,
 * then smaller scale) and only the winner advances the history.
 */
#include "dsp_encoder.h"

#include <stdlib.h>
#include <string.h>

#define DSP_HEADER_SIZE 0x60
#define DSP_FRAME_SAMPLES 14
#define DSP_FRAME_BYTES 8
#define DSP_MAX_SAMPLES 65536
#define DSP_MIN_RATE 5000
#define DSP_MAX_RATE 48000

typedef struct {
    uint64_t sse;
    int h1, h2;
    uint8_t nibbles[DSP_FRAME_SAMPLES];
    int16_t recon[DSP_FRAME_SAMPLES];
} frame_candidate_t;

static int16_t clamp16(int64_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* division by 2048 rounded toward negative infinity, without signed shifts */
static int64_t floor_div_2048(int64_t v) {
    if (v >= 0) return v / 2048;
    return -((-v + 2047) / 2048);
}

/* clamp16(floor((q*2^scale*2048 + a1*h1 + a2*h2 + 1024) / 2048)) */
static int16_t dsp_reconstruct(int q, int scale, int a1, int a2, int h1, int h2) {
    int64_t t = (int64_t)q * ((int64_t)1 << scale) * 2048;
    t += (int64_t)a1 * h1 + (int64_t)a2 * h2 + 1024;
    return clamp16(floor_div_2048(t));
}

static void evaluate_frame(const int16_t *x, int n, int a1, int a2, int scale,
                           int h1, int h2, frame_candidate_t *cand) {
    int i, u;
    memset(cand->nibbles, 0, sizeof(cand->nibbles));
    cand->sse = 0;
    for (i = 0; i < n; i++) {
        uint64_t best_err = UINT64_MAX;
        int best_u = 0, best_y = 0;
        for (u = 0; u < 16; u++) {
            int q = u >= 8 ? u - 16 : u;
            int y = dsp_reconstruct(q, scale, a1, a2, h1, h2);
            int64_t d = (int64_t)y - x[i];
            uint64_t err = (uint64_t)(d * d);
            if (err < best_err) { /* ties keep the smaller unsigned nibble */
                best_err = err;
                best_u = u;
                best_y = y;
            }
        }
        cand->nibbles[i] = (uint8_t)best_u;
        cand->recon[i] = (int16_t)best_y;
        cand->sse += best_err;
        h2 = h1;
        h1 = best_y;
    }
    cand->h1 = h1;
    cand->h2 = h2;
}

static void put_u16be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_u32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* nibble address of sample i inside the ADPCM body */
static uint32_t nibble_addr(uint32_t i) {
    return 16u * (i / DSP_FRAME_SAMPLES) + 2u + i % DSP_FRAME_SAMPLES;
}

static int coef_pair_valid(int a1, int a2) {
    return a2 > -2048 && a2 < 2048 && a1 + a2 < 2048 && a2 - a1 < 2048;
}

int dsp_encode_mono(const int16_t *pcm, uint32_t count, uint32_t sample_rate,
                    const int16_t *coefs, int64_t loop_start, int64_t loop_end,
                    uint8_t *dst, size_t capacity, size_t *written) {
    int16_t trained[16];
    const int16_t *table = coefs;
    int16_t *recon;
    uint32_t frames, f, i;
    size_t need;
    int h1 = 0, h2 = 0;
    int looping;

    if (!pcm || !dst || !written)
        return 0;
    if (count < 1 || count > DSP_MAX_SAMPLES)
        return 0;
    if (sample_rate < DSP_MIN_RATE || sample_rate > DSP_MAX_RATE)
        return 0;
    if (loop_start == -1 && loop_end == -1)
        looping = 0;
    else if (loop_start >= 0 && loop_end >= 0 && loop_start < loop_end &&
             (uint64_t)loop_end <= count)
        looping = 1;
    else
        return 0;

    if (table) {
        for (i = 0; i < 8; i++) {
            if (!coef_pair_valid(table[2 * i], table[2 * i + 1]))
                return 0;
        }
    } else {
        if (!dsp_train_predictors(pcm, count, trained))
            return 0;
        table = trained;
    }

    frames = (count + DSP_FRAME_SAMPLES - 1) / DSP_FRAME_SAMPLES;
    need = DSP_HEADER_SIZE + (size_t)frames * DSP_FRAME_BYTES;
    if (capacity < need)
        return 0;

    recon = (int16_t *)malloc(count * sizeof(int16_t));
    if (!recon)
        return 0;

    memset(dst, 0, need);

    for (f = 0; f < frames; f++) {
        uint32_t base = f * DSP_FRAME_SAMPLES;
        uint32_t left = count - base;
        int n = left > DSP_FRAME_SAMPLES ? DSP_FRAME_SAMPLES : (int)left;
        frame_candidate_t best, cand;
        uint64_t best_sse = UINT64_MAX;
        int bp = 0, bs = 0, p, s, j;
        uint8_t *out = dst + DSP_HEADER_SIZE + f * DSP_FRAME_BYTES;

        for (p = 0; p < 8; p++) {
            int a1 = table[2 * p];
            int a2 = table[2 * p + 1];
            for (s = 0; s < 16; s++) {
                evaluate_frame(pcm + base, n, a1, a2, s, h1, h2, &cand);
                if (cand.sse < best_sse) { /* ties keep smaller p, then s */
                    best = cand;
                    best_sse = cand.sse;
                    bp = p;
                    bs = s;
                }
            }
        }

        out[0] = (uint8_t)((bp << 4) | bs);
        for (j = 0; j < 7; j++) {
            uint8_t hi = 2 * j < n ? best.nibbles[2 * j] : 0;
            uint8_t lo = 2 * j + 1 < n ? best.nibbles[2 * j + 1] : 0;
            out[1 + j] = (uint8_t)((hi << 4) | lo);
        }
        for (j = 0; j < n; j++)
            recon[base + j] = best.recon[j];
        h1 = best.h1;
        h2 = best.h2;
    }

    /* standard 0x60-byte big-endian DSP header (see src/meta/ngc_dsp_std.c) */
    put_u32be(dst + 0x00, count);
    put_u32be(dst + 0x04, nibble_addr(count - 1) + 1); /* up to last real sample */
    put_u32be(dst + 0x08, sample_rate);
    put_u16be(dst + 0x0c, (uint16_t)(looping ? 1 : 0));
    /* 0x0e format = 0 */
    put_u32be(dst + 0x10, looping ? nibble_addr((uint32_t)loop_start) : 2);
    put_u32be(dst + 0x14, looping ? nibble_addr((uint32_t)loop_end - 1)
                                  : nibble_addr(count - 1));
    put_u32be(dst + 0x18, 2);
    for (i = 0; i < 16; i++)
        put_u16be(dst + 0x1c + 2 * i, (uint16_t)table[i]);
    /* 0x3c gain = 0 */
    put_u16be(dst + 0x3e, dst[DSP_HEADER_SIZE]); /* first frame predictor/scale */
    /* 0x40/0x42 initial history = 0,0 */
    if (looping) {
        uint32_t ls = (uint32_t)loop_start;
        put_u16be(dst + 0x44, dst[DSP_HEADER_SIZE + (ls / DSP_FRAME_SAMPLES) * DSP_FRAME_BYTES]);
        put_u16be(dst + 0x46, (uint16_t)(ls >= 1 ? recon[ls - 1] : 0));
        put_u16be(dst + 0x48, (uint16_t)(ls >= 2 ? recon[ls - 2] : 0));
    }
    /* 0x4a..0x5f reserved = 0 */

    free(recon);
    *written = need;
    return 1;
}
