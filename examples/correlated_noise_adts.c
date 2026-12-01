/*
 * Correlated-noise ADTS example for libfaac's correlated_pns option.
 *
 * Generates a stereo bed of strongly in-phase background noise (the right
 * channel is the same noise at a fixed, lower level), encodes it as AAC-LC in
 * an ADTS container with correlated perceptual noise substitution enabled,
 * and writes the self-framing ADTS stream to a file (or stdout).
 *
 * The example is plain C and depends only on libfaac (the package sources),
 * the C library and the system math library. Build against the static archive:
 *
 *   cc -std=c11 -O2 -include task_support/config.h -Iinclude -Ilibfaac \
 *      examples/correlated_noise_adts.c .task-build/libfaac.a -lm -o noise_adts
 *   ./noise_adts out.aac            # or: ./noise_adts - > out.aac
 *
 * What to listen/look for: in a decoder, bands the encoder marked with the
 * shared-noise representation (ms_used=1 on a NOISE_HCB/NOISE_HCB pair)
 * reconstruct one common noise vector at each channel's own level, so the
 * bed keeps its center image instead of splitting into two independent noise
 * fields. Bands that fail the in-phase test stay on independent noise.
 */

#include <faac.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE  48000u
#define FRAME_CH     1024
#define CHANNELS     2
#define NUM_FRAMES   64

/* Right-channel level relative to the left (0.5 -> a quarter of the energy),
 * keeping the two channels in phase so the bed is eligible for shared noise. */
#define RIGHT_GAIN   0.5f
/* RMS level of the bed, deliberately low so the psychoacoustic model routes
 * the noise-like bands through PNS rather than coding every spectral line. */
#define NOISE_RMS    900.0f

/* Deterministic PRNG so the example needs no external audio and is repeatable.
 * Two taps (the same generator libfaac's own tests use), kept local here. */
static uint32_t noise_state;
static float next_noise(void)
{
    noise_state = noise_state * 1664525u + 1013904223u;
    /* Map to roughly [-1, 1] with a uniform distribution. */
    return ((float)(noise_state >> 8) / 16777216.0f) * 2.0f - 1.0f;
}

static void make_correlated_bed(int16_t *pcm)
{
    for (int i = 0; i < FRAME_CH; i++) {
        /* A slow shared modulation keeps the bed from sounding like pure
         * white hiss while every spectral band stays strongly in phase. */
        float wobble = 0.85f + 0.15f * sinf(2.0f * (float)M_PI * 4.0f * i / FRAME_CH);
        float n = next_noise() * NOISE_RMS * wobble;
        int left = (int)n;
        int right = (int)(n * RIGHT_GAIN);

        if (left > 32767) left = 32767; else if (left < -32768) left = -32768;
        if (right > 32767) right = 32767; else if (right < -32768) right = -32768;
        pcm[2 * i] = (int16_t)left;
        pcm[2 * i + 1] = (int16_t)right;
    }
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "correlated_noise.aac";
    FILE *fp;
    if (strcmp(path, "-") == 0) {
        fp = stdout;
    } else {
        fp = fopen(path, "wb");
        if (!fp) { perror(path); return 1; }
    }

    faac_params params;
    if (faac_params_init(&params, sizeof(params)) != FAAC_OK) {
        fprintf(stderr, "faac_params_init failed\n");
        return 1;
    }
    params.sample_rate   = SAMPLE_RATE;
    params.num_channels  = CHANNELS;
    params.object_type   = FAAC_OBJ_LOW;        /* AAC-LC */
    params.mpeg_version  = FAAC_MPEG4;          /* shared-noise PNS is MPEG-4 only */
    params.joint_mode    = FAAC_JOINT_MS;       /* required for the shared flag */
    params.use_pns       = true;
    params.use_tns       = false;
    params.input_format  = FAAC_INPUT_16BIT;
    params.output_format = FAAC_STREAM_ADTS;
    params.rate_control  = FAAC_RC_VBR;
    params.bit_rate      = 0;
    params.quant_quality = 35;
    params.correlated_pns = true;               /* the option under test */

    faac_encoder *enc = NULL;
    faac_status st = faac_encoder_open(&params, &enc);
    if (st != FAAC_OK) {
        fprintf(stderr, "faac_encoder_open failed: %s\n", faac_strerror(st));
        return 1;
    }

    faac_encoder_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    if (faac_encoder_get_info(enc, &info) != FAAC_OK) {
        fprintf(stderr, "faac_encoder_get_info failed\n");
        return 1;
    }
    uint8_t *out = malloc(info.max_output_bytes);
    if (!out) { fprintf(stderr, "out of memory\n"); return 1; }

    int16_t pcm[FRAME_CH * CHANNELS];
    noise_state = 0xC0FFEEu;
    unsigned frames = 0, bytes_total = 0;

    for (unsigned f = 0; f < NUM_FRAMES; f++) {
        make_correlated_bed(pcm);
        uint32_t bytes = 0;
        st = faac_encoder_encode(enc, pcm, FRAME_CH * CHANNELS, out,
                                 info.max_output_bytes, &bytes);
        if (st != FAAC_OK) {
            fprintf(stderr, "encode failed at frame %u: %s\n", f, faac_strerror(st));
            return 1;
        }
        if (bytes && fwrite(out, 1, bytes, fp) != bytes) {
            perror("write"); return 1;
        }
        if (bytes) { frames++; bytes_total += bytes; }
    }

    /* Drain the encoder's lookahead/flush tail completely. */
    for (;;) {
        uint32_t bytes = 0;
        st = faac_encoder_encode(enc, NULL, 0, out, info.max_output_bytes, &bytes);
        if (st != FAAC_OK) { fprintf(stderr, "flush failed: %s\n", faac_strerror(st)); return 1; }
        if (!bytes) break;
        if (fwrite(out, 1, bytes, fp) != bytes) { perror("write"); return 1; }
        frames++; bytes_total += bytes;
    }

    if (fp != stdout) fclose(fp);
    free(out);
    faac_encoder_close(&enc);

    fprintf(stderr, "wrote %u ADTS frames (%u bytes) of correlated-noise AAC-LC to %s\n",
            frames, bytes_total, strcmp(path, "-") == 0 ? "stdout" : path);
    return 0;
}
