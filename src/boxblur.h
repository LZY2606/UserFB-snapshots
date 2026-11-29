/*
 *  transformtype.h
 *
 *  Copyright (C) Georg Martius - July 2011
 *   georg dot martius at web dot de
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  This file is part of vid.stab video stabilization library
 *
 *  vid.stab is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU Lesser General Public License as published
 *  by the Free Software Foundation; either version 2.1 of the License, or
 *  (at your option) any later version.
 *
 *  vid.stab is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public License
 *  along with vid.stab; see the file COPYING.LESSER.  If not, see
 *  <https://www.gnu.org/licenses/>.
 *
 */
#ifndef __BOXBLUR_H
#define __BOXBLUR_H

#include "frameinfo.h"
#include "vidstab_api.h"
/** BoxBlurColor     - blur also color channels,
    BoxBlurKeepColor - copy original color channels
    BoxBlurNoColor   - do not touch color channels in dest
*/
typedef enum _BoxBlurColorMode { BoxBlurColor, BoxBlurKeepColor, BoxBlurNoColor} BoxBlurColorMode ;

/** performs a boxblur operation on src and stores results in dest.
 * It uses an accumulator method and separate horizontal and vertical runs
 * @param buffer may be given for intermediate results.
 *            If 0 then it is locally malloced
 * @param size of bluring kernel, (min 3 and it is made odd)
 * @param onlyLumincance if true color planes stay untouched
 */
VS_API void boxblurPlanar(VSFrame* dest, const VSFrame* src,
    VSFrame* buffer, const VSFrameInfo* fi,
    unsigned int size, BoxBlurColorMode colormode);

/** performs a boxblur of the luminance plane that ignores pixels excluded by
 * a validity mask.
 *
 * Only PF_GRAY8 and PF_YUV420P are supported; any other format returns
 * VS_ERROR without touching the buffers.  dest, src and buffer must be
 * non-overlapping frames supplied by the caller; only plane 0 (luminance) of
 * dest is written, chroma and row padding are left untouched.
 *
 * The kernel size, edge replication and the horizontal-then-vertical passes
 * are exactly those of boxblurPlanar().  In each pass a window accumulates
 * only positions where the original mask is nonzero and divides by the number
 * of such samples (integer division).  A pixel whose own mask entry is zero,
 * or whose window holds no valid sample, becomes 0.  The vertical pass
 * selects its intermediate samples with the same original mask.
 *
 * A NULL mask means every pixel is valid.  A mask whose entries are all
 * nonzero (and a NULL mask) produces exactly the luminance of
 * boxblurPlanar(..., BoxBlurNoColor).  For size < 2 the valid luminance is
 * copied and excluded pixels are zeroed.
 *
 * @param validity per-pixel mask, same width/height as the luminance plane;
 *                 nonzero means valid
 * @param validityStride distance in BYTES between two mask rows, must be at
 *                 least fi->width when validity is not NULL (ignored for NULL)
 * @return VS_OK on success, VS_ERROR on an invalid call
 */
VS_API int boxblurPlanarMasked(VSFrame* dest, const VSFrame* src,
    VSFrame* buffer, const VSFrameInfo* fi,
    unsigned int size, const uint8_t* validity, int validityStride);

#endif
