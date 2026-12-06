#ifndef DSP_ENCODER_H
#define DSP_ENCODER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Offline Nintendo DSP ADPCM (".dsp") mono encoder.
 *
 * dsp_train_predictors: derive up to 8 Q11 predictor pairs from mono s16 PCM.
 *   Pair 0 is always (0,0); pairs 1..7 come from windowed second-order LPC
 *   analysis of the input, clustered per local timbre and quantized to Q11.
 *   Every emitted pair satisfies -2048 < a2 < 2048, a1+a2 < 2048,
 *   a2-a1 < 2048. Silent or too-short input falls back to a small stable
 *   nonzero table. Deterministic: same input gives the same table.
 *   Returns 1 on success, 0 on invalid arguments.
 *
 * dsp_encode_mono: encode count samples (1..65536) of mono s16 PCM at
 *   sample_rate (5000..48000) into a standard .dsp file: 0x60-byte big-endian
 *   header plus 8-byte frames of 14 samples. coefs may be NULL (train from
 *   pcm first) or point to 16 caller-supplied Q11 coefficients that must
 *   satisfy the constraints above. loop_start/loop_end are both -1 for no
 *   loop, otherwise a zero-based half-open sample range [start, end) with
 *   0 <= start < end <= count. On success writes the file to dst (capacity
 *   must hold 0x60 + 8*ceil(count/14) bytes), stores the file size in
 *   *written and returns 1. On any failure returns 0 and leaves dst and
 *   *written untouched.
 */
int dsp_train_predictors(const int16_t *pcm, uint32_t count, int16_t coefs[16]);
int dsp_encode_mono(const int16_t *pcm, uint32_t count, uint32_t sample_rate,
                    const int16_t *coefs, int64_t loop_start, int64_t loop_end,
                    uint8_t *dst, size_t capacity, size_t *written);

#ifdef __cplusplus
}
#endif

#endif
