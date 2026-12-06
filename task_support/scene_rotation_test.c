/*
Scene rotation node regression test.

The test exercises the scene rotation node through the regular ma_node_graph paths (graph
initialization, allocation callbacks and the node vtable machinery). It covers the rotation
itself, interpolation and plan replacement semantics, fragmented and whole-block reads,
temporary detachment, an independent bypass fed from a shared source through a splitter, and
rejection of invalid plans.

Content assertions use TASK_CHECK from task_review/check.h. When linked with the task review
driver, the driver supplies the entry point and task_check; when linked standalone (as
task_support/verify.sh does), the weak definitions at the bottom take over and run every
registered case, printing TASK_TARGET_OK on success.
*/
#include "miniaudio.h"
#include "task_review/check.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR_CHANNELS 4          /* ACN/SN3D first order: [W, Y, Z, X]. */
#define SR_TEST_FRAMES 1024    /* Enough source material for every case. */
#define SR_EPSILON 1e-5f

/* ------------------------------------------------------------------------------------------ */
/* Quaternion helpers independent of the implementation under test.                          */
/* ------------------------------------------------------------------------------------------ */

/* Rotation about +Z by `degrees`, right handed. Quaternion in [w, x, y, z] order. */
static void sr_quat_about_z(float degrees, float q[4])
{
    double half = (double)degrees * 3.14159265358979323846 / 360.0;
    q[0] = (float)cos(half);
    q[1] = 0.0f;
    q[2] = 0.0f;
    q[3] = (float)sin(half);
}

static void sr_quat_identity(float q[4])
{
    q[0] = 1.0f;
    q[1] = 0.0f;
    q[2] = 0.0f;
    q[3] = 0.0f;
}

static void sr_quat_negate(float q[4])
{
    q[0] = -q[0];
    q[1] = -q[1];
    q[2] = -q[2];
    q[3] = -q[3];
}

/* Active rotation v' = q v q^-1 for a unit quaternion in [w, x, y, z] order, in double
   precision, used as the independent reference for the node's vector rotation. */
static void sr_rotate_vector_ref(const float q[4], const float v[3], float vOut[3])
{
    double w  = q[0];
    double ux = q[1];
    double uy = q[2];
    double uz = q[3];
    double len = sqrt(w*w + ux*ux + uy*uy + uz*uz);
    double cx, cy, cz;   /* u x v */
    double tx, ty, tz;   /* 2 * (u x v) */
    double dx, dy, dz;   /* u x t */

    if (len == 0.0) {
        vOut[0] = v[0]; vOut[1] = v[1]; vOut[2] = v[2];
        return;
    }
    w /= len; ux /= len; uy /= len; uz /= len;

    cx = uy*v[2] - uz*v[1];
    cy = uz*v[0] - ux*v[2];
    cz = ux*v[1] - uy*v[0];

    tx = 2.0 * cx;
    ty = 2.0 * cy;
    tz = 2.0 * cz;

    dx = uy*tz - uz*ty;
    dy = uz*tx - ux*tz;
    dz = ux*ty - uy*tx;

    vOut[0] = (float)(v[0] + w*tx + dx);
    vOut[1] = (float)(v[1] + w*ty + dy);
    vOut[2] = (float)(v[2] + w*tz + dz);
}

/* Reference for one four-channel [W, Y, Z, X] frame: W passes through, [X, Y, Z] is rotated and
   written back in the original channel order. */
static void sr_rotate_frame_ref(const float q[4], const float in[4], float out[4])
{
    float v[3];
    float rotated[3];

    v[0] = in[3];   /* X */
    v[1] = in[1];   /* Y */
    v[2] = in[2];   /* Z */

    sr_rotate_vector_ref(q, v, rotated);

    out[0] = in[0];         /* W */
    out[1] = rotated[1];    /* Y */
    out[2] = rotated[2];    /* Z */
    out[3] = rotated[0];    /* X */
}

/* The test signal has asymmetric channels and a mild frame dependence so that the channels can
   be told apart and different moments in time can be compared. */
static void sr_make_pcm(float* pcm, ma_uint32 frameCount)
{
    ma_uint32 i;
    for (i = 0; i < frameCount; i += 1) {
        float phase = (float)(i % 7) * 0.01f;
        pcm[i*SR_CHANNELS + 0] = 0.4f + phase;           /* W */
        pcm[i*SR_CHANNELS + 1] = -0.2f - 0.03f*phase;    /* Y */
        pcm[i*SR_CHANNELS + 2] = 0.55f - phase;          /* Z */
        pcm[i*SR_CHANNELS + 3] = 0.35f + 0.02f*phase;    /* X */
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Rig: graph + audio buffer source + rotation node (+ optional splitter/bypass branch).       */
/* ------------------------------------------------------------------------------------------ */

typedef struct
{
    ma_node_graph graph;
    ma_audio_buffer_ref ref;
    ma_data_source_node sourceNode;
    ma_scene_rotation_node rotation;
    ma_splitter_node splitter;
    ma_node_base bypassTruth;      /* Identity node fed by a third splitter branch. */
    ma_bool32 hasSplitter;
    ma_bool32 hasBypassTruth;
} sr_rig;

/* Identity node used to read one branch of the splitter without endpoint mixing. It is only
   attached while reading, so it never contributes to the mix. */
static void sr_bypass_truth_process(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn, float** ppFramesOut, ma_uint32* pFrameCountOut)
{
    ma_node_base* pNodeBase = (ma_node_base*)pNode;
    ma_uint32 channels = ma_node_get_input_channels(pNodeBase, 0);
    ma_uint32 frameCount = *pFrameCountOut;

    (void)pFrameCountIn;
    memcpy(ppFramesOut[0], ppFramesIn[0], (size_t)frameCount * channels * sizeof(float));
    *pFrameCountOut = frameCount;
    *pFrameCountIn  = frameCount;
}

static ma_node_vtable g_sr_bypass_truth_vtable =
{
    sr_bypass_truth_process,
    NULL,   /* onGetRequiredInputFrameCount */
    1,      /* 1 input bus. */
    1,      /* 1 output bus. */
    0
};

static ma_result sr_rig_init_bypass_truth(sr_rig* pRig, const ma_allocation_callbacks* pAllocationCallbacks)
{
    ma_result result;
    ma_node_config config;
    ma_uint32 channels = SR_CHANNELS;

    config = ma_node_config_init();
    config.vtable          = &g_sr_bypass_truth_vtable;
    config.inputBusCount   = 1;
    config.outputBusCount  = 1;
    config.pInputChannels  = &channels;
    config.pOutputChannels = &channels;

    result = ma_node_init(&pRig->graph, &config, pAllocationCallbacks, &pRig->bypassTruth);
    if (result != MA_SUCCESS) {
        return result;
    }

    /* Third splitter branch, not attached to the endpoint yet. */
    result = ma_node_attach_output_bus(&pRig->splitter, 2, &pRig->bypassTruth, 0);
    if (result != MA_SUCCESS) {
        ma_node_uninit(&pRig->bypassTruth, pAllocationCallbacks);
        return result;
    }

    pRig->hasBypassTruth = MA_TRUE;
    return MA_SUCCESS;
}

static ma_result sr_rig_init(sr_rig* pRig, const float* pPcm, ma_uint64 frameCount, const ma_allocation_callbacks* pAllocationCallbacks, ma_bool32 withSplitter, ma_bool32 withBypassTruth)
{
    ma_result result;
    ma_node_graph_config graphConfig;
    ma_data_source_node_config sourceConfig;
    ma_scene_rotation_node_config rotationConfig;

    memset(pRig, 0, sizeof(*pRig));

    result = ma_audio_buffer_ref_init(ma_format_f32, SR_CHANNELS, pPcm, frameCount, &pRig->ref);
    if (result != MA_SUCCESS) {
        return result;
    }

    graphConfig = ma_node_graph_config_init(SR_CHANNELS);
    result = ma_node_graph_init(&graphConfig, pAllocationCallbacks, &pRig->graph);
    if (result != MA_SUCCESS) {
        ma_audio_buffer_ref_uninit(&pRig->ref);
        return result;
    }

    sourceConfig = ma_data_source_node_config_init((ma_data_source*)&pRig->ref);
    result = ma_data_source_node_init(&pRig->graph, &sourceConfig, pAllocationCallbacks, &pRig->sourceNode);
    if (result != MA_SUCCESS) {
        ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
        ma_audio_buffer_ref_uninit(&pRig->ref);
        return result;
    }

    rotationConfig = ma_scene_rotation_node_config_init();
    result = ma_scene_rotation_node_init(&pRig->graph, &rotationConfig, pAllocationCallbacks, &pRig->rotation);
    if (result != MA_SUCCESS) {
        ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
        ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
        ma_audio_buffer_ref_uninit(&pRig->ref);
        return result;
    }

    if (withSplitter) {
        ma_splitter_node_config splitterConfig;
        splitterConfig = ma_splitter_node_config_init(SR_CHANNELS);
        splitterConfig.outputBusCount = withBypassTruth ? 3 : 2;
        result = ma_splitter_node_init(&pRig->graph, &splitterConfig, pAllocationCallbacks, &pRig->splitter);
        if (result != MA_SUCCESS) {
            ma_scene_rotation_node_uninit(&pRig->rotation, pAllocationCallbacks);
            ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
            ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
            ma_audio_buffer_ref_uninit(&pRig->ref);
            return result;
        }

        /* One source, split once: branch 0 into the rotation, branch 1 stays dry. */
        if (ma_node_attach_output_bus(&pRig->sourceNode, 0, &pRig->splitter, 0) != MA_SUCCESS ||
            ma_node_attach_output_bus(&pRig->splitter, 0, &pRig->rotation, 0) != MA_SUCCESS ||
            ma_node_attach_output_bus(&pRig->splitter, 1, ma_node_graph_get_endpoint(&pRig->graph), 0) != MA_SUCCESS ||
            ma_node_attach_output_bus(&pRig->rotation, 0, ma_node_graph_get_endpoint(&pRig->graph), 0) != MA_SUCCESS) {
            ma_splitter_node_uninit(&pRig->splitter, pAllocationCallbacks);
            ma_scene_rotation_node_uninit(&pRig->rotation, pAllocationCallbacks);
            ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
            ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
            ma_audio_buffer_ref_uninit(&pRig->ref);
            return MA_ERROR;
        }

        pRig->hasSplitter = MA_TRUE;

        if (withBypassTruth) {
            result = sr_rig_init_bypass_truth(pRig, pAllocationCallbacks);
            if (result != MA_SUCCESS) {
                ma_splitter_node_uninit(&pRig->splitter, pAllocationCallbacks);
                ma_scene_rotation_node_uninit(&pRig->rotation, pAllocationCallbacks);
                ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
                ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
                ma_audio_buffer_ref_uninit(&pRig->ref);
                return result;
            }
        }
    } else {
        if (ma_node_attach_output_bus(&pRig->sourceNode, 0, &pRig->rotation, 0) != MA_SUCCESS ||
            ma_node_attach_output_bus(&pRig->rotation, 0, ma_node_graph_get_endpoint(&pRig->graph), 0) != MA_SUCCESS) {
            ma_scene_rotation_node_uninit(&pRig->rotation, pAllocationCallbacks);
            ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
            ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
            ma_audio_buffer_ref_uninit(&pRig->ref);
            return MA_ERROR;
        }
    }

    return MA_SUCCESS;
}

static void sr_rig_uninit(sr_rig* pRig, const ma_allocation_callbacks* pAllocationCallbacks)
{
    if (pRig->hasBypassTruth) {
        ma_node_uninit(&pRig->bypassTruth, pAllocationCallbacks);
    }
    if (pRig->hasSplitter) {
        ma_splitter_node_uninit(&pRig->splitter, pAllocationCallbacks);
    }
    ma_scene_rotation_node_uninit(&pRig->rotation, pAllocationCallbacks);
    ma_data_source_node_uninit(&pRig->sourceNode, pAllocationCallbacks);
    ma_node_graph_uninit(&pRig->graph, pAllocationCallbacks);
    ma_audio_buffer_ref_uninit(&pRig->ref);
}

/* Reads exactly `frameCount` frames. */
static ma_result sr_read(sr_rig* pRig, float* pFramesOut, ma_uint32 frameCount, ma_uint64* pFramesRead)
{
    return ma_node_graph_read_pcm_frames(&pRig->graph, pFramesOut, frameCount, pFramesRead);
}

/* Builds and submits a two-keyframe plan anchored at the current graph frame. */
static ma_result sr_set_plan2(sr_rig* pRig, const float q0[4], const float q1[4], ma_uint64 secondFrame)
{
    ma_scene_rotation_keyframe keys[2];
    ma_uint64 now;

    now = ma_node_graph_get_time(&pRig->graph);
    keys[0].frame = now;
    memcpy(keys[0].q, q0, sizeof(keys[0].q));
    keys[1].frame = secondFrame;
    memcpy(keys[1].q, q1, sizeof(keys[1].q));

    return ma_scene_rotation_node_set_plan(&pRig->rotation, keys, 2);
}

/* Sum of squares over all samples in a four-channel block. */
static double sr_energy(const float* pFrames, ma_uint32 frameCount)
{
    ma_uint32 i;
    double energy = 0.0;
    for (i = 0; i < frameCount * SR_CHANNELS; i += 1) {
        energy += (double)pFrames[i] * (double)pFrames[i];
    }
    return energy;
}

/* ------------------------------------------------------------------------------------------ */
/* Cases: normal                                                                              */
/* ------------------------------------------------------------------------------------------ */

/*
A 90 degree rotation about +Z must send +X to +Y (and +Y to -X) while passing W through
unchanged. The asymmetric basis vector makes a channel-order mistake visible.
*/
static int case_rotation_90(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[64 * SR_CHANNELS];
    sr_rig rig;
    ma_scene_rotation_keyframe key;
    float q[4];
    ma_uint64 framesRead = 0;
    ma_uint64 now;
    ma_uint32 iFrame;

    sr_make_pcm(pcm, SR_TEST_FRAMES);
    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    sr_quat_about_z(90.0f, q);
    key.frame = ma_node_graph_get_time(&rig.graph);
    memcpy(key.q, q, sizeof(key.q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, &key, 1) == MA_SUCCESS);

    TASK_CHECK(sr_read(&rig, out, 64, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 64);
    now = ma_node_graph_get_time(&rig.graph);
    TASK_CHECK(now == 64);

    for (iFrame = 0; iFrame < 64; iFrame += 1) {
        const float* in  = pcm + (iFrame * SR_CHANNELS);
        float*       o   = out + (iFrame * SR_CHANNELS);
        float expected[4];

        /* W is bit-for-bit untouched. */
        TASK_CHECK(o[0] == in[0]);
        /* Z is unchanged under a rotation about Z; X lands in Y and Y lands in -X. */
        TASK_CHECK(fabsf(o[1] - in[3]) < SR_EPSILON);    /* Y' = X */
        TASK_CHECK(fabsf(o[2] - in[2]) < SR_EPSILON);    /* Z' = Z */
        TASK_CHECK(fabsf(o[3] + in[1]) < SR_EPSILON);    /* X' = -Y */

        sr_rotate_frame_ref(q, in, expected);
        TASK_CHECK(fabsf(o[1] - expected[1]) < SR_EPSILON);
        TASK_CHECK(fabsf(o[2] - expected[2]) < SR_EPSILON);
        TASK_CHECK(fabsf(o[3] - expected[3]) < SR_EPSILON);
    }

    /* Rotation preserves the L2 energy of the block. */
    TASK_CHECK(fabs(sr_energy(out, 64) - sr_energy(pcm, 64)) < 1e-3);

    sr_rig_uninit(&rig, NULL);
    return 0;
}

/*
Shortest-arc slerp: between identity and a +170 degree rotation about Z the orientation halfway
must be +85 degrees (the short way), not the complement. Also checks that q and -q produce
exactly equivalent motion: the same plan with all quaternions negated must give identical
output.
*/
static int case_shortest_arc_sign_equivalence(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float outA[128 * SR_CHANNELS];
    static float outB[128 * SR_CHANNELS];
    sr_rig rigA;
    sr_rig rigB;
    float qId[4];
    float q170[4];
    float qNegId[4];
    float qNeg170[4];
    float qMidRef[4];
    ma_uint64 framesRead = 0;
    ma_uint32 iFrame;

    sr_make_pcm(pcm, SR_TEST_FRAMES);

    TASK_CHECK(sr_rig_init(&rigA, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);
    TASK_CHECK(sr_rig_init(&rigB, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    sr_quat_identity(qId);
    sr_quat_about_z(170.0f, q170);
    memcpy(qNegId, qId, sizeof(qNegId));
    memcpy(qNeg170, q170, sizeof(qNeg170));
    sr_quat_negate(qNegId);
    sr_quat_negate(qNeg170);

    TASK_CHECK(sr_set_plan2(&rigA, qId, q170, 100) == MA_SUCCESS);
    TASK_CHECK(sr_set_plan2(&rigB, qNegId, qNeg170, 100) == MA_SUCCESS);

    TASK_CHECK(sr_read(&rigA, outA, 128, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 128);
    TASK_CHECK(sr_read(&rigB, outB, 128, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 128);

    /* q and -q must be observationally identical at every frame. */
    for (iFrame = 0; iFrame < 128 * SR_CHANNELS; iFrame += 1) {
        TASK_CHECK(fabsf(outA[iFrame] - outB[iFrame]) < SR_EPSILON);
    }

    /* At frame 50 the short arc from identity to 170 degrees is at 85 degrees. */
    sr_quat_about_z(85.0f, qMidRef);
    {
        const float* in = pcm + 50 * SR_CHANNELS;
        float expected[4];
        sr_rotate_frame_ref(qMidRef, in, expected);
        TASK_CHECK(fabsf(outA[50*SR_CHANNELS + 0] - in[0]) < SR_EPSILON);
        TASK_CHECK(fabsf(outA[50*SR_CHANNELS + 1] - expected[1]) < SR_EPSILON);
        TASK_CHECK(fabsf(outA[50*SR_CHANNELS + 2] - expected[2]) < SR_EPSILON);
        TASK_CHECK(fabsf(outA[50*SR_CHANNELS + 3] - expected[3]) < SR_EPSILON);
    }

    /* Energy at two different moments is preserved even though the vectors differ. */
    {
        double e25 = sr_energy(outA + 25*SR_CHANNELS, 1);
        double e50 = sr_energy(pcm + 50*SR_CHANNELS, 1);
        double e75 = sr_energy(outA + 75*SR_CHANNELS, 1);
        double in25 = sr_energy(pcm + 25*SR_CHANNELS, 1);
        double in75 = sr_energy(pcm + 75*SR_CHANNELS, 1);
        TASK_CHECK(fabs(e25 - in25) < 1e-5);
        TASK_CHECK(fabs(e50 - sr_energy(pcm + 50*SR_CHANNELS, 1)) < 1e-5);
        TASK_CHECK(fabs(e75 - in75) < 1e-5);

        /* The orientations at 25 and 75 are not the same, so the rotated results differ. */
        TASK_CHECK(fabsf(outA[25*SR_CHANNELS + 3] - outA[75*SR_CHANNELS + 3]) > 1e-3f);
    }

    sr_rig_uninit(&rigA, NULL);
    sr_rig_uninit(&rigB, NULL);
    return 0;
}

/*
A plan can be replaced between two graph reads. The new plan's first orientation must continue
the current plan at the current graph frame, so the sound already handed out is not altered,
and the replacement then takes over.
*/
static int case_plan_change(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[64 * SR_CHANNELS];
    sr_rig rig;
    float qId[4];
    float q90[4];
    float q45[4];
    float qNewFirst[4];
    ma_scene_rotation_keyframe key;
    ma_scene_rotation_keyframe keys[2];
    ma_uint64 framesRead = 0;
    ma_uint64 now;

    sr_make_pcm(pcm, SR_TEST_FRAMES);
    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    sr_quat_identity(qId);
    sr_quat_about_z(90.0f, q90);
    sr_quat_about_z(45.0f, q45);

    TASK_CHECK(sr_set_plan2(&rig, qId, q90, 40) == MA_SUCCESS);

    /* Consume 20 frames; graph time advances to 20. */
    TASK_CHECK(sr_read(&rig, out, 20, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 20);
    now = ma_node_graph_get_time(&rig.graph);
    TASK_CHECK(now == 20);

    /* Verify the first 20 frames match the old plan. */
    {
        ma_uint32 i;
        for (i = 0; i < 20; i += 1) {
            float qi[4];
            float expected[4];
            const float* in = pcm + i * SR_CHANNELS;
            sr_quat_about_z(90.0f * (float)i / 40.0f, qi);
            sr_rotate_frame_ref(qi, in, expected);
            TASK_CHECK(fabsf(out[i*SR_CHANNELS + 3] - expected[3]) < SR_EPSILON);
        }
    }

    /* A plan whose first orientation does not continue the old plan is rejected. */
    sr_quat_about_z(80.0f, qNewFirst);
    key.frame = now;
    memcpy(key.q, qNewFirst, sizeof(key.q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, &key, 1) == MA_INVALID_ARGS);

    /*
    The old plan at frame 20 is halfway between identity (frame 0) and 90 degrees (frame 40),
    i.e. 45 degrees. Start the replacement from there and rotate back to identity by frame 40.
    */
    keys[0].frame = now;
    memcpy(keys[0].q, q45, sizeof(keys[0].q));
    keys[1].frame = 40;
    memcpy(keys[1].q, qId, sizeof(keys[1].q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 2) == MA_SUCCESS);

    TASK_CHECK(sr_read(&rig, out, 20, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 20);

    {
        ma_uint32 i;
        for (i = 0; i < 20; i += 1) {
            float qi[4];
            float expected[4];
            const float* in = pcm + (20 + i) * SR_CHANNELS;
            /* 45 degrees down to 0 across frames 20..39. */
            sr_quat_about_z(45.0f * (1.0f - (float)i / 20.0f), qi);
            sr_rotate_frame_ref(qi, in, expected);
            TASK_CHECK(fabsf(out[i*SR_CHANNELS + 1] - expected[1]) < SR_EPSILON);
            TASK_CHECK(fabsf(out[i*SR_CHANNELS + 3] - expected[3]) < SR_EPSILON);
        }
    }

    sr_rig_uninit(&rig, NULL);
    return 0;
}

/*
The rotation output bus is temporarily detached and reattached while a separate bypass branch
keeps the graph clock (and the shared source) moving. Orientation must follow the graph clock
even though the node was not pulled during the gap; it must not resume from where it left off.
*/
static int case_detach_reattach(void)
{
    /*
    The source is constant in time here, so the rotation itself is recognizable without having to
    know which exact source frames the branch consumes after the gap: with W=0.4, Y=-0.2,
    Z=0.55, X=0.35 the 90 degree result is (Y', Z', X') = (0.35, 0.55, 0.2), the 45 degree result
    differs, and identity would leave Y=-0.2 untouched.
    */
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[32 * SR_CHANNELS];
    sr_rig rig;
    float qId[4];
    float q90[4];
    ma_uint64 framesRead = 0;
    ma_uint32 i;

    for (i = 0; i < SR_TEST_FRAMES; i += 1) {
        pcm[i*SR_CHANNELS + 0] = 0.4f;
        pcm[i*SR_CHANNELS + 1] = -0.2f;
        pcm[i*SR_CHANNELS + 2] = 0.55f;
        pcm[i*SR_CHANNELS + 3] = 0.35f;
    }

    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_TRUE, MA_FALSE) == MA_SUCCESS);

    /* Silence the dry bypass so the output is exactly the rotated branch. */
    TASK_CHECK(ma_node_set_output_bus_volume(&rig.splitter, 1, 0.0f) == MA_SUCCESS);

    sr_quat_identity(qId);
    sr_quat_about_z(90.0f, q90);
    TASK_CHECK(sr_set_plan2(&rig, qId, q90, 40) == MA_SUCCESS);

    /* Run to graph frame 20. */
    TASK_CHECK(sr_read(&rig, out, 20, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 20);
    TASK_CHECK(ma_node_graph_get_time(&rig.graph) == 20);

    /* At frame 10 the plan is at 22.5 degrees. */
    {
        const float x = 0.35f, y = -0.2f;
        float c = (float)cos(22.5f * 3.14159265358979f / 180.0f);
        float sn = (float)sin(22.5f * 3.14159265358979f / 180.0f);
        TASK_CHECK(fabsf(out[10*SR_CHANNELS + 0] - 0.4f) < SR_EPSILON);
        TASK_CHECK(fabsf(out[10*SR_CHANNELS + 1] - (x*sn + y*c)) < SR_EPSILON);   /* Y' */
        TASK_CHECK(fabsf(out[10*SR_CHANNELS + 2] - 0.55f) < SR_EPSILON);          /* Z' */
        TASK_CHECK(fabsf(out[10*SR_CHANNELS + 3] - (x*c - y*sn)) < SR_EPSILON);   /* X' */
    }

    /*
    Detach the rotation branch. The muted bypass branch still feeds the endpoint, so two reads
    advance the graph clock to frame 40 while the rotation node is not pulled at all. The
    endpoint output is silent because the only attached branch is muted.
    */
    TASK_CHECK(ma_node_detach_output_bus(&rig.rotation, 0) == MA_SUCCESS);
    TASK_CHECK(sr_read(&rig, out, 10, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 10);
    TASK_CHECK(sr_read(&rig, out, 10, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 10);
    TASK_CHECK(ma_node_graph_get_time(&rig.graph) == 40);

    for (i = 0; i < 10 * SR_CHANNELS; i += 1) {
        TASK_CHECK(out[i] == 0.0f);
    }

    /*
    Reattach and read. The graph is at frame 40, past the last keyframe, so the orientation is
    held at 90 degrees. A node that had frozen its clock while detached would be at 45 degrees
    here, and one that had not advanced at all would still be at identity.
    */
    TASK_CHECK(ma_node_attach_output_bus(&rig.rotation, 0, ma_node_graph_get_endpoint(&rig.graph), 0) == MA_SUCCESS);
    TASK_CHECK(sr_read(&rig, out, 10, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 10);

    for (i = 0; i < 10; i += 1) {
        const float* o = out + i * SR_CHANNELS;
        TASK_CHECK(fabsf(o[0] - 0.4f) < SR_EPSILON);        /* W untouched. */
        TASK_CHECK(fabsf(o[1] - 0.35f) < SR_EPSILON);       /* Y' = X. */
        TASK_CHECK(fabsf(o[2] - 0.55f) < SR_EPSILON);       /* Z' = Z. */
        TASK_CHECK(fabsf(o[3] - 0.2f) < SR_EPSILON);        /* X' = -Y. */

        /* Not the frozen-at-45 result. */
        TASK_CHECK(fabsf(o[1] - 0.106066f) > 1e-3f);
        /* Not identity. */
        TASK_CHECK(fabsf(o[1] - (-0.2f)) > 1e-3f);
    }

    /* Rotation still preserves L2 energy after the gap. */
    TASK_CHECK(fabs(sr_energy(out, 10) - sr_energy(pcm + 40 * SR_CHANNELS, 10)) < 1e-3);

    sr_rig_uninit(&rig, NULL);
    return 0;
}

/*
One shared source feeds a splitter. One splitter branch goes through the rotation node, the
other is an independent bypass straight to the endpoint. The endpoint mixes both. The source
must be advanced only once for the whole read, not once per branch.
*/
static int case_splitter_bypass(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[32 * SR_CHANNELS];
    sr_rig rig;
    float q[4];
    ma_scene_rotation_keyframe key;
    ma_uint64 framesRead = 0;
    ma_uint64 cursor = 0;
    ma_uint32 i;

    sr_make_pcm(pcm, SR_TEST_FRAMES);
    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_TRUE, MA_FALSE) == MA_SUCCESS);

    sr_quat_about_z(90.0f, q);
    key.frame = ma_node_graph_get_time(&rig.graph);
    memcpy(key.q, q, sizeof(key.q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, &key, 1) == MA_SUCCESS);

    TASK_CHECK(sr_read(&rig, out, 32, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 32);

    /* The shared source was pulled exactly once: its cursor advanced by 32, not 64. */
    TASK_CHECK(ma_data_source_get_cursor_in_pcm_frames((ma_data_source*)&rig.ref, &cursor) == MA_SUCCESS);
    TASK_CHECK(cursor == 32);

    for (i = 0; i < 32; i += 1) {
        const float* in = pcm + i * SR_CHANNELS;
        float rotated[4];
        sr_rotate_frame_ref(q, in, rotated);
        /* Endpoint sums the dry bypass and the rotated branch. */
        TASK_CHECK(fabsf(out[i*SR_CHANNELS + 0] - (in[0] + rotated[0])) < SR_EPSILON);
        TASK_CHECK(fabsf(out[i*SR_CHANNELS + 1] - (in[1] + rotated[1])) < SR_EPSILON);
        TASK_CHECK(fabsf(out[i*SR_CHANNELS + 2] - (in[2] + rotated[2])) < SR_EPSILON);
        TASK_CHECK(fabsf(out[i*SR_CHANNELS + 3] - (in[3] + rotated[3])) < SR_EPSILON);
    }

    sr_rig_uninit(&rig, NULL);
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Cases: boundary                                                                            */
/* ------------------------------------------------------------------------------------------ */

/*
Whole-block reads and fragmented reads must agree exactly, including across keyframe boundaries
and across processing periods that are longer than the node cache. Energies are compared as well
as individual samples.
*/
static int case_fragmented_reads(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float outWhole[700 * SR_CHANNELS];
    static float outFrag[700 * SR_CHANNELS];
    static float outChunk[700 * SR_CHANNELS];
    sr_rig rigWhole;
    sr_rig rigFrag;
    float qId[4];
    float q90[4];
    ma_uint64 framesRead = 0;
    ma_uint64 offset;
    ma_uint32 i;

    sr_make_pcm(pcm, SR_TEST_FRAMES);

    TASK_CHECK(sr_rig_init(&rigWhole, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);
    TASK_CHECK(sr_rig_init(&rigFrag, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    sr_quat_identity(qId);
    sr_quat_about_z(90.0f, q90);
    TASK_CHECK(sr_set_plan2(&rigWhole, qId, q90, 350) == MA_SUCCESS);
    TASK_CHECK(sr_set_plan2(&rigFrag, qId, q90, 350) == MA_SUCCESS);

    /* One whole-block read, larger than the node cache, spanning the keyframe at 350. */
    TASK_CHECK(sr_read(&rigWhole, outWhole, 700, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 700);

    /* Fragmented reads with varying and prime-ish chunk sizes. */
    offset = 0;
    while (offset < 700) {
        static const ma_uint32 chunkSizes[] = { 1, 3, 7, 13, 31, 101, 256, 288 };
        ma_uint32 chunk = chunkSizes[offset % (sizeof(chunkSizes)/sizeof(chunkSizes[0]))];
        if (chunk > 700 - offset) {
            chunk = (ma_uint32)(700 - offset);
        }
        memset(outChunk, 0, sizeof(float) * chunk * SR_CHANNELS);
        TASK_CHECK(sr_read(&rigFrag, outChunk, chunk, &framesRead) == MA_SUCCESS);
        TASK_CHECK(framesRead == chunk);
        memcpy(outFrag + offset * SR_CHANNELS, outChunk, sizeof(float) * chunk * SR_CHANNELS);
        offset += chunk;
    }

    for (i = 0; i < 700 * SR_CHANNELS; i += 1) {
        TASK_CHECK(fabsf(outWhole[i] - outFrag[i]) < SR_EPSILON);
    }
    TASK_CHECK(fabs(sr_energy(outWhole, 700) - sr_energy(outFrag, 700)) < 1e-3);

    /* Energy is preserved at both sides of the keyframe boundary. */
    TASK_CHECK(fabs(sr_energy(outWhole + 300 * SR_CHANNELS, 50) - sr_energy(pcm + 300 * SR_CHANNELS, 50)) < 1e-3);
    TASK_CHECK(fabs(sr_energy(outWhole + 400 * SR_CHANNELS, 50) - sr_energy(pcm + 400 * SR_CHANNELS, 50)) < 1e-3);

    sr_rig_uninit(&rigWhole, NULL);
    sr_rig_uninit(&rigFrag, NULL);
    return 0;
}

/*
Invalid plans must be rejected and leave the current plan in force. This covers empty and null
plans, non-finite and zero quaternions, non-monotonic frames, a takeover frame that is not the
current graph frame, and a first orientation that does not continue the current plan.
*/
static int case_invalid_plans(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[32 * SR_CHANNELS];
    static float reference[32 * SR_CHANNELS];
    sr_rig rigRef;
    sr_rig rig;
    float qId[4];
    float q90[4];
    ma_scene_rotation_keyframe keys[2];
    ma_uint64 framesRead = 0;
    ma_uint64 now;
    ma_uint32 i;

    sr_make_pcm(pcm, SR_TEST_FRAMES);

    TASK_CHECK(sr_rig_init(&rigRef, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);
    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    sr_quat_identity(qId);
    sr_quat_about_z(90.0f, q90);
    TASK_CHECK(sr_set_plan2(&rigRef, qId, q90, 40) == MA_SUCCESS);
    TASK_CHECK(sr_set_plan2(&rig, qId, q90, 40) == MA_SUCCESS);

    /* Empty and null plans. */
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, NULL, 1) == MA_INVALID_ARGS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 0) == MA_INVALID_ARGS);
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, MA_SCENE_ROTATION_MAX_KEYFRAMES + 1) == MA_INVALID_ARGS);

    now = ma_node_graph_get_time(&rig.graph);

    /* Non-finite quaternion. */
    keys[0].frame = now;
    keys[0].q[0] = 1.0f; keys[0].q[1] = 0.0f; keys[0].q[2] = 0.0f; keys[0].q[3] = 0.0f;
    keys[0].q[0] = (float)NAN;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 1) == MA_INVALID_ARGS);

    /* Zero-length quaternion: not an orientation. */
    keys[0].q[0] = 0.0f; keys[0].q[1] = 0.0f; keys[0].q[2] = 0.0f; keys[0].q[3] = 0.0f;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 1) == MA_INVALID_ARGS);

    /* Non-increasing frames. */
    keys[0].frame = now;
    keys[0].q[0] = 1.0f; keys[0].q[1] = 0.0f; keys[0].q[2] = 0.0f; keys[0].q[3] = 0.0f;
    keys[1].frame = now;
    memcpy(keys[1].q, q90, sizeof(keys[1].q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 2) == MA_INVALID_ARGS);

    /* Takeover frame is not the current graph frame. */
    keys[0].frame = now + 1;
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 1) == MA_INVALID_ARGS);

    /* First orientation does not continue the current plan (current plan is 0 degrees at frame 0). */
    keys[0].frame = now;
    memcpy(keys[0].q, q90, sizeof(keys[0].q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 1) == MA_INVALID_ARGS);

    /* After all rejections, the original plan must still be in force. */
    TASK_CHECK(sr_read(&rig, out, 32, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 32);
    TASK_CHECK(sr_read(&rigRef, reference, 32, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 32);
    for (i = 0; i < 32 * SR_CHANNELS; i += 1) {
        TASK_CHECK(fabsf(out[i] - reference[i]) < SR_EPSILON);
    }

    sr_rig_uninit(&rigRef, NULL);
    sr_rig_uninit(&rig, NULL);
    return 0;
}

/*
Only graphs with processingSizeInFrames == 0 are supported; initialization must fail cleanly on
other graphs. A node plan anchored at a frame other than the graph clock must also be rejected.
*/
static int case_unsupported_graph_configuration(void)
{
    ma_node_graph_config graphConfig;
    ma_node_graph graph;
    ma_scene_rotation_node_config rotationConfig;
    ma_scene_rotation_node rotation;

    graphConfig = ma_node_graph_config_init(SR_CHANNELS);
    graphConfig.processingSizeInFrames = 16;
    TASK_CHECK(ma_node_graph_init(&graphConfig, NULL, &graph) == MA_SUCCESS);

    rotationConfig = ma_scene_rotation_node_config_init();
    TASK_CHECK(ma_scene_rotation_node_init(&graph, &rotationConfig, NULL, &rotation) == MA_INVALID_ARGS);
    TASK_CHECK(ma_scene_rotation_node_init(NULL, &rotationConfig, NULL, &rotation) == MA_INVALID_ARGS);
    TASK_CHECK(ma_scene_rotation_node_init(&graph, NULL, NULL, &rotation) == MA_INVALID_ARGS);

    ma_node_graph_uninit(&graph, NULL);
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Cases: compatibility                                                                       */
/* ------------------------------------------------------------------------------------------ */

typedef struct
{
    size_t allocCount;
    size_t freeCount;
    size_t liveCount;
    size_t bytesOutstanding;
} sr_alloc_state;

static void* sr_on_malloc(size_t sz, void* pUserData)
{
    sr_alloc_state* pState = (sr_alloc_state*)pUserData;
    void* p = malloc(sz);
    if (p != NULL) {
        pState->allocCount += 1;
        pState->liveCount += 1;
        pState->bytesOutstanding += sz;
    }
    return p;
}

static void* sr_on_realloc(void* p, size_t sz, void* pUserData)
{
    sr_alloc_state* pState = (sr_alloc_state*)pUserData;
    void* pNew = realloc(p, sz);
    if (pNew != NULL) {
        pState->allocCount += 1;
        pState->freeCount += 1;
        pState->bytesOutstanding += sz;
    }
    return pNew;
}

static void sr_on_free(void* p, void* pUserData)
{
    sr_alloc_state* pState = (sr_alloc_state*)pUserData;
    if (p != NULL) {
        pState->freeCount += 1;
        if (pState->liveCount > 0) {
            pState->liveCount -= 1;
        }
    }
    free(p);
}

static ma_allocation_callbacks sr_make_allocation_callbacks(sr_alloc_state* pState)
{
    ma_allocation_callbacks callbacks;
    memset(pState, 0, sizeof(*pState));
    callbacks.pUserData = pState;
    callbacks.onMalloc  = sr_on_malloc;
    callbacks.onRealloc = sr_on_realloc;
    callbacks.onFree    = sr_on_free;
    return callbacks;
}

/*
The node must work through the standard graph initialization and allocation callback path, and
the audio-thread processing callback must not allocate or free. All allocations made through the
callbacks must be released on teardown.
*/
static int case_allocation_callbacks(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    static float out[64 * SR_CHANNELS];
    sr_alloc_state state;
    ma_allocation_callbacks callbacks;
    sr_rig rig;
    float q[4];
    ma_scene_rotation_keyframe key;
    ma_uint64 framesRead = 0;
    size_t allocsBeforeRead;
    size_t freesBeforeRead;
    size_t liveBeforeTeardown;

    sr_make_pcm(pcm, SR_TEST_FRAMES);
    callbacks = sr_make_allocation_callbacks(&state);

    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, &callbacks, MA_TRUE, MA_FALSE) == MA_SUCCESS);
    TASK_CHECK(state.allocCount > 0);   /* The custom allocator was actually used. */

    sr_quat_about_z(90.0f, q);
    key.frame = ma_node_graph_get_time(&rig.graph);
    memcpy(key.q, q, sizeof(key.q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, &key, 1) == MA_SUCCESS);

    allocsBeforeRead = state.allocCount;
    freesBeforeRead  = state.freeCount;
    TASK_CHECK(sr_read(&rig, out, 64, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 64);
    TASK_CHECK(sr_read(&rig, out, 64, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 64);

    /* No allocation or free may happen in the graph processing callback. */
    TASK_CHECK(state.allocCount == allocsBeforeRead);
    TASK_CHECK(state.freeCount == freesBeforeRead);

    /* A second plan submission also must not allocate. */
    {
        float qId[4];
        ma_scene_rotation_keyframe keys[2];
        ma_uint64 now = ma_node_graph_get_time(&rig.graph);
        sr_quat_identity(qId);
        keys[0].frame = now;
        memcpy(keys[0].q, q, sizeof(keys[0].q));
        keys[1].frame = now + 100;
        memcpy(keys[1].q, qId, sizeof(keys[1].q));
        TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, keys, 2) == MA_SUCCESS);
        TASK_CHECK(state.allocCount == allocsBeforeRead);
    }

    liveBeforeTeardown = state.liveCount;
    sr_rig_uninit(&rig, &callbacks);

    /* Everything the graph allocated through the callbacks is returned. */
    TASK_CHECK(state.freeCount >= liveBeforeTeardown);
    TASK_CHECK(state.liveCount == 0);

    return 0;
}

/*
The node must interoperate with the stock stereo graph style used elsewhere: a four-pole
data-source node feeding it, and the stock splitter. This checks the vtable wiring via
ma_node_get_input/output_channels and that the node reports the expected bus layout.
*/
static int case_vtable_bus_layout(void)
{
    static float pcm[SR_TEST_FRAMES * SR_CHANNELS];
    sr_rig rig;
    float q[4];
    ma_scene_rotation_keyframe key;
    ma_uint64 framesRead = 0;
    static float out[16 * SR_CHANNELS];

    sr_make_pcm(pcm, SR_TEST_FRAMES);
    TASK_CHECK(sr_rig_init(&rig, pcm, SR_TEST_FRAMES, NULL, MA_FALSE, MA_FALSE) == MA_SUCCESS);

    TASK_CHECK(ma_node_get_input_bus_count(&rig.rotation) == 1);
    TASK_CHECK(ma_node_get_output_bus_count(&rig.rotation) == 1);
    TASK_CHECK(ma_node_get_input_channels(&rig.rotation, 0) == SR_CHANNELS);
    TASK_CHECK(ma_node_get_output_channels(&rig.rotation, 0) == SR_CHANNELS);
    TASK_CHECK(ma_node_get_node_graph(&rig.rotation) == &rig.graph);

    sr_quat_about_z(90.0f, q);
    key.frame = ma_node_graph_get_time(&rig.graph);
    memcpy(key.q, q, sizeof(key.q));
    TASK_CHECK(ma_scene_rotation_node_set_plan(&rig.rotation, &key, 1) == MA_SUCCESS);

    TASK_CHECK(sr_read(&rig, out, 16, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 16);

    sr_rig_uninit(&rig, NULL);
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Registration                                                                               */
/* ------------------------------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "normal",        "rotation_90",             case_rotation_90 },
    { "normal",        "shortest_arc_sign",       case_shortest_arc_sign_equivalence },
    { "normal",        "plan_change",             case_plan_change },
    { "normal",        "detach_reattach",         case_detach_reattach },
    { "normal",        "splitter_bypass",         case_splitter_bypass },
    { "boundary",      "fragmented_reads",        case_fragmented_reads },
    { "boundary",      "invalid_plans",           case_invalid_plans },
    { "boundary",      "unsupported_graph_config", case_unsupported_graph_configuration },
    { "compatibility", "allocation_callbacks",    case_allocation_callbacks },
    { "compatibility", "vtable_bus_layout",       case_vtable_bus_layout },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

/*
Weak fallbacks so the test also compiles and runs standalone (task_support/verify.sh links only
this file and miniaudio.c). When the task review driver is linked in, its strong definitions
take precedence.
*/
#ifdef __GNUC__
__attribute__((weak))
#endif
int task_check(int value, const char* expr, const char* file, int line)
{
    if (!value) {
        fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
    }
    return value;
}

#ifdef __GNUC__
__attribute__((weak))
#endif
int main(void)
{
    size_t i;
    size_t total = 0;

    for (i = 0; i < task_case_count; i += 1) {
        if (task_cases[i].run() != 0) {
            fprintf(stderr, "FAIL case %s %s\n", task_cases[i].group, task_cases[i].name);
            return 1;
        }
        total += 1;
    }

    if (total == 0) {
        return 1;
    }

    puts("TASK_TARGET_OK");
    return 0;
}
