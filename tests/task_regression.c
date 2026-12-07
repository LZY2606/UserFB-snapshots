/*
Regression tests for drwav_init_wavl_memory().

All images are hand-built little-endian RIFF/WAVE byte strings whose audio
lives in the "data"/"slnt" sub-chunks of a LIST/wavl chunk. The expected
timelines below expand every "slnt" run to repetitions of the last frame of
the preceding "data" sub-chunk (silence before the first one).
*/

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include "wavl_read.h"
#include "task_support/check.h"

#include <math.h>
#include <string.h>

/*
Stereo, 8000 Hz. Timeline: slnt(1) -> data[8,-9][240,-120] -> slnt(2) -> slnt(1) -> data[15,-15].
Carries an unknown top-level chunk and an unknown odd-sized wavl sub-chunk, both skipped.
*/
static const unsigned char kStereoImage[] = {
    'R','I','F','F', 128,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'J','U','N','K', 3,0,0,0, 'a','b','c', 0,
    'L','I','S','T', 80,0,0,0, 'w','a','v','l',
    's','l','n','t', 4,0,0,0, 1,0,0,0,
    'd','a','t','a', 8,0,0,0, 8,0, 0xf7,0xff, 0xf0,0, 0x88,0xff,
    'z','z','z','z', 3,0,0,0, 1,2,3, 0,
    's','l','n','t', 4,0,0,0, 2,0,0,0,
    's','l','n','t', 4,0,0,0, 1,0,0,0,
    'd','a','t','a', 4,0,0,0, 15,0, 0xf1,0xff
};
static const drwav_int16 kStereoExpected[] = {
    0,0, 8,-9, 240,-120, 240,-120, 240,-120, 240,-120, 15,-15
};
#define STEREO_FRAMES 7

/* Mono, 44100 Hz. Timeline: data[100][200] -> slnt(3) -> data[-50]. */
static const unsigned char kMonoImage[] = {
    'R','I','F','F', 74,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x44,0xac,0,0, 0x88,0x58,0x01,0, 2,0, 16,0,
    'L','I','S','T', 38,0,0,0, 'w','a','v','l',
    'd','a','t','a', 4,0,0,0, 100,0, 200,0,
    's','l','n','t', 4,0,0,0, 3,0,0,0,
    'd','a','t','a', 2,0,0,0, 0xce,0xff
};
static const drwav_int16 kMonoExpected[] = { 100, 200, 200, 200, 200, -50 };
#define MONO_FRAMES 6

/* Mono, 8000 Hz. Starts with slnt(2) (silence) -> data[7] -> slnt(1). */
static const unsigned char kLeadingSlntImage[] = {
    'R','I','F','F', 74,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0, 16,0,
    'L','I','S','T', 38,0,0,0, 'w','a','v','l',
    's','l','n','t', 4,0,0,0, 2,0,0,0,
    'd','a','t','a', 2,0,0,0, 7,0,
    's','l','n','t', 4,0,0,0, 1,0,0,0
};
static const drwav_int16 kLeadingSlntExpected[] = { 0, 0, 7, 7 };
#define LEADING_SLNT_FRAMES 4

static int case_stereo_full_read_s16(void)
{
    drwav wav;
    drwav_int16 out[STEREO_FRAMES * 2];
    drwav_uint64 length = 0, cursor = 1;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kStereoImage, sizeof(kStereoImage)));
    TASK_CHECK(wav.channels == 2);
    TASK_CHECK(wav.sampleRate == 8000);
    TASK_CHECK(wav.bitsPerSample == 16);
    TASK_CHECK(wav.totalPCMFrameCount == STEREO_FRAMES);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&wav, &length) == DRWAV_SUCCESS && length == STEREO_FRAMES);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == 0);

    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, STEREO_FRAMES, out) == STEREO_FRAMES);
    TASK_CHECK(memcmp(out, kStereoExpected, sizeof(kStereoExpected)) == 0);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == STEREO_FRAMES);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, out) == 0);

    drwav_uninit(&wav);
    return 0;
}

static int case_mono_full_read_s16(void)
{
    drwav wav;
    drwav_int16 out[MONO_FRAMES];

    TASK_CHECK(drwav_init_wavl_memory(&wav, kMonoImage, sizeof(kMonoImage)));
    TASK_CHECK(wav.channels == 1);
    TASK_CHECK(wav.sampleRate == 44100);
    TASK_CHECK(wav.totalPCMFrameCount == MONO_FRAMES);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, MONO_FRAMES, out) == MONO_FRAMES);
    TASK_CHECK(memcmp(out, kMonoExpected, sizeof(kMonoExpected)) == 0);

    drwav_uninit(&wav);
    return 0;
}

static int case_leading_slnt_is_silent(void)
{
    drwav wav;
    drwav_int16 out[LEADING_SLNT_FRAMES];

    TASK_CHECK(drwav_init_wavl_memory(&wav, kLeadingSlntImage, sizeof(kLeadingSlntImage)));
    TASK_CHECK(wav.totalPCMFrameCount == LEADING_SLNT_FRAMES);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, LEADING_SLNT_FRAMES, out) == LEADING_SLNT_FRAMES);
    TASK_CHECK(memcmp(out, kLeadingSlntExpected, sizeof(kLeadingSlntExpected)) == 0);

    drwav_uninit(&wav);
    return 0;
}

static int case_seek_and_cursor(void)
{
    drwav wav;
    drwav_int16 out[4];
    drwav_uint64 cursor = 0;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kStereoImage, sizeof(kStereoImage)));

    /* Seek into the middle of the trailing slnt run (frames 3..5 are held). */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 3));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == 3);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, out) == 2);
    TASK_CHECK(out[0] == 240 && out[1] == -120 && out[2] == 240 && out[3] == -120);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == 5);

    /* Backwards seek lands on the same samples as a forward read would. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 1));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == 1);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, out) == 2);
    TASK_CHECK(out[0] == 8 && out[1] == -9 && out[2] == 240 && out[3] == -120);

    /* Seeking exactly to the end is legal and reads come back empty. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, STEREO_FRAMES));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == STEREO_FRAMES);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, out) == 0);

    /* Seeking past the end clamps to the end. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 100));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&wav, &cursor) == DRWAV_SUCCESS && cursor == STEREO_FRAMES);

    drwav_uninit(&wav);
    return 0;
}

static int case_split_reads_match_sequential(void)
{
    static const drwav_uint64 kSplits[] = { 1, 3, 2, 1 };
    drwav whole, split, nullread;
    drwav_int16 wholeOut[STEREO_FRAMES * 2];
    drwav_int16 splitOut[STEREO_FRAMES * 2];
    drwav_int16 tail[4];
    drwav_uint64 cursor = 0;
    size_t splitPos = 0;
    size_t i;

    TASK_CHECK(drwav_init_wavl_memory(&whole, kStereoImage, sizeof(kStereoImage)));
    TASK_CHECK(drwav_init_wavl_memory(&split, kStereoImage, sizeof(kStereoImage)));
    TASK_CHECK(drwav_init_wavl_memory(&nullread, kStereoImage, sizeof(kStereoImage)));

    TASK_CHECK(drwav_read_pcm_frames_s16(&whole, STEREO_FRAMES, wholeOut) == STEREO_FRAMES);

    /* The same timeline read back in irregular slices, crossing sub-chunk seams. */
    for (i = 0; i < sizeof(kSplits)/sizeof(kSplits[0]); ++i) {
        TASK_CHECK(drwav_read_pcm_frames_s16(&split, kSplits[i], splitOut + splitPos * 2) == kSplits[i]);
        splitPos += kSplits[i];
    }
    TASK_CHECK(splitPos == STEREO_FRAMES);
    TASK_CHECK(memcmp(splitOut, wholeOut, sizeof(wholeOut)) == 0);

    /* Reading into a NULL buffer just advances the cursor. */
    TASK_CHECK(drwav_read_pcm_frames(&nullread, 3, NULL) == 3);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&nullread, &cursor) == DRWAV_SUCCESS && cursor == 3);
    TASK_CHECK(drwav_read_pcm_frames_s16(&nullread, 2, tail) == 2);
    TASK_CHECK(tail[0] == 240 && tail[1] == -120 && tail[2] == 240 && tail[3] == -120);

    drwav_uninit(&whole);
    drwav_uninit(&split);
    drwav_uninit(&nullread);
    return 0;
}

static int case_f32_matches_s16(void)
{
    drwav wav;
    float out[STEREO_FRAMES * 2];
    size_t i;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kStereoImage, sizeof(kStereoImage)));
    TASK_CHECK(drwav_read_pcm_frames_f32(&wav, STEREO_FRAMES, out) == STEREO_FRAMES);
    for (i = 0; i < STEREO_FRAMES * 2; ++i) {
        TASK_CHECK(fabsf(out[i] - kStereoExpected[i] / 32768.0f) < 1e-6f);
    }
    drwav_uninit(&wav);

    TASK_CHECK(drwav_init_wavl_memory(&wav, kMonoImage, sizeof(kMonoImage)));
    TASK_CHECK(drwav_read_pcm_frames_f32(&wav, MONO_FRAMES, out) == MONO_FRAMES);
    for (i = 0; i < MONO_FRAMES; ++i) {
        TASK_CHECK(fabsf(out[i] - kMonoExpected[i] / 32768.0f) < 1e-6f);
    }
    drwav_uninit(&wav);

    return 0;
}

static int case_malformed_rejected(void)
{
    /* A plain WAV with a top-level data chunk: not a wavl image. */
    static const unsigned char kTopLevelData[] = {
        'R','I','F','F', 44,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
        'd','a','t','a', 8,0,0,0, 3,0, 5,0, 239,255, 19,0
    };
    /* Two LIST/wavl chunks. */
    static const unsigned char kSecondWavl[] = {
        'R','I','F','F', 76,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0, 16,0,
        'L','I','S','T', 16,0,0,0, 'w','a','v','l',
        's','l','n','t', 4,0,0,0, 1,0,0,0,
        'L','I','S','T', 16,0,0,0, 'w','a','v','l',
        's','l','n','t', 4,0,0,0, 1,0,0,0
    };
    /* Stereo data sub-chunk of 6 bytes: not a whole number of frames. */
    static const unsigned char kPartialFrameData[] = {
        'R','I','F','F', 54,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
        'L','I','S','T', 18,0,0,0, 'w','a','v','l',
        'd','a','t','a', 6,0,0,0, 1,0, 2,0, 3,0
    };
    /* slnt sub-chunk carrying 8 bytes instead of a single uint32. */
    static const unsigned char kOversizedSlnt[] = {
        'R','I','F','F', 56,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0, 16,0,
        'L','I','S','T', 20,0,0,0, 'w','a','v','l',
        's','l','n','t', 8,0,0,0, 1,0,0,0, 0,0,0,0
    };
    /* No LIST/wavl at all. */
    static const unsigned char kNoWavl[] = {
        'R','I','F','F', 28,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0, 16,0
    };
    drwav wav;

    TASK_CHECK(!drwav_init_wavl_memory(&wav, NULL, 64));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kStereoImage, 8));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kStereoImage, sizeof(kStereoImage) - 1)); /* truncated final sub-chunk */
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kMonoImage, sizeof(kMonoImage) - 4));    /* truncated mid sub-chunk */
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kTopLevelData, sizeof(kTopLevelData)));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kSecondWavl, sizeof(kSecondWavl)));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kPartialFrameData, sizeof(kPartialFrameData)));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kOversizedSlnt, sizeof(kOversizedSlnt)));
    TASK_CHECK(!drwav_init_wavl_memory(&wav, kNoWavl, sizeof(kNoWavl)));

    /* The plain WAV still loads through the regular entry point. */
    TASK_CHECK(drwav_init_memory(&wav, kTopLevelData, sizeof(kTopLevelData), NULL));
    TASK_CHECK(wav.totalPCMFrameCount == 2);
    drwav_uninit(&wav);

    return 0;
}

const struct task_case task_cases[] = {
    { "WavlTimeline", "stereo_full_read_s16",          case_stereo_full_read_s16 },
    { "WavlTimeline", "mono_full_read_s16",            case_mono_full_read_s16 },
    { "WavlTimeline", "leading_slnt_is_silent",        case_leading_slnt_is_silent },
    { "WavlTimeline", "seek_and_cursor",               case_seek_and_cursor },
    { "WavlTimeline", "split_reads_match_sequential",  case_split_reads_match_sequential },
    { "WavlTimeline", "f32_matches_s16",               case_f32_matches_s16 },
    { "WavlTimeline", "malformed_rejected",            case_malformed_rejected }
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
