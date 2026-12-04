/*
 * Small example: encode a correlated stereo noise bed to an ADTS file with
 * faac_params.correlated_pns enabled, so the two channels keep a stable image
 * instead of turning into independent noise.
 *
 * Build (from the repository root, after the library is built):
 *   cc -std=c11 -O2 -Iinclude tests/correlated_pns_example.c \
 *      .task-build/libfaac.a -lm -o correlated_pns_example
 *   ./correlated_pns_example out.aac
 *
 * Only the packaged source and the system math library are required.
 */

#include <faac.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rng = 0x12345678u;

/* Deterministic white noise in [-amp, amp]. */
static int16_t noise(int amp)
{
    rng = rng * 1664525u + 1013904223u;
    return (int16_t)((int32_t)(rng >> 8) % (2 * amp + 1) - amp);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "correlated_pns.aac";
    /* A correlated bed: right channel is half the left channel's same sample.
     * The two are perfectly in phase (rho = 1) with a stable 1:2 amplitude
     * ratio; the encoder can share its noise and preserve that image. */
    faac_params p;
    faac_status st;
    faac_encoder *enc = NULL;
    faac_encoder_info info;
    uint8_t *out;
    int16_t pcm[2 * 1024];
    FILE *fp;
    int i;

    faac_params_init(&p, sizeof(p));
    p.sample_rate    = 48000;
    p.num_channels   = 2;
    p.object_type    = FAAC_OBJ_LOW;      /* AAC-LC */
    p.mpeg_version   = FAAC_MPEG4;
    p.joint_mode     = FAAC_JOINT_MS;
    p.use_pns        = true;              /* PNS must be on for the mode to act */
    p.use_tns        = false;
    p.input_format   = FAAC_INPUT_16BIT;
    p.output_format  = FAAC_STREAM_ADTS;
    p.quant_quality  = 40;
    p.bit_rate       = 0;                 /* VBR, quality-driven */
    p.rate_control   = FAAC_RC_VBR;
    p.correlated_pns = true;              /* the option under test */

    st = faac_encoder_open(&p, &enc);
    if (st != FAAC_OK) {
        fprintf(stderr, "open failed: %s\n", faac_strerror(st));
        return 1;
    }

    memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    st = faac_encoder_get_info(enc, &info);
    if (st != FAAC_OK) {
        fprintf(stderr, "get_info failed: %s\n", faac_strerror(st));
        faac_encoder_close(&enc);
        return 1;
    }

    out = malloc(info.max_output_bytes);
    if (!out) {
        faac_encoder_close(&enc);
        return 1;
    }

    fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "cannot open %s\n", path);
        free(out); faac_encoder_close(&enc);
        return 1;
    }

    /* Encode a fixed number of frames, then flush the tail. */
    for (int f = 0; f < 40; f++) {
        uint32_t bytes = 0;
        for (i = 0; i < 1024; i++) {
            int16_t l = noise(6000);
            pcm[2 * i]     = l;
            pcm[2 * i + 1] = (int16_t)lrintf((float)l * 0.5f);
        }
        st = faac_encoder_encode(enc, pcm, 2 * 1024, out, info.max_output_bytes, &bytes);
        if (st != FAAC_OK) {
            fprintf(stderr, "encode failed: %s\n", faac_strerror(st));
            break;
        }
        if (bytes)
            fwrite(out, 1, bytes, fp);
    }

    /* Drain: keep calling with 0 input until no frame is produced. */
    for (int f = 0; f < 64; f++) {
        uint32_t bytes = 0;
        st = faac_encoder_encode(enc, NULL, 0, out, info.max_output_bytes, &bytes);
        if (st != FAAC_OK) {
            fprintf(stderr, "flush failed: %s\n", faac_strerror(st));
            break;
        }
        if (!bytes)
            break;
        fwrite(out, 1, bytes, fp);
    }

    fclose(fp);
    free(out);
    faac_encoder_close(&enc);
    printf("wrote %s\n", path);
    return 0;
}
