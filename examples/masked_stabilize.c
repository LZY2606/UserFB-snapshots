/*
 * masked_stabilize.c -- example: stabilize synthetic frames through the
 * validity-masked motion detection entry point.
 *
 * Generates eight 320x240 grayscale frames with a known background movement
 * and an independently moving subtitle block that is excluded by a mask, runs
 * them through vsMotionDetectionMasked(), estimates one transform per frame,
 * feeds the transforms through the real Prepare / DoTransform / Finish chain,
 * and writes the stabilized frames as raw 8-bit grayscale to the file named on
 * the command line.
 *
 * Usage: masked_stabilize <output.gray>
 * Prints MASKED_EXAMPLE_OK on success and returns non-zero on error.
 *
 * Build (static library):
 *   cc -std=c99 -DVIDSTAB_STATIC_DEFINE -I. -Isrc -Ibuild \
 *      examples/masked_stabilize.c build/libvidstab.a -lm -o masked_stabilize
 */
#include "vidstabdefines.h"
#include "motiondetect.h"
#include "localmotion2transform.h"
#include "transform.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EX_W 320
#define EX_H 240
#define EX_FRAMES 8

/* deterministic background texture (same generator as the tests) */
static unsigned texture_at(int x, int y) {
  uint32_t z = (uint32_t)(x + 100000) * 0x1f123bb5u
             ^ (uint32_t)(y + 100000) * 0x9e3779b9u;
  z ^= z >> 16; z *= 0x7feb352du; z ^= z >> 15;
  return 16 + (z % 224);
}

/* background displaced by (dx,dy), plus a subtitle rectangle that moves by an
 * unrelated amount.  The subtitle is excluded by the mask below. */
static void paint_frame(VSFrame *f, int bgX, int bgY,
                        int subX, int subY, int subVal) {
  int x, y;
  for (y = 0; y < EX_H; y++) {
    uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
    for (x = 0; x < EX_W; x++)
      row[x] = (uint8_t)texture_at(x - bgX, y - bgY);
  }
  for (y = subY; y < subY + 50 && y < EX_H; y++)
    for (x = subX; x < subX + 120 && x < EX_W; x++)
      if (x >= 0 && y >= 0)
        f->data[0][(size_t)y * f->linesize[0] + x] = (uint8_t)subVal;
}

int main(int argc, char **argv) {
  VSFrameInfo fi;
  VSFrame frames[EX_FRAMES];
  VSFrame out;
  VSMotionDetect md;
  VSMotionDetectConfig mdConf;
  VSTransformData td;
  VSTransformConfig tdConf;
  VSTransform absolute;
  uint8_t *mask;
  int stride;
  int i, k;
  FILE *file;

  if (argc != 2) {
    fprintf(stderr, "usage: %s <output.gray>\n", argv[0]);
    return 2;
  }

  if (!vsFrameInfoInit(&fi, EX_W, EX_H, PF_GRAY8)) {
    fprintf(stderr, "frame info init failed\n");
    return 1;
  }

  /* the subtitle lives in the lower middle; the mask excludes it with a small
   * margin so the smoothing kernel cannot pull its edge into a valid pixel */
  stride = EX_W;
  mask = (uint8_t*)malloc((size_t)stride * EX_H);
  if (mask == NULL) { fprintf(stderr, "out of memory\n"); return 1; }
  memset(mask, 1, (size_t)stride * EX_H);
  for (k = 0; k < EX_H; k++)
    for (i = 0; i < EX_W; i++)
      if (i >= 110 && i < 250 && k >= 140 && k < 205)
        mask[(size_t)k*stride + i] = 0;

  for (k = 0; k < EX_FRAMES; k++) {
    vsFrameAllocate(&frames[k], &fi);
    if (vsFrameIsNull(&frames[k])) { fprintf(stderr, "alloc failed\n"); return 1; }
  }
  vsFrameAllocate(&out, &fi);
  if (vsFrameIsNull(&out)) { fprintf(stderr, "alloc failed\n"); return 1; }

  memset(&md, 0, sizeof(md));
  mdConf = vsMotionDetectGetDefaultConfig("masked-example");
  mdConf.numThreads = 1;
  mdConf.stepSize = 2;
  if (vsMotionDetectInit(&md, &mdConf, &fi) != VS_OK) {
    fprintf(stderr, "motion detect init failed\n");
    return 1;
  }

  tdConf = vsTransformGetDefaultConfig("masked-example-warp");
  tdConf.crop = VSCropBorder;
  tdConf.optZoom = 0;
  tdConf.zoom = 0;
  tdConf.interpolType = VS_BiLinear;
  tdConf.estimateLensDistortion = 0;
  tdConf.lensCorrection = VSLensCorrectOff;
  tdConf.relative = 0;      /* transforms are supplied as absolute */
  tdConf.smoothing = 0;
  tdConf.camPathAlgo = VSAvg;
  if (vsTransformDataInit(&td, &tdConf, &fi, &fi) != VS_OK) {
    fprintf(stderr, "transform init failed\n");
    return 1;
  }

  file = fopen(argv[1], "wb");
  if (file == NULL) {
    fprintf(stderr, "cannot open %s\n", argv[1]);
    return 1;
  }

  memset(&absolute, 0, sizeof(absolute));
  for (k = 0; k < EX_FRAMES; k++) {
    LocalMotions motions;
    VSTransform t;

    /* background moves 3 px right and 2 px down per frame; the subtitle stays
     * put in frame coordinates (so it does not follow the camera) and changes
     * brightness every frame.  It lies entirely inside the masked region. */
    paint_frame(&frames[k], 3*k, 2*k, 120, 150, (k & 1) ? 240 : 8);

    if (vsMotionDetectionMasked(&md, &motions, &frames[k], mask, stride) != VS_OK) {
      fprintf(stderr, "motion detection failed on frame %i\n", k);
      fclose(file);
      return 1;
    }
    if (k == 0) {
      /* no previous frame yet: the example still emits the frame so the clip
       * has all EX_FRAMES images */
      vs_vector_del(&motions);
    } else {
      if (vs_vector_size(&motions) == 0) {
        fprintf(stderr, "no motions on frame %i\n", k);
        fclose(file);
        return 1;
      }
      t = vsSimpleMotionsToTransform(fi, "masked-example", &motions);
      vs_vector_del(&motions);

      /* the relative motion composes into the absolute correction that puts
       * this frame back onto the first one */
      absolute.x += t.x;
      absolute.y += t.y;
      absolute.alpha += t.alpha;
      absolute.zoom  += t.zoom;
    }

    if (vsTransformPrepare(&td, &frames[k], &out) != VS_OK ||
        vsDoTransform(&td, absolute) != VS_OK ||
        vsTransformFinish(&td) != VS_OK) {
      fprintf(stderr, "transform failed on frame %i\n", k);
      fclose(file);
      return 1;
    }
    for (i = 0; i < EX_H; i++)
      fwrite(out.data[0] + (size_t)i*out.linesize[0], 1, EX_W, file);
  }

  fclose(file);

  vsTransformDataCleanup(&td);
  vsMotionDetectionCleanup(&md);
  for (k = 0; k < EX_FRAMES; k++)
    vsFrameFree(&frames[k]);
  vsFrameFree(&out);
  free(mask);

  puts("MASKED_EXAMPLE_OK");
  return 0;
}
