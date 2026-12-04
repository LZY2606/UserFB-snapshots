/*
 * FAAC - Freeware Advanced Audio Coder
 * Copyright (C) 2026 Nils Schimmelmann
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 */

#ifndef STEREO_H
#define STEREO_H

#include "channels.h"
#include "faac_internal.h"
#include "util.h"

/* Joint-stereo policy resolved once per configuration: per window type, the
 * bands that may take M/S and the first intensity-coded band. */
typedef struct {
    JointMode mode;
    int isStart[2];       /* indexed by window type: 0 long, 1 short */
    int msEnd[2];         /* bands below may take M/S; 0 = none */
} StereoConfig;

void StereoConfigure(StereoConfig *cfg, JointMode mode, int sampleRate, unsigned int bandWidth,
                     unsigned long bitRatePerCh, int sbr, const int *sfbOffset[2], const int sfbn[2]);

void AACstereo(CoderInfo *coder,
               AACElement *elements,
               int numElements,
               float *s[MAX_CHANNELS],
               float quality,
               const StereoConfig *cfg,
               int correlatedPns);

/* Second half of the correlated-PNS decision, run after quantization because
 * it depends on the codebooks that finally resulted from this pass. For every
 * CPE common window whose two channels both ended up in HCB_PNS for a band,
 * set ms_used to the band's pre-transform correlation decision: 1 when the
 * L/R spectra were strongly in phase, 0 otherwise. This flag only selects
 * shared-noise generation in the decoder; it never triggers an M/S transform
 * (the decoder skips M/S on noise bands). Bands that are not dual-noise are
 * left exactly as the ordinary M/S pass set them. is_present is re-derived
 * from the resulting mask, so a frame whose only 1-bits are correlated-noise
 * flags still carries them. */
void AACstereoResolveCorrelatedPns(CoderInfo *coder,
                                   AACElement *elements,
                                   int numElements,
                                   int enabled);

/* Re-install the M/S mask from the stereo pass before a (re)quantization
 * attempt. The mask's length follows the element's channel layout, whose
 * groups/sfbn are fixed for the frame, so the snapshot can be restored whole.
 * Taking the coder array lets the length be computed per element exactly as
 * the stereo pass did. No-op unless correlated PNS is enabled. */
void AACstereoRestoreMsMask(CoderInfo *coder, AACElement *elements,
                            int numElements, int enabled);

#endif
