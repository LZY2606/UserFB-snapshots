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

#include <stdlib.h>
#include <string.h>

#include "palette.h"

void (*palette_observer)(const palette_event_t *event) = NULL;

void palette_emit(const palette_event_t *event)
{
  if (palette_observer && event)
    palette_observer(event);
}

int palette_validate_header(unsigned tag, unsigned version, unsigned features)
{
  if (tag != 0x5450)
    return 1;                         /* unknown extension tag */
  if (version != 1)
    return 2;                         /* unsupported version */
  if (features & ~1u)
    return 3;                         /* unknown feature bit */
  return 0;
}

static unsigned palette_key(palette_color_t c)
{
  return ((unsigned)c.y << 16) | ((unsigned)c.u << 8) | c.v;
}

static palette_color_t palette_from_key(unsigned key)
{
  palette_color_t c;
  c.y = (uint8_t)(key >> 16);
  c.u = (uint8_t)(key >> 8);
  c.v = (uint8_t)key;
  return c;
}

static int color_equal(palette_color_t a, palette_color_t b)
{
  return a.y == b.y && a.u == b.u && a.v == b.v;
}

static int table_lookup(const palette_table_t *table, palette_color_t color);

void palette_cache_reset(palette_cache_t *cache)
{
  if (!cache) return;
  cache->length = 0;
  memset(cache->entry, 0, sizeof(cache->entry));
}

int palette_cache_lookup(const palette_cache_t *cache, palette_color_t color)
{
  int i;
  if (!cache) return -1;
  for (i = 0; i < cache->length; i++) {
    if (color_equal(cache->entry[i], color))
      return i;
  }
  return -1;
}

void palette_cache_commit(palette_cache_t *cache, const palette_table_t *table)
{
  palette_color_t next[PALETTE_CACHE_SIZE];
  int length = 0;
  int i, j;

  if (!cache || !table) return;

  for (i = 0; i < table->k && length < PALETTE_CACHE_SIZE; i++) {
    int duplicate = 0;
    for (j = 0; j < length; j++) {
      if (color_equal(next[j], table->entry[i])) {
        duplicate = 1;
        break;
      }
    }
    if (!duplicate)
      next[length++] = table->entry[i];
  }
  for (i = 0; i < cache->length && length < PALETTE_CACHE_SIZE; i++) {
    int duplicate = 0;
    for (j = 0; j < length; j++) {
      if (color_equal(next[j], cache->entry[i])) {
        duplicate = 1;
        break;
      }
    }
    if (!duplicate)
      next[length++] = cache->entry[i];
  }

  for (i = 0; i < length; i++)
    cache->entry[i] = next[i];
  for (i = length; i < PALETTE_CACHE_SIZE; i++)
    cache->entry[i] = next[length ? length - 1 : 0];
  if (!length) {
    palette_color_t zero;
    zero.y = zero.u = zero.v = 0;
    for (i = 0; i < PALETTE_CACHE_SIZE; i++)
      cache->entry[i] = zero;
  }
  cache->length = length;
}

typedef struct
{
  unsigned key;
  int count;
} color_count_t;

static int count_compare(const void *pa, const void *pb)
{
  const color_count_t *a = (const color_count_t *)pa;
  const color_count_t *b = (const color_count_t *)pb;
  if (a->count != b->count)
    return b->count - a->count;             /* descending count */
  if (a->key != b->key)
    return a->key < b->key ? -1 : 1;        /* Y/U/V lexicographic */
  return 0;
}

static int key_compare(const void *pa, const void *pb)
{
  unsigned a = *(const unsigned *)pa;
  unsigned b = *(const unsigned *)pb;
  return a < b ? -1 : (a > b ? 1 : 0);
}

int palette_build_block(palette_block_t *block, const uint8_t *y,
                        const uint8_t *u, const uint8_t *v, int size,
                        int stride)
{
  unsigned keys[PALETTE_MAX_PIXELS];
  color_count_t counts[PALETTE_MAX_PIXELS];
  int nkeys = 0;
  int ncounts = 0;
  int i, x, yy, distinct;

  if (!block || !y || !u || !v)
    return 0;
  if (size != 8 && size != 16 && size != 32)
    return 0;

  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      palette_color_t c;
      c.y = y[yy * stride + x];
      c.u = u[yy * stride + x];
      c.v = v[yy * stride + x];
      keys[nkeys++] = palette_key(c);
    }
  }

  qsort(keys, nkeys, sizeof(keys[0]), key_compare);
  for (i = 0; i < nkeys; ) {
    unsigned key = keys[i];
    int count = 0;
    while (i < nkeys && keys[i] == key) {
      count++;
      i++;
    }
    counts[ncounts].key = key;
    counts[ncounts].count = count;
    ncounts++;
  }

  qsort(counts, ncounts, sizeof(counts[0]), count_compare);
  distinct = ncounts;
  block->table.k = distinct < PALETTE_MAX_COLORS ? distinct : PALETTE_MAX_COLORS;
  for (i = 0; i < block->table.k; i++)
    block->table.entry[i] = palette_from_key(counts[i].key);
  for (i = block->table.k; i < PALETTE_MAX_COLORS; i++)
    block->table.entry[i].y = block->table.entry[i].u = block->table.entry[i].v = 0;

  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      palette_color_t c;
      int idx;
      c.y = y[yy * stride + x];
      c.u = u[yy * stride + x];
      c.v = v[yy * stride + x];
      block->pixel[yy * size + x] = c;
      idx = table_lookup(&block->table, c);
      block->index[yy * size + x] = (int8_t)idx;
    }
  }
  return block->table.k;
}

int palette_index_bits(int k)
{
  int bits = 0;
  int limit;
  if (k < 1) k = 1;
  if (k > PALETTE_MAX_COLORS) k = PALETTE_MAX_COLORS;
  limit = k + 1;
  while ((1 << bits) < limit)
    bits++;
  return bits;
}

int palette_predict(const int8_t *index, int size, int x, int y)
{
  int candidate = -1;
  if (!index) return 0;
  if (x > 0 && index[y * size + x - 1] >= 0)
    candidate = index[y * size + x - 1];
  else if (y > 0 && index[(y - 1) * size + x] >= 0)
    candidate = index[(y - 1) * size + x];
  if (candidate < 0) candidate = 0;
  return candidate;
}

static int table_lookup(const palette_table_t *table, palette_color_t color)
{
  int i;
  for (i = 0; i < table->k; i++)
    if (color_equal(table->entry[i], color))
      return i;
  return -1;
}

int palette_write_block(const palette_block_t *block, const palette_cache_t *cache,
                        int size, palette_writer_t *writer)
{
  palette_cache_t empty;
  const palette_table_t *table;
  int i, x, yy;
  int bits;

  if (!block || !writer || !writer->put)
    return -1;
  if (size != 8 && size != 16 && size != 32)
    return -1;
  table = &block->table;
  if (table->k < 1 || table->k > PALETTE_MAX_COLORS)
    return -1;
  if (!cache) {
    palette_cache_reset(&empty);
    cache = &empty;
  }

  bits = palette_index_bits(table->k);
  writer->put(writer->ctx, 3, (unsigned)(table->k - 1));

  for (i = 0; i < table->k; i++) {
    int pos = palette_cache_lookup(cache, table->entry[i]);
    if (pos >= 0) {
      writer->put(writer->ctx, 1, 1);
      writer->put(writer->ctx, 4, (unsigned)pos);
    } else {
      writer->put(writer->ctx, 1, 0);
      writer->put(writer->ctx, 24, palette_key(table->entry[i]));
    }
  }

  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      int pred = palette_predict(block->index, size, x, yy);
      int idx = block->index[yy * size + x];
      if (idx == pred) {
        writer->put(writer->ctx, 1, 0);
      } else {
        writer->put(writer->ctx, 1, 1);
        if (idx < 0) {
          writer->put(writer->ctx, bits, (unsigned)table->k);
          writer->put(writer->ctx, 24, palette_key(block->pixel[yy * size + x]));
        } else {
          writer->put(writer->ctx, bits, (unsigned)idx);
        }
      }
    }
  }
  return 0;
}

int palette_read_block(palette_block_t *block, const palette_cache_t *cache,
                       int size, palette_reader_t *reader)
{
  int k, bits, i, x, yy;
  int8_t index[PALETTE_MAX_PIXELS];

  if (!block || !reader || !reader->get)
    return 1;
  if (size != 8 && size != 16 && size != 32)
    return 2;

  /* Invalidate the caller's result until the complete syntax is valid. */
  block->table.k = 0;

  {
    unsigned v;
    if (reader->get(reader->ctx, 3, &v))
      return 3;                                 /* truncated K field */
    k = (int)v + 1;
  }
  if (k < 1 || k > PALETTE_MAX_COLORS)
    return 4;                                   /* out-of-range table size */
  bits = palette_index_bits(k);

  block->table.k = k;
  for (i = 0; i < k; i++) {
    unsigned hit;
    if (reader->get(reader->ctx, 1, &hit))
      return 3;
    if (hit) {
      unsigned pos;
      palette_color_t color;
      if (reader->get(reader->ctx, 4, &pos))
        return 3;
      if ((int)pos >= cache->length)
        return 5;                               /* invalid cache position */
      color = cache->entry[pos];
      block->table.entry[i] = color;
    } else {
      unsigned key;
      if (reader->get(reader->ctx, 24, &key))
        return 3;
      block->table.entry[i] = palette_from_key(key);
    }
    for (x = 0; x < i; x++) {
      if (color_equal(block->table.entry[x], block->table.entry[i]))
        return 6;                               /* duplicate table entry */
    }
  }

  for (yy = 0; yy < size; yy++) {
    for (x = 0; x < size; x++) {
      unsigned same;
      int pred = palette_predict(index, size, x, yy);
      if (reader->get(reader->ctx, 1, &same))
        return 3;
      if (!same) {
        index[yy * size + x] = (int8_t)pred;
        block->pixel[yy * size + x] = block->table.entry[pred];
        block->index[yy * size + x] = (int8_t)pred;
      } else {
        unsigned value;
        if (reader->get(reader->ctx, bits, &value))
          return 3;
        if ((int)value == k) {
          unsigned key;
          if (reader->get(reader->ctx, 24, &key))
            return 3;
          block->pixel[yy * size + x] = palette_from_key(key);
          block->index[yy * size + x] = -1;
          index[yy * size + x] = -1;
        } else if ((int)value < k) {
          block->pixel[yy * size + x] = block->table.entry[value];
          block->index[yy * size + x] = (int8_t)value;
          index[yy * size + x] = (int8_t)value;
        } else {
          return 7;                             /* out-of-range index */
        }
      }
    }
  }
  return 0;
}
