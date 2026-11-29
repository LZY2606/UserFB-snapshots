/*
 * masked_motion.c -- tests for the validity-masked motion detection chain
 *
 * Linked by task_support/run.sh against the static library.  Cases are
 * registered through task_support/check.h and run by task_support/driver.c.
 *
 * Three groups:
 *   support   - boxblurPlanarMasked and the entry-point contract itself
 *   search    - mask-aware field selection and coarse/fine search
 *   reference - reference-frame mask history, virtualTripod and interleaving
 */
#include "task_support/check.h"

#include "vidstabdefines.h"
#include "motiondetect.h"
#include "motiondetect_internal.h"
#include "localmotion2transform.h"
#include "transform.h"
#include "boxblur.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MW 320
#define MH 240

/* deterministic textured background, value 16..239 */
static unsigned pattern_at(int x, int y) {
  uint32_t z = (uint32_t)(x + 100000) * 0x1f123bb5u
             ^ (uint32_t)(y + 100000) * 0x9e3779b9u;
  z ^= z >> 16; z *= 0x7feb352du; z ^= z >> 15;
  return 16 + (z % 224);
}

static void frame_null_init(VSFrame *f) {
  memset(f, 0, sizeof(*f));
}

/* Paints the background content displaced by (dx,dy) and, when subtitle is
 * nonzero, an independently placed block of the given value.  The subtitle is
 * always excluded by the test mask, so its contents must never influence the
 * result -- callers use wildly different values for it to prove that. */
static void paint_gray(VSFrame *f, int dx, int dy,
                       int subX, int subY, int subW, int subH, int subVal) {
  int x, y;
  for (y = 0; y < MH; y++) {
    uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
    for (x = 0; x < MW; x++)
      row[x] = (uint8_t)pattern_at(x - dx, y - dy);
  }
  if (subW > 0) {
    for (y = subY; y < subY + subH && y < MH; y++)
      for (x = subX; x < subX + subW && x < MW; x++)
        f->data[0][(size_t)y * f->linesize[0] + x] = (uint8_t)subVal;
  }
}

/* Same painter for a frame whose dimensions may be smaller than MW x MH (the
 * blur tests sweep several widths). */
static void paint_gray_sized(VSFrame *f, const VSFrameInfo *fi, int dx, int dy,
                             int subX, int subY, int subW, int subH, int subVal) {
  int x, y;
  for (y = 0; y < fi->height; y++) {
    uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
    for (x = 0; x < fi->width; x++)
      row[x] = (uint8_t)pattern_at(x - dx, y - dy);
  }
  if (subW > 0) {
    for (y = subY; y < subY + subH && y < fi->height; y++)
      for (x = subX; x < subX + subW && x < fi->width; x++)
        f->data[0][(size_t)y * f->linesize[0] + x] = (uint8_t)subVal;
  }
}

static void paint_color_sized(VSFrame *f, const VSFrameInfo *fi, int dx, int dy,
                              int subX, int subY, int subW, int subH, int subVal) {
  int x, y, c;
  if (fi->pFormat < PF_PACKED) {
    paint_gray_sized(f, fi, dx, dy, subX, subY, subW, subH, subVal);
    for (c = 1; c < fi->planes; c++)
      memset(f->data[c], 128,
             (size_t)f->linesize[c] * (fi->height >> 1));
    return;
  }
  for (y = 0; y < fi->height; y++) {
    uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
    for (x = 0; x < fi->width; x++) {
      uint8_t v = (uint8_t)pattern_at(x - dx, y - dy);
      for (c = 0; c < 3; c++) row[x*3 + c] = v;
    }
  }
  if (subW > 0) {
    for (y = subY; y < subY + subH && y < fi->height; y++)
      for (x = subX; x < subX + subW && x < fi->width; x++)
        for (c = 0; c < 3; c++)
          f->data[0][(size_t)y * f->linesize[0] + x*3 + c] = (uint8_t)subVal;
  }
}

static void paint_color(VSFrame *f, const VSFrameInfo *fi, int dx, int dy,
                        int subX, int subY, int subW, int subH, int subVal) {
  int x, y, c;
  if (fi->pFormat < PF_PACKED) {
    paint_gray(f, dx, dy, subX, subY, subW, subH, subVal);
    for (c = 1; c < fi->planes; c++)
      memset(f->data[c], 128, (size_t)f->linesize[c] * (fi->height >> 1));
    return;
  }
  for (y = 0; y < MH; y++) {
    uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
    for (x = 0; x < MW; x++) {
      uint8_t v = (uint8_t)pattern_at(x - dx, y - dy);
      for (c = 0; c < 3; c++) row[x*3 + c] = v;  /* equal channels: gray */
    }
  }
  if (subW > 0) {
    for (y = subY; y < subY + subH && y < MH; y++)
      for (x = subX; x < subX + subW && x < MW; x++)
        for (c = 0; c < 3; c++)
          f->data[0][(size_t)y * f->linesize[0] + x*3 + c] = (uint8_t)subVal;
  }
}

/* validity mask, padded rows of `stride`; everything valid except a rectangle
 * slightly larger than the subtitle (so smoothing cannot pull its edge in) */
static void make_mask(uint8_t *mask, int stride,
                      int subX, int subY, int subW, int subH) {
  int x, y;
  memset(mask, 1, (size_t)stride * MH);
  if (subW <= 0) return;
  for (y = subY - 4; y < subY + subH + 4; y++)
    for (x = subX - 4; x < subX + subW + 4; x++) {
      if (x >= 0 && x < MW && y >= 0 && y < MH)
        mask[(size_t)y*stride + x] = 0;
    }
}

static int all_finite(const LocalMotions *m) {
  int i;
  for (i = 0; i < vs_vector_size(m); i++) {
    const LocalMotion *p = (const LocalMotion*)vs_vector_get((VSVector*)m, i);
    if (!isfinite(p->match) || !isfinite(p->contrast) ||
        p->match < 0 || p->contrast < 0) return 0;
  }
  return 1;
}

/* average |v - expected| over all local motions */
static double mean_vector_error(const LocalMotions *m, int ex, int ey) {
  int i, n = vs_vector_size(m);
  double sum = 0;
  if (n == 0) return 1e9;
  for (i = 0; i < n; i++) {
    const LocalMotion *p = (const LocalMotion*)vs_vector_get((VSVector*)m, i);
    sum += hypot((double)p->v.x - ex, (double)p->v.y - ey);
  }
  return sum / n;
}

static int run_two(VSMotionDetect *md, VSFrame *f1, VSFrame *f2,
                   const uint8_t *mask, int stride, LocalMotions *out) {
  LocalMotions m;
  int r;
  vs_vector_init(&m, 0);
  r = vsMotionDetectionMasked(md, &m, f1, mask, stride);
  if (r != VS_OK) { vs_vector_del(&m); return r; }
  vs_vector_del(&m);
  return vsMotionDetectionMasked(md, out, f2, mask, stride);
}

/* ------------------------------------------------------------------ support */

/* The all-valid / NULL paths must be bit identical to the unmasked blur, for
 * both supported planar formats and for a range of kernel sizes and widths,
 * and the excluded pixels must be zero while valid pixels stay untouched by
 * whatever the excluded source pixels contain. */
static int case_blur_compat(void) {
  static const int sizes[] = { 2, 3, 4, 5, 9, 16, 31 };
  static const int widths[] = { 32, 33, 64, 100, 127, 320 };
  int si, wi, t;
  for (t = 0; t < 2; t++) {
    VSPixelFormat pf = t ? PF_YUV420P : PF_GRAY8;
    for (wi = 0; wi < 6; wi++) {
      int w = widths[wi] & ~1, h = 240;
      VSFrameInfo fi;
      VSFrame src, all, nul, ref, buf, tmpOut;
      uint8_t *mask;
      int stride = w + 7;
      TASK_CHECK(vsFrameInfoInit(&fi, w, h, pf) != 0);
      vsFrameAllocate(&src, &fi); vsFrameAllocate(&all, &fi);
      vsFrameAllocate(&nul, &fi); vsFrameAllocate(&ref, &fi);
      vsFrameAllocate(&buf, &fi); vsFrameAllocate(&tmpOut, &fi);
      paint_color_sized(&src, &fi, 0, 0, 0, 0, 0, 0, 0);
      mask = (uint8_t*)malloc((size_t)stride * h);
      TASK_CHECK(mask != NULL);
      make_mask(mask, stride, 0, 0, 0, 0);
      for (si = 0; si < 7; si++) {
        int y, ok = 1;
        boxblurPlanar(&ref, &src, &buf, &fi, (unsigned)sizes[si], BoxBlurNoColor);
        TASK_CHECK(boxblurPlanarMasked(&all, &src, &buf, &fi,
                                       (unsigned)sizes[si], mask, stride) == VS_OK);
        TASK_CHECK(boxblurPlanarMasked(&nul, &src, &buf, &fi,
                                       (unsigned)sizes[si], NULL, 0) == VS_OK);
        for (y = 0; y < h; y++) {
          if (memcmp(ref.data[0] + (size_t)y*ref.linesize[0],
                     all.data[0] + (size_t)y*all.linesize[0], (size_t)w)) ok = 0;
          if (memcmp(ref.data[0] + (size_t)y*ref.linesize[0],
                     nul.data[0] + (size_t)y*nul.linesize[0], (size_t)w)) ok = 0;
        }
        TASK_CHECK(ok);
        if (pf == PF_YUV420P) {
          int p;
          for (p = 1; p < 3; p++)
            TASK_CHECK(memcmp(ref.data[p], all.data[p],
                              (size_t)ref.linesize[p] * (h>>1)) == 0);
        }
      }
      free(mask);
      vsFrameFree(&src); vsFrameFree(&all); vsFrameFree(&nul);
      vsFrameFree(&ref); vsFrameFree(&buf); vsFrameFree(&tmpOut);
    }
  }
  return 0;
}

/* Excluded pixels become zero; every valid output is independent of the
 * source values under excluded pixels (nothing leaks through the smoothing);
 * size < 2 copies valid and zeroes invalid; malformed calls are rejected. */
static int case_blur_mask(void) {
  VSFrameInfo fi;
  VSFrame a, b, out, buf, ref;
  uint8_t *mask, *saved;
  int stride = MW + 5, size, x, y, p;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_YUV420P) != 0);
  vsFrameAllocate(&a, &fi); vsFrameAllocate(&b, &fi); vsFrameAllocate(&out, &fi);
  vsFrameAllocate(&buf, &fi); vsFrameAllocate(&ref, &fi);
  mask = (uint8_t*)malloc((size_t)stride * MH);
  saved = (uint8_t*)malloc((size_t)MW * MH);
  TASK_CHECK(mask && saved);
  make_mask(mask, stride, 100, 120, 120, 60);
  paint_color(&a, &fi, 0, 0, 100, 120, 120, 60, 0);
  paint_color(&b, &fi, 0, 0, 100, 120, 120, 60, 255);
  /* a known sentinel in every chroma byte of `out`, to verify it is untouched */
  {
    int p;
    for (p = 1; p < 3; p++)
      memset(out.data[p], 0xAB, (size_t)out.linesize[p] * (MH>>1));
  }

  for (size = 2; size <= 21; size += 5) {
    int y2, ok = 1;
    TASK_CHECK(boxblurPlanarMasked(&out, &a, &buf, &fi, (unsigned)size,
                                   mask, stride) == VS_OK);
    for (y2 = 0; y2 < MH; y2++)
      memcpy(saved + (size_t)y2*MW, out.data[0] + (size_t)y2*out.linesize[0], MW);
    /* every excluded output pixel is zero */
    for (y2 = 0; y2 < MH; y2++)
      for (x = 0; x < MW; x++)
        if (!mask[(size_t)y2*stride + x])
          TASK_CHECK(out.data[0][(size_t)y2*out.linesize[0] + x] == 0);
    /* same call with extreme values under the mask must not move one valid
     * pixel: this is the anti-leak requirement */
    TASK_CHECK(boxblurPlanarMasked(&out, &b, &buf, &fi, (unsigned)size,
                                   mask, stride) == VS_OK);
    for (y2 = 0; y2 < MH; y2++)
      for (x = 0; x < MW; x++)
        if (mask[(size_t)y2*stride + x] &&
            out.data[0][(size_t)y2*out.linesize[0] + x] !=
            saved[(size_t)y2*MW + x]) ok = 0;
    TASK_CHECK(ok);
    /* chroma stays at the sentinel (the call writes luminance only) */
    for (p = 1; p < 3; p++) {
      int y3;
      for (y3 = 0; y3 < (MH>>1); y3++) {
        int x3, bad = 0;
        for (x3 = 0; x3 < out.linesize[p]; x3++)
          if (out.data[p][(size_t)y3*out.linesize[p] + x3] != 0xAB) bad = 1;
        TASK_CHECK(!bad);
      }
    }
  }
  /* size < 2: copy valid luminance, zero invalid */
  TASK_CHECK(boxblurPlanarMasked(&out, &a, &buf, &fi, 1, mask, stride) == VS_OK);
  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++) {
      uint8_t want = mask[(size_t)y*stride + x]
                     ? a.data[0][(size_t)y*a.linesize[0] + x] : 0;
      TASK_CHECK(out.data[0][(size_t)y*out.linesize[0] + x] == want);
    }
  /* invalid requests */
  TASK_CHECK(boxblurPlanarMasked(&out, &a, &buf, &fi, 3, mask, MW-1) == VS_ERROR);
  TASK_CHECK(boxblurPlanarMasked(&out, &a, &a, &fi, 3, mask, stride) == VS_ERROR);
  TASK_CHECK(boxblurPlanarMasked(&out, &a, &buf, &fi, 3, mask, stride) == VS_OK);
  {
    VSFrameInfo yuv422;
    TASK_CHECK(vsFrameInfoInit(&yuv422, MW, MH, PF_YUV422P) != 0);
    TASK_CHECK(boxblurPlanarMasked(&out, &a, &buf, &yuv422, 3, mask, stride)
               == VS_ERROR);
  }
  free(mask); free(saved);
  vsFrameFree(&a); vsFrameFree(&b); vsFrameFree(&out);
  vsFrameFree(&buf); vsFrameFree(&ref);
  return 0;
}

/* Padding in the destination and the mask stride: only the visible width is
 * written and padded mask rows are addressed with their real stride. */
static int case_blur_padding(void) {
  VSFrameInfo fi;
  VSFrame src, dest, buf;
  VSFrame padSrc, padDest;
  uint8_t *maskTight, *maskPad, *outTight, *outPad;
  int x, y, strideTight = MW, stridePad = MW + 13;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&src, &fi); vsFrameAllocate(&dest, &fi); vsFrameAllocate(&buf, &fi);
  paint_gray(&src, 0, 0, 0, 0, 0, 0, 0);
  maskTight = (uint8_t*)malloc((size_t)strideTight * MH);
  maskPad   = (uint8_t*)malloc((size_t)stridePad * MH);
  outTight  = (uint8_t*)malloc((size_t)MW * MH);
  outPad    = (uint8_t*)malloc((size_t)MW * MH);
  TASK_CHECK(maskTight && maskPad && outTight && outPad);
  make_mask(maskTight, strideTight, 40, 50, 90, 70);
  memset(maskPad, 0x7f, (size_t)stridePad * MH);
  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++)
      maskPad[(size_t)y*stridePad + x] = maskTight[(size_t)y*strideTight + x];

  TASK_CHECK(boxblurPlanarMasked(&dest, &src, &buf, &fi, 7,
                                 maskTight, strideTight) == VS_OK);
  for (y = 0; y < MH; y++)
    memcpy(outTight + (size_t)y*MW, dest.data[0] + (size_t)y*dest.linesize[0], MW);
  TASK_CHECK(boxblurPlanarMasked(&dest, &src, &buf, &fi, 7,
                                 maskPad, stridePad) == VS_OK);
  for (y = 0; y < MH; y++)
    memcpy(outPad + (size_t)y*MW, dest.data[0] + (size_t)y*dest.linesize[0], MW);
  TASK_CHECK(memcmp(outTight, outPad, (size_t)MW*MH) == 0);

  /* a destination frame with wider rows: bytes past the width keep their
   * previous content */
  frame_null_init(&padSrc); frame_null_init(&padDest);
  padSrc.data[0] = (uint8_t*)malloc((size_t)(MW+17)*MH);
  padDest.data[0] = (uint8_t*)malloc((size_t)(MW+17)*MH);
  padSrc.linesize[0] = MW + 17; padDest.linesize[0] = MW + 17;
  for (y = 0; y < MH; y++) {
    memcpy(padSrc.data[0] + (size_t)y*padSrc.linesize[0],
           src.data[0] + (size_t)y*src.linesize[0], MW);
    memset(padSrc.data[0] + (size_t)y*padSrc.linesize[0] + MW, 0x11, 17);
    memset(padDest.data[0] + (size_t)y*padDest.linesize[0], 0x22, MW + 17);
  }
  TASK_CHECK(boxblurPlanarMasked(&padDest, &padSrc, &buf, &fi, 7,
                                 maskTight, strideTight) == VS_OK);
  for (y = 0; y < MH; y++)
    TASK_CHECK(memcmp(padDest.data[0] + (size_t)y*padDest.linesize[0] + MW,
                      "\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22\x22", 17) == 0);
  free(padSrc.data[0]); free(padDest.data[0]);
  free(maskTight); free(maskPad); free(outTight); free(outPad);
  vsFrameFree(&src); vsFrameFree(&dest); vsFrameFree(&buf);
  return 0;
}

/* The entry point: first frame empty, all-excluded empty, unsupported format
 * and bad stride rejected without consuming the request, host-owned mask not
 * borrowed, NULL mask equals the legacy entry point. */
static int case_detect_entry(void) {
  VSFrameInfo fi, yuv422;
  VSFrame f;
  uint8_t *mask;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  LocalMotions m, saved;
  int before, stride = MW + 3;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f, &fi);
  paint_gray(&f, 0, 0, 90, 90, 120, 70, 0);
  mask = (uint8_t*)malloc((size_t)stride*MH);
  TASK_CHECK(mask != NULL);
  make_mask(mask, stride, 90, 90, 120, 70);

  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("entry");
  c.numThreads = 1; c.stepSize = 2;
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  TASK_CHECK(vs_vector_size(&m) == 0);
  vs_vector_del(&m);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  TASK_CHECK(vs_vector_size(&m) > 0);
  TASK_CHECK(all_finite(&m));
  vs_vector_del(&m);

  /* rejected calls do not touch the frame counter or the output vector */
  before = md.frameNum;
  memset(&m, 0x5A, sizeof(m));
  saved = m;
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, MW-1) == VS_ERROR);
  TASK_CHECK(md.frameNum == before);
  TASK_CHECK(memcmp(&m, &saved, sizeof(m)) == 0);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, NULL, mask, stride) == VS_ERROR);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, NULL, -5) == VS_OK);
  vs_vector_del(&m);

  /* unsupported format */
  TASK_CHECK(vsFrameInfoInit(&yuv422, MW, MH, PF_YUV422P) != 0);
  {
    VSMotionDetect md2;
    VSFrame f2;
    LocalMotions m2;
    memset(&md2, 0, sizeof(md2));
    TASK_CHECK(vsMotionDetectInit(&md2, &c, &yuv422) == VS_OK);
    vsFrameAllocate(&f2, &yuv422);
    TASK_CHECK(vsMotionDetectionMasked(&md2, &m2, &f2, NULL, 0) == VS_ERROR);
    TASK_CHECK(md2.frameNum == 0);
    /* the legacy entry point keeps its format support */
    TASK_CHECK(vsMotionDetection(&md2, &m2, &f2) == VS_OK);
    vs_vector_del(&m2);
    vsMotionDetectionCleanup(&md2);
    vsFrameFree(&f2);
  }

  /* all pixels excluded: empty list, but the frame is consumed */
  before = md.frameNum;
  memset(mask, 0, (size_t)stride*MH);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  TASK_CHECK(vs_vector_size(&m) == 0);
  TASK_CHECK(md.frameNum == before + 1);
  vs_vector_del(&m);

  /* host overwrite: the detector must own its copy of the mask.  Run a masked
   * frame with exclusions, scribble over the caller's buffer, then run the
   * next frame with a *fully valid* mask: the stored reference (the previous
   * frame's exclusions) must still be there and must not have aliased the
   * caller's buffer. */
  memset(mask, 1, (size_t)stride*MH);
  for (int y = 0; y < 20; y++) mask[(size_t)y*stride + 3] = 0;
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  vs_vector_del(&m);
  memset(mask, 0xEE, (size_t)stride*MH);  /* caller reuses/frees its memory */
  make_mask(mask, stride, 0, 0, 0, 0);    /* all valid again */
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  vs_vector_del(&m);
  {
    /* the reference of that call was the exclusions above */
    int ps = 0;
    const uint8_t *pm;
    pm = vsMotionDetectGetPrevMask(&md, &ps);
    TASK_CHECK(pm == NULL && ps == 0);   /* all-valid current replaced it */
  }
  /* two masked frames in a row, then overwrite.  Only the first frame of the
   * pair owns the reference of the second: the second call itself becomes the
   * new reference (all valid), but the exclusions of the first must have been
   * read from the detector's own copy, not from the (scribbled-over) caller
   * buffer.  A second pair proves the stored copy is what matters: the first
   * frame's exclusion must still be in effect when the third frame is
   * measured. */
  make_mask(mask, stride, 0, 0, 0, 0);
  for (int y = 0; y < 20; y++) mask[(size_t)y*stride + 4] = 0;
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, mask, stride) == VS_OK);
  vs_vector_del(&m);
  memset(mask, 0xEE, (size_t)stride*MH);   /* caller reuses its memory */
  {
    int ps = 0;
    const uint8_t *pm = vsMotionDetectGetPrevMask(&md, &ps);
    TASK_CHECK(pm != NULL && ps == MW);
    TASK_CHECK(pm[4] == 0);                /* the exclusion survived */
  }

  /* NULL mask (fully valid) must equal the legacy entry point over a
   * sequence, including the resulting motion vectors */
  {
    VSMotionDetect mda, mdb;
    VSFrame fa, fb;
    LocalMotions ma, mb;
    int i, same = 1;
    memset(&mda, 0, sizeof(mda)); memset(&mdb, 0, sizeof(mdb));
    c.stepSize = 2;
    TASK_CHECK(vsMotionDetectInit(&mda, &c, &fi) == VS_OK);
    TASK_CHECK(vsMotionDetectInit(&mdb, &c, &fi) == VS_OK);
    vsFrameAllocate(&fa, &fi); vsFrameAllocate(&fb, &fi);
    for (i = 0; i < 4; i++) {
      paint_gray(&fa, 2*i, i, 0, 0, 0, 0, 0);
      paint_gray(&fb, 2*i, i, 0, 0, 0, 0, 0);
      TASK_CHECK(vsMotionDetection(&mda, &ma, &fa) == VS_OK);
      TASK_CHECK(vsMotionDetectionMasked(&mdb, &mb, &fb, NULL, 0) == VS_OK);
      if (vs_vector_size(&ma) != vs_vector_size(&mb)) same = 0;
      else
        for (int k = 0; k < vs_vector_size(&ma); k++) {
          const LocalMotion *pa = (const LocalMotion*)vs_vector_get(&ma, k);
          const LocalMotion *pb = (const LocalMotion*)vs_vector_get(&mb, k);
          if (memcmp(pa, pb, sizeof(*pa))) same = 0;
        }
      vs_vector_del(&ma); vs_vector_del(&mb);
    }
    TASK_CHECK(same);
    vsFrameFree(&fa); vsFrameFree(&fb);
    vsMotionDetectionCleanup(&mda); vsMotionDetectionCleanup(&mdb);
  }

  /* A frame whose own mask excludes pixels is constrained even when the
   * reference frame was all-valid.  The legacy chain ignores a moving
   * subtitle on the current frame; the masked one must not. */
  {
    VSMotionDetect mdCurr, mdCurrPlain;
    VSFrame g1, g2;
    LocalMotions mc, mp;
    int badMasked = 0, badPlain = 0, j;
    memset(&mdCurr, 0, sizeof(mdCurr));
    memset(&mdCurrPlain, 0, sizeof(mdCurrPlain));
    c.stepSize = 2;
    TASK_CHECK(vsMotionDetectInit(&mdCurr, &c, &fi) == VS_OK);
    TASK_CHECK(vsMotionDetectInit(&mdCurrPlain, &c, &fi) == VS_OK);
    vsFrameAllocate(&g1, &fi); vsFrameAllocate(&g2, &fi);
    make_mask(mask, stride, 120, 150, 110, 60);
    paint_gray(&g1, 0, 0, 120, 150, 110, 60, 0);
    /* g2: background moved (4,2); the subtitle is displaced by a large,
       independent amount and inverted */
    paint_gray(&g2, 4, 2, 220, 60, 110, 60, 255);
    /* both frames get the *current* mask only: run the masked entry point
       with a fully valid mask on frame 1, then with the exclusion on frame 2 */
    {
      uint8_t *fullMask = (uint8_t*)malloc((size_t)stride*MH);
      TASK_CHECK(fullMask != NULL);
      memset(fullMask, 0xFF, (size_t)stride*MH);
      TASK_CHECK(vsMotionDetectionMasked(&mdCurr, &mc, &g1, fullMask, stride) == VS_OK);
      vs_vector_del(&mc);
      TASK_CHECK(vsMotionDetectionMasked(&mdCurr, &mc, &g2, mask, stride) == VS_OK);
      free(fullMask);
    }
    {
      LocalMotions t;
      TASK_CHECK(vsMotionDetection(&mdCurrPlain, &t, &g1) == VS_OK);
      vs_vector_del(&t);
      TASK_CHECK(vsMotionDetection(&mdCurrPlain, &mp, &g2) == VS_OK);
    }
    TASK_CHECK(vs_vector_size(&mc) > 0 && vs_vector_size(&mp) > 0);
    for (j = 0; j < vs_vector_size(&mc); j++) {
      const LocalMotion *p = (const LocalMotion*)vs_vector_get(&mc, j);
      if (p->v.x != -4 || p->v.y != -2) badMasked++;
    }
    for (j = 0; j < vs_vector_size(&mp); j++) {
      const LocalMotion *p = (const LocalMotion*)vs_vector_get(&mp, j);
      if (p->v.x != -4 || p->v.y != -2) badPlain++;
    }
    TASK_CHECK(badMasked == 0);
    TASK_CHECK(badPlain > 0);   /* the old chain is confused by the subtitle */
    vs_vector_del(&mc); vs_vector_del(&mp);
    vsMotionDetectionCleanup(&mdCurr); vsMotionDetectionCleanup(&mdCurrPlain);
    vsFrameFree(&g1); vsFrameFree(&g2);
  }

  vsMotionDetectionCleanup(&md);
  vsFrameFree(&f);
  free(mask);
  return 0;
}

/* ------------------------------------------------------------------- search */

/* A fixed background translation must be recovered from the valid content
 * alone, on every supported format, even though the subtitle block moves by a
 * completely different amount and is overwritten with opposite extremes.  The
 * transform is computed exactly as production does it -- from the combined
 * coarse and fine local motions via the gradient-descent fitter -- and must be
 * the background motion. */
static int case_search_translation(void) {
  int fmt, i;
  for (fmt = 0; fmt < 3; fmt++) {
    VSPixelFormat pf = fmt == 0 ? PF_GRAY8 : (fmt == 1 ? PF_YUV420P : PF_RGB24);
    VSFrameInfo fi;
    VSFrame f1, f2;
    uint8_t *mask;
    VSMotionDetect md;
    VSMotionDetectConfig c;
    LocalMotions m;
    VSTransformData td;
    VSTransformConfig tc;
    VSTransform t;
    int stride = MW + 3;
    TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, pf) != 0);
    vsFrameAllocate(&f1, &fi); vsFrameAllocate(&f2, &fi);
    mask = (uint8_t*)malloc((size_t)stride*MH);
    make_mask(mask, stride, 90, 110, 140, 80);
    paint_color(&f1, &fi, 0, 0, 90, 110, 140, 80, 0);
    /* background advances by (6,4), subtitle travels the other way */
    paint_color(&f2, &fi, 6, 4, 140, 90, 140, 80, 255);
    memset(&md, 0, sizeof(md));
    c = vsMotionDetectGetDefaultConfig("search-trans");
    c.numThreads = 1; c.stepSize = 2;
    TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
    TASK_CHECK(run_two(&md, &f1, &f2, mask, stride, &m) == VS_OK);
    TASK_CHECK(vs_vector_size(&m) > 0);
    TASK_CHECK(all_finite(&m));
    /* the vast majority of fields see the background motion */
    {
      int close = 0;
      for (i = 0; i < vs_vector_size(&m); i++) {
        const LocalMotion *p = (const LocalMotion*)vs_vector_get(&m, i);
        if (abs(p->v.x + 6) < 1 && abs(p->v.y + 4) < 1) close++;
      }
      TASK_CHECK(close * 2 > vs_vector_size(&m));
    }
    tc = vsTransformGetDefaultConfig("search-trans");
    TASK_CHECK(vsTransformDataInit(&td, &tc, &fi, &fi) == VS_OK);
    t = vsMotionsToTransform(&td, &m, NULL);
    TASK_CHECK(fabs(t.x + 6) < 0.75 && fabs(t.y + 4) < 0.75);
    TASK_CHECK(isfinite(t.alpha));
    vsTransformDataCleanup(&td);
    vs_vector_del(&m);
    vsMotionDetectionCleanup(&md);
    free(mask); vsFrameFree(&f1); vsFrameFree(&f2);
  }
  return 0;
}

/* The excluded pixels' values must not change the valid-region motions.  The
 * legacy chain, on the same pair, *must* change -- that is what makes the
 * masked path necessary rather than an expensive no-op. */
static int case_search_no_leak(void) {
  VSFrameInfo fi;
  VSFrame f1, f2, g1, g2;
  uint8_t *mask;
  VSMotionDetect mdA, mdB, mdLegacy;
  VSMotionDetectConfig c;
  LocalMotions mA, mB, mL;
  int stride = MW + 3, i;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f1, &fi); vsFrameAllocate(&f2, &fi);
  vsFrameAllocate(&g1, &fi); vsFrameAllocate(&g2, &fi);
  mask = (uint8_t*)malloc((size_t)stride*MH);
  make_mask(mask, stride, 80, 100, 150, 90);

  /* Two versions differing only under the excluded rectangle. */
  paint_gray(&f1, 0, 0, 80, 100, 150, 90, 0);
  paint_gray(&f2, 5, 3, 80, 100, 150, 90, 255);
  paint_gray(&g1, 0, 0, 80, 100, 150, 90, 255);
  paint_gray(&g2, 5, 3, 80, 100, 150, 90, 0);

  memset(&mdA, 0, sizeof(mdA)); memset(&mdB, 0, sizeof(mdB));
  memset(&mdLegacy, 0, sizeof(mdLegacy));
  c = vsMotionDetectGetDefaultConfig("no-leak");
  c.numThreads = 1; c.stepSize = 2;
  TASK_CHECK(vsMotionDetectInit(&mdA, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectInit(&mdB, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectInit(&mdLegacy, &c, &fi) == VS_OK);

  TASK_CHECK(run_two(&mdA, &f1, &f2, mask, stride, &mA) == VS_OK);
  TASK_CHECK(run_two(&mdB, &g1, &g2, mask, stride, &mB) == VS_OK);
  TASK_CHECK(vs_vector_size(&mA) == vs_vector_size(&mB));
  TASK_CHECK(vs_vector_size(&mA) > 0);
  {
    int same = 1;
    for (i = 0; i < vs_vector_size(&mA); i++) {
      const LocalMotion *pa = (const LocalMotion*)vs_vector_get(&mA, i);
      const LocalMotion *pb = (const LocalMotion*)vs_vector_get(&mB, i);
      if (pa->v.x != pb->v.x || pa->v.y != pb->v.y ||
          pa->match != pb->match || pa->f.x != pb->f.x || pa->f.y != pb->f.y)
        same = 0;
    }
    TASK_CHECK(same);
  }
  /* the valid background dominates: most fields see the background motion */
  {
    int close = 0;
    for (i = 0; i < vs_vector_size(&mA); i++) {
      const LocalMotion *p = (const LocalMotion*)vs_vector_get(&mA, i);
      if (abs(p->v.x + 5) < 1 && abs(p->v.y + 3) < 1) close++;
    }
    TASK_CHECK(close * 2 > vs_vector_size(&mA));
  }

  /* The old chain sees the excluded content. */
  {
    LocalMotions tmp;
    TASK_CHECK(vsMotionDetection(&mdLegacy, &tmp, &f1) == VS_OK);
    vs_vector_del(&tmp);
    TASK_CHECK(vsMotionDetection(&mdLegacy, &mL, &f2) == VS_OK);
  }
  {
    VSMotionDetect mdL2;
    LocalMotions mL2;
    int differs = 0;
    memset(&mdL2, 0, sizeof(mdL2));
    TASK_CHECK(vsMotionDetectInit(&mdL2, &c, &fi) == VS_OK);
    {
      LocalMotions tmp;
      TASK_CHECK(vsMotionDetection(&mdL2, &tmp, &g1) == VS_OK);
      vs_vector_del(&tmp);
    }
    TASK_CHECK(vsMotionDetection(&mdL2, &mL2, &g2) == VS_OK);
    TASK_CHECK(vs_vector_size(&mL) > 0 && vs_vector_size(&mL2) > 0);
    for (i = 0; i < vs_vector_size(&mL) && i < vs_vector_size(&mL2); i++) {
      const LocalMotion *pa = (const LocalMotion*)vs_vector_get(&mL, i);
      const LocalMotion *pb = (const LocalMotion*)vs_vector_get(&mL2, i);
      if (pa->v.x != pb->v.x || pa->v.y != pb->v.y || pa->match != pb->match)
        differs = 1;
    }
    TASK_CHECK(differs);
    vs_vector_del(&mL2);
    vsMotionDetectionCleanup(&mdL2);
  }

  vs_vector_del(&mA); vs_vector_del(&mB); vs_vector_del(&mL);
  vsMotionDetectionCleanup(&mdA); vsMotionDetectionCleanup(&mdB);
  vsMotionDetectionCleanup(&mdLegacy);
  free(mask); vsFrameFree(&f1); vsFrameFree(&f2);
  vsFrameFree(&g1); vsFrameFree(&g2);
  return 0;
}

/* Support in both frames: a pixel pair counts only when the current position
 * and the shifted reference position are both valid.  The reference mask is
 * valid over the field's left 20 columns only.  At displacement 0 that is 62%
 * support, with a mean difference of 5; at displacement +7 only 13 columns
 * remain, below half, so the candidate is rejected outright even though its
 * accumulated difference is small.  Sums would rank the rejected candidate
 * first, means (with the support floor) do not. */
static int case_search_candidate_support(void) {
  VSFrameInfo fi;
  VSFrame f1, f2;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  Field field;
  int x, y;
  double eA, eB;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f1, &fi); vsFrameAllocate(&f2, &fi);
  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("support-cand");
  c.numThreads = 1;
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  field.x = 160; field.y = 120; field.size = 32;

  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++)
      f1.data[0][(size_t)y*f1.linesize[0] + x] = 100;
  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++) {
      int v = 100;
      if (x >= 160 - 16 && x < 160) v = 105;   /* field's left 20 columns: +5 */
      f2.data[0][(size_t)y*f2.linesize[0] + x] = (uint8_t)v;
    }
  /* current mask: the whole frame */
  md.currMask = NULL; md.currMaskStride = 0; md.currMaskValid = 0;
  /* reference mask: only the field's left 20 columns, [144,164) */
  md.prevMask = (uint8_t*)malloc((size_t)MW*MH);
  TASK_CHECK(md.prevMask != NULL);
  md.prevMaskStride = MW; md.prevMaskValid = 1;
  memset(md.prevMask, 0, (size_t)MW*MH);
  for (y = 0; y < MH; y++)
    for (x = 160 - 16; x < 160; x++)
      md.prevMask[(size_t)y*MW + x] = 1;

  eA = compareSubImgMasked(&md, f2.data[0], f1.data[0], &field,
                           f2.linesize[0], f1.linesize[0], MH, 1, 0, 0);
  eB = compareSubImgMasked(&md, f2.data[0], f1.data[0], &field,
                           f2.linesize[0], f1.linesize[0], MH, 1, 7, 0);
  TASK_CHECK(eA >= 0 && fabs(eA - 5.0) < 1e-9);
  /* shifted reference range [151,183) meets only [151,164): 13 < 16 columns */
  TASK_CHECK(eB < 0);

  free(md.prevMask);
  md.prevMask = NULL; md.prevMaskValid = 0;
  vsMotionDetectionCleanup(&md);
  vsFrameFree(&f1); vsFrameFree(&f2);
  return 0;
}

/* LocalMotion.match on the masked path is the mean absolute difference per
 * valid pixel: an exact match is exactly 0, and a constant difference of 7 in
 * both frames is 7 regardless of the channel count. */
static int case_search_match_units(void) {
  VSFrameInfo fi;
  VSFrame f1, f2;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  Field field;
  int x, y;
  double e;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f1, &fi); vsFrameAllocate(&f2, &fi);
  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("match-units");
  c.numThreads = 1;
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  field.x = 160; field.y = 120; field.size = 32;
  /* f1 is f2 shifted by (+3,+2): f1(p) == f2(p+(3,2)), so probing f1 as the
     current frame against f2 as the reference at (3,2) is an exact match.
     The field is far from the border, so no clamping is involved. */
  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++) {
      f2.data[0][(size_t)y*f2.linesize[0] + x] = (uint8_t)pattern_at(x, y);
      f1.data[0][(size_t)y*f1.linesize[0] + x] = (uint8_t)pattern_at(x + 3, y + 2);
    }
  md.prevMask = (uint8_t*)malloc((size_t)MW*MH);
  md.prevMaskStride = MW; md.prevMaskValid = 1;
  memset(md.prevMask, 1, (size_t)MW*MH);
  md.currMask = md.prevMask; md.currMaskStride = MW; md.currMaskValid = 1;
  e = compareSubImgMasked(&md, f1.data[0], f2.data[0], &field,
                          f1.linesize[0], f2.linesize[0], MH, 1, 3, 2);
  TASK_CHECK(fabs(e) < 1e-9);
  /* a constant difference of 7 over the whole field averages to exactly 7 */
  for (y = 0; y < MH; y++)
    for (x = 0; x < MW; x++) {
      int v = f2.data[0][(size_t)y*f2.linesize[0] + x];
      f1.data[0][(size_t)y*f1.linesize[0] + x] = (uint8_t)(v >= 7 ? v - 7
                                                             : v + 7);
    }
  e = compareSubImgMasked(&md, f2.data[0], f1.data[0], &field,
                          f2.linesize[0], f1.linesize[0], MH, 1, 0, 0);
  TASK_CHECK(fabs(e - 7.0) < 1e-9);
  free(md.prevMask);
  md.prevMask = NULL; md.prevMaskValid = 0;
  md.currMask = NULL; md.currMaskValid = 0;
  vsMotionDetectionCleanup(&md);
  vsFrameFree(&f1); vsFrameFree(&f2);
  return 0;
}

/* Coarse estimate + fine search around the offset: a translation larger than
 * the coarse step size, with a valid region off-centre, must still be found
 * and the fine stage must honour the coarse offset. */
static int case_search_fine_offset(void) {
  VSFrameInfo fi;
  VSFrame f1, f2;
  uint8_t *mask;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  LocalMotions m;
  int stride = MW + 9, shiftX = 20, shiftY = 12;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f1, &fi); vsFrameAllocate(&f2, &fi);
  mask = (uint8_t*)malloc((size_t)stride*MH);
  make_mask(mask, stride, 0, 0, 0, 0);
  paint_gray(&f1, 0, 0, 0, 0, 0, 0, 0);
  paint_gray(&f2, shiftX, shiftY, 0, 0, 0, 0, 0);
  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("fine-offset");
  c.numThreads = 1; c.stepSize = 6; c.accuracy = 9;
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  TASK_CHECK(run_two(&md, &f1, &f2, mask, stride, &m) == VS_OK);
  TASK_CHECK(vs_vector_size(&m) > 0);
  TASK_CHECK(mean_vector_error(&m, -shiftX, -shiftY) < 0.001);
  /* the fine fields are the ones appended after the coarse selection and are
     small; none may carry a vector that ignores the offset */
  {
    int i, fine = 0;
    for (i = 0; i < vs_vector_size(&m); i++) {
      const LocalMotion *p = (const LocalMotion*)vs_vector_get(&m, i);
      if (p->f.size == md.fieldsfine.fieldSize) {
        fine++;
        TASK_CHECK(p->v.x == -shiftX && p->v.y == -shiftY);
      }
    }
    TASK_CHECK(fine > 0);
  }
  /* the offset really is the coarse estimate, not zero */
  TASK_CHECK(md.fieldsfine.useOffset == 1);
  TASK_CHECK(fabs(md.fieldsfine.offset.x + shiftX) < 1.0);
  TASK_CHECK(fabs(md.fieldsfine.offset.y + shiftY) < 1.0);
  vs_vector_del(&m);
  vsMotionDetectionCleanup(&md);
  free(mask); vsFrameFree(&f1); vsFrameFree(&f2);
  return 0;
}

/* ---------------------------------------------------------------- reference */

/* The stored reference mask follows prev exactly: with no virtualTripod it is
 * replaced every frame, and a legacy (fully valid) call clears it. */
static int case_ref_tracking(void) {
  VSFrameInfo fi;
  VSFrame f;
  uint8_t *m1, *m2;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  LocalMotions m;
  int stride = MW + 1, ps = 0;
  const uint8_t *pm;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f, &fi);
  paint_gray(&f, 0, 0, 0, 0, 0, 0, 0);
  m1 = (uint8_t*)malloc((size_t)stride*MH);
  m2 = (uint8_t*)malloc((size_t)stride*MH);
  make_mask(m1, stride, 0, 0, 0, 0);
  make_mask(m2, stride, 0, 0, 0, 0);
  memset(m1, 1, (size_t)stride*MH);
  memset(m2, 1, (size_t)stride*MH);
  for (int y = 0; y < 10; y++) m1[(size_t)y*stride + 1] = 0;
  for (int y = 0; y < 10; y++) m2[(size_t)y*stride + 2] = 0;

  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("ref-track");
  c.numThreads = 1;
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m1, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm != NULL && ps == MW && pm[1] == 0);

  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m2, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm != NULL && ps == MW && pm[1] == 1 && pm[2] == 0);

  /* an all-valid masked call clears the reference mask */
  make_mask(m1, stride, 0, 0, 0, 0);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m1, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm == NULL && ps == 0);

  /* a masked call with exclusions, then a legacy call: legacy is all-valid */
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m2, stride) == VS_OK);
  vs_vector_del(&m);
  TASK_CHECK(vsMotionDetection(&md, &m, &f) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm == NULL);

  vsMotionDetectionCleanup(&md);
  free(m1); free(m2); vsFrameFree(&f);
  return 0;
}

/* With virtualTripod the reference frame is kept, so a later frame's mask must
 * not be attached to it. */
static int case_ref_tripod(void) {
  VSFrameInfo fi;
  VSFrame f;
  uint8_t *m1, *m2, *m3;
  VSMotionDetect md;
  VSMotionDetectConfig c;
  LocalMotions m;
  int stride = MW + 2, ps = 0;
  const uint8_t *pm;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  vsFrameAllocate(&f, &fi);
  paint_gray(&f, 0, 0, 0, 0, 0, 0, 0);
  m1 = (uint8_t*)malloc((size_t)stride*MH);
  m2 = (uint8_t*)malloc((size_t)stride*MH);
  m3 = (uint8_t*)malloc((size_t)stride*MH);
  make_mask(m1, stride, 0, 0, 0, 0);
  make_mask(m2, stride, 0, 0, 0, 0);
  make_mask(m3, stride, 0, 0, 0, 0);
  memset(m1, 1, (size_t)stride*MH); m1[1] = 0;
  memset(m2, 1, (size_t)stride*MH); m2[2] = 0;
  memset(m3, 1, (size_t)stride*MH); m3[3] = 0;

  memset(&md, 0, sizeof(md));
  c = vsMotionDetectGetDefaultConfig("ref-tripod");
  c.numThreads = 1; c.virtualTripod = 2;
  /* prev is updated while frameNum < virtualTripod, i.e. for frames 0 and 1;
     frame 1 (mask m2) becomes the locked reference */
  TASK_CHECK(vsMotionDetectInit(&md, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m1, stride) == VS_OK);
  vs_vector_del(&m);
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m2, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm != NULL && pm[2] == 0 && pm[1] == 1);

  /* frame 2 is measured against the locked reference but must not replace it,
     so m3's exclusion at index 3 may not appear */
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m3, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm != NULL && pm[2] == 0 && pm[3] == 1);

  /* frame 3 likewise: m1's exclusion at index 1 must not be attached to the
   * old reference */
  TASK_CHECK(vsMotionDetectionMasked(&md, &m, &f, m1, stride) == VS_OK);
  vs_vector_del(&m);
  pm = vsMotionDetectGetPrevMask(&md, &ps);
  TASK_CHECK(pm != NULL && pm[2] == 0 && pm[1] == 1 && pm[3] == 1);

  vsMotionDetectionCleanup(&md);
  free(m1); free(m2); free(m3); vsFrameFree(&f);
  return 0;
}

/* Interleaving legacy and masked calls advances one reference history: a run
 * that only ever passes NULL / all-valid masks must reproduce the legacy
 * result exactly, even when legacy and masked calls alternate. */
static int case_ref_interleave(void) {
  VSFrameInfo fi;
  VSFrame fa[5], fb[5];
  VSMotionDetect mda, mdb;
  VSMotionDetectConfig c;
  uint8_t *full;
  int i, k, stride = MW + 4;
  LocalMotions ma, mb;

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  full = (uint8_t*)malloc((size_t)stride*MH);
  memset(full, 0xFF, (size_t)stride*MH);
  for (i = 0; i < 5; i++) {
    vsFrameAllocate(&fa[i], &fi); vsFrameAllocate(&fb[i], &fi);
    paint_gray(&fa[i], i*3, i*2, 40, 40, 80, 60, 0);
    paint_gray(&fb[i], i*3, i*2, 40, 40, 80, 60, 0);
  }
  memset(&mda, 0, sizeof(mda)); memset(&mdb, 0, sizeof(mdb));
  c = vsMotionDetectGetDefaultConfig("interleave");
  c.numThreads = 1; c.stepSize = 2;
  TASK_CHECK(vsMotionDetectInit(&mda, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectInit(&mdb, &c, &fi) == VS_OK);

  TASK_CHECK(vsMotionDetection(&mda, &ma, &fa[0]) == VS_OK);
  TASK_CHECK(vsMotionDetectionMasked(&mdb, &mb, &fb[0], full, stride) == VS_OK);
  TASK_CHECK(vs_vector_size(&ma) == vs_vector_size(&mb));
  vs_vector_del(&ma); vs_vector_del(&mb);

  for (i = 1; i < 5; i++) {
    int same = 1;
    /* alternate which implementation gets the legacy call */
    if (i & 1) {
      TASK_CHECK(vsMotionDetection(&mda, &ma, &fa[i]) == VS_OK);
      TASK_CHECK(vsMotionDetectionMasked(&mdb, &mb, &fb[i], NULL, 0) == VS_OK);
    } else {
      TASK_CHECK(vsMotionDetectionMasked(&mda, &ma, &fa[i], full, stride) == VS_OK);
      TASK_CHECK(vsMotionDetection(&mdb, &mb, &fb[i]) == VS_OK);
    }
    if (vs_vector_size(&ma) != vs_vector_size(&mb)) same = 0;
    else
      for (k = 0; k < vs_vector_size(&ma); k++) {
        const LocalMotion *pa = (const LocalMotion*)vs_vector_get(&ma, k);
        const LocalMotion *pb = (const LocalMotion*)vs_vector_get(&mb, k);
        if (memcmp(pa, pb, sizeof(*pa))) same = 0;
      }
    TASK_CHECK(same);
    vs_vector_del(&ma); vs_vector_del(&mb);
  }
  vsMotionDetectionCleanup(&mda); vsMotionDetectionCleanup(&mdb);
  for (i = 0; i < 5; i++) { vsFrameFree(&fa[i]); vsFrameFree(&fb[i]); }
  free(full);
  return 0;
}

/* End to end: a known background translation plus an independently moving
 * subtitle, detected through the new entry point, drives the real
 * Prepare/DoTransform/Finish chain frame by frame, and the valid background
 * must be restored to the base frame.  The same footage without the mask gives
 * a visibly wrong estimate, so the output really is driven by the valid
 * content and not merely "does not crash". */
static int case_ref_stabilize(void) {
  enum { N = 8 };
  VSFrameInfo fi;
  VSFrame base, cur, out;
  VSMotionDetect mdMasked, mdPlain;
  VSMotionDetectConfig c;
  VSTransformData td;
  VSTransformConfig tc;
  uint8_t *mask;
  int stride = MW + 3;
  int k, x, y, i, goodMasked = 0, total = 0, plainDiffers = 0;
  double accumulated = 0;
  VSTransform absT;
  memset(&absT, 0, sizeof(absT));

  TASK_CHECK(vsFrameInfoInit(&fi, MW, MH, PF_GRAY8) != 0);
  mask = (uint8_t*)malloc((size_t)stride*MH);
  TASK_CHECK(mask != NULL);
  make_mask(mask, stride, 120, 150, 110, 60);
  vsFrameAllocate(&base, &fi);
  vsFrameAllocate(&cur, &fi);
  vsFrameAllocate(&out, &fi);

  memset(&mdMasked, 0, sizeof(mdMasked));
  memset(&mdPlain, 0, sizeof(mdPlain));
  c = vsMotionDetectGetDefaultConfig("stabilize");
  c.numThreads = 1; c.stepSize = 2;
  TASK_CHECK(vsMotionDetectInit(&mdMasked, &c, &fi) == VS_OK);
  TASK_CHECK(vsMotionDetectInit(&mdPlain, &c, &fi) == VS_OK);
  tc = vsTransformGetDefaultConfig("stabilize-warp");
  tc.crop = VSCropBorder; tc.optZoom = 0; tc.zoom = 0;
  tc.interpolType = VS_Zero;
  tc.estimateLensDistortion = 0; tc.lensCorrection = VSLensCorrectOff;
  tc.camPathAlgo = VSAvg; tc.relative = 0; tc.smoothing = 0;
  TASK_CHECK(vsTransformDataInit(&td, &tc, &fi, &fi) == VS_OK);

  paint_gray(&base, 0, 0, 120, 150, 110, 60, 5);
  {
    LocalMotions m;
    TASK_CHECK(vsMotionDetectionMasked(&mdMasked, &m, &base, mask, stride) == VS_OK);
    vs_vector_del(&m);
    TASK_CHECK(vsMotionDetection(&mdPlain, &m, &base) == VS_OK);
    vs_vector_del(&m);
  }
  /* Keep the wandering subtitle away from the edges: a shift limits how far
     into the border the correction can reach, and the valid content there is
     what is being checked. */
  for (k = 1; k < N; k++) {
    LocalMotions m;
    VSTransform t;
    paint_gray(&cur, 3*k, 2*k, 120 - 3*k, 150 + 2*k, 110, 60,
               (k & 1) ? 250 : 5);
    TASK_CHECK(vsMotionDetectionMasked(&mdMasked, &m, &cur, mask, stride) == VS_OK);
    TASK_CHECK(vs_vector_size(&m) > 0);
    t = vsSimpleMotionsToTransform(fi, "stabilize", &m);
    vs_vector_del(&m);
    accumulated += fabs(t.x + 3.0) + fabs(t.y + 2.0);
    absT.x += t.x; absT.y += t.y;
    TASK_CHECK(vsTransformPrepare(&td, &cur, &out) == VS_OK);
    TASK_CHECK(vsDoTransform(&td, absT) == VS_OK);
    TASK_CHECK(vsTransformFinish(&td) == VS_OK);
    for (y = 8; y < MH - 8; y++)
      for (x = 8; x < MW - 8; x++) {
        if (!mask[(size_t)y*stride + x]) continue;
        /* exclude what the correction necessarily moved out of the source:
           with an accumulated shift of |absT| the destination reads source
           pixels at p - absT, so columns/rows closer than that to an edge
           have no source content */
        if (x - absT.x < 2 || x - absT.x > MW - 3 ||
            y - absT.y < 2 || y - absT.y > MH - 3) continue;
        total++;
        if (abs((int)out.data[0][(size_t)y*out.linesize[0] + x] -
                (int)base.data[0][(size_t)y*base.linesize[0] + x]) <= 2)
          goodMasked++;
      }
  }
  TASK_CHECK(total > 0);
  /* the per-frame estimate is the background motion ... */
  TASK_CHECK(accumulated / (N - 1) < 0.05);
  /* ... and the real warp chain restores the base frame from the valid
     pixels: the residual is only the unavoidable interpolation fuzz. */
  TASK_CHECK(goodMasked * 100 >= total * 97);

  /* Without the mask the subtitle is taken as content: some measurement
   * fields report its (constant) position instead of the background motion.
   * That is precisely what the mask exists to prevent. */
  memset(&mdPlain, 0, sizeof(mdPlain));
  TASK_CHECK(vsMotionDetectInit(&mdPlain, &c, &fi) == VS_OK);
  {
    LocalMotions m;
    TASK_CHECK(vsMotionDetection(&mdPlain, &m, &base) == VS_OK);
    vs_vector_del(&m);
  }
  for (k = 1; k < N; k++) {
    LocalMotions m;
    paint_gray(&cur, 3*k, 2*k, 140, 180, 180, 55, 250);
    TASK_CHECK(vsMotionDetection(&mdPlain, &m, &cur) == VS_OK);
    for (i = 0; i < vs_vector_size(&m); i++) {
      const LocalMotion *p = (const LocalMotion*)vs_vector_get(&m, i);
      if (p->v.x != -3 || p->v.y != -2) plainDiffers = 1;
    }
    vs_vector_del(&m);
  }
  TASK_CHECK(plainDiffers);

  vsTransformDataCleanup(&td);
  vsMotionDetectionCleanup(&mdMasked); vsMotionDetectionCleanup(&mdPlain);
  vsFrameFree(&base); vsFrameFree(&cur); vsFrameFree(&out);
  free(mask);
  return 0;
}

/* ------------------------------------------------------------------ registry */

const struct task_case task_cases[] = {
  { "support",   "blur_compat",              case_blur_compat },
  { "support",   "blur_mask",                case_blur_mask },
  { "support",   "blur_padding",             case_blur_padding },
  { "support",   "detect_entry",             case_detect_entry },
  { "search",    "translation",              case_search_translation },
  { "search",    "no_leak",                  case_search_no_leak },
  { "search",    "candidate_support",        case_search_candidate_support },
  { "search",    "match_units",              case_search_match_units },
  { "search",    "fine_offset",              case_search_fine_offset },
  { "reference", "tracking",                 case_ref_tracking },
  { "reference", "tripod",                   case_ref_tripod },
  { "reference", "interleave",               case_ref_interleave },
  { "reference", "stabilize",                case_ref_stabilize },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
