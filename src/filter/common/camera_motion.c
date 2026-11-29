/*
 * Shared integer camera translation estimation for feedback filters.
 *
 * This source code is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#include "camera_motion.h"

#include <stdlib.h>

#define CAM_SHIFT_MAX 4
#define CAM_BORDER 4

static uint8_t f0r_cam_luma(uint32_t px)
{
  unsigned r = px & 0xffu;
  unsigned g = (px >> 8) & 0xffu;
  unsigned b = (px >> 16) & 0xffu;
  return (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8);
}

static int f0r_cam_abs(int v)
{
  return v < 0 ? -v : v;
}

int f0r_camera_translation(const uint32_t *prev, const uint32_t *current,
                           unsigned w, unsigned h, int *dx, int *dy)
{
  uint8_t *gray_prev, *gray_cur;
  unsigned x, y, count;
  int lo, hi, cdx, cdy;
  int best_dx = 0, best_dy = 0, best_man = 0;
  unsigned long best_sum, sum;

  if (dx) *dx = 0;
  if (dy) *dy = 0;
  if (!prev || !current || !dx || !dy)
    return 0;
  if (w < 9 || h < 9)
    return 0;

  gray_prev = (uint8_t *)malloc((size_t)w * h);
  gray_cur = (uint8_t *)malloc((size_t)w * h);
  if (!gray_prev || !gray_cur) {
    free(gray_prev);
    free(gray_cur);
    return 0;
  }
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) {
      gray_prev[y * w + x] = f0r_cam_luma(prev[y * w + x]);
      gray_cur[y * w + x] = f0r_cam_luma(current[y * w + x]);
    }

  lo = 255;
  hi = 0;
  for (y = CAM_BORDER; y < h - CAM_BORDER; y++)
    for (x = CAM_BORDER; x < w - CAM_BORDER; x++) {
      int v = gray_prev[y * w + x];
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
  if (hi - lo < 16) {
    free(gray_prev);
    free(gray_cur);
    return 0;
  }

  best_sum = ~0ul;
  for (cdy = -CAM_SHIFT_MAX; cdy <= CAM_SHIFT_MAX; cdy++)
    for (cdx = -CAM_SHIFT_MAX; cdx <= CAM_SHIFT_MAX; cdx++) {
      int man = f0r_cam_abs(cdx) + f0r_cam_abs(cdy);
      sum = 0;
      for (y = CAM_BORDER; y < h - CAM_BORDER; y++) {
        const uint8_t *row_cur = gray_cur + y * w;
        const uint8_t *row_prev = gray_prev + (y - cdy) * w;
        for (x = CAM_BORDER; x < w - CAM_BORDER; x++)
          sum += (unsigned)f0r_cam_abs((int)row_cur[x] - (int)row_prev[x - cdx]);
      }
      if (sum < best_sum ||
          (sum == best_sum &&
           (man < best_man ||
            (man == best_man &&
             (cdy < best_dy || (cdy == best_dy && cdx < best_dx)))))) {
        best_sum = sum;
        best_dx = cdx;
        best_dy = cdy;
        best_man = man;
      }
    }

  free(gray_prev);
  free(gray_cur);

  count = (w - 2 * CAM_BORDER) * (h - 2 * CAM_BORDER);
  if (best_sum > 12ul * count)
    return 0;

  *dx = best_dx;
  *dy = best_dy;
  return 1;
}
