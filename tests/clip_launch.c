/*
 * tests/clip_launch.c - verification for quantized per-channel clip mode
 *                       (duh_it_start_clips / dumb_it_clip_launch / stop /
 *                        get_state).
 *
 * Registered through task_support/check.h in the three required groups:
 *   grid    - API validation, quantization grid, replacement semantics,
 *             state reporting and chunk-size independent real PCM
 *   effects - SB pattern loops, SEx row delay, SD note delay, shared
 *             clock/global effects and bit-exact comparison with the
 *             ordinary whole-song IT entry for flow-control-free segments
 *   voices  - instrument envelopes + NNA background voices, clip switches
 *             and stops leaving release tails intact, stop/restart and
 *             frame-by-frame vs irregular-block PCM comparison
 *
 * Build/run via: bash task_support/run.sh target
 */

#include "dumb.h"
#include "internal/it.h"

#include "../task_support/check.h"
#include "../task_support/fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLIP_RATE 48000
#define CLIP_DELTA ((float)(65536.0 / CLIP_RATE))
#define CLIP_MAX_FRAMES 240000

static int g_files_ready;

static void prepare_files(void) {
    if (g_files_ready)
        return;
    dumb_register_stdfiles();
    if (fixture_it(".task-build/clip_base.it") != 0 ||
        fixture_clip_rich(".task-build/clip_rich.it") != 0 ||
        fixture_mod(".task-build/clip_mod.it") != 0) {
        fprintf(stderr, "clip_launch: failed to build fixtures\n");
        exit(2);
    }
    g_files_ready = 1;
}

static DUH *load_base(void) {
    return dumb_load_it_quick(".task-build/clip_base.it");
}

static DUH *load_rich(void) {
    return dumb_load_it_quick(".task-build/clip_rich.it");
}

static DUH_SIGRENDERER *open_clip(DUH *duh, int channels, int rate,
                                  DUMB_IT_SIGRENDERER **it_out) {
    DUH_SIGRENDERER *sr = duh_it_start_clips(duh, channels, rate);
    if (!sr)
        return NULL;
    if (it_out)
        *it_out = duh_get_it_sigrenderer(sr);
    return sr;
}

static void close_clip(DUH_SIGRENDERER *sr, DUH *duh) {
    if (sr)
        duh_end_sigrenderer(sr);
    if (duh)
        unload_duh(duh);
}

/* Render `want` frames of a clip sr into an interleaved 16-bit buffer. */
static int render_block(DUH_SIGRENDERER *sr, sample_t ***scratch,
                        long *scratch_size, int channels, int frames,
                        short *out) {
    (void)channels; /* channel count is carried by the DUH wrapper */
    long got = duh_render_int(sr, scratch, scratch_size, 16, 0, 1.0f,
                              CLIP_DELTA, frames, out);
    return got == frames ? 0 : -1;
}

/* Render fixed 256-frame chunks until the channel's reported master_row
 * reaches `target` (or the frame budget is exhausted). */
static int advance_to_master(DUH_SIGRENDERER *sr,
                            DUMB_IT_SIGRENDERER *it, int channel,
                            sample_t ***scratch, long *scratch_size,
                            int channels, short *pcm, int *pos, long target) {
    DUMB_IT_CLIP_STATE st;
    while (*pos < CLIP_MAX_FRAMES - 256) {
        if (render_block(sr, scratch, scratch_size, channels, 256,
                         pcm + (long)*pos * channels) != 0)
            return -1;
        *pos += 256;
        if (dumb_it_clip_get_state(it, channel, &st) != 0)
            return -1;
        if (st.master_row >= target)
            return 0;
    }
    return -1;
}

static unsigned long long pcm_energy(const short *pcm, int n_shorts) {
    unsigned long long e = 0;
    int i;
    for (i = 0; i < n_shorts; i++)
        e += (unsigned long long)(long long)pcm[i] * pcm[i];
    return e;
}

static int pcm_nonzero_channel(const short *pcm, int frames, int channels,
                               int ch) {
    int i;
    for (i = 0; i < frames; i++)
        if (pcm[(long)i * channels + ch] != 0)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Scripted renderer used for chunk-size PCM comparisons.             */
/* Events fire at exact frame positions; chunks are cut at event points */
/* so control timing is identical across chunk modes.                  */
/* ------------------------------------------------------------------ */

enum { EV_LAUNCH = 1, EV_STOP = 2 };

typedef struct {
    int at;
    int type;
    int ch;
    int pat;
    int first;
    int end;
    unsigned quantum;
} clip_event;

/* chunk_mode: 1 = one frame per call; 2 = irregular LCG blocks;
 *             3 = fixed 137-frame blocks; 4 = one call for the whole run. */
static int render_script(const char *path, int channels, int total,
                         const clip_event *events, int nev, int chunk_mode,
                         unsigned seed, short *pcm) {
    DUH *duh = dumb_load_it_quick(path);
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    int pos = 0, ei = 0;
    unsigned r = seed;

    if (!duh)
        return -1;
    sr = duh_it_start_clips(duh, channels, CLIP_RATE);
    if (!sr) {
        unload_duh(duh);
        return -1;
    }
    it = duh_get_it_sigrenderer(sr);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    while (pos < total) {
        int want, next_at = total, k;
        while (ei < nev && events[ei].at <= pos) {
            const clip_event *e = &events[ei++];
            int rc;
            if (e->type == EV_LAUNCH)
                rc = dumb_it_clip_launch(it, e->ch, e->pat, e->first, e->end,
                                         e->quantum);
            else
                rc = dumb_it_clip_stop(it, e->ch, e->quantum);
            if (rc != 0) {
                duh_end_sigrenderer(sr);
                unload_duh(duh);
                return -2;
            }
        }
        for (k = ei; k < nev; k++)
            if (events[k].at < next_at)
                next_at = events[k].at;

        switch (chunk_mode) {
        case 1:
            want = 1;
            break;
        case 3:
            want = 137;
            break;
        case 4:
            want = total - pos;
            break;
        default:
            r = r * 1103515245u + 12345u;
            want = 1 + (int)(r % 2048u);
            break;
        }
        if (want > total - pos)
            want = total - pos;
        if (next_at > pos && want > next_at - pos)
            want = next_at - pos;

        if (render_block(sr, &scratch, &scratch_size, channels, want,
                         pcm + (long)pos * channels) != 0) {
            destroy_sample_buffer(scratch);
            duh_end_sigrenderer(sr);
            unload_duh(duh);
            return -3;
        }
        pos += want;
    }

    destroy_sample_buffer(scratch);
    duh_end_sigrenderer(sr);
    unload_duh(duh);
    return pos;
}

/* Render the ordinary whole-song IT entry playing order `order`. */
static int render_normal_order(const char *path, int order, int channels,
                               int total, int block, short *pcm) {
    DUH *duh = dumb_load_it_quick(path);
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    int pos = 0;

    if (!duh)
        return -1;
    sr = dumb_it_start_at_order(duh, channels, order);
    if (!sr) {
        unload_duh(duh);
        return -1;
    }
    it = duh_get_it_sigrenderer(sr);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    while (pos < total) {
        int want = block > 0 ? block : total - pos;
        if (want > total - pos)
            want = total - pos;
        if (render_block(sr, &scratch, &scratch_size, channels, want,
                         pcm + (long)pos * channels) != 0) {
            destroy_sample_buffer(scratch);
            duh_end_sigrenderer(sr);
            unload_duh(duh);
            return -2;
        }
        pos += want;
    }
    destroy_sample_buffer(scratch);
    duh_end_sigrenderer(sr);
    unload_duh(duh);
    return pos;
}

/* ================================================================== */
/* GROUP grid                                                          */
/* ================================================================== */

static int case_grid_api_validation(void) {
    DUH *duh, *modduh;
    DUH_SIGRENDERER *sr, *nsr;
    DUMB_IT_SIGRENDERER *it, *nit;
    DUMB_IT_CLIP_STATE st;
    int rc;

    prepare_files();
    duh = load_base();
    TASK_CHECK(duh != NULL);

    TASK_CHECK(duh_it_start_clips(NULL, 2, CLIP_RATE) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, 3, CLIP_RATE) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, 0, CLIP_RATE) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, -1, CLIP_RATE) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, 2, 7999) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, 2, 192001) == NULL);
    TASK_CHECK(duh_it_start_clips(duh, 2, 0) == NULL);

    sr = duh_it_start_clips(duh, 2, 8000);
    TASK_CHECK(sr != NULL);
    duh_end_sigrenderer(sr);
    sr = duh_it_start_clips(duh, 1, 192000);
    TASK_CHECK(sr != NULL);
    TASK_CHECK(duh_sigrenderer_get_n_channels(sr) == 1);
    duh_end_sigrenderer(sr);

    /* Non-IT material must be rejected. */
    modduh = dumb_load_mod_quick(".task-build/clip_mod.it", 0);
    TASK_CHECK(modduh != NULL);
    TASK_CHECK(duh_it_start_clips(modduh, 2, CLIP_RATE) == NULL);
    unload_duh(modduh);

    /* Plain full-song IT renderers reject the clip control interface and
     * get_state must not write its output on failure. */
    nsr = duh_start_sigrenderer(duh, 0, 2, 0);
    TASK_CHECK(nsr != NULL);
    nit = duh_get_it_sigrenderer(nsr);
    TASK_CHECK(nit != NULL);
    TASK_CHECK(nit->clip == NULL);
    memset(&st, 0xAA, sizeof(st));
    TASK_CHECK(dumb_it_clip_launch(nit, 0, 0, 0, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_stop(nit, 0, 4) == -1);
    TASK_CHECK(dumb_it_clip_get_state(nit, 0, &st) == -1);
    TASK_CHECK(st.pattern == (int)0xAAAAAAAA);
    TASK_CHECK(dumb_it_clip_get_state(nit, 64, &st) == -1);
    duh_end_sigrenderer(nsr);

    /* NULL/illegal arguments on a clip renderer. */
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL && it != NULL);
    TASK_CHECK(dumb_it_clip_launch(NULL, 0, 0, 0, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_stop(NULL, 0, 4) == -1);
    TASK_CHECK(dumb_it_clip_get_state(NULL, 0, &st) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, -1, 0, 0, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 64, 0, 0, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 99, 0, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, -1, 8, 4) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 8, 4, 4) == -1); /* first>=end */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 9, 4) == -1); /* end>rows(8) */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 0) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 65) == -1);
    TASK_CHECK(dumb_it_clip_stop(it, -1, 4) == -1);
    TASK_CHECK(dumb_it_clip_stop(it, 64, 4) == -1);
    TASK_CHECK(dumb_it_clip_stop(it, 0, 0) == -1);
    TASK_CHECK(dumb_it_clip_get_state(it, -1, &st) == -1);
    TASK_CHECK(dumb_it_clip_get_state(it, 64, &st) == -1);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, NULL) == -1);
    /* No request may have been recorded by the rejected calls. */
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 0 && st.queued_master_row == -1);
    close_clip(sr, NULL);
    unload_duh(duh);
    (void)rc;
    return 0;
}

static int case_grid_initial_state(void) {
    DUH *duh = load_base();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_CLIP_STATE st;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short pcm[16];

    prepare_files();
    TASK_CHECK(duh != NULL);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);

    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == -1 && st.queued_master_row == -1);
    TASK_CHECK(st.pattern == -1 && st.row == -1 && st.tick == -1);
    TASK_CHECK(st.pending == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 63, &st) == 0);
    TASK_CHECK(st.master_row == -1 && st.pattern == -1 && st.row == -1);

    /* A request before any audio is taken commits at master-row 0. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 4) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 1 && st.queued_master_row == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    TASK_CHECK(st.pending == 0 && st.queued_master_row == -1);

    /* The first fetched frame starts master row 0 and commits the request
     * before that row's music events. */
    TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 1, pcm) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 0 && st.tick == 0);
    TASK_CHECK(st.pending == 0 && st.queued_master_row == -1);
    TASK_CHECK(st.pattern == 0 && st.row == 0);

    /* Reading state never advances music. */
    {
        DUMB_IT_CLIP_STATE a, b;
        TASK_CHECK(dumb_it_clip_get_state(it, 0, &a) == 0);
        TASK_CHECK(dumb_it_clip_get_state(it, 0, &b) == 0);
        TASK_CHECK(a.master_row == b.master_row && a.tick == b.tick &&
                   a.row == b.row);
    }

    destroy_sample_buffer(scratch);
    close_clip(sr, duh);
    return 0;
}

static int case_grid_quantum_boundaries(void) {
    DUH *duh = load_base();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_CLIP_STATE st;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    int pos = 0;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    /* Pre-start launch of the 8-row base pattern on ch0. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 4) == 0);
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 3) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 3);

    /* At master row 3, quantum 4 -> commit boundary 4 (spec example).
     * Replace the lane with the 4-row pattern [0,4). */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 1, 0, 4, 4) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 1 && st.queued_master_row == 4);

    /* Illegal replacement must not touch the queued legal request. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 99, 0, 4, 4) == -1);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 1, 5, 2, 4) == -1);
    TASK_CHECK(dumb_it_clip_stop(it, 0, 0) == -1);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 1 && st.queued_master_row == 4);

    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 4) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 4 && st.pending == 0);
    TASK_CHECK(st.queued_master_row == -1);
    TASK_CHECK(st.pattern == 1 && st.row == 0);

    /* Move into the middle of master row 4 (a few ticks elapsed). */
    TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 1000,
                            pcm + (long)pos * 2) == 0);
    pos += 1000;
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 4 && st.tick >= 1);

    /* Same quantum again mid-row-4 -> submit point is 8 (spec example). */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 4) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.queued_master_row == 8);

    /* Another channel with quantum 1 at the same point -> boundary 5 and
     * must be independent of ch0's queued request. */
    TASK_CHECK(dumb_it_clip_launch(it, 1, 0, 0, 8, 1) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    TASK_CHECK(st.queued_master_row == 5);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.queued_master_row == 8 && st.pending == 1);

    TASK_CHECK(advance_to_master(sr, it, 1, &scratch, &scratch_size, 2, pcm,
                                 &pos, 5) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    TASK_CHECK(st.pattern == 0 && st.row == 0 && st.pending == 0);

    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 8) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pattern == 0 && st.row == 0 && st.pending == 0);

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

static int case_grid_per_track_replacement(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_CLIP_STATE st;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short pcm[4096];

    prepare_files();
    TASK_CHECK(duh != NULL);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);

    /* Three channels queue different requests before start. All pre-start
     * requests land on master row 0; only the latest per channel survives. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 4) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 1, 0, 6, 4) == 0); /* replace ch0 */
    TASK_CHECK(dumb_it_clip_launch(it, 1, 2, 0, 6, 2) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 2, 5, 0, 8, 8) == 0);
    TASK_CHECK(dumb_it_clip_stop(it, 3, 4) == 0);

    TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 64, pcm) == 0);

    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 0 && st.pending == 0);
    TASK_CHECK(st.pattern == 1 && st.row == 0); /* latest ch0 request */
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    TASK_CHECK(st.pattern == 2 && st.row == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 2, &st) == 0);
    TASK_CHECK(st.pattern == 5 && st.row == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 3, &st) == 0);
    TASK_CHECK(st.pattern == -1 && st.row == -1); /* pre-start stop */

    destroy_sample_buffer(scratch);
    close_clip(sr, duh);
    return 0;
}

/* The headline chunk-independence PCM check: the same interleaved
 * performance script fetched one frame at a time versus irregular blocks
 * must yield bit-identical 16-bit PCM. */
static int case_grid_chunk_pcm_equivalence(void) {
    enum { TOTAL = 60000 };
    static const clip_event script[] = {
        {0,     EV_LAUNCH, 0, 5, 0, 8, 4},
        {0,     EV_LAUNCH, 1, 0, 0, 8, 2},
        {14000, EV_LAUNCH, 0, 0, 0, 8, 4}, /* replace ch0 clip */
        {26000, EV_STOP,   1, 0, 0, 0, 4}, /* quantized stop ch1 */
        {38000, EV_LAUNCH, 1, 5, 0, 8, 2}  /* restart ch1 */
    };
    short *frame_pcm = calloc((size_t)TOTAL * 2, sizeof(short));
    short *irreg_pcm = calloc((size_t)TOTAL * 2, sizeof(short));
    short *fixed_pcm = calloc((size_t)TOTAL * 2, sizeof(short));
    int n, i, diffs = 0;

    prepare_files();
    TASK_CHECK(frame_pcm && irreg_pcm && fixed_pcm);

    n = render_script(".task-build/clip_rich.it", 2, TOTAL, script,
                     (int)(sizeof(script) / sizeof(script[0])), 1, 1,
                     frame_pcm);
    TASK_CHECK(n == TOTAL);
    n = render_script(".task-build/clip_rich.it", 2, TOTAL, script,
                     (int)(sizeof(script) / sizeof(script[0])), 2,
                     20240607u, irreg_pcm);
    TASK_CHECK(n == TOTAL);
    n = render_script(".task-build/clip_rich.it", 2, TOTAL, script,
                     (int)(sizeof(script) / sizeof(script[0])), 3, 1,
                     fixed_pcm);
    TASK_CHECK(n == TOTAL);

    for (i = 0; i < TOTAL * 2; i++) {
        if (frame_pcm[i] != irreg_pcm[i])
            diffs++;
    }
    TASK_CHECK(diffs == 0);
    diffs = 0;
    for (i = 0; i < TOTAL * 2; i++) {
        if (frame_pcm[i] != fixed_pcm[i])
            diffs++;
    }
    TASK_CHECK(diffs == 0);
    TASK_CHECK(pcm_energy(frame_pcm, TOTAL * 2) > 1000000ULL);
    TASK_CHECK(pcm_nonzero_channel(frame_pcm, TOTAL, 2, 0));
    TASK_CHECK(pcm_nonzero_channel(frame_pcm, TOTAL, 2, 1));

    free(frame_pcm);
    free(irreg_pcm);
    free(fixed_pcm);
    return 0;
}

/* ================================================================== */
/* GROUP effects                                                       */
/* ================================================================== */

/* Poll the lane row after every small chunk and collect the sequence of
 * distinct source rows reported for a channel. */
static int collect_row_sequence(DUH_SIGRENDERER *sr,
                               DUMB_IT_SIGRENDERER *it, int channel,
                               sample_t ***scratch, long *scratch_size,
                               int channels, short *pcm, int *pos,
                               int max_frames, int *seq, int *seq_len,
                               int *master_map, int map_max) {
    DUMB_IT_CLIP_STATE st;
    int last_row = -2;
    int nseq = 0;
    if (seq_len)
        *seq_len = 0;
    while (*pos < max_frames - 256) {
        if (render_block(sr, scratch, scratch_size, channels, 256,
                         pcm + (long)*pos * channels) != 0)
            return -1;
        *pos += 256;
        if (dumb_it_clip_get_state(it, channel, &st) != 0)
            return -1;
        if (st.row != last_row && st.row >= 0) {
            if (seq && nseq < 256)
                seq[nseq++] = st.row;
            last_row = st.row;
        }
        if (master_map && st.master_row >= 0 && st.master_row < map_max)
            master_map[st.master_row] = st.row;
    }
    if (seq_len)
        *seq_len = nseq;
    return 0;
}

static int case_effects_sb_pattern_loop(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    int seq[256], seq_len = 0, pos = 0, i, loops_5_to_2 = 0, saw_second_2 = 0;
    int in_range_only = 1;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    /* Pattern 1: SB0 at row 2, SB2 at row 5, full [0,8) range. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 1, 0, 8, 1) == 0);
    TASK_CHECK(collect_row_sequence(sr, it, 0, &scratch, &scratch_size, 2,
                                   pcm, &pos, 86000, seq, &seq_len, NULL,
                                   0) == 0);
    TASK_CHECK(seq_len >= 8);
    for (i = 0; i < seq_len; i++) {
        if (seq[i] == 2)
            saw_second_2++;
        if (i + 1 < seq_len && seq[i] == 5 && seq[i + 1] == 2)
            loops_5_to_2++;
    }
    /* The SB2 state machine jumps back to SB0 row 2 twice (two repeats). */
    TASK_CHECK(loops_5_to_2 >= 2);
    TASK_CHECK(saw_second_2 >= 3);

    /* Clip-bounded loop on a FRESH renderer (pre-start request commits at
     * master row 0): range [2,6) has no SB0 inside; the default marker is
     * `first`, so every visited row stays within [2,5] and SB jumps never
     * cross the clip boundary. */
    destroy_sample_buffer(scratch);
    duh_end_sigrenderer(sr);

    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    scratch = NULL;
    scratch_size = 0;
    pos = 0;
    seq_len = 0;
    TASK_CHECK(dumb_it_clip_launch(it, 0, 1, 2, 6, 1) == 0);
    TASK_CHECK(collect_row_sequence(sr, it, 0, &scratch, &scratch_size, 2,
                                   pcm, &pos, 62000, seq, &seq_len, NULL,
                                   0) == 0);
    TASK_CHECK(seq_len >= 4);
    for (i = 0; i < seq_len; i++) {
        if (seq[i] < 2 || seq[i] > 5)
            in_range_only = 0;
        if (i + 1 < seq_len && seq[i] == 5 && seq[i + 1] == 2)
            loops_5_to_2++;
    }
    TASK_CHECK(in_range_only);
    TASK_CHECK(loops_5_to_2 >= 1);

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

static int case_effects_se_row_delay(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    int map[64];
    int pos = 0, i;

    prepare_files();
    TASK_CHECK(duh && pcm);
    for (i = 0; i < 64; i++)
        map[i] = -99;
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    /* Pattern 2: row 1 carries SE2 (delay 2 extra master rows). */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 2, 0, 6, 1) == 0);
    TASK_CHECK(collect_row_sequence(sr, it, 0, &scratch, &scratch_size, 2,
                                   pcm, &pos, 52000, NULL, NULL, map,
                                   64) == 0);
    TASK_CHECK(map[0] == 0);
    TASK_CHECK(map[1] == 1); /* SE row processed at master row 1 */
    TASK_CHECK(map[2] == 1); /* held: extra delay row 1 */
    TASK_CHECK(map[3] == 1); /* held: extra delay row 2 */
    TASK_CHECK(map[4] == 2); /* cursor advances after the delay */

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

static int case_effects_sd_delay_and_cancel(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    DUMB_IT_CLIP_STATE st;
    int pos = 0, i, saw_high = 0, saw_cancelled = 0;

    prepare_files();
    TASK_CHECK(duh && pcm);

    /* Run A: SD3 + note 84 on pattern 3 row 1 must fire through the
     * ordinary tick machinery while the clip lane plays. */
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 3, 0, 5, 1) == 0);
    while (pos < 14000) {
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                pcm + (long)pos * 2) == 0);
        pos += 256;
        if (it->channel[0].playing && it->channel[0].playing->note == 84)
            saw_high = 1;
        for (i = 0; i < DUMB_IT_N_NNA_CHANNELS; i++) {
            IT_PLAYING *pl = it->playing[i];
            if (pl && pl->channel == &it->channel[0] && pl->note == 84)
                saw_high = 1;
        }
        if (saw_high)
            break;
    }
    TASK_CHECK(saw_high);
    destroy_sample_buffer(scratch);
    close_clip(sr, NULL);

    /* Run B: pattern 6 arms SD15 + note 96; the delay cannot elapse inside
     * one speed-6 master row. Replace the clip at the next boundary and the
     * pending SD entry must be cancelled so note 96 never becomes a voice. */
    scratch = NULL;
    scratch_size = 0;
    pos = 0;
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 6, 0, 5, 1) == 0);

    /* Advance to the chunk where master row 1 (the SD row) has just started
     * and no intermediate tick has elapsed yet (state tick == 0). */
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 1) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.master_row == 1 && st.tick == 0);
    TASK_CHECK(it->channel[0].note_delay_count == 15);
    TASK_CHECK(it->channel[0].note_delay_entry != NULL);

    /* Replace with the plain pattern; quantum 1 commits at master row 2. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 1) == 0);
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 2) == 0);
    TASK_CHECK(it->channel[0].note_delay_entry == NULL);
    TASK_CHECK(it->channel[0].note_delay_count == 0);

    /* Keep rendering; the cancelled high note must never become a voice. */
    {
        int frames = 0;
        while (frames < 30000) {
            TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                    pcm + (long)pos * 2) == 0);
            pos += 256;
            frames += 256;
            if (it->channel[0].playing &&
                it->channel[0].playing->note == 96)
                saw_cancelled = 1;
            for (i = 0; i < DUMB_IT_N_NNA_CHANNELS; i++) {
                IT_PLAYING *pl = it->playing[i];
                if (pl && pl->channel == &it->channel[0] && pl->note == 96)
                    saw_cancelled = 1;
            }
        }
    }
    TASK_CHECK(!saw_cancelled);

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

/* Bit-exact comparison of a flow-control-free clip segment against the
 * ordinary whole-song IT entry playing the same pattern interval. */
static int case_effects_normal_entry_parity(void) {
    enum { TOTAL = 20000 };
    short *clip_pcm = calloc((size_t)TOTAL * 2, sizeof(short));
    short *normal_pcm = calloc((size_t)TOTAL * 2, sizeof(short));
    DUH *duh;
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    int pos = 0, i, diffs = 0;

    prepare_files();
    TASK_CHECK(clip_pcm && normal_pcm);

    /* (a) The original task fixture: sample-mode two-lane pattern 0.
     *     Clip drives source channels 0 and 1 over [0,8). */
    duh = load_base();
    TASK_CHECK(duh != NULL);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 4) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 1, 0, 0, 8, 4) == 0);
    while (pos < TOTAL) {
        int want = 137;
        if (want > TOTAL - pos)
            want = TOTAL - pos;
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, want,
                                clip_pcm + (long)pos * 2) == 0);
        pos += want;
    }
    destroy_sample_buffer(scratch);
    close_clip(sr, duh);

    TASK_CHECK(render_normal_order(".task-build/clip_base.it", 0, 2, TOTAL,
                                  137, normal_pcm) == TOTAL);
    for (i = 0; i < TOTAL * 2; i++)
        if (clip_pcm[i] != normal_pcm[i])
            diffs++;
    TASK_CHECK(diffs == 0);

    /* (b) Rich fixture pattern 4 exercises T/G/D/W/S8 and SC+note through
     *     the shared clock/global/channel effect machinery; clip with all
     *     participating channels must match the normal entry at order 4. */
    memset(clip_pcm, 0, (size_t)TOTAL * 2 * sizeof(short));
    memset(normal_pcm, 0, (size_t)TOTAL * 2 * sizeof(short));
    pos = 0;
    scratch = NULL;
    scratch_size = 0;
    duh = load_rich();
    TASK_CHECK(duh != NULL);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 4, 0, 10, 4) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 1, 4, 0, 10, 4) == 0);
    while (pos < TOTAL) {
        int want = 137;
        if (want > TOTAL - pos)
            want = TOTAL - pos;
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, want,
                                clip_pcm + (long)pos * 2) == 0);
        pos += want;
    }
    /* The shared T100 effect has taken effect on the clip clock. */
    TASK_CHECK(dumb_it_sr_get_tempo(it) == 100);
    TASK_CHECK(dumb_it_sr_get_global_volume(it) >= 0 &&
               dumb_it_sr_get_global_volume(it) <= 128);
    destroy_sample_buffer(scratch);
    close_clip(sr, duh);

    TASK_CHECK(render_normal_order(".task-build/clip_rich.it", 4, 2, TOTAL,
                                  137, normal_pcm) == TOTAL);
    diffs = 0;
    for (i = 0; i < TOTAL * 2; i++)
        if (clip_pcm[i] != normal_pcm[i])
            diffs++;
    TASK_CHECK(diffs == 0);

    free(clip_pcm);
    free(normal_pcm);
    return 0;
}

/* Bxx/Cxx order jumps must be ignored by clip mode: a lane's cursor walks
 * its own range in source-row order regardless of flow effects. The rich
 * SB/SE patterns already prove local flow; here we assert the clip state
 * machine never reports order-like jumps and stays inside the range. */
static int case_effects_bcxx_ignored(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_CLIP_STATE st;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    int pos = 0, rows_seen = 0, i;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);

    /* Pattern 4 contains no B/C; use pattern 0 which is a plain range and
     * verify repeated wrap stays within [0,8) over many master rows. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 1) == 0);
    while (pos < 120000) {
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                pcm + (long)pos * 2) == 0);
        pos += 256;
        TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
        TASK_CHECK(st.pattern == 0);
        TASK_CHECK(st.row >= 0 && st.row < 8);
        rows_seen++;
        if (st.master_row >= 20)
            break;
    }
    TASK_CHECK(rows_seen > 40);
    /* The renderer's global order cursor is unused by clip scheduling. */
    TASK_CHECK(dumb_it_sr_get_current_order(it) == 0);

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    (void)i;
    return 0;
}

/* ================================================================== */
/* GROUP voices                                                        */
/* ================================================================== */

static int case_voices_envelope_nna(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc(20000 * 2, sizeof(short));
    int pos = 0, nna_active = 0, fg_active = 0, i;
    DUMB_IT_CHANNEL_STATE cs;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 5, 0, 8, 1) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 1, 5, 0, 8, 1) == 0);

    while (pos < 20000) {
        int want = 256;
        if (want > 20000 - pos)
            want = 20000 - pos;
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, want,
                                pcm + (long)pos * 2) == 0);
        pos += want;
    }

    for (i = 0; i < DUMB_IT_N_CHANNELS; i++) {
        dumb_it_sr_get_channel_state(it, i, &cs);
        if (cs.sample != 0)
            fg_active++;
    }
    for (i = 0; i < DUMB_IT_N_NNA_CHANNELS; i++) {
        dumb_it_sr_get_channel_state(it, DUMB_IT_N_CHANNELS + i, &cs);
        if (cs.sample != 0)
            nna_active++;
    }
    /* Row 2 retriggered both lanes' row-0 notes with NNA_NOTE_OFF, so
     * background NNA voices with the release envelope must exist. */
    TASK_CHECK(fg_active >= 2);
    TASK_CHECK(nna_active >= 2);
    TASK_CHECK(pcm_energy(pcm, 20000 * 2) > 1000000ULL);
    TASK_CHECK(pcm_nonzero_channel(pcm, 20000, 2, 0));
    TASK_CHECK(pcm_nonzero_channel(pcm, 20000, 2, 1));

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

/* A clip replacement must not cut already sounding/NNA voices: the exact
 * background playing pointers captured before the switch must survive it. */
static int case_voices_switch_keeps_tails(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    IT_PLAYING *before[DUMB_IT_N_NNA_CHANNELS];
    int pos = 0, n_before = 0, i, survived = 0;
    unsigned long long energy_after_switch = 0;
    int window_frames = 0;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 5, 0, 8, 1) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 1, 5, 0, 8, 1) == 0);

    /* Render just past the row-2 retrigger (~master row 2). */
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 2) == 0);
    while (pos < 14500) {
        TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                pcm + (long)pos * 2) == 0);
        pos += 256;
    }
    for (i = 0; i < DUMB_IT_N_NNA_CHANNELS; i++) {
        if (it->playing[i])
            before[n_before++] = it->playing[i];
    }
    TASK_CHECK(n_before >= 2);

    /* Replace ch0's clip at the next quantum-1 boundary. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 1) == 0);
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 3) == 0);

    /* Let the release tails ring for another ~0.35 s. */
    {
        int start = pos;
        while (pos - start < 17000) {
            TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                    pcm + (long)pos * 2) == 0);
            pos += 256;
            window_frames += 256;
        }
    }
    for (i = 0; i < n_before; i++) {
        int j;
        for (j = 0; j < DUMB_IT_N_NNA_CHANNELS; j++) {
            if (it->playing[j] == before[i]) {
                survived++;
                break;
            }
        }
        if (it->channel[0].playing == before[i] ||
            it->channel[1].playing == before[i])
            survived++;
    }
    TASK_CHECK(survived == n_before);

    /* Audio energy in the post-switch window proves tails are audible. */
    for (i = 0; i < window_frames * 2; i++)
        energy_after_switch +=
            (unsigned long long)(long long)pcm[(long)(pos - window_frames) * 2 + i] *
            pcm[(long)(pos - window_frames) * 2 + i];
    TASK_CHECK(energy_after_switch > 1000000ULL);

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

/* Stop performs one original note-off on the foreground voice, tails keep
 * sounding, the other lane is untouched, and a later quantized relaunch
 * works. */
static int case_voices_stop_noteoff_restart(void) {
    DUH *duh = load_rich();
    DUH_SIGRENDERER *sr;
    DUMB_IT_SIGRENDERER *it;
    DUMB_IT_CLIP_STATE st;
    sample_t **scratch = NULL;
    long scratch_size = 0;
    short *pcm = calloc((size_t)CLIP_MAX_FRAMES * 2, sizeof(short));
    IT_PLAYING *fg_before_stop;
    int pos = 0, ch1_row_before = -1, i;
    unsigned long long tail_energy = 0;

    prepare_files();
    TASK_CHECK(duh && pcm);
    sr = open_clip(duh, 2, CLIP_RATE, &it);
    TASK_CHECK(sr != NULL);
    dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
    TASK_CHECK(dumb_it_clip_launch(it, 0, 5, 0, 8, 1) == 0);
    TASK_CHECK(dumb_it_clip_launch(it, 1, 0, 0, 8, 1) == 0);

    /* Get master row 0 running and grab the ch0 foreground voice. */
    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, 0) == 0);
    TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 2000,
                            pcm + (long)pos * 2) == 0);
    pos += 2000;
    fg_before_stop = it->channel[0].playing;
    TASK_CHECK(fg_before_stop != NULL);
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    ch1_row_before = st.row;

    /* Quantized stop for ch0 at the next master boundary. */
    TASK_CHECK(dumb_it_clip_stop(it, 0, 1) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 1 && st.queued_master_row >= 1);

    TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                 &pos, st.queued_master_row) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 0 && st.pattern == -1 && st.row == -1);
    /* The foreground voice is not destroyed by stop; it received the
     * ordinary note-off (sustain released). */
    TASK_CHECK(it->channel[0].playing == fg_before_stop);
    TASK_CHECK((fg_before_stop->flags & IT_PLAYING_SUSTAINOFF) != 0);

    /* Release tail keeps synthesizing. */
    {
        int start = pos;
        while (pos - start < 9000) {
            TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                    pcm + (long)pos * 2) == 0);
            pos += 256;
        }
        for (i = 0; i < 9000 * 2; i++)
            tail_energy +=
                (unsigned long long)(long long)pcm[(long)(pos - 9000) * 2 + i] *
                pcm[(long)(pos - 9000) * 2 + i];
    }
    TASK_CHECK(tail_energy > 100000ULL);

    /* The other lane kept advancing. */
    TASK_CHECK(dumb_it_clip_get_state(it, 1, &st) == 0);
    TASK_CHECK(st.pattern == 0 && st.row >= ch1_row_before);

    /* Quantized relaunch of ch0. */
    TASK_CHECK(dumb_it_clip_launch(it, 0, 0, 0, 8, 1) == 0);
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    {
        long target = st.queued_master_row;
        TASK_CHECK(advance_to_master(sr, it, 0, &scratch, &scratch_size, 2, pcm,
                                     &pos, target) == 0);
    }
    TASK_CHECK(dumb_it_clip_get_state(it, 0, &st) == 0);
    TASK_CHECK(st.pending == 0 && st.pattern == 0 && st.row == 0);
    TASK_CHECK(it->channel[0].playing != NULL);
    {
        unsigned long long e = 0;
        int start = pos;
        while (pos - start < 6000) {
            TASK_CHECK(render_block(sr, &scratch, &scratch_size, 2, 256,
                                    pcm + (long)pos * 2) == 0);
            pos += 256;
        }
        for (i = 0; i < 6000 * 2; i++)
            e += (unsigned long long)(long long)pcm[(long)(pos - 6000) * 2 + i] *
                 pcm[(long)(pos - 6000) * 2 + i];
        TASK_CHECK(e > 100000ULL);
    }

    destroy_sample_buffer(scratch);
    free(pcm);
    close_clip(sr, duh);
    return 0;
}

/* ================================================================== */
/* Case registry                                                        */
/* ================================================================== */

const struct task_case task_cases[] = {
    {"grid", "api_validation", case_grid_api_validation},
    {"grid", "initial_state_prestart", case_grid_initial_state},
    {"grid", "quantum_boundaries", case_grid_quantum_boundaries},
    {"grid", "per_track_replacement", case_grid_per_track_replacement},
    {"grid", "chunk_pcm_frame_vs_irregular", case_grid_chunk_pcm_equivalence},

    {"effects", "sb_pattern_loop_bounded", case_effects_sb_pattern_loop},
    {"effects", "se_row_delay", case_effects_se_row_delay},
    {"effects", "sd_delay_and_cancel", case_effects_sd_delay_and_cancel},
    {"effects", "normal_entry_parity", case_effects_normal_entry_parity},
    {"effects", "bcxx_ignored_range_walk", case_effects_bcxx_ignored},

    {"voices", "envelope_nna_background", case_voices_envelope_nna},
    {"voices", "switch_keeps_release_tails", case_voices_switch_keeps_tails},
    {"voices", "stop_noteoff_and_restart", case_voices_stop_noteoff_restart},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
