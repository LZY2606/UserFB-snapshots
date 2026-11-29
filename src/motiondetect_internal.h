/*
 *  motiondetect_internal.h
 *
 *  Copyright (C) Georg Martius - February 2011
 *   georg dot martius at web dot de
 *  Copyright (C) Alexey Osipov - Jule 2011
 *   simba at lerlan dot ru
 *   speed optimizations (threshold, spiral, SSE, asm)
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

#ifndef MOTIONDETECT_INTERNAL_H
#define MOTIONDETECT_INTERNAL_H

#include "motiondetect.h"
#include "vidstab_api.h"
/* type for a function that calculates the transformation of a certain field
 */
typedef LocalMotion (*calcFieldTransFunc)(VSMotionDetect*, VSMotionDetectFields*,
                                          const Field*, int);

/* type for a function that calculates the contrast of a certain field
 */
typedef double (*contrastSubImgFunc)(VSMotionDetect*, const Field*);


VS_API int initFields(VSMotionDetect* md, VSMotionDetectFields* fs,
               int fieldSize, int maxShift, int stepSize, short border,
               int spacing, double contrastThreshold );

VS_API double contrastSubImgPlanar(VSMotionDetect* md, const Field* field);
VS_API double contrastSubImgPacked(VSMotionDetect* md, const Field* field);
/** true when the reference frame (md->prev) has excluded pixels */
VS_API int vsMotionDetectHasPrevMask(const VSMotionDetect* md);

/** value of the reference-frame mask at (x,y); 1 when there is none */
VS_API int vsMotionDetectPrevMaskAt(const VSMotionDetect* md, int x, int y);

/** true when the current frame (md->currorig) has excluded pixels */
VS_API int vsMotionDetectHasCurrMask(const VSMotionDetect* md);

/** value of the current-frame mask at (x,y); 1 when there is none */
VS_API int vsMotionDetectCurrMaskAt(const VSMotionDetect* md, int x, int y);

/** direct view of the stored reference mask, for tests and diagnostics.
 *  *stride receives the row stride in bytes; returns NULL when the reference
 *  frame is fully valid. */
VS_API const uint8_t* vsMotionDetectGetPrevMask(const VSMotionDetect* md, int* stride);

/** Michelson contrast of a field over the current-frame mask's valid pixels;
 * 0 if fewer than half of the field's pixels are valid. */
VS_API double contrastSubImgMasked(const VSMotionDetect* md, unsigned char* const I,
                                   const Field* field, int linesize, int height,
                                   int bytesPerPixel, int channelOffset);

/// \param linesize distance between two rows in BYTES (see vidstabdefines.h)
/// \param bytesPerPixel distance between two pixels in bytes, 1 for planar
VS_API double contrastSubImg(unsigned char* const I, const Field* field,
                      int linesize, int height, int bytesPerPixel);


VS_API int cmp_contrast_idx(const void *ci1, const void* ci2);
VS_API VSVector selectfields(VSMotionDetect* md, VSMotionDetectFields* fields,
                      contrastSubImgFunc contrastfunc);

VS_API LocalMotion calcFieldTransPlanar(VSMotionDetect* md, VSMotionDetectFields* fields,
                                 const Field* field, int fieldnum);
VS_API LocalMotion calcFieldTransPacked(VSMotionDetect* md, VSMotionDetectFields* fields,
                                 const Field* field, int fieldnum);
VS_API LocalMotions calcTransFields(VSMotionDetect* md, VSMotionDetectFields* fields,
                             calcFieldTransFunc fieldfunc,
                             contrastSubImgFunc contrastfunc);


VS_API void drawFieldScanArea(VSMotionDetect* md, const LocalMotion* motion, int maxShift);
VS_API void drawField(VSMotionDetect* md, const LocalMotion* motion, short box);
VS_API void drawFieldTrans(VSMotionDetect* md, const LocalMotion* motion, int color);
/* Overlay drawing. \param linesize distance between two rows in BYTES,
   \param width,height frame dimensions in PIXELS. Shapes are clipped to the
   frame. bytesPerPixel selects the layout: 1 draws into a planar luma plane,
   3 or 4 into a packed pixel (alpha of a 4 byte pixel is left untouched).
   Colours are grey levels, so packed channel order does not matter. */
VS_API void drawHLine(unsigned char* I, int linesize, int width, int height,
               int bytesPerPixel, int x, int y, int length, unsigned char color);
VS_API void drawVLine(unsigned char* I, int linesize, int width, int height,
               int bytesPerPixel, int x, int y, int length, unsigned char color);

VS_API void drawBox(unsigned char* I, int linesize, int width, int height, int bytesPerPixel,
             int x, int y, int sizex, int sizey, unsigned char color);
VS_API void drawRectangle(unsigned char* I, int linesize, int width, int height, int bytesPerPixel,
                   int x, int y, int sizex, int sizey, unsigned char color);

VS_API void drawLine(unsigned char* I, int linesize, int width, int height, int bytesPerPixel,
              Vec* a, Vec* b, int thickness, unsigned char color);

/// \param linesize1,linesize2 distance between two rows in BYTES of I1 resp. I2
/// \param bytesPerPixel distance between two pixels in bytes, 1 for planar
VS_API unsigned int compareSubImg_thr(unsigned char* const I1, unsigned char* const I2,
                               const Field* field, int linesize1, int linesize2, int height,
                               int bytesPerPixel,
                               int d_x, int d_y, unsigned int threshold);

/** mask-aware counterpart of compareSubImg_thr().  I1 is the current frame,
 *  I2 the reference and (d_x,d_y) the displacement applied to the reference
 *  (the pair is I1(p) against I2(p+d)).  Only pairs whose current position is
 *  valid in the current-frame mask and whose shifted position is valid in the
 *  reference-frame mask are summed; the result is the mean absolute difference
 *  per valid pixel as a double, or -1.0 when fewer than half of the field's
 *  pixels are valid pairs.  bytesPerPixel channels per pixel are summed, as in
 *  compareSubImg_thr(); for packed data the caller averages the three
 *  per-channel means. */
VS_API double compareSubImgMasked(const VSMotionDetect* md,
                                  unsigned char* const I1, unsigned char* const I2,
                                  const Field* field, int linesize1, int linesize2,
                                  int height, int bytesPerPixel,
                                  int d_x, int d_y);

#endif  /* MOTIONDETECT_INTERNAL_H */

/*
 * Local variables:
 *   c-file-style: "stroustrup"
 *   c-file-offsets: ((case-label . *) (statement-case-intro . *))
 *   indent-tabs-mode: nil
 *   c-basic-offset: 2 t
 * End:
 *
 * vim: expandtab shiftwidth=2:
 */
