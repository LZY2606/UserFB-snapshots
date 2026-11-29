/*
 * Shared integer camera translation estimation for feedback filters.
 *
 * This source code is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef F0R_CAMERA_MOTION_H
#define F0R_CAMERA_MOTION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Estimate the integer camera translation between two consecutive raw
 * input frames.
 *
 * Both frames must be complete, tightly packed RGBA8888 buffers of
 * w*h pixels (red in the least significant byte, alpha ignored).
 *
 * On success the result means: current(x, y) corresponds to
 * prev(x - dx, y - dy), i.e. the scene content moved by (dx, dy).
 * Every candidate shift with dx and dy in [-4, 4] is tried over the
 * common region x in [4, w-4), y in [4, h-4) using the luma
 * (77*R + 150*G + 29*B + 128) >> 8.  The shift with the smallest sum
 * of absolute luma differences wins; ties are broken by ascending
 * |dx|+|dy|, then ascending dy, then ascending dx.
 *
 * Returns 1 when the match is trustworthy, 0 otherwise.  The match is
 * not trustworthy when the best average difference is greater than
 * 12, when the luma range of prev over the compared region is smaller
 * than 16, or when either dimension is smaller than 9.  On failure
 * both *dx and *dy are set to 0.  The result is deterministic.
 */
int f0r_camera_translation(const uint32_t *prev, const uint32_t *current,
                           unsigned w, unsigned h, int *dx, int *dy);

#ifdef __cplusplus
}
#endif

#endif /* F0R_CAMERA_MOTION_H */
