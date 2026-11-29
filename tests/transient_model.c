/*
 ** tests/transient_model.c
 **
 ** Independent integer model of the transient detector, stereo window
 ** synchronisation and pre-echo threshold control, plus the recorder that
 ** consumes the TASK_TRANSIENT_TEST observation hooks.
 */
#include "transient_model.h"

#include <string.h>

#include "block_switch.h"     /* layout of BLOCK_SWITCHING_CONTROL (types only) */
#include "psy_data.h"

/* ------------------------------------------------------------------ */
/* Explicit integer primitives.                                       */
/* ------------------------------------------------------------------ */

int32_t tm_norm_l(int32_t value)
{
    uint32_t v;
    int n = 0;

    /* The encoder's portable norm_l complements negatives before scanning
       for the highest set bit, so -1 / MIN_32 both report "no shift". */
    if (value < 0)
        value = ~value;
    if (value == 0)
        return 31;

    v = (uint32_t)value;
    while (v < (uint32_t)0x40000000u) {
        v <<= 1;
        ++n;
    }
    return n;
}

int32_t tm_l_mpy_ls(int32_t value, int16_t factor)
{
    uint16_t lo = (uint16_t)(uint32_t)value;
    int16_t  hi = (int16_t)((uint32_t)value >> 16);
    int64_t  out;

    out = ((int64_t)lo * (int64_t)factor) >> 15;
    /* The upper product is truncated to 32 bits before being added. */
    out += (int64_t)((uint32_t)((int64_t)hi * (int64_t)factor) << 1);
    return (int32_t)out;
}

int32_t tm_fixmul(int32_t a, int32_t b)
{
    int64_t p = ((int64_t)a * (int64_t)b) >> 32;
    return (int32_t)((uint32_t)p << 1);
}

/* ------------------------------------------------------------------ */
/* Detector model.                                                    */
/* ------------------------------------------------------------------ */

static const int16_t suggested_grouping[TM_WINDOWS][MAX_NO_OF_GROUPS] = {
    {1, 3, 3, 1}, {1, 1, 3, 3}, {2, 1, 3, 2}, {3, 1, 3, 1},
    {3, 1, 1, 3}, {3, 2, 1, 2}, {3, 3, 1, 1}, {3, 3, 1, 1}
};

int32_t tm_detector_ratio(int32_t bit_rate, int channels)
{
    /* Mono switches to the sharper ratio above 24 kb/s, stereo above
       channels*16 kb/s.  This is the documented selection rule only. */
    if ((channels == 1 && bit_rate > 24000) ||
        (channels > 1 && bit_rate > channels * 16000))
        return TM_RATIO_HIGH_Q31;
    return TM_RATIO_LOW_Q31;
}

void tm_detector_init(TM_DETECTOR *d, int32_t bit_rate, int channels)
{
    memset(d, 0, sizeof(*d));
    d->inv_attack_ratio = tm_detector_ratio(bit_rate, channels);
}

static void tm_subwindow_energy(TM_DETECTOR *d, const int16_t *time_signal,
                                int channel_increment)
{
    int32_t s0 = d->iir_states[0];
    int32_t s1 = d->iir_states[1];
    int tidx = 0;
    int w, i;

    for (w = 0; w < TM_WINDOWS; ++w) {
        int64_t unfiltered = 0;
        int64_t filtered = 0;

        for (i = 0; i < TM_WINDOW_LEN; ++i) {
            int32_t sample = (int32_t)time_signal[tidx];
            int32_t u, a2, a3, out, f;

            tidx += channel_increment;

            /* Documented high-pass recurrence, first-order term scaled by
               hiPassCoeff[1] then the delayed state subtracted. */
            u  = tm_l_mpy_ls(TM_HP_COEFF1, (int16_t)sample);
            a2 = tm_fixmul(TM_HP_COEFF0, s1);
            a3 = (int32_t)((uint32_t)u - (uint32_t)s0);
            out = (int32_t)((uint32_t)a3 - (uint32_t)a2);

            s0 = u;
            s1 = out;

            f = out >> 16;                    /* extract_h */

            /* >> ENERGY_SHIFT truncates, matching the encoder's add. */
            unfiltered += (int32_t)(((int64_t)sample * sample) >> TM_ENERGY_SHIFT);
            filtered   += (int32_t)(((int64_t)f * f) >> TM_ENERGY_SHIFT);
        }

        d->window_nrg[1][w]  = (int32_t)unfiltered;
        d->window_nrg_f[1][w] = (int32_t)filtered;
    }

    d->iir_states[0] = s0;
    d->iir_states[1] = s1;
}

void tm_detector_frame(TM_DETECTOR *d, const int16_t *time_signal,
                       int channel_increment, int32_t sample_rate)
{
    int32_t en_max, en_m1;
    int i, w;

    for (i = 0; i < TM_WINDOWS; ++i)
        d->group_len[i] = 0;

    /* Search the stored (previous) filtered energies for the largest value. */
    d->max_window_nrg = 0;
    for (i = 0; i < TM_WINDOWS; ++i)
        if (d->window_nrg[1][i] > d->max_window_nrg)
            d->max_window_nrg = d->window_nrg[1][i];

    d->attack_index = d->last_attack_index;          /* report last frame's hit */
    d->no_of_groups = MAX_NO_OF_GROUPS;
    for (i = 0; i < MAX_NO_OF_GROUPS; ++i)
        d->group_len[i] = suggested_grouping[d->attack_index][i];

    if (sample_rate >= 16000) {
        for (w = 0; w < TM_WINDOWS; ++w) {
            d->window_nrg[0][w]   = d->window_nrg[1][w];
            d->window_nrg_f[0][w] = d->window_nrg_f[1][w];
        }

        tm_subwindow_energy(d, time_signal, channel_increment);

        d->attack = 0;
        en_max = 0;
        en_m1 = d->window_nrg_f[0][TM_WINDOWS - 1];

        for (w = 0; w < TM_WINDOWS; ++w) {
            int32_t as = tm_norm_l(d->acc_window_nrg);
            int32_t es = tm_norm_l(en_m1);
            int32_t ws = tm_norm_l(d->window_nrg_f[1][w]);
            int32_t acc_t = d->acc_window_nrg << as;
            int32_t m1_t  = en_m1 << es;
            int32_t f_t   = d->window_nrg_f[1][w] << ws;

            /* 0.7*acc + 0.3*previous, each product shifted back. */
            d->acc_window_nrg = (int32_t)(
                (uint32_t)(tm_fixmul(TM_ONE_MINUS_ACC_Q31, acc_t) >> as) +
                (uint32_t)(tm_fixmul(TM_ACC_FAC_Q31, m1_t) >> es));

            if ((tm_fixmul(f_t, d->inv_attack_ratio) >> ws) >
                d->acc_window_nrg) {
                d->attack = 1;
                d->last_attack_index = (int16_t)w;
            }

            en_m1 = d->window_nrg_f[1][w];
            if (en_m1 > en_max)
                en_max = en_m1;
        }

        if (en_max < TM_MIN_ATTACK_NRG)
            d->attack = 0;
    } else {
        /* Below 16 kHz the encoder always uses short windows. */
        d->attack = 1;
    }

    /* Carry an attack that began in the final sub-window over the border. */
    if (!d->attack && d->last_attack) {
        if (d->attack_index == TM_WINDOWS - 1)
            d->attack = 1;
        d->last_attack = 0;
    } else {
        d->last_attack = d->attack;
    }

    d->window_sequence = d->next_window_sequence;
    d->next_window_sequence = d->attack ? SHORT_WINDOW : LONG_WINDOW;

    /* Long -> START -> SHORT ... and the STOP bridge back to LONG. */
    if (d->next_window_sequence == SHORT_WINDOW) {
        if (d->window_sequence == LONG_WINDOW)
            d->window_sequence = START_WINDOW;
        if (d->window_sequence == STOP_WINDOW) {
            d->window_sequence = SHORT_WINDOW;
            d->no_of_groups = 3;
            d->group_len[0] = 3;
            d->group_len[1] = 3;
            d->group_len[2] = 2;
        }
    }

    if (d->next_window_sequence == LONG_WINDOW) {
        if (d->window_sequence == SHORT_WINDOW)
            d->next_window_sequence = STOP_WINDOW;
    }
}

static const int16_t sync_table[4][4] = {
    {LONG_WINDOW, START_WINDOW, SHORT_WINDOW, STOP_WINDOW},
    {START_WINDOW, START_WINDOW, SHORT_WINDOW, SHORT_WINDOW},
    {SHORT_WINDOW, SHORT_WINDOW, SHORT_WINDOW, SHORT_WINDOW},
    {STOP_WINDOW, SHORT_WINDOW, SHORT_WINDOW, STOP_WINDOW}
};

void tm_detector_sync(TM_DETECTOR *left, TM_DETECTOR *right, int channels)
{
    int i;

    if (channels == 1) {
        if (left->window_sequence != SHORT_WINDOW) {
            left->no_of_groups = 1;
            left->group_len[0] = 1;
            for (i = 1; i < TM_WINDOWS; ++i)
                left->group_len[i] = 0;
        }
        return;
    }

    {
        int16_t patched = LONG_WINDOW;
        patched = sync_table[patched][left->window_sequence];
        patched = sync_table[patched][right->window_sequence];
        left->window_sequence = patched;
        right->window_sequence = patched;

        if (patched != SHORT_WINDOW) {
            left->no_of_groups = 1;
            right->no_of_groups = 1;
            left->group_len[0] = 1;
            right->group_len[0] = 1;
            for (i = 1; i < TM_WINDOWS; ++i) {
                left->group_len[i] = 0;
                right->group_len[i] = 0;
            }
        } else if (left->max_window_nrg > right->max_window_nrg) {
            /* Left channel wins; its grouping is copied onto the right. */
            right->no_of_groups = left->no_of_groups;
            for (i = 0; i < TM_WINDOWS; ++i)
                right->group_len[i] = left->group_len[i];
        } else {
            left->no_of_groups = right->no_of_groups;
            for (i = 0; i < TM_WINDOWS; ++i)
                left->group_len[i] = right->group_len[i];
        }
    }
}

int tm_grouping_mask(const int16_t *group_len, int no_of_groups)
{
    int mask = 0;
    int grp, j;

    for (grp = 0; grp < no_of_groups; ++grp) {
        mask <<= 1;
        for (j = 1; j < group_len[grp]; ++j) {
            mask <<= 1;
            mask |= 1;
        }
    }
    return mask;
}

/* ------------------------------------------------------------------ */
/* Pre-echo threshold model.                                           */
/* ------------------------------------------------------------------ */
void tm_preecho(int32_t *history, int32_t num_pb,
                int16_t min_remaining_factor,
                int32_t *raw, int32_t mdct_scale, int32_t mdct_scale_nm1)
{
    int32_t scaling = (mdct_scale - mdct_scale_nm1) << 1;
    int32_t i;

    if (scaling > 0) {
        /* Current spectrum is coarser: rescale the saved raw history down. */
        for (i = 0; i < num_pb; ++i) {
            int32_t limit = history[i] >> (scaling - 1);
            int32_t floor_v = tm_l_mpy_ls(raw[i], min_remaining_factor);
            int32_t raw_v = raw[i];

            history[i] = raw_v;                    /* save unclamped input */
            if (raw_v > limit)
                raw_v = limit;
            if (floor_v > raw_v)
                raw_v = floor_v;
            raw[i] = raw_v;
        }
    } else {
        int32_t sh = -scaling;
        for (i = 0; i < num_pb; ++i) {
            int32_t limit = history[i] << 1;
            int32_t floor_v = tm_l_mpy_ls(raw[i], min_remaining_factor);
            int32_t raw_v = raw[i];

            history[i] = raw_v;
            if ((raw_v >> sh) > limit)
                raw_v = limit << sh;
            if (floor_v > raw_v)
                raw_v = floor_v;
            raw[i] = raw_v;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Observation recorder.                                               */
/* ------------------------------------------------------------------ */
static TM_DET_RECORD  g_det[TM_MAX_DET_RECORDS];
static TM_SYNC_RECORD g_sync[TM_MAX_DET_RECORDS];
static TM_PE_RECORD   g_pe[TM_MAX_PE_RECORDS];
static int g_det_count, g_sync_count, g_pe_count;
static int g_frame = -1;
static int g_ctx_ch, g_ctx_ws;

void tm_obs_reset(void)
{
    g_det_count = g_sync_count = g_pe_count = 0;
    g_frame = -1;
    g_ctx_ch = 0;
    g_ctx_ws = 0;
}

void task_obs_frame_begin(void)          { ++g_frame; }
void task_obs_context(int ch, int ws)    { g_ctx_ch = ch; g_ctx_ws = ws; }

static void tm_fill_det(const BLOCK_SWITCHING_CONTROL *c, int frame, int ch,
                        TM_DET_RECORD *r)
{
    int i;
    memset(r, 0, sizeof(*r));
    r->frame = frame;
    r->channel = ch;
    r->windows = TM_WINDOWS;
    r->window_sequence = c->windowSequence;
    r->next_window_sequence = c->nextwindowSequence;
    r->attack = c->attack;
    r->last_attack = c->lastattack;
    r->attack_index = c->attackIndex;
    r->last_attack_index = c->lastAttackIndex;
    r->no_of_groups = c->noOfGroups;
    for (i = 0; i < TM_WINDOWS; ++i) {
        r->group_len[i] = c->groupLen[i];
        r->window_nrg[i] = c->windowNrg[1][i];
        r->window_nrg_f[i] = c->windowNrgF[1][i];
    }
    r->iir_states[0] = c->iirStates[0];
    r->iir_states[1] = c->iirStates[1];
    r->acc_window_nrg = c->accWindowNrg;
    r->max_window_nrg = c->maxWindowNrg;
}

void task_obs_detector(const void *control, int channels)
{
    (void)channels;
    if (g_det_count >= TM_MAX_DET_RECORDS)
        return;
    tm_fill_det((const BLOCK_SWITCHING_CONTROL *)control, g_frame, g_ctx_ch,
                &g_det[g_det_count++]);
}

void task_obs_detector_sync(const void *left, const void *right, int channels)
{
    const BLOCK_SWITCHING_CONTROL *l = (const BLOCK_SWITCHING_CONTROL *)left;
    const BLOCK_SWITCHING_CONTROL *r = (const BLOCK_SWITCHING_CONTROL *)right;
    TM_SYNC_RECORD *rec;
    int i;

    if (g_sync_count >= TM_MAX_DET_RECORDS)
        return;
    rec = &g_sync[g_sync_count++];
    memset(rec, 0, sizeof(*rec));
    rec->frame = g_frame;
    rec->channels = channels;
    rec->window_sequence = l->windowSequence;
    rec->no_of_groups[0] = l->noOfGroups;
    rec->no_of_groups[1] = r->noOfGroups;
    for (i = 0; i < TM_WINDOWS; ++i) {
        rec->group_len[0][i] = l->groupLen[i];
        rec->group_len[1][i] = r->groupLen[i];
    }
}

static TM_PE_RECORD *tm_pe_begin(int stage, const int32_t *thresholds,
                                 const int32_t *history, int num_pb,
                                 int mdct_scale, int mdct_scale_nm1,
                                 int min_remaining)
{
    TM_PE_RECORD *rec;
    int i, n;

    if (g_pe_count >= TM_MAX_PE_RECORDS)
        return NULL;
    rec = &g_pe[g_pe_count++];
    memset(rec, 0, sizeof(*rec));
    rec->frame = g_frame;
    rec->channel = g_ctx_ch;
    rec->stage = stage;
    rec->window_sequence = (int16_t)g_ctx_ws;
    rec->mdct_scale = mdct_scale;
    rec->mdct_scale_nm1 = mdct_scale_nm1;
    rec->min_pb_scale = min_remaining;
    rec->num_pb = num_pb;
    rec->completed = 0;

    n = num_pb < TM_MAX_BANDS ? num_pb : TM_MAX_BANDS;
    for (i = 0; i < n; ++i) {
        rec->threshold_before[i] = thresholds[i];
        rec->history_before[i] = history[i];
    }
    return rec;
}

void task_obs_preecho_enter(const void *thresholds, const void *history,
                            int num_pb, int mdct_scale, int mdct_scale_nm1,
                            int min_remaining)
{
    tm_pe_begin(0, (const int32_t *)thresholds, (const int32_t *)history,
                num_pb, mdct_scale, mdct_scale_nm1, min_remaining);
}

void task_obs_preecho_leave(const void *thresholds, const void *history,
                            int num_pb, int mdct_scale, int mdct_scale_nm1,
                            int min_remaining)
{
    TM_PE_RECORD *rec;
    const int32_t *thr = (const int32_t *)thresholds;
    const int32_t *hist = (const int32_t *)history;
    int i, n;

    (void)mdct_scale;
    (void)mdct_scale_nm1;
    (void)min_remaining;

    if (g_pe_count == 0)
        return;
    rec = &g_pe[g_pe_count - 1];
    n = num_pb < TM_MAX_BANDS ? num_pb : TM_MAX_BANDS;
    for (i = 0; i < n; ++i) {
        rec->threshold_after[i] = thr[i];
        rec->history_after[i] = hist[i];
    }
    rec->completed = 1;
}

void task_obs_preecho_clear(int stage, const void *thresholds,
                            const void *history, int num_pb,
                            int mdct_scale, int mdct_scale_nm1)
{
    TM_PE_RECORD *rec = tm_pe_begin(stage, (const int32_t *)thresholds,
                                    (const int32_t *)history, num_pb,
                                    mdct_scale, mdct_scale_nm1, 0);
    const int32_t *thr = (const int32_t *)thresholds;
    const int32_t *hist = (const int32_t *)history;
    int i, n;

    if (!rec)
        return;
    n = num_pb < TM_MAX_BANDS ? num_pb : TM_MAX_BANDS;
    for (i = 0; i < n; ++i) {
        rec->threshold_after[i] = thr[i];
        rec->history_after[i] = hist[i];
    }
    rec->completed = 1;
}

int tm_obs_det_count(void) { return g_det_count; }
const TM_DET_RECORD *tm_obs_det(int index)
{
    return (index >= 0 && index < g_det_count) ? &g_det[index] : NULL;
}
int tm_obs_sync_count(void) { return g_sync_count; }
const TM_SYNC_RECORD *tm_obs_sync(int index)
{
    return (index >= 0 && index < g_sync_count) ? &g_sync[index] : NULL;
}
int tm_obs_pe_count(void) { return g_pe_count; }
const TM_PE_RECORD *tm_obs_pe(int index)
{
    return (index >= 0 && index < g_pe_count) ? &g_pe[index] : NULL;
}
