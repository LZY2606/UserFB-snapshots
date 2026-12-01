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
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#if !defined(_PALETTE_H_)
#define _PALETTE_H_

#include <stdint.h>

/* Palette mode constants.  The mode is only available for complete leaf
   blocks of size 8, 16 and 32 with 8-bit 4:4:4 samples. */
#define PALETTE_MAX_COLORS 8
#define PALETTE_CACHE_SIZE 16
#define PALETTE_MAX_BLOCK_SIZE 32
#define PALETTE_MAX_PIXELS (PALETTE_MAX_BLOCK_SIZE * PALETTE_MAX_BLOCK_SIZE)

typedef struct
{
  uint8_t y;
  uint8_t u;
  uint8_t v;
} palette_color_t;

typedef struct
{
  int k;                                       /* number of entries, 1..8 */
  palette_color_t entry[PALETTE_MAX_COLORS];   /* table order */
} palette_table_t;

typedef struct
{
  int length;                                  /* 0..16 */
  palette_color_t entry[PALETTE_CACHE_SIZE];   /* position 0 is most recent */
} palette_cache_t;

typedef struct
{
  palette_table_t table;
  int8_t index[PALETTE_MAX_PIXELS];            /* -1 == escape */
  palette_color_t pixel[PALETTE_MAX_PIXELS];   /* reconstructed colours */
} palette_block_t;

/* Abstract bit sink used by both the encoder and the reference test codec.
   Bits are written most significant bit first. */
typedef struct
{
  void *ctx;
  void (*put)(void *ctx, int nbits, unsigned value);
} palette_writer_t;

/* Abstract bit source.  get() returns non-zero when the requested bits are
   not available (truncated syntax). */
typedef struct
{
  void *ctx;
  int (*get)(void *ctx, int nbits, unsigned *value);
} palette_reader_t;

/* Read-only observation hook.  The codec never changes behaviour based on
   this callback; tests use it to watch the real encoder/decoder state. */
#define PALETTE_EV_ENTER          1  /* block search entered, cache = start state */
#define PALETTE_EV_EVAL           2  /* palette candidate evaluated */
#define PALETTE_EV_COMMIT         3  /* palette leaf committed */
#define PALETTE_EV_RESTORE        4  /* staged sub-block commits discarded */
#define PALETTE_EV_BEST_NORMAL    5  /* an ordinary mode won the full-size RDO */
#define PALETTE_EV_BEST_PALETTE   6  /* the palette candidate won the full-size RDO */
#define PALETTE_EV_DECODE_COMMIT  7  /* decoder committed a palette leaf */
#define PALETTE_EV_FRAME_START    8  /* picture start: colour cache cleared */

typedef struct
{
  int type;
  int x;
  int y;
  int size;
  int k;
  int hits;                 /* cache hits among the table entries */
  int mode;                 /* ordinary mode for EVAL/BEST_NORMAL events */
  int cache_len;            /* cache at block start */
  palette_color_t cache[PALETTE_CACHE_SIZE];
  int cache_after_len;      /* cache after a commit/restore */
  palette_color_t cache_after[PALETTE_CACHE_SIZE];
  palette_table_t table;
} palette_event_t;

extern void (*palette_observer)(const palette_event_t *event);

void palette_emit(const palette_event_t *event);

/* Validate the extension header fields (tag "TP", version and feature bits).
   Returns 0 when recognised, non-zero for an unknown tag, version or feature
   set.  Used by the decoder and by tests. */
int palette_validate_header(unsigned tag, unsigned version, unsigned features);

void palette_cache_reset(palette_cache_t *cache);
int palette_cache_lookup(const palette_cache_t *cache, palette_color_t color);
void palette_cache_commit(palette_cache_t *cache, const palette_table_t *table);

/* Build the table from a compact block of source samples and fill the
   per-pixel index map.  Counts colour triples, picks the eight most frequent
   (fewer if there are fewer distinct colours), ordered by descending count and
   then by Y/U/V lexicographic order.  Pixels outside the table become escapes
   that carry the source triple.  Returns the table size K (1..8) or 0 on
   invalid arguments. */
int palette_build_block(palette_block_t *block, const uint8_t *y,
                        const uint8_t *u, const uint8_t *v, int size,
                        int stride);

/* Ceil(log2(K+1)); the number of bits used for an explicit index value. */
int palette_index_bits(int k);

/* Derive the predicted index from already decoded neighbours. */
int palette_predict(const int8_t *index, int size, int x, int y);

/* Write the complete palette payload (K field, table entries and index map)
   for an already built block.  Returns 0 on success. */
int palette_write_block(const palette_block_t *block, const palette_cache_t *cache,
                        int size, palette_writer_t *writer);

/* Parse one complete palette block.  On any error (truncation, bad cache
   position, duplicate entry, out-of-range index) returns non-zero and leaves
   the block contents unspecified.  The committed cache is not modified. */
int palette_read_block(palette_block_t *block, const palette_cache_t *cache,
                       int size, palette_reader_t *reader);

#endif
