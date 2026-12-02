/*
 * task_support/scene_rotation_test.c
 *
 * Regression for the four-channel ACN/SN3D first-order [W,Y,Z,X] scene
 * rotation node in task_support/scene_rotation_node.h.
 *
 * This file has no main(): task_review/driver.c is linked by the review
 * harness and runs every case registered in task_cases[] below. The three
 * groups (normal / boundary / compatibility) are exactly the groups the
 * review driver iterates. All content assertions use TASK_CHECK.
 */

#include "task_review/check.h"
#include "task_support/scene_rotation_node.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TASK_PI_F 3.14159265358979323846f

/* ------------------------------------------------------------------------- */
/* Small test utilities                                                      */
/* ------------------------------------------------------------------------- */

static int feqf(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

/* Double-precision independent reference for the quaternion rotation math. */
static void ref_q_normalize(double q[4])
{
    double n = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    unsigned i;
    if (n > 0.0) {
        for (i = 0; i < 4; i += 1) q[i] /= n;
    }
}

/* Promote a float [w,x,y,z] quaternion to the double reference and normalize. */
static void ref_q_from_floats(double out[4], const float in[4])
{
    unsigned i;
    for (i = 0; i < 4; i += 1) out[i] = (double)in[i];
    ref_q_normalize(out);
}

static void ref_q_slerp(const double a[4], const double b[4], double t, double out[4])
{
    double bb[4];
    double dot, theta, st, wa, wb;
    unsigned i;

    if (t <= 0.0) { memcpy(out, a, sizeof(double) * 4); return; }
    if (t >= 1.0) { memcpy(out, b, sizeof(double) * 4); return; }

    memcpy(bb, b, sizeof(bb));
    dot = a[0]*bb[0] + a[1]*bb[1] + a[2]*bb[2] + a[3]*bb[3];
    if (dot < 0.0) {
        dot = -dot;
        for (i = 0; i < 4; i += 1) bb[i] = -bb[i];
    }
    if (dot > 1.0) dot = 1.0;
    theta = acos(dot);
    st = sin(theta);
    if (st < 1e-12) {
        for (i = 0; i < 4; i += 1) out[i] = a[i] + t * (bb[i] - a[i]);
        ref_q_normalize(out);
        return;
    }
    wa = sin((1.0 - t) * theta) / st;
    wb = sin(t * theta) / st;
    for (i = 0; i < 4; i += 1) out[i] = wa * a[i] + wb * bb[i];
    ref_q_normalize(out);
}

typedef struct
{
    ma_uint64 frame;
    double q[4];
} ref_keyframe;

static void ref_plan_pose(const ref_keyframe* keys, unsigned count, ma_uint64 frame, double qOut[4])
{
    unsigned i;
    if (count == 0) { qOut[0]=1; qOut[1]=qOut[2]=qOut[3]=0; return; }
    if (frame <= keys[0].frame) { memcpy(qOut, keys[0].q, sizeof(double)*4); return; }
    if (frame >= keys[count-1].frame) { memcpy(qOut, keys[count-1].q, sizeof(double)*4); return; }
    for (i = 0; i + 1 < count; i += 1) {
        if (frame < keys[i+1].frame) {
            double t = ((double)frame - (double)keys[i].frame) /
                       ((double)keys[i+1].frame - (double)keys[i].frame);
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            ref_q_slerp(keys[i].q, keys[i+1].q, t, qOut);
            return;
        }
    }
    memcpy(qOut, keys[count-1].q, sizeof(double)*4);
}

static void ref_rotate(const double q[4], double x, double y, double z,
                      double* pX, double* pY, double* pZ)
{
    double w=q[0], qx=q[1], qy=q[2], qz=q[3];
    *pX = (1-2*(qy*qy+qz*qz))*x + (2*(qx*qy-w*qz))*y + (2*(qx*qz+w*qy))*z;
    *pY = (2*(qx*qy+w*qz))*x + (1-2*(qx*qx+qz*qz))*y + (2*(qy*qz-w*qx))*z;
    *pZ = (2*(qx*qz-w*qy))*x + (2*(qy*qz+w*qx))*y + (1-2*(qx*qx+qy*qy))*z;
}

/* Check one ACN [W,Y,Z,X] frame against the reference rotation of srcFrame. */
static int frame_matches_ref(const float* rec, const float* srcFrame, const double q[4], float eps)
{
    double xo, yo, zo;
    ref_rotate(q, (double)srcFrame[3], (double)srcFrame[1], (double)srcFrame[2], &xo, &yo, &zo);
    return feqf(rec[0], srcFrame[0], eps) &&
           feqf(rec[1], (float)yo, eps) &&
           feqf(rec[2], (float)zo, eps) &&
           feqf(rec[3], (float)xo, eps);
}

static float frame_vector_l2_energy(const float* f)
{
    /* Non-W channels are [Y, Z, X] = indices 1,2,3. */
    return f[1]*f[1] + f[2]*f[2] + f[3]*f[3];
}

static float max_abs_diff(const float* a, const float* b, size_t count)
{
    float m = 0.0f;
    size_t i;
    for (i = 0; i < count; i += 1) {
        float d = fabsf(a[i] - b[i]);
        if (d > m) m = d;
    }
    return m;
}

/* Deterministic asymmetric four-channel pattern. */
static void fill_pattern(float* src, ma_uint64 frames, unsigned seed)
{
    ma_uint64 i;
    for (i = 0; i < frames; i += 1) {
        src[(size_t)i*4 + 0] = 1.0f + (float)(((unsigned)i * 7u + seed) % 13u) * 0.125f; /* W */
        src[(size_t)i*4 + 3] = 0.5f + 0.01f * (float)(((unsigned)i * 3u + seed) % 17u);    /* X */
        src[(size_t)i*4 + 1] = -0.25f + 0.02f * (float)(((unsigned)i * 5u + seed) % 11u);  /* Y */
        src[(size_t)i*4 + 2] = 0.125f + 0.015f * (float)(((unsigned)i * 11u + seed) % 19u); /* Z */
    }
}

static void qz90(float q[4]) { ma_scene_rotation_q_from_axis_angle(0.0f, 0.0f, 1.0f, TASK_PI_F * 0.5f, q); }
static void qx90(float q[4]) { ma_scene_rotation_q_from_axis_angle(1.0f, 0.0f, 0.0f, TASK_PI_F * 0.5f, q); }
static void qy90(float q[4]) { ma_scene_rotation_q_from_axis_angle(0.0f, 1.0f, 0.0f, TASK_PI_F * 0.5f, q); }
static void qidentity(float q[4]) { q[0]=1.0f; q[1]=q[2]=q[3]=0.0f; }

/* ------------------------------------------------------------------------- */
/* Counting allocation callbacks (exercise the allocation-callback path).     */
/* ------------------------------------------------------------------------- */

typedef struct
{
    unsigned mallocCalls;
    unsigned reallocCalls;
    unsigned freeCalls;
    int liveBlocks;
} alloc_stats;

static void* task_cb_malloc(size_t sz, void* pUserData)
{
    alloc_stats* s = (alloc_stats*)pUserData;
    void* p = malloc(sz);
    if (p != NULL) {
        s->mallocCalls += 1;
        s->liveBlocks += 1;
    }
    return p;
}

static void* task_cb_realloc(void* p, size_t sz, void* pUserData)
{
    alloc_stats* s = (alloc_stats*)pUserData;
    void* q = realloc(p, sz);
    if (q != NULL) s->reallocCalls += 1;
    return q;
}

static void task_cb_free(void* p, void* pUserData)
{
    alloc_stats* s = (alloc_stats*)pUserData;
    if (p == NULL) return;
    free(p);
    s->freeCalls += 1;
    s->liveBlocks -= 1;
}

static ma_allocation_callbacks task_make_callbacks(alloc_stats* s)
{
    ma_allocation_callbacks cb;
    cb.pUserData = s;
    cb.onMalloc = task_cb_malloc;
    cb.onRealloc = task_cb_realloc;
    cb.onFree = task_cb_free;
    return cb;
}

/* Read totalFrames frames in fixed blocks; every read must be fully served. */
static int read_in_blocks(ma_node_graph* g, float* out, ma_uint64 totalFrames, ma_uint32 blockFrames)
{
    ma_uint64 done = 0;
    while (done < totalFrames) {
        ma_uint64 want = totalFrames - done;
        ma_uint64 got = 0;
        if ((ma_uint64)blockFrames < want) want = blockFrames;
        if (ma_node_graph_read_pcm_frames(g, out + (size_t)done * 4, want, &got) != MA_SUCCESS) {
            return 0;
        }
        if (got != want) return 0;
        done += got;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Minimal source -> rotation -> endpoint graph (no splitter).               */
/* ------------------------------------------------------------------------- */

typedef struct
{
    alloc_stats stats;
    ma_allocation_callbacks cb;
    ma_node_graph graph;
    ma_audio_buffer_ref srcRef;
    ma_data_source_node srcNode;
    ma_scene_rotation_node rot;
} direct_graph;

static int direct_graph_init(direct_graph* d, const float* src, ma_uint64 srcFrames,
                             const ma_scene_rotation_keyframe* plan, ma_uint32 planCount)
{
    ma_node_graph_config gc;
    ma_data_source_node_config dc;
    ma_result r;

    memset(d, 0, sizeof(*d));
    d->cb = task_make_callbacks(&d->stats);

    gc = ma_node_graph_config_init(MA_SCENE_ROTATION_CHANNELS);
    if (ma_node_graph_init(&gc, &d->cb, &d->graph) != MA_SUCCESS) return 0;

    if (ma_audio_buffer_ref_init(ma_format_f32, MA_SCENE_ROTATION_CHANNELS, src, srcFrames,
                                &d->srcRef) != MA_SUCCESS) {
        return 0;
    }

    dc = ma_data_source_node_config_init((ma_data_source*)&d->srcRef);
    r = ma_data_source_node_init(&d->graph, &dc, &d->cb, &d->srcNode);
    if (r != MA_SUCCESS) return 0;

    r = ma_scene_rotation_node_init(&d->graph, &d->cb, plan, planCount, &d->rot);
    if (r != MA_SUCCESS) return 0;

    if (ma_node_attach_output_bus(&d->srcNode.base, 0, &d->rot.base, 0) != MA_SUCCESS) return 0;
    if (ma_node_attach_output_bus(&d->rot.base, 0, ma_node_graph_get_endpoint(&d->graph), 0) != MA_SUCCESS) {
        return 0;
    }
    return 1;
}

static void direct_graph_teardown(direct_graph* d)
{
    ma_scene_rotation_node_uninit(&d->rot, &d->cb);
    ma_data_source_node_uninit(&d->srcNode, &d->cb);
    ma_audio_buffer_ref_uninit(&d->srcRef);
    ma_node_graph_uninit(&d->graph, &d->cb);
}

/* Run a single four-channel frame through a fresh one-frame direct graph. */
static int run_single_frame(const float q[4], const float inFrame[4], float outFrame[4])
{
    direct_graph d;
    float src[4];
    ma_scene_rotation_keyframe kf;
    float out[4] = {0,0,0,0};
    ma_uint64 got = 0;
    int ok;

    memcpy(src, inFrame, sizeof(src));
    kf.frame = 0;
    memcpy(kf.quat, q, sizeof(kf.quat));

    if (!direct_graph_init(&d, src, 1, &kf, 1)) return 0;
    ok = (ma_node_graph_read_pcm_frames(&d.graph, out, 1, &got) == MA_SUCCESS && got == 1);
    if (ok) memcpy(outFrame, out, sizeof(out));
    direct_graph_teardown(&d);
    ok = ok && (d.stats.liveBlocks == 0);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Splitter integration fixture: shared source -> splitter -> rotation and   */
/* an independent recording bypass, both reaching the endpoint.              */
/* ------------------------------------------------------------------------- */

typedef struct
{
    alloc_stats stats;
    ma_allocation_callbacks cb;
    ma_node_graph graph;
    ma_audio_buffer_ref srcRef;
    ma_data_source_node srcNode;
    ma_splitter_node splitter;
    ma_scene_rotation_node rot;
    ma_scene_tap_node tapRot;
    ma_scene_tap_node tapByp;
} split_fixture;

static int split_fixture_init(split_fixture* f, const float* src, ma_uint64 srcFrames,
                              const ma_scene_rotation_keyframe* plan, ma_uint32 planCount,
                              float* recRot, float* recByp, ma_uint64 recCapFrames)
{
    ma_node_graph_config gc;
    ma_data_source_node_config dc;
    ma_splitter_node_config sc;
    ma_node* endpoint;

    memset(f, 0, sizeof(*f));
    f->cb = task_make_callbacks(&f->stats);

    gc = ma_node_graph_config_init(MA_SCENE_ROTATION_CHANNELS); /* processingSizeInFrames = 0 */
    if (ma_node_graph_init(&gc, &f->cb, &f->graph) != MA_SUCCESS) return 0;

    if (ma_audio_buffer_ref_init(ma_format_f32, MA_SCENE_ROTATION_CHANNELS, src, srcFrames,
                                &f->srcRef) != MA_SUCCESS) return 0;

    dc = ma_data_source_node_config_init((ma_data_source*)&f->srcRef);
    if (ma_data_source_node_init(&f->graph, &dc, &f->cb, &f->srcNode) != MA_SUCCESS) return 0;

    sc = ma_splitter_node_config_init(MA_SCENE_ROTATION_CHANNELS); /* 1 in, 2 out */
    if (ma_splitter_node_init(&f->graph, &sc, &f->cb, &f->splitter) != MA_SUCCESS) return 0;

    if (ma_scene_rotation_node_init(&f->graph, &f->cb, plan, planCount, &f->rot) != MA_SUCCESS) {
        return 0;
    }
    if (ma_scene_tap_node_init(&f->graph, &f->cb, recRot, recCapFrames, &f->tapRot) != MA_SUCCESS) {
        return 0;
    }
    if (ma_scene_tap_node_init(&f->graph, &f->cb, recByp, recCapFrames, &f->tapByp) != MA_SUCCESS) {
        return 0;
    }

    endpoint = ma_node_graph_get_endpoint(&f->graph);

    /* One shared source feeds the splitter; the two branches never re-fetch it. */
    if (ma_node_attach_output_bus(&f->srcNode.base, 0, &f->splitter.base, 0) != MA_SUCCESS) return 0;

    /* Rotation branch: splitter bus 0 -> rot -> rotTap -> endpoint. */
    if (ma_node_attach_output_bus(&f->splitter.base, 0, &f->rot.base, 0) != MA_SUCCESS) return 0;
    if (ma_node_attach_output_bus(&f->rot.base, 0, &f->tapRot.base, 0) != MA_SUCCESS) return 0;
    if (ma_node_attach_output_bus(&f->tapRot.base, 0, endpoint, 0) != MA_SUCCESS) return 0;

    /* Independent bypass branch: splitter bus 1 -> bypassTap -> endpoint. */
    if (ma_node_attach_output_bus(&f->splitter.base, 1, &f->tapByp.base, 0) != MA_SUCCESS) return 0;
    if (ma_node_attach_output_bus(&f->tapByp.base, 0, endpoint, 0) != MA_SUCCESS) return 0;

    return 1;
}

static void split_fixture_teardown(split_fixture* f)
{
    /* Taps first: their uninit detaches the branch connections as well. */
    ma_scene_tap_node_uninit(&f->tapRot, &f->cb);
    ma_scene_tap_node_uninit(&f->tapByp, &f->cb);
    ma_scene_rotation_node_uninit(&f->rot, &f->cb);
    ma_splitter_node_uninit(&f->splitter, &f->cb);
    ma_data_source_node_uninit(&f->srcNode, &f->cb);
    ma_audio_buffer_ref_uninit(&f->srcRef);
    ma_node_graph_uninit(&f->graph, &f->cb);
}

/* ========================================================================= */
/* normal group                                                              */
/* ========================================================================= */

/* Asymmetric ACN basis vectors through a fixed +90 degree rotation about +Z:
   +X must arrive at +Y, W must pass through, and all four ordered channels
   are checked on several distinct basis/asymmetric frames. */
static int case_normal_basis_z90(void)
{
    float q[4];
    /* Frames in fixed [W, Y, Z, X] order. */
    const float pcm[4 * 4] = {
        /* f0: W=10, vector +Y */ 10.0f,  1.0f, 0.0f, 0.0f,
        /* f1: W=20, vector +Z */ 20.0f,  0.0f, 1.0f, 0.0f,
        /* f2: W=30, vector +X */ 30.0f,  0.0f, 0.0f, 1.0f,
        /* f3: W=40, asymmetric (X=1,Y=1,Z=1) */ 40.0f, 1.0f, 1.0f, 1.0f
    };
    float out[4 * 4];
    ma_scene_rotation_keyframe plan;
    direct_graph d;
    ma_uint64 got = 0;
    unsigned i;

    qz90(q);
    plan.frame = 0;
    memcpy(plan.quat, q, sizeof(q));

    TASK_CHECK(direct_graph_init(&d, pcm, 4, &plan, 1));
    TASK_CHECK(ma_node_graph_read_pcm_frames(&d.graph, out, 4, &got) == MA_SUCCESS);
    TASK_CHECK(got == 4);
    TASK_CHECK(d.rot.callbackCount == 1);
    TASK_CHECK(d.rot.framesProcessed == 4);

    /* f0: +Y -> -X  => [W=10, Y'=0, Z'=0, X'=-1] */
    TASK_CHECK(out[0] == 10.0f);
    TASK_CHECK(feqf(out[1], 0.0f, 1e-6f));
    TASK_CHECK(feqf(out[2], 0.0f, 1e-6f));
    TASK_CHECK(feqf(out[3], -1.0f, 2e-6f));

    /* f1: +Z stays +Z => [20, 0, 1, 0] */
    TASK_CHECK(out[4] == 20.0f);
    TASK_CHECK(feqf(out[5], 0.0f, 1e-6f));
    TASK_CHECK(feqf(out[6], 1.0f, 2e-6f));
    TASK_CHECK(feqf(out[7], 0.0f, 1e-6f));

    /* f2: the mandated mapping: +X under +Z +90 -> +Y => [30, 1, 0, 0]. */
    TASK_CHECK(out[8] == 30.0f);
    TASK_CHECK(feqf(out[9], 1.0f, 2e-6f));
    TASK_CHECK(feqf(out[10], 0.0f, 1e-6f));
    TASK_CHECK(feqf(out[11], 0.0f, 1e-6f));

    /* f3: (X,Y,Z)=(1,1,1) under Rz90 -> (X',Y',Z')=(-1,1,1). */
    TASK_CHECK(out[12] == 40.0f);
    TASK_CHECK(feqf(out[13], 1.0f, 2e-6f)); /* Y' */
    TASK_CHECK(feqf(out[14], 1.0f, 2e-6f)); /* Z' */
    TASK_CHECK(feqf(out[15], -1.0f, 2e-6f)); /* X' */

    /* Every W sample is bit-for-bit the input W. */
    for (i = 0; i < 4; i += 1) TASK_CHECK(out[i*4 + 0] == pcm[i*4 + 0]);

    direct_graph_teardown(&d);
    TASK_CHECK(d.stats.liveBlocks == 0);
    return 0;
}

/* Right-handed convention checks for vertical orientations: +90 about +X
   sends +Y to +Z (up), and +90 about +Y sends +Z to +X. */
static int case_normal_vertical_orientation(void)
{
    float qx[4], qy[4];
    float inY[4] = { 1.0f, 1.0f, 0.0f, 0.0f }; /* W=1, vector +Y (order W,Y,Z,X) */
    float inZ[4] = { 2.0f, 0.0f, 1.0f, 0.0f }; /* W=2, vector +Z */
    float out[4];

    qx90(qx);
    qy90(qy);

    TASK_CHECK(run_single_frame(qx, inY, out));
    TASK_CHECK(out[0] == 1.0f);                 /* W passes through */
    TASK_CHECK(feqf(out[1], 0.0f, 2e-6f));      /* Y' */
    TASK_CHECK(feqf(out[2], 1.0f, 2e-6f));      /* Z' = +1 : +Y lifted to vertical +Z */
    TASK_CHECK(feqf(out[3], 0.0f, 2e-6f));      /* X' */

    TASK_CHECK(run_single_frame(qy, inZ, out));
    TASK_CHECK(out[0] == 2.0f);
    TASK_CHECK(feqf(out[1], 0.0f, 2e-6f));      /* Y' */
    TASK_CHECK(feqf(out[2], 0.0f, 2e-6f));      /* Z' */
    TASK_CHECK(feqf(out[3], 1.0f, 2e-6f));      /* X' = +1 : +Z -> +X under +Y +90 */

    /* The same convention at the pure-math level for a non-axis quaternion. */
    {
        float q[4], qo[4];
        float xo, yo, zo;
        ma_scene_rotation_q_from_axis_angle(1.0f, 2.0f, 3.0f, 1.3f, q);
        ma_scene_rotation_rotate_vector(q, 0.3f, -0.7f, 1.1f, &xo, &yo, &zo);
        /* q and -q must give exactly the same matrix/action. */
        qo[0] = -q[0]; qo[1] = -q[1]; qo[2] = -q[2]; qo[3] = -q[3];
        {
            float x2, y2, z2;
            ma_scene_rotation_rotate_vector(qo, 0.3f, -0.7f, 1.1f, &x2, &y2, &z2);
            TASK_CHECK(xo == x2 && yo == y2 && zo == z2);
        }
        (void)qo;
    }
    return 0;
}

/* Time-varying plan: per-frame reference agreement, W passthrough at every
   frame, and L2 energy preservation measured in different time windows,
   with clearly distinct rotated directions at different moments. */
static int case_normal_l2_energy_and_time(void)
{
    enum { N = 160 };
    float src[N * 4];
    float out[N * 4];
    ma_scene_rotation_keyframe plan[2];
    ref_keyframe refPlan[2];
    direct_graph d;
    unsigned i;
    double eIn1 = 0, eOut1 = 0, eIn2 = 0, eOut2 = 0, eInHold = 0, eOutHold = 0;
    double q24[4], q120[4];
    unsigned mismatches = 0, wMismatches = 0;

    /* Constant unit +X vector; W is a distinct per-frame marker. */
    for (i = 0; i < N; i += 1) {
        src[i*4 + 0] = 1000.0f + (float)i;
        src[i*4 + 1] = 0.0f; /* Y */
        src[i*4 + 2] = 0.0f; /* Z */
        src[i*4 + 3] = 1.0f; /* X */
    }

    qidentity(plan[0].quat); plan[0].frame = 0;
    qz90(plan[1].quat);      plan[1].frame = 128;
    refPlan[0].frame = 0;    refPlan[0].q[0]=1; refPlan[0].q[1]=refPlan[0].q[2]=refPlan[0].q[3]=0;
    {
        float qz[4]; qz90(qz);
        refPlan[1].frame = 128;
        refPlan[1].q[0] = qz[0]; refPlan[1].q[1] = qz[1]; refPlan[1].q[2] = qz[2]; refPlan[1].q[3] = qz[3];
        ref_q_normalize(refPlan[1].q);
    }

    TASK_CHECK(direct_graph_init(&d, src, N, plan, 2));
    TASK_CHECK(read_in_blocks(&d.graph, out, N, 16));
    TASK_CHECK(ma_node_graph_get_time(&d.graph) == N);

    for (i = 0; i < N; i += 1) {
        double q[4];
        ref_plan_pose(refPlan, 2, i, q);
        if (!frame_matches_ref(out + i*4, src + i*4, q, 2.0e-5f)) mismatches += 1;
        if (out[i*4 + 0] != src[i*4 + 0]) wMismatches += 1;
    }
    TASK_CHECK(mismatches == 0);
    TASK_CHECK(wMismatches == 0);

    /* L2 vector energy in two earlier windows and the final hold window. */
    for (i = 16; i < 32; i += 1) {
        eIn1 += frame_vector_l2_energy(src + i*4);
        eOut1 += frame_vector_l2_energy(out + i*4);
    }
    for (i = 112; i < 128; i += 1) {
        eIn2 += frame_vector_l2_energy(src + i*4);
        eOut2 += frame_vector_l2_energy(out + i*4);
    }
    for (i = 128; i < N; i += 1) {
        eInHold += frame_vector_l2_energy(src + i*4);
        eOutHold += frame_vector_l2_energy(out + i*4);
    }
    TASK_CHECK(eIn1 > 15.9 && eIn1 < 16.1);
    TASK_CHECK(fabs(eOut1 - eIn1) <= 1.0e-4 * eIn1);
    TASK_CHECK(fabs(eOut2 - eIn2) <= 1.0e-4 * eIn2);
    TASK_CHECK(fabs(eOutHold - eInHold) <= 1.0e-4 * eInHold);

    /* The direction changes with time and must match the scheduled pose. */
    ref_plan_pose(refPlan, 2, 24, q24);
    ref_plan_pose(refPlan, 2, 120, q120);
    TASK_CHECK(frame_matches_ref(out + 24*4, src + 24*4, q24, 2.0e-5f));
    TASK_CHECK(frame_matches_ref(out + 120*4, src + 120*4, q120, 2.0e-5f));
    TASK_CHECK(fabsf(out[24*4 + 1] - out[120*4 + 1]) > 0.5f); /* ~0.29 vs ~0.995 */

    /* After the last keyframe the pose clamps to +Z90: +X -> +Y. */
    TASK_CHECK(feqf(out[150*4 + 1], 1.0f, 2e-5f));
    TASK_CHECK(feqf(out[150*4 + 3], 0.0f, 2e-5f));

    direct_graph_teardown(&d);
    TASK_CHECK(d.stats.liveBlocks == 0);
    return 0;
}

/* ========================================================================= */
/* boundary group                                                            */
/* ========================================================================= */

/* Shortest-arc slerp behaviour, midpoint orientation, endpoint handling and
   q/-q action equivalence at the math level. */
static int case_boundary_slerp_shortest_arc(void)
{
    float id[4], qz90f[4], mid[4];
    float qA[4], qB[4], midArc[4];
    float xo, yo, zo;

    qidentity(id);
    qz90(qz90f);

    /* Midpoint of identity and +Z90 is +Z45: +X -> (cos45, +sin45, 0). */
    ma_scene_rotation_q_slerp(id, qz90f, 0.5f, mid);
    TASK_CHECK(feqf(mid[0], cosf(TASK_PI_F / 8.0f), 2e-5f)); /* w = cos(22.5) */
    TASK_CHECK(feqf(mid[3], sinf(TASK_PI_F / 8.0f), 2e-5f)); /* z = sin(22.5) */
    TASK_CHECK(feqf(mid[1], 0.0f, 1e-6f));
    TASK_CHECK(feqf(mid[2], 0.0f, 1e-6f));
    ma_scene_rotation_rotate_vector(mid, 1.0f, 0.0f, 0.0f, &xo, &yo, &zo);
    TASK_CHECK(feqf(xo, 0.70710678f, 2e-5f));
    TASK_CHECK(feqf(yo, 0.70710678f, 2e-5f));
    TASK_CHECK(feqf(zo, 0.0f, 1e-6f));

    /* Endpoints are exact. */
    {
        float t0[4], t1[4];
        ma_scene_rotation_q_slerp(qz90f, id, 0.0f, t0);
        ma_scene_rotation_q_slerp(qz90f, id, 1.0f, t1);
        TASK_CHECK(memcmp(t0, qz90f, sizeof(qz90f)) == 0);
        TASK_CHECK(memcmp(t1, id, sizeof(id)) == 0);
    }

    /* Near-antipodal key quaternions describe rotations +170 and -170 about
       +Z; the shortest arc between the orientations passes through +180, so
       the t=0.5 pose maps +X to -X (not the long 340-degree path). */
    ma_scene_rotation_q_from_axis_angle(0, 0, 1, TASK_PI_F * 170.0f / 180.0f, qA);
    ma_scene_rotation_q_from_axis_angle(0, 0, 1, -TASK_PI_F * 170.0f / 180.0f, qB);
    TASK_CHECK(qA[0] * qB[0] + qA[3] * qB[3] < 0.0f); /* raw dot is negative */
    ma_scene_rotation_q_slerp(qA, qB, 0.5f, midArc);
    ma_scene_rotation_rotate_vector(midArc, 1.0f, 0.0f, 0.0f, &xo, &yo, &zo);
    TASK_CHECK(feqf(xo, -1.0f, 2e-4f));
    TASK_CHECK(feqf(yo, 0.0f, 2e-4f));
    TASK_CHECK(feqf(zo, 0.0f, 2e-4f));

    /* Normalization makes q and -q the same stored pose. */
    {
        float raw[4] = { 0.3f, -0.4f, 0.5f, 0.6f };
        float a[4], b[4];
        float neg[4] = { -raw[0], -raw[1], -raw[2], -raw[3] };
        TASK_CHECK(ma_scene_rotation_q_normalize_canonical(raw, a));
        TASK_CHECK(ma_scene_rotation_q_normalize_canonical(neg, b));
        TASK_CHECK(memcmp(a, b, sizeof(a)) == 0);
    }
    return 0;
}

/* Two graph runs with the same schedule but every quaternion negated must
   produce bit-identical PCM: normalization + canonicalization removes the
   q/-q ambiguity end to end. */
static int case_boundary_q_sign_plan_equivalence(void)
{
    enum { N = 96 };
    float src[N * 4];
    float outA[N * 4], outB[N * 4];
    ma_scene_rotation_keyframe planA[3], planB[3];
    direct_graph dA, dB;
    unsigned i;

    fill_pattern(src, N, 11);

    qidentity(planA[0].quat); planA[0].frame = 0;
    qz90(planA[1].quat);      planA[1].frame = 32;
    qx90(planA[2].quat);      planA[2].frame = 80;
    for (i = 0; i < 3; i += 1) {
        planB[i].frame = planA[i].frame;
        planB[i].quat[0] = -planA[i].quat[0];
        planB[i].quat[1] = -planA[i].quat[1];
        planB[i].quat[2] = -planA[i].quat[2];
        planB[i].quat[3] = -planA[i].quat[3];
    }

    TASK_CHECK(direct_graph_init(&dA, src, N, planA, 3));
    TASK_CHECK(direct_graph_init(&dB, src, N, planB, 3));
    TASK_CHECK(read_in_blocks(&dA.graph, outA, N, 8));
    TASK_CHECK(read_in_blocks(&dB.graph, outB, N, 8));

    /* The stored active poses must be identical at several frames. */
    {
        float qa[4], qb[4];
        ma_scene_rotation_node_get_pose(&dA.rot, 40, qa);
        ma_scene_rotation_node_get_pose(&dB.rot, 40, qb);
        TASK_CHECK(memcmp(qa, qb, sizeof(qa)) == 0);
        ma_scene_rotation_node_get_pose(&dA.rot, 88, qa);
        ma_scene_rotation_node_get_pose(&dB.rot, 88, qb);
        TASK_CHECK(memcmp(qa, qb, sizeof(qa)) == 0);
    }

    /* Exact sample equivalence across the whole rendered timeline. */
    TASK_CHECK(memcmp(outA, outB, sizeof(outA)) == 0);

    /* Sanity: the schedule actually rotates something relative to identity. */
    {
        float idOut[N * 4];
        ma_scene_rotation_keyframe idPlan;
        direct_graph dI;
        qidentity(idPlan.quat); idPlan.frame = 0;
        TASK_CHECK(direct_graph_init(&dI, src, N, &idPlan, 1));
        TASK_CHECK(read_in_blocks(&dI.graph, idOut, N, 8));
        TASK_CHECK(max_abs_diff(outA, idOut, N * 4) > 0.05f);
        direct_graph_teardown(&dI);
        TASK_CHECK(dI.stats.liveBlocks == 0);
    }

    direct_graph_teardown(&dA);
    direct_graph_teardown(&dB);
    TASK_CHECK(dA.stats.liveBlocks == 0);
    TASK_CHECK(dB.stats.liveBlocks == 0);
    return 0;
}

/* Invalid / non-finite / non-increasing replacement plans are rejected and
   the previous plan stays active; a later valid replacement is accepted. */
static int case_boundary_invalid_plans_retained(void)
{
    enum { N = 128 };
    float src[N * 4];
    float out[N * 4];
    ma_scene_rotation_keyframe initial;
    ma_scene_rotation_keyframe badNaN = { 16, { NAN, 0.0f, 0.0f, 1.0f } };
    ma_scene_rotation_keyframe badInf = { 16, { INFINITY, 0.0f, 0.0f, 1.0f } };
    ma_scene_rotation_keyframe badZero = { 16, { 0.0f, 0.0f, 0.0f, 0.0f } };
    ma_scene_rotation_keyframe badOrder[2] = {
        { 16, { 0.7071f, 0.0f, 0.0f, 0.7071f } },
        { 8,  { 0.7071f, 0.7071f, 0.0f, 0.0f } }
    };
    ma_scene_rotation_keyframe badEqual[2] = {
        { 16, { 1.0f, 0.0f, 0.0f, 0.0f } },
        { 16, { 0.7071f, 0.0f, 0.0f, 0.7071f } }
    };
    ma_scene_rotation_keyframe tooMany[MA_SCENE_ROTATION_MAX_KEYFRAMES + 1];
    ma_scene_rotation_keyframe good[1];
    direct_graph d;
    float qNow[4];

    /* Constant unit +X source. */
    {
        unsigned i;
        for (i = 0; i < N; i += 1) {
            src[i*4+0] = 1.0f; src[i*4+1] = 0.0f; src[i*4+2] = 0.0f; src[i*4+3] = 1.0f;
        }
    }
    qz90(initial.quat); initial.frame = 0;

    TASK_CHECK(direct_graph_init(&d, src, N, &initial, 1));
    TASK_CHECK(read_in_blocks(&d.graph, out, 8, 8)); /* advance graph clock to 8 */
    TASK_CHECK(ma_node_graph_get_time(&d.graph) == 8);
    TASK_CHECK(ma_scene_rotation_node_key_count(&d.rot) == 1);

    /* Every malformed submission must fail... */
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, NULL, 1) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, NULL, 0) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(NULL, &initial, 1) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, &badNaN, 1) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, &badInf, 1) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, &badZero, 1) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, badOrder, 2) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, badEqual, 2) != MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, tooMany,
                                                MA_SCENE_ROTATION_MAX_KEYFRAMES + 1) != MA_SUCCESS);

    /* ...and the original plan is retained unchanged. */
    TASK_CHECK(ma_scene_rotation_node_key_count(&d.rot) == 1);
    ma_scene_rotation_node_get_pose(&d.rot, 100, qNow);
    {
        float qz[4]; qz90(qz);
        TASK_CHECK(feqf(qNow[0], qz[0], 1e-6f) && feqf(qNow[3], qz[3], 1e-6f));
    }
    TASK_CHECK(read_in_blocks(&d.graph, out + 8*4, 16, 8)); /* frames 8..23 still qz90 */
    TASK_CHECK(feqf(out[8*4 + 1], 1.0f, 2e-5f));  /* frame 8: +X -> +Y */
    TASK_CHECK(feqf(out[23*4 + 1], 1.0f, 2e-5f));

    /* A valid replacement is accepted and spliced at the current frame (8). */
    qx90(good[0].quat); good[0].frame = 64;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, good, 1) == MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_key_count(&d.rot) == 2); /* anchor(8,qz90) + (64,qx90) */

    TASK_CHECK(read_in_blocks(&d.graph, out + 24*4, 40, 8)); /* frames 24..63 on [8,qz90)->(64,qx90] */
    /* Head-clamp of the spliced schedule at frame 8 returns the qz90 seam. */
    ma_scene_rotation_node_get_pose(&d.rot, 8, qNow);
    {
        float qz[4]; qz90(qz);
        TASK_CHECK(memcmp(qNow, qz, sizeof(qNow)) == 0);
    }
    /* Frames >= 64 clamp to the new qx90 pose; +X is invariant under Rx90. */
    TASK_CHECK(read_in_blocks(&d.graph, out + 64*4, 32, 8)); /* frames 64..95 */
    TASK_CHECK(feqf(out[64*4 + 3], 1.0f, 2e-5f)); /* X stays X under +X-axis rotation */
    TASK_CHECK(feqf(out[64*4 + 1], 0.0f, 2e-5f));
    TASK_CHECK(feqf(out[95*4 + 3], 1.0f, 2e-5f));

    direct_graph_teardown(&d);
    TASK_CHECK(d.stats.liveBlocks == 0);
    return 0;
}

/* Whole-block reads and one-frame fragmented reads must render the same
   absolute-frame schedule identically. */
static int case_boundary_block_vs_fragmented(void)
{
    enum { N = 128 };
    float src[N * 4];
    float outBlock[N * 4], outFrag[N * 4];
    ma_scene_rotation_keyframe plan[3];
    ref_keyframe refPlan[3];
    direct_graph dB, dF;
    unsigned i;
    unsigned mismatchesBlock = 0, mismatchesFrag = 0;

    fill_pattern(src, N, 23);

    qidentity(plan[0].quat); plan[0].frame = 0;
    qz90(plan[1].quat);      plan[1].frame = 48;
    qx90(plan[2].quat);      plan[2].frame = 96;
    refPlan[0].frame = 0; refPlan[0].q[0]=1; refPlan[0].q[1]=refPlan[0].q[2]=refPlan[0].q[3]=0;
    {
        float qz[4], qx[4]; qz90(qz); qx90(qx);
        refPlan[1].frame = 48; ref_q_from_floats(refPlan[1].q, qz);
        refPlan[2].frame = 96; ref_q_from_floats(refPlan[2].q, qx);
    }

    TASK_CHECK(direct_graph_init(&dB, src, N, plan, 3));
    TASK_CHECK(direct_graph_init(&dF, src, N, plan, 3));

    /* One large read for the block path... */
    {
        ma_uint64 got = 0;
        TASK_CHECK(ma_node_graph_read_pcm_frames(&dB.graph, outBlock, N, &got) == MA_SUCCESS);
        TASK_CHECK(got == N);
    }
    /* ...and N one-frame reads for the fragmented path. */
    for (i = 0; i < N; i += 1) {
        ma_uint64 got = 0;
        TASK_CHECK(ma_node_graph_read_pcm_frames(&dF.graph, outFrag + (size_t)i*4, 1, &got) == MA_SUCCESS);
        TASK_CHECK(got == 1);
    }

    TASK_CHECK(dB.rot.callbackCount == 1);   /* the whole block was one callback */
    TASK_CHECK(dF.rot.callbackCount == N);   /* every frame pulled separately */

    TASK_CHECK(max_abs_diff(outBlock, outFrag, N*4) <= 1.0e-6f);

    for (i = 0; i < N; i += 1) {
        double q[4];
        ref_plan_pose(refPlan, 3, i, q);
        if (!frame_matches_ref(outBlock + i*4, src + i*4, q, 2.0e-5f)) mismatchesBlock += 1;
        if (!frame_matches_ref(outFrag + i*4, src + i*4, q, 2.0e-5f)) mismatchesFrag += 1;
    }
    TASK_CHECK(mismatchesBlock == 0);
    TASK_CHECK(mismatchesFrag == 0);

    direct_graph_teardown(&dB);
    direct_graph_teardown(&dF);
    TASK_CHECK(dB.stats.liveBlocks == 0);
    TASK_CHECK(dF.stats.liveBlocks == 0);
    return 0;
}

/* ========================================================================= */
/* compatibility group                                                       */
/* ========================================================================= */

/* The existing splitter shares one memory-stream source between the rotation
   branch and an independent bypass; allocation callbacks and the vtable node
   path are exercised; the endpoint mix equals the two branch recordings. */
static int case_compatibility_splitter_shared_source_bypass(void)
{
    enum { N = 256 };
    float src[N * 4];
    float recRot[N * 4], recByp[N * 4];
    float mix[N * 4];
    ma_scene_rotation_keyframe plan;
    split_fixture f;
    unsigned i, mixMismatch = 0, rotMismatch = 0;
    unsigned mallocCallsBeforeTeardown;

    fill_pattern(src, N, 7);
    qz90(plan.quat); plan.frame = 0; /* constant +Z90 over the whole stream */

    TASK_CHECK(split_fixture_init(&f, src, N, &plan, 1, recRot, recByp, N));
    TASK_CHECK(ma_node_graph_get_processing_size_in_frames(&f.graph) == 0);
    TASK_CHECK(f.stats.mallocCalls > 0); /* allocation callbacks were used */
    mallocCallsBeforeTeardown = f.stats.mallocCalls;

    TASK_CHECK(read_in_blocks(&f.graph, mix, N, 32));
    TASK_CHECK(ma_node_graph_get_time(&f.graph) == N);

    /* The memory source was consumed exactly once per delivered frame: the
       splitter fans the shared source out instead of fetching it twice. */
    TASK_CHECK(f.srcRef.cursor == (ma_uint64)N);
    TASK_CHECK(f.rot.callbackCount == (N / 32));
    TASK_CHECK(f.tapRot.recordedFrames == N);
    TASK_CHECK(f.tapByp.recordedFrames == N);

    /* The independent bypass is bit-identical to the shared source. */
    TASK_CHECK(memcmp(recByp, src, sizeof(src)) == 0);

    /* The rotation branch matches the reference at every frame. */
    for (i = 0; i < N; i += 1) {
        double q[4];
        ref_keyframe rk;
        rk.frame = 0;
        rk.q[0] = plan.quat[0]; rk.q[1] = plan.quat[1]; rk.q[2] = plan.quat[2]; rk.q[3] = plan.quat[3];
        ref_q_normalize(rk.q);
        ref_plan_pose(&rk, 1, i, q);
        if (!frame_matches_ref(recRot + i*4, src + i*4, q, 2.0e-5f)) rotMismatch += 1;
    }
    TASK_CHECK(rotMismatch == 0);
    TASK_CHECK(memcmp(recRot, recByp, sizeof(recRot)) != 0); /* rotation really changed the branch */

    /* Endpoint output is the sum of the two branches (the graph mixes them). */
    for (i = 0; i < N * 4; i += 1) {
        float expected = recRot[i] + recByp[i];
        if (!feqf(mix[i], expected, 2.0e-5f)) mixMismatch += 1;
    }
    TASK_CHECK(mixMismatch == 0);

    split_fixture_teardown(&f);
    TASK_CHECK(mallocCallsBeforeTeardown > 0);
    TASK_CHECK(f.stats.liveBlocks == 0); /* every callback allocation was freed */
    return 0;
}

typedef struct
{
    ma_uint64 clockAfterA;
    ma_uint64 clockAfterGap;
    ma_uint64 clockEnd;
    ma_uint64 rotCallbacksAfterA;
    ma_uint64 rotCallbacksDuringGap;
    ma_uint64 rotCallbacksEnd;
    ma_uint64 rotFrames;
    ma_uint64 rotRecorded;
    ma_uint64 bypRecorded;
    int liveBlocks;
} clock_scenario_info;

/* Run the 64 + (128 gap) + 64 frame timeline, optionally detaching the
   rotation branch for the middle 128 frames while the bypass keeps the graph
   clock running. */
static int run_clock_scenario(const float* src,
                              const ma_scene_rotation_keyframe* plan, unsigned planCount,
                              int gapped, float* recRot, float* recByp,
                              clock_scenario_info* info)
{
    enum { TOTAL = 256 };
    float mix[TOTAL * 4];
    split_fixture f;

    memset(info, 0, sizeof(*info));
    if (!split_fixture_init(&f, src, TOTAL, plan, planCount, recRot, recByp, TOTAL)) return 0;

    if (!read_in_blocks(&f.graph, mix, 64, 16)) return 0; /* phase A: [0,64) */
    info->clockAfterA = ma_node_graph_get_time(&f.graph);
    info->rotCallbacksAfterA = f.rot.callbackCount;

    if (gapped) {
        /* Disconnect the rotation node's own output bus from its downstream
           tap. The rotation node becomes unreachable and is not pulled at
           all; the bypass branch stays attached and keeps the graph clock
           advancing. Endpoint attachment order is untouched. */
        if (ma_node_detach_output_bus(&f.rot.base, 0) != MA_SUCCESS) return 0;
        if (!read_in_blocks(&f.graph, mix + 64*4, 128, 16)) return 0; /* gap: [64,192) */
        info->clockAfterGap = ma_node_graph_get_time(&f.graph);
        info->rotCallbacksDuringGap = f.rot.callbackCount;
        /* Reconnect the rotation output; its pose must resume on the
           absolute graph clock rather than its stale local cursor. */
        if (ma_node_attach_output_bus(&f.rot.base, 0, &f.tapRot.base, 0) != MA_SUCCESS) {
            return 0;
        }
        if (!read_in_blocks(&f.graph, mix + 192*4, 64, 16)) return 0; /* phase C: [192,256) */
    } else {
        if (!read_in_blocks(&f.graph, mix + 64*4, 192, 16)) return 0; /* contiguous control */
    }

    info->clockEnd = ma_node_graph_get_time(&f.graph);
    info->rotCallbacksEnd = f.rot.callbackCount;
    info->rotFrames = f.rot.framesProcessed;
    info->rotRecorded = f.tapRot.recordedFrames;
    info->bypRecorded = f.tapByp.recordedFrames;

    split_fixture_teardown(&f);
    info->liveBlocks = f.stats.liveBlocks;
    return 1;
}

/* Temporary disconnect/reconnect: while the rotation node is not pulled,
   the bypass branch keeps advancing the graph clock; after reconnect the
   rotation continues at the absolute frame position (compared against a
   never-disconnected control run at the same timeline). */
static int case_compatibility_disconnect_reconnect_clock(void)
{
    enum { SRC_FRAMES = 512 };
    float src[SRC_FRAMES * 4];
    float ctrlRot[256*4], ctrlByp[256*4];
    float gapRot[256*4], gapByp[256*4];
    ma_scene_rotation_keyframe plan[2];
    ref_keyframe refPlan[2];
    clock_scenario_info ctrl, gap;
    double q192[4], q64[4];
    float exp64[4];

    fill_pattern(src, SRC_FRAMES, 31);

    qidentity(plan[0].quat); plan[0].frame = 0;
    qz90(plan[1].quat);      plan[1].frame = 128; /* slerp to +Z90 by frame 128, then hold */
    refPlan[0].frame = 0; refPlan[0].q[0]=1; refPlan[0].q[1]=refPlan[0].q[2]=refPlan[0].q[3]=0;
    {
        float qz[4]; qz90(qz);
        refPlan[1].frame = 128; ref_q_from_floats(refPlan[1].q, qz);
    }

    TASK_CHECK(run_clock_scenario(src, plan, 2, 0, ctrlRot, ctrlByp, &ctrl));
    TASK_CHECK(run_clock_scenario(src, plan, 2, 1, gapRot, gapByp, &gap));

    TASK_CHECK(ctrl.liveBlocks == 0);
    TASK_CHECK(gap.liveBlocks == 0);
    TASK_CHECK(ctrl.clockEnd == 256 && gap.clockEnd == 256);
    TASK_CHECK(gap.clockAfterA == 64);
    TASK_CHECK(gap.clockAfterGap == 192); /* graph clock advanced through the disconnected span */

    /* The rotation node was pulled only for the 64 pre-gap and 64 post-gap
       frames; nothing during the 128-frame disconnect. */
    TASK_CHECK(gap.rotCallbacksAfterA == 4);
    TASK_CHECK(gap.rotCallbacksDuringGap == 4);
    TASK_CHECK(gap.rotCallbacksEnd == 8);
    TASK_CHECK(gap.rotFrames == 128);
    TASK_CHECK(gap.rotRecorded == 128);
    TASK_CHECK(gap.bypRecorded == 256);
    TASK_CHECK(ctrl.rotRecorded == 256);
    TASK_CHECK(ctrl.rotCallbacksEnd == 16);

    /* The bypass branch delivered the whole source stream in both runs. */
    TASK_CHECK(memcmp(gapByp, src, 256 * 4 * sizeof(float)) == 0);
    TASK_CHECK(memcmp(ctrlByp, src, 256 * 4 * sizeof(float)) == 0);

    /* Pre-gap slice matches the control at absolute frames [0,64). */
    TASK_CHECK(max_abs_diff(gapRot, ctrlRot, 64 * 4) <= 1.0e-6f);

    /* Post-gap recording starts at record index 64 but corresponds to graph
       frames [192,256); it must match the control's absolute slice [192,256). */
    TASK_CHECK(max_abs_diff(gapRot + 64 * 4, ctrlRot + 192 * 4, 64 * 4) <= 2.0e-5f);

    /* Explicit first post-reconnect frame uses the graph-clock pose at 192
       (clamped +Z90), not the stale cursor pose at frame 64 (+Z45). */
    ref_plan_pose(refPlan, 2, 192, q192);
    ref_plan_pose(refPlan, 2, 64, q64);
    TASK_CHECK(frame_matches_ref(gapRot + 64 * 4, src + 192 * 4, q192, 2.0e-5f));
    {
        double xo, yo, zo;
        ref_rotate(q64, (double)src[192*4+3], (double)src[192*4+1], (double)src[192*4+2], &xo, &yo, &zo);
        exp64[0] = src[192*4+0]; exp64[1] = (float)yo; exp64[2] = (float)zo; exp64[3] = (float)xo;
        TASK_CHECK(max_abs_diff(gapRot + 64*4, exp64, 4) > 0.2f); /* clearly the later pose */
    }
    return 0;
}

/* Plan replacement between reads: the new schedule is spliced at the current
   graph frame with the old plan's pose as the seam, so there is no jump at
   the substitution boundary and delivered samples are untouched. */
static int case_compatibility_plan_replacement_seam(void)
{
    enum { N = 192 };
    float src[N * 4];
    float out0[32*4], out1[32*4], out2[32*4], out3[32*4], out4[64*4];
    ma_scene_rotation_keyframe p0;
    ma_scene_rotation_keyframe p1[1], p2[1], bad;
    direct_graph d;
    float seam96[4];

    /* Constant unit +X, W marker. */
    {
        unsigned i;
        for (i = 0; i < N; i += 1) {
            src[i*4+0] = 500.0f + (float)i;
            src[i*4+1] = 0.0f; src[i*4+2] = 0.0f; src[i*4+3] = 1.0f;
        }
    }
    qidentity(p0.quat); p0.frame = 0;
    TASK_CHECK(direct_graph_init(&d, src, N, &p0, 1));

    /* Frames [0,32): identity. */
    TASK_CHECK(read_in_blocks(&d.graph, out0, 32, 32));
    TASK_CHECK(ma_node_graph_get_time(&d.graph) == 32);
    TASK_CHECK(feqf(out0[0*4+3], 1.0f, 1e-6f));
    TASK_CHECK(feqf(out0[31*4+3], 1.0f, 1e-6f));
    TASK_CHECK(out0[31*4+0] == src[31*4+0]);

    /* Replace at now=32 with a key at frame 64: seam anchor is (32, identity). */
    qz90(p1[0].quat); p1[0].frame = 64;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, p1, 1) == MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_key_count(&d.rot) == 2);

    /* Frames [32,64): slerp identity -> qz90; frame 32 must stay identity. */
    TASK_CHECK(read_in_blocks(&d.graph, out1, 32, 32));
    TASK_CHECK(feqf(out1[0*4+3], 1.0f, 2e-6f)); /* seam frame 32: +X still +X */
    TASK_CHECK(feqf(out1[0*4+1], 0.0f, 2e-6f));
    TASK_CHECK(feqf(out1[16*4+1], sinf(TASK_PI_F/4.0f), 2e-5f)); /* frame 48 -> qz45 */
    TASK_CHECK(feqf(out1[16*4+3], cosf(TASK_PI_F/4.0f), 2e-5f));

    /* Frames [64,96): clamped qz90 -> +X becomes +Y. */
    TASK_CHECK(read_in_blocks(&d.graph, out2, 32, 32));
    TASK_CHECK(feqf(out2[0*4+1], 1.0f, 2e-5f));  /* frame 64 */
    TASK_CHECK(feqf(out2[31*4+1], 1.0f, 2e-5f)); /* frame 95 */

    /* At now=96 a malformed plan is rejected and the qz90 schedule survives. */
    bad.frame = 100;
    bad.quat[0] = 0.0f; bad.quat[1] = 0.0f; bad.quat[2] = 0.0f; bad.quat[3] = 0.0f;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, &bad, 1) != MA_SUCCESS);
    ma_scene_rotation_node_get_pose(&d.rot, 96, seam96);
    {
        float qz[4]; qz90(qz);
        TASK_CHECK(memcmp(seam96, qz, sizeof(seam96)) == 0);
    }

    /* Replace with qx90 key at 128; seam at 96 continues the qz90 pose. */
    qx90(p2[0].quat); p2[0].frame = 128;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&d.rot, p2, 1) == MA_SUCCESS);
    TASK_CHECK(ma_scene_rotation_node_key_count(&d.rot) == 2);

    /* Frames [96,128): qz90 -> qx90 shortest arc; boundary sample continuity
       between frame 95 (out2 last) and frame 96 (out3 first) must match. */
    TASK_CHECK(read_in_blocks(&d.graph, out3, 32, 32));
    TASK_CHECK(feqf(out3[0*4+1], 1.0f, 2e-5f)); /* frame 96 seam: qz90 -> +Y */
    TASK_CHECK(fabsf(out2[31*4 + 1] - out3[0*4 + 1]) <= 2e-5f);
    TASK_CHECK(fabsf(out2[31*4 + 3] - out3[0*4 + 3]) <= 2e-5f);
    {
        /* Frame 112 is the t=0.5 slerp between qz90 and qx90; cross-check
           against the independent double reference on the spliced schedule. */
        ref_keyframe rf[2];
        double q[4], xo, yo, zo;
        float qz[4], qx[4];
        qz90(qz); qx90(qx);
        rf[0].frame = 96; ref_q_from_floats(rf[0].q, qz);
        rf[1].frame = 128; ref_q_from_floats(rf[1].q, qx);
        ref_plan_pose(rf, 2, 112, q);
        ref_rotate(q, 1.0, 0.0, 0.0, &xo, &yo, &zo); /* constant +X source */
        TASK_CHECK(feqf(out3[16*4 + 1], (float)yo, 3.0e-5f));
        TASK_CHECK(feqf(out3[16*4 + 3], (float)xo, 3.0e-5f));
        TASK_CHECK(feqf(out3[16*4 + 2], (float)zo, 3.0e-5f));
    }

    /* Frames [128,192): clamped qx90; +X is the rotation axis and stays +X. */
    TASK_CHECK(read_in_blocks(&d.graph, out4, 64, 32));
    TASK_CHECK(feqf(out4[0*4+3], 1.0f, 2e-5f));   /* frame 128 */
    TASK_CHECK(feqf(out4[0*4+1], 0.0f, 2e-5f));
    TASK_CHECK(feqf(out4[63*4+3], 1.0f, 2e-5f)); /* frame 191 */
    TASK_CHECK(out4[63*4+0] == src[191*4+0]);     /* W still passes */

    direct_graph_teardown(&d);
    TASK_CHECK(d.stats.liveBlocks == 0);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Registration: normal / boundary / compatibility groups.                    */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "normal",       "acn_basis_z90_w_passthrough",   case_normal_basis_z90 },
    { "normal",       "vertical_orientation_convention", case_normal_vertical_orientation },
    { "normal",       "l2_energy_and_time_varying",     case_normal_l2_energy_and_time },
    { "boundary",     "slerp_shortest_arc_sign_math",   case_boundary_slerp_shortest_arc },
    { "boundary",     "q_minus_q_plan_bit_equivalence", case_boundary_q_sign_plan_equivalence },
    { "boundary",     "invalid_plans_retain_original",  case_boundary_invalid_plans_retained },
    { "boundary",     "whole_block_vs_fragmented_read", case_boundary_block_vs_fragmented },
    { "compatibility","splitter_shared_source_bypass",  case_compatibility_splitter_shared_source_bypass },
    { "compatibility","disconnect_reconnect_graph_clock", case_compatibility_disconnect_reconnect_clock },
    { "compatibility","plan_replacement_seam_continuity", case_compatibility_plan_replacement_seam }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
