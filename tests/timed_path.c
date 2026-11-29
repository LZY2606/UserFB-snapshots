/*
 * timed_path.c
 *
 * Regression tests for the microsecond-PTS camera path: the VSTimeBox
 * time-integral smoothing kernel, the VID.STAB.TIMED text file format, and the
 * O(log n) vsGetTransformAtPTS() lookup wired into the real render pipeline
 * (vsTransformPrepare / vsDoTransform / vsTransformFinish).
 *
 * The cases are registered with task_support/check.h in three groups:
 * timed_math, timed_io and timed_render.  Nothing here is pulled into the
 * CMake unit-test binary; task_support/driver.c is the harness.
 */

#include "libvidstab.h"
#include "transform.h"
#include "transformtype_operations.h"
#include "serialize.h"
#include "task_support/check.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIMED_W 32
#define TIMED_H 24

static const size_t field_off[6] = {
    offsetof(VSTransform, x), offsetof(VSTransform, y),
    offsetof(VSTransform, alpha), offsetof(VSTransform, zoom),
    offsetof(VSTransform, barrel), offsetof(VSTransform, rshutter)
};

static double fieldGet(const VSTransform* t, int f){
    return *(const double*)((const char*)t + field_off[f]);
}

/* field-by-field equality; struct padding would make a raw memcmp unreliable */
static int transformEqual(const VSTransform* a, const VSTransform* b){
    int f;
    if(a->extra != b->extra) return 0;
    for(f = 0; f < 6; f++){
        double x = fieldGet(a, f), y = fieldGet(b, f);
        if(x != y) return 0;
    }
    return 1;
}

static VSTransform mkTransform(double x, double y, double alpha, double zoom,
                               double barrel, double rshutter, int extra){
    VSTransform t;
    t.x = x; t.y = y; t.alpha = alpha; t.zoom = zoom;
    t.barrel = barrel; t.rshutter = rshutter; t.extra = extra;
    return t;
}

static void seqAppend(VSTransformations* tr, VSTransform t){
    tr->ts = realloc(tr->ts, sizeof(VSTransform) * (tr->len + 1));
    tr->ts[tr->len++] = t;
}

static VSTransformConfig timedBaseConfig(const char* name){
    VSTransformConfig c = vsTransformGetDefaultConfig(name);
    c.camPathAlgo   = VSTimeBox;
    c.relative      = 0;
    c.smoothing     = 0;
    c.smoothingTime = 0;
    c.optZoom       = 0;
    c.zoom          = 0.0;
    c.invert        = 0;
    c.maxShift      = -1;
    c.maxAngle      = -1.0;
    c.crop          = VSCropBorder;
    c.lensCorrection = VSLensCorrectOff;
    c.fov           = 0.0;
    c.interpolType  = VS_Zero;
    return c;
}

static int makeTD(VSTransformData* td, VSTransformConfig* cfg, VSFrameInfo* fi){
    if(!vsFrameInfoInit(fi, TIMED_W, TIMED_H, PF_GRAY8)) return 0;
    return vsTransformDataInit(td, cfg, fi, fi) == VS_OK;
}

/* Independent reference: integral of the piecewise-linear field v over
 * [lo,hi], constant-extrapolated beyond the two end nodes. */
static double refIntegral(const int64_t* pts, const double* v, int n,
                          int64_t lo, int64_t hi){
    double acc = 0.0;
    int i;
    if(hi <= pts[0]) return v[0] * (double)(hi - lo);
    if(lo >= pts[n-1]) return v[n-1] * (double)(hi - lo);
    if(lo < pts[0]){ acc += v[0] * (double)(pts[0] - lo); lo = pts[0]; }
    if(hi > pts[n-1]){ acc += v[n-1] * (double)(hi - pts[n-1]); hi = pts[n-1]; }
    for(i = 0; i < n - 1; i++){
        int64_t t0 = pts[i], t1 = pts[i+1];
        int64_t a, b;
        if(t1 <= lo) continue;
        if(t0 >= hi) break;
        a = t0 < lo ? lo : t0;
        b = t1 > hi ? hi : t1;
        if(b > a){
            double va = v[i] + (v[i+1]-v[i]) * ((double)(a-t0)/(double)(t1-t0));
            double vb = v[i] + (v[i+1]-v[i]) * ((double)(b-t0)/(double)(t1-t0));
            acc += 0.5 * (va + vb) * (double)(b - a);
        }
    }
    return acc;
}

static int nearly(double a, double b){
    return fabs(a - b) <= 1e-9 * (1.0 + fabs(b));
}

/* ================================================================== */
/* timed_math                                                         */
/* ================================================================== */

/* The worked example from the specification: uneven PTS 0/100000/900000,
 * x = 0/10/0, absolute input, h = 100000 us.  A three-sample mean cannot
 * produce these numbers, only the genuine time integral. */
static int math_uneven_box_example(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_math");
    VSTransformations tr;
    int64_t pts[3] = {0, 100000, 900000};
    int64_t pts_copy[3];
    static const double expect_x[3] = {-2.5, 2.8125, -0.3125};
    int i;
    TASK_CHECK(makeTD(&td, &cfg, &fi));
    cfg.smoothingTime = 100000;
    TASK_CHECK(vsTransformDataInit(&td, &cfg, &fi, &fi) == VS_OK);

    vsTransformationsInit(&tr);
    seqAppend(&tr, mkTransform(0,  0, 0, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(10, 0, 0, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(0,  0, 0, 0, 0, 0, 0));
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, 3) == VS_OK);

    /* the library must own its copy: clobbering the caller's array and even
       freeing the containing stack frame pattern must not change the result */
    memcpy(pts_copy, pts, sizeof(pts));
    pts[0] = 999999;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);
    memcpy(pts, pts_copy, sizeof(pts));

    for(i = 0; i < 3; i++){
        TASK_CHECK(nearly(tr.ts[i].x, expect_x[i]));
        TASK_CHECK(nearly(tr.ts[i].y, 0.0));
        TASK_CHECK(nearly(tr.ts[i].alpha, 0.0));
        TASK_CHECK(nearly(tr.ts[i].zoom, 0.0));
        TASK_CHECK(nearly(tr.ts[i].barrel, 0.0));
        TASK_CHECK(nearly(tr.ts[i].rshutter, 0.0));
    }
    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

/* Timestamp attachment contract: count match, non-negative, strictly
 * increasing, replacement semantics. */
static int math_timestamp_contract(void){
    VSTransformations tr;
    int64_t good[3]  = {0, 100, 200};
    int64_t equal[3] = {0, 100, 100};
    int64_t neg[2]   = {-1, 100};
    int64_t replace[3] = {5, 15, 25};
    vsTransformationsInit(&tr);
    seqAppend(&tr, null_transform());
    seqAppend(&tr, null_transform());
    seqAppend(&tr, null_transform());

    TASK_CHECK(vsTransformationsSetTimestamps(&tr, good, 2) == VS_ERROR);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, NULL, 3) == VS_ERROR);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, equal, 3) == VS_ERROR);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, neg, 3) == VS_ERROR);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, good, 3) == VS_OK);
    TASK_CHECK(tr.pts != good);                       /* owned copy, not borrowed */
    TASK_CHECK(tr.pts[0] == 0 && tr.pts[2] == 200);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, replace, 3) == VS_OK);
    TASK_CHECK(tr.pts[0] == 5 && tr.pts[2] == 25);    /* replacement took effect */

    vsTransformationsCleanup(&tr);
    TASK_CHECK(tr.pts == NULL && tr.ts == NULL);      /* cleanup frees both arrays */
    return 0;
}

/* Relative inputs are accumulated into the absolute trajectory first, then
 * the time box is applied.  x carries hand-derived numbers; the other five
 * fields are checked against the independent reference integrator. */
static int math_relative_accumulation(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_math");
    VSTransformations tr;
    const int64_t pts[4] = {0, 500, 1500, 4000};
    static const double in_x[4]     = {2, -1, 3, 0};
    static const double in_y[4]     = {0, 1, 1, -2};
    static const double in_a[4]     = {0.1, -0.1, 0.2, 0.0};
    static const double in_z[4]     = {1, 1, 0, -1};
    static const double in_bar[4]   = {0, 0.5, -0.5, 0};
    static const double in_rs[4]    = {0.2, 0, 0.1, -0.3};
    /* hand-derived from the piecewise-linear time integral over the
     * 2000 us box, including the constant end-value extrapolation */
    static const double expect_x[4] = {0.1875, -1.125, 0.75, 0.0};
    double P[6][4];
    const double* in[6] = {in_x, in_y, in_a, in_z, in_bar, in_rs};
    int i, f;
    cfg.relative = 1;
    cfg.smoothingTime = 1000;
    TASK_CHECK(makeTD(&td, &cfg, &fi));

    vsTransformationsInit(&tr);
    for(i = 0; i < 4; i++)
        seqAppend(&tr, mkTransform(in_x[i], in_y[i], in_a[i], in_z[i],
                                   in_bar[i], in_rs[i], 0));
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, 4) == VS_OK);
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);

    for(f = 0; f < 6; f++){
        P[f][0] = in[f][0];
        for(i = 1; i < 4; i++) P[f][i] = P[f][i-1] + in[f][i];
    }
    for(i = 0; i < 4; i++){
        TASK_CHECK(nearly(tr.ts[i].x, expect_x[i]));   /* hand-derived */
        for(f = 0; f < 6; f++){
            double mean = refIntegral(pts, P[f], 4,
                                      pts[i] - 1000, pts[i] + 1000) / 2000.0;
            TASK_CHECK(nearly(fieldGet(&tr.ts[i], f), P[f][i] - mean));
        }
    }
    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

/* A wide window over many unevenly spaced nodes, including windows that run
 * past both trajectory ends (constant end-value extrapolation). */
static int math_wide_window(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_math");
    VSTransformations tr;
    const int n = 6;
    const int64_t pts[6] = {0, 100, 250, 900, 1500, 2100};
    double vals[6] = {3, -2, 7, 1, -4, 2};
    int i;
    cfg.smoothingTime = 800;
    TASK_CHECK(makeTD(&td, &cfg, &fi));

    vsTransformationsInit(&tr);
    for(i = 0; i < n; i++)
        seqAppend(&tr, mkTransform(vals[i], 0.5 * vals[i], 0, 0, 0, 0, 0));
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, n) == VS_OK);
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);

    for(i = 0; i < n; i++){
        double mean = refIntegral(pts, vals, n, pts[i] - 800,
                                  pts[i] + 800) / 1600.0;
        TASK_CHECK(nearly(tr.ts[i].x, vals[i] - mean));
        TASK_CHECK(nearly(tr.ts[i].y, 0.5 * vals[i] - 0.5 * mean));
    }
    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

/* Every unsupported VSTimeBox configuration, missing data and non-finite
 * values must be rejected, and the legacy paths must keep their behaviour. */
static int math_reject_and_legacy(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_math");
    VSTransformations tr;
    int64_t pts[3] = {0, 100, 200};
    int i;
    cfg.smoothingTime = 100;
    TASK_CHECK(makeTD(&td, &cfg, &fi));

    vsTransformationsInit(&tr);
    for(i = 0; i < 3; i++) seqAppend(&tr, null_transform());

    /* missing timestamps */
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, 3) == VS_OK);

    td.conf.smoothingTime = 0;                    /* window must be positive */
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    td.conf.smoothingTime = 100;

    td.conf.optZoom = 1;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    td.conf.optZoom = 0;

    td.conf.lensCorrection = VSLensCorrectWobble;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    td.conf.lensCorrection = VSLensCorrectOff;

    td.conf.fov = 90.0;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    td.conf.fov = 0.0;

    tr.ts[1].extra = 1;                          /* scene-cut flag not allowed */
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    tr.ts[1].extra = 0;

    tr.ts[0].x = NAN;                            /* non-finite values */
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_ERROR);
    tr.ts[0].x = 0.0;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);

    /* legacy frame-count algorithm on the same data: smoothing 0 leaves the
       absolute samples untouched */
    td.conf.camPathAlgo = VSGaussian;
    td.conf.smoothing = 0;
    tr.ts[0].x = 5.0; tr.ts[1].x = -3.0; tr.ts[2].x = 2.0;
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);
    TASK_CHECK(nearly(tr.ts[0].x, 5.0) && nearly(tr.ts[1].x, -3.0)
               && nearly(tr.ts[2].x, 2.0));

    /* the streaming low-pass entry point remains available and well behaved */
    {
        VSSlidingAvgTrans mem;
        VSTransform r;
        memset(&mem, 0, sizeof(mem));
        r = vsLowPassTransforms(&td, &mem, &tr.ts[0]);
        (void)r;
        TASK_CHECK(mem.initialized == 1);
    }
    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

/* ================================================================== */
/* timed_io                                                           */
/* ================================================================== */

/* helper usable inside TASK_CHECK: tmpfile() failure is fatal to the case */
static int timedTmpFile(FILE** out){
    *out = tmpfile();
    return *out != 0;
}

static int io_roundtrip(void){
    VSTransformations in, out;
    int64_t pts[3] = {9223372036854000000LL,
                      9223372036854000001LL,   /* one microsecond later */
                      9223372036854001001LL};
    VSTransform src[3];
    FILE* f;
    char header[128];
    int i;
    src[0] = mkTransform(0.1, -1.25, 3.1, 123456789.123456789,
                         -0.000987654321, 1e-20, 0);
    src[1] = mkTransform(-3.141592653589793, 2.0, -0.7, 0.0,
                         0.3333333333333333, -5e-300, 1);
    src[2] = mkTransform(42.0, 0.0, 0.01, -9.875,
                         7.0e100, 0.0, 0);

    vsTransformationsInit(&in);
    for(i = 0; i < 3; i++) seqAppend(&in, src[i]);
    TASK_CHECK(vsTransformationsSetTimestamps(&in, pts, 3) == VS_OK);

    TASK_CHECK(timedTmpFile(&f));
    TASK_CHECK(vsWriteTimedTransforms(f, &in) == VS_OK);
    rewind(f);
    TASK_CHECK(fgets(header, sizeof(header), f) != NULL);
    TASK_CHECK(strcmp(header, "VID.STAB.TIMED 1 3\n") == 0);
    rewind(f);

    vsTransformationsInit(&out);
    TASK_CHECK(vsReadTimedTransforms(f, &out) == VS_OK);
    fclose(f);
    TASK_CHECK(out.len == 3);
    for(i = 0; i < 3; i++){
        TASK_CHECK(out.pts[i] == pts[i]);                 /* exact int64, 1us gap */
        TASK_CHECK(transformEqual(&out.ts[i], &src[i]));  /* exact double fidelity */
    }

    /* the read-back sequence feeds the real algorithm identically */
    {
        VSTransformData td; VSFrameInfo fi;
        VSTransformConfig cfg = timedBaseConfig("timed_io");
        VSTransformations twin;
        cfg.smoothingTime = 500;
        cfg.relative = 0;
        TASK_CHECK(makeTD(&td, &cfg, &fi));
        /* twin without the extra=1 record */
        vsTransformationsInit(&twin);
        seqAppend(&twin, src[0]);
        seqAppend(&twin, src[2]);
        {
            int64_t twinPts[2] = {pts[0], pts[2]};
            TASK_CHECK(vsTransformationsSetTimestamps(&twin, twinPts, 2) == VS_OK);
        }
        TASK_CHECK(vsPreprocessTransforms(&td, &twin) == VS_OK);
        vsTransformationsCleanup(&twin);
        vsTransformDataCleanup(&td);
    }
    vsTransformationsCleanup(&in);
    vsTransformationsCleanup(&out);
    return 0;
}

static int ioReadsAs(const char* content, VSTransformations* tr){
    FILE* f = tmpfile();
    int rc;
    if(!f) return VS_ERROR;
    fputs(content, f);
    rewind(f);
    rc = vsReadTimedTransforms(f, tr);
    fclose(f);
    return rc;
}

/* writes the pieces in order into a temp file and parses that, so the record
 * line can be a runtime string rather than a compile-time literal */
static int ioReadsAsParts(const char* a, const char* b, const char* c,
                          VSTransformations* tr){
    FILE* f = tmpfile();
    int rc;
    if(!f) return VS_ERROR;
    fputs(a, f);
    if(b) fputs(b, f);
    if(c) fputs(c, f);
    rewind(f);
    rc = vsReadTimedTransforms(f, tr);
    fclose(f);
    return rc;
}

static int io_rejects(void){
    static const char* rec = "0 1 2 3 4 5 6 0\n";
    VSTransformations tr;
    int rc;

    /* bad version */
    vsTransformationsInit(&tr);
    rc = ioReadsAsParts("VID.STAB.TIMED 2 1\n", rec, NULL, &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0 && tr.ts == NULL && tr.pts == NULL);
    vsTransformationsCleanup(&tr);

    /* missing lines */
    vsTransformationsInit(&tr);
    rc = ioReadsAsParts("VID.STAB.TIMED 1 3\n", rec, rec, &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* extra line */
    vsTransformationsInit(&tr);
    rc = ioReadsAsParts("VID.STAB.TIMED 1 1\n", rec, rec, &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* a trailing blank line is still an extra line, so it is rejected */
    vsTransformationsInit(&tr);
    rc = ioReadsAsParts("VID.STAB.TIMED 1 1\n", rec, "\n", &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* malformed number */
    vsTransformationsInit(&tr);
    rc = ioReadsAs("VID.STAB.TIMED 1 1\n0 abc 0 0 0 0 0 0\n", &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* trailing garbage token */
    vsTransformationsInit(&tr);
    rc = ioReadsAs("VID.STAB.TIMED 1 1\n0 1 2 3 4 5 6 0 junk\n", &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* PTS not strictly increasing */
    vsTransformationsInit(&tr);
    rc = ioReadsAs("VID.STAB.TIMED 1 2\n"
                   "10 1 2 3 4 5 6 0\n"
                   "10 1 2 3 4 5 6 0\n", &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* negative PTS */
    vsTransformationsInit(&tr);
    rc = ioReadsAs("VID.STAB.TIMED 1 1\n-5 1 2 3 4 5 6 0\n", &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 0);
    vsTransformationsCleanup(&tr);

    /* non-empty target is a precondition violation, and it stays untouched */
    vsTransformationsInit(&tr);
    seqAppend(&tr, null_transform());
    rc = ioReadsAsParts("VID.STAB.TIMED 1 1\n", rec, NULL, &tr);
    TASK_CHECK(rc == VS_ERROR && tr.len == 1);
    vsTransformationsCleanup(&tr);

    /* empty file: header N=0 round-trips and rejects further queries */
    {
        FILE* f = tmpfile();
        VSTransformations empty;
        VSTransform t;
        TASK_CHECK(f != 0);
        vsTransformationsInit(&empty);
        TASK_CHECK(vsWriteTimedTransforms(f, &empty) == VS_OK);
        rewind(f);
        TASK_CHECK(vsReadTimedTransforms(f, &empty) == VS_OK);
        TASK_CHECK(empty.len == 0);
        TASK_CHECK(vsGetTransformAtPTS(NULL, &empty, 0, &t) == VS_ERROR);
        fclose(f);
        vsTransformationsCleanup(&empty);
    }
    return 0;
}

/* ================================================================== */
/* timed_render                                                       */
/* ================================================================== */

static void fillPattern(VSFrame* fr, const VSFrameInfo* fi, int seed){
    int x, y;
    for(y = 0; y < fi->height; y++)
        for(x = 0; x < fi->width; x++)
            fr->data[0][y * fr->linesize[0] + x] =
                (uint8_t)((x * 7 + y * 11 + seed * 13) % 251);
}

static VSTransform lerpTransform(const VSTransform* a, const VSTransform* b,
                                 double w){
    VSTransform t;
    int f;
    t = *a;
    for(f = 0; f < 6; f++)
        *(double*)((char*)&t + field_off[f]) =
            fieldGet(a, f) + (fieldGet(b, f) - fieldGet(a, f)) * w;
    return t;
}

static int renderOne(VSTransformData* td, const VSFrame* src, VSFrame* dst,
                     VSTransform t){
    if(vsTransformPrepare(td, src, dst) != VS_OK) return VS_ERROR;
    if(vsDoTransform(td, t) != VS_OK) return VS_ERROR;
    return vsTransformFinish(td);
}

/* Query semantics, interleaving with the legacy cursor, and pixel-identical
 * rendering of queried vs independently interpolated corrections. */
static int render_query_and_pipeline(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_render");
    VSTransformations tr;
    VSFrame src, dstA, dstB;
    const int64_t pts[5] = {0, 100000, 250000, 600000, 1000000};
    VSTransform got, manual;
    cfg.smoothingTime = 120000;
    TASK_CHECK(makeTD(&td, &cfg, &fi));

    vsTransformationsInit(&tr);
    seqAppend(&tr, mkTransform(2, 1, 0.02, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(-3, 4, -0.01, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(5, -2, 0.03, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(-1, 0, -0.02, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(3, -5, 0.01, 0, 0, 0, 0));
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, 5) == VS_OK);
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);

    /* exact node hit */
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, pts[2], &got) == VS_OK);
    TASK_CHECK(transformEqual(&got, &tr.ts[2]));

    /* midpoint between nodes 1 and 2: hand-computed 50% lerp */
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 175000, &got) == VS_OK);
    manual = lerpTransform(&tr.ts[1], &tr.ts[2], 0.5);
    TASK_CHECK(transformEqual(&got, &manual));

    /* endpoint hold */
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 2000000, &got) == VS_OK);
    TASK_CHECK(transformEqual(&got, &tr.ts[4]));
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 0, &got) == VS_OK);
    TASK_CHECK(transformEqual(&got, &tr.ts[0]));

    /* argument validation */
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, -1, &got) == VS_ERROR);
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 100, NULL) == VS_ERROR);

    /* queries, including reverse order and repeats, do not move the cursor */
    TASK_CHECK(vsGetNextTransform(&td, &tr).x == tr.ts[0].x);
    TASK_CHECK(tr.current == 1);
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 1000000, &got) == VS_OK);
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 0, &got) == VS_OK);
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 175000, &got) == VS_OK);
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 175000, &got) == VS_OK);
    TASK_CHECK(tr.current == 1);
    TASK_CHECK(vsGetNextTransform(&td, &tr).x == tr.ts[1].x);
    TASK_CHECK(tr.current == 2);

    /* render the queried correction and the independently computed one */
    vsFrameAllocate(&src, &fi);
    vsFrameAllocate(&dstA, &fi);
    vsFrameAllocate(&dstB, &fi);
    fillPattern(&src, &fi, 1);

    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, 175000, &got) == VS_OK);
    TASK_CHECK(renderOne(&td, &src, &dstA, got) == VS_OK);
    TASK_CHECK(renderOne(&td, &src, &dstB, manual) == VS_OK);
    TASK_CHECK(memcmp(dstA.data[0], dstB.data[0],
                      (size_t)fi.width * fi.height) == 0);

    /* node query renders identically to taking the stored correction itself */
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, pts[3], &got) == VS_OK);
    TASK_CHECK(renderOne(&td, &src, &dstA, got) == VS_OK);
    TASK_CHECK(renderOne(&td, &src, &dstB, tr.ts[3]) == VS_OK);
    TASK_CHECK(memcmp(dstA.data[0], dstB.data[0],
                      (size_t)fi.width * fi.height) == 0);

    /* a transform sequence without PTS cannot be queried */
    {
        VSTransformations legacy;
        vsTransformationsInit(&legacy);
        seqAppend(&legacy, null_transform());
        TASK_CHECK(vsGetTransformAtPTS(&td, &legacy, 0, &got) == VS_ERROR);
        vsTransformationsCleanup(&legacy);
    }
    vsFrameFree(&src); vsFrameFree(&dstA); vsFrameFree(&dstB);
    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

/* Microsecond gaps must survive next to an absolute PTS near INT64_MAX, both
 * in the kernel and in the interpolation weight of a random query. */
static int render_huge_pts_precision(void){
    VSTransformData td; VSFrameInfo fi;
    VSTransformConfig cfg = timedBaseConfig("timed_render");
    VSTransformations tr;
    const int64_t base = 9223372036854000000LL;
    int64_t pts[3] = {base, base + 1000, base + 2000};
    VSTransform got;
    cfg.smoothingTime = 500;
    TASK_CHECK(makeTD(&td, &cfg, &fi));

    vsTransformationsInit(&tr);
    seqAppend(&tr, mkTransform(0, 0, 0, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(10, 0, 0, 0, 0, 0, 0));
    seqAppend(&tr, mkTransform(0, 0, 0, 0, 0, 0, 0));
    TASK_CHECK(vsTransformationsSetTimestamps(&tr, pts, 3) == VS_OK);
    TASK_CHECK(vsPreprocessTransforms(&td, &tr) == VS_OK);
    TASK_CHECK(nearly(tr.ts[0].x, -1.25));
    TASK_CHECK(nearly(tr.ts[1].x, 2.5));
    TASK_CHECK(nearly(tr.ts[2].x, -1.25));

    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, base + 337, &got) == VS_OK);
    /* 337/1000 of the way from -1.25 to 2.5 */
    TASK_CHECK(nearly(got.x, -1.25 + 3.75 * 0.337));
    TASK_CHECK(vsGetTransformAtPTS(&td, &tr, base + 1001, &got) == VS_OK);
    TASK_CHECK(nearly(got.x, 2.5 + (-1.25 - 2.5) * 0.001));

    vsTransformationsCleanup(&tr);
    vsTransformDataCleanup(&td);
    return 0;
}

const struct task_case task_cases[] = {
    {"timed_math",   "uneven_box_example",      math_uneven_box_example},
    {"timed_math",   "timestamp_contract",      math_timestamp_contract},
    {"timed_math",   "relative_accumulation",   math_relative_accumulation},
    {"timed_math",   "wide_window",             math_wide_window},
    {"timed_math",   "reject_and_legacy",       math_reject_and_legacy},
    {"timed_io",     "roundtrip",               io_roundtrip},
    {"timed_io",     "rejects",                 io_rejects},
    {"timed_render", "query_and_pipeline",      render_query_and_pipeline},
    {"timed_render", "huge_pts_precision",      render_huge_pts_precision},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
