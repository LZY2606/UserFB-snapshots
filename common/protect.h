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

/*
 * Shared protection-domain logic for Thorenc/Thordec.
 *
 * A protection map describes 8x8 luma units (one bit each, in display frame
 * order and raster order inside a frame).  A set unit protects the 8x8 luma
 * block and the two corresponding 4x4 chroma blocks (I420).  This module is
 * self contained: it only uses libc so that the encoder, the decoder and the
 * unit tests can all share exactly the same parsing, mapping, residual and
 * signed Exp-Golomb logic.
 */

#if !defined(_PROTECT_H_)
#define _PROTECT_H_

#include <stddef.h>
#include <stdint.h>

#define PROTECT_MAGIC_TAG "THOR_PROTECT_V1"
/* Stream extension magic prepended to the first packet: 00 00 54 4c 01 */
#define PROTECT_MAGIC_BYTES 5
extern const unsigned char protect_stream_magic[PROTECT_MAGIC_BYTES];

typedef struct
{
  int width;        /* Luma width in pixels, positive multiple of 8 */
  int height;       /* Luma height in pixels, positive multiple of 8 */
  int frames;       /* Number of display frames */
  int units_w;      /* width / 8 */
  int units_h;      /* height / 8 */
  uint8_t *units;   /* frames * units_w * units_h bytes, value 0 or 1 */
} protect_map_t;

enum
{
  PROTECT_OK = 0,
  PROTECT_ERR_OPEN = -1,
  PROTECT_ERR_HEADER = -2,
  PROTECT_ERR_DIM = -3,
  PROTECT_ERR_TOKEN = -4,
  PROTECT_ERR_COUNT = -5,
  PROTECT_ERR_MEMORY = -6
};

/* Parses a THOR_PROTECT_V1 text file.  On success *map holds a malloc'd map
 * (release with protect_release) and PROTECT_OK is returned.  Any failure
 * leaves *map empty and returns a PROTECT_ERR_* code; no partial allocation
 * is owned by the caller on failure. */
int protect_load_file(const char *path, protect_map_t *map);

/* Initializes an empty map for decoder-side use (storage allocated separately). */
void protect_init(protect_map_t *map);
void protect_release(protect_map_t *map);

/* Unit access; out of range access reads as zero. */
int protect_unit_get(const protect_map_t *map, int frame, int unit_y, int unit_x);
void protect_unit_set(protect_map_t *map, int frame, int unit_y, int unit_x, int value);

/* True if any protected unit overlaps the size x size luma block at (x,y). */
int protect_luma_block_any(const protect_map_t *map, int frame, int x, int y, int size);

/* Per-sample protection.  Chroma coordinates are plane coordinates (I420);
 * a NULL map always reports "not protected". */
int protect_is_luma_sample(const protect_map_t *map, int frame, int x, int y);
int protect_is_chroma_sample(const protect_map_t *map, int frame, int x, int y);

/* Signed Exp-Golomb used for both motion vectors and residuals.
 *
 *   r > 0  ->  u = 2r - 1
 *   r <= 0 ->  u = -2r
 *   u + 1 is written as a binary number prefixed by (bits(u+1) - 1) zeros.
 */
unsigned protect_se_mapped(int r);
unsigned protect_se_bits(int r);          /* Total code word length in bits */
unsigned protect_se_codeword(int r);      /* u+1, right aligned */

/* Generic reader: read_bits(ctx, n) returns n bits right aligned.  When the
 * stream is truncated or the code word exceeds 31 leading zeros *error is set
 * to a non-zero value and 0 is returned.  Once *error is non-zero the call
 * keeps failing without consuming further bits. */
int protect_se_decode(unsigned (*read_bits)(void *ctx, int n), void *ctx, int *error);

/* Value range checks shared by encoder and decoder. */
int protect_residual_valid(int r);        /* -255..255 */
int protect_recon_valid(int pred, int r); /* pred + r in 0..255 */
int protect_mv_valid(int mv_x, int mv_y); /* int16 range for both components */

#endif
