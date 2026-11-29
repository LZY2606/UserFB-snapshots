/*
 * timed_stabilize.c
 *
 * Minimal variable-frame-rate stabilization example using the microsecond-PTS
 * API.  It generates eight 32x24 grayscale frames, builds a timestamped camera
 * path smoothed with the VSTimeBox time-integral kernel, asks the library for
 * the correction at 125000 us intervals with vsGetTransformAtPTS(), renders
 * each frame through the ordinary vsTransformPrepare/vsDoTransform/
 * vsTransformFinish pipeline and appends the raw grayscale bytes to the file
 * named on the command line.  The output is always 8 * 32 * 24 = 6144 bytes of
 * rawvideo (one GRAY8 plane, no header), viewable with e.g.
 *
 *     ffplay -f rawvideo -pixel_format gray -video_size 32x24 out.gray
 *
 * Build (after building the static library):
 *
 *     cc -std=c99 -DVIDSTAB_STATIC_DEFINE -Isrc -I<lib-build-dir> \
 *        examples/timed_stabilize.c libvidstab.a -lm -o timed_stabilize
 */

#include "libvidstab.h"
#include "transform.h"
#include "transformtype_operations.h"
#include "serialize.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define DEMO_W        32
#define DEMO_H        24
#define DEMO_FRAMES   8
#define DEMO_STEP_US  ((int64_t)125000)   /* correction queried every 125 ms */

int main(int argc, char** argv){
    VSFrameInfo fi;
    VSTransformData td;
    VSTransformConfig conf;
    VSTransformations trans;
    VSFrame src, dst;
    FILE* out;
    /* irregularly spaced camera-path nodes (microseconds) */
    static const int64_t nodePts[5] = {0, 90000, 260000, 540000, 1000000};
    static const double nodeX[5]   = {2.0, -3.0, 4.0, -1.0, 2.5};
    static const double nodeY[5]   = {1.0,  2.0, -2.5, 3.0, -1.5};
    int i;

    if(argc != 2){
        fprintf(stderr, "usage: %s OUTPUT.gray\n", argv[0]);
        return 2;
    }
    out = fopen(argv[1], "wb");
    if(!out){
        fprintf(stderr, "cannot open %s for writing\n", argv[1]);
        return 2;
    }

    if(!vsFrameInfoInit(&fi, DEMO_W, DEMO_H, PF_GRAY8)) return 3;

    conf = vsTransformGetDefaultConfig("timed_stabilize");
    conf.camPathAlgo   = VSTimeBox;
    conf.relative      = 0;        /* the stored path is already absolute */
    conf.smoothing     = 0;
    conf.smoothingTime = 100000;   /* 200 ms box, measured in physical time */
    conf.optZoom       = 0;
    conf.zoom          = 0.0;
    conf.invert        = 0;
    conf.maxShift      = -1;
    conf.maxAngle      = -1.0;
    conf.crop          = VSCropBorder;
    conf.lensCorrection = VSLensCorrectOff;
    conf.fov           = 0.0;
    conf.interpolType  = VS_Zero;
    if(vsTransformDataInit(&td, &conf, &fi, &fi) != VS_OK) return 4;

    vsTransformationsInit(&trans);
    for(i = 0; i < 5; i++){
        VSTransform t = null_transform();
        t.x = nodeX[i];
        t.y = nodeY[i];
        trans.ts = realloc(trans.ts, sizeof(VSTransform) * (trans.len + 1));
        if(!trans.ts) return 5;
        trans.ts[trans.len++] = t;
    }
    if(vsTransformationsSetTimestamps(&trans, nodePts, 5) != VS_OK) return 6;
    if(vsPreprocessTransforms(&td, &trans) != VS_OK) return 7;

    vsFrameAllocate(&src, &fi);
    vsFrameAllocate(&dst, &fi);

    for(i = 0; i < DEMO_FRAMES; i++){
        VSTransform correction;
        int x, y;
        int64_t pts = (int64_t)i * DEMO_STEP_US;

        /* synthesize a deterministic source frame */
        for(y = 0; y < fi.height; y++)
            for(x = 0; x < fi.width; x++)
                src.data[0][y * src.linesize[0] + x] =
                    (uint8_t)((x * 7 + y * 11 + i * 13) % 251);

        /* correction at this output PTS; endpoints hold outside the nodes */
        if(vsGetTransformAtPTS(&td, &trans, pts, &correction) != VS_OK) return 8;
        if(vsTransformPrepare(&td, &src, &dst) != VS_OK) return 9;
        if(vsDoTransform(&td, correction) != VS_OK) return 10;
        if(vsTransformFinish(&td) != VS_OK) return 11;

        if(fwrite(dst.data[0], 1, (size_t)fi.width * fi.height, out)
           != (size_t)fi.width * fi.height)
            return 12;
    }

    fclose(out);
    vsFrameFree(&src);
    vsFrameFree(&dst);
    vsTransformationsCleanup(&trans);
    vsTransformDataCleanup(&td);
    return 0;
}
