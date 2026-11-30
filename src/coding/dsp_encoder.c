/*
 * dsp_encoder.c - offline mono Nintendo DSP ADPCM encoder.
 *
 * Every 14 samples become one 8-byte frame: a header byte holding the
 * predictor number (high nibble) and scale exponent (low nibble), followed by
 * seven bytes of signed 4-bit codes, high nibble first. For every frame each
 * predictor/scale pair is tried from the same frame-entry history; the 16
 * codes of every sample are enumerated against the clamped reconstruction and
 * the frame with the smallest real-sample SSE is the only one committed, so
 * candidates never borrow each other's state and PCM never feeds the decoder
 * history.
 */
#include "dsp_encoder.h"

#include <string.h>

#define DSP_HEADER_SIZE     0x60
#define DSP_FRAME_SIZE      0x08
#define DSP_SAMPLES_FRAME   14
#define DSP_PAIRS           8
#define DSP_NIBBLES         16

static void put_be16(uint8_t *p, int v) {
    p[0] = (uint8_t)((uint16_t)v >> 8);
    p[1] = (uint8_t)((uint16_t)v & 0xff);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xff);
}

static int clamp16_local(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return v;
}

/* floor division by 2048, rounded toward negative infinity without relying on
 * signed shifts or overflow */
static int floor_div2048(int64_t x) {
    if (x >= 0)
        return (int)(x / 2048);
    return -(int)((-x + 2047) / 2048);
}

/* nibble address of sample i, frame headers counted as two nibbles each */
static uint32_t dsp_nibble_address(uint32_t i) {
    return (i / DSP_SAMPLES_FRAME) * 16u + 2u + (i % DSP_SAMPLES_FRAME);
}

static int dsp_coefs_valid(const int16_t *coefs) {
    int p;
    for (p = 0; p < DSP_PAIRS; p++) {
        int a1 = coefs[p * 2 + 0];
        int a2 = coefs[p * 2 + 1];
        if (!(a2 > -2048 && a2 < 2048 &&
              (a1 + a2) < 2048 && (a2 - a1) < 2048))
            return 0;
    }
    return 1;
}

/* exact hardware reconstruction: clamp16(floor((q*2^s*2048 + a1*h1 +
 * a2*h2 + 1024) / 2048)) */
static int dsp_reconstruct(int q, int scale, int a1, int a2, int h1, int h2) {
    int64_t num = (int64_t)q * (int64_t)scale * 2048
                + (int64_t)a1 * (int64_t)h1
                + (int64_t)a2 * (int64_t)h2
                + 1024;
    return clamp16_local(floor_div2048(num));
}

int dsp_encode_mono(const int16_t *pcm, uint32_t count, uint32_t sample_rate,
                    const int16_t *coefs, int64_t loop_start, int64_t loop_end,
                    uint8_t *dst, size_t capacity, size_t *written) {
    int16_t trained[16];
    const int16_t *table;
    uint32_t frames, nf, i;
    size_t total;
    int looping;
    uint32_t loop_frame = 0;
    int loop_hist1 = 0, loop_hist2 = 0;
    uint8_t loop_ps = 0;
    int have_loop_hist = 0;
    int32_t hist1 = 0, hist2 = 0;

    if (!pcm || !dst || !written)
        return 0;
    if (count == 0 || count > 65536)
        return 0;
    if (sample_rate < 5000 || sample_rate > 48000)
        return 0;

    if (loop_start == -1 && loop_end == -1) {
        looping = 0;
    } else if (loop_start >= 0 && loop_end > loop_start &&
               (uint64_t)loop_end <= (uint64_t)count) {
        looping = 1;
    } else {
        return 0;
    }

    if (coefs) {
        if (!dsp_coefs_valid(coefs))
            return 0;
        table = coefs;
    } else {
        if (!dsp_train_predictors(pcm, count, trained))
            return 0;
        table = trained;
    }

    frames = (count + DSP_SAMPLES_FRAME - 1) / DSP_SAMPLES_FRAME;
    total = DSP_HEADER_SIZE + (size_t)frames * DSP_FRAME_SIZE;
    if (capacity < total)
        return 0;

    if (looping)
        loop_frame = (uint32_t)(loop_start / DSP_SAMPLES_FRAME);

    /* all validation passed; only now touch the caller's destination */
    memset(dst, 0, total);

    for (nf = 0; nf < frames; nf++) {
        uint32_t base = nf * DSP_SAMPLES_FRAME;
        uint32_t real = count - base;
        uint8_t *frame = dst + DSP_HEADER_SIZE + nf * DSP_FRAME_SIZE;
        const int32_t entry_h1 = hist1;
        const int32_t entry_h2 = hist2;
        int best_pred = 0, best_scale_exp = 0;
        int best_codes[DSP_SAMPLES_FRAME];
        uint64_t best_sse = 0;
        int have_best = 0;
        int pred, exp;

        if (real > DSP_SAMPLES_FRAME) real = DSP_SAMPLES_FRAME;

        for (pred = 0; pred < DSP_PAIRS; pred++) {
            int a1 = table[pred * 2 + 0];
            int a2 = table[pred * 2 + 1];
            for (exp = 0; exp < DSP_NIBBLES; exp++) {
                int scale = 1 << exp;
                int32_t ch1 = entry_h1, ch2 = entry_h2;
                uint64_t sse = 0;
                int codes[DSP_SAMPLES_FRAME];
                uint32_t s;

                for (s = 0; s < real; s++) {
                    int target = pcm[base + s];
                    int best_nib = 0, best_rec = 0;
                    uint64_t best_err = 0;
                    int n;

                    /* enumerate unsigned nibbles 0..15; strict improvement
                     * keeps the smallest nibble on equal error */
                    for (n = 0; n < DSP_NIBBLES; n++) {
                        int q = n < 8 ? n : n - 16;
                        int rec = dsp_reconstruct(q, scale, a1, a2, ch1, ch2);
                        int64_t d = (int64_t)rec - (int64_t)target;
                        uint64_t err = (uint64_t)(d * d);
                        if (n == 0 || err < best_err) {
                            best_err = err;
                            best_nib = n;
                            best_rec = rec;
                        }
                    }

                    codes[s] = best_nib;
                    sse += best_err;
                    /* only this candidate's own reconstruction advances it */
                    ch2 = ch1;
                    ch1 = best_rec;
                }

                /* strict improvement: predictor then scale order breaks ties */
                if (!have_best || sse < best_sse) {
                    have_best = 1;
                    best_sse = sse;
                    best_pred = pred;
                    best_scale_exp = exp;
                    for (s = 0; s < real; s++)
                        best_codes[s] = codes[s];
                }
            }
        }

        /* commit the winning candidate only */
        frame[0] = (uint8_t)((best_pred << 4) | (best_scale_exp & 0x0f));
        {
            int scale = 1 << best_scale_exp;
            int a1 = table[best_pred * 2 + 0];
            int a2 = table[best_pred * 2 + 1];
            uint32_t s;
            for (s = 0; s < real; s++) {
                int n = best_codes[s];
                int q = n < 8 ? n : n - 16;
                int rec;
                if ((s & 1) == 0)
                    frame[1 + s / 2] = (uint8_t)(n << 4);
                else
                    frame[1 + s / 2] |= (uint8_t)(n & 0x0f);
                rec = dsp_reconstruct(q, scale, a1, a2, hist1, hist2);
                hist2 = hist1;
                hist1 = rec;

                /* loop context: histories immediately before loop_start */
                if (looping && base + s == (uint32_t)loop_start - 1) {
                    loop_hist1 = hist1;
                    loop_hist2 = hist2;
                    have_loop_hist = 1;
                }
            }
        }
        /* unused tail nibbles stay zero and never enter any state */

        if (looping && nf == loop_frame)
            loop_ps = frame[0];
    }

    if (looping && loop_start == 0) {
        loop_hist1 = 0;
        loop_hist2 = 0;
        have_loop_hist = 1;
    }
    if (looping && !have_loop_hist)
        return 0; /* cannot happen given the validated range */

    /* standard big-endian DSP header */
    put_be32(dst + 0x00, count);
    put_be32(dst + 0x04, dsp_nibble_address(count - 1) + 1);
    put_be32(dst + 0x08, sample_rate);
    put_be16(dst + 0x0c, looping ? 1 : 0);
    put_be16(dst + 0x0e, 0);
    if (looping) {
        put_be32(dst + 0x10, dsp_nibble_address((uint32_t)loop_start));
        put_be32(dst + 0x14, dsp_nibble_address((uint32_t)(loop_end - 1)));
    } else {
        put_be32(dst + 0x10, 2);
        put_be32(dst + 0x14, dsp_nibble_address(count - 1));
    }
    put_be32(dst + 0x18, 2);
    for (i = 0; i < 16; i++)
        put_be16(dst + 0x1c + i * 2, table[i]);
    put_be16(dst + 0x3c, 0);                 /* gain */
    put_be16(dst + 0x3e, dst[DSP_HEADER_SIZE]); /* initial predictor/scale */
    put_be16(dst + 0x40, 0);                 /* initial histories */
    put_be16(dst + 0x42, 0);
    if (looping) {
        put_be16(dst + 0x44, loop_ps);
        put_be16(dst + 0x46, (uint16_t)loop_hist1);
        put_be16(dst + 0x48, (uint16_t)loop_hist2);
    }
    /* 0x4a..0x5f reserved, already zero */

    *written = total;
    return 1;
}
