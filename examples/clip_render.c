/*
 * examples/clip_render.c - DUMB quantized clip/lane rendering demo.
 *
 * Drives the new clip API (duh_it_start_clips + dumb_it_clip_launch/stop +
 * dumb_it_clip_get_state) on a single IT renderer that runs the ordinary IT
 * effects, resampling and mixing path. Two source channels play different
 * pattern fragments with independent loop lengths; one lane is replaced
 * mid-performance and the other is stopped and later relaunched. The result
 * is written as an offline 16-bit stereo WAV (no audio device needed), and
 * the per-lane source row position is printed as the performance advances.
 *
 * Usage:
 *   clip_render [music.it] [output.wav] [seconds]
 *
 * With no music file a self-contained rich fixture (instrument envelope +
 * NNA + several patterns, built by task_support/fixture.h) is generated in
 * the temporary directory.
 *
 * Build (from the repository root, after task_support/build.sh):
 *   cc -std=c99 -O2 -Iinclude -I. examples/clip_render.c \
 *      .task-build/libdumb.a -lm -o clip_render
 */

#include "dumb.h"
#include "internal/it.h"
#include "../task_support/fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 48000
#define CHANNELS 2
#define BLOCK_FRAMES 2048

static void wav_put_u16(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void wav_put_u32(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static int write_wav(const char *path, const short *pcm, long frames,
                     int channels, int rate) {
    FILE *out = fopen(path, "wb");
    unsigned char h[44];
    long data_bytes = frames * channels * (long)sizeof(short);

    if (!out) {
        fprintf(stderr, "clip_render: cannot write %s\n", path);
        return -1;
    }
    memset(h, 0, sizeof(h));
    memcpy(h + 0, "RIFF", 4);
    wav_put_u32(h + 4, (unsigned)(36 + data_bytes));
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    wav_put_u32(h + 16, 16);
    wav_put_u16(h + 20, 1);                 /* PCM */
    wav_put_u16(h + 22, (unsigned)channels);
    wav_put_u32(h + 24, (unsigned)rate);
    wav_put_u32(h + 28, (unsigned)(rate * channels * 2));
    wav_put_u16(h + 32, (unsigned)(channels * 2));
    wav_put_u16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    wav_put_u32(h + 40, (unsigned)data_bytes);

    if (fwrite(h, 1, sizeof(h), out) != sizeof(h) ||
        fwrite(pcm, (size_t)data_bytes, 1, out) != 1) {
        fclose(out);
        return -1;
    }
    return fclose(out);
}

/* Pick a valid (pattern, end) pair for the loaded module; the built-in
 * fixture uses the intended indices directly. */
static int safe_clip(DUMB_IT_SIGDATA *sd, int want_pat, int want_end,
                     int *pat, int *end) {
    int p = want_pat;
    int e = want_end;
    if (!sd || sd->n_patterns <= 0)
        return -1;
    if (p < 0 || p >= sd->n_patterns)
        p = sd->n_patterns - 1;
    if (e > sd->pattern[p].n_rows)
        e = sd->pattern[p].n_rows;
    if (e <= 0)
        e = sd->pattern[p].n_rows > 0 ? sd->pattern[p].n_rows : 1;
    *pat = p;
    *end = e;
    return 0;
}

typedef struct {
    int at_frame;
    int channel;
    int is_stop;
    int pat;
    int first;
    int end;
    unsigned quantum;
    const char *label;
} cue;

int main(int argc, char **argv) {
    const char *music_path = argc > 1 ? argv[1] : NULL;
    const char *wav_path = argc > 2 ? argv[2] : "clip_render.wav";
    int seconds = argc > 3 ? atoi(argv[3]) : 12;
    if (seconds <= 0 || seconds > 600)
        seconds = 12;

    char generated[512];
    DUH *duh;
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_SIGDATA *sd;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    long total_frames = (long)seconds * RATE;
    short *pcm;
    long pos = 0;
    int rc = 0;

    dumb_register_stdfiles();

    if (!music_path) {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !*tmp)
            tmp = "/tmp";
        snprintf(generated, sizeof(generated), "%s/clip_render_rich.it", tmp);
        if (fixture_clip_rich(generated) != 0) {
            fprintf(stderr, "clip_render: failed to build demo fixture\n");
            return 1;
        }
        music_path = generated;
        printf("clip_render: generated demo module %s\n", music_path);
    }

    duh = dumb_load_it_quick(music_path);
    if (!duh) {
        fprintf(stderr, "clip_render: cannot load %s\n", music_path);
        return 1;
    }
    sd = duh_get_it_sigdata(duh);
    printf("clip_render: module '%s' patterns=%d instruments=%d samples=%d "
           "speed=%d tempo=%d\n",
           music_path, sd ? sd->n_patterns : -1,
           sd ? sd->n_instruments : -1, sd ? sd->n_samples : -1,
           dumb_it_sd_get_initial_speed(duh_get_it_sigdata(duh)),
           dumb_it_sd_get_initial_tempo(duh_get_it_sigdata(duh)));

    sr = duh_it_start_clips(duh, CHANNELS, RATE);
    if (!sr) {
        fprintf(stderr, "clip_render: duh_it_start_clips rejected the module\n");
        unload_duh(duh);
        return 1;
    }
    it = duh_get_it_sigrenderer(sr);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    pcm = calloc((size_t)total_frames * CHANNELS, sizeof(short));
    if (!pcm) {
        duh_end_sigrenderer(sr);
        unload_duh(duh);
        return 1;
    }

    /* Performance script (frame positions are sample-accurate; commit times
     * are quantized to master-row boundaries by the library). */
    cue cues[] = {
        /* Lane A = source channel 0: rich NNA pattern 5, 8 rows, q=4. */
        {0,      0, 0, 5, 0, 8, 4, "A launch P5[0,8) q4"},
        /* Lane B = source channel 1: plain pattern 0, 8 rows, q=2. */
        {0,      1, 0, 0, 0, 8, 2, "B launch P0[0,8) q2"},
        /* 3 s: replace lane A with the SB loop pattern 1 [0,8), q=4. */
        {3 * RATE, 0, 0, 1, 0, 8, 4, "A replace -> P1 SB-loop q4"},
        /* 6 s: quantized stop lane B (envelope release tail rings). */
        {6 * RATE, 1, 1, 0, 0, 0, 4, "B stop q4"},
        /* 8.5 s: relaunch lane B with the NNA pattern 5 [0,8), q=4. */
        {(int)(8.5 * RATE), 1, 0, 5, 0, 8, 4, "B relaunch P5 q4"},
    };
    int ncues = (int)(sizeof(cues) / sizeof(cues[0]));
    int ci = 0;
    int last_a_key = -1, last_b_key = -1;
    int last_second = -1;

    printf("clip_render: rendering %ld frames (%d s) stereo at %d Hz -> %s\n",
           total_frames, seconds, RATE, wav_path);

    while (pos < total_frames) {
        long want = BLOCK_FRAMES;
        long next_cue = total_frames;
        int i;

        while (ci < ncues && cues[ci].at_frame <= pos) {
            cue *c = &cues[ci++];
            int r;
            if (c->is_stop)
                r = dumb_it_clip_stop(it, c->channel, c->quantum);
            else {
                int pat = c->pat, end = c->end;
                if (safe_clip(sd, c->pat, c->end, &pat, &end) != 0) {
                    r = -1;
                } else {
                    c->pat = pat;
                    c->end = end;
                    r = dumb_it_clip_launch(it, c->channel, pat, c->first,
                                             end, c->quantum);
                }
            }
            printf("  cue t=%.2fs ch%d %s -> rc=%d\n",
                   (double)pos / RATE, c->channel, c->label, r);
            if (r != 0)
                rc = 1;
        }
        for (i = ci; i < ncues; i++)
            if (cues[i].at_frame < next_cue)
                next_cue = cues[i].at_frame;

        if (want > total_frames - pos)
            want = total_frames - pos;
        if (next_cue > pos && want > next_cue - pos)
            want = next_cue - pos;

        if (duh_render_int(sr, &scratch, &scratch_size, 16, 0, 1.0f,
                           (float)(65536.0 / RATE), (long)want,
                           pcm + pos * CHANNELS) != want) {
            fprintf(stderr, "clip_render: short render at frame %ld\n", pos);
            rc = 1;
            break;
        }
        pos += want;

        /* Show source row positions whenever a lane's (pattern,row) moves. */
        {
            DUMB_IT_CLIP_STATE sa, sb;
            int key_a, key_b, second = (int)(pos / RATE);
            if (dumb_it_clip_get_state(it, 0, &sa) == 0) {
                key_a = (int)sa.pattern * 256 + sa.row;
                if (key_a != last_a_key) {
                    printf("  t=%5.2fs A: master_row=%lld tick=%d pat=%d "
                           "row=%d pending=%d queued=%lld\n",
                           (double)pos / RATE, sa.master_row, sa.tick,
                           sa.pattern, sa.row, sa.pending,
                           sa.queued_master_row);
                    last_a_key = key_a;
                }
            }
            if (dumb_it_clip_get_state(it, 1, &sb) == 0) {
                key_b = (int)sb.pattern * 256 + sb.row;
                if (key_b != last_b_key) {
                    printf("  t=%5.2fs B: master_row=%lld tick=%d pat=%d "
                           "row=%d pending=%d queued=%lld\n",
                           (double)pos / RATE, sb.master_row, sb.tick,
                           sb.pattern, sb.row, sb.pending,
                           sb.queued_master_row);
                    last_b_key = key_b;
                }
            }
            if (second != last_second && second >= 0) {
                last_second = second;
                if (dumb_it_clip_get_state(it, 0, &sa) == 0 &&
                    dumb_it_clip_get_state(it, 1, &sb) == 0)
                    printf("  heartbeat t=%2ds A(p%d,r%d,m%lld) "
                           "B(p%d,r%d,m%lld)\n",
                           second, sa.pattern, sa.row, sa.master_row,
                           sb.pattern, sb.row, sb.master_row);
            }
        }
    }

    destroy_sample_buffer(scratch);
    duh_end_sigrenderer(sr);
    unload_duh(duh);
    dumb_exit();

    if (rc == 0 && write_wav(wav_path, pcm, total_frames, CHANNELS, RATE) == 0) {
        unsigned long long energy = 0;
        long i;
        for (i = 0; i < total_frames * CHANNELS; i++)
            energy += (unsigned long long)(long long)pcm[i] * pcm[i];
        printf("clip_render: wrote %s (%ld frames, energy=%llu)\n",
               wav_path, total_frames, energy);
    } else {
        fprintf(stderr, "clip_render: failed before writing WAV\n");
        rc = 1;
    }
    free(pcm);
    return rc;
}
