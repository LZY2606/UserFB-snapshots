/*
 * dsp_encoder.h - offline mono Nintendo DSP ADPCM encoder entry points.
 *
 * Both entry points return 1 on success and 0 on failure. On failure the
 * caller's output buffers are left untouched.
 */
#ifndef _DSP_ENCODER_H
#define _DSP_ENCODER_H

#include <stddef.h>
#include <stdint.h>

/*
 * Learn eight Q11 predictor pairs from signed 16-bit PCM. Pair 0 is always
 * (0,0); the remaining pairs are trained from the material. count must be in
 * [1, 65536].
 */
int dsp_train_predictors(const int16_t *pcm, uint32_t count, int16_t coefs[16]);

/*
 * Encode mono PCM into a standard big-endian .dsp (0x60 byte header followed
 * by 8-byte frames of 14 samples each). sample_rate must be in [5000,48000].
 * loop_start/loop_end are a zero-based, half-open sample range; both must be
 * -1 for a non-looping file, otherwise 0 <= loop_start < loop_end <= count.
 * coefs NULL trains predictors from the input; otherwise the caller's eight
 * Q11 pairs are used verbatim and never modified. Fails on invalid arguments,
 * unstable coefficient pairs, or insufficient destination capacity.
 */
int dsp_encode_mono(const int16_t *pcm, uint32_t count, uint32_t sample_rate,
                    const int16_t *coefs, int64_t loop_start, int64_t loop_end,
                    uint8_t *dst, size_t capacity, size_t *written);

#endif /* _DSP_ENCODER_H */
