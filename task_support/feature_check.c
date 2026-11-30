/*
 * Regression checks for the sndwarp selection (region) mode.
 *
 * Two C-generated inputs are used throughout:
 *   - a constant table (0.5 inside the selection, 5.0 outside)
 *   - a ramp table ((i-1500)*0.001 inside the selection, 9.0 outside)
 * Signal outside the selection endpoints is deliberately large so any
 * leak past the half-open range is visible in the normalized output.
 */

#include <math.h>
#include <string.h>
#include "soundpipe.h"
#include "task_support/check.h"

#define SR 1000
#define NTAB 4000
#define SEL_S 1000
#define SEL_E 3000
#define FLEN 256
#define GRAIN_LEN 100 /* wsize 0.1 at sr 1000 */
#define WININC ((SPFLOAT)(FLEN - 1) / (GRAIN_LEN - 1))

struct fix {
    sp_data *sp;
    sp_ftbl *samp;
    sp_ftbl *win;
    sp_sndwarp *w;
};

static SPFLOAT outA[1024], covA[1024];
static SPFLOAT outB[1024], covB[1024];

static void fix_open(struct fix *f, int ramp)
{
    int i, inside;

    sp_create(&f->sp);
    sp_srand(f->sp, 99);
    f->sp->sr = SR;
    sp_ftbl_create(f->sp, &f->samp, NTAB);
    sp_ftbl_create(f->sp, &f->win, FLEN);
    for (i = 0; i < NTAB; i++) {
        inside = (i >= SEL_S && i < SEL_E);
        if (ramp)
            f->samp->tbl[i] = inside ? (i - 1500) * 0.001f : 9.0f;
        else
            f->samp->tbl[i] = inside ? 0.5f : 5.0f;
    }
    for (i = 0; i < FLEN; i++)
        f->win->tbl[i] = 0.5f - 0.5f * cos(2 * M_PI * i / (FLEN - 1));
    sp_sndwarp_create(&f->w);
    sp_sndwarp_init(f->sp, f->w, f->samp, f->win, 8);
    f->w->wsize = 0.1;
    sp_sndwarp_region_select(f->w, SEL_S, SEL_E);
}

static void fix_close(struct fix *f)
{
    sp_sndwarp_destroy(&f->w);
    sp_ftbl_destroy(&f->win);
    sp_ftbl_destroy(&f->samp);
    sp_destroy(&f->sp);
}

/* same table lookup the renderer uses, on the public window table */
static SPFLOAT win_at(struct fix *f, SPFLOAT phs)
{
    int ph;
    SPFLOAT fr;

    if (phs <= 0) return f->win->tbl[0];
    if (phs >= (SPFLOAT)(FLEN - 1)) return f->win->tbl[FLEN - 1];
    ph = (int)phs;
    fr = phs - ph;
    return f->win->tbl[ph] + fr * (f->win->tbl[ph + 1] - f->win->tbl[ph]);
}

/* window: a lone grain over constant audio must hold the output level
 * steady no matter how the window weight swells or decays */
static int case_window_constant_loudness(void)
{
    struct fix f;
    int i;

    fix_open(&f, 0);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 0, 1500, 1) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 160) == SP_OK);

    TASK_CHECK(covA[0] == 0 && outA[0] == 0); /* window opens at zero */
    for (i = 1; i < GRAIN_LEN - 1; i++) {
        TASK_CHECK(covA[i] > 0);
        TASK_CHECK(fabsf(outA[i] - 0.5f) < 1e-6f);
    }
    for (i = GRAIN_LEN - 1; i < 160; i++) /* window closed, then grain over */
        TASK_CHECK(covA[i] == 0 && outA[i] == 0);

    TASK_CHECK(covA[1] < 0.01f);
    TASK_CHECK(covA[25] < covA[50]);
    TASK_CHECK(covA[50] > 0.95f); /* hann peak */
    TASK_CHECK(covA[75] < covA[50]);
    fix_close(&f);
    return 0;
}

/* window: normalization divides by the actual weight sum, not by the
 * number of live grains */
static int case_window_weight_normalization(void)
{
    struct fix f;
    int i;
    SPFLOAT wA, wB, expect;

    fix_open(&f, 1);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 0, 1700, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 50, 1900, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 160) == SP_OK);

    for (i = 1; i < 50; i++) /* grain A alone on the ramp */
        TASK_CHECK(fabsf(outA[i] - 0.2f) < 1e-6f);

    wA = win_at(&f, 75 * WININC);
    wB = win_at(&f, 25 * WININC);
    expect = (wA * 0.2f + wB * 0.4f) / (wA + wB);
    TASK_CHECK(fabsf(outA[75] - expect) < 1e-4f);
    TASK_CHECK(fabsf(covA[75] - (wA + wB)) < 1e-4f);

    for (i = 100; i < 149; i++) /* grain B alone (window shuts at 149) */
        TASK_CHECK(fabsf(outA[i] - 0.4f) < 1e-6f);
    fix_close(&f);
    return 0;
}

/* transitions: forward, held and reversed grains interleaved on one
 * absolute timeline, launched without disturbing each other */
static int case_transitions_forward_hold_reverse(void)
{
    struct fix f;
    int b;
    SPFLOAT wA, wB, wC, expect;

    fix_open(&f, 1);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 0, 2000, 1) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 30, 1800, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 60, 2200, -2) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 200, 1800, 0) == SP_OK);
    for (b = 0; b < 6; b++)
        TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w,
                                             outA + 50 * b, covA + 50 * b,
                                             50) == SP_OK);

    TASK_CHECK(fabsf(outA[10] - 0.510f) < 1e-6f); /* forward, solo */

    wA = win_at(&f, 45 * WININC); /* forward + held overlap */
    wB = win_at(&f, 15 * WININC);
    expect = (wA * 0.545f + wB * 0.3f) / (wA + wB);
    TASK_CHECK(fabsf(outA[45] - expect) < 1e-4f);
    TASK_CHECK(fabsf(covA[45] - (wA + wB)) < 1e-4f);

    wB = win_at(&f, 80 * WININC); /* held + reversed overlap */
    wC = win_at(&f, 50 * WININC);
    expect = (wB * 0.3f + wC * 0.6f) / (wB + wC);
    TASK_CHECK(fabsf(outA[110] - expect) < 1e-4f);

    TASK_CHECK(fabsf(outA[140] - 0.54f) < 1e-6f); /* reversed, solo */
    TASK_CHECK(fabsf(outA[250] - 0.3f) < 1e-6f);  /* held, solo */
    TASK_CHECK(covA[250] > 0);
    fix_close(&f);
    return 0;
}

/* transitions: interpolation sides that cross out of the half-open
 * selection stay silent, are not normalized at full weight, and never
 * pick up the signal stored outside the endpoints */
static int case_transitions_selection_edges(void)
{
    struct fix f;
    int b;

    fix_open(&f, 0);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 0, 999.6f, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 200, 2999.5f, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 400, 1002, -1) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 600, 2997, 1) == SP_OK);
    for (b = 0; b < 7; b++)
        TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w,
                                             outA + 100 * b, covA + 100 * b,
                                             100) == SP_OK);

    /* straddling the start edge: only the inside side sounds, the 5.0
     * stored just outside the selection must not leak in */
    TASK_CHECK(fabsf(outA[40] - 0.5f) < 1e-6f);
    TASK_CHECK(fabsf(covA[40] - 0.6f * win_at(&f, 40 * WININC)) < 1e-4f);

    /* straddling the end edge: half coverage, still exactly 0.5 */
    TASK_CHECK(fabsf(outA[240] - 0.5f) < 1e-6f);
    TASK_CHECK(fabsf(covA[240] - 0.5f * win_at(&f, 40 * WININC)) < 1e-4f);

    /* reversed grain falls silent exactly when it leaves the selection */
    TASK_CHECK(covA[402] > 0);
    TASK_CHECK(covA[403] == 0 && outA[403] == 0);

    /* forward grain likewise at the end boundary */
    TASK_CHECK(covA[602] > 0);
    TASK_CHECK(covA[603] == 0 && outA[603] == 0);
    fix_close(&f);
    return 0;
}

/* partitioning: one schedule rendered as a single block and as odd-sized
 * blocks must produce identical audio and coverage */
static int case_partitioning_block_invariance(void)
{
    static const int blocks[] = {1, 7, 3, 64, 13, 100, 2, 30, 180};
    struct fix f1, f2;
    int i, off;

    fix_open(&f1, 1);
    fix_open(&f2, 1);
    for (i = 0; i < 2; i++) {
        sp_sndwarp *w = i ? f2.w : f1.w;
        sp_data *sp = i ? f2.sp : f1.sp;
        TASK_CHECK(sp_sndwarp_region_launch(sp, w, 0, 2000, 1) == SP_OK);
        TASK_CHECK(sp_sndwarp_region_launch(sp, w, 137, 2100, -0.5f) == SP_OK);
        TASK_CHECK(sp_sndwarp_region_launch(sp, w, 250, 1900, 0) == SP_OK);
    }

    TASK_CHECK(sp_sndwarp_region_compute(f1.sp, f1.w, outA, covA, 400) == SP_OK);
    off = 0;
    for (i = 0; i < 9; i++) {
        TASK_CHECK(sp_sndwarp_region_compute(f2.sp, f2.w,
                                             outB + off, covB + off,
                                             blocks[i]) == SP_OK);
        off += blocks[i];
    }
    TASK_CHECK(off == 400);

    for (i = 0; i < 400; i++) {
        TASK_CHECK(outA[i] == outB[i]);
        TASK_CHECK(covA[i] == covB[i]);
    }
    fix_close(&f1);
    fix_close(&f2);
    return 0;
}

/* partitioning: launches land on their absolute output sample no matter
 * where the call boundaries fall; the event queue is bounded and never
 * allocates while rendering */
static int case_partitioning_absolute_schedule(void)
{
    struct fix f;
    int i;

    fix_open(&f, 0);

    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 333) == SP_OK);
    TASK_CHECK(covA[0] == 0 && outA[0] == 0);
    TASK_CHECK(covA[332] == 0 && outA[332] == 0); /* nothing scheduled yet */

    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 333, 1500, 1) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 2) == SP_OK);
    TASK_CHECK(covA[0] == 0); /* frame 333: grain starts, window at zero */
    TASK_CHECK(covA[1] > 0);  /* frame 334: grain is running */

    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 65) == SP_OK);
    /* a launch scheduled in the past starts at the next rendered frame */
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 100, 2000, 0) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_compute(f.sp, f.w, outA, covA, 2) == SP_OK);
    TASK_CHECK(covA[1] > 0);
    TASK_CHECK(fabsf(outA[1] - 0.5f) < 1e-6f);

    for (i = 0; i < 128; i++)
        TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 100000 + i,
                                            1500, 1) == SP_OK);
    TASK_CHECK(sp_sndwarp_region_launch(f.sp, f.w, 200000,
                                        1500, 1) == SP_NOT_OK);
    fix_close(&f);
    return 0;
}

const struct task_case task_cases[] = {
    {"window", "constant_loudness", case_window_constant_loudness},
    {"window", "weight_normalization", case_window_weight_normalization},
    {"transitions", "forward_hold_reverse", case_transitions_forward_hold_reverse},
    {"transitions", "selection_edges", case_transitions_selection_edges},
    {"partitioning", "block_invariance", case_partitioning_block_invariance},
    {"partitioning", "absolute_schedule", case_partitioning_absolute_schedule},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
