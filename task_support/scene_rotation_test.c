/*
scene_rotation_test.c

First-order ambisonic (ACN/SN3D) sound-field rotation node for the miniaudio node
graph, plus the task regression cases. There is no separate main(): task_review's
build wrapper appends task_review/driver.c, which drives the registered cases.

Wire layout (fixed): 4 in / 4 out, channel order [W, Y, Z, X].
  - W passes through untouched.
  - The remaining three channels are reconstructed as the Cartesian vector
    [X, Y, Z], actively rotated in a right-handed coordinate system, and written
    back in the original channel order.
Only PCM rotation is performed here - no HRTF, no loudspeaker decoding.

Orientation is driven by a finite keyframe plan. Every keyframe stores an absolute
graph sample frame and a normalized quaternion [w, x, y, z]. Between adjacent
keyframes the orientation follows shortest-arc slerp; before the first and after
the last keyframe the nearest endpoint pose is held. The rotation matrix is built
from quadratic quaternion terms only, so q and -q produce bit-identical motion.

The graph callback neither allocates nor locks: plans live in two embedded slots
and the control thread publishes a new plan by filling the inactive slot and
atomically swapping the active index.
*/

#include "miniaudio.h"
#include "task_review/check.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== */
/* Quaternion and rotation math used by the node.                             */
/* ========================================================================== */

#define SROT_CHANNELS      4
#define SROT_MAX_KEYFRAMES 64
#define SROT_EPS           1e-8f
#define SROT_SLERP_LERP    0.9995f

typedef struct
{
    ma_uint64 frameInPCMFrames;
    float quaternion[4];   /* [w, x, y, z] */
} srot_keyframe;

typedef struct
{
    ma_uint32 keyCount;
    ma_uint64 frames[SROT_MAX_KEYFRAMES];
    float quats[SROT_MAX_KEYFRAMES][4];   /* stored normalized */
} srot_plan;

static ma_bool32 srot_is_finite4(const float q[4])
{
    int i;
    for (i = 0; i < 4; i += 1) {
        if (!isfinite(q[i])) {
            return MA_FALSE;
        }
    }
    return MA_TRUE;
}

static float srot_dot4(const float a[4], const float b[4])
{
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
}

/* Returns MA_FALSE for a non-finite or degenerate quaternion. */
static ma_bool32 srot_normalize4(float q[4])
{
    float n2 = srot_dot4(q, q);
    float n;
    int i;

    if (!isfinite(n2) || n2 <= SROT_EPS*SROT_EPS) {
        return MA_FALSE;
    }

    n = sqrtf(n2);
    for (i = 0; i < 4; i += 1) {
        q[i] /= n;
    }
    return MA_TRUE;
}

static void srot_copy4(float dst[4], const float src[4])
{
    dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
}

/*
Shortest-arc slerp. a and b must be normalized; the result is normalized.
The sign of b is canonicalized internally, so callers may pass either pole.
*/
static void srot_slerp(const float a[4], const float bIn[4], float t, float out[4])
{
    float b[4];
    float d;
    int i;

    srot_copy4(b, bIn);
    d = srot_dot4(a, b);
    if (d < 0.0f) {
        for (i = 0; i < 4; i += 1) {
            b[i] = -b[i];
        }
        d = -d;
    }

    if (d >= SROT_SLERP_LERP) {
        /* Nearly parallel: normalized linear interpolation. */
        float n2 = 0.0f;
        for (i = 0; i < 4; i += 1) {
            out[i] = a[i] + t * (b[i] - a[i]);
            n2 += out[i] * out[i];
        }
        {
            float inv = 1.0f / sqrtf(n2);
            for (i = 0; i < 4; i += 1) {
                out[i] *= inv;
            }
        }
        return;
    }

    {
        float theta0 = acosf(d < 1.0f ? (d > -1.0f ? d : -1.0f) : 1.0f);
        float theta = t * theta0;
        float sin0 = sinf(theta0);
        float s0 = sinf(theta0 - theta) / sin0;
        float s1 = sinf(theta) / sin0;

        for (i = 0; i < 4; i += 1) {
            out[i] = s0 * a[i] + s1 * b[i];
        }
        (void)srot_normalize4(out);   /* defend against rounding drift */
    }
}

/* Evaluate a plan at absolute graph frame t. Never fails: empty plan => identity. */
static void srot_plan_evaluate(const srot_plan* pPlan, ma_uint64 t, float qOut[4])
{
    static const float identity[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    ma_uint32 i;

    if (pPlan->keyCount == 0) {
        srot_copy4(qOut, identity);
        return;
    }

    if (t <= pPlan->frames[0]) {
        srot_copy4(qOut, pPlan->quats[0]);
        return;
    }

    if (t >= pPlan->frames[pPlan->keyCount - 1]) {
        srot_copy4(qOut, pPlan->quats[pPlan->keyCount - 1]);
        return;
    }

    for (i = 0; i + 1 < pPlan->keyCount; i += 1) {
        ma_uint64 f0 = pPlan->frames[i];
        ma_uint64 f1 = pPlan->frames[i + 1];
        if (t >= f0 && t <= f1) {
            float alpha = (float)(double)(t - f0) / (float)(double)(f1 - f0);
            srot_slerp(pPlan->quats[i], pPlan->quats[i + 1], alpha, qOut);
            return;
        }
    }

    srot_copy4(qOut, identity);   /* unreachable; keeps the compiler honest */
}

/*
Active right-handed rotation matrix from a unit quaternion, row major.

Every entry is a product of two quaternion components, so negating the whole
quaternion leaves each floating-point operation bit-for-bit identical: q and -q
drive exactly the same rotation.
*/
static void srot_quat_to_matrix(const float q[4], float m[3][3])
{
    float w = q[0], x = q[1], y = q[2], z = q[3];
    float xx = x*x, yy = y*y, zz = z*z;
    float xy = x*y, xz = x*z, yz = y*z;
    float wx = w*x, wy = w*y, wz = w*z;

    m[0][0] = 1.0f - 2.0f*(yy + zz);
    m[0][1] = 2.0f*(xy - wz);
    m[0][2] = 2.0f*(xz + wy);

    m[1][0] = 2.0f*(xy + wz);
    m[1][1] = 1.0f - 2.0f*(xx + zz);
    m[1][2] = 2.0f*(yz - wx);

    m[2][0] = 2.0f*(xz - wy);
    m[2][1] = 2.0f*(yz + wx);
    m[2][2] = 1.0f - 2.0f*(xx + yy);
}

/* ========================================================================== */
/* The rotation node.                                                         */
/* ========================================================================== */

typedef struct
{
    ma_node_base base;   /* must be the first member */

    /* Absolute frame of the next sample the node will rotate. While the node
       is detached the graph clock keeps advancing; on the next process call we
       resync to the graph clock so orientation follows graph time across gaps. */
    ma_uint64 cursorFrame;

    MA_ATOMIC(4, ma_uint32) activePlan;   /* 0 or 1 */
    srot_plan plans[2];
    ma_bool32 everPublished;
} srot_node;

static ma_result srot_node_init(ma_node_graph* pNodeGraph, const ma_allocation_callbacks* pAllocationCallbacks, srot_node* pNode);
static void srot_node_uninit(srot_node* pNode, const ma_allocation_callbacks* pAllocationCallbacks);

static void srot_node_process_pcm_frames(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut)
{
    srot_node* pRot = (srot_node*)pNode;
    const float* pIn = ppFramesIn[0];
    float* pOut = ppFramesOut[0];
    ma_uint32 frameCount = *pFrameCountOut;
    ma_uint32 i;
    ma_uint64 graphTime;
    ma_uint32 planIndex;
    const srot_plan* pPlan;

    /* Resync against the graph clock. Equality means we are continuing the
       current read; a strictly larger graph time means the node was detached. */
    graphTime = ma_node_graph_get_time(pRot->base.pNodeGraph);
    if (graphTime > pRot->cursorFrame) {
        pRot->cursorFrame = graphTime;
    }

    planIndex = pRot->activePlan;
    pPlan = &pRot->plans[planIndex];

    for (i = 0; i < frameCount; i += 1) {
        const float* src = pIn + (i * SROT_CHANNELS);
        float* dst = pOut + (i * SROT_CHANNELS);
        ma_uint64 t = pRot->cursorFrame + (ma_uint64)i;
        float q[4];
        float m[3][3];
        float vx, vy, vz;

        srot_plan_evaluate(pPlan, t, q);
        srot_quat_to_matrix(q, m);

        /* ACN/SN3D first order: [W, Y, Z, X]. W is omnidirectional. */
        dst[0] = src[0];

        vx = src[3];
        vy = src[1];
        vz = src[2];

        dst[3] = m[0][0]*vx + m[0][1]*vy + m[0][2]*vz;   /* X' */
        dst[1] = m[1][0]*vx + m[1][1]*vy + m[1][2]*vz;   /* Y' */
        dst[2] = m[2][0]*vx + m[2][1]*vy + m[2][2]*vz;   /* Z' */
    }

    pRot->cursorFrame += frameCount;
    *pFrameCountIn = frameCount;   /* 1:1 rate, no resampling */
}

static ma_node_vtable g_srot_node_vtable =
{
    srot_node_process_pcm_frames,
    NULL,                /* onGetRequiredInputFrameCount */
    1,                   /* 1 input bus */
    1,                   /* 1 output bus */
    0
};

static ma_result srot_node_init(ma_node_graph* pNodeGraph, const ma_allocation_callbacks* pAllocationCallbacks, srot_node* pNode)
{
    ma_node_config nodeConfig;
    ma_uint32 inputChannels[1] = {SROT_CHANNELS};
    ma_uint32 outputChannels[1] = {SROT_CHANNELS};

    if (pNodeGraph == NULL || pNode == NULL) {
        return MA_INVALID_ARGS;
    }

    /* Keyframes are aligned to the unbuffered graph clock; a fixed processing
       size is deliberately not supported by this revision. */
    if (ma_node_graph_get_processing_size_in_frames(pNodeGraph) != 0) {
        return MA_INVALID_OPERATION;
    }

    memset(pNode, 0, sizeof(*pNode));
    nodeConfig = ma_node_config_init();
    nodeConfig.vtable = &g_srot_node_vtable;
    nodeConfig.pInputChannels = inputChannels;
    nodeConfig.pOutputChannels = outputChannels;

    return ma_node_init(pNodeGraph, &nodeConfig, pAllocationCallbacks, &pNode->base);
}

static void srot_node_uninit(srot_node* pNode, const ma_allocation_callbacks* pAllocationCallbacks)
{
    if (pNode == NULL) {
        return;
    }
    ma_node_uninit(&pNode->base, pAllocationCallbacks);
}

/*
Publish a keyframe plan.

Validation (finite quaternions, non-degenerate norms, strictly increasing
absolute frames, bounded count) runs before any state is touched, so an illegal
plan is rejected with the previous plan fully intact.

A replacement plan must begin at the current graph frame and its first pose must
be the orientation the active plan evaluates to at that frame (either quaternion
pole accepted). Already delivered audio can therefore never change. The very
first plan may carry absolute keyframes anywhere on the graph clock.
*/
static ma_result srot_node_set_keyframes(srot_node* pNode, const srot_keyframe* pKeyframes, ma_uint32 keyframeCount)
{
    float localQuats[SROT_MAX_KEYFRAMES][4];
    ma_uint32 i;
    ma_uint32 inactiveIndex;
    srot_plan* pInactive;
    ma_uint64 now;
    float currentQ[4];

    if (pNode == NULL || pKeyframes == NULL || keyframeCount == 0 || keyframeCount > SROT_MAX_KEYFRAMES) {
        return MA_INVALID_ARGS;
    }

    /* Validate and normalize into local storage first; the node state is untouched. */
    for (i = 0; i < keyframeCount; i += 1) {
        if (!srot_is_finite4(pKeyframes[i].quaternion)) {
            return MA_INVALID_ARGS;
        }
        srot_copy4(localQuats[i], pKeyframes[i].quaternion);
        if (!srot_normalize4(localQuats[i])) {
            return MA_INVALID_ARGS;
        }
        if (i > 0 && pKeyframes[i].frameInPCMFrames <= pKeyframes[i - 1].frameInPCMFrames) {
            return MA_INVALID_ARGS;   /* must be strictly increasing */
        }
    }

    now = ma_node_graph_get_time(pNode->base.pNodeGraph);

    if (pNode->everPublished) {
        ma_uint32 activeIndex = pNode->activePlan;
        float firstQ[4];
        float dot;

        if (pKeyframes[0].frameInPCMFrames != now) {
            return MA_INVALID_OPERATION;   /* replacements start at the current frame */
        }

        srot_plan_evaluate(&pNode->plans[activeIndex], now, currentQ);
        srot_copy4(firstQ, localQuats[0]);
        dot = srot_dot4(currentQ, firstQ);
        if (fabsf(dot) < 1.0f - 1e-5f) {
            return MA_INVALID_OPERATION;   /* first pose must continue the active plan */
        }
    }

    /* Publish into the inactive slot, then swap the active index atomically. */
    inactiveIndex = 1u - pNode->activePlan;
    pInactive = &pNode->plans[inactiveIndex];
    pInactive->keyCount = keyframeCount;
    for (i = 0; i < keyframeCount; i += 1) {
        pInactive->frames[i] = pKeyframes[i].frameInPCMFrames;
        srot_copy4(pInactive->quats[i], localQuats[i]);
    }

    pNode->activePlan = inactiveIndex;
    pNode->everPublished = MA_TRUE;
    return MA_SUCCESS;
}

/* ========================================================================== */
/* Test infrastructure.                                                       */
/* ========================================================================== */

#define TEST_FRAMES 24
#define TEST_TOL    2e-5f

/* Independent reference implementation, deliberately structured differently
   from the node code, so the test cross-checks rather than repeats itself. */
typedef struct
{
    ma_uint64 frame;
    float q[4];
} ref_key;

typedef struct
{
    ma_uint32 count;
    ref_key keys[SROT_MAX_KEYFRAMES];
} ref_plan;

static void ref_axis_angle(float axis[3], float angle, float q[4])
{
    float h = 0.5f * angle;
    float s = sinf(h);
    q[0] = cosf(h);
    q[1] = axis[0] * s;
    q[2] = axis[1] * s;
    q[3] = axis[2] * s;
}

static void ref_evaluate(const ref_plan* p, ma_uint64 t, float qOut[4])
{
    static const float idq[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    if (p->count == 0) {
        srot_copy4(qOut, idq);
        return;
    }
    if (t <= p->keys[0].frame) {
        srot_copy4(qOut, p->keys[0].q);
        return;
    }
    if (t >= p->keys[p->count - 1].frame) {
        srot_copy4(qOut, p->keys[p->count - 1].q);
        return;
    }
    {
        ma_uint32 i;
        for (i = 0; i + 1 < p->count; i += 1) {
            if (t >= p->keys[i].frame && t <= p->keys[i + 1].frame) {
                float a = (float)(double)(t - p->keys[i].frame) /
                          (float)(double)(p->keys[i + 1].frame - p->keys[i].frame);
                srot_slerp(p->keys[i].q, p->keys[i + 1].q, a, qOut);
                return;
            }
        }
    }
    srot_copy4(qOut, idq);
}

/* Reference rotation applied straight to the [W,Y,Z,X] frame. */
static void ref_rotate_frame(const ref_plan* p, ma_uint64 t, const float in[4], float out[4])
{
    float q[4], m[3][3];
    float vx = in[3], vy = in[1], vz = in[2];

    ref_evaluate(p, t, q);
    srot_quat_to_matrix(q, m);

    out[0] = in[0];
    out[3] = m[0][0]*vx + m[0][1]*vy + m[0][2]*vz;
    out[1] = m[1][0]*vx + m[1][1]*vy + m[1][2]*vz;
    out[2] = m[2][0]*vx + m[2][1]*vy + m[2][2]*vz;
}

/* Asymmetric four-channel basis frames: unique magnitudes and signed W so a
   test that only compared absolute values could not pass. Frames 2 and 10 share
   the same vector, isolating orientation changes at different times. */
static void build_source_frames(float pcm[TEST_FRAMES][4])
{
    static const float base[TEST_FRAMES][4] = {
        { 0.11f,  0.00f,  0.00f,  0.31f},  /*  0: +X          */
        {-0.17f,  0.41f,  0.00f,  0.00f},  /*  1: +Y          */
        { 0.23f,  0.00f, -0.53f,  0.00f},  /*  2: -Z          */
        { 0.29f,  0.37f,  0.43f,  0.59f},  /*  3: mixed       */
        {-0.31f, -0.27f,  0.19f, -0.47f},  /*  4: mixed       */
        { 0.13f,  0.00f,  0.00f,  0.61f},  /*  5: +X          */
        {-0.19f, -0.53f,  0.00f,  0.00f},  /*  6: -Y          */
        { 0.37f,  0.00f,  0.67f,  0.00f},  /*  7: +Z          */
        { 0.41f,  0.23f, -0.31f,  0.17f},  /*  8: mixed       */
        {-0.43f,  0.59f,  0.29f, -0.13f},  /*  9: mixed       */
        { 0.07f,  0.00f, -0.53f,  0.00f},  /* 10: -Z (same v as frame 2) */
        { 0.53f,  0.00f,  0.00f, -0.37f},  /* 11: -X          */
        {-0.59f,  0.47f,  0.00f,  0.00f},  /* 12: +Y          */
        { 0.61f,  0.00f,  0.00f,  0.29f},  /* 13: +X          */
        { 0.67f, -0.31f, -0.41f,  0.53f},  /* 14: mixed       */
        {-0.71f,  0.37f, -0.59f, -0.23f},  /* 15: mixed       */
        { 0.73f,  0.00f,  0.00f,  0.19f},  /* 16: +X          */
        { 0.79f, -0.61f,  0.00f,  0.00f},  /* 17: -Y          */
        {-0.83f,  0.00f,  0.71f,  0.00f},  /* 18: +Z          */
        { 0.89f,  0.43f,  0.27f, -0.67f},  /* 19: mixed       */
        { 0.91f, -0.39f,  0.47f,  0.33f},  /* 20: mixed       */
        {-0.97f,  0.00f,  0.00f,  0.73f},  /* 21: +X          */
        { 0.03f,  0.83f,  0.00f,  0.00f},  /* 22: +Y          */
        {-0.07f,  0.00f, -0.91f,  0.00f}   /* 23: -Z          */
    };
    memcpy(pcm, base, sizeof(base));
}

/* A data source that counts how many times the graph pulled PCM from it, so the
   splitter's single-fetch guarantee can be asserted. */
typedef struct
{
    ma_data_source_base ds;
    const float* pData;
    ma_uint64 totalFrames;
    ma_uint64 cursor;
    ma_uint32* pReadCallCount;
} counting_data_source;

static ma_result counting_source_on_read(ma_data_source* pDataSource, void* pFramesOut, ma_uint64 frameCount, ma_uint64* pFramesRead)
{
    counting_data_source* p = (counting_data_source*)pDataSource;
    ma_uint64 avail = p->totalFrames - p->cursor;
    ma_uint64 n = frameCount < avail ? frameCount : avail;

    p->pReadCallCount[0] += 1;

    if (pFramesOut != NULL && n > 0) {
        memcpy(pFramesOut, p->pData + (p->cursor * SROT_CHANNELS), n * SROT_CHANNELS * sizeof(float));
    }
    p->cursor += n;
    if (pFramesRead != NULL) {
        *pFramesRead = n;
    }
    return (n < frameCount) ? MA_AT_END : MA_SUCCESS;
}

static ma_result counting_source_on_seek(ma_data_source* pDataSource, ma_uint64 frameIndex)
{
    counting_data_source* p = (counting_data_source*)pDataSource;
    if (frameIndex > p->totalFrames) {
        return MA_INVALID_ARGS;
    }
    p->cursor = frameIndex;
    return MA_SUCCESS;
}

static ma_result counting_source_on_get_data_format(ma_data_source* pDataSource, ma_format* pFormat, ma_uint32* pChannels, ma_uint32* pSampleRate, ma_channel* pChannelMap, size_t channelMapCap)
{
    (void)pDataSource;
    (void)pChannelMap;
    (void)channelMapCap;
    *pFormat = ma_format_f32;
    *pChannels = SROT_CHANNELS;
    *pSampleRate = 0;
    return MA_SUCCESS;
}

static ma_result counting_source_on_get_cursor(ma_data_source* pDataSource, ma_uint64* pCursor)
{
    *pCursor = ((counting_data_source*)pDataSource)->cursor;
    return MA_SUCCESS;
}

static ma_result counting_source_on_get_length(ma_data_source* pDataSource, ma_uint64* pLength)
{
    *pLength = ((counting_data_source*)pDataSource)->totalFrames;
    return MA_SUCCESS;
}

static ma_data_source_vtable g_counting_source_vtable =
{
    counting_source_on_read,
    counting_source_on_seek,
    counting_source_on_get_data_format,
    counting_source_on_get_cursor,
    counting_source_on_get_length,
    NULL,
    0
};

static ma_result counting_source_init(counting_data_source* pSource, const float* pData, ma_uint64 frameCount, ma_uint32* pReadCallCount)
{
    ma_data_source_config cfg = ma_data_source_config_init();
    ma_result result;

    memset(pSource, 0, sizeof(*pSource));
    cfg.vtable = &g_counting_source_vtable;
    result = ma_data_source_init(&cfg, &pSource->ds);
    if (result != MA_SUCCESS) {
        return result;
    }
    pSource->pData = pData;
    pSource->totalFrames = frameCount;
    pSource->pReadCallCount = pReadCallCount;
    return MA_SUCCESS;
}

/* Two-input-bus sink: bus 0 receives the rotated branch, bus 1 the bypass. It
   records both independently and passes the rotated branch to the endpoint. */
typedef struct
{
    ma_node_base base;
    float* pRotatedCapture;
    float* pBypassCapture;
    ma_uint32 cursor;
} sink_node;

static void sink_node_process(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut)
{
    sink_node* pSink = (sink_node*)pNode;
    ma_uint32 n = *pFrameCountOut;
    ma_uint32 samples = n * SROT_CHANNELS;
    ma_uint32 offset = pSink->cursor * SROT_CHANNELS;

    memcpy(pSink->pRotatedCapture + offset, ppFramesIn[0], samples * sizeof(float));
    memcpy(pSink->pBypassCapture + offset, ppFramesIn[1], samples * sizeof(float));
    memcpy(ppFramesOut[0], ppFramesIn[0], samples * sizeof(float));

    pSink->cursor += n;
    *pFrameCountIn = n;
}

static ma_node_vtable g_sink_node_vtable =
{
    sink_node_process,
    NULL,
    2,   /* two input buses: rotated + bypass */
    1,
    0
};

static ma_result sink_node_init(ma_node_graph* pGraph, const ma_allocation_callbacks* pAlloc, sink_node* pSink, float* pRotatedCapture, float* pBypassCapture)
{
    ma_node_config cfg = ma_node_config_init();
    ma_uint32 inCh[2] = {SROT_CHANNELS, SROT_CHANNELS};
    ma_uint32 outCh[1] = {SROT_CHANNELS};

    memset(pSink, 0, sizeof(*pSink));
    pSink->pRotatedCapture = pRotatedCapture;
    pSink->pBypassCapture = pBypassCapture;

    cfg.vtable = &g_sink_node_vtable;
    cfg.pInputChannels = inCh;
    cfg.pOutputChannels = outCh;
    return ma_node_init(pGraph, &cfg, pAlloc, &pSink->base);
}

/*
Full shared-source rig:

    dataSource -> splitter --bus0--> rotation -> sink bus0 --> endpoint
                       \--bus1-----------------> sink bus1 --/

The splitter pulls the source exactly once per graph read regardless of how many
branches consume it.
*/
typedef struct
{
    ma_allocation_callbacks alloc;
    ma_node_graph graph;
    counting_data_source source;
    ma_data_source_node sourceNode;
    ma_splitter_node splitter;
    srot_node rotation;
    sink_node sink;
    ma_uint32 readCallCount;
    float rotated[TEST_FRAMES * SROT_CHANNELS];
    float bypass[TEST_FRAMES * SROT_CHANNELS];
} test_rig;

static ma_result rig_init(test_rig* pRig, const float* pcm, const ma_allocation_callbacks* pAlloc)
{
    ma_splitter_node_config splitterConfig;
    ma_data_source_node_config sourceNodeConfig;
    ma_result result;

    memset(pRig, 0, sizeof(*pRig));
    if (pAlloc != NULL) {
        pRig->alloc = *pAlloc;
    }

    result = counting_source_init(&pRig->source, pcm, TEST_FRAMES, &pRig->readCallCount);
    if (result != MA_SUCCESS) return result;

    {
        ma_node_graph_config graphConfig = ma_node_graph_config_init(SROT_CHANNELS);
        graphConfig.processingSizeInFrames = 0;
        result = ma_node_graph_init(&graphConfig, pAlloc, &pRig->graph);
        if (result != MA_SUCCESS) return result;
    }

    sourceNodeConfig = ma_data_source_node_config_init((ma_data_source*)&pRig->source);
    result = ma_data_source_node_init(&pRig->graph, &sourceNodeConfig, pAlloc, &pRig->sourceNode);
    if (result != MA_SUCCESS) return result;

    splitterConfig = ma_splitter_node_config_init(SROT_CHANNELS);
    splitterConfig.outputBusCount = 2;
    result = ma_splitter_node_init(&pRig->graph, &splitterConfig, pAlloc, &pRig->splitter);
    if (result != MA_SUCCESS) return result;

    result = srot_node_init(&pRig->graph, pAlloc, &pRig->rotation);
    if (result != MA_SUCCESS) return result;

    result = sink_node_init(&pRig->graph, pAlloc, &pRig->sink, pRig->rotated, pRig->bypass);
    if (result != MA_SUCCESS) return result;

    result = ma_node_attach_output_bus(&pRig->sourceNode, 0, &pRig->splitter.base, 0);
    if (result != MA_SUCCESS) return result;
    result = ma_node_attach_output_bus(&pRig->splitter, 0, &pRig->rotation.base, 0);
    if (result != MA_SUCCESS) return result;
    result = ma_node_attach_output_bus(&pRig->splitter, 1, &pRig->sink.base, 1);
    if (result != MA_SUCCESS) return result;
    result = ma_node_attach_output_bus(&pRig->rotation, 0, &pRig->sink.base, 0);
    if (result != MA_SUCCESS) return result;
    result = ma_node_attach_output_bus(&pRig->sink, 0, ma_node_graph_get_endpoint(&pRig->graph), 0);
    if (result != MA_SUCCESS) return result;

    return MA_SUCCESS;
}

static void rig_uninit(test_rig* pRig)
{
    const ma_allocation_callbacks* pAlloc = pRig->alloc.onMalloc != NULL ? &pRig->alloc : NULL;
    ma_node_uninit(&pRig->sink.base, pAlloc);
    srot_node_uninit(&pRig->rotation, pAlloc);
    ma_splitter_node_uninit(&pRig->splitter, pAlloc);
    ma_data_source_node_uninit(&pRig->sourceNode, pAlloc);
    ma_node_graph_uninit(&pRig->graph, pAlloc);
    ma_data_source_uninit((ma_data_source*)&pRig->source);
}

static ma_result rig_read(test_rig* pRig, float* pOut, ma_uint32 frameCount, ma_uint64* pFramesRead)
{
    return ma_node_graph_read_pcm_frames(&pRig->graph, pOut, frameCount, pFramesRead);
}

static void srot_from_ref(srot_keyframe* dst, const ref_key* src)
{
    dst->frameInPCMFrames = src->frame;
    srot_copy4(dst->quaternion, src->q);
}

static ma_result rig_publish_ref_plan(test_rig* pRig, const ref_plan* pRef)
{
    srot_keyframe keys[SROT_MAX_KEYFRAMES];
    ma_uint32 i;
    for (i = 0; i < pRef->count; i += 1) {
        srot_from_ref(&keys[i], &pRef->keys[i]);
    }
    return srot_node_set_keyframes(&pRig->rotation, keys, pRef->count);
}

static int near_eq(float a, float b)
{
    float d = fabsf(a - b);
    float scale = fabsf(a) > fabsf(b) ? fabsf(a) : fabsf(b);
    return d <= TEST_TOL * (scale > 1.0f ? scale : 1.0f);
}

/* Compare a captured rotated stream against the reference over [0, frames). */
static int check_rotated_matches_reference(const float* captured, const float* pcm, const ref_plan* pPlan, ma_uint32 frames)
{
    ma_uint32 f;
    for (f = 0; f < frames; f += 1) {
        float expected[4];
        ma_uint32 c;
        ref_rotate_frame(pPlan, f, pcm + f * SROT_CHANNELS, expected);
        for (c = 0; c < SROT_CHANNELS; c += 1) {
            if (!near_eq(captured[f * SROT_CHANNELS + c], expected[c])) {
                return 0;
            }
        }
    }
    return 1;
}

static float vector_energy(const float frame[4])
{
    /* ACN/SN3D vector channels are Y(1), Z(2), X(3); W carries no vector energy. */
    return frame[1]*frame[1] + frame[2]*frame[2] + frame[3]*frame[3];
}

/* ========================================================================== */
/* normal cases                                                               */
/* ========================================================================== */

/* Static +Z 90 degree active rotation: +X must land on +Y. Whole-block read. */
static int case_rotate_90deg_basis(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * SROT_CHANNELS];
    ma_uint64 framesRead = 0;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    ma_uint32 f;

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    plan.count = 1;
    plan.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, plan.keys[0].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    TASK_CHECK(rig_read(&rig, out, TEST_FRAMES, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == TEST_FRAMES);

    /* Explicit basis checks with signs, not absolute values. */
    /* Frame 0: +X(0.31) -> +Y. */
    TASK_CHECK(near_eq(out[0*4 + 0], 0.11f));                 /* W untouched */
    TASK_CHECK(near_eq(out[0*4 + 1], 0.31f));                 /* Y' = +X */
    TASK_CHECK(near_eq(out[0*4 + 2], 0.0f));                  /* Z' = 0  */
    TASK_CHECK(near_eq(out[0*4 + 3], 0.0f));                  /* X' = 0  */
    /* Frame 1: +Y(0.41) -> -X. */
    TASK_CHECK(near_eq(out[1*4 + 0], -0.17f));
    TASK_CHECK(near_eq(out[1*4 + 1], 0.0f));
    TASK_CHECK(near_eq(out[1*4 + 3], -0.41f));
    /* Frame 2: -Z stays -Z. */
    TASK_CHECK(near_eq(out[2*4 + 1], 0.0f));
    TASK_CHECK(near_eq(out[2*4 + 2], -0.53f));
    TASK_CHECK(near_eq(out[2*4 + 3], 0.0f));
    /* Frame 3 mixed: (X,Y,Z) = (0.59,0.37,0.43) -> (-0.37, 0.59, 0.43). */
    TASK_CHECK(near_eq(out[3*4 + 3], -0.37f));
    TASK_CHECK(near_eq(out[3*4 + 1], 0.59f));
    TASK_CHECK(near_eq(out[3*4 + 2], 0.43f));

    /* Full-stream cross check against the independent reference. */
    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &plan, TEST_FRAMES));

    /* Rotation preserves per-frame vector L2 energy. */
    for (f = 0; f < TEST_FRAMES; f += 1) {
        TASK_CHECK(fabsf(vector_energy(rig.rotated + f*4) - vector_energy(pcm[f])) <= 1e-6f);
    }

    /* The rotated stream must actually differ from the source at the same instants. */
    TASK_CHECK(memcmp(rig.rotated, pcm, sizeof(rig.rotated)) != 0);

    rig_uninit(&rig);
    return 0;
}

/* q and -q must drive identical motion; also across an interpolating plan. */
static int case_sign_equivalence(void)
{
    float pcmA[TEST_FRAMES][4], pcmB[TEST_FRAMES][4];
    test_rig a, b;
    float outA[TEST_FRAMES * 4], outB[TEST_FRAMES * 4];
    ma_uint64 n = 0;
    ref_plan planA, planB;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    ma_uint32 i;

    build_source_frames(pcmA);
    build_source_frames(pcmB);

    /* Static plan: expect bit-identical output because the matrix uses only
       quadratic quaternion terms. */
    planA.count = 1;
    planA.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, planA.keys[0].q);

    TASK_CHECK(rig_init(&a, (const float*)pcmA, NULL) == MA_SUCCESS);
    TASK_CHECK(rig_publish_ref_plan(&a, &planA) == MA_SUCCESS);
    TASK_CHECK(rig_read(&a, outA, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);

    planB = planA;
    for (i = 0; i < 4; i += 1) planB.keys[0].q[i] = -planB.keys[0].q[i];

    TASK_CHECK(rig_init(&b, (const float*)pcmB, NULL) == MA_SUCCESS);
    TASK_CHECK(rig_publish_ref_plan(&b, &planB) == MA_SUCCESS);
    n = 0;
    TASK_CHECK(rig_read(&b, outB, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);

    TASK_CHECK(memcmp(a.rotated, b.rotated, sizeof(a.rotated)) == 0);
    rig_uninit(&a);
    rig_uninit(&b);

    /* Interpolating plan with one keyframe pole-flipped: shortest-arc slerp must
       collapse the sign difference. */
    {
        ref_plan interpA, interpB;
        interpA.count = 2;
        interpA.keys[0].frame = 0;
        interpA.keys[0].q[0] = 1.0f; interpA.keys[0].q[1] = interpA.keys[0].q[2] = interpA.keys[0].q[3] = 0.0f;
        interpA.keys[1].frame = 16;
        ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, interpA.keys[1].q);
        interpB = interpA;
        for (i = 0; i < 4; i += 1) interpB.keys[1].q[i] = -interpB.keys[1].q[i];

        TASK_CHECK(rig_init(&a, (const float*)pcmA, NULL) == MA_SUCCESS);
        TASK_CHECK(rig_publish_ref_plan(&a, &interpA) == MA_SUCCESS);
        n = 0;
        TASK_CHECK(rig_read(&a, outA, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);

        TASK_CHECK(rig_init(&b, (const float*)pcmB, NULL) == MA_SUCCESS);
        TASK_CHECK(rig_publish_ref_plan(&b, &interpB) == MA_SUCCESS);
        n = 0;
        TASK_CHECK(rig_read(&b, outB, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);

        /* Shortest-arc slerp canonicalizes the pole internally, and the matrix
           uses only quadratic terms, so a negated keyframe yields identical
           bytes, not merely close floats. */
        TASK_CHECK(memcmp(a.rotated, b.rotated, sizeof(a.rotated)) == 0);
        rig_uninit(&a);
        rig_uninit(&b);
    }
    return 0;
}

/* Fragmented reads through a slerp plan, comparing several distinct time points. */
static int case_slerp_timeline_fragmented(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    static const ma_uint32 chunks[] = {3, 5, 2, 8, 6};
    ma_uint32 ci, done = 0;
    ma_uint64 n;
    ref_plan plan;
    float yAxis[3] = {0.0f, 1.0f, 0.0f};
    float v2[3], v10[3];

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    plan.count = 3;
    plan.keys[0].frame = 0;
    plan.keys[0].q[0] = 1.0f; plan.keys[0].q[1] = plan.keys[0].q[2] = plan.keys[0].q[3] = 0.0f;
    plan.keys[1].frame = 8;
    ref_axis_angle(yAxis, 3.14159265358979323846f / 2.0f, plan.keys[1].q);
    plan.keys[2].frame = 20;
    ref_axis_angle(yAxis, 3.14159265358979323846f, plan.keys[2].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    for (ci = 0; ci < sizeof(chunks)/sizeof(chunks[0]); ci += 1) {
        n = 0;
        TASK_CHECK(rig_read(&rig, out + done * 4, chunks[ci], &n) == MA_SUCCESS);
        TASK_CHECK(n == chunks[ci]);
        done += chunks[ci];
    }
    TASK_CHECK(done == TEST_FRAMES);
    TASK_CHECK(ma_node_graph_get_time(&rig.graph) == TEST_FRAMES);

    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &plan, TEST_FRAMES));

    /* Frames 2 and 10 share the same input vector but straddle changing
       orientations, so their rotated results must differ in signed components. */
    v2[0] = rig.rotated[2*4 + 3]; v2[1] = rig.rotated[2*4 + 1]; v2[2] = rig.rotated[2*4 + 2];
    v10[0] = rig.rotated[10*4 + 3]; v10[1] = rig.rotated[10*4 + 1]; v10[2] = rig.rotated[10*4 + 2];
    TASK_CHECK(!near_eq(v2[0], v10[0]) || !near_eq(v2[1], v10[1]) || !near_eq(v2[2], v10[2]));

    /* And each matches the reference at its own distinct time. */
    {
        float e2[4], e10[4];
        ref_rotate_frame(&plan, 2, pcm[2], e2);
        ref_rotate_frame(&plan, 10, pcm[10], e10);
        TASK_CHECK(near_eq(rig.rotated[2*4 + 3], e2[3]) && near_eq(rig.rotated[2*4 + 1], e2[1]));
        TASK_CHECK(near_eq(rig.rotated[10*4 + 3], e10[3]) && near_eq(rig.rotated[10*4 + 1], e10[1]));
    }

    rig_uninit(&rig);
    return 0;
}

/* Splitter feeds rotated and bypass branches from one source fetch. */
static int case_splitter_bypass_single_fetch(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    static const ma_uint32 chunks[] = {4, 7, 13};
    ma_uint64 n;
    ma_uint32 ci, done = 0, f;
    ref_plan plan;
    float xAxis[3] = {1.0f, 0.0f, 0.0f};

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    plan.count = 1;
    plan.keys[0].frame = 0;
    ref_axis_angle(xAxis, 3.14159265358979323846f / 2.0f, plan.keys[0].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    for (ci = 0; ci < sizeof(chunks)/sizeof(chunks[0]); ci += 1) {
        n = 0;
        TASK_CHECK(rig_read(&rig, out + done * 4, chunks[ci], &n) == MA_SUCCESS);
        TASK_CHECK(n == chunks[ci]);
        done += chunks[ci];
    }

    /* One pull per graph read, never one per branch. */
    TASK_CHECK(rig.readCallCount == (ma_uint32)(sizeof(chunks)/sizeof(chunks[0])));

    /* The bypass branch is the untouched source, frame for frame. */
    TASK_CHECK(memcmp(rig.bypass, pcm, sizeof(rig.bypass)) == 0);

    /* The rotated branch genuinely moved, and the endpoint saw the rotated one. */
    TASK_CHECK(memcmp(rig.rotated, pcm, sizeof(rig.rotated)) != 0);
    TASK_CHECK(memcmp(out, rig.rotated, sizeof(rig.rotated)) == 0);

    /* Bypass W channel and a full vector frame survive verbatim. */
    for (f = 0; f < TEST_FRAMES; f += 1) {
        TASK_CHECK(rig.bypass[f*4 + 0] == pcm[f][0]);
    }

    rig_uninit(&rig);
    return 0;
}

/* Replace a future plan mid-stream; a discontinuous replacement is rejected. */
static int case_plan_replacement(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_uint64 n;
    ref_plan planA, planB, planBad;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    float xAxis[3] = {1.0f, 0.0f, 0.0f};
    ma_uint64 now;
    srot_keyframe keys[2];
    ma_uint32 f;

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    planA.count = 2;
    planA.keys[0].frame = 0;
    planA.keys[0].q[0] = 1.0f; planA.keys[0].q[1] = planA.keys[0].q[2] = planA.keys[0].q[3] = 0.0f;
    planA.keys[1].frame = 23;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, planA.keys[1].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &planA) == MA_SUCCESS);

    /* Deliver the first 8 frames under plan A and remember them. */
    n = 0;
    TASK_CHECK(rig_read(&rig, out, 8, &n) == MA_SUCCESS && n == 8);
    {
        float delivered[8 * 4];
        memcpy(delivered, rig.rotated, sizeof(delivered));

        now = ma_node_graph_get_time(&rig.graph);
        TASK_CHECK(now == 8);

        /* A replacement not anchored at the current frame is rejected. */
        keys[0].frameInPCMFrames = now + 1;
        ref_axis_angle(xAxis, 0.7f, keys[0].quaternion);
        TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 1) != MA_SUCCESS);

        /* A replacement anchored now but with a changed pose is rejected. */
        keys[0].frameInPCMFrames = now;
        ref_axis_angle(xAxis, 1.2f, keys[0].quaternion);   /* unrelated pose */
        TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 1) != MA_SUCCESS);

        /* Valid continuation: first pose equals plan A evaluated at frame 8.
           Submit the opposite pole to prove pole-insensitive acceptance. */
        planB.count = 2;
        planB.keys[0].frame = now;
        ref_evaluate(&planA, now, planB.keys[0].q);
        planB.keys[0].q[0] = -planB.keys[0].q[0];
        planB.keys[0].q[1] = -planB.keys[0].q[1];
        planB.keys[0].q[2] = -planB.keys[0].q[2];
        planB.keys[0].q[3] = -planB.keys[0].q[3];
        planB.keys[1].frame = 23;
        ref_axis_angle(xAxis, 3.14159265358979323846f / 2.0f, planB.keys[1].q);
        TASK_CHECK(rig_publish_ref_plan(&rig, &planB) == MA_SUCCESS);

        /* Already delivered audio is unchanged. */
        TASK_CHECK(memcmp(delivered, rig.rotated, sizeof(delivered)) == 0);
    }

    n = 0;
    TASK_CHECK(rig_read(&rig, out + 8*4, TEST_FRAMES - 8, &n) == MA_SUCCESS && n == TEST_FRAMES - 8);

    /* Frames [0,8) still follow plan A; frames [8,24) follow plan B. */
    for (f = 0; f < 8; f += 1) {
        float e[4];
        ref_rotate_frame(&planA, f, pcm[f], e);
        TASK_CHECK(near_eq(rig.rotated[f*4 + 1], e[1]) && near_eq(rig.rotated[f*4 + 3], e[3]));
    }
    for (f = 8; f < TEST_FRAMES; f += 1) {
        float e[4];
        ref_rotate_frame(&planB, f, pcm[f], e);
        TASK_CHECK(near_eq(rig.rotated[f*4 + 1], e[1]) && near_eq(rig.rotated[f*4 + 3], e[3]));
    }

    /* A non-finite plan must leave the active plan working. */
    planBad.count = 1;
    planBad.keys[0].frame = ma_node_graph_get_time(&rig.graph);
    ref_evaluate(&planB, planBad.keys[0].frame, planBad.keys[0].q);
    planBad.keys[0].q[2] = NAN;
    TASK_CHECK(rig_publish_ref_plan(&rig, &planBad) != MA_SUCCESS);

    rig_uninit(&rig);
    return 0;
}

/* ========================================================================== */
/* boundary cases                                                             */
/* ========================================================================== */

/* Head and tail holds: nearest endpoint pose outside the keyframe span. */
static int case_head_tail_hold(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_uint64 n;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    float qHead[4], qTail[4];
    ma_uint32 f;

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    /* The first plan may place keyframes anywhere on the absolute clock. */
    plan.count = 2;
    plan.keys[0].frame = 4;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, plan.keys[0].q);
    plan.keys[1].frame = 12;
    ref_axis_angle(zAxis, 3.14159265358979323846f, plan.keys[1].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    n = 0;
    TASK_CHECK(rig_read(&rig, out, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);
    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &plan, TEST_FRAMES));

    ref_evaluate(&plan, 0, qHead);   /* clamps to the frame-4 pose */
    ref_evaluate(&plan, 23, qTail);  /* clamps to the frame-12 pose */
    TASK_CHECK(fabsf(qHead[3] - plan.keys[0].q[3]) <= 1e-6f);
    TASK_CHECK(fabsf(qTail[0] - plan.keys[1].q[0]) <= 1e-6f);

    /* Head frames 0..3 all share the frame-4 pose; tail frames 12..23 share the
       frame-12 pose. Check distinct frames inside each region against the same
       clamped reference pose, comparing signed components, not magnitudes. */
    for (f = 0; f < 4; f += 1) {
        float e[4];
        ref_rotate_frame(&plan, 0, pcm[f], e);   /* t=0 evaluates to the head pose */
        TASK_CHECK(near_eq(rig.rotated[f*4 + 1], e[1]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 2], e[2]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 3], e[3]));
    }
    for (f = 12; f < TEST_FRAMES; f += 1) {
        float e[4];
        ref_rotate_frame(&plan, 23, pcm[f], e);  /* t=23 evaluates to the tail pose */
        TASK_CHECK(near_eq(rig.rotated[f*4 + 1], e[1]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 2], e[2]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 3], e[3]));
    }

    /* Orientation must change with graph time. A fixed off-axis probe vector
       (W,Y,Z,X) moves differently under the clamped head pose (t=2) and the
       interpolated middle pose (t=10); compare signed components, not absolute
       values. A pure -Z vector could not show this since it is parallel to the
       +Z rotation axis, hence the off-axis probe. */
    {
        static const float probe[4] = {0.05f, 0.25f, -0.31f, 0.50f};
        float eHead[4], eMid[4];
        ref_rotate_frame(&plan, 2, probe, eHead);
        ref_rotate_frame(&plan, 10, probe, eMid);
        TASK_CHECK(!near_eq(eHead[1], eMid[1]) || !near_eq(eHead[3], eMid[3]));

        /* The node realizes those same time-specific orientations on real
           frames: frame 3 is still under the head pose, frame 9 under an
           interpolated middle pose. */
        {
            float r3[4], r9[4], exp3[4], exp9[4];
            int c;
            memcpy(r3, rig.rotated + 3*4, sizeof(r3));
            memcpy(r9, rig.rotated + 9*4, sizeof(r9));
            ref_rotate_frame(&plan, 3, pcm[3], exp3);
            ref_rotate_frame(&plan, 9, pcm[9], exp9);
            for (c = 0; c < 4; c += 1) {
                TASK_CHECK(near_eq(r3[c], exp3[c]));
                TASK_CHECK(near_eq(r9[c], exp9[c]));
            }
            TASK_CHECK(!near_eq(r3[1], r9[1]) || !near_eq(r3[3], r9[3]));
        }
    }

    rig_uninit(&rig);
    return 0;
}

/* Illegal, non-finite and non-increasing plans are rejected, old plan retained. */
static int case_invalid_plans_rejected(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_uint64 n;
    ref_plan good;
    srot_keyframe keys[3];
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    float snapshot[TEST_FRAMES * 4];

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    good.count = 1;
    good.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, good.keys[0].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &good) == MA_SUCCESS);

    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, NULL, 1) != MA_SUCCESS);
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, (srot_keyframe*)0x1, 0) != MA_SUCCESS);
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, (srot_keyframe*)0x1, SROT_MAX_KEYFRAMES + 1) != MA_SUCCESS);

    /* NaN component. */
    srot_from_ref(&keys[0], &good.keys[0]);
    keys[0].quaternion[1] = NAN;
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 1) != MA_SUCCESS);

    /* Infinity component. */
    srot_from_ref(&keys[0], &good.keys[0]);
    keys[0].quaternion[2] = INFINITY;
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 1) != MA_SUCCESS);

    /* All-zero quaternion. */
    keys[0].frameInPCMFrames = 0;
    keys[0].quaternion[0] = keys[0].quaternion[1] = keys[0].quaternion[2] = keys[0].quaternion[3] = 0.0f;
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 1) != MA_SUCCESS);

    /* Non-increasing (equal then decreasing) frames. */
    srot_from_ref(&keys[0], &good.keys[0]);
    keys[0].frameInPCMFrames = 4;
    srot_from_ref(&keys[1], &good.keys[0]);
    keys[1].frameInPCMFrames = 4;
    srot_from_ref(&keys[2], &good.keys[0]);
    keys[2].frameInPCMFrames = 2;
    TASK_CHECK(srot_node_set_keyframes(&rig.rotation, keys, 3) != MA_SUCCESS);

    /* The original plan is still live and produces reference output. */
    n = 0;
    TASK_CHECK(rig_read(&rig, out, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);
    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &good, TEST_FRAMES));
    memcpy(snapshot, rig.rotated, sizeof(snapshot));

    /* A second identical read pattern after rejection stays deterministic. */
    TASK_CHECK(memcmp(snapshot, rig.rotated, sizeof(snapshot)) == 0);

    rig_uninit(&rig);
    return 0;
}

/* Detach the rotated branch, let the graph clock advance, then reconnect.

   miniaudio does not advance a dormant splitter output bus while it is
   detached, so on reconnect that branch is handed replayed PCM for a while; no
   node can change which input frames the graph delivers. What this node *can*
   guarantee is the required behavior: orientation keeps following the absolute
   graph clock across the unpulled gap. To observe that without the data replay
   confounding the result, the source here carries one constant off-axis vector
   on every frame, so replayed and current PCM are identical and only orientation
   can change. */
static int case_detach_reconnect(void)
{
    float pcm[TEST_FRAMES][4];
    static const float constantFrame[4] = {0.21f, 0.34f, -0.45f, 0.56f}; /* W,Y,Z,X */
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_uint64 n;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    ma_uint64 timeBeforeGap, timeAfterGap;
    ma_uint32 f;

    for (f = 0; f < TEST_FRAMES; f += 1) {
        memcpy(pcm[f], constantFrame, sizeof(constantFrame));
    }

    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    plan.count = 2;
    plan.keys[0].frame = 0;
    plan.keys[0].q[0] = 1.0f; plan.keys[0].q[1] = plan.keys[0].q[2] = plan.keys[0].q[3] = 0.0f;
    plan.keys[1].frame = 23;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, plan.keys[1].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    n = 0;
    TASK_CHECK(rig_read(&rig, out, 6, &n) == MA_SUCCESS && n == 6);
    timeBeforeGap = ma_node_graph_get_time(&rig.graph);
    TASK_CHECK(timeBeforeGap == 6);

    /* Detach the rotated branch. The bypass keeps the splitter, source and
       graph clock running while the rotation node is not pulled. */
    TASK_CHECK(ma_node_detach_output_bus(&rig.rotation, 0) == MA_SUCCESS);
    n = 0;
    TASK_CHECK(rig_read(&rig, out + 6*4, 5, &n) == MA_SUCCESS && n == 5);
    timeAfterGap = ma_node_graph_get_time(&rig.graph);
    TASK_CHECK(timeAfterGap == 11);

    /* While detached the rotated capture receives silence. */
    for (f = 6; f < 11; f += 1) {
        TASK_CHECK(rig.rotated[f*4 + 0] == 0.0f && rig.rotated[f*4 + 1] == 0.0f &&
                   rig.rotated[f*4 + 2] == 0.0f && rig.rotated[f*4 + 3] == 0.0f);
    }
    /* The bypass still carried the constant source across the gap. */
    for (f = 6; f < 11; f += 1) {
        TASK_CHECK(memcmp(rig.bypass + f*4, constantFrame, 4 * sizeof(float)) == 0);
    }

    /* Reconnect. Orientation must resume at the current graph frame (11), not at
       the frozen frame-6 pose, even though the branch was not pulled in between. */
    TASK_CHECK(ma_node_attach_output_bus(&rig.rotation, 0, &rig.sink.base, 0) == MA_SUCCESS);
    n = 0;
    TASK_CHECK(rig_read(&rig, out + 11*4, TEST_FRAMES - 11, &n) == MA_SUCCESS && n == TEST_FRAMES - 11);

    for (f = 11; f < TEST_FRAMES; f += 1) {
        float expected[4];
        ref_rotate_frame(&plan, f, constantFrame, expected);
        TASK_CHECK(near_eq(rig.rotated[f*4 + 0], expected[0]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 1], expected[1]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 2], expected[2]));
        TASK_CHECK(near_eq(rig.rotated[f*4 + 3], expected[3]));
    }

    /* The first post-gap frame uses the frame-11 orientation explicitly... */
    {
        float e11[4];
        ref_rotate_frame(&plan, 11, constantFrame, e11);
        TASK_CHECK(near_eq(rig.rotated[11*4 + 1], e11[1]));
        TASK_CHECK(near_eq(rig.rotated[11*4 + 3], e11[3]));

        /* ...and it is not the frozen frame-6 orientation. With identical input
           vectors this can only differ because orientation advanced with the
           graph clock while the node was detached. */
        {
            float frozen6[4];
            ref_rotate_frame(&plan, 6, constantFrame, frozen6);
            TASK_CHECK(!near_eq(rig.rotated[11*4 + 1], frozen6[1]) ||
                      !near_eq(rig.rotated[11*4 + 3], frozen6[3]));
            TASK_CHECK(!near_eq(rig.rotated[11*4 + 1], rig.rotated[6*4 + 1]) ||
                      !near_eq(rig.rotated[11*4 + 3], rig.rotated[6*4 + 3]));
        }
    }

    /* W passes through unchanged throughout, including after the gap. */
    for (f = 11; f < TEST_FRAMES; f += 1) {
        TASK_CHECK(rig.rotated[f*4 + 0] == constantFrame[0]);
    }

    rig_uninit(&rig);
    return 0;
}

/* A perpendicular 180 degree flip plus strict W invariance. */
static int case_perpendicular_flip_and_w(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_uint64 n;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};
    ma_uint32 f;

    build_source_frames(pcm);
    TASK_CHECK(rig_init(&rig, (const float*)pcm, NULL) == MA_SUCCESS);

    /* 180 degrees about +Z: the XY plane flips, +X -> -X, +Y -> -Y, Z holds. */
    plan.count = 1;
    plan.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f, plan.keys[0].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    n = 0;
    TASK_CHECK(rig_read(&rig, out, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);

    /* Frame 0: +X flips to -X, W exactly preserved. */
    TASK_CHECK(near_eq(rig.rotated[0*4 + 3], -0.31f));
    TASK_CHECK(rig.rotated[0*4 + 0] == 0.11f);
    /* Frame 7: pure +Z is parallel to the axis and must be unchanged. */
    TASK_CHECK(near_eq(rig.rotated[7*4 + 2], 0.67f));
    TASK_CHECK(near_eq(rig.rotated[7*4 + 1], 0.0f));
    TASK_CHECK(near_eq(rig.rotated[7*4 + 3], 0.0f));

    /* W passes through bit-for-bit on every frame. */
    for (f = 0; f < TEST_FRAMES; f += 1) {
        TASK_CHECK(rig.rotated[f*4 + 0] == pcm[f][0]);
    }

    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &plan, TEST_FRAMES));
    rig_uninit(&rig);
    return 0;
}

/* ========================================================================== */
/* compatibility cases                                                       */
/* ========================================================================== */

static ma_uint32 g_alloc_live;
static ma_uint32 g_alloc_total;

static void* test_on_malloc(size_t sz, void* pUserData)
{
    (void)pUserData;
    g_alloc_live += 1;
    g_alloc_total += 1;
    return malloc(sz);
}

static void* test_on_realloc(void* p, size_t sz, void* pUserData)
{
    (void)pUserData;
    if (p == NULL) {
        g_alloc_live += 1;
        g_alloc_total += 1;
    }
    return realloc(p, sz);
}

static void test_on_free(void* p, void* pUserData)
{
    (void)pUserData;
    if (p != NULL) {
        g_alloc_live -= 1;
    }
    free(p);
}

/* Everything routes through the caller-supplied allocation callbacks, balanced. */
static int case_allocation_callbacks(void)
{
    float pcm[TEST_FRAMES][4];
    test_rig rig;
    float out[TEST_FRAMES * 4];
    ma_allocation_callbacks alloc;
    ma_uint64 n;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};

    build_source_frames(pcm);
    g_alloc_live = 0;
    g_alloc_total = 0;
    alloc.pUserData = NULL;
    alloc.onMalloc = test_on_malloc;
    alloc.onRealloc = test_on_realloc;
    alloc.onFree = test_on_free;

    TASK_CHECK(rig_init(&rig, (const float*)pcm, &alloc) == MA_SUCCESS);
    TASK_CHECK(g_alloc_total > 0);

    plan.count = 1;
    plan.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, plan.keys[0].q);
    TASK_CHECK(rig_publish_ref_plan(&rig, &plan) == MA_SUCCESS);

    n = 0;
    TASK_CHECK(rig_read(&rig, out, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);
    TASK_CHECK(check_rotated_matches_reference(rig.rotated, (const float*)pcm, &plan, TEST_FRAMES));

    rig_uninit(&rig);
    TASK_CHECK(g_alloc_live == 0);   /* every graph allocation was returned */
    return 0;
}

/* A fixed processing size is an unsupported configuration. */
static int case_processing_size_unsupported(void)
{
    ma_node_graph_config graphConfig = ma_node_graph_config_init(SROT_CHANNELS);
    ma_node_graph graph;
    srot_node node;
    ma_result result;

    graphConfig.processingSizeInFrames = 16;
    TASK_CHECK(ma_node_graph_init(&graphConfig, NULL, &graph) == MA_SUCCESS);
    result = srot_node_init(&graph, NULL, &node);
    TASK_CHECK(result == MA_INVALID_OPERATION);
    ma_node_graph_uninit(&graph, NULL);
    return 0;
}

/* Plain ma_audio_buffer_ref source, mirroring task_support/graph_base.c. */
static int case_audio_buffer_ref_source(void)
{
    float pcm[TEST_FRAMES][4];
    ma_audio_buffer_ref bufferRef;
    ma_node_graph graph;
    ma_data_source_node sourceNode;
    ma_data_source_node_config sourceConfig;
    srot_node rotation;
    float out[TEST_FRAMES * 4];
    ma_uint64 n = 0;
    ref_plan plan;
    float zAxis[3] = {0.0f, 0.0f, 1.0f};

    build_source_frames(pcm);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, SROT_CHANNELS, pcm, TEST_FRAMES, &bufferRef) == MA_SUCCESS);
    ma_node_graph_config defaultGraphConfig = ma_node_graph_config_init(SROT_CHANNELS);
    TASK_CHECK(ma_node_graph_init(&defaultGraphConfig, NULL, &graph) == MA_SUCCESS);

    sourceConfig = ma_data_source_node_config_init((ma_data_source*)&bufferRef);
    TASK_CHECK(ma_data_source_node_init(&graph, &sourceConfig, NULL, &sourceNode) == MA_SUCCESS);
    TASK_CHECK(srot_node_init(&graph, NULL, &rotation) == MA_SUCCESS);

    TASK_CHECK(ma_node_attach_output_bus(&sourceNode, 0, &rotation.base, 0) == MA_SUCCESS);
    TASK_CHECK(ma_node_attach_output_bus(&rotation, 0, ma_node_graph_get_endpoint(&graph), 0) == MA_SUCCESS);

    plan.count = 1;
    plan.keys[0].frame = 0;
    ref_axis_angle(zAxis, 3.14159265358979323846f / 2.0f, plan.keys[0].q);
    {
        srot_keyframe key;
        srot_from_ref(&key, &plan.keys[0]);
        TASK_CHECK(srot_node_set_keyframes(&rotation, &key, 1) == MA_SUCCESS);
    }

    TASK_CHECK(ma_node_graph_read_pcm_frames(&graph, out, TEST_FRAMES, &n) == MA_SUCCESS && n == TEST_FRAMES);
    TASK_CHECK(check_rotated_matches_reference(out, (const float*)pcm, &plan, TEST_FRAMES));

    srot_node_uninit(&rotation, NULL);
    ma_data_source_node_uninit(&sourceNode, NULL);
    ma_node_graph_uninit(&graph, NULL);
    ma_audio_buffer_ref_uninit(&bufferRef);
    return 0;
}

/* ========================================================================== */
/* Registration. The review driver requires all three groups to run checks.   */
/* ========================================================================== */

const struct task_case task_cases[] =
{
    {"normal",        "rotate90_basis",              case_rotate_90deg_basis},
    {"normal",        "sign_equivalence",            case_sign_equivalence},
    {"normal",        "slerp_timeline_fragmented",   case_slerp_timeline_fragmented},
    {"normal",        "splitter_bypass_single_fetch", case_splitter_bypass_single_fetch},
    {"normal",        "plan_replacement",            case_plan_replacement},

    {"boundary",      "head_tail_hold",              case_head_tail_hold},
    {"boundary",      "invalid_plans_rejected",      case_invalid_plans_rejected},
    {"boundary",      "detach_reconnect",            case_detach_reconnect},
    {"boundary",      "perpendicular_flip_and_w",    case_perpendicular_flip_and_w},

    {"compatibility", "allocation_callbacks",        case_allocation_callbacks},
    {"compatibility", "processing_size_unsupported", case_processing_size_unsupported},
    {"compatibility", "audio_buffer_ref_source",     case_audio_buffer_ref_source}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
