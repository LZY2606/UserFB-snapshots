/*
 * examples/abr_feedback.c
 *
 * Minimal example for the ABR closed-loop feedback extension:
 *   lame_set_abr_feedback(), lame_set_abr_target(),
 *   lame_get_abr_feedback_stats().
 *
 * It generates non-zero PCM (a tone mixed with wideband noise), changes
 * the ABR target twice while encoding, and writes a playable MP3 file.
 * The psychoacoustic model, MDCT and bit reservoir are never touched;
 * only the quantization budget follows the measured average.
 *
 * Build (from the repository root, after building libmp3lame):
 *   cc -std=c99 -O2 -Iinclude examples/abr_feedback.c \
 *      -Llibmp3lame/.libs -lmp3lame -lm -o abr_feedback_example
 *
 * Run:
 *   ./abr_feedback_example [output.mp3]
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lame.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE    48000
#define FRAMES_PER_SEG 256          /* MP3 frames per target segment     */
#define SEGMENTS       3
/* two target changes -> three segments */
static const int targets[SEGMENTS] = { 96, 160, 112 };

struct demo_rng {
    uint32_t state;
};

static short
demo_noise(struct demo_rng *r)
{
    r->state = r->state * 1664525u + 1013904223u;
    return (short) ((int) (r->state >> 17) - 32768);
}

/* one 1152-sample stereo frame of tone + wideband noise */
static void
demo_frame(short *pcm, int frame_index, struct demo_rng *rl,
           struct demo_rng *rr)
{
    int j;
    for (j = 0; j < 1152; ++j) {
        int pos = frame_index * 1152 + j;
        short tone = (short) (9000.0 *
                              sin((double) pos * 2.0 * M_PI * 440.0 /
                                  SAMPLE_RATE));
        pcm[j * 2] = (short) (tone / 2 + demo_noise(rl) / 2);
        pcm[j * 2 + 1] = (short) (tone / 2 + demo_noise(rr) / 2);
    }
}

int
main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "abr_feedback.mp3";
    FILE *fp;
    lame_t g;
    unsigned char *mp3buf;
    unsigned char tagbuf[2880];
    size_t tag_size;
    size_t total = 0;
    int mp3_cap = FRAMES_PER_SEG * SEGMENTS * 2048 + 65536;
    int used = 0, seg, f, n;
    short pcm[2304];
    struct demo_rng rl = { 0x11223344u }, rr = { 0x55667788u };
    lame_abr_feedback_stats stats;

    fp = fopen(path, "wb");
    if (!fp) {
        perror(path);
        return 1;
    }

    g = lame_init();
    if (!g)
        return 2;
    lame_set_in_samplerate(g, SAMPLE_RATE);
    lame_set_out_samplerate(g, SAMPLE_RATE);
    lame_set_num_channels(g, 2);
    lame_set_VBR(g, vbr_abr);
    lame_set_VBR_mean_bitrate_kbps(g, targets[0]);
    lame_set_quality(g, 2);

    /* enable the closed loop before initialization; ABR only */
    if (lame_set_abr_feedback(g, 1) != 0 || lame_init_params(g) != 0) {
        fprintf(stderr, "failed to initialize ABR feedback encoder\n");
        lame_close(g);
        fclose(fp);
        return 3;
    }

    mp3buf = (unsigned char *) malloc((size_t) mp3_cap);
    if (!mp3buf) {
        lame_close(g);
        fclose(fp);
        return 4;
    }

    for (seg = 0; seg < SEGMENTS; ++seg) {
        /* a legal change applies from the next really encoded frame;
           no resampling, filter or reservoir state is reset */
        if (lame_set_abr_target(g, targets[seg]) != 0) {
            fprintf(stderr, "target %d kbps rejected\n", targets[seg]);
            free(mp3buf);
            lame_close(g);
            fclose(fp);
            return 5;
        }
        for (f = 0; f < FRAMES_PER_SEG; ++f) {
            demo_frame(pcm, seg * FRAMES_PER_SEG + f, &rl, &rr);
            n = lame_encode_buffer_interleaved(g, pcm, 1152,
                                               mp3buf + used, mp3_cap - used);
            if (n < 0) {
                fprintf(stderr, "encoding error %d\n", n);
                free(mp3buf);
                lame_close(g);
                fclose(fp);
                return 6;
            }
            used += n;
        }
        if (lame_get_abr_feedback_stats(g, &stats) == 0) {
            int64_t signed_error =
                (int64_t) (stats.encoded_bits * (uint64_t) SAMPLE_RATE)
                - (int64_t) stats.budget_bit_samples;
            printf("after segment %d (target %d kbps): frames=%llu "
                   "signed_error=%lld bit-samples\n",
                   seg, targets[seg],
                   (unsigned long long) stats.frames,
                   (long long) signed_error);
        }
    }

    n = lame_encode_flush(g, mp3buf + used, mp3_cap - used);
    if (n < 0) {
        fprintf(stderr, "flush error %d\n", n);
        free(mp3buf);
        lame_close(g);
        fclose(fp);
        return 7;
    }
    used += n;

    /* in-memory encoding leaves a placeholder for the Xing/LAME frame;
       finalize it and overwrite the placeholder, like the file frontend */
    tag_size = lame_get_lametag_frame(g, tagbuf, sizeof(tagbuf));
    if (tag_size > 0 && tag_size <= sizeof(tagbuf) &&
        (size_t) used >= tag_size) {
        memcpy(mp3buf, tagbuf, tag_size);
    }

    if (lame_get_abr_feedback_stats(g, &stats) == 0) {
        printf("final ledger: frames=%llu encoded_bits=%llu target=%d kbps\n",
               (unsigned long long) stats.frames,
               (unsigned long long) stats.encoded_bits,
               stats.target_kbps);
    }

    total = fwrite(mp3buf, 1, (size_t) used, fp);
    fclose(fp);
    free(mp3buf);
    lame_close(g);

    printf("wrote %zu bytes to %s\n", total, path);
    return total == (size_t) used ? 0 : 8;
}
