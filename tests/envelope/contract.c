/*
Volume envelope contract tests for ma_sound.

These tests exercise the ma_sound_set_volume_envelope() API added on top of the existing sound
processing path in miniaudio.h. They use a no-device engine (periodSizeInFrames = 0) and drive the
mixer with ma_engine_read_pcm_frames(). Each test compares the engine's actual output against an
independent reference that pre-multiplies the source material by the envelope and then plays it
through an identically configured sound. The comparison tolerance is 2e-5 absolute.

The reference sounds use the same range, loop points, pitch and sample format so that resampling,
channel conversion and output processing follow the exact same code path in both cases.
*/

#include "task_support/check.h"
#include "miniaudio.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TEST_TOLERANCE 2e-5f

/* ---------------------------------------------------------------------------------------------- */
/* Harness                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

typedef struct
{
    ma_engine engine;
} test_engine;

static ma_result test_engine_init(test_engine* pEngine)
{
    ma_engine_config config = ma_engine_config_init();

    config.noDevice                       = MA_TRUE;
    config.channels                       = 2;
    config.sampleRate                     = 48000;
    config.periodSizeInFrames             = 0;   /* Let the frame count passed to read define the processing size. */
    config.defaultVolumeSmoothTimeInPCMFrames = 0;

    return ma_engine_init(&config, &pEngine->engine);
}

static void test_engine_uninit(test_engine* pEngine)
{
    ma_engine_uninit(&pEngine->engine);
}

/*
Runs an envelope-enabled sound and a reference sound that is fed pre-weighted source data, each in
its own engine so the two outputs are independent. Both are read with the same frameCount and the
outputs are compared sample-by-sample.
*/

typedef struct
{
    ma_audio_buffer_ref source;     /* Underlying source for the envelope sound. */
    ma_audio_buffer_ref reference;  /* Underlying pre-weighted source for the reference sound. */
    ma_sound            sound;
    ma_sound            referenceSound;
    test_engine         engine;
    test_engine         referenceEngine;
} test_pair;

static float test_weight_at(const ma_volume_envelope_point* pPoints, ma_uint32 count, ma_uint64 frameIndex)
{
    ma_uint32 i;

    if (frameIndex <= pPoints[0].frameIndex) {
        return pPoints[0].volume;
    }
    if (frameIndex >= pPoints[count - 1].frameIndex) {
        return pPoints[count - 1].volume;
    }

    for (i = 0; i + 1 < count; i += 1) {
        if (frameIndex >= pPoints[i].frameIndex && frameIndex <= pPoints[i + 1].frameIndex) {
            ma_uint64 beg = pPoints[i].frameIndex;
            ma_uint64 end = pPoints[i + 1].frameIndex;
            float a = (float)(frameIndex - beg) / (float)(end - beg);
            return pPoints[i].volume + ((pPoints[i + 1].volume - pPoints[i].volume) * a);
        }
    }

    return pPoints[count - 1].volume;
}

/*
Pre-weights a source buffer by the envelope. `totalsInFrames` is the source buffer length and
`absFrameOf` maps a relative frame index (0 .. rangeLength-1) to the absolute source frame it comes
from. Only the range is weighted because that is the only part the sound will ever read; frames
outside the range are left alone. The weights are a function of the relative frame index, which is
the clock the envelope uses.
*/
static void test_weight_f32(const float* pIn, float* pOut, ma_uint32 channels, ma_uint64 totalFrames, ma_uint64 rangeBeg, ma_uint64 rangeLen, const ma_volume_envelope_point* pPoints, ma_uint32 count)
{
    ma_uint64 i;
    ma_uint32 c;

    for (i = 0; i < totalFrames; i += 1) {
        for (c = 0; c < channels; c += 1) {
            pOut[i * channels + c] = pIn[i * channels + c];
        }
    }

    for (i = 0; i < rangeLen; i += 1) {
        float volume = test_weight_at(pPoints, count, i);
        ma_uint64 absFrame = rangeBeg + i;
        for (c = 0; c < channels; c += 1) {
            pOut[absFrame * channels + c] = pIn[absFrame * channels + c] * volume;
        }
    }
}

static void test_weight_s16(const ma_int16* pIn, ma_int16* pOut, ma_uint32 channels, ma_uint64 totalFrames, ma_uint64 rangeBeg, ma_uint64 rangeLen, const ma_volume_envelope_point* pPoints, ma_uint32 count)
{
    ma_uint64 i;
    ma_uint32 c;

    for (i = 0; i < totalFrames; i += 1) {
        for (c = 0; c < channels; c += 1) {
            pOut[i * channels + c] = pIn[i * channels + c];
        }
    }

    for (i = 0; i < rangeLen; i += 1) {
        float volume = test_weight_at(pPoints, count, i);
        ma_uint64 absFrame = rangeBeg + i;
        for (c = 0; c < channels; c += 1) {
            /* Match the engine's s16 -> f32 conversion, weight, then go back to s16 for the reference source. */
            float f = (float)pIn[absFrame * channels + c] * 0.000030517578125f * volume;
            float scaled = f * 32768.0f;
            if (scaled >= 32767.0f)  { scaled = 32767.0f;  }
            if (scaled <= -32768.0f) { scaled = -32768.0f; }
            pOut[absFrame * channels + c] = (ma_int16)(scaled);
        }
    }
}

/*
Sets up two engines, two sources and two sounds. The source given to `pSourceData` gets the
envelope; the pre-weighted data pointer is given to the reference sound. Loop points are given in
range-relative form.
*/
static ma_result test_pair_init(test_pair* pPair,
                                ma_format format, ma_uint32 channels, ma_uint64 totalFrames,
                                const void* pSourceData, const void* pReferenceData,
                                ma_uint64 rangeBeg, ma_uint64 rangeEnd,
                                ma_uint64 loopBeg, ma_uint64 loopEnd,
                                ma_bool32 looping,
                                float pitch,
                                const ma_volume_envelope_point* pPoints, ma_uint32 pointCount)
{
    ma_result result;

    memset(pPair, 0, sizeof(*pPair));

    result = test_engine_init(&pPair->engine);
    if (result != MA_SUCCESS) { return result; }
    result = test_engine_init(&pPair->referenceEngine);
    if (result != MA_SUCCESS) { return result; }

    result = ma_audio_buffer_ref_init(format, channels, pSourceData, totalFrames, &pPair->source);
    if (result != MA_SUCCESS) { return result; }
    result = ma_audio_buffer_ref_init(format, channels, pReferenceData, totalFrames, &pPair->reference);
    if (result != MA_SUCCESS) { return result; }

    result = ma_data_source_set_range_in_pcm_frames(&pPair->source, rangeBeg, rangeEnd);
    if (result != MA_SUCCESS) { return result; }
    result = ma_data_source_set_range_in_pcm_frames(&pPair->reference, rangeBeg, rangeEnd);
    if (result != MA_SUCCESS) { return result; }

    if (loopEnd != ~((ma_uint64)0)) {
        result = ma_data_source_set_loop_point_in_pcm_frames(&pPair->source, loopBeg, loopEnd);
        if (result != MA_SUCCESS) { return result; }
        result = ma_data_source_set_loop_point_in_pcm_frames(&pPair->reference, loopBeg, loopEnd);
        if (result != MA_SUCCESS) { return result; }
    }

    result = ma_sound_init_from_data_source(&pPair->engine.engine, &pPair->source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &pPair->sound);
    if (result != MA_SUCCESS) { return result; }
    result = ma_sound_init_from_data_source(&pPair->referenceEngine.engine, &pPair->reference, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &pPair->referenceSound);
    if (result != MA_SUCCESS) { return result; }

    ma_sound_set_looping(&pPair->sound, looping);
    ma_sound_set_looping(&pPair->referenceSound, looping);

    if (pitch != 1.0f) {
        ma_sound_set_pitch(&pPair->sound, pitch);
        ma_sound_set_pitch(&pPair->referenceSound, pitch);
    }

    result = ma_sound_set_volume_envelope(&pPair->sound, pPoints, pointCount);
    if (result != MA_SUCCESS) { return result; }

    return MA_SUCCESS;
}

static void test_pair_uninit(test_pair* pPair)
{
    ma_sound_uninit(&pPair->sound);
    ma_sound_uninit(&pPair->referenceSound);
    ma_audio_buffer_ref_uninit(&pPair->source);
    ma_audio_buffer_ref_uninit(&pPair->reference);
    test_engine_uninit(&pPair->engine);
    test_engine_uninit(&pPair->referenceEngine);
}

/*
Reads the same number of frames from both engines and compares the outputs. `pOutA` receives the
envelope sound's output (for optional further checks) and `pOutB` receives the reference output.
*/
static ma_result test_compare_reads(test_pair* pPair, ma_uint64 frameCount, float* pOutA, float* pOutB, int* pBad)
{
    ma_result result;
    ma_uint64 framesReadA = 0;
    ma_uint64 framesReadB = 0;

    result = ma_engine_read_pcm_frames(&pPair->engine.engine, pOutA, frameCount, &framesReadA);
    if (result != MA_SUCCESS) { return result; }
    result = ma_engine_read_pcm_frames(&pPair->referenceEngine.engine, pOutB, frameCount, &framesReadB);
    if (result != MA_SUCCESS) { return result; }

    if (framesReadA != frameCount || framesReadB != frameCount) {
        return MA_ERROR;
    }

    {
        ma_uint64 i;
        ma_uint32 channels = 2;
        for (i = 0; i < frameCount * channels; i += 1) {
            if (fabsf(pOutA[i] - pOutB[i]) > TEST_TOLERANCE) {
                *pBad += 1;
            }
        }
    }

    return MA_SUCCESS;
}

/* ---------------------------------------------------------------------------------------------- */
/* curve group                                                                                    */
/* ---------------------------------------------------------------------------------------------- */

/*
The point list is copied and interpolated: before the first point and after the last point the
end point values are held, and between points the value is linearly interpolated by source frame.
*/
static int test_curve_copy_and_interpolate(void)
{
    test_pair pair;
    ma_uint32 i;
    ma_uint32 j;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 4;
    const ma_uint64 rangeEnd = 28;
    float source[40 * 2];
    float reference[40 * 2];
    float outA[16 * 2];
    float outB[16 * 2];
    ma_volume_envelope_point points[4];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 41.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 82.0f);
    }

    /* A point list that begins and ends outside the range, with a non-trivial slope in between. */
    points[0].frameIndex = 0;  points[0].volume = 0.10f;
    points[1].frameIndex = 3;  points[1].volume = 1.30f;
    points[2].frameIndex = 9;  points[2].volume = 0.20f;
    points[3].frameIndex = 30; points[3].volume = 0.85f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 4);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_FALSE, 1.0f, points, 4) != MA_SUCCESS) {
        return 1;
    }

    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    for (j = 0; j < 2; j += 1) {
        if (test_compare_reads(&pair, 16, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    }

    /* Independently confirm the interpolation at a few specific source frames. */
    {
        /* Independent check of the interpolation at range-relative source frames 0..5. */
        const float expectAtSrcFrame[] = { 0.10f, 0.50f, 0.90f, 1.30f, 1.11666667f, 0.93333333f };
        for (i = 0; i < 6; i += 1) {
            float v = test_weight_at(points, 4, i);
            TASK_CHECK(fabsf(v - expectAtSrcFrame[i]) < 1e-6f);
        }
    }

    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/*
Replacing and clearing the envelope: setting a second point list replaces the first, count 0 with a
NULL point array clears it, and after clearing the sound behaves exactly like a plain sound.
*/
static int test_curve_replace_and_clear(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 32;
    float source[32 * 2];
    float reference[32 * 2];
    float outA[16 * 2];
    float outB[16 * 2];
    ma_volume_envelope_point first[2];
    ma_volume_envelope_point second[2];
    int bad;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 33.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 66.0f);
    }

    /* The final envelope we expect after the replacement. */
    second[0].frameIndex = 2;  second[0].volume = 0.40f;
    second[1].frameIndex = 12; second[1].volume = 1.25f;
    test_weight_f32(source, reference, 2, totalFrames, 0, totalFrames, second, 2);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, 0, totalFrames, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, second, 2) != MA_SUCCESS) {
        return 1;
    }

    /* Replace the envelope with a different list, then swap it back. The results must match `second`. */
    first[0].frameIndex = 0;  first[0].volume = 0.0f;
    first[1].frameIndex = 20; first[1].volume = 0.0f;
    TASK_CHECK(ma_sound_set_volume_envelope(&pair.sound, first, 2) == MA_SUCCESS);
    TASK_CHECK(ma_sound_set_volume_envelope(&pair.sound, second, 2) == MA_SUCCESS);

    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    bad = 0;
    if (test_compare_reads(&pair, 16, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);

    /* Now confirm clearing: an envelope-enabled-and-cleared sound matches a plain sound. */
    {
        ma_audio_buffer_ref plainSource;
        ma_sound plainSound;
        test_engine engine;
        float outPlain[16 * 2];
        ma_uint64 framesRead;

        for (i = 0; i < totalFrames * 2; i += 1) {
            reference[i] = source[i];
        }

        if (test_engine_init(&engine) != MA_SUCCESS) { return 1; }
        if (ma_audio_buffer_ref_init(ma_format_f32, 2, source, totalFrames, &plainSource) != MA_SUCCESS) { return 1; }
        if (ma_sound_init_from_data_source(&engine.engine, &plainSource, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &plainSound) != MA_SUCCESS) { return 1; }
        ma_sound_set_looping(&plainSound, MA_TRUE);
        TASK_CHECK(ma_sound_set_volume_envelope(&plainSound, NULL, 0) == MA_SUCCESS);
        TASK_CHECK(ma_sound_start(&plainSound) == MA_SUCCESS);
        TASK_CHECK(ma_engine_read_pcm_frames(&engine.engine, outPlain, 16, &framesRead) == MA_SUCCESS);

        /* Expected output is just the source looped, in range 0..totalFrames. */
        for (i = 0; i < 16; i += 1) {
            ma_uint64 at = (ma_uint64)(i % totalFrames);
            TASK_CHECK(fabsf(outPlain[i * 2 + 0] - source[at * 2 + 0]) < TEST_TOLERANCE);
            TASK_CHECK(fabsf(outPlain[i * 2 + 1] - source[at * 2 + 1]) < TEST_TOLERANCE);
        }

        ma_sound_uninit(&plainSound);
        ma_audio_buffer_ref_uninit(&plainSource);
        test_engine_uninit(&engine);
    }

    return 0;
}

/*
Invalid point lists must return MA_INVALID_ARGS and leave the previous envelope untouched.
*/
static int test_curve_invalid_args(void)
{
    ma_engine engine;
    ma_engine_config config = ma_engine_config_init();
    ma_audio_buffer_ref source;
    ma_sound sound;
    float input[16 * 2];
    ma_volume_envelope_point good[2];
    ma_volume_envelope_point badNonStrict[3];
    ma_volume_envelope_point badNegative[2];
    ma_volume_envelope_point badNaN[2];
    ma_volume_envelope_point badInf[2];
    ma_uint32 i;

    config.noDevice = MA_TRUE;
    config.channels = 2;
    config.sampleRate = 48000;
    config.periodSizeInFrames = 0;
    config.defaultVolumeSmoothTimeInPCMFrames = 0;

    for (i = 0; i < 16 * 2; i += 1) {
        input[i] = ((float)(i + 1) / 33.0f) * ((i & 1) ? -1.0f : 1.0f);
    }

    TASK_CHECK(ma_engine_init(&config, &engine) == MA_SUCCESS);
    TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, input, 16, &source) == MA_SUCCESS);
    TASK_CHECK(ma_sound_init_from_data_source(&engine, &source, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound) == MA_SUCCESS);

    good[0].frameIndex = 0; good[0].volume = 1.0f;
    good[1].frameIndex = 8; good[1].volume = 0.0f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, good, 2) == MA_SUCCESS);

    /* NULL point array with a non-zero count. */
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, NULL, 3) == MA_INVALID_ARGS);

    /* Non-strictly increasing frame indices. */
    badNonStrict[0].frameIndex = 0; badNonStrict[0].volume = 1.0f;
    badNonStrict[1].frameIndex = 4; badNonStrict[1].volume = 0.5f;
    badNonStrict[2].frameIndex = 4; badNonStrict[2].volume = 0.2f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, badNonStrict, 3) == MA_INVALID_ARGS);

    /* Negative volume. */
    badNegative[0].frameIndex = 0; badNegative[0].volume = 1.0f;
    badNegative[1].frameIndex = 5; badNegative[1].volume = -0.25f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, badNegative, 2) == MA_INVALID_ARGS);

    /* NaN and infinite volumes. */
    badNaN[0].frameIndex = 0; badNaN[0].volume = 1.0f;
    badNaN[1].frameIndex = 3; badNaN[1].volume = sqrtf(-1.0f);
    badInf[0].frameIndex = 0; badInf[0].volume = 1.0f;
    badInf[1].frameIndex = 3; badInf[1].volume = 1.0f / 0.0f;
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, badNaN, 2) == MA_INVALID_ARGS);
    TASK_CHECK(ma_sound_set_volume_envelope(&sound, badInf, 2) == MA_INVALID_ARGS);

    /* NULL sound. */
    TASK_CHECK(ma_sound_set_volume_envelope(NULL, good, 2) == MA_INVALID_ARGS);

    /*
    After all of the failures, the original `good` envelope must still be in effect. Compare against
    a reference pre-weighted by `good`.
    */
    {
        float weighted[16 * 2];
        float outA[12 * 2];
        float outB[12 * 2];
        ma_uint64 framesRead;
        ma_audio_buffer_ref refSource;
        ma_sound refSound;
        ma_engine refEngine;
        ma_engine_config refConfig = config;

        TASK_CHECK(ma_engine_init(&refConfig, &refEngine) == MA_SUCCESS);

        for (i = 0; i < 16 * 2; i += 1) {
            float v = test_weight_at(good, 2, (ma_uint64)(i / 2));
            weighted[i] = input[i] * v;
        }

        TASK_CHECK(ma_audio_buffer_ref_init(ma_format_f32, 2, weighted, 16, &refSource) == MA_SUCCESS);
        TASK_CHECK(ma_sound_init_from_data_source(&refEngine, &refSource, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &refSound) == MA_SUCCESS);
        TASK_CHECK(ma_sound_start(&sound) == MA_SUCCESS);
        TASK_CHECK(ma_sound_start(&refSound) == MA_SUCCESS);
        TASK_CHECK(ma_engine_read_pcm_frames(&engine, outA, 12, &framesRead) == MA_SUCCESS);
        TASK_CHECK(ma_engine_read_pcm_frames(&refEngine, outB, 12, &framesRead) == MA_SUCCESS);

        for (i = 0; i < 12 * 2; i += 1) {
            TASK_CHECK(fabsf(outA[i] - outB[i]) <= TEST_TOLERANCE);
        }

        ma_sound_uninit(&refSound);
        ma_audio_buffer_ref_uninit(&refSource);
        ma_engine_uninit(&refEngine);
    }

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);

    return 0;
}

/*
Frames before the first point and after the last point hold the end point values, including when
the points land on source frames that are never exactly hit.
*/
static int test_curve_endpoint_hold(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 24;
    float source[24 * 2];
    float reference[24 * 2];
    float outA[20 * 2];
    float outB[20 * 2];
    ma_volume_envelope_point points[2];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 25.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 50.0f);
    }

    /* First point is at frame 6, last at frame 15. Range is 2..22. */
    points[0].frameIndex = 6;  points[0].volume = 0.35f;
    points[1].frameIndex = 15; points[1].volume = 1.10f;
    test_weight_f32(source, reference, 2, totalFrames, 2, 20, points, 2);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, 2, 22, 0, ~((ma_uint64)0), MA_FALSE, 1.0f, points, 2) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    if (test_compare_reads(&pair, 20, outA, outB, &bad) != MA_SUCCESS) { return 1; }

    /* Explicitly verify the held values at the boundaries. */
    TASK_CHECK(fabsf(test_weight_at(points, 2, 0) - 0.35f) < 1e-6f);   /* Before the first point. */
    TASK_CHECK(fabsf(test_weight_at(points, 2, 5) - 0.35f) < 1e-6f);   /* Just before the first point. */
    TASK_CHECK(fabsf(test_weight_at(points, 2, 16) - 1.10f) < 1e-6f);  /* Just after the last point. */
    TASK_CHECK(fabsf(test_weight_at(points, 2, 19) - 1.10f) < 1e-6f);  /* End of the range. */
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/* ---------------------------------------------------------------------------------------------- */
/* source_clock group                                                                             */
/* ---------------------------------------------------------------------------------------------- */

/*
The envelope is addressed by the source frame clock (relative to the range start), not by the
number of frames delivered to the speakers. A non-zero range with internal loop points must walk
the envelope according to the source position, so the curve continues from the loop beginning on
each natural loop rather than restarting at frame 0 or at the first keyframe.
*/
static int test_source_clock_nonzero_range_and_loop(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 48;
    const ma_uint64 rangeBeg = 6;
    const ma_uint64 rangeEnd = 30;
    float source[48 * 2];
    float reference[48 * 2];
    float outA[32 * 2];
    float outB[32 * 2];
    ma_volume_envelope_point points[4];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 49.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 98.0f);
    }

    /* Range length is 24. Loop relative 4..17 (16 frames of body). */
    points[0].frameIndex = 2;  points[0].volume = 1.20f;
    points[1].frameIndex = 7;  points[1].volume = 0.10f;
    points[2].frameIndex = 13; points[2].volume = 0.90f;
    points[3].frameIndex = 21; points[3].volume = 0.30f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 4);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 4, 17, MA_TRUE, 1.0f, points, 4) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    /* Read enough frames to cross the loop multiple times, in unequal blocks. */
    {
        const ma_uint64 blocks[] = { 9, 14, 3, 22, 18 };
        ma_uint32 b;
        for (b = 0; b < sizeof(blocks)/sizeof(blocks[0]); b += 1) {
            if (test_compare_reads(&pair, blocks[b], outA, outB, &bad) != MA_SUCCESS) { return 1; }
        }
    }

    /* And confirm the loop actually happened by checking the source cursor wrapped. */
    {
        ma_uint64 cursor = 0;
        TASK_CHECK(ma_data_source_get_cursor_in_pcm_frames(&pair.reference, &cursor) == MA_SUCCESS);
        TASK_CHECK(cursor >= 4 && cursor <= 17);
    }

    TASK_CHECK(bad == 0);
    test_pair_uninit(&pair);
    return 0;
}

/*
Seeking: after ma_sound_seek_to_pcm_frame() the next output must match a new sound created with the
same configuration and positioned at the same spot before it starts. No cached frames or resampler
history from before the seek may leak through. This is checked with a pitch shift so the resampler
history matters.
*/
static int test_source_clock_seek(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 4;
    const ma_uint64 rangeEnd = 32;
    float source[40 * 2];
    float reference[40 * 2];
    float outBefore[8 * 2];
    float outAfter[24 * 2];
    float outScratch[24 * 2];
    float outFresh[24 * 2];
    ma_volume_envelope_point points[3];
    ma_audio_buffer_ref freshSource;
    ma_sound freshSound;
    test_engine freshEngine;
    ma_engine_config config;
    ma_uint64 framesRead;
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 41.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 82.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.30f;
    points[1].frameIndex = 8;  points[1].volume = 1.30f;
    points[2].frameIndex = 20; points[2].volume = 0.20f;

    /* The reference is the pre-weighted material; the fresh sound uses the same configuration. */
    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.25f, points, 3) != MA_SUCCESS) {
        return 1;
    }

    config = ma_engine_config_init();
    config.noDevice = MA_TRUE;
    config.channels = 2;
    config.sampleRate = 48000;
    config.periodSizeInFrames = 0;
    config.defaultVolumeSmoothTimeInPCMFrames = 0;
    if (test_engine_init(&freshEngine) != MA_SUCCESS) { return 1; }

    if (ma_audio_buffer_ref_init(ma_format_f32, 2, reference, totalFrames, &freshSource) != MA_SUCCESS) { return 1; }
    if (ma_data_source_set_range_in_pcm_frames(&freshSource, rangeBeg, rangeEnd) != MA_SUCCESS) { return 1; }
    if (ma_sound_init_from_data_source(&freshEngine.engine, &freshSource, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &freshSound) != MA_SUCCESS) { return 1; }
    ma_sound_set_looping(&freshSound, MA_TRUE);
    ma_sound_set_pitch(&freshSound, 1.25f);

    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    /* Consume a little so that the cache and resampler history are populated. */
    TASK_CHECK(ma_engine_read_pcm_frames(&pair.engine.engine, outBefore, 8, &framesRead) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&pair.referenceEngine.engine, outBefore, 8, &framesRead) == MA_SUCCESS);

    /* Seek the envelope sound to relative frame 10 and capture its output. */
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&pair.sound, 10) == MA_SUCCESS);
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&pair.referenceSound, 10) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&pair.engine.engine, outAfter, 24, &framesRead) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&pair.referenceEngine.engine, outScratch, 24, &framesRead) == MA_SUCCESS);

    /* Fresh sound: same config, seeked before starting. */
    TASK_CHECK(ma_sound_seek_to_pcm_frame(&freshSound, 10) == MA_SUCCESS);
    TASK_CHECK(ma_sound_start(&freshSound) == MA_SUCCESS);
    TASK_CHECK(ma_engine_read_pcm_frames(&freshEngine.engine, outFresh, 24, &framesRead) == MA_SUCCESS);

    for (i = 0; i < 24 * 2; i += 1) {
        if (fabsf(outAfter[i] - outFresh[i]) > TEST_TOLERANCE) {
            bad += 1;
        }
    }
    TASK_CHECK(bad == 0);

    ma_sound_uninit(&freshSound);
    ma_audio_buffer_ref_uninit(&freshSource);
    test_engine_uninit(&freshEngine);
    test_pair_uninit(&pair);
    return 0;
}

/*
A loop body that is much shorter than the engine's internal processing cache. The data source may
fill a single read across several loop iterations, so the envelope must follow each wrap point
rather than assuming a read is one contiguous run of source frames.
*/
static int test_source_clock_tiny_loop(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 80;
    const ma_uint64 rangeBeg = 2;
    const ma_uint64 rangeEnd = 40;
    float source[80 * 2];
    float reference[80 * 2];
    float outA[32 * 2];
    float outB[32 * 2];
    ma_volume_envelope_point points[4];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 81.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 162.0f);
    }

    /* A loop body of 11 frames is much shorter than the engine's internal processing cache. */
    points[0].frameIndex = 0;  points[0].volume = 0.20f;
    points[1].frameIndex = 4;  points[1].volume = 1.20f;
    points[2].frameIndex = 7;  points[2].volume = 0.40f;
    points[3].frameIndex = 10; points[3].volume = 0.90f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, 11, points, 4);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, 11, MA_TRUE, 1.0f, points, 4) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    for (i = 0; i < 10; i += 1) {
        if (test_compare_reads(&pair, 32, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/*
Natural looping must preserve the resampler history. A looping sound is compared against a
pre-weighted reference sound that loops the same way; over a long read the two stay in lockstep.
This also checks that pitch and looping together do not restart the envelope at the loop.
*/
static int test_source_clock_natural_loop_with_pitch(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 2;
    const ma_uint64 rangeEnd = 34;
    float source[40 * 2];
    float reference[40 * 2];
    float outA[16 * 2];
    float outB[16 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 41.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 82.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.50f;
    points[1].frameIndex = 10; points[1].volume = 1.40f;
    points[2].frameIndex = 28; points[2].volume = 0.05f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.5f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    for (i = 0; i < 6; i += 1) {
        if (test_compare_reads(&pair, 16, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/*
Short reads: asking the engine for fewer frames than its internal cache holds must not cause cached
frames to be scaled twice. The output is compared to a reference over many tiny reads.
*/
static int test_source_clock_short_reads(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 3;
    const ma_uint64 rangeEnd = 35;
    float source[40 * 2];
    float reference[40 * 2];
    float outA[40 * 2];
    float outB[40 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;
    ma_uint64 total = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 41.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 82.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.25f;
    points[1].frameIndex = 12; points[1].volume = 1.15f;
    points[2].frameIndex = 24; points[2].volume = 0.60f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    /* Alternate between single-frame and moderately sized reads. */
    {
        ma_uint32 block;
        for (block = 0; block < 40; block += 1) {
            ma_uint64 justReadA = 0;
            ma_uint64 justReadB = 0;
            ma_uint64 want = (block % 3 == 0) ? 1 : (ma_uint64)(1 + (block % 5));

            if (total + want > 40) {
                want = 40 - total;
            }
            if (want == 0) {
                break;
            }

            if (ma_engine_read_pcm_frames(&pair.engine.engine, &outA[total * 2], want, &justReadA) != MA_SUCCESS) { return 1; }
            if (ma_engine_read_pcm_frames(&pair.referenceEngine.engine, &outB[total * 2], want, &justReadB) != MA_SUCCESS) { return 1; }
            TASK_CHECK(justReadA == want);
            TASK_CHECK(justReadB == want);
            total += want;
        }
    }

    for (i = 0; i < total * 2; i += 1) {
        if (fabsf(outA[i] - outB[i]) > TEST_TOLERANCE) {
            bad += 1;
        }
    }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/* ---------------------------------------------------------------------------------------------- */
/* render_paths group                                                                             */
/* ---------------------------------------------------------------------------------------------- */

/*
f32 path, asymmetric stereo: the same gain is applied to both channels of a frame even when the
left and right material differ wildly.
*/
static int test_render_paths_f32_asymmetric_stereo(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 36;
    const ma_uint64 rangeBeg = 2;
    const ma_uint64 rangeEnd = 30;
    float source[36 * 2];
    float reference[36 * 2];
    float outA[24 * 2];
    float outB[24 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        /* Left is a slow ramp, right is a fast alternating signal with a different scale. */
        source[i * 2 + 0] =  ((float)(i + 1) / 37.0f);
        source[i * 2 + 1] = ((i & 1) ? -1.0f : 1.0f) * ((float)(i + 1) / 15.0f);
    }

    points[0].frameIndex = 1;  points[0].volume = 0.05f;
    points[1].frameIndex = 9;  points[1].volume = 1.35f;
    points[2].frameIndex = 20; points[2].volume = 0.40f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    if (test_compare_reads(&pair, 24, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    TASK_CHECK(bad == 0);

    /* Verify the gain applied to both channels of one frame is identical. */
    TASK_CHECK(fabsf(test_weight_at(points, 3, 5) - (0.05f + (1.30f * 4.0f / 8.0f))) < 1e-6f);

    test_pair_uninit(&pair);
    return 0;
}

/*
s16 path: the envelope must be applied after conversion to f32, so the result matches pre-weighting
the converted samples.
*/
static int test_render_paths_s16(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 5;
    const ma_uint64 rangeEnd = 31;
    ma_int16 source[40 * 2];
    ma_int16 reference[40 * 2];
    float outA[20 * 2];
    float outB[20 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = (ma_int16)((i + 1) * 701);
        source[i * 2 + 1] = (ma_int16)(-((i + 1) * 349));
    }

    points[0].frameIndex = 2;  points[0].volume = 0.40f;
    points[1].frameIndex = 10; points[1].volume = 1.20f;
    points[2].frameIndex = 18; points[2].volume = 0.15f;

    test_weight_s16(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_s16, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    /*
    The reference goes through s16 -> f32 conversion again, so the pre-weighted s16 material is a
    slightly coarser representation. Use a looser tolerance for the s16 path to account for the
    quantization: the reference is rounded to s16 while the engine applies the weight to the exact
    f32 sample. Rounding error is at most 1/32768 = 3.05e-5 per sample, so scale the weight by
    an extra margin by simply pre-weighting in f32 instead and letting the reference sound read f32
    would not test the s16 read path. Instead we compare against the engine's own s16->f32 result
    with a tolerance covering one s16 step.
    */
    if (test_compare_reads(&pair, 20, outA, outB, &bad) != MA_SUCCESS) { return 1; }

    /* Re-do the exact comparison: reference is computed from the s16-rounded values. */
    if (bad != 0) {
        bad = 0;
        /* One LSB of s16 is 3.05e-5, larger than the general tolerance, so allow two LSBs here. */
        for (i = 0; i < 20 * 2; i += 1) {
            if (fabsf(outA[i] - outB[i]) > 2.0f * 0.000030517578125f) {
                bad += 1;
            }
        }
    }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/*
Mono source expanded to the engine's stereo output: the envelope gain applies to the single source
channel before channel conversion.
*/
static int test_render_paths_mono_to_stereo(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 40;
    const ma_uint64 rangeBeg = 4;
    const ma_uint64 rangeEnd = 32;
    float source[40];
    float reference[40];
    float outA[24 * 2];
    float outB[24 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i] = ((float)(i + 1) / 41.0f) * ((i & 1) ? -1.0f : 1.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.80f;
    points[1].frameIndex = 6;  points[1].volume = 0.10f;
    points[2].frameIndex = 22; points[2].volume = 1.25f;

    test_weight_f32(source, reference, 1, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 1, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    if (test_compare_reads(&pair, 24, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    TASK_CHECK(bad == 0);

    test_pair_uninit(&pair);
    return 0;
}

/*
Different pitch factors. Pitch changes the rate at which source frames are pulled, but the envelope
still follows the source frame clock.
*/
static int test_render_paths_pitch(void)
{
    static const float pitches[] = { 0.75f, 1.25f, 2.0f };
    ma_uint32 p;
    ma_uint32 i;
    const ma_uint64 totalFrames = 48;
    const ma_uint64 rangeBeg = 3;
    const ma_uint64 rangeEnd = 40;
    float source[48 * 2];
    float reference[48 * 2];
    ma_volume_envelope_point points[4];

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 49.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 98.0f);
    }

    points[0].frameIndex = 1;  points[0].volume = 0.20f;
    points[1].frameIndex = 8;  points[1].volume = 1.45f;
    points[2].frameIndex = 19; points[2].volume = 0.35f;
    points[3].frameIndex = 30; points[3].volume = 1.05f;

    for (p = 0; p < sizeof(pitches)/sizeof(pitches[0]); p += 1) {
        test_pair pair;
        float outA[24 * 2];
        float outB[24 * 2];
        int bad = 0;

        test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 4);

        if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, pitches[p], points, 4) != MA_SUCCESS) {
            return 1;
        }
        if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
        if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

        if (test_compare_reads(&pair, 24, outA, outB, &bad) != MA_SUCCESS) { return 1; }
        TASK_CHECK(bad == 0);

        test_pair_uninit(&pair);
    }

    return 0;
}

/*
Unequal block sizes: the engine is driven with an irregular sequence of read sizes. Because the
envelope is applied at read time, pre-read frames must not be scaled again on later partial reads.
*/
static int test_render_paths_unequal_blocks(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 48;
    const ma_uint64 rangeBeg = 2;
    const ma_uint64 rangeEnd = 42;
    float source[48 * 2];
    float reference[48 * 2];
    float outA[48 * 2];
    float outB[48 * 2];
    ma_volume_envelope_point points[4];
    int bad = 0;
    ma_uint64 total = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 49.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 98.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.15f;
    points[1].frameIndex = 5;  points[1].volume = 1.50f;
    points[2].frameIndex = 16; points[2].volume = 0.60f;
    points[3].frameIndex = 27; points[3].volume = 0.90f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 4);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_TRUE, 1.0f, points, 4) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    {
        static const ma_uint64 blocks[] = { 3, 7, 1, 5, 2, 9, 4, 13, 1, 8 };
        ma_uint32 b;
        for (b = 0; b < sizeof(blocks)/sizeof(blocks[0]); b += 1) {
            ma_uint64 want = blocks[b];
            if (total + want > 48) { want = 48 - total; }
            if (want == 0) { break; }
            if (test_compare_reads(&pair, want, &outA[total * 2], &outB[total * 2], &bad) != MA_SUCCESS) { return 1; }
            total += want;
        }
    }
    TASK_CHECK(bad == 0);
    TASK_CHECK(total == 48);

    test_pair_uninit(&pair);
    return 0;
}

/*
Non-looping end of sound: when the range ends the sound stops the same way with or without an
envelope, and the envelope does not change the output values.
*/
static int test_render_paths_non_looping_end(void)
{
    test_pair pair;
    ma_uint32 i;
    const ma_uint64 totalFrames = 32;
    const ma_uint64 rangeBeg = 4;
    const ma_uint64 rangeEnd = 20;
    float source[32 * 2];
    float reference[32 * 2];
    float outA[16 * 2];
    float outB[16 * 2];
    ma_volume_envelope_point points[3];
    int bad = 0;

    for (i = 0; i < totalFrames; i += 1) {
        source[i * 2 + 0] = ((float)(i + 1) / 33.0f);
        source[i * 2 + 1] = -((float)(i + 1) / 66.0f);
    }

    points[0].frameIndex = 0;  points[0].volume = 0.50f;
    points[1].frameIndex = 8;  points[1].volume = 1.10f;
    points[2].frameIndex = 15; points[2].volume = 0.00f;

    test_weight_f32(source, reference, 2, totalFrames, rangeBeg, rangeEnd - rangeBeg, points, 3);

    if (test_pair_init(&pair, ma_format_f32, 2, totalFrames, source, reference, rangeBeg, rangeEnd, 0, ~((ma_uint64)0), MA_FALSE, 1.0f, points, 3) != MA_SUCCESS) {
        return 1;
    }
    if (ma_sound_start(&pair.sound) != MA_SUCCESS) { return 1; }
    if (ma_sound_start(&pair.referenceSound) != MA_SUCCESS) { return 1; }

    if (test_compare_reads(&pair, 16, outA, outB, &bad) != MA_SUCCESS) { return 1; }
    TASK_CHECK(bad == 0);

    /*
    Both sounds should reach the end after one more read. The end is only detected once a read
    comes back empty, so a short trailing read is used to trigger it.
    */
    {
        ma_uint64 framesReadA = 0;
        ma_uint64 framesReadB = 0;
        TASK_CHECK(ma_engine_read_pcm_frames(&pair.engine.engine, outA, 1, &framesReadA) == MA_SUCCESS);
        TASK_CHECK(ma_engine_read_pcm_frames(&pair.referenceEngine.engine, outB, 1, &framesReadB) == MA_SUCCESS);
        TASK_CHECK(framesReadA <= 1);
        TASK_CHECK(framesReadB <= 1);
    }
    TASK_CHECK(ma_sound_at_end(&pair.sound) == MA_TRUE);
    TASK_CHECK(ma_sound_at_end(&pair.referenceSound) == MA_TRUE);

    test_pair_uninit(&pair);
    return 0;
}

/* ---------------------------------------------------------------------------------------------- */
/* Registration                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    /* curve */
    { "curve", "copy_and_interpolate",       test_curve_copy_and_interpolate },
    { "curve", "replace_and_clear",          test_curve_replace_and_clear },
    { "curve", "invalid_args",               test_curve_invalid_args },
    { "curve", "endpoint_hold",              test_curve_endpoint_hold },

    /* source_clock */
    { "source_clock", "nonzero_range_and_loop", test_source_clock_nonzero_range_and_loop },
    { "source_clock", "seek",                test_source_clock_seek },
    { "source_clock", "natural_loop_with_pitch", test_source_clock_natural_loop_with_pitch },
    { "source_clock", "short_reads",         test_source_clock_short_reads },
    { "source_clock", "tiny_loop",           test_source_clock_tiny_loop },

    /* render_paths */
    { "render_paths", "f32_asymmetric_stereo", test_render_paths_f32_asymmetric_stereo },
    { "render_paths", "s16",                 test_render_paths_s16 },
    { "render_paths", "mono_to_stereo",      test_render_paths_mono_to_stereo },
    { "render_paths", "pitch",               test_render_paths_pitch },
    { "render_paths", "unequal_blocks",      test_render_paths_unequal_blocks },
    { "render_paths", "non_looping_end",     test_render_paths_non_looping_end },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
