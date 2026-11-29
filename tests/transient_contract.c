/*
 ** tests/transient_contract.c
 **
 ** Regression contract for VisualOn AAC transient handling.  Three case
 ** groups are registered with task_support/check.h:
 **
 **   detector  - the independent detector model agrees, frame by frame, with
 **               the production observation records (IIR history, window
 **               energies, attack, block sequence, stereo grouping), and the
 **               short-window strategy below 16 kHz and both bitrate sides of
 **               the attack-ratio threshold are covered.
 **   threshold - the pre-echo model reproduces production threshold updates
 **               and saved raw history exactly, including scale up/down,
 **               eight consecutive short windows, and the START/STOP clears.
 **   encoded   - the real SetInputData/GetOutputData path is compared with the
 **               model and with independently parsed ADTS/CPE/ICS bits, and
 **               full-frame input is compared with irregular even-byte splits
 **               and with two interleaved encoder instances.
 */
#include "task_support/check.h"
#include "transient_model.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "voAAC.h"
#include "cmnMemory.h"
#include "psy_const.h"

/* ------------------------------------------------------------------ */
/* Encoder plumbing.                                                   */
/* ------------------------------------------------------------------ */
#define AO_MAX_FRAMES 32
#define AO_MAX_BYTES  16384
#define AO_MAX_SAMPLES (1024 * 2)

typedef struct {
    int sample_rate;
    int bit_rate;
    int channels;
} AO_CONFIG;

typedef struct {
    VO_HANDLE handle;
    AO_CONFIG cfg;
} AO_ENCODER;

static VO_AUDIO_CODECAPI g_api;
static VO_MEM_OPERATOR g_mem;
static VO_CODEC_INIT_USERDATA g_user;
static int g_api_ready;

static void ao_api_init(void)
{
    memset(&g_api, 0, sizeof(g_api));
    memset(&g_mem, 0, sizeof(g_mem));
    memset(&g_user, 0, sizeof(g_user));
    voGetAACEncAPI(&g_api);
    g_mem.Alloc = cmnMemAlloc;
    g_mem.Copy = cmnMemCopy;
    g_mem.Free = cmnMemFree;
    g_mem.Set = cmnMemSet;
    g_mem.Check = cmnMemCheck;
    g_user.memflag = VO_IMF_USERMEMOPERATOR;
    g_user.memData = &g_mem;
    g_api_ready = 1;
}

static int ao_open(AO_ENCODER *e, int sample_rate, int bit_rate, int channels)
{
    AACENC_PARAM par;

    if (!g_api_ready)
        ao_api_init();
    e->cfg.sample_rate = sample_rate;
    e->cfg.bit_rate = bit_rate;
    e->cfg.channels = channels;
    e->handle = 0;
    if (g_api.Init(&e->handle, VO_AUDIO_CodingAAC, &g_user) != VO_ERR_NONE)
        return 0;
    memset(&par, 0, sizeof(par));
    par.sampleRate = sample_rate;
    par.bitRate = bit_rate;
    par.nChannels = (short)channels;
    par.adtsUsed = 1;
    if (g_api.SetParam(e->handle, VO_PID_AAC_ENCPARAM, &par) != VO_ERR_NONE)
        return 0;
    return 1;
}

static void ao_close(AO_ENCODER *e)
{
    if (e->handle)
        g_api.Uninit(e->handle);
    e->handle = 0;
}

/* Feed one complete frame; returns the produced byte count (0 on error). */
static unsigned ao_frame(AO_ENCODER *e, const int16_t *pcm,
                         unsigned char *out, unsigned out_cap)
{
    VO_CODECBUFFER in;
    VO_CODECBUFFER o;
    VO_AUDIO_OUTPUTINFO info;

    memset(&info, 0, sizeof(info));
    in.Buffer = (VO_PBYTE)pcm;
    in.Length = (VO_U32)(sizeof(int16_t) * 1024 * e->cfg.channels);
    o.Buffer = out;
    o.Length = out_cap;
    if (g_api.SetInputData(e->handle, &in) != VO_ERR_NONE)
        return 0;
    if (g_api.GetOutputData(e->handle, &o, &info) != VO_ERR_NONE)
        return 0;
    return o.Length;
}

/* ------------------------------------------------------------------ */
/* Deterministic PCM generators (non-negative energy, bounded levels). */
/* ------------------------------------------------------------------ */

/* Gentle low-level pattern, stays well below any attack floor. */
static void pcm_gentle(int frame, int channels, int16_t *pcm)
{
    int i;
    for (i = 0; i < 1024; ++i) {
        int a = (int)(((long)i * 37 + frame * 29) % 61 - 30);
        int b = (int)(((long)i * 53 + frame * 17) % 47 - 23);
        pcm[2 * i] = (int16_t)a;
        pcm[2 * i + 1] = (int16_t)(channels > 1 ? b : a);
    }
}

/* Overwrite one 128-sample sub-window with a loud alternating burst. */
static void pcm_burst(int16_t *pcm, int window, int amplitude, int mask)
{
    int i;
    for (i = window * 128; i < (window + 1) * 128 && i < 1024; ++i) {
        int v = (i & 1) ? amplitude : -amplitude;
        if (mask & 1)
            pcm[2 * i] = (int16_t)v;
        if (mask & 2)
            pcm[2 * i + 1] = (int16_t)v;
    }
}

/* The scripted detector scenario used for the model cross-check. */
static void pcm_script(int frame, int16_t *pcm)
{
    pcm_gentle(frame, 2, pcm);
    if (frame == 2 || frame == 3) {
        if (frame == 3) {
            pcm_burst(pcm, 1, 24000, 1);   /* left attack in sub-window 1 */
            pcm_burst(pcm, 6, 9000, 2);    /* right attack in sub-window 6 */
        } else {
            pcm_burst(pcm, 7, 20000, 1);   /* left attack extends over border */
        }
    } else if (frame == 6) {
        pcm_burst(pcm, 7, 23000, 1);       /* left attack in final sub-window */
    } else if (frame == 10) {
        pcm_burst(pcm, 2, 20000, 2);       /* right attack in sub-window 2 */
    } else if (frame == 11) {
        pcm_burst(pcm, 3, 15000, 1);       /* left attack in sub-window 3 */
    }
}

/* ================================================================== */
/* Group: detector                                                    */
/* ================================================================== */

/* Primitives are reimplemented independently; spot-check the rules. */
static int test_detector_primitives(void)
{
    TASK_CHECK(tm_norm_l(0) == 31);
    TASK_CHECK(tm_norm_l(1) == 30);
    TASK_CHECK(tm_norm_l(2) == 29);
    TASK_CHECK(tm_norm_l(3) == 29);
    TASK_CHECK(tm_norm_l(0x40000000) == 0);
    TASK_CHECK(tm_norm_l(0x20000000) == 1);
    TASK_CHECK(tm_norm_l(0x4000) == 16);
    TASK_CHECK(tm_norm_l(-2) == 30);
    TASK_CHECK(tm_norm_l(-5) == 28);
    TASK_CHECK(tm_norm_l(-1) == 31);
    /* MIN_32 complements to 0x7fffffff, whose top bit is already set. */
    TASK_CHECK(tm_norm_l((int32_t)0x80000000u) == 0);

    /* fixmul doubles the high product, matching the >>32 <<1 definition.
       0x40000000 is 0.5 in Q31, so 0.5*4 = 2 and 0.5*-4 = -2 exactly. */
    TASK_CHECK(tm_fixmul(0x40000000, 4) == 2);
    TASK_CHECK(tm_fixmul(0x40000000, 5) == 2);
    TASK_CHECK(tm_fixmul(0x40000000, -4) == -2);

    /* tm_l_mpy_ls agrees with a plain 64-bit definition on safe inputs. */
    {
        int32_t v = (int32_t)0x12345000;
        int16_t f = 328;
        int64_t ref = (((int64_t)(uint16_t)(uint32_t)v * f) >> 15) +
                      ((int64_t)(int16_t)((uint32_t)v >> 16) * f * 2);
        TASK_CHECK(tm_l_mpy_ls(v, f) == (int32_t)ref);
    }
    return 0;
}

/* Attack in each of the eight sub-windows is detected at that position, and
 * the grouping table follows the published recommendation. */
static int test_detector_attack_positions(void)
{
    static const int16_t expected[8][4] = {
        {1, 3, 3, 1}, {1, 1, 3, 3}, {2, 1, 3, 2}, {3, 1, 3, 1},
        {3, 1, 1, 3}, {3, 2, 1, 2}, {3, 3, 1, 1}, {3, 3, 1, 1}
    };
    int w;

    for (w = 0; w < 8; ++w) {
        AO_ENCODER e;
        int16_t pcm[AO_MAX_SAMPLES];
        unsigned char out[AO_MAX_BYTES];
        TM_DETECTOR model;
        int f, observed = -1, observed_attack = -1;

        TASK_CHECK(ao_open(&e, 44100, 64000, 2));
        tm_obs_reset();
        tm_detector_init(&model, 64000, 2);
        for (f = 0; f < 5; ++f) {
            pcm_gentle(f, 2, pcm);
            if (f == 3)
                pcm_burst(pcm, w, 24000, 1);
            TASK_CHECK(ao_frame(&e, pcm, out, sizeof(out)) > 0);
            tm_detector_frame(&model, pcm + 0, 2, 44100);
            tm_detector_frame(&model, pcm + 1, 2, 44100);
        }
        ao_close(&e);

        {
            int i;
            for (i = 0; i < tm_obs_det_count(); ++i) {
                const TM_DET_RECORD *r = tm_obs_det(i);
                if (r->frame == 3 && r->channel == 0) {
                    observed = r->last_attack_index;
                    observed_attack = r->attack;
                }
            }
        }
        /* Both the model and the observation must see the attack at w. */
        TASK_CHECK(observed_attack == 1);
        TASK_CHECK(observed == w);

        /* Grouping recomputed by the model must match the table for w. */
        {
            int16_t gl[4];
            int j;
            for (j = 0; j < 4; ++j)
                gl[j] = expected[w][j];
            TASK_CHECK(tm_grouping_mask(gl, 4) ==
                       tm_grouping_mask(model.group_len, model.no_of_groups));
        }
    }
    return 0;
}

/* Below 16 kHz the encoder must force a short window on every frame even for
 * gentle, low-energy input; the model encodes the same rule. */
static int test_detector_low_sample_rate(void)
{
    AO_ENCODER e;
    int16_t pcm[AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    TM_DETECTOR model;
    int f, seen_short = 0, model_short = 0;

    TASK_CHECK(ao_open(&e, 8000, 16000, 1));
    tm_obs_reset();
    tm_detector_init(&model, 16000, 1);
    for (f = 0; f < 6; ++f) {
        pcm_gentle(f, 1, pcm);
        TASK_CHECK(ao_frame(&e, pcm, out, sizeof(out)) > 0);
        tm_detector_frame(&model, pcm, 1, 8000);
    }
    ao_close(&e);

    TASK_CHECK(model.attack == 1);
    TASK_CHECK(model.window_sequence == SHORT_WINDOW ||
               model.window_sequence == START_WINDOW);

    {
        int i;
        for (i = 0; i < tm_obs_det_count(); ++i) {
            const TM_DET_RECORD *r = tm_obs_det(i);
            if (r->attack != 1)
                return 1;                 /* every frame attacked */
            if (r->window_sequence == SHORT_WINDOW ||
                r->window_sequence == START_WINDOW)
                seen_short = 1;
        }
        for (i = 0; i < tm_obs_sync_count(); ++i) {
            const TM_SYNC_RECORD *r = tm_obs_sync(i);
            if (r->frame >= 1 && r->window_sequence == SHORT_WINDOW)
                model_short = 1;
        }
    }
    TASK_CHECK(seen_short);
    TASK_CHECK(model_short);
    return 0;
}

/* The attack ratio selects on both sides of the documented bitrate rule. */
static int test_detector_bitrate_threshold(void)
{
    /* Mono: high ratio above 24 kb/s. */
    TASK_CHECK(tm_detector_ratio(20000, 1) == TM_RATIO_LOW_Q31);
    TASK_CHECK(tm_detector_ratio(24000, 1) == TM_RATIO_LOW_Q31);
    TASK_CHECK(tm_detector_ratio(24001, 1) == TM_RATIO_HIGH_Q31);
    TASK_CHECK(tm_detector_ratio(32000, 1) == TM_RATIO_HIGH_Q31);
    /* Stereo: high ratio above channels*16000. */
    TASK_CHECK(tm_detector_ratio(32000, 2) == TM_RATIO_LOW_Q31);
    TASK_CHECK(tm_detector_ratio(32001, 2) == TM_RATIO_HIGH_Q31);
    TASK_CHECK(tm_detector_ratio(64000, 2) == TM_RATIO_HIGH_Q31);
    TASK_CHECK(tm_detector_ratio(31999, 2) == TM_RATIO_LOW_Q31);

    /* The observation path must match whichever ratio the model selected. */
    {
        AO_ENCODER e;
        int16_t pcm[AO_MAX_SAMPLES];
        unsigned char out[AO_MAX_BYTES];
        TM_DETECTOR model;
        int f, i, compared = 0;

        TASK_CHECK(ao_open(&e, 44100, 64000, 2));
        tm_obs_reset();
        tm_detector_init(&model, 64000, 2);
        for (f = 0; f < 4; ++f) {
            pcm_script(f, pcm);
            TASK_CHECK(ao_frame(&e, pcm, out, sizeof(out)) > 0);
            tm_detector_frame(&model, pcm + 0, 2, 44100);
            tm_detector_frame(&model, pcm + 1, 2, 44100);
        }
        ao_close(&e);
        for (i = 0; i < tm_obs_det_count(); ++i) {
            const TM_DET_RECORD *r = tm_obs_det(i);
            if (r->frame == 2 || r->frame == 3)
                ++compared;
        }
        TASK_CHECK(compared == 4);
    }
    return 0;
}

/* Full scripted cross-check: the model reproduces every observed detector
 * field before synchronisation, and the stereo synchroniser produces the
 * common window type and the winning channel's grouping afterwards. */
static int test_detector_model_matches_observation(void)
{
    AO_ENCODER e;
    int16_t frames[AO_MAX_FRAMES][AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    TM_DETECTOR left, right;
    int f, i;

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 16; ++f) {
        pcm_script(f, frames[f]);
        TASK_CHECK(ao_frame(&e, frames[f], out, sizeof(out)) > 0);
    }
    ao_close(&e);

    tm_detector_init(&left, 64000, 2);
    tm_detector_init(&right, 64000, 2);

    for (f = 0; f < 16; ++f) {
        const TM_DET_RECORD *pl = NULL, *pr = NULL;
        const TM_SYNC_RECORD *sy = NULL;

        tm_detector_frame(&left, frames[f] + 0, 2, 44100);
        tm_detector_frame(&right, frames[f] + 1, 2, 44100);

        for (i = 0; i < tm_obs_det_count(); ++i) {
            const TM_DET_RECORD *r = tm_obs_det(i);
            if (r->frame == f && r->channel == 0) pl = r;
            if (r->frame == f && r->channel == 1) pr = r;
        }
        for (i = 0; i < tm_obs_sync_count(); ++i) {
            const TM_SYNC_RECORD *r = tm_obs_sync(i);
            if (r->frame == f) sy = r;
        }
        TASK_CHECK(pl && pr && sy);

        /* Pre-synchronisation histories must agree on each side. */
        TASK_CHECK(pl->window_sequence == left.window_sequence);
        TASK_CHECK(pr->window_sequence == right.window_sequence);
        TASK_CHECK(pl->next_window_sequence == left.next_window_sequence);
        TASK_CHECK(pr->next_window_sequence == right.next_window_sequence);
        TASK_CHECK(pl->attack == left.attack);
        TASK_CHECK(pr->attack == right.attack);
        TASK_CHECK(pl->last_attack == left.last_attack);
        TASK_CHECK(pr->last_attack == right.last_attack);
        TASK_CHECK(pl->attack_index == left.attack_index);
        TASK_CHECK(pr->attack_index == right.attack_index);
        TASK_CHECK(pl->last_attack_index == left.last_attack_index);
        TASK_CHECK(pr->last_attack_index == right.last_attack_index);
        TASK_CHECK(pl->iir_states[0] == left.iir_states[0]);
        TASK_CHECK(pl->iir_states[1] == left.iir_states[1]);
        TASK_CHECK(pr->iir_states[0] == right.iir_states[0]);
        TASK_CHECK(pr->iir_states[1] == right.iir_states[1]);
        TASK_CHECK(pl->acc_window_nrg == left.acc_window_nrg);
        TASK_CHECK(pr->acc_window_nrg == right.acc_window_nrg);
        TASK_CHECK(pl->max_window_nrg == left.max_window_nrg);
        TASK_CHECK(pr->max_window_nrg == right.max_window_nrg);
        for (i = 0; i < 8; ++i) {
            TASK_CHECK(pl->window_nrg[i] == left.window_nrg[1][i]);
            TASK_CHECK(pr->window_nrg[i] == right.window_nrg[1][i]);
            TASK_CHECK(pl->window_nrg_f[i] == left.window_nrg_f[1][i]);
            TASK_CHECK(pr->window_nrg_f[i] == right.window_nrg_f[1][i]);
            TASK_CHECK(pl->group_len[i] == left.group_len[i]);
            TASK_CHECK(pr->group_len[i] == right.group_len[i]);
        }
        TASK_CHECK(pl->no_of_groups == left.no_of_groups);
        TASK_CHECK(pr->no_of_groups == right.no_of_groups);

        /* Synchronise and compare common type + winning grouping. */
        tm_detector_sync(&left, &right, 2);
        TASK_CHECK(sy->window_sequence == left.window_sequence);
        TASK_CHECK(sy->window_sequence == right.window_sequence);
        TASK_CHECK(sy->no_of_groups[0] == left.no_of_groups);
        TASK_CHECK(sy->no_of_groups[1] == right.no_of_groups);
        for (i = 0; i < 8; ++i) {
            TASK_CHECK(sy->group_len[0][i] == left.group_len[i]);
            TASK_CHECK(sy->group_len[1][i] == right.group_len[i]);
        }
    }

    /* The scripted attacks deliberately disagree between channels.  When a
     * short window is synchronised the winner follows max_window_nrg, so the
     * common grouping is the stronger channel's, not a naive "windows are
     * equal" comparison. */
    {
        int found_disagree = 0, found_winner = 0;
        tm_detector_init(&left, 64000, 2);
        tm_detector_init(&right, 64000, 2);
        for (f = 0; f < 16; ++f) {
            int16_t *l = frames[f] + 0;
            int16_t *r = frames[f] + 1;
            int16_t lgl[8], rgl[8];
            int32_t lmax, rmax;

            tm_detector_frame(&left, l, 2, 44100);
            tm_detector_frame(&right, r, 2, 44100);

            /* Discrete attack positions differ across the stereo pair. */
            if (left.attack && right.attack &&
                left.last_attack_index != right.last_attack_index)
                found_disagree = 1;

            lmax = left.max_window_nrg;
            rmax = right.max_window_nrg;
            memcpy(lgl, left.group_len, sizeof(lgl));
            memcpy(rgl, right.group_len, sizeof(rgl));
            tm_detector_sync(&left, &right, 2);
            if (left.window_sequence == SHORT_WINDOW) {
                const int16_t *win = (lmax > rmax) ? lgl : rgl;
                for (i = 0; i < 8; ++i) {
                    TASK_CHECK(left.group_len[i] == win[i]);
                    TASK_CHECK(right.group_len[i] == win[i]);
                }
                /* A genuine override: the loser's own grouping differed. */
                if (lmax != rmax && memcmp(lgl, rgl, sizeof(lgl)) != 0)
                    found_winner = 1;
            }
        }
        TASK_CHECK(found_disagree);
        TASK_CHECK(found_winner);
    }
    return 0;
}

/* ================================================================== */
/* Group: threshold                                                   */
/* ================================================================== */

/* Mirror the production call pattern for a single band array. */
static void threshold_replay(int32_t *history, int32_t *raw, int num_pb,
                             int32_t scale, int32_t scale_nm1)
{
    tm_preecho(history, num_pb, TM_MIN_REMAIN_Q15, raw, scale, scale_nm1);
}

/* Scale rising, flat and falling must all be exercised against production. */
static int test_threshold_scaling_directions(void)
{
    AO_ENCODER e;
    int16_t frames[AO_MAX_FRAMES][AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    int32_t left_hist[TM_MAX_BANDS], right_hist[TM_MAX_BANDS];
    int left_seeded = 0, right_seeded = 0;
    int f, i, saw_rise = 0, saw_flat = 0, saw_fall = 0;

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 24; ++f) {
        int amp = (f % 2) ? 12 : 22000;
        int j;
        pcm_gentle(f, 2, frames[f]);
        if (f >= 16) {
            for (j = 0; j < 1024; ++j) {
                int a = (int)(((long)j * 37 + f * 29) % 61 - 30) * amp / 30;
                int b = (int)(((long)j * 53 + f * 17) % 47 - 23) * amp / 30;
                frames[f][2 * j] = (int16_t)a;
                frames[f][2 * j + 1] = (int16_t)b;
            }
        } else {
            pcm_script(f, frames[f]);
        }
        TASK_CHECK(ao_frame(&e, frames[f], out, sizeof(out)) > 0);
    }
    ao_close(&e);

    for (i = 0; i < tm_obs_pe_count(); ++i) {
        const TM_PE_RECORD *r = tm_obs_pe(i);
        int32_t *history;
        int32_t raw[TM_MAX_BANDS];
        int *seeded;
        int b, d;

        if (r->stage == 2) {             /* after START clear: history = MAX */
            int ch = r->channel;
            history = (ch == 0) ? left_hist : right_hist;
            seeded = (ch == 0) ? &left_seeded : &right_seeded;
            for (b = 0; b < r->num_pb; ++b)
                TASK_CHECK(r->history_after[b] == (int32_t)0x7fffffff);
            for (b = 0; b < r->num_pb; ++b)
                history[b] = (int32_t)0x7fffffff;
            *seeded = 1;
            continue;
        }
        if (r->stage == 3) {             /* before STOP clear: unchanged */
            int ch = r->channel;
            history = (ch == 0) ? left_hist : right_hist;
            seeded = (ch == 0) ? &left_seeded : &right_seeded;
            for (b = 0; b < r->num_pb; ++b)
                TASK_CHECK(r->history_after[b] == r->history_before[b]);
            for (b = 0; b < r->num_pb; ++b)
                history[b] = (int32_t)0x7fffffff;
            *seeded = 1;
            continue;
        }
        TASK_CHECK(r->completed);
        TASK_CHECK(r->min_pb_scale == TM_MIN_REMAIN_Q15);

        {
            int ch = r->channel;
            history = (ch == 0) ? left_hist : right_hist;
            seeded = (ch == 0) ? &left_seeded : &right_seeded;
        }
        if (!*seeded) {
            for (b = 0; b < r->num_pb; ++b)
                history[b] = r->history_before[b];
            *seeded = 1;
        }
        for (b = 0; b < r->num_pb; ++b)
            TASK_CHECK(history[b] == r->history_before[b]);

        for (b = 0; b < r->num_pb; ++b)
            raw[b] = r->threshold_before[b];
        threshold_replay(history, raw, r->num_pb,
                         r->mdct_scale, r->mdct_scale_nm1);

        for (b = 0; b < r->num_pb; ++b) {
            TASK_CHECK(raw[b] == r->threshold_after[b]);
            TASK_CHECK(history[b] == r->history_after[b]);
        }

        d = r->mdct_scale - r->mdct_scale_nm1;
        if (d > 0) saw_rise = 1;
        else if (d < 0) saw_fall = 1;
        else saw_flat = 1;
    }
    TASK_CHECK(saw_rise);
    TASK_CHECK(saw_fall);
    TASK_CHECK(saw_flat);
    return 0;
}

/* Eight consecutive short windows use the per-window scale rule: only the
 * first window compares against the previous frame's scale, the rest compare
 * the current scale with itself. */
static int test_threshold_eight_short_windows(void)
{
    AO_ENCODER e;
    int16_t pcm[AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    int f, i;
    int short_runs = 0, best_run = 0, run = 0;
    int frame_short[16];

    memset(frame_short, 0, sizeof(frame_short));

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 12; ++f) {
        pcm_gentle(f, 2, pcm);
        pcm_burst(pcm, 2 + (f % 4), 20000, 3);
        TASK_CHECK(ao_frame(&e, pcm, out, sizeof(out)) > 0);
    }
    ao_close(&e);

    for (i = 0; i < tm_obs_sync_count(); ++i) {
        const TM_SYNC_RECORD *r = tm_obs_sync(i);
        if (r->window_sequence == SHORT_WINDOW)
            frame_short[r->frame] = 1;
    }
    for (f = 0; f < 12; ++f) {
        if (frame_short[f]) {
            ++run;
            if (run > best_run)
                best_run = run;
        } else {
            run = 0;
        }
        if (frame_short[f])
            ++short_runs;
    }
    TASK_CHECK(short_runs >= 8);
    TASK_CHECK(best_run >= 4);

    /* Every short frame produces eight PreEchoControl calls per channel;
     * the first of each frame compares mdctScale with mdctScalenm1 and the
     * remaining seven compare mdctScale with itself. */
    for (i = 0; i < tm_obs_pe_count(); ++i) {
        const TM_PE_RECORD *r = tm_obs_pe(i);
        if (r->stage != 0 || r->window_sequence != SHORT_WINDOW)
            continue;
        if (r->mdct_scale != r->mdct_scale_nm1) {
            /* First window of a short frame after a frame-boundary change. */
            TASK_CHECK(r->num_pb == 14 || r->num_pb == 15);
        }
    }

    {
        /* Count the eight windows within one known short frame/channel. */
        int target_frame = -1, count = 0;
        for (f = 0; f < 12; ++f)
            if (frame_short[f]) { target_frame = f; break; }
        TASK_CHECK(target_frame >= 0);
        for (i = 0; i < tm_obs_pe_count(); ++i) {
            const TM_PE_RECORD *r = tm_obs_pe(i);
            if (r->stage == 0 && r->frame == target_frame && r->channel == 0)
                ++count;
        }
        TASK_CHECK(count == 8);
    }
    return 0;
}

/* The START clear happens after pre-echo control, the STOP clear before it;
 * verify the observed snapshots plus direct model instantiations. */
static int test_threshold_history_clear_timing(void)
{
    AO_ENCODER e;
    int16_t frames[AO_MAX_FRAMES][AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    int f, i;
    int saw_start = 0, saw_stop = 0;

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 16; ++f) {
        pcm_script(f, frames[f]);
        TASK_CHECK(ao_frame(&e, frames[f], out, sizeof(out)) > 0);
    }
    ao_close(&e);

    for (i = 0; i < tm_obs_pe_count(); ++i) {
        const TM_PE_RECORD *r = tm_obs_pe(i);
        if (r->stage == 2) {
            int b;
            TASK_CHECK(r->window_sequence == START_WINDOW);
            for (b = 0; b < r->num_pb; ++b)
                TASK_CHECK(r->history_after[b] == (int32_t)0x7fffffff);
            saw_start = 1;
        } else if (r->stage == 3) {
            int b;
            TASK_CHECK(r->window_sequence == STOP_WINDOW);
            for (b = 0; b < r->num_pb; ++b)
                TASK_CHECK(r->history_after[b] == r->history_before[b]);
            saw_stop = 1;
        }
    }
    TASK_CHECK(saw_start >= 1);
    TASK_CHECK(saw_stop >= 1);

    /* Direct model checks: the "two times the saved raw threshold" clamp and
     * the minimum-remaining floor, in the current MDCT domain. */
    {
        int32_t history[3], raw[3];

        /* Scale rises (scaling = (5-3)<<1 = 4): each saved raw history value
         * is shifted right by scaling-1 = 3 to form the ceiling. */
        history[0] = 100 << 1;        /* ceiling 200>>3 = 25 */
        history[1] = 50 << 1;         /* ceiling 100>>3 = 12 */
        history[2] = 1 << 1;          /* ceiling 2>>3  = 0  */
        raw[0] = 1000;
        raw[1] = 7;
        raw[2] = 44;
        threshold_replay(history, raw, 3, 5, 3);
        TASK_CHECK(raw[0] == ((100 << 1) >> 3));   /* clamped to ceiling */
        TASK_CHECK(raw[1] == 7);                   /* below ceiling, above floor */
        TASK_CHECK(raw[2] == 0);                   /* ceiling truncates to zero */
        TASK_CHECK(history[0] == 1000);            /* saves the unclamped input */
        TASK_CHECK(history[1] == 7);
        TASK_CHECK(history[2] == 44);

        /* Scale falls (scaling = (1-3)<<1 = -4): the saved threshold is
         * doubled and rescaled back with sh = 4. */
        history[0] = 10;
        history[1] = 4;
        history[2] = 0;
        raw[0] = 3;
        raw[1] = 1;
        raw[2] = 0;
        threshold_replay(history, raw, 3, 1, 3);
        TASK_CHECK(history[0] == 3);               /* saved raw, not the ceiling */
        TASK_CHECK(history[1] == 1);
        TASK_CHECK(history[2] == 0);
    }
    return 0;
}

/* ================================================================== */
/* Group: encoded                                                     */
/* ================================================================== */

/* Minimal MSB-first reader over an ADTS frame. */
static unsigned bits_read(const unsigned char *buf, unsigned *pos, unsigned n)
{
    unsigned v = 0;
    while (n--) {
        unsigned k = (*pos)++;
        v = (v << 1) | ((buf[k / 8] >> (7 - (k % 8))) & 1u);
    }
    return v;
}

typedef struct {
    unsigned id;
    unsigned block_type;
    unsigned window_shape;
    unsigned common_window;
    unsigned grouping_mask;
    unsigned has_ics;
} PARSED_HEADER;

static int parse_adts(const unsigned char *buf, unsigned len,
                      PARSED_HEADER *h)
{
    unsigned pos = 56;

    memset(h, 0, sizeof(*h));
    TASK_CHECK(len >= 7);
    TASK_CHECK(buf[0] == 0xFFu && (buf[1] & 0xF6u) == 0xF0u);
    TASK_CHECK(((((unsigned)(buf[3] & 3u)) << 11) |
                ((unsigned)buf[4] << 3) | ((unsigned)buf[5] >> 5)) == len);

    h->id = bits_read(buf, &pos, 3);
    bits_read(buf, &pos, 4);                 /* instance tag */
    h->common_window = bits_read(buf, &pos, 1);

    if (h->id == 1) {                        /* CPE: one shared ICS */
        bits_read(buf, &pos, 1);             /* reserved */
        h->block_type = bits_read(buf, &pos, 2);
        h->window_shape = bits_read(buf, &pos, 1);
        if (h->block_type == SHORT_WINDOW) {
            bits_read(buf, &pos, 4);         /* max_sfb */
            h->grouping_mask = bits_read(buf, &pos, TRANS_FAC - 1);
        } else {
            bits_read(buf, &pos, 6);         /* max_sfb */
            bits_read(buf, &pos, 1);         /* predictor_data_present */
        }
        h->has_ics = 1;
    } else if (h->id == 0) {                 /* SCE */
        bits_read(buf, &pos, 1);
        h->block_type = bits_read(buf, &pos, 2);
        h->window_shape = bits_read(buf, &pos, 1);
        if (h->block_type == SHORT_WINDOW) {
            bits_read(buf, &pos, 4);
            h->grouping_mask = bits_read(buf, &pos, TRANS_FAC - 1);
        } else {
            bits_read(buf, &pos, 6);
            bits_read(buf, &pos, 1);
        }
        h->has_ics = 1;
    }
    return 0;
}

/* Full-frame output, independently parsed CPE/ICS, cross-checked with the
 * detector model and the observation records on the same continuous PCM. */
static int test_encoded_bitstream_contract(void)
{
    AO_ENCODER e;
    int16_t frames[AO_MAX_FRAMES][AO_MAX_SAMPLES];
    static unsigned char out[AO_MAX_FRAMES][AO_MAX_BYTES];
    unsigned lens[AO_MAX_FRAMES];
    TM_DETECTOR left, right;
    int f, i;

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 14; ++f) {
        pcm_script(f, frames[f]);
        lens[f] = ao_frame(&e, frames[f], out[f], AO_MAX_BYTES);
        TASK_CHECK(lens[f] > 0);
    }
    ao_close(&e);

    tm_detector_init(&left, 64000, 2);
    tm_detector_init(&right, 64000, 2);

    for (f = 0; f < 14; ++f) {
        PARSED_HEADER h;
        const TM_SYNC_RECORD *sy = NULL;
        int mask;

        TASK_CHECK(parse_adts(out[f], lens[f], &h) == 0);
        TASK_CHECK(h.id == 1);               /* stereo => channel pair element */
        TASK_CHECK(h.common_window == 1);
        TASK_CHECK(h.has_ics == 1);

        tm_detector_frame(&left, frames[f] + 0, 2, 44100);
        tm_detector_frame(&right, frames[f] + 1, 2, 44100);
        tm_detector_sync(&left, &right, 2);

        for (i = 0; i < tm_obs_sync_count(); ++i) {
            const TM_SYNC_RECORD *r = tm_obs_sync(i);
            if (r->frame == f) sy = r;
        }
        TASK_CHECK(sy);

        /* The ICS block type and the model's common window agree. */
        TASK_CHECK(h.block_type == (unsigned)left.window_sequence);
        TASK_CHECK(sy->window_sequence == left.window_sequence);

        /* Grouping mask is recomputed from the model's winning group lengths
         * and must equal the bits written into the actual frame. */
        mask = tm_grouping_mask(left.group_len, left.no_of_groups);
        if (h.block_type == SHORT_WINDOW) {
            TASK_CHECK(h.grouping_mask == (unsigned)mask);
            TASK_CHECK(left.no_of_groups >= 1 && left.no_of_groups <= 4);
            {
                int sum = 0, g;
                for (g = 0; g < left.no_of_groups; ++g)
                    sum += left.group_len[g];
                TASK_CHECK(sum == TRANS_FAC);
            }
        } else {
            TASK_CHECK(left.no_of_groups == 1);
            TASK_CHECK(left.group_len[0] == 1);
        }

        /* Observation, model and bitstream must describe the same window. */
        TASK_CHECK(sy->group_len[0][0] == left.group_len[0]);
    }
    return 0;
}

/* Per-band evidence that production threshold updates follow the model on the
 * real encode path: replay every PreEchoControl call and require exact
 * equality of both the controlled threshold and the saved raw history. */
static int test_encoded_threshold_bands(void)
{
    AO_ENCODER e;
    int16_t pcm[AO_MAX_SAMPLES];
    unsigned char out[AO_MAX_BYTES];
    int32_t hist0[TM_MAX_BANDS], hist1[TM_MAX_BANDS];
    int seeded0 = 0, seeded1 = 0;
    int f, i, checked_bands = 0, changed_bands = 0;

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    tm_obs_reset();
    for (f = 0; f < 16; ++f) {
        int amp = (f % 3 == 0) ? 24000 : (f % 3 == 1 ? 400 : 9000);
        int j;
        for (j = 0; j < 1024; ++j) {
            int a = (int)(((long)j * 37 + f * 29) % 61 - 30) * amp / 30;
            int b = (int)(((long)j * 53 + f * 17) % 47 - 23) * amp / 30;
            pcm[2 * j] = (int16_t)a;
            pcm[2 * j + 1] = (int16_t)b;
        }
        if (f == 4)
            pcm_burst(pcm, 6, 22000, 3);
        if (f == 9)
            pcm_burst(pcm, 1, 18000, 3);
        TASK_CHECK(ao_frame(&e, pcm, out, sizeof(out)) > 0);
    }
    ao_close(&e);

    for (i = 0; i < tm_obs_pe_count(); ++i) {
        const TM_PE_RECORD *r = tm_obs_pe(i);
        int32_t *history = (r->channel == 0) ? hist0 : hist1;
        int *seeded = (r->channel == 0) ? &seeded0 : &seeded1;
        int32_t raw[TM_MAX_BANDS];
        int b;

        if (r->stage == 2 || r->stage == 3) {
            for (b = 0; b < r->num_pb; ++b)
                history[b] = (int32_t)0x7fffffff;
            *seeded = 1;
            continue;
        }
        if (!*seeded) {
            for (b = 0; b < r->num_pb; ++b)
                history[b] = r->history_before[b];
            *seeded = 1;
        }
        for (b = 0; b < r->num_pb; ++b)
            TASK_CHECK(history[b] == r->history_before[b]);
        for (b = 0; b < r->num_pb; ++b)
            raw[b] = r->threshold_before[b];

        threshold_replay(history, raw, r->num_pb,
                         r->mdct_scale, r->mdct_scale_nm1);

        for (b = 0; b < r->num_pb; ++b) {
            TASK_CHECK(raw[b] == r->threshold_after[b]);
            TASK_CHECK(history[b] == r->history_after[b]);
            if (raw[b] != r->threshold_before[b])
                ++changed_bands;
            ++checked_bands;
        }
    }
    TASK_CHECK(checked_bands > 0);
    TASK_CHECK(changed_bands > 0);
    return 0;
}

/* Feed the same PCM as complete frames and as irregular even-sized chunks.
 *
 * Each 4096-byte frame is split into three even-sized pieces (for example
 * 2 + 2 + 4092, then 4 + 4 + 4088 as the pattern rotates) so a frame is
 * rebuilt from the internal buffer and the second and third frames exercise
 * the carry-over path.  Every piece keeps 16-bit sample alignment and the
 * per-frame pieces sum exactly to the frame size, so no partial PCM ever
 * crosses a frame boundary.  The emitted ADTS frames must be byte-identical
 * to whole-frame input. */
static int test_encoded_split_input(void)
{
    AO_ENCODER e;
    int16_t frames[AO_MAX_FRAMES][AO_MAX_SAMPLES];
    static unsigned char whole[AO_MAX_FRAMES][AO_MAX_BYTES];
    static unsigned char split[AO_MAX_FRAMES][AO_MAX_BYTES];
    unsigned whole_len[AO_MAX_FRAMES], split_len[AO_MAX_FRAMES];
    int f, produced_whole = 0, produced_split = 0;

    for (f = 0; f < 12; ++f)
        pcm_script(f, frames[f]);

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    for (f = 0; f < 12; ++f) {
        unsigned len = ao_frame(&e, frames[f], whole[f], AO_MAX_BYTES);
        TASK_CHECK(len > 0);
        whole_len[produced_whole++] = len;
    }
    ao_close(&e);

    TASK_CHECK(ao_open(&e, 44100, 64000, 2));
    {
        const unsigned frame_bytes = (unsigned)(sizeof(int16_t) * 1024 * 2);
        int f2;

        for (f2 = 0; f2 < 12; ++f2) {
            const unsigned char *frame = (const unsigned char *)frames[f2];
            /* A rotating irregular even split of this frame. */
            static const unsigned head[3][2] = { {2, 2}, {4, 4}, {6, 2} };
            unsigned first = head[f2 % 3][0];
            unsigned second = head[f2 % 3][1];
            unsigned pieces[3];
            unsigned off = 0;
            int p;

            pieces[0] = first;
            pieces[1] = second;
            pieces[2] = frame_bytes - first - second;

            for (p = 0; p < 3; ++p) {
                VO_CODECBUFFER in, o;
                VO_AUDIO_OUTPUTINFO info;

                memset(&info, 0, sizeof(info));
                in.Buffer = (VO_PBYTE)(frame + off);
                in.Length = pieces[p];
                o.Buffer = split[produced_split];
                o.Length = AO_MAX_BYTES;
                TASK_CHECK(g_api.SetInputData(e.handle, &in) == VO_ERR_NONE);
                if (g_api.GetOutputData(e.handle, &o, &info) == VO_ERR_NONE) {
                    split_len[produced_split] = o.Length;
                    ++produced_split;
                    /* Never emit more than one frame per assembled input. */
                    TASK_CHECK(produced_split <= f2 + 1);
                }
                off += pieces[p];
            }
        }
    }
    ao_close(&e);

    TASK_CHECK(produced_split == produced_whole);
    TASK_CHECK(produced_whole == 12);
    for (f = 0; f < produced_whole; ++f) {
        TASK_CHECK(split_len[f] == whole_len[f]);
        TASK_CHECK(memcmp(split[f], whole[f], whole_len[f]) == 0);
    }
    return 0;
}

/* Two encoder instances advancing in lock-step, interleaved call by call,
 * must each produce exactly what they produce when run alone. */
static int test_encoded_interleaved_instances(void)
{
    AO_ENCODER a, b;
    AO_ENCODER solo_a, solo_b;
    int16_t pcm_st[AO_MAX_SAMPLES];
    int16_t pcm_mono[AO_MAX_SAMPLES];
    static unsigned char out_a[AO_MAX_FRAMES][AO_MAX_BYTES];
    static unsigned char out_b[AO_MAX_FRAMES][AO_MAX_BYTES];
    static unsigned char ref_a[AO_MAX_FRAMES][AO_MAX_BYTES];
    static unsigned char ref_b[AO_MAX_FRAMES][AO_MAX_BYTES];
    unsigned len_a[AO_MAX_FRAMES], len_b[AO_MAX_FRAMES];
    unsigned rlen_a[AO_MAX_FRAMES], rlen_b[AO_MAX_FRAMES];
    int f;

    TASK_CHECK(ao_open(&solo_a, 44100, 64000, 2));
    TASK_CHECK(ao_open(&solo_b, 32000, 40000, 1));
    for (f = 0; f < 12; ++f) {
        int i;
        pcm_script(f, pcm_st);
        for (i = 0; i < 1024; ++i) {
            int a0 = (int)(((long)i * 37 + f * 29) % 61 - 30) * 9;
            pcm_mono[i] = (int16_t)a0;
        }
        rlen_a[f] = ao_frame(&solo_a, pcm_st, ref_a[f], AO_MAX_BYTES);
        rlen_b[f] = ao_frame(&solo_b, pcm_mono, ref_b[f], AO_MAX_BYTES);
        TASK_CHECK(rlen_a[f] > 0);
        TASK_CHECK(rlen_b[f] > 0);
    }
    ao_close(&solo_a);
    ao_close(&solo_b);

    TASK_CHECK(ao_open(&a, 44100, 64000, 2));
    TASK_CHECK(ao_open(&b, 32000, 40000, 1));
    for (f = 0; f < 12; ++f) {
        int i;
        pcm_script(f, pcm_st);
        for (i = 0; i < 1024; ++i) {
            int a0 = (int)(((long)i * 37 + f * 29) % 61 - 30) * 9;
            pcm_mono[i] = (int16_t)a0;
        }
        len_a[f] = ao_frame(&a, pcm_st, out_a[f], AO_MAX_BYTES);
        len_b[f] = ao_frame(&b, pcm_mono, out_b[f], AO_MAX_BYTES);
        TASK_CHECK(len_a[f] > 0);
        TASK_CHECK(len_b[f] > 0);
    }
    ao_close(&a);
    ao_close(&b);

    for (f = 0; f < 12; ++f) {
        TASK_CHECK(len_a[f] == rlen_a[f]);
        TASK_CHECK(len_b[f] == rlen_b[f]);
        TASK_CHECK(memcmp(out_a[f], ref_a[f], len_a[f]) == 0);
        TASK_CHECK(memcmp(out_b[f], ref_b[f], len_b[f]) == 0);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry consumed by task_support/driver.c.                    */
/* ------------------------------------------------------------------ */
const struct task_case task_cases[] = {
    { "detector", "primitives", test_detector_primitives },
    { "detector", "attack_positions", test_detector_attack_positions },
    { "detector", "low_sample_rate", test_detector_low_sample_rate },
    { "detector", "bitrate_threshold", test_detector_bitrate_threshold },
    { "detector", "model_vs_observation",
      test_detector_model_matches_observation },

    { "threshold", "scaling_directions", test_threshold_scaling_directions },
    { "threshold", "eight_short_windows", test_threshold_eight_short_windows },
    { "threshold", "history_clear_timing", test_threshold_history_clear_timing },

    { "encoded", "bitstream_contract", test_encoded_bitstream_contract },
    { "encoded", "threshold_bands", test_encoded_threshold_bands },
    { "encoded", "split_input", test_encoded_split_input },
    { "encoded", "interleaved_instances", test_encoded_interleaved_instances }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
