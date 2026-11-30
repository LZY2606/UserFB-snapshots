/*
Regression tests for the opt-in LIST/wavl loader (drwav_init_wavl_memory).

All WAV images are assembled by hand as little-endian bytes. The ground truth for
every timeline is a fully sequential read; seek and arbitrary split reads are then
required to reproduce it sample for sample.
*/

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include "wavl_read.h"
#include "task_support/check.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Tiny growable byte buffer with explicit little-endian encoders.     */
/* ------------------------------------------------------------------ */

typedef struct
{
    unsigned char* p;
    size_t n;
    size_t cap;
} bb;

static void bb_init(bb* b)
{
    b->p = NULL;
    b->n = 0;
    b->cap = 0;
}

static void bb_free(bb* b)
{
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

static void bb_reserve(bb* b, size_t extra)
{
    if (b->n + extra <= b->cap) {
        return;
    }

    size_t ncap = b->cap == 0 ? 64 : b->cap * 2;
    while (ncap < b->n + extra) {
        ncap *= 2;
    }

    unsigned char* np = (unsigned char*)realloc(b->p, ncap);
    assert(np != NULL);  /* OOM in a test builder is an infrastructure failure. */
    b->p = np;
    b->cap = ncap;
}

static void bb_raw(bb* b, const void* data, size_t len)
{
    bb_reserve(b, len);
    memcpy(b->p + b->n, data, len);
    b->n += len;
}

static void bb_fourcc(bb* b, const char s[4])
{
    bb_raw(b, s, 4);
}

static void bb_u8(bb* b, unsigned char v)
{
    bb_reserve(b, 1);
    b->p[b->n++] = v;
}

static void bb_u16(bb* b, unsigned short v)
{
    bb_reserve(b, 2);
    b->p[b->n + 0] = (unsigned char)(v & 0xFF);
    b->p[b->n + 1] = (unsigned char)((v >> 8) & 0xFF);
    b->n += 2;
}

static void bb_u32(bb* b, unsigned int v)
{
    bb_reserve(b, 4);
    b->p[b->n + 0] = (unsigned char)(v & 0xFF);
    b->p[b->n + 1] = (unsigned char)((v >> 8) & 0xFF);
    b->p[b->n + 2] = (unsigned char)((v >> 16) & 0xFF);
    b->p[b->n + 3] = (unsigned char)((v >> 24) & 0xFF);
    b->n += 4;
}

static void bb_s16(bb* b, short v)
{
    bb_u16(b, (unsigned short)v);
}

/* RIFF/WAVE envelope. The RIFF size field is patched on finalize. */
static size_t bb_begin_riff(bb* b)
{
    bb_fourcc(b, "RIFF");
    size_t sizePos = b->n;
    bb_u32(b, 0);
    bb_fourcc(b, "WAVE");
    return sizePos;
}

static void bb_end_riff(bb* b, size_t sizePos)
{
    unsigned int riffSize = (unsigned int)(b->n - 8);
    b->p[sizePos + 0] = (unsigned char)(riffSize & 0xFF);
    b->p[sizePos + 1] = (unsigned char)((riffSize >> 8) & 0xFF);
    b->p[sizePos + 2] = (unsigned char)((riffSize >> 16) & 0xFF);
    b->p[sizePos + 3] = (unsigned char)((riffSize >> 24) & 0xFF);
}

static void bb_fmt(bb* b, unsigned short channels, unsigned int rate)
{
    bb_fourcc(b, "fmt ");
    bb_u32(b, 16);
    bb_u16(b, DR_WAVE_FORMAT_PCM);
    bb_u16(b, channels);
    bb_u32(b, rate);
    bb_u32(b, rate * channels * 2);  /* avg bytes per second */
    bb_u16(b, (unsigned short)(channels * 2));  /* block align */
    bb_u16(b, 16);  /* bits per sample */
}

/* A top-level fmt chunk with explicit parameters, for unsupported-format cases. */
static void bb_fmt_raw(bb* b, unsigned short channels, unsigned int rate,
                       unsigned short bits, unsigned short blockAlign)
{
    bb_fourcc(b, "fmt ");
    bb_u32(b, 16);
    bb_u16(b, DR_WAVE_FORMAT_PCM);
    bb_u16(b, channels);
    bb_u32(b, rate);
    bb_u32(b, rate * blockAlign);
    bb_u16(b, blockAlign);
    bb_u16(b, bits);
}

/* Begin a LIST chunk; returns the offset of its size field for patching. */
static size_t bb_begin_list(bb* b, const char type[4])
{
    bb_fourcc(b, "LIST");
    size_t sizePos = b->n;
    bb_u32(b, 0);
    bb_fourcc(b, type);
    return sizePos;
}

static void bb_end_list(bb* b, size_t sizePos)
{
    /* LIST size covers the 4-byte type and everything after the size field. */
    unsigned int listSize = (unsigned int)(b->n - (sizePos + 4));
    b->p[sizePos + 0] = (unsigned char)(listSize & 0xFF);
    b->p[sizePos + 1] = (unsigned char)((listSize >> 8) & 0xFF);
    b->p[sizePos + 2] = (unsigned char)((listSize >> 16) & 0xFF);
    b->p[sizePos + 3] = (unsigned char)((listSize >> 24) & 0xFF);
}

static void bb_slnt(bb* b, unsigned int frames)
{
    bb_fourcc(b, "slnt");
    bb_u32(b, 4);
    bb_u32(b, frames);
}

/* Append a data subchunk from interleaved s16 samples. */
static void bb_data_s16(bb* b, const short* samples, size_t sampleCount)
{
    size_t i;
    bb_fourcc(b, "data");
    bb_u32(b, (unsigned int)(sampleCount * sizeof(short)));
    for (i = 0; i < sampleCount; ++i) {
        bb_s16(b, samples[i]);
    }
}

/* An unknown subchunk, deliberately odd-length to exercise byte alignment. */
static void bb_junk_odd(bb* b)
{
    bb_fourcc(b, "JUNK");
    bb_u32(b, 3);
    bb_u8(b, 0xAA);
    bb_u8(b, 0xBB);
    bb_u8(b, 0xCC);
    bb_u8(b, 0x00);  /* RIFF padding byte. */
}

/* ------------------------------------------------------------------ */
/* Canonical stereo image matching the API probe.                      */
/* ------------------------------------------------------------------ */

static int build_stereo(bb* b)
{
    static const short d1[] = {8, -9, 240, -120};
    static const short d2[] = {15, -15};
    size_t riffSizePos = bb_begin_riff(b);
    size_t listSizePos;

    bb_fmt(b, 2, 8000);
    listSizePos = bb_begin_list(b, "wavl");
    bb_slnt(b, 1);
    bb_data_s16(b, d1, 4);
    bb_slnt(b, 2);
    bb_slnt(b, 1);
    bb_data_s16(b, d2, 2);
    bb_end_list(b, listSizePos);
    bb_end_riff(b, riffSizePos);
    return 0;
}

static int case_stereo_timeline(void)
{
    bb b;
    drwav w;
    static const short want[14] = {
        0, 0, 8, -9, 240, -120,
        240, -120, 240, -120, 240, -120,
        15, -15
    };
    short got[14];
    float f[14];
    drwav_uint64 cursor = 0;
    drwav_uint64 length = 0;
    size_t i;

    bb_init(&b);
    TASK_CHECK(build_stereo(&b) == 0);

    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));
    TASK_CHECK(w.channels == 2);
    TASK_CHECK(w.sampleRate == 8000);
    TASK_CHECK(w.bitsPerSample == 16);
    TASK_CHECK(w.translatedFormatTag == DR_WAVE_FORMAT_PCM);
    TASK_CHECK(w.totalPCMFrameCount == 7);

    TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &length) == DRWAV_SUCCESS);
    TASK_CHECK(length == 7);

    /* Full sequential s16 read. */
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 7, got) == 7);
    TASK_CHECK(memcmp(got, want, sizeof(got)) == 0);

    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 7);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 0);  /* At end. */

    /* f32 output equals s16 / 32768. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    TASK_CHECK(drwav_read_pcm_frames_f32(&w, 7, f) == 7);
    for (i = 0; i < 14; ++i) {
        TASK_CHECK(fabsf(f[i] - want[i] / 32768.0f) < 1e-7f);
    }

    /* The raw PCM entry point with a real buffer returns native s16 frames verbatim. */
    {
        short raw[14];
        TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
        TASK_CHECK(drwav_read_pcm_frames(&w, 7, raw) == 7);
        TASK_CHECK(memcmp(raw, want, sizeof(raw)) == 0);
    }

    /* Seek into the middle of the held-slnt region: frame 4 == [240,-120]. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 4));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 4);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 2, got) == 2);
    TASK_CHECK(got[0] == 240 && got[1] == -120);
    TASK_CHECK(got[2] == 240 && got[3] == -120);

    /* Backwards seek, then NULL reads must advance the cursor like real reads. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    TASK_CHECK(drwav_read_pcm_frames(&w, 6, NULL) == 6);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 6);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 15 && got[1] == -15);

    /* Seek exactly to the end; the next read yields nothing. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 7));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 7);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 0);

    /* Seeking past the end clamps to the end. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 999));
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 7);

    drwav_uninit(&w);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Mono: leading silence, held runs, consecutive slnt, unknown chunks. */
/* ------------------------------------------------------------------ */

static int build_mono(bb* b)
{
    static const short a[] = {5, 7};
    static const short c[] = {9};
    static const short d[] = {11};
    size_t riffSizePos = bb_begin_riff(b);
    size_t listSizePos;

    bb_fmt(b, 1, 48000);
    listSizePos = bb_begin_list(b, "wavl");
    bb_slnt(b, 2);                 /* leading silence */
    bb_data_s16(b, a, 2);          /* 5, 7 */
    bb_junk_odd(b);                /* skipped, with padding */
    bb_slnt(b, 3);                 /* hold 7 */
    bb_data_s16(b, c, 1);          /* 9 */
    bb_slnt(b, 1);                 /* hold 9 */
    bb_slnt(b, 1);                 /* consecutive slnt, still hold 9 */
    bb_data_s16(b, d, 1);          /* 11 */
    bb_end_list(b, listSizePos);
    bb_end_riff(b, riffSizePos);
    return 0;
}

static int case_mono_timeline(void)
{
    static const short want[11] = {0, 0, 5, 7, 7, 7, 7, 9, 9, 9, 11};
    bb b;
    drwav w;
    short got[11];
    drwav_uint64 cursor = 0;

    bb_init(&b);
    TASK_CHECK(build_mono(&b) == 0);

    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));
    TASK_CHECK(w.channels == 1);
    TASK_CHECK(w.totalPCMFrameCount == 11);

    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 11, got) == 11);
    TASK_CHECK(memcmp(got, want, sizeof(got)) == 0);

    /* Frame 5 sits inside the held run after [5,7]; it must be 7, not zero. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 5));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 7);

    /* Frame 0 is leading silence. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, 0));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 0);

    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 1);

    drwav_uninit(&w);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Sequential read is the ground truth; split reads must reproduce it. */
/* ------------------------------------------------------------------ */

static int build_mixed(bb* b)
{
    static const short p1[] = {1, 2, 3, 4};
    static const short p2[] = {5, 6};
    static const short p3[] = {7, 8, 9, 10};
    size_t riffSizePos = bb_begin_riff(b);
    size_t listSizePos;

    bb_fmt(b, 2, 22050);
    listSizePos = bb_begin_list(b, "wavl");
    bb_data_s16(b, p1, 4);
    bb_slnt(b, 3);                 /* hold [3,4] */
    bb_junk_odd(b);
    bb_data_s16(b, p2, 2);
    bb_slnt(b, 2);                 /* hold [5,6] */
    bb_data_s16(b, p3, 4);
    bb_end_list(b, listSizePos);
    bb_end_riff(b, riffSizePos);
    return 0;
}

static int case_split_reads_match(void)
{
    static const unsigned chunkSizes[] = {1, 2, 3, 5, 7};
    static const size_t chunkCount = sizeof(chunkSizes) / sizeof(chunkSizes[0]);
    bb b;
    drwav w;
    size_t totalFrames = 10;       /* 2 + 3 + 1 + 2 + 2 */
    short* truth;
    size_t ci;

    bb_init(&b);
    TASK_CHECK(build_mixed(&b) == 0);

    truth = (short*)malloc(totalFrames * 2 * sizeof(short));
    TASK_CHECK(truth != NULL);

    /* Ground truth: one sequential read. */
    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));
    TASK_CHECK(w.totalPCMFrameCount == totalFrames);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, totalFrames, truth) == totalFrames);
    drwav_uninit(&w);

    /* Re-open with every chunk size and compare against the ground truth. */
    for (ci = 0; ci < chunkCount; ++ci) {
        unsigned step = chunkSizes[ci];
        short* acc = (short*)calloc(totalFrames * 2, sizeof(short));
        drwav_uint64 off = 0;
        drwav_uint64 got;

        TASK_CHECK(acc != NULL);
        TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));

        while (off < totalFrames) {
            drwav_uint64 want = step;
            if (want > totalFrames - off) {
                want = totalFrames - off;
            }

            got = drwav_read_pcm_frames_s16(&w, step, acc + off * 2);
            TASK_CHECK(got == want);
            off += got;
        }

        TASK_CHECK(off == totalFrames);
        TASK_CHECK(memcmp(acc, truth, totalFrames * 2 * sizeof(short)) == 0);
        TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, acc) == 0);
        drwav_uninit(&w);
        free(acc);
    }

    free(truth);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Per-frame seeks (forward, backward, EOF) match sequential truth.    */
/* ------------------------------------------------------------------ */

static int case_seek_matches_sequential(void)
{
    bb b;
    drwav w;
    const size_t totalFrames = 10;
    short* truth;
    short one[2];
    size_t i;
    /* Deliberately non-monotonic order to exercise backwards seeks. */
    static const long order[] = {9, 0, 6, 3, 8, 1, 5, 4, 7, 2};

    bb_init(&b);
    TASK_CHECK(build_mixed(&b) == 0);

    truth = (short*)malloc(totalFrames * 2 * sizeof(short));
    TASK_CHECK(truth != NULL);

    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, totalFrames, truth) == totalFrames);

    for (i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        long frame = order[i];
        TASK_CHECK(drwav_seek_to_pcm_frame(&w, (drwav_uint64)frame));
        TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, one) == 1);
        TASK_CHECK(one[0] == truth[frame * 2]);
        TASK_CHECK(one[1] == truth[frame * 2 + 1]);
    }

    TASK_CHECK(drwav_seek_to_pcm_frame(&w, totalFrames));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, one) == 0);

    drwav_uninit(&w);
    free(truth);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* NULL-buffer reads advance the position across data and slnt.        */
/* ------------------------------------------------------------------ */

static int case_null_read_advances(void)
{
    bb b;
    drwav w;
    short got[4];
    drwav_uint64 cursor = 0;

    bb_init(&b);
    TASK_CHECK(build_mono(&b) == 0);

    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));

    /* Skip the leading silence and the first data frame. */
    TASK_CHECK(drwav_read_pcm_frames(&w, 3, NULL) == 3);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 3);

    /* Frame 3 is held value 7. */
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 7);

    /* Skip across the rest of the held run and into frame 8 (held 9). */
    TASK_CHECK(drwav_read_pcm_frames_f32(&w, 4, NULL) == 4);
    TASK_CHECK(drwav_get_cursor_in_pcm_frames(&w, &cursor) == DRWAV_SUCCESS);
    TASK_CHECK(cursor == 8);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 9);

    drwav_uninit(&w);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* A very long slnt must not require a proportionally large buffer.    */
/* ------------------------------------------------------------------ */

static int case_long_slnt_is_constant_size(void)
{
    static const short head[] = {41};
    static const short tail[] = {42};
    const unsigned long long held = 100000000ULL;  /* 100M repeated frames */
    const drwav_uint64 total = 1 + held + 1;
    bb b;
    drwav w;
    short got[2];
    drwav_uint64 length = 0;
    size_t riffSizePos;
    size_t listSizePos;

    bb_init(&b);
    riffSizePos = bb_begin_riff(&b);

    bb_fmt(&b, 1, 8000);
    listSizePos = bb_begin_list(&b, "wavl");
    bb_data_s16(&b, head, 1);
    bb_slnt(&b, (unsigned int)held);
    bb_data_s16(&b, tail, 1);
    bb_end_list(&b, listSizePos);
    bb_end_riff(&b, riffSizePos);

    TASK_CHECK(drwav_init_wavl_memory(&w, b.p, b.n));
    TASK_CHECK(w.totalPCMFrameCount == total);
    TASK_CHECK(drwav_get_length_in_pcm_frames(&w, &length) == DRWAV_SUCCESS);
    TASK_CHECK(length == total);

    /* First frame is real data. */
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 41);

    /* Deep inside the held run: still 41, reached without materializing it. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, held / 2));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 41);

    /* Last frame is the trailing data. */
    TASK_CHECK(drwav_seek_to_pcm_frame(&w, total - 1));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 1);
    TASK_CHECK(got[0] == 42);

    TASK_CHECK(drwav_seek_to_pcm_frame(&w, total));
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 1, got) == 0);

    drwav_uninit(&w);
    bb_free(&b);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Malformed images must be rejected; ordinary WAV still uses its path. */
/* ------------------------------------------------------------------ */

static int case_rejects_malformed(void)
{
    bb good;
    drwav w;

    bb_init(&good);
    TASK_CHECK(build_stereo(&good) == 0);

    /* Truncating the file by one byte cuts the final subchunk. */
    TASK_CHECK(!drwav_init_wavl_memory(&w, good.p, good.n - 1));

    {
        bb m;
        static const short d[] = {1, 2};
        size_t rp;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt(&m, 2, 8000);
        bb_data_s16(&m, d, 2);                 /* top-level data -> not a wavl file */
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        bb m;
        size_t rp, l1, l2;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt(&m, 2, 8000);
        l1 = bb_begin_list(&m, "wavl");
        bb_slnt(&m, 1);
        bb_end_list(&m, l1);
        l2 = bb_begin_list(&m, "wavl");       /* second wavl -> reject */
        bb_slnt(&m, 1);
        bb_end_list(&m, l2);
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        bb m;
        size_t rp, lp, i;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt(&m, 2, 8000);
        lp = bb_begin_list(&m, "wavl");
        bb_fourcc(&m, "data");
        bb_u32(&m, 6);                         /* even size, but 6 % 4 != 0 -> partial frame */
        for (i = 0; i < 6; ++i) {
            bb_u8(&m, (unsigned char)i);
        }
        bb_end_list(&m, lp);
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        bb m;
        size_t rp, lp;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt(&m, 1, 8000);
        lp = bb_begin_list(&m, "wavl");
        bb_fourcc(&m, "slnt");
        bb_u32(&m, 2);                         /* slnt body must be exactly 4 bytes */
        bb_u16(&m, 1);
        bb_end_list(&m, lp);
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        bb m;
        size_t rp, lp;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt_raw(&m, 3, 8000, 16, 6);        /* 3 channels are unsupported */
        lp = bb_begin_list(&m, "wavl");
        bb_slnt(&m, 1);
        bb_end_list(&m, lp);
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        bb m;
        size_t rp, lp;
        bb_init(&m);
        rp = bb_begin_riff(&m);
        bb_fmt_raw(&m, 1, 8000, 8, 1);         /* 8-bit PCM is unsupported */
        lp = bb_begin_list(&m, "wavl");
        bb_slnt(&m, 1);
        bb_end_list(&m, lp);
        bb_end_riff(&m, rp);
        TASK_CHECK(!drwav_init_wavl_memory(&w, m.p, m.n));
        bb_free(&m);
    }

    {
        /*
        A subchunk header truncated to 4 bytes at the very end of the buffer. The
        LIST/RIFF sizes are even and internally consistent, so parsing reaches the
        wavl loop and fails there when the partial header cannot supply 8 bytes.
        */
        static const unsigned char img[] = {
            'R','I','F','F', 56,0,0,0, 'W','A','V','E',
            'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x40,0x1f,0,0, 0x00,0x7d,0,0, 2,0, 16,0,
            'L','I','S','T', 20,0,0,0, 'w','a','v','l',
            's','l','n','t', 4,0,0,0, 1,0,0,0,
            'd','a','t', 0x00
        };
        TASK_CHECK(!drwav_init_wavl_memory(&w, img, sizeof(img)));
    }

    bb_free(&good);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Plain WAV keeps working through the original drwav_init_memory.     */
/* ------------------------------------------------------------------ */

static int case_plain_wav_unchanged(void)
{
    static const short samples[4] = {3, 5, -17, 19};
    bb b;
    drwav w;
    short got[4];
    size_t rp;

    bb_init(&b);
    rp = bb_begin_riff(&b);

    bb_fmt(&b, 2, 8000);
    bb_data_s16(&b, samples, 4);
    bb_end_riff(&b, rp);

    TASK_CHECK(drwav_init_memory(&w, b.p, b.n, NULL));
    TASK_CHECK(w.channels == 2);
    TASK_CHECK(w.totalPCMFrameCount == 2);
    TASK_CHECK(drwav_read_pcm_frames_s16(&w, 2, got) == 2);
    TASK_CHECK(memcmp(got, samples, sizeof(samples)) == 0);
    drwav_uninit(&w);

    bb_free(&b);
    return 0;
}

const struct task_case task_cases[] = {
    {"WavlTimeline", "stereo_hold_and_silence", case_stereo_timeline},
    {"WavlTimeline", "mono_hold_unknown_skip",  case_mono_timeline},
    {"WavlTimeline", "split_reads_match",       case_split_reads_match},
    {"WavlTimeline", "seek_matches_sequential", case_seek_matches_sequential},
    {"WavlTimeline", "null_read_advances",      case_null_read_advances},
    {"WavlTimeline", "long_slnt_constant_size", case_long_slnt_is_constant_size},
    {"WavlTimeline", "rejects_malformed",       case_rejects_malformed},
    {"WavlTimeline", "plain_wav_unchanged",     case_plain_wav_unchanged},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
