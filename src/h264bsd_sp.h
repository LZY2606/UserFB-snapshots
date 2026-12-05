/*
 * Copyright (C) 2026 h264bsd SP switching extension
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

    Table of contents

     1. Include headers
     2. Module defines
     3. Data types
     4. Function prototypes

------------------------------------------------------------------------------*/

#ifndef H264BSD_SP_H
#define H264BSD_SP_H

#include "basetype.h"
#include "h264bsd_macroblock_layer.h"

/*------------------------------------------------------------------------------
    4. Function prototypes
------------------------------------------------------------------------------*/

/* Reconstruct one inter-coded macroblock of an SP slice using the H.264
 * clause 8.6 SP/SI sample construction process.
 *
 * pMbLayer  : parsed macroblock layer; residual.level[][] holds the raw
 *             CAVLC coefficient levels in zig-zag scan order (the normal
 *             QP dequant/transform path has NOT run for this MB).
 * qpY       : the current per-MB normal luma QP (slice QP + mb_qp_delta);
 *             used by the primary-SP branch residual scaling and by the
 *             chroma QP mapping. Deblocking uses the same value elsewhere.
 * qsY       : the slice switching quantization parameter Qs
 *             (pic_init_qs_minus26 + slice_qs_delta), range 0..51.
 * spFlag    : sp_for_switch_flag of the current slice:
 *             1 -> secondary/switching SP branch,
 *             0 -> primary/normal SP branch.
 * predData  : 384-byte motion-compensated prediction buffer in the MB layout
 *             (256 luma bytes, 64 Cb bytes, 64 Cr bytes). On success it is
 *             overwritten in place with the clipped reconstructed YUV
 *             samples in the same layout, ready for h264bsdWriteMacroblock().
 *
 * Returns HANTRO_OK on success or HANTRO_NOK if the stream data yields
 * coefficients outside the supported integer range. */
u32 h264bsdSpReconstructInterMb(mbStorage_t *pMb,
    macroblockLayer_t *pMbLayer, u32 qpY, u32 qsY, u32 spFlag,
    u8 *predData);

#endif /* H264BSD_SP_H */
