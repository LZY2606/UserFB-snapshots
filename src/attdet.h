/******************************************************************************
 *
 *  Copyright 2022 Google LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

#ifndef __LC3_ATTDET_H
#define __LC3_ATTDET_H

#include "common.h"


/**
 * Maximum number of raw energy blocks produced per frame
 */
#define LC3_ATTDET_MAX_BLOCKS 4


/**
 * Time domain attack detector
 * dt, sr          Duration and samplerate of the frame
 * nbytes          Size in bytes of the frame
 * attdet          Context of the Attack Detector
 * x               [-6..-1] Previous, [0..ns-1] Current samples
 * return          1: Attack detected  0: Otherwise
 */
bool lc3_attdet_run(enum lc3_dt dt, enum lc3_srate sr,
    int nbytes, lc3_attdet_analysis_t *attdet, const int16_t *x);


/**
 * Attack detector enabling
 * dt, sr          Duration and samplerate of the frame
 * nbytes          Size in bytes of the frame
 * return          True when the detector is active for this configuration
 *
 * The enabling condition does not depend on the detector history.
 */
bool lc3_attdet_enabled(enum lc3_dt dt, enum lc3_srate sr, int nbytes);

/**
 * Return number of raw energy blocks for a frame duration
 * dt              Duration of the frame
 * return          Number of blocks, 3 for 7.5ms and 4 otherwise
 */
int lc3_attdet_block_count(enum lc3_dt dt);

/**
 * Compute the raw attack energy blocks
 * dt, sr          Duration and samplerate of the frame
 * x               [-6..-1] Previous, [0..ns-1] Current samples
 * e               Return `lc3_attdet_block_count(dt)` energy blocks
 *
 * This step only depends on the PCM samples and frame configuration, it
 * carries no detector history and can be shared by several encoders.
 */
void lc3_attdet_energy(enum lc3_dt dt, enum lc3_srate sr,
    const int16_t *x, int32_t e[LC3_ATTDET_MAX_BLOCKS]);

/**
 * Update the attack detector from pre-computed energy blocks
 * dt              Duration of the frame
 * e               Raw energy blocks
 * attdet          Context of the Attack Detector
 * return          1: Attack detected  0: Otherwise
 *
 * Only the detector history is updated, the raw energy is an input.
 */
bool lc3_attdet_detect(enum lc3_dt dt,
    const int32_t e[LC3_ATTDET_MAX_BLOCKS], lc3_attdet_analysis_t *attdet);


#endif /* __LC3_ATTDET_H */
