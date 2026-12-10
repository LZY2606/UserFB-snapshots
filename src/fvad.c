/*
 *  Copyright (c) 2012 The WebRTC project authors. All Rights Reserved.
 *  Copyright (c) 2016 Daniel Pirch.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "../include/fvad.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vad/vad_core.h"
#include "vad/vad_sp.h"

// valid sample rates in kHz
static const int valid_rates[] = { 8, 16, 32, 48 };

// VAD process functions for each valid sample rate
static int (*const process_funcs[])(VadInstT*, const int16_t*, size_t) = {
    WebRtcVad_CalcVad8khz,
    WebRtcVad_CalcVad16khz,
    WebRtcVad_CalcVad32khz,
    WebRtcVad_CalcVad48khz,
};

// valid frame lengths in ms
static const size_t valid_frame_times[] = { 10, 20, 30 };


/*
 * Input level normalization.
 *
 * The WebRTC detector is level sensitive: its features are logarithms of
 * band energies and the GMM models / thresholds are tuned to a fixed input
 * range.  The layer below therefore presents the detector with a signal whose
 * background level is held at a fixed target, independently of microphone
 * gain, sample rate and frame duration.
 *
 * Design properties:
 *
 *  - The floor estimate is purely signal based (a low quantile of recent
 *    10 ms chunk levels).  It never depends on the VAD decision, so there is
 *    no feedback loop that can dead-lock on loud background.
 *  - Levels are measured on fixed 10 ms sub-frames with length-normalized
 *    energy.  For rates above 8 kHz the frame is first band-limited and
 *    decimated to the common 8 kHz representation the detector uses, so the
 *    statistic is identical for 10/20/30 ms frames and for 8/16/32/48 kHz
 *    input.
 *  - The gain is quantized to whole powers of two (integer sample shifts,
 *    i.e. 6 dB steps) and the floor histogram uses exactly the same unit
 *    (floor(log2 RMS)).  A global 2^k scaling of the input shifts every level
 *    bin by k and hence the selected shift by -k; the signal reaching the
 *    core is then the same (modulo identical rounding).  This makes frame
 *    decisions invariant to integer power-of-two gain changes.
 *  - A short fast window plus an upward-jump reset lets the floor follow a
 *    sudden gain increase (e.g. a microphone turned up mid-recording) within
 *    a few hundred milliseconds instead of waiting for the long window to
 *    flush.
 *  - Everything is integer arithmetic with O(frame + bins) work and no
 *    per-frame allocation, so the wrapper overhead stays small.
 */
enum {
    kChunkMs = 10,            // level statistic granularity
    kLevelBins = 48,          // histogram bins for (floor(log2 RMS) + kBinOffset)
    kBinOffset = 8,           // code 0 <=> floor(log2 RMS) == -8
    kWindowChunks = 300,      // long window: 300 * 10 ms = 3 s
    kFastChunks = 32,         // fast window: 320 ms
    kQuantileNum = 20,        // background floor = 20th percentile
    kQuantileDen = 100,
    kJumpBins = 2,            // >= 12 dB sustained rise in the fast window
    kResetCooldown = 50,      // frames between jump-resets (avoids pumping)
    /* Map the estimated background floor to RMS in [2^7, 2^8) ~= 128..256,
     * the level range the detector models were tuned for (also the natural
     * 20th-percentile level of the shipped reference speech clips). */
    kTargetBin = 7,
    kMaxShift = 8,             // +/- 2^8 amplitude (~48 dB)
    kMaxFrameSamples = 48 * 30 // 48 kHz * 30 ms = 1440
};

struct Fvad {
    VadInstT core;
    size_t rate_idx; // index in valid_rates and process_funcs arrays

    /* sliding-window level histogram (bin codes) */
    uint16_t level_hist[kLevelBins];
    uint8_t level_ring[kWindowChunks];
    size_t level_pos;
    size_t level_count;

    /* short window used to detect abrupt upward level jumps */
    uint8_t fast_ring[kFastChunks];
    size_t fast_pos;
    size_t fast_count;

    int floor_bin;      // current background floor, raw floor(log2 RMS); -1 = unknown
    int shift;           // current sample shift applied to the core input
    int reset_cooldown;  // frames remaining before another jump-reset

    /* Rate-independent level proxy: every input rate is downsampled to 8 kHz
     * (the band the detector actually uses) with wrapper-owned state, so the
     * floor statistic does not depend on the input sample rate / bandwidth. */
    int32_t level_ds_state[4];
    WebRtcSpl_State48khzTo8khz level_48_state;
    int16_t level_wb[480]; // 32 -> 16 kHz intermediate (30 ms)
    int16_t level_nb[240]; // 8 kHz proxy frame (10/20/30 ms)

    int16_t scaled[kMaxFrameSamples]; // shifted frame (used only when shift != 0)
};


Fvad *fvad_new(void)
{
    Fvad *inst = (Fvad *)malloc(sizeof *inst);
    if (inst) fvad_reset(inst);
    return inst;
}


void fvad_free(Fvad *inst)
{
    assert(inst);
    free(inst);
}


void fvad_reset(Fvad *inst)
{
    assert(inst);

    int rv = WebRtcVad_InitCore(&inst->core);
    assert(rv == 0);
    inst->rate_idx = 0;
    memset(inst->level_hist, 0, sizeof inst->level_hist);
    memset(inst->level_ring, 0, sizeof inst->level_ring);
    memset(inst->fast_ring, 0, sizeof inst->fast_ring);
    inst->level_pos = 0;
    inst->level_count = 0;
    inst->fast_pos = 0;
    inst->fast_count = 0;
    inst->floor_bin = -1;
    inst->shift = 0;
    inst->reset_cooldown = 0;
    memset(inst->level_ds_state, 0, sizeof inst->level_ds_state);
    WebRtcSpl_ResetResample48khzTo8khz(&inst->level_48_state);
}


int fvad_set_mode(Fvad* inst, int mode)
{
    assert(inst);
    int rv = WebRtcVad_set_mode_core(&inst->core, mode);
    assert(rv == 0 || rv == -1);
    return rv;
}


int fvad_set_sample_rate(Fvad* inst, int sample_rate)
{
    assert(inst);
    for (size_t i = 0; i < arraysize(valid_rates); i++) {
        if (valid_rates[i] * 1000 == sample_rate) {
            inst->rate_idx = i;
            return 0;
        }
    }
    return -1;
}


static bool valid_length(size_t rate_idx, size_t length)
{
    int samples_per_ms = valid_rates[rate_idx];
    for (size_t i = 0; i < arraysize(valid_frame_times); i++) {
        if (valid_frame_times[i] * (size_t)samples_per_ms == length)
            return true;
    }
    return false;
}


static inline int floor_log2_u64(uint64_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return 63 - __builtin_clzll(v);
#else
    int e = 0;
    while (v > 1) { v >>= 1; e++; }
    return e;
#endif
}


/*
 * Level bin of one 10 ms chunk: floor(log2(RMS amplitude)) plus kBinOffset.
 *
 * Mean square is scaled by 2^16 before taking the exponent, so the result is
 * independent of the chunk length (80/160/320/480 samples).  Multiplying the
 * samples by 2^k multiplies the energy by 2^(2k) and shifts the returned bin
 * by exactly k (apart from negligible integer-division mantissa effects).
 * Returns -1 for digital silence so callers can skip it.
 */
static int chunk_level_code(const int16_t *frame, size_t length)
{
    uint64_t energy = 0;
    for (size_t i = 0; i < length; i++) {
        int64_t s = frame[i];
        energy += (uint64_t)(s * s);
    }
    if (energy == 0)
        return -1;

    uint64_t mean_sq_q16 = (energy << 16) / (uint64_t)length;
    int exp = floor_log2_u64(mean_sq_q16);
    int t = exp - 16;                 // ~floor(log2(mean square))
    int u = t >= 0 ? t / 2 : -((-t + 1) / 2); // floor(t / 2) = floor(log2 RMS)
    int code = u + kBinOffset;
    if (code < 0)
        code = 0;
    else if (code >= kLevelBins)
        code = kLevelBins - 1;
    return code;
}


/* 1-based rank quantile of the histogram; returns raw floor(log2 RMS). */
static int histogram_quantile(const uint16_t *hist, size_t total,
                               int num, int den)
{
    size_t rank = (total * (size_t)num + (size_t)den - 1) / (size_t)den;
    size_t cumulative = 0;
    for (int bin = 0; bin < kLevelBins; bin++) {
        cumulative += hist[bin];
        if (cumulative >= rank)
            return bin - kBinOffset;
    }
    return kLevelBins - 1 - kBinOffset;
}


static void long_window_push(Fvad *inst, int code)
{
    if (inst->level_count == kWindowChunks) {
        int old = inst->level_ring[inst->level_pos];
        assert(inst->level_hist[old] > 0);
        inst->level_hist[old]--;
    } else {
        inst->level_count++;
    }
    inst->level_ring[inst->level_pos] = (uint8_t)code;
    inst->level_hist[code]++;
    inst->level_pos = (inst->level_pos + 1) % kWindowChunks;
}


static void fast_window_push(Fvad *inst, int code)
{
    if (inst->fast_count == kFastChunks) {
        int old = inst->fast_ring[inst->fast_pos];
        (void)old; // ring storage is only scanned for its minimum
    } else {
        inst->fast_count++;
    }
    inst->fast_ring[inst->fast_pos] = (uint8_t)code;
    inst->fast_pos = (inst->fast_pos + 1) % kFastChunks;
}


static int fast_window_min(const Fvad *inst)
{
    int mn = kLevelBins - 1;
    for (size_t i = 0; i < inst->fast_count; i++) {
        int code = inst->fast_ring[i];
        if (code < mn) mn = code;
    }
    return mn;
}


/*
 * Update the background floor from the level bins of the current frame's
 * 10 ms chunks and return the sample shift that maps the floor to kTargetBin.
 */
static int update_normalizer(Fvad *inst, const int16_t *frame, size_t length,
                             size_t chunk_samples)
{
    int codes[3];
    size_t nchunks = length / chunk_samples;
    assert(nchunks >= 1 && nchunks <= 3);

    if (inst->reset_cooldown > 0)
        inst->reset_cooldown--;

    size_t valid_chunks = 0;
    for (size_t c = 0; c < nchunks; c++) {
        int code = chunk_level_code(frame + c * chunk_samples, chunk_samples);
        if (code < 0)
            continue; // digital silence carries no level information
        codes[valid_chunks++] = code;
        long_window_push(inst, code);
        fast_window_push(inst, code);
    }

    if (inst->level_count > 0) {
        /* Use whatever history exists (even a single chunk): the quantile is
         * translation-equivariant, so gain matching starts at frame 0.  This
         * matters for gain-scale invariance: an uncompensated warm-up would
         * seed divergent core state that can persist through the stream. */
        inst->floor_bin = histogram_quantile(inst->level_hist,
                                            inst->level_count,
                                            kQuantileNum, kQuantileDen);
    }

    /*
     * Abrupt upward level change (gain turned up): if even the quietest
     * chunk of the last 320 ms sits well above the estimated floor, the old
     * long window describes a previous level.  Discard it and refill from the
     * current frame, so the floor tracks the new background within a frame.
     * The test is shift-invariant (bin differences), so power-of-two scale
     * runs still make the same reset decisions at the same time.
     */
    if (inst->reset_cooldown == 0 &&
        inst->fast_count == kFastChunks && valid_chunks > 0) {
        int floor_code = inst->floor_bin + kBinOffset;
        if (fast_window_min(inst) >= floor_code + kJumpBins) {
            memset(inst->level_hist, 0, sizeof inst->level_hist);
            inst->level_pos = 0;
            inst->level_count = 0;
            for (size_t i = 0; i < valid_chunks; i++)
                long_window_push(inst, codes[i]);
            inst->floor_bin = histogram_quantile(inst->level_hist,
                                                 inst->level_count,
                                                 kQuantileNum, kQuantileDen);
            inst->reset_cooldown = kResetCooldown;
        }
    }

    if (inst->floor_bin < 0)
        return 0; // not enough level history yet: pass the frame untouched

    int shift = kTargetBin - inst->floor_bin;
    if (shift > kMaxShift) shift = kMaxShift;
    if (shift < -kMaxShift) shift = -kMaxShift;
    return shift;
}


/* Apply the power-of-two sample shift with saturation / rounded right shift. */
static const int16_t *shift_frame(Fvad *inst, const int16_t *frame,
                                  size_t length, int shift)
{
    if (shift == 0)
        return frame;

    int16_t *out = inst->scaled;
    if (shift > 0) {
        for (size_t i = 0; i < length; i++) {
            int32_t v = (int32_t)frame[i] << shift;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            out[i] = (int16_t)v;
        }
    } else {
        int amount = -shift;
        int32_t bias = (int32_t)1 << (amount - 1); // round to nearest
        for (size_t i = 0; i < length; i++) {
            int32_t v = ((int32_t)frame[i] + bias) >> amount;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            out[i] = (int16_t)v;
        }
    }
    return out;
}


/*
 * Build an 8 kHz band-limited proxy of the frame for the level tracker.
 * The detector works on the 0-4 kHz band regardless of input rate, so measuring
 * the floor on this common representation keeps the gain independent of the
 * sample rate and of the extra high-frequency energy present at 32/48 kHz.
 * For 8 kHz input the frame itself is returned.
 */
static const int16_t *level_proxy(Fvad *inst, const int16_t *frame,
                                 size_t length, size_t rate_idx,
                                 size_t *proxy_len)
{
    if (rate_idx == 0) {
        *proxy_len = length;
        return frame;
    }
    if (rate_idx == 1) { /* 16 kHz -> 8 kHz */
        WebRtcVad_Downsampling(frame, inst->level_nb,
                               inst->level_ds_state, length);
        *proxy_len = length / 2;
        return inst->level_nb;
    }
    if (rate_idx == 2) { /* 32 kHz -> 16 kHz -> 8 kHz */
        WebRtcVad_Downsampling(frame, inst->level_wb,
                               &inst->level_ds_state[2], length);
        WebRtcVad_Downsampling(inst->level_wb, inst->level_nb,
                               inst->level_ds_state, length / 2);
        *proxy_len = length / 4;
        return inst->level_nb;
    }
    /* 48 kHz -> 8 kHz, one 10 ms block (480 in / 80 out) at a time */
    int32_t tmp_mem[480 + 256] = { 0 };
    size_t blocks = length / 480;
    for (size_t b = 0; b < blocks; b++) {
        WebRtcSpl_Resample48khzTo8khz(frame + b * 480,
                                      inst->level_nb + b * 80,
                                      &inst->level_48_state, tmp_mem);
    }
    *proxy_len = blocks * 80;
    return inst->level_nb;
}


int fvad_process(Fvad* inst, const int16_t* frame, size_t length)
{
    assert(inst);
    if (!valid_length(inst->rate_idx, length))
        return -1;

    size_t proxy_len;
    const int16_t *level_src =
        level_proxy(inst, frame, length, inst->rate_idx, &proxy_len);

    /* The proxy is an 8 kHz frame of 10/20/30 ms (80/160/240 samples). */
    int shift = update_normalizer(inst, level_src, proxy_len,
                                  (size_t)8 * kChunkMs);
    inst->shift = shift;

    const int16_t *processed = shift_frame(inst, frame, length, shift);
    int rv = process_funcs[inst->rate_idx](&inst->core, processed, length);
    assert(rv >= 0);
    if (rv > 0) rv = 1;

    return rv;
}
