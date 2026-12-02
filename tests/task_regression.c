/* Regression tests for the opt-in "wavl" LIST reader. */
#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include "wavl_read.h"
#include "task_support/check.h"

#include <math.h>
#include <string.h>

/*
Image A: stereo 16-bit, 8000 Hz. It exercises a leading "slnt", an unknown
sub-chunk (odd sized, with padding), two consecutive "slnt" sub-chunks, several
"data" sub-chunks and the change-over from held frame to new data.

Timeline (11 frames):
  f0        slnt 1  -> (0, 0)
  f1,f2     data 2  -> (8,-9), (240,-120)
            junk 3  -> skipped
  f3,f4     slnt 2  -> (240,-120), (240,-120)
  f5        slnt 1  -> (240,-120)
  f6        data 1  -> (15,-15)
  f7,f8     data 2  -> (100,-100), (7,-7)
  f9        slnt 1  -> (7,-7)
  f10       data 1  -> (-5, 5)
*/
static const unsigned char kImageA[] = {
    'R','I','F','F', 156,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'L','I','S','T', 120,0,0,0, 'w','a','v','l',
    's','l','n','t', 4,0,0,0, 1,0,0,0,
    'd','a','t','a', 8,0,0,0, 8,0, 0xf7,0xff, 0xf0,0, 0x88,0xff,
    'j','u','n','k', 3,0,0,0, 1,2,3, 0,
    's','l','n','t', 4,0,0,0, 2,0,0,0,
    's','l','n','t', 4,0,0,0, 1,0,0,0,
    'd','a','t','a', 4,0,0,0, 15,0, 0xf1,0xff,
    'd','a','t','a', 8,0,0,0, 0x64,0, 0x9c,0xff, 7,0, 0xf9,0xff,
    's','l','n','t', 4,0,0,0, 1,0,0,0,
    'd','a','t','a', 4,0,0,0, 0xfb,0xff, 5,0
};

static const drwav_int16 kExpectedA[] = {
     0,    0,      /* f0  */
     8,   -9,      /* f1  */
   240, -120,     /* f2  */
   240, -120,     /* f3  */
   240, -120,     /* f4  */
   240, -120,     /* f5  */
    15,  -15,     /* f6  */
   100, -100,     /* f7  */
     7,   -7,     /* f8  */
     7,   -7,     /* f9  */
    -5,    5      /* f10 */
};

/*
Image B: mono 16-bit, 8000 Hz, starting in "slnt". A "slnt" declaring 0 frames
at the end contributes nothing.

Timeline (10 frames): 0,0,5,-6,7,7,7,7,8,-9
*/
static const unsigned char kImageB[] = {
    'R','I','F','F', 102,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 1,0, 0x40,0x1f,0,0, 0x40,0x1f,0,0, 2,0, 16,0,
    'L','I','S','T', 66,0,0,0, 'w','a','v','l',
    's','l','n','t', 4,0,0,0, 2,0,0,0,
    'd','a','t','a', 6,0,0,0, 5,0, 0xfa,0xff, 7,0,
    's','l','n','t', 4,0,0,0, 3,0,0,0,
    'd','a','t','a', 4,0,0,0, 8,0, 0xf7,0xff,
    's','l','n','t', 4,0,0,0, 0,0,0,0
};

static const drwav_int16 kExpectedB[] = {
    0, 0, 5, -6, 7, 7, 7, 7, 8, -9
};

/*
Image C: stereo with a "slnt" declaring 5,000,000 frames. Its timeline is
5,000,002 frames long, but no buffer of that size may be allocated.

Timeline:
  f0                data 1 -> (1234, -1234)
  f1 .. f5,000,000   slnt    -> (1234, -1234) each
  f5,000,001        data 1 -> (4321, -4321)
*/
static const unsigned char kImageC[] = {
    'R','I','F','F', 76,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'L','I','S','T', 40,0,0,0, 'w','a','v','l',
    'd','a','t','a', 4,0,0,0, 0xd2,0x04, 0x2e,0xfb,
    's','l','n','t', 4,0,0,0, 0x40,0x4b,0x4c,0x00,
    'd','a','t','a', 4,0,0,0, 0xe1,0x10, 0x1f,0xef
};

/* A plain WAV with a top-level "data" chunk - must keep using drwav_init_memory(). */
static const unsigned char kPlainWav[] = {
    'R','I','F','F', 44,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'd','a','t','a', 8,0,0,0, 1,0, 2,0, 3,0, 4,0
};

/* Top-level "data" alongside a "wavl" LIST - rejected. */
static const unsigned char kTopLevelData[] = {
    'R','I','F','F', 64,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'L','I','S','T', 16,0,0,0, 'w','a','v','l',
    'd','a','t','a', 4,0,0,0, 1,0, 2,0,
    'd','a','t','a', 4,0,0,0, 9,0, 10,0
};

/* Two "wavl" LISTs - rejected. */
static const unsigned char kTwoWavl[] = {
    'R','I','F','F', 76,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'L','I','S','T', 16,0,0,0, 'w','a','v','l',
    'd','a','t','a', 4,0,0,0, 1,0, 2,0,
    'L','I','S','T', 16,0,0,0, 'w','a','v','l',
    'd','a','t','a', 4,0,0,0, 3,0, 4,0
};

/*
The last sub-chunk declares 100 bytes of body but only 2 fit in the LIST. The
RIFF and LIST sizes are otherwise honest so the failure is specifically the
truncated final sub-chunk.
*/
static const unsigned char kTruncatedSubchunk[] = {
    'R','I','F','F', 50,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 1,0, 0x40,0x1f,0,0, 0x40,0x1f,0,0, 2,0, 16,0,
    'L','I','S','T', 14,0,0,0, 'w','a','v','l',
    'd','a','t','a', 100,0,0,0, 5,0
};

/* "slnt" must contain exactly one uint32. */
static const unsigned char kBadSlntSize[] = {
    'R','I','F','F', 56,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 1,0, 0x80,0x3e,0,0, 0x80,0x3e,0,0, 2,0, 16,0,
    'L','I','S','T', 20,0,0,0, 'w','a','v','l',
    's','l','n','t', 8,0,0,0, 1,0,0,0, 2,0,0,0
};

/* A zero-length "slnt" is likewise not a valid frame-count sub-chunk. */
static const unsigned char kEmptySlnt[] = {
    'R','I','F','F', 48,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 1,0, 0x40,0x1f,0,0, 0x40,0x1f,0,0, 2,0, 16,0,
    'L','I','S','T', 12,0,0,0, 'w','a','v','l',
    's','l','n','t', 0,0,0,0
};

/* Stereo "data" with 6 bytes is not a whole frame. */
static const unsigned char kPartialFrame[] = {
    'R','I','F','F', 54,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 2,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 4,0, 16,0,
    'L','I','S','T', 18,0,0,0, 'w','a','v','l',
    'd','a','t','a', 6,0,0,0, 1,0, 2,0, 3,0
};

/* 8-bit PCM is out of scope. */
static const unsigned char kEightBit[] = {
    'R','I','F','F', 50,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 1,0, 0x40,0x1f,0,0, 0x40,0x1f,0,0, 1,0, 8,0,
    'L','I','S','T', 14,0,0,0, 'w','a','v','l',
    'd','a','t','a', 2,0,0,0, 1,2
};

/* Three channels are out of scope. */
static const unsigned char kThreeChannels[] = {
    'R','I','F','F', 54,0,0,0, 'W','A','V','E',
    'f','m','t',' ', 16,0,0,0,
      1,0, 3,0, 0x40,0x1f,0,0, 0x80,0xbb,0,0, 6,0, 16,0,
    'L','I','S','T', 18,0,0,0, 'w','a','v','l',
    'd','a','t','a', 6,0,0,0, 1,0, 2,0, 3,0
};

static int check_cursor(drwav* pWav, drwav_uint64 expected)
{
    drwav_uint64 cursor = 12345;
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(pWav, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == expected);
    return 0;
}

/* Reads the whole timeline of a file in fixed-size pieces and validates it. */
static int check_split_reads(const unsigned char* image, size_t imageSize, drwav_uint16 channels,
                             const drwav_int16* want, drwav_uint64 totalFrames,
                             const drwav_uint64* sizes, unsigned int sizeCount)
{
    drwav wav;
    drwav_int16 frameBuf[64];
    drwav_uint64 framesRead = 0;
    unsigned int iteration = 0;

    TASK_CHECK(drwav_init_wavl_memory(&wav, image, imageSize) == DRWAV_TRUE);
    TASK_CHECK(wav.channels == channels);
    TASK_CHECK(wav.totalPCMFrameCount == totalFrames);

    while (framesRead < totalFrames) {
        drwav_uint64 chunk = sizes[iteration % sizeCount];
        drwav_uint64 got;
        drwav_uint64 expect;

        if (chunk == 0) {
            chunk = 1;
        }

        expect = totalFrames - framesRead;
        if (chunk > expect) {
            chunk = expect;
        }
        if (chunk > 32) {
            chunk = 32;
        }

        got = drwav_read_pcm_frames_s16(&wav, chunk, frameBuf);
        TASK_CHECK(got == chunk);
        TASK_CHECK(memcmp(frameBuf, want + framesRead * channels,
                          (size_t)(chunk * channels * sizeof(drwav_int16))) == 0);

        framesRead += got;
        TASK_CHECK(check_cursor(&wav, framesRead) == 0);
        iteration += 1;
    }

    TASK_CHECK(framesRead == totalFrames);
    TASK_CHECK(check_cursor(&wav, totalFrames) == 0);
    drwav_uninit(&wav);

    return 0;
}

static int case_stereo_timeline(void)
{
    drwav wav;
    drwav_int16 pcm[2 * 11];
    float f32[2 * 11];
    unsigned int i;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kImageA, sizeof(kImageA)) == DRWAV_TRUE);
    TASK_CHECK(wav.channels == 2);
    TASK_CHECK(wav.sampleRate == 8000);
    TASK_CHECK(wav.bitsPerSample == 16);
    TASK_CHECK(wav.totalPCMFrameCount == 11);

    {
        drwav_uint64 length = 0;
        TASK_CHECK(drwav_get_length_in_pcm_frames(&wav, &length) == DRWAV_SUCCESS);
        TASK_CHECK(length == 11);
    }

    /* Whole timeline through the default (raw) read path. */
    TASK_CHECK(drwav_read_pcm_frames(&wav, 11, pcm) == 11);
    TASK_CHECK(memcmp(pcm, kExpectedA, sizeof(kExpectedA)) == 0);
    TASK_CHECK(check_cursor(&wav, 11) == 0);

    /* Whole timeline through the s16 path. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 0) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 0) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 11, pcm) == 11);
    TASK_CHECK(memcmp(pcm, kExpectedA, sizeof(kExpectedA)) == 0);

    /* Whole timeline through the f32 path. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 0) == DRWAV_TRUE);
    TASK_CHECK(drwav_read_pcm_frames_f32(&wav, 11, f32) == 11);
    for (i = 0; i < 2 * 11; ++i) {
        TASK_CHECK(fabsf(f32[i] - (float)kExpectedA[i] / 32768.0f) < 1e-6f);
    }

    /* A NULL output buffer must still advance the position. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 0) == DRWAV_TRUE);
    TASK_CHECK(drwav_read_pcm_frames(&wav, 5, NULL) == 5);
    TASK_CHECK(check_cursor(&wav, 5) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 1);
    TASK_CHECK(pcm[0] == kExpectedA[2 * 5 + 0]);
    TASK_CHECK(pcm[1] == kExpectedA[2 * 5 + 1]);
    TASK_CHECK(check_cursor(&wav, 6) == 0);

    /* Seek into the middle of a "slnt" run: the held frame stays. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 4) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 4) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, pcm) == 2);
    TASK_CHECK(memcmp(pcm, kExpectedA + 2 * 4, 2 * 2 * sizeof(drwav_int16)) == 0);

    /* Backwards seek across the slnt/data boundary. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 1) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 1) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 6, pcm) == 6);
    TASK_CHECK(memcmp(pcm, kExpectedA + 2 * 1, 6 * 2 * sizeof(drwav_int16)) == 0);
    TASK_CHECK(check_cursor(&wav, 7) == 0);

    /* Forward seek from the middle. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 9) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 9) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, pcm) == 2);
    TASK_CHECK(memcmp(pcm, kExpectedA + 2 * 9, 2 * 2 * sizeof(drwav_int16)) == 0);

    /* Seeking exactly to the end. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 11) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 11) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 0);

    drwav_uninit(&wav);
    return 0;
}

static int case_arbitrary_splits(void)
{
    static const drwav_uint64 sizes1[] = {1, 2, 3, 5, 7, 13};
    static const drwav_uint64 sizes2[] = {4, 1, 6, 2, 1, 1, 3};

    TASK_CHECK(check_split_reads(kImageA, sizeof(kImageA), 2, kExpectedA, 11,
                                 sizes1, (unsigned int)(sizeof(sizes1)/sizeof(sizes1[0]))) == 0);
    TASK_CHECK(check_split_reads(kImageA, sizeof(kImageA), 2, kExpectedA, 11,
                                 sizes2, (unsigned int)(sizeof(sizes2)/sizeof(sizes2[0]))) == 0);
    return 0;
}

static int case_mono_leading_slnt(void)
{
    drwav wav;
    drwav_int16 pcm[10];
    float f32[10];
    unsigned int i;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kImageB, sizeof(kImageB)) == DRWAV_TRUE);
    TASK_CHECK(wav.channels == 1);
    TASK_CHECK(wav.sampleRate == 8000);
    TASK_CHECK(wav.totalPCMFrameCount == 10);   /* Includes leading and trailing slnt. */

    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 10, pcm) == 10);
    TASK_CHECK(memcmp(pcm, kExpectedB, sizeof(kExpectedB)) == 0);
    TASK_CHECK(check_cursor(&wav, 10) == 0);

    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 0) == DRWAV_TRUE);
    TASK_CHECK(drwav_read_pcm_frames_f32(&wav, 10, f32) == 10);
    for (i = 0; i < 10; ++i) {
        TASK_CHECK(fabsf(f32[i] - (float)kExpectedB[i] / 32768.0f) < 1e-6f);
    }

    /* Seek inside the three-frame slnt run. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 5) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 5) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 3, pcm) == 3);
    TASK_CHECK(pcm[0] == 7 && pcm[1] == 7 && pcm[2] == 7);

    /* Backwards seek into the leading silence. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 2) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 2) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 5, pcm) == 5);
    TASK_CHECK(memcmp(pcm, kExpectedB + 2, 5 * sizeof(drwav_int16)) == 0);

    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 10) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 10) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 0);

    drwav_uninit(&wav);
    return 0;
}

static int case_long_slnt(void)
{
    drwav wav;
    drwav_int16 pcm[4];
    drwav_uint64 length = 0;

    TASK_CHECK(drwav_init_wavl_memory(&wav, kImageC, sizeof(kImageC)) == DRWAV_TRUE);
    TASK_CHECK(wav.channels == 2);
    TASK_CHECK(wav.totalPCMFrameCount == 5000002);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&wav, &length) == DRWAV_SUCCESS);
    TASK_CHECK(length == 5000002);

    /* First data frame, then the slnt-held frame. */
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, pcm) == 2);
    TASK_CHECK(pcm[0] == 1234 && pcm[1] == -1234);
    TASK_CHECK(pcm[2] == 1234 && pcm[3] == -1234);

    /* Jump near the end of the huge slnt without allocating anything for it. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 5000000) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 5000000) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, pcm) == 2);
    TASK_CHECK(pcm[0] == 1234 && pcm[1] == -1234);
    TASK_CHECK(pcm[2] == 4321 && pcm[3] == -4321);
    TASK_CHECK(check_cursor(&wav, 5000002) == 0);

    /* Backwards seek into the slnt. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 1) == DRWAV_TRUE);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 1);
    TASK_CHECK(pcm[0] == 1234 && pcm[1] == -1234);

    /* Position exactly at the end. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 5000002) == DRWAV_TRUE);
    TASK_CHECK(check_cursor(&wav, 5000002) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 0);

    /* A NULL read over the whole slnt advances the position cheaply. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&wav, 0) == DRWAV_TRUE);
    TASK_CHECK(drwav_read_pcm_frames(&wav, 5000000, NULL) == 5000000);
    TASK_CHECK(check_cursor(&wav, 5000000) == 0);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 1, pcm) == 1);
    TASK_CHECK(pcm[0] == 1234 && pcm[1] == -1234);

    drwav_uninit(&wav);
    return 0;
}

static int case_invalid_files(void)
{
    drwav wav;
    drwav_int16 pcm[4];

    /* A plain WAV is not a wavl file; the regular entry point still handles it. */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kPlainWav, sizeof(kPlainWav)) == DRWAV_FALSE);
    TASK_CHECK(drwav_init_memory(&wav, kPlainWav, sizeof(kPlainWav), NULL) == DRWAV_TRUE);
    TASK_CHECK(wav.channels == 2 && wav.totalPCMFrameCount == 2);
    TASK_CHECK(drwav_read_pcm_frames_s16(&wav, 2, pcm) == 2);
    TASK_CHECK(pcm[0] == 1 && pcm[1] == 2 && pcm[2] == 3 && pcm[3] == 4);
    drwav_uninit(&wav);

    /* Rejected layouts and malformed sub-chunks. */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kTopLevelData, sizeof(kTopLevelData)) == DRWAV_FALSE);   /* top-level data */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kTwoWavl, sizeof(kTwoWavl)) == DRWAV_FALSE);            /* second wavl */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kTruncatedSubchunk, sizeof(kTruncatedSubchunk)) == DRWAV_FALSE); /* truncated last sub-chunk */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kBadSlntSize, sizeof(kBadSlntSize)) == DRWAV_FALSE);     /* slnt size != 4 */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kEmptySlnt, sizeof(kEmptySlnt)) == DRWAV_FALSE);         /* slnt size == 0 */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kPartialFrame, sizeof(kPartialFrame)) == DRWAV_FALSE);   /* data not whole frames */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kEightBit, sizeof(kEightBit)) == DRWAV_FALSE);           /* not PCM16 */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kThreeChannels, sizeof(kThreeChannels)) == DRWAV_FALSE); /* not mono/stereo */

    /* A truncated file body is rejected too. */
    TASK_CHECK(drwav_init_wavl_memory(&wav, kImageA, sizeof(kImageA) - 1) == DRWAV_FALSE);

    /* Null arguments. */
    TASK_CHECK(drwav_init_wavl_memory(&wav, NULL, 100) == DRWAV_FALSE);
    TASK_CHECK(drwav_init_wavl_memory(NULL, kImageA, sizeof(kImageA)) == DRWAV_FALSE);
    TASK_CHECK(drwav_init_wavl_memory(&wav, kImageA, 0) == DRWAV_FALSE);

    return 0;
}

const struct task_case task_cases[] = {
    { "WavlTimeline", "stereo_timeline",     case_stereo_timeline },
    { "WavlTimeline", "arbitrary_splits",    case_arbitrary_splits },
    { "WavlTimeline", "mono_leading_slnt",   case_mono_leading_slnt },
    { "WavlTimeline", "long_slnt",           case_long_slnt },
    { "WavlTimeline", "invalid_files",       case_invalid_files }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
