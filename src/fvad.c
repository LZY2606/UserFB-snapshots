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

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "vad/vad_core.h"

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


// Input level normalization: background level is mapped to kRefFloorDb
// before the frame reaches the detector, so that the decision does not depend
// on microphone gain.
enum { kLevelHistory = 300 };     // frames of level history
enum { kLevelMinFrames = 20 };    // history needed before gain is applied
static const double kRefFloorDb = 46.0;
static const double kMaxGainDb = 30.0;

struct Fvad {
    VadInstT core;
    size_t rate_idx; // index in valid_rates and process_funcs arrays
    double level_hist[kLevelHistory]; // frame levels in dB
    size_t level_count, level_pos;
    double gain;
    int last_vad;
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
    memset(inst->level_hist, 0, sizeof(inst->level_hist));
    inst->level_count = 0;
    inst->level_pos = 0;
    inst->gain = 1.0;
    inst->last_vad = 0;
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
        if (valid_frame_times[i] * samples_per_ms == length)
            return true;
    }
    return false;
}


static double frame_level_db(const int16_t* frame, size_t length)
{
    double energy = 0;
    for (size_t i = 0; i < length; i++)
        energy += (double)frame[i] * frame[i];
    return 10.0 * log10(energy / length + 1.0);
}


static int compare_double(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}


// Background level: 20th percentile of the recorded frame levels.
static double background_level_db(const Fvad* inst)
{
    double sorted[kLevelHistory];
    memcpy(sorted, inst->level_hist, inst->level_count * sizeof(double));
    qsort(sorted, inst->level_count, sizeof(double), compare_double);
    return sorted[inst->level_count / 5];
}


static void update_gain(Fvad* inst, const int16_t* frame, size_t length)
{
    double level = frame_level_db(frame, length);

    // only background frames describe the noise floor
    if (!inst->last_vad) {
        inst->level_hist[inst->level_pos] = level;
        inst->level_pos = (inst->level_pos + 1) % kLevelHistory;
        if (inst->level_count < kLevelHistory)
            inst->level_count++;
    }

    if (inst->level_count >= kLevelMinFrames) {
        double gain_db = kRefFloorDb - background_level_db(inst);
        if (gain_db > kMaxGainDb) gain_db = kMaxGainDb;
        if (gain_db < -kMaxGainDb) gain_db = -kMaxGainDb;
        inst->gain = pow(10.0, gain_db / 20.0);
    }
}


int fvad_process(Fvad* inst, const int16_t* frame, size_t length)
{
    assert(inst);
    if (!valid_length(inst->rate_idx, length))
        return -1;

    update_gain(inst, frame, length);

    int16_t *scaled = (int16_t *)malloc(length * sizeof *scaled);
    if (!scaled)
        return -1;
    for (size_t i = 0; i < length; i++) {
        double v = frame[i] * inst->gain;
        if (v > 32767.0) v = 32767.0;
        if (v < -32768.0) v = -32768.0;
        scaled[i] = (int16_t)lrint(v);
    }

    int rv = process_funcs[inst->rate_idx](&inst->core, scaled, length);
    free(scaled);
    assert (rv >= 0);
    if (rv > 0) rv = 1;
    inst->last_vad = rv;

    return rv;
}
