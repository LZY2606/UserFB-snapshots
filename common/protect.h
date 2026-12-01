/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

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

/*
 * Shared protection-map, signed Exp-Golomb and residual logic for the
 * THOR_PROTECT_V1 extension.  This module is bitdepth independent (all
 * protected samples are 8-bit) and is linked into both the encoder and the
 * decoder, as well as the unit tests.
 */

#if !defined(_PROTECT_H_)
#define _PROTECT_H_

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PROTECT_TAG "THOR_PROTECT_V1"
#define PROTECT_VERSION 1
#define PROTECT_CELL_SIZE 8       /* Luma protection cell size in pixels */
#define PROTECT_MV_MIN (-32768)
#define PROTECT_MV_MAX 32767
#define PROTECT_RES_MIN (-255)
#define PROTECT_RES_MAX 255

/* Extension magic prepended to the first packet, before the sequence header. */
static const unsigned char protect_magic[5] = { 0x00, 0x00, 0x54, 0x4c, 0x01 };

/* Parsed protection map.  One byte per 8x8 luma cell, raster order per frame. */
typedef struct
{
  int width;            /* Luma width                                    */
  int height;           /* Luma height                                   */
  int frames;           /* Number of frame maps                          */
  int cells_x;          /* width / 8                                     */
  int cells_y;          /* height / 8                                    */
  uint8_t *cells;       /* frames * cells_x * cells_y entries, 0 or 1    */
} protect_map_t;

/*
 * Load and validate a protection map.  Geometry and frame count must match
 * the coded sequence.  Returns NULL (with a message on stderr) on any error.
 */
protect_map_t *protect_map_load(FILE *f, int width, int height, int frames);
void protect_map_free(protect_map_t *map);

static inline int protect_map_get(const protect_map_t *map, int frame, int cell_x, int cell_y)
{
  return map->cells[(size_t)frame * map->cells_x * map->cells_y +
                    cell_y * map->cells_x + cell_x] & 1;
}

/* Per-frame codec context.  A NULL context disables every protection check. */
typedef struct
{
  const protect_map_t *map;
  int frame;            /* Display order frame index                */
  int width;            /* Luma geometry                            */
  int height;
  int chroma_shift;     /* 1 for 4:2:0, 0 for 4:4:4                 */
} protect_ctx_t;

void protect_set_ctx(const protect_ctx_t *ctx);
const protect_ctx_t *protect_get_ctx(void);
int protect_active(void);

/* True if any protection cell overlaps the given luma square block. */
int protect_region_any(int x, int y, int size);

/* True if the 8x8 luma cell at this position is protected. */
int protect_cell_protected(int cell_x, int cell_y);

/* Plane-wise sample query.  Plane 0 = Y, 1 = U, 2 = V. */
int protect_sample_protected(int plane, int x, int y);

/*
 * Configuration gate.  Returns 0 when the configuration may be used with a
 * protection map, nonzero otherwise.  A human readable reason is written into
 * reason when provided.
 */
int protect_config_supported(int bitdepth, int input_bitdepth, int subsample,
                             int width, int height, int qp,
                             int num_reorder_pics, int interp_ref,
                             int cfl_intra, int cfl_inter,
                             int enable_pb_split, int enable_tb_split,
                             int cdef, int rate_control,
                             char *reason, size_t reason_size);

/* ------------------------------------------------------------------ */
/* Signed Exp-Golomb: r > 0 -> u = 2r-1, r <= 0 -> u = -2r.           */
/* u+1 is written in binary, prefixed by (bitlen(u+1)-1) zero bits.   */
/* ------------------------------------------------------------------ */
unsigned protect_se_map(int r);
int protect_se_unmap(unsigned u, int *ok);
unsigned protect_se_bits(int r);

/* Generic bit sink/source adapters. */
typedef void (*protect_put_fn)(void *ctx, int num_bits, unsigned value);
typedef unsigned (*protect_get_fn)(void *ctx, int num_bits, int *ok);

void protect_se_put(protect_put_fn put, void *ctx, int r);
int protect_se_get(protect_get_fn get, void *ctx, int *ok);

int protect_residual_valid(int r);
int protect_recon_valid(int pred, int r);

/* Independent byte-buffer bit writer, used by tests and hand-made streams. */
typedef struct protect_bitwriter protect_bitwriter_t;
protect_bitwriter_t *protect_bw_new(void);
void protect_bw_reset(protect_bitwriter_t *w);
void protect_bw_put(void *ctx, int num_bits, unsigned value);
size_t protect_bw_byte_count(const protect_bitwriter_t *w);
const uint8_t *protect_bw_data(protect_bitwriter_t *w);
void protect_bw_free(protect_bitwriter_t *w);

/* Independent byte-buffer bit reader.  Overruns latch a sticky error. */
typedef struct protect_bitreader protect_bitreader_t;
protect_bitreader_t *protect_br_new(const uint8_t *data, size_t num_bytes);
unsigned protect_br_get(void *ctx, int num_bits, int *ok);
int protect_br_error(const protect_bitreader_t *r);
void protect_br_free(protect_bitreader_t *r);

/* Handy leaf syntax sizes (all fixed overhead excluding residuals). */
unsigned protect_intra_overhead_bits(void);   /* 1 type bit + 4 mode bits  */
unsigned protect_inter_overhead_bits(void);   /* 1 type + 2 ref + 2 MVs    */

/* Serialize/parse a frame's protection bitmap, one bit per cell, no padding. */
void protect_map_write_bits(const protect_map_t *map, int frame,
                            protect_put_fn put, void *ctx);
int protect_map_read_bits(protect_map_t *map, int frame,
                          protect_get_fn get, void *ctx);

#endif
