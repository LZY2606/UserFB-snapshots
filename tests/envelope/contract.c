/*
Contract tests for the ma_sound volume envelope feature.

The envelope is a gain curve bound to source frames (the same clock as
ma_data_source_get_cursor_in_pcm_frames, i.e. relative to the start of the range). These tests cover
copy/interpolation semantics, source-clock behavior across ranges, loop points and seeks, and both
the f32 and s16 render paths, including a comparison against an independently pre-weighted PCM
source rendered through the same engine configuration.
*/
#include "miniaudio.h"
#include "task_support/check.h"
#include <math.h>
#include <stdlib.h>

#define TEST_ENGINE_SAMPLE_RATE 48000
#define TEST_ENGINE_CHANNELS    2
#define TEST_TOLERANCE          2e-5f

/* Drives one engine read and fails the case if it does not return exactly the requested frames. */
static int read_engine(ma_engine* pEngine, float* pOut, ma_uint32 frameOffset, ma_uint32 frameCount, ma_uint32 channels)
{
    ma_uint64 framesRead = 0;
    ma_result result = ma_engine_read_pcm_frames(pEngine, pOut + (size_t)frameOffset * channels, frameCount, &framesRead);
    if (result != MA_SUCCESS || framesRead != frameCount) {
        return 1;
    }

    return 0;
}

/* Reference evaluation of an envelope curve, mirroring the implementation's contract. */
static float reference_envelope_value(const ma_volume_envelope_point* pPoints, ma_uint32 count, ma_uint64 frameIndex)
{
    ma_uint32 i;

    if (frameIndex <= pPoints[0].frameIndex) {
        return pPoints[0].volume;
    }

    if (frameIndex >= pPoints[count-1].frameIndex) {
        return pPoints[count-1].volume;
    }

    for (i = 1; i < count; ++i) {
        if (frameIndex <= pPoints[i].frameIndex) {
            double span = (double)(pPoints[i].frameIndex - pPoints[i-1].frameIndex);
            double t = (double)(frameIndex - pPoints[i-1].frameIndex) / span;
            return (float)((double)pPoints[i-1].volume + ((double)pPoints[i].volume - (double)pPoints[i-1].volume) * t);
        }
    }

    return pPoints[count-1].volume;
}

static int make_test_engine(ma_engine* pEngine)
{
    ma_engine_config ec = ma_engine_config_init();
    ec.noDevice = MA_TRUE;
    ec.channels = TEST_ENGINE_CHANNELS;
    ec.sampleRate = TEST_ENGINE_SAMPLE_RATE;
    ec.periodSizeInFrames = 0;
    ec.defaultVolumeSmoothTimeInPCMFrames = 0;
    return (ma_engine_init(&ec, pEngine) == MA_SUCCESS) ? 0 : 1;
}

/* Distinct left/right content so the two channels can never be confused. */
static void make_stereo_source_f32(float* pData, ma_uint32 frameCount)
{
    ma_uint32 n;
    for (n = 0; n < frameCount; ++n) {
        pData[2*n]   = 0.10f + 0.02f * (float)n;          /* positive, asymmetric left */
        pData[2*n+1] = -0.08f - 0.015f * (float)n;        /* negative, asymmetric right */
    }
}

static void make_mono_source_f32(float* pData, ma_uint32 frameCount)
{
    ma_uint32 n;
    for (n = 0; n < frameCount; ++n) {
        pData[n] = ((n % 3) == 0) ? (0.25f + 0.03f * (float)n) : (-0.15f - 0.02f * (float)n);
    }
}

/* Values chosen so s16/32768 lands on exact binary fractions. */
static void make_stereo_source_s16(ma_int16* pData, ma_uint32 frameCount)
{
    static const ma_int16 leftPattern[6]  = {16384, -8192, 4096, 24576, -16384, 8192};
    static const ma_int16 rightPattern[6] = {-4096, 16384, -24576, 8192, 4096, -16384};
    ma_uint32 n;
    for (n = 0; n < frameCount; ++n) {
        pData[2*n]   = leftPattern[n % 6];
        pData[2*n+1] = rightPattern[n % 6];
    }
}

static int max_abs_diff(const float* pA, const float* pB, ma_uint32 sampleCount, float* pMaxOut)
{
    float maxDiff = 0.0f;
    ma_uint32 i;
    for (i = 0; i < sampleCount; ++i) {
        float d = fabsf(pA[i] - pB[i]);
        if (d > maxDiff) {
            maxDiff = d;
        }
    }

    *pMaxOut = maxDiff;
    return 0;
}

/* Allocation accounting: every malloc/realloc must be balanced by a free by teardown. */
static unsigned g_alloc_count;
static unsigned g_free_count;

static void* counted_malloc(size_t sz, void* pUserData)
{
    (void)pUserData;
    ++g_alloc_count;
    return malloc(sz);
}

static void* counted_realloc(void* p, size_t sz, void* pUserData)
{
    (void)pUserData;
    ++g_alloc_count;
    if (p != NULL) {
        ++g_free_count;
    }

    return realloc(p, sz);
}

static void counted_free(void* p, void* pUserData)
{
    (void)pUserData;
    if (p != NULL) {
        ++g_free_count;
    }

    free(p);
}

/************************************************************************************************************************************************************
curve: point-list ownership, interpolation, endpoint holds, replacement, clearing, validation
************************************************************************************************************************************************************/

static int test_curve_copy_and_interpolate(void)
{
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[16 * 2];
    float output[16 * 2];
    ma_volume_envelope_point points[4];
    ma_volume_envelope_point localCopy[4];
    ma_uint32 n;

    TASK_CHECK(make_test_engine(&engine) == 0);
    make_stereo_source_f32(input, 16);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 16, &source) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    points[0].frameIndex = 2;  points[0].volume = 0.10f;
    points[1].frameIndex = 6;  points[1].volume = 0.90f;
    points[2].frameIndex = 10; points[2].volume = 0.40f;
    points[3].frameIndex = 13; points[3].volume = 0.70f;
    for (n = 0; n < 4; ++n) {
        localCopy[n] = points[n];
    }

    TASK_CHECK(ma_sound_set_volume_envelope(&sound, localCopy, 4) == MA_SUCCESS);
    TASK_CHECK(sound.pVolumeEnvelope != NULL);
    TASK_CHECK(sound.volumeEnvelopePointCount == 4);
    TASK_CHECK(sound.pVolumeEnvelope != localCopy);   /* Owned copy, not the caller's array. */

    /* Mutate and free the caller's storage; the stored curve must be unaffected. */
    localCopy[0].volume = 99.0f;
    localCopy[2].frameIndex = 999;

    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engine, output, 0, 6, 2) == 0);
    TASK_CHECK(read_engine(&engine, output, 6, 10, 2) == 0);   /* Unequal chunk sizes. */

    for (n = 0; n < 16; ++n) {
        float gain = reference_envelope_value(points, 4, n);
        TASK_CHECK(fabsf(output[2*n]   - input[2*n]   * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(output[2*n+1] - input[2*n+1] * gain) <= TEST_TOLERANCE);
    }

    /* Explicit interpolation and endpoint-hold spot checks. */
    TASK_CHECK(fabsf(reference_envelope_value(points, 4, 0) - 0.10f) < 1e-7f);   /* Held before first point. */
    TASK_CHECK(fabsf(reference_envelope_value(points, 4, 15) - 0.70f) < 1e-7f);  /* Held after last point. */
    TASK_CHECK(fabsf(reference_envelope_value(points, 4, 4) - 0.50f) < 1e-7f);   /* Midpoint 2..6. */
    TASK_CHECK(fabsf(output[2*4] - input[2*4] * 0.5f) <= TEST_TOLERANCE);

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}

static int test_curve_single_point_hold_and_clear(void)
{
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[12 * 2];
    float output[12 * 2];
    ma_volume_envelope_point point;
    ma_uint32 n;

    TASK_CHECK(make_test_engine(&engine) == 0);
    make_stereo_source_f32(input, 12);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 12, &source) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    point.frameIndex = 5;
    point.volume = 0.3f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, &point, 1) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engine, output, 0, 12, 2) == 0);

    /* A single key frame holds its value everywhere. */
    for (n = 0; n < 12; ++n) {
        TASK_CHECK(fabsf(output[2*n]   - input[2*n]   * 0.3f) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(output[2*n+1] - input[2*n+1] * 0.3f) <= TEST_TOLERANCE);
    }

    ma_sound_stop(&sound);

    /* Clearing with count 0, including a NULL array, restores passthrough behavior. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, NULL, 0) == MA_SUCCESS);
    TASK_CHECK(sound.pVolumeEnvelope == NULL);
    TASK_CHECK(sound.volumeEnvelopePointCount == 0);
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&sound, 0) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engine, output, 0, 12, 2) == 0);
    for (n = 0; n < 24; ++n) {
        TASK_CHECK(fabsf(output[n] - input[n]) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}

static int test_curve_replace_and_invalid_args(void)
{
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[10 * 2];
    float output[10 * 2];
    ma_volume_envelope_point pointsA[2];
    ma_volume_envelope_point pointsB[2];
    ma_volume_envelope_point bad[2];
    ma_uint32 n;

    TASK_CHECK(make_test_engine(&engine) == 0);
    make_stereo_source_f32(input, 10);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 10, &source) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    pointsA[0].frameIndex = 0; pointsA[0].volume = 0.2f;
    pointsA[1].frameIndex = 9; pointsA[1].volume = 0.8f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, pointsA, 2) == MA_SUCCESS);

    /* Every invalid call must be rejected and leave the existing envelope in place. */
    bad[0].frameIndex = 3; bad[0].volume = 0.5f;
    bad[1].frameIndex = 3; bad[1].volume = 0.6f;   /* Equal frame indices. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, bad, 2) == MA_INVALID_ARGS);

    bad[1].frameIndex = 2;                         /* Decreasing frame indices. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, bad, 2) == MA_INVALID_ARGS);

    bad[0].volume = -0.1f; bad[1].frameIndex = 4; bad[1].volume = 0.6f;  /* Negative volume. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, bad, 2) == MA_INVALID_ARGS);

    bad[0].volume = INFINITY;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, bad, 2) == MA_INVALID_ARGS);

    bad[0].volume = NAN;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, bad, 2) == MA_INVALID_ARGS);

    TASK_CHECK(ma_sound_set_volume_envelope(&sound, NULL, 2) == MA_INVALID_ARGS);
    TASK_CHECK(ma_sound_set_volume_envelope(NULL, pointsA, 2) == MA_INVALID_ARGS);

    /* The original curve survived. */
    TASK_CHECK(sound.volumeEnvelopePointCount == 2);
    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engine, output, 0, 10, 2) == 0);
    for (n = 0; n < 10; ++n) {
        float gain = reference_envelope_value(pointsA, 2, n);
        TASK_CHECK(fabsf(output[2*n] - input[2*n] * gain) <= TEST_TOLERANCE);
    }
    ma_sound_stop(&sound);

    /* A valid call replaces the whole curve. */
    pointsB[0].frameIndex = 1; pointsB[0].volume = 1.0f;
    pointsB[1].frameIndex = 8; pointsB[1].volume = 0.0f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, pointsB, 2) == MA_SUCCESS);
    TASK_CHECK(sound.volumeEnvelopePointCount == 2);
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&sound, 0) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engine, output, 0, 10, 2) == 0);
    for (n = 0; n < 10; ++n) {
        float gain = reference_envelope_value(pointsB, 2, n);
        TASK_CHECK(fabsf(output[2*n] - input[2*n] * gain) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}

static int test_curve_engine_allocation_callbacks(void)
{
    ma_engine_config ec = ma_engine_config_init();
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    ma_sound soundCleared;
    float input[8 * 2];
    ma_volume_envelope_point points[3];
    unsigned allocBefore;
    unsigned freeBefore;

    ec.noDevice = MA_TRUE;
    ec.channels = TEST_ENGINE_CHANNELS;
    ec.sampleRate = TEST_ENGINE_SAMPLE_RATE;
    ec.periodSizeInFrames = 0;
    ec.defaultVolumeSmoothTimeInPCMFrames = 0;
    ec.allocationCallbacks.pUserData = NULL;
    ec.allocationCallbacks.onMalloc = counted_malloc;
    ec.allocationCallbacks.onRealloc = counted_realloc;
    ec.allocationCallbacks.onFree = counted_free;

    g_alloc_count = 0;
    g_free_count = 0;
    TASK_CHECK(ma_engine_init(&ec, &engine) == MA_SUCCESS);
    make_stereo_source_f32(input, 8);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 8, &source) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    points[0].frameIndex = 0; points[0].volume = 0.4f;
    points[1].frameIndex = 3; points[1].volume = 0.8f;
    points[2].frameIndex = 7; points[2].volume = 0.1f;

    allocBefore = g_alloc_count;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, points, 3) == MA_SUCCESS);
    TASK_CHECK(g_alloc_count > allocBefore);                 /* The copy required an allocation. */

    TASK_CHECK(ma_sound_set_volume_envelope(&sound, points, 3) == MA_SUCCESS);  /* Replacement frees and reallocates. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, NULL, 0) == MA_SUCCESS);    /* Clearing frees. */
    TASK_CHECK(sound.pVolumeEnvelope == NULL);

    /* A second sound exercises the uninit free path. */
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundCleared) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundCleared, points, 3) == MA_SUCCESS);

    freeBefore = g_free_count;
    ma_sound_uninit(&soundCleared);
    TASK_CHECK(g_free_count > freeBefore);                   /* Uninit releases the envelope. */
    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);

    TASK_CHECK(g_alloc_count == g_free_count);               /* Nothing leaked through the engine callbacks. */
    return 0;
}

/************************************************************************************************************************************************************
source_clock: non-zero range, internal loop points, natural wraps, explicit seeks, pitch
************************************************************************************************************************************************************/

/* Maps a monotonically increasing source position through the configured internal loop region. */
static ma_uint64 loop_position(ma_uint64 pos, ma_uint64 loopBeg, ma_uint64 loopEnd)
{
    ma_uint64 span = loopEnd - loopBeg;
    while (pos >= loopEnd) {
        pos -= span;
    }

    return pos;
}

static int test_source_clock_range_and_loop_points(void)
{
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[20 * 2];
    float output[30 * 2];
    ma_volume_envelope_point points[4];
    const ma_uint64 rangeBeg = 2;
    const ma_uint64 rangeEnd = 14;      /* 12 frames in range. */
    const ma_uint64 loopBegRel = 3;     /* Absolute frame 5. */
    const ma_uint64 loopEndRel = 9;     /* Absolute frame 11. */
    const ma_uint32 chunks[4] = {5, 8, 7, 10};
    ma_uint32 n;
    ma_uint32 chunk;
    ma_uint32 produced = 0;

    TASK_CHECK(make_test_engine(&engine) == 0);
    make_stereo_source_f32(input, 20);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 20, &source) == MA_SUCCESS);
    TASK_CHECK(ma_data_source_set_range_in_pcm_frames(&source, rangeBeg, rangeEnd) == MA_SUCCESS);
    TASK_CHECK(ma_data_source_set_loop_point_in_pcm_frames(&source, loopBegRel, loopEndRel) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);
    ma_sound_set_looping(&sound, MA_TRUE);

    /* Deliberately place key frames inside and outside the loop region. */
    points[0].frameIndex = 0;  points[0].volume = 0.20f;
    points[1].frameIndex = 4;  points[1].volume = 0.90f;
    points[2].frameIndex = 8;  points[2].volume = 0.30f;
    points[3].frameIndex = 11; points[3].volume = 0.60f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, points, 4) == MA_SUCCESS);

    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
    for (chunk = 0; chunk < 4; ++chunk) {
        TASK_CHECK(read_engine(&engine, output, produced, chunks[chunk], 2) == 0);
        produced += chunks[chunk];
    }

    TASK_CHECK(produced == 30);
    for (n = 0; n < 30; ++n) {
        ma_uint64 rel = loop_position(n, loopBegRel, loopEndRel);
        ma_uint64 absolute = rangeBeg + rel;
        float gain = reference_envelope_value(points, 4, rel);
        TASK_CHECK(fabsf(output[2*n]   - input[2*absolute]   * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(output[2*n+1] - input[2*absolute+1] * gain) <= TEST_TOLERANCE);
    }

    /* A wrapped frame must use the gain of its loop position, not restart the curve at 0. */
    {
        ma_uint64 wrappedRel = loop_position(9, loopBegRel, loopEndRel);  /* 9 wraps back to 3. */
        float wrappedGain = reference_envelope_value(points, 4, wrappedRel);
        TASK_CHECK(wrappedRel == 3);
        TASK_CHECK(fabsf(wrappedGain - reference_envelope_value(points, 4, 3)) < 1e-7f);
        TASK_CHECK(fabsf(output[2*9] - input[2*(rangeBeg + wrappedRel)] * wrappedGain) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}

static int test_source_clock_explicit_seek_matches_fresh_sound(void)
{
    enum { FRAME_COUNT = 24, RENDER_FRAMES = 16, SEEK_POINT = 7 };
    ma_engine engineA;
    ma_engine engineB;
    ma_audio_buffer_ref sourceA;
    ma_audio_buffer_ref sourceB;
    ma_sound soundA;
    ma_sound soundB;
    static float inputA[FRAME_COUNT * 2];
    static float inputB[FRAME_COUNT * 2];
    float outA[RENDER_FRAMES * 2];
    float outB[RENDER_FRAMES * 2];
    ma_volume_envelope_point points[4];
    const ma_uint32 chunks[3] = {3, 5, 8};
    ma_uint64 cursor = 0;
    ma_uint32 n;
    float maxDiff;

    TASK_CHECK(make_test_engine(&engineA) == 0);
    TASK_CHECK(make_test_engine(&engineB) == 0);
    make_stereo_source_f32(inputA, FRAME_COUNT);
    make_stereo_source_f32(inputB, FRAME_COUNT);

    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, inputA, FRAME_COUNT, &sourceA) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, inputB, FRAME_COUNT, &sourceB) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineA, &sourceA, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundA) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineB, &sourceB, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundB) == MA_SUCCESS);

    points[0].frameIndex = 0;  points[0].volume = 0.15f;
    points[1].frameIndex = 6;  points[1].volume = 0.85f;
    points[2].frameIndex = 15; points[2].volume = 0.45f;
    points[3].frameIndex = 23; points[3].volume = 0.95f;
    TASK_CHECK(ma_sound_set_volume_envelope(&soundA, points, 4) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundB, points, 4) == MA_SUCCESS);

    /* Sound A plays, prefetches data, then jumps while running. */
    TASK_CHECK(ma_sound_start(&soundA) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engineA, outA, 0, 10, 2) == 0);
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&soundA, SEEK_POINT) == MA_SUCCESS);
    for (n = 0; n < 3; ++n) {
        TASK_CHECK(read_engine(&engineA, outA, n == 0 ? 0 : (n == 1 ? 3 : 8), chunks[n], 2) == 0);
    }

    /* Sound B is a brand new sound positioned at the same point before its first playback. */
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&soundB, SEEK_POINT) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&soundB) == MA_SUCCESS);
    for (n = 0; n < 3; ++n) {
        TASK_CHECK(read_engine(&engineB, outB, n == 0 ? 0 : (n == 1 ? 3 : 8), chunks[n], 2) == 0);
    }

    max_abs_diff(outA, outB, RENDER_FRAMES * 2, &maxDiff);
    TASK_CHECK(maxDiff <= TEST_TOLERANCE);

    /* The first frame after the jump is exactly the source frame at the seek target. */
    {
        float gain = reference_envelope_value(points, 4, SEEK_POINT);
        TASK_CHECK(fabsf(outB[0] - inputB[2*SEEK_POINT] * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(outB[1] - inputB[2*SEEK_POINT+1] * gain) <= TEST_TOLERANCE);
        /* The prefetched, pre-seek audio must be gone. */
        TASK_CHECK(fabsf(outA[0] - inputA[2*SEEK_POINT] * gain) <= TEST_TOLERANCE);
    }

    TASK_CHECK(ma_sound_get_cursor_in_pcm_frames(&soundB, &cursor) == MA_SUCCESS);
    /*
    The data source cursor runs ahead of the consumed output because remaining source frames are
    prefetched into the sound's cache; it must at least cover the 16 consumed frames and cannot pass
    the end of the source.
    */
    TASK_CHECK(cursor >= SEEK_POINT + RENDER_FRAMES);
    TASK_CHECK(cursor <= FRAME_COUNT);

    ma_sound_uninit(&soundA);
    ma_sound_uninit(&soundB);
    ma_audio_buffer_ref_uninit(&sourceA);
    ma_audio_buffer_ref_uninit(&sourceB);
    ma_engine_uninit(&engineA);
    ma_engine_uninit(&engineB);
    return 0;
}

static int test_source_clock_pitch_follows_source_frames(void)
{
    /*
    The same source material is rendered once with the envelope applied at runtime and once as an
    independently pre-weighted buffer, across several pitch values. Equal engine output proves the
    curve is evaluated in source-frame space and therefore follows playback speed changes.
    */
    static const float pitches[3] = {1.0f, 0.5f, 2.0f};
    enum { FRAME_COUNT = 16, RENDER_FRAMES = 40 };
    ma_volume_envelope_point points[3];
    float raw[FRAME_COUNT * 2];
    float weighted[FRAME_COUNT * 2];
    const ma_uint32 chunks[4] = {7, 13, 5, 15};
    ma_uint32 p;
    ma_uint32 n;

    make_stereo_source_f32(raw, FRAME_COUNT);
    points[0].frameIndex = 0;  points[0].volume = 0.10f;
    points[1].frameIndex = 7;  points[1].volume = 0.95f;
    points[2].frameIndex = 15; points[2].volume = 0.25f;
    for (n = 0; n < FRAME_COUNT; ++n) {
        float gain = reference_envelope_value(points, 3, n);
        weighted[2*n]   = raw[2*n]   * gain;
        weighted[2*n+1] = raw[2*n+1] * gain;
    }

    for (p = 0; p < 3; ++p) {
        ma_engine engineEnv;
        ma_engine engineRef;
        ma_audio_buffer_ref srcEnv;
        ma_audio_buffer_ref srcRef;
        ma_sound soundEnv;
        ma_sound soundRef;
        float outEnv[RENDER_FRAMES * 2];
        float outRef[RENDER_FRAMES * 2];
        ma_uint32 produced = 0;
        ma_uint32 chunk;
        float maxDiff;

        TASK_CHECK(make_test_engine(&engineEnv) == 0);
        TASK_CHECK(make_test_engine(&engineRef) == 0);
        TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, raw, FRAME_COUNT, &srcEnv) == MA_SUCCESS);
        TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, weighted, FRAME_COUNT, &srcRef) == MA_SUCCESS);
        /* Pitching stays enabled, spatialization off. */
        TASK_CHECK(ma_sound_init_from_data_source(&engineEnv, &srcEnv, MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &soundEnv) == MA_SUCCESS);
        TASK_CHECK(ma_sound_init_from_data_source(&engineRef, &srcRef, MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &soundRef) == MA_SUCCESS);
        ma_sound_set_looping(&soundEnv, MA_TRUE);
        ma_sound_set_looping(&soundRef, MA_TRUE);
        ma_sound_set_pitch(&soundEnv, pitches[p]);
        ma_sound_set_pitch(&soundRef, pitches[p]);
        TASK_CHECK(ma_sound_set_volume_envelope(&soundEnv, points, 3) == MA_SUCCESS);

        TASK_CHECK(ma_sound_start(&soundEnv) == MA_SUCCESS);
        TASK_CHECK(ma_sound_start(&soundRef) == MA_SUCCESS);
        for (chunk = 0; chunk < 4; ++chunk) {
            TASK_CHECK(read_engine(&engineEnv, outEnv, produced, chunks[chunk], 2) == 0);
            TASK_CHECK(read_engine(&engineRef, outRef, produced, chunks[chunk], 2) == 0);
            produced += chunks[chunk];
        }

        max_abs_diff(outEnv, outRef, RENDER_FRAMES * 2, &maxDiff);
        TASK_CHECK(maxDiff <= TEST_TOLERANCE);

        /* Asymmetric stereo survives the resampler unchanged in structure (the very first output frame is the resampler's zeroed start-up cache). */
        TASK_CHECK(fabsf(outEnv[2]) > 0.0f && fabsf(outEnv[3]) > 0.0f);
        TASK_CHECK(fabsf(outEnv[2] - outEnv[3]) > 1e-6f);

        ma_sound_uninit(&soundEnv);
        ma_sound_uninit(&soundRef);
        ma_audio_buffer_ref_uninit(&srcEnv);
        ma_audio_buffer_ref_uninit(&srcRef);
        ma_engine_uninit(&engineEnv);
        ma_engine_uninit(&engineRef);
    }

    return 0;
}

static int test_source_clock_seek_resets_pitch_history(void)
{
    /*
    With pitch active the resampler carries cross-frame filter history. An explicit seek on an
    enveloped sound must clear that history (and the prefetched cache), so a running sound after a
    jump matches a brand new sound positioned at the same point - while natural loop wraps, which do
    not seek, keep their history.
    */
    enum { FRAME_COUNT = 24, RENDER_FRAMES = 16, SEEK_POINT = 7, PREROLL = 10 };
    ma_engine engineA;
    ma_engine engineB;
    ma_audio_buffer_ref sourceA;
    ma_audio_buffer_ref sourceB;
    ma_sound soundA;
    ma_sound soundB;
    static float inputA[FRAME_COUNT * 2];
    static float inputB[FRAME_COUNT * 2];
    float junk[PREROLL * 2];
    float outA[RENDER_FRAMES * 2];
    float outB[RENDER_FRAMES * 2];
    ma_volume_envelope_point points[4];
    ma_uint64 framesRead = 0;
    float maxDiff;

    TASK_CHECK(make_test_engine(&engineA) == 0);
    TASK_CHECK(make_test_engine(&engineB) == 0);
    make_stereo_source_f32(inputA, FRAME_COUNT);
    make_stereo_source_f32(inputB, FRAME_COUNT);

    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, inputA, FRAME_COUNT, &sourceA) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, inputB, FRAME_COUNT, &sourceB) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineA, &sourceA, MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &soundA) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineB, &sourceB, MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &soundB) == MA_SUCCESS);

    points[0].frameIndex = 0;  points[0].volume = 0.15f;
    points[1].frameIndex = 6;  points[1].volume = 0.85f;
    points[2].frameIndex = 15; points[2].volume = 0.45f;
    points[3].frameIndex = 23; points[3].volume = 0.95f;
    TASK_CHECK(ma_sound_set_volume_envelope(&soundA, points, 4) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundB, points, 4) == MA_SUCCESS);

    ma_sound_set_pitch(&soundA, 1.7f);
    ma_sound_set_pitch(&soundB, 1.7f);

    /* Sound A builds up resampler history and prefetched audio, then jumps while running. */
    TASK_CHECK(ma_sound_start(&soundA) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&engineA, junk, PREROLL, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == PREROLL);
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&soundA, SEEK_POINT) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&engineA, outA, RENDER_FRAMES, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == RENDER_FRAMES);

    /* Sound B is a fresh sound that has never played, positioned at the same source frame. */
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&soundB, SEEK_POINT) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&soundB) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&engineB, outB, RENDER_FRAMES, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == RENDER_FRAMES);

    max_abs_diff(outA, outB, RENDER_FRAMES * 2, &maxDiff);
    TASK_CHECK(maxDiff <= TEST_TOLERANCE);

    ma_sound_uninit(&soundA);
    ma_sound_uninit(&soundB);
    ma_audio_buffer_ref_uninit(&sourceA);
    ma_audio_buffer_ref_uninit(&sourceB);
    ma_engine_uninit(&engineA);
    ma_engine_uninit(&engineB);
    return 0;
}

/************************************************************************************************************************************************************
render_paths: f32 and s16 conversion paths, mono expansion, short reads, pre-weighted equality
************************************************************************************************************************************************************/

static int test_render_paths_f32_stereo_vs_preweighted(void)
{
    enum { FRAME_COUNT = 18, RENDER_FRAMES = 24 };
    ma_engine engineEnv;
    ma_engine engineRef;
    ma_audio_buffer_ref srcEnv;
    ma_audio_buffer_ref srcRef;
    ma_sound soundEnv;
    ma_sound soundRef;
    float raw[FRAME_COUNT * 2];
    float weighted[FRAME_COUNT * 2];
    float outEnv[RENDER_FRAMES * 2];
    float outRef[RENDER_FRAMES * 2];
    ma_volume_envelope_point points[3];
    const ma_uint32 chunks[3] = {9, 4, 11};
    ma_uint32 produced = 0;
    ma_uint32 n;
    ma_uint32 chunk;
    float maxDiff;

    TASK_CHECK(make_test_engine(&engineEnv) == 0);
    TASK_CHECK(make_test_engine(&engineRef) == 0);
    make_stereo_source_f32(raw, FRAME_COUNT);
    points[0].frameIndex = 1;  points[0].volume = 0.30f;
    points[1].frameIndex = 9;  points[1].volume = 0.80f;
    points[2].frameIndex = 17; points[2].volume = 0.10f;
    for (n = 0; n < FRAME_COUNT; ++n) {
        float gain = reference_envelope_value(points, 3, n);
        weighted[2*n]   = raw[2*n]   * gain;
        weighted[2*n+1] = raw[2*n+1] * gain;
    }

    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, raw, FRAME_COUNT, &srcEnv) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, weighted, FRAME_COUNT, &srcRef) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineEnv, &srcEnv, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineRef, &srcRef, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundRef) == MA_SUCCESS);
    ma_sound_set_looping(&soundEnv, MA_TRUE);
    ma_sound_set_looping(&soundRef, MA_TRUE);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundEnv, points, 3) == MA_SUCCESS);

    TASK_CHECK(ma_sound_start(&soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&soundRef) == MA_SUCCESS);
    for (chunk = 0; chunk < 3; ++chunk) {
        TASK_CHECK(read_engine(&engineEnv, outEnv, produced, chunks[chunk], 2) == 0);
        TASK_CHECK(read_engine(&engineRef, outRef, produced, chunks[chunk], 2) == 0);
        produced += chunks[chunk];
    }

    max_abs_diff(outEnv, outRef, RENDER_FRAMES * 2, &maxDiff);
    TASK_CHECK(maxDiff <= TEST_TOLERANCE);

    /* Direct source-clock check including the wrapped region. */
    for (n = 0; n < RENDER_FRAMES; ++n) {
        ma_uint64 rel = n % FRAME_COUNT;
        float gain = reference_envelope_value(points, 3, rel);
        TASK_CHECK(fabsf(outEnv[2*n]   - raw[2*rel]   * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(outEnv[2*n+1] - raw[2*rel+1] * gain) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&soundEnv);
    ma_sound_uninit(&soundRef);
    ma_audio_buffer_ref_uninit(&srcEnv);
    ma_audio_buffer_ref_uninit(&srcRef);
    ma_engine_uninit(&engineEnv);
    ma_engine_uninit(&engineRef);
    return 0;
}

static int test_render_paths_s16_conversion(void)
{
    enum { FRAME_COUNT = 12, RENDER_FRAMES = 12 };
    ma_engine engineEnv;
    ma_engine engineRef;
    ma_audio_buffer_ref srcEnv;
    ma_audio_buffer_ref srcRef;
    ma_sound soundEnv;
    ma_sound soundRef;
    ma_int16 rawS16[FRAME_COUNT * 2];
    float weightedF32[FRAME_COUNT * 2];
    float outEnv[RENDER_FRAMES * 2];
    float outRef[RENDER_FRAMES * 2];
    ma_volume_envelope_point points[3];
    ma_uint32 n;
    float maxDiff;

    TASK_CHECK(make_test_engine(&engineEnv) == 0);
    TASK_CHECK(make_test_engine(&engineRef) == 0);
    make_stereo_source_s16(rawS16, FRAME_COUNT);
    points[0].frameIndex = 0; points[0].volume = 0.25f;
    points[1].frameIndex = 5; points[1].volume = 0.75f;
    points[2].frameIndex = 11; points[2].volume = 0.50f;

    /* Independent pre-weighting after applying miniaudio's exact s16->f32 scaling (x/32768). */
    for (n = 0; n < FRAME_COUNT * 2; ++n) {
        ma_uint32 frame = n / 2;
        float gain = reference_envelope_value(points, 3, frame);
        weightedF32[n] = ((float)rawS16[n] / 32768.0f) * gain;
    }

    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_s16, 2, rawS16, FRAME_COUNT, &srcEnv) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, weightedF32, FRAME_COUNT, &srcRef) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineEnv, &srcEnv, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineRef, &srcRef, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundRef) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundEnv, points, 3) == MA_SUCCESS);

    TASK_CHECK(ma_sound_start(&soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&soundRef) == MA_SUCCESS);
    /* Unequal chunks exercise the s16 conversion loop's partial reads. */
    TASK_CHECK(read_engine(&engineEnv, outEnv, 0, 5, 2) == 0);
    TASK_CHECK(read_engine(&engineRef, outRef, 0, 5, 2) == 0);
    TASK_CHECK(read_engine(&engineEnv, outEnv, 5, 7, 2) == 0);
    TASK_CHECK(read_engine(&engineRef, outRef, 5, 7, 2) == 0);

    max_abs_diff(outEnv, outRef, RENDER_FRAMES * 2, &maxDiff);
    TASK_CHECK(maxDiff <= TEST_TOLERANCE);

    for (n = 0; n < FRAME_COUNT; ++n) {
        float gain = reference_envelope_value(points, 3, n);
        TASK_CHECK(fabsf(outEnv[2*n]   - ((float)rawS16[2*n]   / 32768.0f) * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(outEnv[2*n+1] - ((float)rawS16[2*n+1] / 32768.0f) * gain) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&soundEnv);
    ma_sound_uninit(&soundRef);
    ma_audio_buffer_ref_uninit(&srcEnv);
    ma_audio_buffer_ref_uninit(&srcRef);
    ma_engine_uninit(&engineEnv);
    ma_engine_uninit(&engineRef);
    return 0;
}

static int test_render_paths_mono_expansion(void)
{
    enum { FRAME_COUNT = 10, RENDER_FRAMES = 10 };
    ma_engine engineEnv;
    ma_engine engineRef;
    ma_audio_buffer_ref srcEnv;
    ma_audio_buffer_ref srcRef;
    ma_sound soundEnv;
    ma_sound soundRef;
    float raw[FRAME_COUNT];
    float weighted[FRAME_COUNT];
    float outEnv[RENDER_FRAMES * 2];
    float outRef[RENDER_FRAMES * 2];
    ma_volume_envelope_point points[2];
    ma_uint32 n;
    float maxDiff;

    TASK_CHECK(make_test_engine(&engineEnv) == 0);
    TASK_CHECK(make_test_engine(&engineRef) == 0);
    make_mono_source_f32(raw, FRAME_COUNT);
    points[0].frameIndex = 0; points[0].volume = 0.40f;
    points[1].frameIndex = 9; points[1].volume = 0.90f;
    for (n = 0; n < FRAME_COUNT; ++n) {
        weighted[n] = raw[n] * reference_envelope_value(points, 2, n);
    }

    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 1, raw, FRAME_COUNT, &srcEnv) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 1, weighted, FRAME_COUNT, &srcRef) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineEnv, &srcEnv, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engineRef, &srcRef, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &soundRef) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&soundEnv, points, 2) == MA_SUCCESS);

    TASK_CHECK(ma_sound_start(&soundEnv) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&soundRef) == MA_SUCCESS);
    TASK_CHECK(read_engine(&engineEnv, outEnv, 0, 4, 2) == 0);
    TASK_CHECK(read_engine(&engineRef, outRef, 0, 4, 2) == 0);
    TASK_CHECK(read_engine(&engineEnv, outEnv, 4, 6, 2) == 0);
    TASK_CHECK(read_engine(&engineRef, outRef, 4, 6, 2) == 0);

    max_abs_diff(outEnv, outRef, RENDER_FRAMES * 2, &maxDiff);
    TASK_CHECK(maxDiff <= TEST_TOLERANCE);

    /* Mono is expanded onto both engine channels with the same source-bound gain. */
    for (n = 0; n < FRAME_COUNT; ++n) {
        float gain = reference_envelope_value(points, 2, n);
        TASK_CHECK(fabsf(outEnv[2*n]   - raw[n] * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(outEnv[2*n+1] - raw[n] * gain) <= TEST_TOLERANCE);
    }

    ma_sound_uninit(&soundEnv);
    ma_sound_uninit(&soundRef);
    ma_audio_buffer_ref_uninit(&srcEnv);
    ma_audio_buffer_ref_uninit(&srcRef);
    ma_engine_uninit(&engineEnv);
    ma_engine_uninit(&engineRef);
    return 0;
}

static int test_render_paths_short_read_at_range_end(void)
{
    enum { FRAME_COUNT = 16, RANGE_BEG = 2, RANGE_END = 8, RENDER_CAP = 20 };
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[FRAME_COUNT * 2];
    float output[RENDER_CAP * 2];
    ma_volume_envelope_point points[3];
    ma_uint64 framesRead = 0;
    ma_uint32 n;

    TASK_CHECK(make_test_engine(&engine) == 0);
    make_stereo_source_f32(input, FRAME_COUNT);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, FRAME_COUNT, &source) == MA_SUCCESS);
    TASK_CHECK(ma_data_source_set_range_in_pcm_frames(&source, RANGE_BEG, RANGE_END) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    points[0].frameIndex = 0; points[0].volume = 0.20f;
    points[1].frameIndex = 3; points[1].volume = 0.70f;
    points[2].frameIndex = 5; points[2].volume = 0.40f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, points, 3) == MA_SUCCESS);

    TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);

    /*
    First chunk consumes part of the range. The oversized second read exhausts the remaining two
    in-range frames (a short read at the source); the engine still fulfills the full request by
    zero-filling the tail and marks the sound at the end.
    */
    TASK_CHECK(read_engine(&engine, output, 0, 4, 2) == 0);
    TASK_CHECK(ma_engine_read_pcm_frames(&engine, output + 4 * 2, RENDER_CAP - 4, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == RENDER_CAP - 4);
    TASK_CHECK(ma_sound_at_end(&sound) == MA_TRUE);

    /* The six in-range frames carry the correct source-bound gains. */
    for (n = 0; n < 6; ++n) {
        ma_uint64 absolute = RANGE_BEG + n;
        float gain = reference_envelope_value(points, 3, n);
        TASK_CHECK(fabsf(output[2*n]   - input[2*absolute]   * gain) <= TEST_TOLERANCE);
        TASK_CHECK(fabsf(output[2*n+1] - input[2*absolute+1] * gain) <= TEST_TOLERANCE);
    }

    /* Everything past the range end is silence, including further reads. */
    for (n = 6; n < RENDER_CAP; ++n) {
        TASK_CHECK(output[2*n] == 0.0f && output[2*n+1] == 0.0f);
    }

    TASK_CHECK(ma_engine_read_pcm_frames(&engine, output, 4, &framesRead) == MA_SUCCESS);
    TASK_CHECK(framesRead == 4);
    for (n = 0; n < 8; ++n) {
        TASK_CHECK(output[n] == 0.0f);
    }

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}

const struct task_case task_cases[] = {
    {"curve",        "copy_and_interpolate",                 test_curve_copy_and_interpolate},
    {"curve",        "single_point_hold_and_clear",          test_curve_single_point_hold_and_clear},
    {"curve",        "replace_and_invalid_args",             test_curve_replace_and_invalid_args},
    {"curve",        "engine_allocation_callbacks",          test_curve_engine_allocation_callbacks},

    {"source_clock", "range_and_loop_points",                test_source_clock_range_and_loop_points},
    {"source_clock", "explicit_seek_matches_fresh_sound",    test_source_clock_explicit_seek_matches_fresh_sound},
    {"source_clock", "seek_resets_pitch_history",            test_source_clock_seek_resets_pitch_history},
    {"source_clock", "pitch_follows_source_frames",          test_source_clock_pitch_follows_source_frames},

    {"render_paths", "f32_stereo_vs_preweighted",            test_render_paths_f32_stereo_vs_preweighted},
    {"render_paths", "s16_conversion",                       test_render_paths_s16_conversion},
    {"render_paths", "mono_expansion",                       test_render_paths_mono_expansion},
    {"render_paths", "short_read_at_range_end",              test_render_paths_short_read_at_range_end},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
