/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Copyright (c) 2026, project contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * * Neither the name of the Tampere University or ITU/ISO/IEC nor the names
 *   of its contributors may be used to endorse or promote products derived
 *   from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.
 ****************************************************************************/

/**
 * \file
 * Example: exhaustive joint intra search.
 *
 * Encodes a small non-flat 4:2:0 sequence with directionally conflicting
 * luma/chroma texture using joint-intra=1, writes an Annex-B bitstream and
 * prints the frame count together with the joint search statistics.
 *
 * Usage: joint_intra_demo <output.hevc>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kvazaar.h"
#include "joint_intra.h"

#define WIDTH 64
#define HEIGHT 64
#define NUM_FRAMES 4

static const char *options[][2] = {
  {"preset", "ultrafast"},
  {"threads", "1"},
  {"owf", "0"},
  {"wpp", "0"},
  {"gop", "0"},
  {"qp", "27"},
  {"rd", "5"},
  {"intra-chroma-search", "1"},
  {"rdoq", "0"},
  {"signhide", "0"},
  {"transform-skip", "0"},
  {"vaq", "0"},
  {"joint-intra", "1"},
};

/**
 * \brief Build a textured frame whose luma favours vertical directions while
 *        the chroma planes favour horizontal/diagonal directions, forcing the
 *        joint search to consider non-derived chroma choices.
 */
static void make_frame(kvz_picture *pic, int frame_num)
{
  const int stride = pic->stride;
  const int stride_c = pic->stride >> 1;

  for (int y = 0; y < HEIGHT; ++y) {
    for (int x = 0; x < WIDTH; ++x) {
      // Strong vertical stripes with a moving diagonal component.
      int v = 128
            + 70 * (int)sin((x + frame_num * 3) * 0.45)
            + 25 * (int)sin((x + y) * 0.21)
            + 12 * (int)cos(y * 0.37 + frame_num);
      pic->y[y * stride + x] = (kvz_pixel)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
  }
  for (int y = 0; y < HEIGHT / 2; ++y) {
    for (int x = 0; x < WIDTH / 2; ++x) {
      // Horizontal structure in chroma: constant along x, varying along y.
      int u = 128 + 80 * (int)sin(y * 0.55 + frame_num * 2)
                + 20 * (int)cos((x - y) * 0.18);
      int v = 128 + 60 * (int)cos(y * 0.41 - frame_num)
                + 30 * (int)sin(x * 0.13 + y * 0.27);
      pic->u[y * stride_c + x] = (kvz_pixel)(u < 0 ? 0 : u > 255 ? 255 : u);
      pic->v[y * stride_c + x] = (kvz_pixel)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
  }
}

static int write_chunks(FILE *out, kvz_data_chunk *chunk)
{
  while (chunk) {
    if (fwrite(chunk->data, 1, chunk->len, out) != chunk->len) {
      return 0;
    }
    chunk = chunk->next;
  }
  return 1;
}

int main(int argc, char **argv)
{
  if (argc != 2) {
    fprintf(stderr, "Usage: %s <output.hevc>\n", argv[0]);
    return 1;
  }

  const kvz_api *api = kvz_api_get(8);
  if (!api) {
    fprintf(stderr, "8-bit Kvazaar API unavailable.\n");
    return 1;
  }

  kvz_config *cfg = api->config_alloc();
  if (!cfg || !api->config_init(cfg)) return 1;
  cfg->width = WIDTH;
  cfg->height = HEIGHT;
  for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
    if (!api->config_parse(cfg, options[i][0], options[i][1])) {
      fprintf(stderr, "Failed to parse %s=%s\n", options[i][0], options[i][1]);
      return 1;
    }
  }

  kvz_encoder *enc = api->encoder_open(cfg);
  if (!enc) {
    fprintf(stderr, "encoder_open rejected the joint-intra configuration.\n");
    return 1;
  }

  FILE *out = fopen(argv[1], "wb");
  if (!out) {
    fprintf(stderr, "Cannot open %s for writing.\n", argv[1]);
    return 1;
  }

  int frames_out = 0;
  for (int n = 0; n < NUM_FRAMES; ++n) {
    kvz_picture *pic = api->picture_alloc(WIDTH, HEIGHT);
    if (!pic) return 1;
    make_frame(pic, n);

    kvz_data_chunk *chunks = NULL;
    uint32_t len = 0;
    if (!api->encoder_encode(enc, pic, &chunks, &len, NULL, NULL, NULL)) {
      fprintf(stderr, "Encode failed on frame %d.\n", n);
      return 1;
    }
    if (chunks) {
      if (!write_chunks(out, chunks)) return 1;
      api->chunk_free(chunks);
      ++frames_out;
    }
    api->picture_free(pic);
  }

  // Flush.
  for (;;) {
    kvz_data_chunk *chunks = NULL;
    uint32_t len = 0;
    if (!api->encoder_encode(enc, NULL, &chunks, &len, NULL, NULL, NULL)) {
      return 1;
    }
    if (!chunks) break;
    if (!write_chunks(out, chunks)) return 1;
    api->chunk_free(chunks);
    ++frames_out;
  }

  kvz_joint_intra_stats_t stats;
  if (kvz_joint_intra_get_stats(enc, &stats)) {
    printf("joint_intra_demo frames=%d decisions=%llu trials=%llu sse=%llu\n",
           frames_out,
           (unsigned long long)stats.decisions,
           (unsigned long long)stats.trials,
           (unsigned long long)stats.sse);
  }

  fclose(out);
  api->encoder_close(enc);
  api->config_destroy(cfg);
  return 0;
}
