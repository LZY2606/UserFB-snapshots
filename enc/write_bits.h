/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice, this
  list of conditions and the following disclaimer in the documentation and/or
  other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <memory.h>
#include <assert.h>

#include "global.h"
#include "strings.h"
#include "snr.h"
#include "mainenc.h"
#include "putbits.h"
#include "putvlc.h"
#include "transform.h"
#include "common_block.h"

void write_sequence_header(stream_t *stream, enc_params *params);
void write_frame_header(stream_t *stream, encoder_info_t *enc_info);
int write_delta_qp(stream_t *stream, int delta_qp);
void write_mv(stream_t *stream,mv_t *mv,mv_t *mvp);
void write_coeff(stream_t *stream,int16_t *coeff,int size,int type);
int write_block(stream_t *stream,encoder_info_t *encoder_info,block_info_t *block_info, block_param_t *block_param);
void write_super_mode(stream_t *stream, encoder_info_t *encoder_info, block_info_t *block_info, block_param_t *block_param, int split_flag,int encode_this_size);

/* Parameters selected for a protected 8x8 leaf. */
typedef struct
{
  int is_inter;     /* 0: intra, 1: single-L0 inter */
  int intra_mode;   /* intra_mode_t when is_inter == 0 */
  int ref_idx;      /* L0 reference index when is_inter == 1 */
  mv_t mv;          /* motion vector in quarter luma pixels */
} protect_leaf_param_t;

/* Writes the per-frame protection bitmap (one bit per 8x8 unit, raster). */
void write_protect_frame_map(stream_t *stream, encoder_info_t *enc_info);

/* Writes one protected 8x8 leaf: prediction syntax followed by the exact
 * Y (64), U (16) and V (16) signed residuals in raster order.  Returns the
 * number of bits written or -1 when a value is outside the legal range. */
int write_protect_leaf(stream_t *stream, encoder_info_t *enc_info,
                       block_info_t *block_info, const protect_leaf_param_t *pl,
                       const int16_t *res_y, const int16_t *res_u, const int16_t *res_v);
#if CDEF
void write_cdef_params(stream_t *stream, encoder_info_t* enc_info);
#endif
