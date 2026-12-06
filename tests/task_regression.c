/*
Regression tests for drwav_init_wavl_memory().

The images below are deliberately small and hand-written: every sample byte,
chunk size and padding byte is spelled out so the parser is checked against the
bytes on disk, not against a writer that could share the same bug.
*/

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include "wavl_read.h"

#include "task_support/check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define LE16(v) (unsigned char)((v) & 0xFF), (unsigned char)(((v) >> 8) & 0xFF)
#define LE32(v) (unsigned char)((v) & 0xFF), (unsigned char)(((v) >> 8) & 0xFF), (unsigned char)(((v) >> 16) & 0xFF), (unsigned char)(((v) >> 24) & 0xFF)


/* ---------------------------------------------------------------------------
Stereo image. Timeline (14 frames, 28 samples):

  slnt 2 : (0,0) (0,0)
  data 3 : (1,-2) (3,-4) (240,-120)
  slnt 3 : (240,-120) x3
  slnt 1 : (240,-120)
  data 2 : (5,-6) (7,-8)
  junk 3 : (skipped)
  data 1 : (9,-10)
  slnt 2 : (9,-10) x2
*/
static const unsigned char kStereo[] = {
    'R','I','F','F', LE32(148), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(2), LE32(8000), LE32(32000), LE16(4), LE16(16),
    'L','I','S','T', LE32(112), 'w','a','v','l',
    's','l','n','t', LE32(4), LE32(2),
    'd','a','t','a', LE32(12),
        0x01,0x00, 0xFE,0xFF,   /* 1, -2 */
        0x03,0x00, 0xFC,0xFF,   /* 3, -4 */
        0xF0,0x00, 0x88,0xFF,   /* 240, -120 */
    's','l','n','t', LE32(4), LE32(3),
    's','l','n','t', LE32(4), LE32(1),
    'd','a','t','a', LE32(8),
        0x05,0x00, 0xFA,0xFF,   /* 5, -6 */
        0x07,0x00, 0xF8,0xFF,   /* 7, -8 */
    'j','u','n','k', LE32(3), 0xAA,0xBB,0xCC, 0x00,   /* unknown, odd size + pad */
    'd','a','t','a', LE32(4), 0x09,0x00, 0xF6,0xFF,   /* 9, -10 */
    's','l','n','t', LE32(4), LE32(2),
};

static const drwav_int16 kStereoPCM[] = {
    0,0,      0,0,
    1,-2,     3,-4,     240,-120,
    240,-120, 240,-120, 240,-120, 240,-120,
    5,-6,     7,-8,
    9,-10,
    9,-10,    9,-10,
};

/* ---------------------------------------------------------------------------
Mono image. Timeline (9 frames):

  data 2 : -1000, 2000
  slnt 1 : 2000
  data 3 : 3000, -4000, 5000
  slnt 2 : 5000, 5000
  slnt 0 : nothing
  data 1 : -6000
*/
static const unsigned char kMono[] = {
    'R','I','F','F', LE32(112), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(76), 'w','a','v','l',
    'd','a','t','a', LE32(4), 0x18,0xFC, 0xD0,0x07,   /* -1000, 2000 */
    's','l','n','t', LE32(4), LE32(1),
    'd','a','t','a', LE32(6), 0xB8,0x0B, 0x60,0xF0, 0x88,0x13,  /* 3000, -4000, 5000 */
    's','l','n','t', LE32(4), LE32(2),
    's','l','n','t', LE32(4), LE32(0),
    'd','a','t','a', LE32(2), 0x90,0xE8,   /* -6000 */
};

static const drwav_int16 kMonoPCM[] = {
    -1000, 2000, 2000,
    3000, -4000, 5000,
    5000, 5000,
    -6000,
};


/* A plain WAV with a top-level data chunk: must not be accepted by the WAVL entry. */
static const unsigned char kPlainWav[] = {
    'R','I','F','F', LE32(38), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'd','a','t','a', LE32(2), 0x34,0x12,
};

/* Same shape as the probe image but with an extra top-level data chunk. */
static const unsigned char kTopDataAfterWavl[] = {
    'R','I','F','F', LE32(60), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(2), 0x01,0x00,
    'd','a','t','a', LE32(2), 0x02,0x00,
};

/* Two LIST/wavl chunks. */
static const unsigned char kSecondWavl[] = {
    'R','I','F','F', LE32(72), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(2), 0x01,0x00,
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(2), 0x02,0x00,
};

/* Last child declares 4 payload bytes but only 2 remain inside the parent LIST. */
static const unsigned char kTruncatedChild[] = {
    'R','I','F','F', LE32(50), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(4), 0x01,0x00,
};

/* A mono data chunk that is not a whole frame (1 byte + 1 padding byte). */
static const unsigned char kNonWholeFrame[] = {
    'R','I','F','F', LE32(50), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(1), 0x01, 0x00,
};

/* slnt with a 2-byte payload instead of exactly one uint32. */
static const unsigned char kSlntBadSize[] = {
    'R','I','F','F', LE32(50), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        's','l','n','t', LE32(2), 0x02,0x00,
};

/* IEEE float instead of PCM. */
static const unsigned char kIeeeFmt[] = {
    'R','I','F','F', LE32(50), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(3), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(2), 0x01,0x00,
};

/* Three channels: outside the supported mono/stereo subset. */
static const unsigned char kThreeChannels[] = {
    'R','I','F','F', LE32(54), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(3), LE32(8000), LE32(24000), LE16(6), LE16(16),
    'L','I','S','T', LE32(18), 'w','a','v','l',
        'd','a','t','a', LE32(6), 0x01,0x00, 0x02,0x00, 0x03,0x00,
};

/* A minimal valid image, used to prove the rejection helper can succeed. */
static const unsigned char kMinimalValid[] = {
    'R','I','F','F', LE32(50), 'W','A','V','E',
    'f','m','t',' ', LE32(16), LE16(1), LE16(1), LE32(8000), LE32(16000), LE16(2), LE16(16),
    'L','I','S','T', LE32(14), 'w','a','v','l',
        'd','a','t','a', LE32(2), 0x01,0x00,
};


static int init_fails(const void* pImage, size_t size)
{
    drwav w;
    if (drwav_init_wavl_memory(&w, pImage, size)) {
        drwav_uninit(&w);
        TASK_CHECK(0);
    }
    return 0;
}

static int float_matches(drwav_int16 sample, float f)
{
    return fabsf(f - (float)sample * (1.0f / 32768.0f)) < 1e-7f;
}


/* ---------------------------------------------------------------------------
Case 1: sequential s16 frame-by-frame, raw PCM, and full f32 output.
*/
static int wavl_stereo_sequential(void)
{
    static const unsigned char* pImg = kStereo;
    drwav w;
    drwav_uint64 len = 0;
    drwav_uint64 cur = 0;
    drwav_uint64 frame;
    drwav_int16 got[14 * 2];
    float f[14 * 2];
    drwav_uint64 framesRead;

    TASK_CHECK(sizeof(kStereoPCM) / sizeof(kStereoPCM[0]) == 14 * 2);

    TASK_CHECK(drwav_init_wavl_memory(&w, pImg, sizeof(kStereo)) == DRWAV_TRUE);
    TASK_CHECK(w.channels == 2);
    TASK_CHECK(w.sampleRate == 8000);
    TASK_CHECK(w.bitsPerSample == 16);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &len) == DRWAV_SUCCESS);
    TASK_CHECK(len == 14);

    memset(got, 0xCC, sizeof(got));
    for (frame = 0; frame < 14; ++frame) {
        drwav_uint64 justRead = drwav_read_pcm_frames_s16(&w, 1, got + frame * 2);
        TASK_CHECK(justRead == 1);
        TASK_CHECK(got[frame * 2 + 0] == kStereoPCM[frame * 2 + 0]);
        TASK_CHECK(got[frame * 2 + 1] == kStereoPCM[frame * 2 + 1]);
        TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS);
        TASK_CHECK(cur == frame + 1);
    }
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 0);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 14);

    /* Raw internal PCM, read from the start. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    memset(got, 0, sizeof(got));
    framesRead = drwav_read_pcm_frames(&w, 14, got);
    TASK_CHECK(framesRead == 14);
    TASK_CHECK(memcmp(got, kStereoPCM, sizeof(kStereoPCM)) == 0);

    /* f32 output, read from the start. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    memset(f, 0, sizeof(f));
    framesRead = drwav_read_pcm_frames_f32(&w, 14, f);
    TASK_CHECK(framesRead == 14);
    for (frame = 0; frame < 14 * 2; ++frame) {
        TASK_CHECK(float_matches(kStereoPCM[frame], f[frame]));
    }

    drwav_uninit(&w);
    return 0;
}

/* ---------------------------------------------------------------------------
Case 2: seeking, cursor before/after, mid-slnt seeks, backward seeks and end.
*/
static int wavl_stereo_seek(void)
{
    drwav w;
    drwav_uint64 cur = 0;
    drwav_uint64 len = 0;
    drwav_int16 frame[2];
    float fframe[2];
    drwav_uint64 target;

    TASK_CHECK(drwav_init_wavl_memory(&w, kStereo, sizeof(kStereo)) == DRWAV_TRUE);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &len) == DRWAV_SUCCESS && len == 14);

    /* Walk every frame index, including positions inside slnt runs (5..8, 12, 13). */
    for (target = 0; target <= 14; ++target) {
        TASK_CHECK(drwav_seek_to_pcm_frame(&w, target));
        TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == target);

        if (target < 14) {
            TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 1);
            TASK_CHECK(frame[0] == kStereoPCM[target * 2 + 0]);
            TASK_CHECK(frame[1] == kStereoPCM[target * 2 + 1]);
            TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == target + 1);
        } else {
            TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 0);
            TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 14);
        }
    }

    /* Backward seeks. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 13));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 1);
    TASK_CHECK(frame[0] == kStereoPCM[26] && frame[1] == kStereoPCM[27]);
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 3));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 1);
    TASK_CHECK(frame[0] == kStereoPCM[6] && frame[1] == kStereoPCM[7]);
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 6));   /* middle of the 3-frame slnt */
    TASK_CHECK(drwav_read_pcm_frames_f32(&w, 1, fframe) == 1);
    TASK_CHECK(float_matches(kStereoPCM[12], fframe[0]));
    TASK_CHECK(float_matches(kStereoPCM[13], fframe[1]));

    /* Seek past the end is clamped. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 40));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 14);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 0);

    /* NULL buffers advance the position without writing anything. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 4));
    TASK_CHECK(drwav_read_pcm_frames(&w, 3, NULL) == 3);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 7);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 1);
    TASK_CHECK(frame[0] == kStereoPCM[14] && frame[1] == kStereoPCM[15]);  /* frame 7 */
    TASK_CHECK(drwav_read_pcm_frames_f32(&w, 2, NULL) == 2);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 10);

    /* A NULL read that crosses the data/slnt boundary at frame 5 and 9. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 4));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 3, NULL) == 3);   /* 4 data, 5-6 slnt */
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 7);
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 8));
    TASK_CHECK(drwav_read_pcm_frames(&w, 3, NULL) == 3);       /* 8 slnt, 9-10 data */
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 11);
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 2));
    TASK_CHECK(drwav_read_pcm_frames(&w, 2, NULL) == 2);       /* 2-3 data */
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, frame) == 1);
    TASK_CHECK(frame[0] == kStereoPCM[8] && frame[1] == kStereoPCM[9]);   /* frame 4 */
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cur) == DRWAV_SUCCESS && cur == 5);

    drwav_uninit(&w);
    return 0;
}

/* ---------------------------------------------------------------------------
Case 3: short reads split across segment boundaries, vs the full sequential
result; both s16 and f32, plus raw.
*/
static int wavl_stereo_short_reads(void)
{
    drwav w;
    drwav_int16 got[14 * 2];
    drwav_int16 raw[14 * 2];
    float f[14 * 2];
    drwav_uint64 pos = 0;
    drwav_uint64 i;
    static const drwav_uint64 splits[] = {1, 2, 3, 1, 1, 2, 2, 1, 1};

    TASK_CHECK(sizeof(kStereoPCM) / sizeof(kStereoPCM[0]) == 14 * 2);

    /* s16 with an irregular split pattern. */
    TASK_CHECK(drwav_init_wavl_memory(&w, kStereo, sizeof(kStereo)) == DRWAV_TRUE);
    memset(got, 0, sizeof(got));
    for (i = 0; i < sizeof(splits) / sizeof(splits[0]) && pos < 14; ++i) {
        drwav_uint64 want = splits[i];
        if (want > 14 - pos) {
            want = 14 - pos;
        }
        TASK_CHECK(drwav_read_pcm_frames_s16(&w, want, got + pos * 2) == want);
        pos += want;
    }
    TASK_CHECK(pos == 14);
    TASK_CHECK(memcmp(got, kStereoPCM, sizeof(kStereoPCM)) == 0);

    /* Raw with a different split. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    memset(raw, 0, sizeof(raw));
    pos = 0;
    while (pos < 14) {
        drwav_uint64 want = 2;
        if (want > 14 - pos) {
            want = 14 - pos;
        }
        TASK_CHECK(drwav_read_pcm_frames(&w, want, raw + pos * 2) == want);
        pos += want;
    }
    TASK_CHECK(memcmp(raw, kStereoPCM, sizeof(kStereoPCM)) == 0);

    /* f32 in three uneven pulls, crossing slnt/data boundaries. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    memset(f, 0, sizeof(f));
    pos = 0;
    {
        drwav_uint64 n1 = drwav_read_pcm_frames_f32(&w, 5, f + 0);
        drwav_uint64 n2 = drwav_read_pcm_frames_f32(&w, 4, f + 5 * 2);
        drwav_uint64 n3 = drwav_read_pcm_frames_f32(&w, 5, f + 9 * 2);
        TASK_CHECK(n1 == 5 && n2 == 4 && n3 == 5);
    }
    for (i = 0; i < 14 * 2; ++i) {
        TASK_CHECK(float_matches(kStereoPCM[i], f[i]));
    }

    drwav_uninit(&w);
    return 0;
}

/* ---------------------------------------------------------------------------
Case 4: mono timeline, including slnt 0 and a data chunk adjacent to slnt.
*/
static int wavl_mono_timeline(void)
{
    drwav w;
    drwav_int16 got[9];
    float f[9];
    drwav_uint64 len = 0;
    drwav_uint64 frame;

    TASK_CHECK(sizeof(kMonoPCM) / sizeof(kMonoPCM[0]) == 9);

    TASK_CHECK(drwav_init_wavl_memory(&w, kMono, sizeof(kMono)) == DRWAV_TRUE);
    TASK_CHECK(w.channels == 1);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &len) == DRWAV_SUCCESS && len == 9);

    memset(got, 0, sizeof(got));
    for (frame = 0; frame < 9; ++frame) {
        TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got + frame) == 1);
        TASK_CHECK(got[frame] == kMonoPCM[frame]);
    }

    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    TASK_CHECK(drwav_read_pcm_frames_f32(&w, 9, f) == 9);
    for (frame = 0; frame < 9; ++frame) {
        TASK_CHECK(float_matches(kMonoPCM[frame], f[frame]));
    }

    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    TASK_CHECK(drwav_read_pcm_frames(&w, 9, got) == 9);
    TASK_CHECK(memcmp(got, kMonoPCM, sizeof(kMonoPCM)) == 0);

    drwav_uninit(&w);
    return 0;
}

/* ---------------------------------------------------------------------------
Case 5: rejection rules.
*/
static int wavl_rejects(void)
{
    TASK_CHECK(init_fails(kPlainWav, sizeof(kPlainWav)) == 0);
    TASK_CHECK(init_fails(kTopDataAfterWavl, sizeof(kTopDataAfterWavl)) == 0);
    TASK_CHECK(init_fails(kSecondWavl, sizeof(kSecondWavl)) == 0);
    TASK_CHECK(init_fails(kTruncatedChild, sizeof(kTruncatedChild)) == 0);
    TASK_CHECK(init_fails(kNonWholeFrame, sizeof(kNonWholeFrame)) == 0);
    TASK_CHECK(init_fails(kSlntBadSize, sizeof(kSlntBadSize)) == 0);
    TASK_CHECK(init_fails(kIeeeFmt, sizeof(kIeeeFmt)) == 0);
    TASK_CHECK(init_fails(kThreeChannels, sizeof(kThreeChannels)) == 0);

    /* Truncated buffer and NULL arguments. */
    TASK_CHECK(init_fails(kMono, sizeof(kMono) - 1) == 0);
    {
        drwav w;
        TASK_CHECK(drwav_init_wavl_memory(NULL, kStereo, sizeof(kStereo)) == DRWAV_FALSE);
        TASK_CHECK(drwav_init_wavl_memory(&w, NULL, sizeof(kStereo)) == DRWAV_FALSE);
    }

    /* The minimal valid image is accepted and readable. */
    {
        drwav w;
        drwav_int16 sample = 0;
        drwav_uint64 len = 0;
        TASK_CHECK(drwav_init_wavl_memory(&w, kMinimalValid, sizeof(kMinimalValid)) == DRWAV_TRUE);
        TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &len) == DRWAV_SUCCESS && len == 1);
        TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, &sample) == 1 && sample == 1);
        drwav_uninit(&w);
    }

    return 0;
}


const struct task_case task_cases[] = {
    { "WavlTimeline", "stereo_sequential", wavl_stereo_sequential },
    { "WavlTimeline", "stereo_seek",       wavl_stereo_seek },
    { "WavlTimeline", "stereo_short_reads", wavl_stereo_short_reads },
    { "WavlTimeline", "mono_timeline",     wavl_mono_timeline },
    { "WavlTimeline", "rejects",           wavl_rejects },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
