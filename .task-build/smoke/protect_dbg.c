/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice, this
  list of conditions and the following disclaimer in the the documentation and/or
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

#include "protect.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdio.h>

const unsigned char protect_stream_magic[PROTECT_MAGIC_BYTES] = { 0x00, 0x00, 0x54, 0x4c, 0x01 };

void protect_init(protect_map_t *map)
{
  memset(map, 0, sizeof(*map));
}

void protect_release(protect_map_t *map)
{
  if (map->units)
    free(map->units);
  protect_init(map);
}

static int parse_positive_int(const char *token, int *value)
{
  long v = 0;
  const char *p = token;
  if (*p == '\0')
    return 0;
  while (*p) {
    if (*p < '0' || *p > '9')
      return 0;
    v = v * 10 + (*p - '0');
    if (v > INT_MAX)
      return 0;
    p++;
  }
  if (v <= 0)
    return 0;
  *value = (int)v;
  return 1;
}

int protect_load_file(const char *path, protect_map_t *map)
{
  FILE *f = NULL;
  char token[128];
  int width = 0, height = 0, frames = 0;
  int got = 0;
  size_t expect = 0, count = 0;
  uint8_t *units = NULL;

  protect_init(map);

  f = fopen(path, "rb");
  if (!f)
    return PROTECT_ERR_OPEN;

  /* Header: THOR_PROTECT_V1 width height frames */
  if (fscanf(f, "%127s", token) != 1 || strcmp(token, PROTECT_MAGIC_TAG) != 0) {
    fclose(f);
    return PROTECT_ERR_HEADER;
  }
  if (fscanf(f, "%127s", token) != 1 || !parse_positive_int(token, &width) ||
      fscanf(f, "%127s", token) != 1 || !parse_positive_int(token, &height) ||
      fscanf(f, "%127s", token) != 1 || !parse_positive_int(token, &frames)) {
    fclose(f);
    return PROTECT_ERR_HEADER;
  }

  if (width % 8 || height % 8 || width > 65528 || height > 65528) {
    fclose(f);
    return PROTECT_ERR_DIM;
  }
  if (width / 8 > (INT_MAX / (height / 8)) ||
      (long)frames * (width / 8) > INT_MAX / (height / 8)) {
    fclose(f);
    return PROTECT_ERR_DIM;
  }

  expect = (size_t)frames * (width / 8) * (height / 8);
  if (expect == 0 || expect > (size_t)INT_MAX) {
    fclose(f);
    return PROTECT_ERR_DIM;
  }
  units = (uint8_t *)malloc(expect);
  if (!units) {
    fclose(f);
    return PROTECT_ERR_MEMORY;
  }

  /* Body: exactly `expect` whitespace separated 0/1 tokens followed by EOF. */
  while (fscanf(f, "%127s", token) == 1) {
    if (count >= expect) {
      got = -1;
      break;
    }
    if (token[0] != '0' && token[0] != '1') {
      got = -1;
      break;
    }
    if (token[1] != '\0') { /* Reject multi digit tokens such as 10 or 01. */
      got = -1;
      break;
    }
    units[count++] = (uint8_t)(token[0] - '0');
  }

  if (got < 0 || ferror(f) || count != expect) {
    free(units);
    fclose(f);
    return got < 0 ? PROTECT_ERR_TOKEN : PROTECT_ERR_COUNT;
  }
  fclose(f);

  map->width = width;
  map->height = height;
  map->frames = frames;
  map->units_w = width / 8;
  map->units_h = height / 8;
  map->units = units;
  return PROTECT_OK;
}

int protect_unit_get(const protect_map_t *map, int frame, int unit_y, int unit_x)
{
  if (!map || !map->units)
    return 0;
  if (frame < 0 || frame >= map->frames ||
      unit_y < 0 || unit_y >= map->units_h ||
      unit_x < 0 || unit_x >= map->units_w)
    return 0;
  return map->units[(size_t)frame * map->units_w * map->units_h +
                    (size_t)unit_y * map->units_w + unit_x] != 0;
}

void protect_unit_set(protect_map_t *map, int frame, int unit_y, int unit_x, int value)
{
  if (!map || !map->units)
    return;
  if (frame < 0 || frame >= map->frames ||
      unit_y < 0 || unit_y >= map->units_h ||
      unit_x < 0 || unit_x >= map->units_w)
    return;
  map->units[(size_t)frame * map->units_w * map->units_h +
             (size_t)unit_y * map->units_w + unit_x] = value ? 1 : 0;
}

int protect_luma_block_any(const protect_map_t *map, int frame, int x, int y, int size)
{
  int ux0, uy0, ux1, uy1, uy, ux;
  if (!map || !map->units)
    return 0;
  ux0 = x >> 3;
  uy0 = y >> 3;
  ux1 = (x + size - 1) >> 3;
  uy1 = (y + size - 1) >> 3;
  if (ux0 < 0) ux0 = 0;
  if (uy0 < 0) uy0 = 0;
  if (ux1 >= map->units_w) ux1 = map->units_w - 1;
  if (uy1 >= map->units_h) uy1 = map->units_h - 1;
  for (uy = uy0; uy <= uy1; uy++)
    for (ux = ux0; ux <= ux1; ux++)
      if (protect_unit_get(map, frame, uy, ux))
        return 1;
  return 0;
}

int protect_is_luma_sample(const protect_map_t *map, int frame, int x, int y)
{
  if (!map || !map->units || x < 0 || y < 0 ||
      x >= map->width || y >= map->height)
    return 0;
  return protect_unit_get(map, frame, y >> 3, x >> 3);
}

int protect_is_chroma_sample(const protect_map_t *map, int frame, int x, int y)
{
  if (!map || !map->units)
    return 0;
  /* I420: a 4x4 chroma block maps to the 8x8 luma unit at (2x, 2y). */
  return protect_unit_get(map, frame, y >> 2, x >> 2);
}

unsigned protect_se_mapped(int r)
{
  return r > 0 ? (unsigned)(2 * r - 1) : (unsigned)(-2 * r);
}

unsigned protect_se_codeword(int r)
{
  return protect_se_mapped(r) + 1u;
}

unsigned protect_se_bits(int r)
{
  unsigned code = protect_se_codeword(r);
  unsigned bits = 1;
  while (code > 1u) {
    code >>= 1;
    bits += 2;
  }
  return bits;
}

int protect_se_decode(unsigned (*read_bits)(void *ctx, int n), void *ctx, int *error)
{
  unsigned leading = 0;
  unsigned extra, code, u;

  if (!read_bits || !error)
    return 0;
  if (*error)
    return 0;

  while (read_bits(ctx, 1) == 0) {
    if (*error)
      return 0;
    leading++;
    if (leading > 31) {
      *error = 1;
      fprintf(stderr,"PROT_SE_LEADING overflow\n");
      return 0;
    }
  }
  if (*error)
    return 0;

  extra = 0;
  if (leading) {
    extra = read_bits(ctx, (int)leading);
    if (*error)
      return 0;
  }
  code = (1u << leading) | extra; /* u + 1 */
  if (code == 0) {
    *error = 1;
    return 0;
  }
  u = code - 1;
  return (u & 1u) ? (int)((u + 1) / 2) : -(int)(u / 2);
}

int protect_residual_valid(int r)
{
  return r >= -255 && r <= 255;
}

int protect_recon_valid(int pred, int r)
{
  int v = pred + r;
  return v >= 0 && v <= 255;
}

int protect_mv_valid(int mv_x, int mv_y)
{
  return mv_x >= -32768 && mv_x <= 32767 &&
         mv_y >= -32768 && mv_y <= 32767;
}
