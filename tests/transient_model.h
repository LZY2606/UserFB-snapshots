/*
 ** tests/transient_model.h
 **
 ** An independent integer model of VisualOn AAC's transient detector and
 ** pre-echo threshold control, plus the read-only observation recorder that
 ** production builds expose under TASK_TRANSIENT_TEST.
 **
 ** The model never calls the encoder's fixed-point helpers, detector,
 ** synchroniser or threshold routine, and it does not share control flow
 ** with them.  It re-derives everything from the published parameter
 ** meanings using explicit 64-bit / wrapping 32-bit integer rules so the
 ** exact truncation is visible and testable.
 */
#ifndef TRANSIENT_MODEL_H
#define TRANSIENT_MODEL_H

#include <stddef.h>
#include <stdint.h>

#include "psy_const.h"       /* LONG_WINDOW.., TRANS_FAC, MAX_SFB (constants only) */

/* ---- public parameter meanings (values are the documented Q31 / dB data) ---- */
#define TM_ACC_FAC_Q31         ((int32_t)0x26666666) /* 0.3 accumulated-energy factor */
#define TM_ONE_MINUS_ACC_Q31   ((int32_t)0x5999999a) /* 0.7 */
#define TM_RATIO_HIGH_Q31      ((int32_t)0x0ccccccd) /* 0.1  attack ratio, high bitrate */
#define TM_RATIO_LOW_Q31       ((int32_t)0x072b020c) /* 0.056 attack ratio, low bitrate */
#define TM_MIN_ATTACK_NRG      ((int32_t)0x00001e84) /* 1e6 minimum attack energy */
#define TM_MIN_REMAIN_Q15      ((int16_t)0x0148)     /* 0.01 * (1<<15) */
#define TM_ENERGY_SHIFT        7                     /* ENERGY_SHIFT = 8-1 */
#define TM_IIR_LEN             2
/* Q31 high-pass coefficients (-0.5095, 0.7548), table values only. */
#define TM_HP_COEFF0           ((int32_t)0xbec8b439)
#define TM_HP_COEFF1           ((int32_t)0x609d4952)

/* 128-line sub-window granularity, 8 sub-windows per long frame. */
#define TM_WINDOWS   TRANS_FAC
#define TM_WINDOW_LEN FRAME_LEN_SHORT

/* ------------------------------------------------------------------ */
/* Explicit integer primitives (independent reimplementations).        */
/* ------------------------------------------------------------------ */

/* ETSI norm_l as implemented by the portable branch: for a negative input
   the bitwise complement is normalised, and 0 normalises to 31. */
int32_t tm_norm_l(int32_t value);

/* 32x16 -> 32 multiply used by L_mpy_ls: low half * factor >> 15 plus
   (high half * factor) << 1, with the high-half term truncated at 32 bits. */
int32_t tm_l_mpy_ls(int32_t value, int16_t factor);

/* fixmul: (a*b) >> 32, then << 1 with 32-bit wraparound. */
int32_t tm_fixmul(int32_t a, int32_t b);

/* ------------------------------------------------------------------ */
/* Detector model.                                                     */
/* ------------------------------------------------------------------ */
typedef struct {
    int32_t inv_attack_ratio;          /* selected from bitrate/channels */
    int16_t window_sequence;           /* current block type */
    int16_t next_window_sequence;      /* type chosen for the next frame */
    int16_t attack;
    int16_t last_attack;
    int16_t attack_index;              /* argmax of previous energy search */
    int16_t last_attack_index;         /* sub-window of the latest attack */
    int16_t no_of_groups;
    int16_t group_len[TM_WINDOWS];
    int32_t window_nrg[2][TM_WINDOWS];
    int32_t window_nrg_f[2][TM_WINDOWS];
    int32_t iir_states[TM_IIR_LEN];
    int32_t max_window_nrg;
    int32_t acc_window_nrg;
} TM_DETECTOR;

/* Select the attack ratio from the documented bitrate/channel rule. */
int32_t tm_detector_ratio(int32_t bit_rate, int channels);

/* Initialise a fresh detector (equivalent to InitBlockSwitching, but the
   ratio is computed by the model itself). */
void tm_detector_init(TM_DETECTOR *d, int32_t bit_rate, int channels);

/* Advance one frame.  time_signal points at this channel's first sample and
   channel_increment is the interleave stride, exactly like the encoder. */
void tm_detector_frame(TM_DETECTOR *d, const int16_t *time_signal,
                       int channel_increment, int32_t sample_rate);

/* Synchronise a stereo pair in place (common window + winning grouping). */
void tm_detector_sync(TM_DETECTOR *left, TM_DETECTOR *right, int channels);

/* Pack group_len[0..no_of_groups-1] into the 7-bit ICS grouping mask, using
   the same published bit order as the bitstream. */
int tm_grouping_mask(const int16_t *group_len, int no_of_groups);

/* ------------------------------------------------------------------ */
/* Pre-echo threshold model.                                           */
/* ------------------------------------------------------------------ */
/* Replay one PreEchoControl call.
   history[] is the raw-threshold history from the previous call and is
   updated in place to the *unclamped* incoming threshold (the value the
   encoder saves).  raw[] is the threshold before pre-echo control and is
   updated in place to the controlled threshold. */
void tm_preecho(int32_t *history, int32_t num_pb,
                int16_t min_remaining_factor,
                int32_t *raw, int32_t mdct_scale, int32_t mdct_scale_nm1);

/* ------------------------------------------------------------------ */
/* Observation records (filled by production hooks under TASK_TRANSIENT_TEST). */
/* ------------------------------------------------------------------ */
#define TM_MAX_FRAMES        64
#define TM_MAX_DET_RECORDS   (TM_MAX_FRAMES * 2 * 2)
/* Up to 8 short-window calls per channel per frame plus the clear records. */
#define TM_MAX_PE_RECORDS    (TM_MAX_FRAMES * 2 * (TRANS_FAC + 2))
#define TM_MAX_BANDS         MAX_SFB_LONG

typedef struct {
    int frame;
    int channel;
    int windows;                       /* 8 */
    int16_t window_sequence;
    int16_t next_window_sequence;
    int16_t attack;
    int16_t last_attack;
    int16_t attack_index;
    int16_t last_attack_index;
    int16_t no_of_groups;
    int16_t group_len[TM_WINDOWS];
    int32_t iir_states[TM_IIR_LEN];
    int32_t acc_window_nrg;
    int32_t max_window_nrg;
    int32_t window_nrg[TM_WINDOWS];
    int32_t window_nrg_f[TM_WINDOWS];
} TM_DET_RECORD;

typedef struct {
    int frame;
    int channels;
    int16_t window_sequence;           /* common type after synchronisation */
    int16_t no_of_groups[2];
    int16_t group_len[2][TM_WINDOWS];
} TM_SYNC_RECORD;

typedef struct {
    int frame;
    int channel;
    int stage;                         /* 0 call, 2 START clear, 3 STOP clear */
    int16_t window_sequence;
    int32_t mdct_scale;
    int32_t mdct_scale_nm1;
    int min_pb_scale;                  /* minRemainingThresholdFactor from config */
    int num_pb;
    int32_t threshold_before[TM_MAX_BANDS];
    int32_t history_before[TM_MAX_BANDS];
    int32_t threshold_after[TM_MAX_BANDS];
    int32_t history_after[TM_MAX_BANDS];
    int completed;                     /* 1 once the leave hook ran */
} TM_PE_RECORD;

/* Recorder lifecycle and accessors. */
void tm_obs_reset(void);
int tm_obs_det_count(void);
const TM_DET_RECORD *tm_obs_det(int index);
int tm_obs_sync_count(void);
const TM_SYNC_RECORD *tm_obs_sync(int index);
int tm_obs_pe_count(void);
const TM_PE_RECORD *tm_obs_pe(int index);

#endif /* TRANSIENT_MODEL_H */
