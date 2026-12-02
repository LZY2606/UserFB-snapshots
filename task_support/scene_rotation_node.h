#ifndef TASK_SUPPORT_SCENE_ROTATION_NODE_H
#define TASK_SUPPORT_SCENE_ROTATION_NODE_H

/*
 * scene_rotation_node.h
 *
 * A four-channel (ACN/SN3D first-order, ordering [W, Y, Z, X]) active
 * rotation node for the miniaudio node graph.
 *
 *   - Channel 0 is W and is passed through untouched.
 *   - Channels 1..3 hold the ambisonic vector in ACN order (Y, Z, X) and are
 *     reshuffled to the right-handed vector (X = ch3, Y = ch1, Z = ch2),
 *     rotated by the active rotation represented by a unit quaternion given
 *     as [w, x, y, z], then written back in the original [W, Y, Z, X] order.
 *
 * The node is a normal miniaudio custom node: it is initialized through
 * ma_node_init() with a ma_node_vtable and the caller's ma_allocation_callbacks
 * (the node's own state is embedded in ma_scene_rotation_node with ma_node_base
 * as the first member). The processing callback never allocates and never
 * takes a lock.
 *
 * Keyframe plans are absolute graph sample frames aligned to the graph clock
 * (ma_node_graph_get_time(), i.e. the clock of ma_node_graph_read_pcm_frames).
 * Adjacent keyframes are joined with shortest-arc slerp; frames outside the
 * keyframe range clamp to the nearest (head/tail) pose. Quaternions are
 * normalized and canonicalized to one hemisphere so that q and -q for the
 * same plan store the very same pose and produce bit-identical output.
 *
 * Replacement plans are spliced at the submission frame: the effective plan
 * always starts with a continuity anchor at the current graph frame carrying
 * the previous plan's evaluated pose at that frame. The caller therefore can
 * never change audio that has already been delivered. Invalid plans are
 * rejected atomically and the previously active plan is retained.
 *
 * This header is included by exactly one translation unit
 * (task_support/scene_rotation_test.c); all helpers are static.
 */

#include "miniaudio.h"

#include <math.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MA_SCENE_ROTATION_CHANNELS       4
#define MA_SCENE_ROTATION_MAX_KEYFRAMES  64
#define MA_SCENE_ROTATION_EPS            1.0e-12f

/* ACN/SN3D first-order channel indices in the fixed [W, Y, Z, X] order. */
#define MA_SCENE_ROTATION_CH_W   0
#define MA_SCENE_ROTATION_CH_Y   1
#define MA_SCENE_ROTATION_CH_Z   2
#define MA_SCENE_ROTATION_CH_X   3

typedef struct ma_scene_rotation_keyframe
{
    ma_uint64 frame;        /* Absolute graph sample frame. */
    float quat[4];          /* [w, x, y, z], normalized + canonicalized on store. */
} ma_scene_rotation_keyframe;

typedef struct ma_scene_rotation_node
{
    ma_node_base base;                 /* Must be the first member (ma_node path). */

    /* Active schedule. The first entry is the continuity anchor after a
       replacement; an init-time plan is stored verbatim (normalized). */
    ma_scene_rotation_keyframe keys[MA_SCENE_ROTATION_MAX_KEYFRAMES + 1];
    ma_uint32 keyCount;

    /* Absolute-frame cursor for the block currently being rendered. The graph
       clock is re-anchored at the first callback of every outer
       ma_node_graph_read_pcm_frames() call so that a branch which was
       disconnected for a while resumes on the current graph time. */
    ma_uint64 frameCursor;
    ma_uint64 lastGraphClock;
    ma_bool32 clockAnchored;

    /* Observability counters (test/debug only; not used by the math). */
    ma_uint64 callbackCount;
    ma_uint64 framesProcessed;
} ma_scene_rotation_node;

/* ------------------------------------------------------------------------- */
/* Quaternion math (all scalar, no allocation).                              */
/* ------------------------------------------------------------------------- */

static ma_bool32 ma_scene_rotation_q_finite(const float q[4])
{
    int i;
    for (i = 0; i < 4; i += 1) {
        if (!isfinite(q[i])) {
            return MA_FALSE;
        }
    }
    return MA_TRUE;
}

/* Normalize q into out and canonicalize it to the q >= -q hemisphere
   (w > 0, or w == 0 with the first non-zero of x,y,z positive). This makes
   q and -q normalize to the identical stored quaternion. Returns MA_FALSE
   for non-finite or zero-length quaternions. */
static ma_bool32 ma_scene_rotation_q_normalize_canonical(const float q[4], float out[4])
{
    float normSq;
    float invNorm;
    int i;
    ma_bool32 flip;

    if (!ma_scene_rotation_q_finite(q)) {
        return MA_FALSE;
    }

    normSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(normSq > MA_SCENE_ROTATION_EPS) || !isfinite(normSq)) {
        return MA_FALSE;
    }

    invNorm = 1.0f / sqrtf(normSq);
    for (i = 0; i < 4; i += 1) {
        out[i] = q[i] * invNorm;
    }

    flip = MA_FALSE;
    if (out[0] < 0.0f) {
        flip = MA_TRUE;
    } else if (out[0] == 0.0f) {
        if (out[1] < 0.0f) {
            flip = MA_TRUE;
        } else if (out[1] == 0.0f) {
            if (out[2] < 0.0f) {
                flip = MA_TRUE;
            } else if (out[2] == 0.0f && out[3] < 0.0f) {
                flip = MA_TRUE;
            }
        }
    }

    if (flip) {
        for (i = 0; i < 4; i += 1) {
            out[i] = -out[i];
        }
    }

    return MA_TRUE;
}

/* Shortest-arc slerp between unit quaternions a and b at t in [0,1]. */
static void ma_scene_rotation_q_slerp(const float a[4], const float b[4], float t, float out[4])
{
    float dot;
    float bb[4];
    float theta;
    float sinTheta;
    float wa;
    float wb;
    int i;

    if (t <= 0.0f) {
        for (i = 0; i < 4; i += 1) out[i] = a[i];
        return;
    }
    if (t >= 1.0f) {
        for (i = 0; i < 4; i += 1) out[i] = b[i];
        return;
    }

    for (i = 0; i < 4; i += 1) bb[i] = b[i];

    dot = a[0] * bb[0] + a[1] * bb[1] + a[2] * bb[2] + a[3] * bb[3];

    /* Shortest arc: take the sign-flipped branch when the dot is negative. */
    if (dot < 0.0f) {
        dot = -dot;
        for (i = 0; i < 4; i += 1) bb[i] = -bb[i];
    }
    if (dot > 1.0f) dot = 1.0f;
    if (dot < -1.0f) dot = -1.0f;

    /* Nearly parallel: linear interpolation plus normalization is stable. */
    if (dot > 0.9995f) {
        for (i = 0; i < 4; i += 1) out[i] = a[i] + t * (bb[i] - a[i]);
        (void)ma_scene_rotation_q_normalize_canonical(out, out);
        return;
    }

    theta = acosf(dot);
    sinTheta = sinf(theta);
    if (sinTheta <= MA_SCENE_ROTATION_EPS) {
        for (i = 0; i < 4; i += 1) out[i] = a[i];
        return;
    }

    wa = sinf((1.0f - t) * theta) / sinTheta;
    wb = sinf(t * theta) / sinTheta;

    for (i = 0; i < 4; i += 1) {
        out[i] = wa * a[i] + wb * bb[i];
    }
    (void)ma_scene_rotation_q_normalize_canonical(out, out);
}

/*
 * Apply the active right-handed rotation of unit quaternion q=[w,x,y,z] to
 * the vector (x, y, z). The rotation is v' = q * v * q^-1 and uses the
 * standard rotation matrix; q and -q yield exactly the same matrix because
 * every entry is quadratic in the quaternion components.
 */
static void ma_scene_rotation_rotate_vector(const float q[4], float x, float y, float z,
                                            float* pXOut, float* pYOut, float* pZOut)
{
    const float w = q[0];
    const float qx = q[1];
    const float qy = q[2];
    const float qz = q[3];

    const float m00 = 1.0f - 2.0f * (qy * qy + qz * qz);
    const float m01 = 2.0f * (qx * qy - w * qz);
    const float m02 = 2.0f * (qx * qz + w * qy);
    const float m10 = 2.0f * (qx * qy + w * qz);
    const float m11 = 1.0f - 2.0f * (qx * qx + qz * qz);
    const float m12 = 2.0f * (qy * qz - w * qx);
    const float m20 = 2.0f * (qx * qz - w * qy);
    const float m21 = 2.0f * (qy * qz + w * qx);
    const float m22 = 1.0f - 2.0f * (qx * qx + qy * qy);

    *pXOut = m00 * x + m01 * y + m02 * z;
    *pYOut = m10 * x + m11 * y + m12 * z;
    *pZOut = m20 * x + m21 * y + m22 * z;
}

/* Build a quaternion from a right-handed axis/angle pair (angle in radians). */
static void ma_scene_rotation_q_from_axis_angle(float axisX, float axisY, float axisZ,
                                                float angleRad, float out[4])
{
    float len = sqrtf(axisX * axisX + axisY * axisY + axisZ * axisZ);
    float half = angleRad * 0.5f;
    float s;
    if (!(len > MA_SCENE_ROTATION_EPS)) {
        out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 0.0f;
        return;
    }
    axisX /= len; axisY /= len; axisZ /= len;
    s = sinf(half);
    out[0] = cosf(half);
    out[1] = axisX * s;
    out[2] = axisY * s;
    out[3] = axisZ * s;
    (void)ma_scene_rotation_q_normalize_canonical(out, out);
}

/* ------------------------------------------------------------------------- */
/* Plan validation / evaluation.                                             */
/* ------------------------------------------------------------------------- */

static ma_bool32 ma_scene_rotation_plan_valid(const ma_scene_rotation_keyframe* pKeys,
                                               ma_uint32 count)
{
    ma_uint32 i;

    if (pKeys == NULL || count == 0 || count > MA_SCENE_ROTATION_MAX_KEYFRAMES) {
        return MA_FALSE;
    }
    for (i = 0; i < count; i += 1) {
        if (!ma_scene_rotation_q_finite(pKeys[i].quat)) {
            return MA_FALSE;
        }
        if (!(pKeys[i].quat[0] * pKeys[i].quat[0] +
              pKeys[i].quat[1] * pKeys[i].quat[1] +
              pKeys[i].quat[2] * pKeys[i].quat[2] +
              pKeys[i].quat[3] * pKeys[i].quat[3] > MA_SCENE_ROTATION_EPS)) {
            return MA_FALSE;
        }
        if (i > 0 && pKeys[i].frame <= pKeys[i - 1].frame) {
            return MA_FALSE; /* Frames must be strictly increasing. */
        }
    }
    return MA_TRUE;
}

/* Evaluate the active schedule at an absolute graph frame. Head/tail frames
   clamp to the nearest endpoint pose; interior segments slerp shortest arc. */
static void ma_scene_rotation_plan_pose(const ma_scene_rotation_node* pNode,
                                        ma_uint64 frame, float qOut[4])
{
    const ma_scene_rotation_keyframe* k = pNode->keys;
    ma_uint32 n = pNode->keyCount;
    ma_uint32 i;

    if (n == 0) {
        qOut[0] = 1.0f; qOut[1] = 0.0f; qOut[2] = 0.0f; qOut[3] = 0.0f;
        return;
    }
    if (frame <= k[0].frame) {
        memcpy(qOut, k[0].quat, sizeof(float) * 4);
        return;
    }
    if (frame >= k[n - 1].frame) {
        memcpy(qOut, k[n - 1].quat, sizeof(float) * 4);
        return;
    }

    for (i = 0; i + 1 < n; i += 1) {
        if (frame < k[i + 1].frame) {
            double f0 = (double)k[i].frame;
            double f1 = (double)k[i + 1].frame;
            double t = ((double)frame - f0) / (f1 - f0);
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            ma_scene_rotation_q_slerp(k[i].quat, k[i + 1].quat, (float)t, qOut);
            return;
        }
    }

    memcpy(qOut, k[n - 1].quat, sizeof(float) * 4);
}

/* Store a caller-validated plan verbatim after normalizing its quaternions. */
static ma_result ma_scene_rotation_store_initial(ma_scene_rotation_node* pNode,
                                                  const ma_scene_rotation_keyframe* pKeys,
                                                  ma_uint32 count)
{
    ma_uint32 i;
    if (!ma_scene_rotation_plan_valid(pKeys, count)) {
        return MA_INVALID_ARGS;
    }
    for (i = 0; i < count; i += 1) {
        pNode->keys[i].frame = pKeys[i].frame;
        if (!ma_scene_rotation_q_normalize_canonical(pKeys[i].quat, pNode->keys[i].quat)) {
            return MA_INVALID_ARGS;
        }
    }
    pNode->keyCount = count;
    return MA_SUCCESS;
}

/*
 * Submit a replacement plan between two graph reads.
 *
 * The submission frame is the current graph clock (`now`). The new effective
 * schedule is spliced as:
 *
 *   [(now, previous plan pose at now)] + submitted keyframes with frame > now
 *
 * so the first pose of the new schedule is exactly the value the previous
 * schedule produced at this frame (seam continuity), and frames already
 * delivered can never be altered. Submitted keyframes at frame <= now belong
 * to the delivered past and are not part of the future schedule.
 *
 * The whole plan is validated and built in a local staging array first; any
 * failure leaves the active plan untouched. No allocation and no lock.
 */
static ma_result ma_scene_rotation_node_set_plan(ma_scene_rotation_node* pNode,
                                                 const ma_scene_rotation_keyframe* pKeys,
                                                 ma_uint32 count)
{
    ma_scene_rotation_keyframe staged[MA_SCENE_ROTATION_MAX_KEYFRAMES + 1];
    ma_uint32 stagedCount = 0;
    ma_uint32 i;
    ma_uint64 now;
    float seam[4];

    if (pNode == NULL) {
        return MA_INVALID_ARGS;
    }
    if (!ma_scene_rotation_plan_valid(pKeys, count)) {
        return MA_INVALID_ARGS; /* Reject and keep the original plan. */
    }
    if (pNode->base.pNodeGraph == NULL) {
        return MA_INVALID_ARGS;
    }

    now = ma_node_graph_get_time(pNode->base.pNodeGraph);

    /* Continuity anchor: the old plan's value at the submission frame. */
    ma_scene_rotation_plan_pose(pNode, now, seam);
    staged[stagedCount].frame = now;
    memcpy(staged[stagedCount].quat, seam, sizeof(seam));
    stagedCount += 1;

    for (i = 0; i < count; i += 1) {
        if (pKeys[i].frame <= now) {
            continue; /* Already-delivered timeline point. */
        }
        if (stagedCount >= sizeof(staged) / sizeof(staged[0])) {
            return MA_INVALID_ARGS;
        }
        staged[stagedCount].frame = pKeys[i].frame;
        if (!ma_scene_rotation_q_normalize_canonical(pKeys[i].quat, staged[stagedCount].quat)) {
            return MA_INVALID_ARGS;
        }
        stagedCount += 1;
    }

    /* Commit only after the complete replacement schedule is built. */
    memcpy(pNode->keys, staged, (size_t)stagedCount * sizeof(staged[0]));
    pNode->keyCount = stagedCount;
    return MA_SUCCESS;
}

/* Test/control helper: read the active pose at an absolute frame. */
static void ma_scene_rotation_node_get_pose(const ma_scene_rotation_node* pNode,
                                            ma_uint64 frame, float quatOut[4])
{
    ma_scene_rotation_plan_pose(pNode, frame, quatOut);
}

static ma_uint32 ma_scene_rotation_node_key_count(const ma_scene_rotation_node* pNode)
{
    return pNode == NULL ? 0 : pNode->keyCount;
}

/* ------------------------------------------------------------------------- */
/* miniaudio node vtable path.                                              */
/* ------------------------------------------------------------------------- */

static void ma_scene_rotation_node_process(ma_node* pNode, const float** ppFramesIn,
                                           ma_uint32* pFrameCountIn,
                                           float** ppFramesOut,
                                           ma_uint32* pFrameCountOut)
{
    ma_scene_rotation_node* pRot = (ma_scene_rotation_node*)pNode;
    const float* pIn;
    float* pOut;
    ma_uint32 n;
    ma_uint64 graphNow;
    ma_uint32 i;

    if (pRot == NULL || ppFramesIn == NULL || ppFramesOut == NULL ||
        pFrameCountIn == NULL || pFrameCountOut == NULL) {
        return;
    }

    pIn = ppFramesIn[0];
    pOut = ppFramesOut[0];
    n = *pFrameCountOut;
    if (n == 0 || pIn == NULL || pOut == NULL) {
        if (pFrameCountIn != NULL) *pFrameCountIn = 0;
        if (pFrameCountOut != NULL) *pFrameCountOut = 0;
        return;
    }

    /*
     * Anchor this block on the graph clock. The graph clock stays at the
     * start frame of the outer read for every chunk triggered by that read,
     * so a repeated clock value means a continuation chunk and the cursor is
     * allowed to advance. A new clock value (including the first callback
     * after a disconnected period) re-anchors to the absolute graph frame.
     */
    graphNow = ma_node_graph_get_time(pRot->base.pNodeGraph);
    if (!pRot->clockAnchored || graphNow != pRot->lastGraphClock) {
        pRot->frameCursor = graphNow;
        pRot->clockAnchored = MA_TRUE;
    }
    pRot->lastGraphClock = graphNow;

    for (i = 0; i < n; i += 1) {
        ma_uint64 frame = pRot->frameCursor + (ma_uint64)i;
        float q[4];
        float x, y, z;
        float xo, yo, zo;

        ma_scene_rotation_plan_pose(pRot, frame, q);

        /* Fixed ACN/SN3D [W, Y, Z, X] -> right-handed [X, Y, Z] vector. */
        x = pIn[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_X];
        y = pIn[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_Y];
        z = pIn[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_Z];

        ma_scene_rotation_rotate_vector(q, x, y, z, &xo, &yo, &zo);

        /* W passes through unchanged; write the vector back in [W,Y,Z,X]. */
        pOut[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_W] =
            pIn[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_W];
        pOut[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_Y] = yo;
        pOut[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_Z] = zo;
        pOut[(size_t)i * MA_SCENE_ROTATION_CHANNELS + MA_SCENE_ROTATION_CH_X] = xo;
    }

    pRot->frameCursor += (ma_uint64)n;
    pRot->callbackCount += 1;
    pRot->framesProcessed += (ma_uint64)n;

    *pFrameCountIn = n;
    *pFrameCountOut = n;
}

static ma_node_vtable ma_scene_rotation_node_vtable =
{
    ma_scene_rotation_node_process,   /* onProcess */
    NULL,                             /* onGetRequiredInputFrameCount */
    1,                                /* One input bus (4 channels). */
    1,                                /* One output bus (4 channels). */
    0                                 /* No special flags: transform node. */
};

static const ma_uint32 ma_scene_rotation_bus_channels[1] = { MA_SCENE_ROTATION_CHANNELS };

/*
 * Initialize the rotation node on an existing graph. `pInitial`/`initialCount`
 * optionally install the starting plan verbatim (pass NULL/0 for the default
 * identity pose at frame 0). All miniaudio allocations (node cache/heap) go
 * through pAllocationCallbacks when non-NULL.
 */
static ma_result ma_scene_rotation_node_init(ma_node_graph* pGraph,
                                             const ma_allocation_callbacks* pAllocationCallbacks,
                                             const ma_scene_rotation_keyframe* pInitial,
                                             ma_uint32 initialCount,
                                             ma_scene_rotation_node* pNode)
{
    ma_node_config nodeConfig;
    ma_result result;

    if (pGraph == NULL || pNode == NULL) {
        return MA_INVALID_ARGS;
    }

    memset(pNode, 0, sizeof(*pNode));
    pNode->clockAnchored = MA_FALSE;

    if (pInitial != NULL && initialCount > 0) {
        result = ma_scene_rotation_store_initial(pNode, pInitial, initialCount);
        if (result != MA_SUCCESS) {
            return result;
        }
    } else {
        pNode->keys[0].frame = 0;
        pNode->keys[0].quat[0] = 1.0f;
        pNode->keys[0].quat[1] = 0.0f;
        pNode->keys[0].quat[2] = 0.0f;
        pNode->keys[0].quat[3] = 0.0f;
        pNode->keyCount = 1;
    }

    nodeConfig = ma_node_config_init();
    nodeConfig.vtable = &ma_scene_rotation_node_vtable;
    nodeConfig.pInputChannels = ma_scene_rotation_bus_channels;
    nodeConfig.pOutputChannels = ma_scene_rotation_bus_channels;

    result = ma_node_init(pGraph, &nodeConfig, pAllocationCallbacks, &pNode->base);
    if (result != MA_SUCCESS) {
        return result;
    }

    return MA_SUCCESS;
}

static void ma_scene_rotation_node_uninit(ma_scene_rotation_node* pNode,
                                         const ma_allocation_callbacks* pAllocationCallbacks)
{
    if (pNode == NULL) {
        return;
    }
    ma_node_uninit(&pNode->base, pAllocationCallbacks);
}

/* ------------------------------------------------------------------------- */
/* Recording tap: a passthrough node that copies every block it sees into a   */
/* caller-owned, pre-sized buffer. It allocates nothing and takes no locks.    */
/* ------------------------------------------------------------------------- */

typedef struct ma_scene_tap_node
{
    ma_node_base base;
    float* pFrames;          /* Caller-owned storage, capFrames * 4 floats. */
    ma_uint64 capFrames;
    ma_uint64 recordedFrames;
} ma_scene_tap_node;

static void ma_scene_tap_node_process(ma_node* pNode, const float** ppFramesIn,
                                       ma_uint32* pFrameCountIn,
                                       float** ppFramesOut,
                                       ma_uint32* pFrameCountOut)
{
    ma_scene_tap_node* pTap = (ma_scene_tap_node*)pNode;
    ma_uint32 n;

    (void)ppFramesOut;
    if (pTap == NULL || ppFramesIn == NULL || pFrameCountIn == NULL || pFrameCountOut == NULL) {
        return;
    }

    n = *pFrameCountOut;
    if (n > 0 && ppFramesIn[0] != NULL && pTap->pFrames != NULL &&
        pTap->recordedFrames + (ma_uint64)n <= pTap->capFrames) {
        memcpy(pTap->pFrames + pTap->recordedFrames * MA_SCENE_ROTATION_CHANNELS,
               ppFramesIn[0], (size_t)n * MA_SCENE_ROTATION_CHANNELS * sizeof(float));
        pTap->recordedFrames += (ma_uint64)n;
    }

    *pFrameCountIn = n;
    *pFrameCountOut = n;
}

static ma_node_vtable ma_scene_tap_node_vtable =
{
    ma_scene_tap_node_process,
    NULL,
    1,
    1,
    MA_NODE_FLAG_PASSTHROUGH
};

static ma_result ma_scene_tap_node_init(ma_node_graph* pGraph,
                                       const ma_allocation_callbacks* pAllocationCallbacks,
                                       float* pRecordStorage, ma_uint64 capFrames,
                                       ma_scene_tap_node* pTap)
{
    ma_node_config nodeConfig;
    ma_result result;

    if (pGraph == NULL || pTap == NULL || pRecordStorage == NULL || capFrames == 0) {
        return MA_INVALID_ARGS;
    }

    memset(pTap, 0, sizeof(*pTap));
    pTap->pFrames = pRecordStorage;
    pTap->capFrames = capFrames;
    pTap->recordedFrames = 0;

    nodeConfig = ma_node_config_init();
    nodeConfig.vtable = &ma_scene_tap_node_vtable;
    nodeConfig.pInputChannels = ma_scene_rotation_bus_channels;
    nodeConfig.pOutputChannels = ma_scene_rotation_bus_channels;

    result = ma_node_init(pGraph, &nodeConfig, pAllocationCallbacks, &pTap->base);
    if (result != MA_SUCCESS) {
        return result;
    }
    return MA_SUCCESS;
}

static void ma_scene_tap_node_uninit(ma_scene_tap_node* pTap,
                                     const ma_allocation_callbacks* pAllocationCallbacks)
{
    if (pTap == NULL) {
        return;
    }
    ma_node_uninit(&pTap->base, pAllocationCallbacks);
}

#ifdef __cplusplus
}
#endif

#endif /* TASK_SUPPORT_SCENE_ROTATION_NODE_H */
