/*
 * Copyright (C) 2026 The h264bsd contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*------------------------------------------------------------------------------

    H.264 clause 8.6 SP (switching primary) slice reconstruction.

    The motion-compensated prediction for the current inter macroblock has
    already been generated into the tight YUV420 scratch buffer `data`
    (256 luma bytes, then 64 Cb and 64 Cr bytes). This module performs the
    SP-specific transform / scaling / switching-quantizer synthesis and
    overwrites `data` with the reconstructed, clipped samples. The caller
    then writes the macroblock into the picture with h264bsdWriteMacroblock.

    Two clause 8.6 branches are implemented:
      * sp_for_switch_flag == 1: switching SP. The forward transformed
        prediction is quantized with Qs and added to the coded CAVLC
        levels in the Qs domain; the sum is inverse quantized with Qs and
        inverse transformed. This is the process that lets two streams with
        different reference pictures converge on identical samples.
      * sp_for_switch_flag == 0: ordinary SP coding. The coded residual is
        reconstructed with the normal slice QP and added to the forward
        transformed prediction, the sum is re-quantized with Qs and then
        inverse transformed.

    Deblocking thresholds still use the normal QP stored in pMb->qpY; Qs is
    used only here. Intra macroblocks and I_PCM inside an SP slice keep the
    normal reconstruction path in h264bsd_macroblock_layer.c.

------------------------------------------------------------------------------*/

#ifndef H264SWDEC_SP_H
#define H264SWDEC_SP_H

#include "basetype.h"
#include "h264bsd_macroblock_layer.h"

/* Reconstruct one inter SP macroblock whose MC prediction is in `data`.
 * Returns HANTRO_OK on success, HANTRO_NOK if the synthesized values are
 * outside the representable range. */
u32 h264bsdSpReconstructMb(mbStorage_t *pMb,
    macroblockLayer_t *pMbLayer, u8 *data);

#endif /* H264SWDEC_SP_H */
