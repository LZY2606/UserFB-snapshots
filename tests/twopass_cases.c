/*
    Two-pass test suite for minih264's measurement + constant-QP planner.

    Registered with task_support/check.h. Four groups:
      measurement : pass-1 per-MB accounting, C/H, identity hash, file I/O
      planner     : QP minimality, I/P feedback, budgets, zero-complexity,
                    saturation, error handling
      replay      : two-pass round-trip through real encode + h264bsd decode
      compat      : legacy/byte-compat, error rejection, retry, padding

    Everything is generated in-process; no external assets or tools.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <unistd.h>
#include <sys/wait.h>

/* The encoder's NEON/SSE paths require 8-byte aligned input pixel planes. */
#if defined(_MSC_VER)
#  define TP_ALIGN8 __declspec(align(8))
#else
#  define TP_ALIGN8 __attribute__((aligned(8)))
#endif

#include "check.h"
#include "minih264e.h"
#include "minih264e_2pass.h"
#include "h264bsd_decoder.h"

/* ---------------------------------------------------------------------- */
/*  Synthetic sources                                                     */
/* ---------------------------------------------------------------------- */

typedef struct
{
    int w, h, frames;
    /* per-frame generator kind; cycling pattern of the requested scenes */
    int kind;               /* 0 flat, 1 motion-texture, 2 scene-switch, 3 mixed */
} src_desc_t;

static uint32_t rng_next(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* Fill `pix` (I420, tightly packed) with frame `f`. */
static void gen_frame(unsigned char *pix, int w, int h, int f, int kind)
{
    int x, y, cw = w / 2, ch = h / 2;
    int scene = (kind == 2) ? (f / 4) : 0;
    uint32_t seed = (uint32_t)(0x9e3779b9u * (uint32_t)(f / 4 + 1)) ^ 0x1234u;
    if (kind == 0)
    {
        /* flat mid-grey, with a tiny moving dark square */
        memset(pix, 128, (size_t)w * h);
        for (y = 8; y < 24; y++)
            for (x = 8 + ((f * 3) % (w - 32)); x < 24 + ((f * 3) % (w - 32)); x++)
                pix[y * w + x] = 64;
        memset(pix + (size_t)w * h, 128, (size_t)cw * ch * 2);
        return;
    }
    if (kind == 2)
        seed ^= (uint32_t)(scene * 2654435761u);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            int v;
            if (kind == 1)
            {
                /* high-frequency moving texture: dense residuals */
                v = (int)((x * 13 + y * 7 + f * 31) ^ ((x * 5) >> 1)) & 255;
            }
            else if (kind == 2)
            {
                /* hard scene cuts: flat plate colour changes every 4 frames */
                v = ((scene * 73) + ((x ^ y) & 7)) & 255;
                if ((x / 8 + y / 8) & 1) v = 255 - v;
            }
            else /* mixed */
            {
                if (f < 4) v = 90 + (x + y + f) % 5;          /* flat-ish */
                else if (f < 10) v = (x * 9 + y * 3 + f * 21) & 255; /* texture */
                else v = ((f * 53) + ((x ^ y) & 3)) & 255;    /* switch */
            }
            pix[y * w + x] = (unsigned char)v;
        }
    for (y = 0; y < ch; y++)
        for (x = 0; x < cw; x++)
        {
            uint32_t r = rng_next(&seed);
            int uv;
            if (kind == 1) uv = (int)(r & 255);
            else if (kind == 2) uv = (scene * 41 + x + y) & 255;
            else uv = 128 + ((x + y + f) & 15);
            pix[(size_t)w * h + (size_t)y * cw + x] = (unsigned char)uv;
            pix[(size_t)w * h + (size_t)cw * ch + (size_t)y * cw + x] =
                (unsigned char)((~uv) & 255);
        }
}

/* A YUV descriptor over a tightly packed buffer. */
static void yuv_wrap(H264E_io_yuv_t *y, unsigned char *pix, int w, int h)
{
    y->yuv[0] = pix;
    y->yuv[1] = pix + (size_t)w * h;
    y->yuv[2] = pix + (size_t)w * h + (size_t)(w / 2) * (h / 2);
    y->stride[0] = w;
    y->stride[1] = w / 2;
    y->stride[2] = w / 2;
}

/* ---------------------------------------------------------------------- */
/*  Encoder helper                                                        */
/* ---------------------------------------------------------------------- */

typedef struct
{
    H264E_create_param_t par;
    int sizeof_persist, sizeof_scratch;
    void *mem_enc, *mem_scratch;
    H264E_persist_t *enc;
    H264E_scratch_t *scratch;
} tp_enc_t;

static int tp_enc_open(tp_enc_t *e, int w, int h, int gop, int fine_rc)
{
    memset(e, 0, sizeof(*e));
    e->par.width = w;
    e->par.height = h;
    e->par.gop = gop;
    e->par.num_layers = 1;
    e->par.fine_rate_control_flag = fine_rc;
    e->par.const_input_flag = 1;
    if (H264E_sizeof(&e->par, &e->sizeof_persist, &e->sizeof_scratch))
        return 1;
    e->mem_enc = calloc(1, (size_t)e->sizeof_persist);
    e->mem_scratch = calloc(1, (size_t)e->sizeof_scratch + 64);
    if (!e->mem_enc || !e->mem_scratch)
        return 2;
    e->enc = (H264E_persist_t *)e->mem_enc;
    e->scratch = (H264E_scratch_t *)e->mem_scratch;
    if (H264E_init(e->enc, &e->par))
        return 3;
    return 0;
}

static void tp_enc_close(tp_enc_t *e)
{
    free(e->mem_enc);
    free(e->mem_scratch);
    memset(e, 0, sizeof(*e));
}

/* ---------------------------------------------------------------------- */
/*  Test-local string helpers                                             */
/* ---------------------------------------------------------------------- */

/* "frame" line parse helper for crafted tables */
static int make_stats_with(const char *text, minih264e_2pass_stats_t *s)
{
    FILE *f = fopen(".twopass_tmp_stats.txt", "wb");
    size_t n;
    if (!f) return 1;
    n = fwrite(text, 1, strlen(text), f);
    fclose(f);
    if (n != strlen(text)) return 2;
    return minih264e_2pass_stats_read(".twopass_tmp_stats.txt", s);
}

/* ====================================================================== */
/*  MEASUREMENT group                                                     */
/* ====================================================================== */

/*
 * Directly verifies that a plane-hash ignores stride padding: build two
 * descriptors whose valid pixels are identical but whose strides differ.
 */
static int case_hash_padding(void)
{
    enum { W = 64, H = 48 };
    static unsigned char buf_a[W * H * 3 / 2];
    static unsigned char buf_b[(W + 16) * H + 2 * (W / 2 + 8) * (H / 2)];
    H264E_io_yuv_t ya, yb;
    int x, y;
    unsigned char *au, *av, *bu, *bv;

    /* buf_a: tightly packed I420 */
    au = buf_a + W * H;
    av = au + (W / 2) * (H / 2);
    /* buf_b: luma rows stride W+16, chroma rows stride W/2+8 */
    bu = buf_b + (W + 16) * H;
    bv = bu + (W / 2 + 8) * (H / 2);

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
        {
            unsigned char v = (unsigned char)(x * 3 + y * 5);
            buf_a[y * W + x] = v;
            buf_b[y * (W + 16) + x] = v;
        }
    for (y = 0; y < H / 2; y++)
        for (x = 0; x < W / 2; x++)
        {
            unsigned char u = (unsigned char)(x * 7 + y * 11);
            unsigned char v = (unsigned char)(x * 5 + y * 3 + 1);
            au[y * (W / 2) + x] = u;
            av[y * (W / 2) + x] = v;
            bu[y * (W / 2 + 8) + x] = u;
            bv[y * (W / 2 + 8) + x] = v;
        }
    /* poison every padding byte of buf_b with values unlike the pixels */
    memset(buf_b, 0xEE, sizeof(buf_b));
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            buf_b[y * (W + 16) + x] = buf_a[y * W + x];
    for (y = 0; y < H / 2; y++)
        for (x = 0; x < W / 2; x++)
        {
            bu[y * (W / 2 + 8) + x] = au[y * (W / 2) + x];
            bv[y * (W / 2 + 8) + x] = av[y * (W / 2) + x];
        }

    ya.yuv[0] = buf_a; ya.stride[0] = W;
    ya.yuv[1] = au; ya.stride[1] = W / 2;
    ya.yuv[2] = av; ya.stride[2] = W / 2;

    yb.yuv[0] = buf_b; yb.stride[0] = W + 16;
    yb.yuv[1] = bu; yb.stride[1] = W / 2 + 8;
    yb.yuv[2] = bv; yb.stride[2] = W / 2 + 8;

    TASK_CHECK(minih264e_2pass_pixel_hash(&ya, W, H) ==
               minih264e_2pass_pixel_hash(&yb, W, H));

    /* Any single valid-pixel change must alter the hash. */
    buf_a[10 * W + 10] ^= 1;
    TASK_CHECK(minih264e_2pass_pixel_hash(&ya, W, H) !=
               minih264e_2pass_pixel_hash(&yb, W, H));
    buf_a[10 * W + 10] ^= 1;

    /* A padding byte change must NOT alter the hash. */
    buf_b[3 * (W + 16) + W + 1] ^= 0xFF;
    TASK_CHECK(minih264e_2pass_pixel_hash(&ya, W, H) ==
               minih264e_2pass_pixel_hash(&yb, W, H));
    return 0;
}

/*
 * Computes C and H from a real encode and checks the identities:
 *   H == bytes*8 - sum(bits_mb)   (non-negative; enforced by finish)
 *   at constant QP, C == s(QP) * sum(bits_mb)
 * Also checks that every macroblock's QP equals the constant QP.
 */
static int case_c_h_identity(void)
{
    enum { W = 128, H = 96 };
    static TP_ALIGN8 unsigned char pix[128 * 96 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t e;
    H264E_mb_stats_t mb[2000];
    H264E_twopass_stats_t st;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, f, i;
    const int QP = 37;


    TASK_CHECK(tp_enc_open(&e, W, H, 4, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    for (f = 0; f < 6; f++)
    {
        minih264e_2pass_record_t rec;
        long sum = 0;
        gen_frame(pix, W, H, f, 1);
        TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &st, mb, 2000) == 0);
        memset(&r, 0, sizeof(r));
        r.qp_min = r.qp_max = QP;
        r.encode_speed = 5;
        r.desired_frame_bytes = 100000;
        TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(n > 0);
        TASK_CHECK(minih264e_2pass_measure_finish(e.enc, &rec, &st, f, out, n, &y, W, H) == 0);

        TASK_CHECK(rec.num_mb == (W / 16) * (H / 16));
        for (i = 0; i < st.count; i++)
        {
            TASK_CHECK(mb[i].qp == QP);
            TASK_CHECK(mb[i].bits_mb >= 0);
            sum += mb[i].bits_mb;
        }
        TASK_CHECK(rec.h == (long)n * 8 - sum);
        TASK_CHECK(rec.h >= 0);
        /* constant QP => C == s(QP)*sum(bits) exactly (bit-exact integer sum) */
        TASK_CHECK(fabs(rec.c - (double)sum * minih264e_2pass_s(QP)) < 1e-6);
        TASK_CHECK(rec.input_index == f);
        TASK_CHECK(rec.is_idr == (f % 4 == 0));   /* gop == 4 */
        TASK_CHECK(rec.width == W && rec.height == H);
        TASK_CHECK(rec.pixel_hash == minih264e_2pass_pixel_hash(&y, W, H));
    }
    tp_enc_close(&e);
    return 0;
}

/*
 * Forces a run of all-skipped macroblocks (static source) and checks that the
 * delayed mb_skip_run bits are charged to the last skipped macroblock's record,
 * not to the next non-skipped one and not to the following frame.
 */
static int case_skip_run_attribution(void)
{
    enum { W = 64, H = 48 };
    static TP_ALIGN8 unsigned char pix[64 * 48 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t e;
    H264E_mb_stats_t mb[2000];
    H264E_twopass_stats_t st;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, i, nmb;

    TASK_CHECK(tp_enc_open(&e, W, H, 8, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    nmb = (W / 16) * (H / 16);
    memset(pix, 128, sizeof(pix));

    /* frame 0: IDR, every MB coded */
    TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &st, mb, 2000) == 0);
    memset(&r, 0, sizeof(r));
    r.qp_min = r.qp_max = 30; r.encode_speed = 5; r.desired_frame_bytes = 100000;
    TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
    TASK_CHECK(st.count == nmb);

    /* frame 1: identical source => all P MBs skipped */
    TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &st, mb, 2000) == 0);
    TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
    TASK_CHECK(st.count == nmb);

    /* Every record except the last must have zero bits (all skipped, and the
       single run is charged only to the last skipped MB). */
    for (i = 0; i < nmb; i++)
        TASK_CHECK(mb[i].mb_type == -1);
    for (i = 0; i < nmb - 1; i++)
        TASK_CHECK(mb[i].bits_mb == 0);
    /* The run code for 12 skips is ue(12) => 7 bits, charged to the last MB.
       This is the whole slice, so it is emitted by the slice-end flush and
       must not be attributed to the next frame. */
    TASK_CHECK(mb[nmb - 1].bits_mb == 7);
    {
        minih264e_2pass_record_t rec;
        TASK_CHECK(minih264e_2pass_measure_finish(e.enc, &rec, &st, 1, out, n, &y, W, H) == 0);
        TASK_CHECK(rec.c == mb[nmb - 1].bits_mb * minih264e_2pass_s(30));
        TASK_CHECK(rec.h == (long)n * 8 - mb[nmb - 1].bits_mb);
    }
    tp_enc_close(&e);
    return 0;
}

/*
 * Soft-slice mode (desired_nalu_bytes>0) splits a frame into several slices.
 * Sum over all MB records must still satisfy H = bytes*8 - sum(bits), and any
 * slice-terminating skip run must be attributed to the last MB of its run.
 */
static int case_multislice_accounting(void)
{
    enum { W = 160, H = 128 };
    static TP_ALIGN8 unsigned char pix[160 * 128 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t e;
    static H264E_mb_stats_t mb[4000];
    H264E_twopass_stats_t st;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, i, nmb, slices_seen;
    long sum;

    TASK_CHECK(tp_enc_open(&e, W, H, 4, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    nmb = (W / 16) * (H / 16);

    for (int f = 0; f < 4; f++)
    {
        minih264e_2pass_record_t rec;
        gen_frame(pix, W, H, f, 1);
        TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &st, mb, 4000) == 0);
        memset(&r, 0, sizeof(r));
        r.qp_min = 24; r.qp_max = 40; r.desired_frame_bytes = 3000;
        r.desired_nalu_bytes = 400;      /* force soft slices */
        r.encode_speed = 5;
        TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(st.count == nmb);
        TASK_CHECK(minih264e_2pass_measure_finish(e.enc, &rec, &st, f, out, n, &y, W, H) == 0);

        sum = 0;
        for (i = 0; i < st.count; i++) { TASK_CHECK(mb[i].bits_mb >= 0); sum += mb[i].bits_mb; }
        TASK_CHECK(rec.h == (long)n * 8 - sum);
        TASK_CHECK(rec.h >= 0);
        /* C is the weighted sum over the actual per-MB QPs. */
        {
            double c = 0;
            for (i = 0; i < st.count; i++) c += (double)mb[i].bits_mb * minih264e_2pass_s(mb[i].qp);
            TASK_CHECK(fabs(rec.c - c) < 1e-6);
        }
        /* sanity: this frame really was split into multiple slices */
        {
            int nal = 0; long k;
            for (k = 0; k + 3 < n; k++)
                if (out[k] == 0 && out[k + 1] == 0 && out[k + 2] == 1)
                    nal++;
            slices_seen = nal;
        }
        TASK_CHECK(slices_seen > 1);
    }
    tp_enc_close(&e);
    return 0;
}

/*
 * A frame whose complexity is exactly zero (all MBs skipped, C == 0) must
 * round-trip through the stats file; doubles must round-trip bit-exactly.
 */
static int case_zero_complexity_and_double_roundtrip(void)
{
    enum { W = 64, H = 48 };
    static TP_ALIGN8 unsigned char pix[64 * 48 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t e;
    H264E_mb_stats_t mb[2000];
    H264E_twopass_stats_t st;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, f;
    minih264e_2pass_stats_t S, R;
    double tricky;

    TASK_CHECK(tp_enc_open(&e, W, H, 8, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    memset(pix, 128, sizeof(pix));
    minih264e_2pass_stats_init(&S);
    S.gop = 8;

    for (f = 0; f < 3; f++)
    {
        minih264e_2pass_record_t rec;
        TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &st, mb, 2000) == 0);
        memset(&r, 0, sizeof(r));
        r.qp_min = r.qp_max = 30; r.encode_speed = 5; r.desired_frame_bytes = 100000;
        TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(minih264e_2pass_measure_finish(e.enc, &rec, &st, f, out, n, &y, W, H) == 0);
        TASK_CHECK(rec.c >= 0.0);     /* C == 0 is legal, but skipped-MB run bits are still C */
        TASK_CHECK(rec.h >= 0);
        TASK_CHECK(minih264e_2pass_stats_append(&S, &rec) == 0);
    }
    /* Force an explicit zero-complexity record to exercise the C==0 path. */
    S.frames[1].c = 0.0;
    /* And a value not representable in decimal, for round-trip coverage. */
    tricky = 0.1 + 0.2;
    S.frames[2].c = tricky;

    TASK_CHECK(minih264e_2pass_stats_write(".twopass_tmp_stats.txt", &S) == 0);
    TASK_CHECK(minih264e_2pass_stats_read(".twopass_tmp_stats.txt", &R) == 0);
    TASK_CHECK(R.num_frames == S.num_frames);
    TASK_CHECK(R.frames[1].c == 0.0);
    TASK_CHECK(R.frames[2].c == tricky);
    for (f = 0; f < S.num_frames; f++)
    {
        TASK_CHECK(R.frames[f].c == S.frames[f].c);
        TASK_CHECK(R.frames[f].h == S.frames[f].h);
        TASK_CHECK(R.frames[f].pixel_hash == S.frames[f].pixel_hash);
        TASK_CHECK(R.frames[f].annexb_bytes == S.frames[f].annexb_bytes);
        TASK_CHECK(R.frames[f].num_mb == S.frames[f].num_mb);
        TASK_CHECK(R.frames[f].is_idr == S.frames[f].is_idr);
        TASK_CHECK(R.frames[f].input_index == S.frames[f].input_index);
    }
    minih264e_2pass_stats_free(&S);
    minih264e_2pass_stats_free(&R);
    tp_enc_close(&e);
    remove(".twopass_tmp_stats.txt");
    return 0;
}

/* A truncated file must be rejected, not silently accepted. */
static int case_corrupt_file_rejected(void)
{
    const char *bad[] = {
        "minih264-2pass 1\nclip width=64 height=48 gop=4 frames=1\n"
        "frame index=0 class=IDR width=64 height=48 mb=12 c=1 h=2 bytes=3 hash=0123456789abcdef\n"
        "mb qp=30 bits=5 type=6\n",                              /* truncated mb list */
        "minih264-2pass 1\nclip width=64 height=48 gop=4 frames=2\n"
        "frame index=0 class=IDR width=64 height=48 mb=1 c=1 h=2 bytes=3 hash=0123456789abcdef\n"
        "mb qp=30 bits=5 type=6\nend\n",                         /* wrong count */
        "minih264-2pass 2\nclip width=64 height=48 gop=4 frames=0\nend\n", /* bad version */
        "garbage\n",                                             /* bad magic */
        /* two records whose indices are not sequential */
        "minih264-2pass 1\nclip width=64 height=48 gop=4 frames=2\n"
        "frame index=0 class=IDR width=64 height=48 mb=0 c=0 h=0 bytes=3 hash=0000000000000001\n"
        "frame index=2 class=P width=64 height=48 mb=0 c=0 h=0 bytes=3 hash=0000000000000002\n"
        "end\n",
    };
    size_t i;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        minih264e_2pass_stats_t S;
        TASK_CHECK(make_stats_with(bad[i], &S) != 0);
        minih264e_2pass_stats_free(&S);
    }
    remove(".twopass_tmp_stats.txt");
    return 0;
}

/* ====================================================================== */
/*  PLANNER group                                                         */
/* ====================================================================== */

/* Build a synthetic stats table with one frame per entry. */
static int build_stats(minih264e_2pass_stats_t *s, int nf, const int *idr,
                       const double *c, const long *h, const long *bytes,
                       int w, int hgt)
{
    int i;
    minih264e_2pass_stats_init(s);
    s->width = w;
    s->height = hgt;
    s->gop = 4;
    for (i = 0; i < nf; i++)
    {
        minih264e_2pass_record_t r;
        H264E_mb_stats_t mb[1];
        memset(&r, 0, sizeof(r));
        mb[0].qp = 30; mb[0].bits_mb = 1; mb[0].mb_type = 6;
        r.input_index = i;
        r.is_idr = idr[i];
        r.width = w; r.height = hgt;
        r.num_mb = 1;
        r.c = c[i];
        r.h = h[i];
        r.annexb_bytes = bytes[i];
        r.pixel_hash = 0;
        r.mb = mb;
        if (minih264e_2pass_stats_append(s, &r)) return 1;
    }
    return 0;
}

/*
 * QP minimality: with two equal P frames of known C and H, find the smallest q
 * whose predicted total fits. Verified against a hand computation.
 */
static int case_qp_minimality(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[2] = {1, 0};
    double c[2] = {1000.0, 500.0};
    long h[2] = {0, 0};
    long bytes[2] = {500, 250};
    long target = 300;               /* 2400 bits for two frames */
    int q, expect = -1;
    double a = 1.0;

    TASK_CHECK(build_stats(&S, 2, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, target, 10, 51) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    /* expected: smallest q with a*1000/s(q) + a*500/s(q) <= 2400 */
    for (q = 10; q <= 51; q++)
        if ((1500.0 * a) / minih264e_2pass_s(q) <= 2400.0)
        { expect = q; break; }
    TASK_CHECK(expect >= 10);
    TASK_CHECK(plan.qp == expect);
    TASK_CHECK(plan.saturated == 0);
    /* predicted_bits is the total remaining, at the chosen q */
    TASK_CHECK(fabs(plan.predicted_bits - 1500.0 / minih264e_2pass_s(plan.qp)) < 1e-6);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/*
 * Saturation: an impossibly small target on a huge frame forces qp_max and
 * must set the saturated flag (never pretend the target is met).
 */
static int case_qp_saturation(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[1] = {0};
    double c[1] = {1e9};
    long h[1] = {200};
    long bytes[1] = {100000};
    int client_qmax = 44;

    TASK_CHECK(build_stats(&S, 1, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1, 10, client_qmax) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 0, NULL, 64, 48, &plan, &dg) == 0);
    TASK_CHECK(plan.qp == client_qmax);
    TASK_CHECK(plan.saturated == 1);
    TASK_CHECK(dg.saturated == 1);
    /* the reported predicted cost must use the chosen (max) QP */
    TASK_CHECK(plan.predicted_bits > 1e8);
    TASK_CHECK(fabs(dg.predicted_bits - (c[0] / minih264e_2pass_s(client_qmax) + h[0])) < 1.0);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/*
 * Budget exceeded: two frames; choosing a QP that fits the *first* frame's
 * cost must still leave nothing for the second, so the planner saturates once
 * the actual bytes exceed the target and the remaining budget goes negative.
 */
static int case_budget_overrun(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[2] = {1, 0};
    double c[2] = {10.0, 10.0};
    long h[2] = {0, 0};
    long bytes[2] = {100, 100};
    long target = 50;

    TASK_CHECK(build_stats(&S, 2, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, target, 10, 51) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    /* Spend far more than the target on the first (real) frame. */
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 400, &dg) == 0);
    TASK_CHECK(p.consumed_bytes == 400);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 1, 0, NULL, 64, 48, &plan, &dg) == 0);
    /* remaining target is negative => clamp to 0 bits => nothing fits */
    TASK_CHECK(dg.remaining_bits == 0.0);
    TASK_CHECK(plan.saturated == 1);
    TASK_CHECK(plan.qp == 51);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/*
 * Zero complexity (C == 0): prediction is just H, the coefficient is left
 * untouched, and the QP chosen is the minimum that fits H.
 */
static int case_zero_complexity_planner(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[1] = {0};
    double c[1] = {0.0};
    long h[1] = {100};
    long bytes[1] = {100};

    TASK_CHECK(build_stats(&S, 1, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 100, 12, 51) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 0, NULL, 64, 48, &plan, &dg) == 0);
    /* predicted == H for every q, so the smallest legal q wins */
    TASK_CHECK(plan.qp == 12);
    TASK_CHECK(plan.saturated == 0);
    TASK_CHECK(dg.predicted_bits == 100.0);
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 90, &dg) == 0);
    TASK_CHECK(p.a_p == 1.0);          /* C == 0 leaves a unchanged */
    TASK_CHECK(p.a_i == 1.0);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* The I and P feedback coefficients must be updated only for their own class. */
static int case_feedback_split(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[3] = {1, 0, 0};
    double c[3] = {1000.0, 1000.0, 1000.0};
    long h[3] = {10, 10, 10};
    long bytes[3] = {1000, 1000, 1000};
    double a_i0, a_p0, expected;

    TASK_CHECK(build_stats(&S, 3, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 100000, 20, 51) == 0);
    a_i0 = p.a_i; a_p0 = p.a_p;
    TASK_CHECK(a_i0 == 1.0 && a_p0 == 1.0);

    /* Commit the IDR frame; only a_i should move. */
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 500, &dg) == 0);
    TASK_CHECK(p.a_p == a_p0);
    TASK_CHECK(p.a_i != a_i0);
    expected = (a_i0 + (double)(500 * 8 - 10) * minih264e_2pass_s(plan.qp) / 1000.0) / 2.0;
    TASK_CHECK(fabs(p.a_i - expected) < 1e-9);

    /* Commit a P frame; only a_p should move. */
    {
        double a_i_before = p.a_i;
        TASK_CHECK(minih264e_2pass_planner_next(&p, 1, 0, NULL, 64, 48, &plan, &dg) == 0);
        TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 600, &dg) == 0);
        TASK_CHECK(p.a_i == a_i_before);
        expected = (a_p0 + (double)(600 * 8 - 10) * minih264e_2pass_s(plan.qp) / 1000.0) / 2.0;
        TASK_CHECK(fabs(p.a_p - expected) < 1e-9);
    }
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* Failed frame: abort must not advance the cursor nor spend budget. */
static int case_abort_keeps_state(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[2] = {1, 0};
    double c[2] = {100.0, 200.0};
    long h[2] = {5, 5};
    long bytes[2] = {100, 200};

    TASK_CHECK(build_stats(&S, 2, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 10, 51) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    {
        int cursor = p.cursor;
        long consumed = p.consumed_bytes;
        double ai = p.a_i, ap = p.a_p;
        minih264e_2pass_planner_abort(&p);
        TASK_CHECK(p.cursor == cursor);
        TASK_CHECK(p.consumed_bytes == consumed);
        TASK_CHECK(p.a_i == ai && p.a_p == ap);
    }
    /* The same record is still deliverable. */
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* Order / class mismatches must be explicit errors, not silent skips. */
static int case_planner_rejects(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[2] = {1, 0};
    double c[2] = {10.0, 20.0};
    long h[2] = {1, 1};
    long bytes[2] = {10, 20};

    TASK_CHECK(build_stats(&S, 2, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 10, 51) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 5, 1, NULL, 64, 48, &plan, &dg) ==
               MINIH264E_2PASS_ERR_ORDER);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 0, NULL, 64, 48, &plan, &dg) ==
               MINIH264E_2PASS_ERR_TYPE);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 128, 96, &plan, &dg) ==
               MINIH264E_2PASS_ERR_IDENTITY);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 10, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 1, 0, NULL, 64, 48, &plan, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, 20, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_next(&p, 2, 1, NULL, 64, 48, &plan, &dg) ==
               MINIH264E_2PASS_ERR_NO_RECORD);
    TASK_CHECK(minih264e_2pass_planner_done(&p));
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* ====================================================================== */
/*  REPLAY group                                                          */
/* ====================================================================== */

typedef struct
{
    /* concatenated Annex-B output per frame */
    unsigned char *au[64];
    int au_len[64];
    int count;
} au_set_t;

static void au_set_free(au_set_t *s)
{
    int i;
    for (i = 0; i < s->count; i++) free(s->au[i]);
    memset(s, 0, sizeof(*s));
}

/* Decode every AU with the bundled h264bsd decoder; count outputs/errors. */
static int decode_all(au_set_t *set, int *out_frames, int *err_mbs, double *psnr,
                      const unsigned char *const *src, int w, int h)
{
    storage_t d;
    int i, outs = 0, errs = 0;
    double noise = 0.0, count = 0.0;
    memset(&d, 0, sizeof(d));
    if (h264bsdInit(&d, 1)) return 1;
    for (i = 0; i < set->count; i++)
    {
        u32 off = 0, guard = 0;
        unsigned char *copy = (unsigned char *)malloc((size_t)set->au_len[i]);
        if (!copy) { h264bsdShutdown(&d); return 2; }
        memcpy(copy, set->au[i], (size_t)set->au_len[i]);
        while (off < (u32)set->au_len[i])
        {
            u32 used = 0;
            u32 res = h264bsdDecode(&d, copy + off, (u32)set->au_len[i] - off, (u32)i, &used);
            if (++guard > 1000) { free(copy); h264bsdShutdown(&d); return 3; }
            if (res > H264BSD_HDRS_RDY) { errs++; break; }
            /* res == H264BSD_HDRS_RDY with used == 0 means the parameter sets
               were consumed without advancing: just call again on the rest. */
            off += used;
            for (;;)
            {
                u32 id, key, ne;
                u8 *o = h264bsdNextOutputPicture(&d, &id, &key, &ne);
                int x, y;
                if (!o) break;
                errs += (int)ne;
                outs++;
                if (src && src[i])
                {
                    for (y = 0; y < h; y++)
                        for (x = 0; x < w; x++)
                        {
                            int diff = (int)o[y * w + x] - (int)src[i][y * w + x];
                            noise += (double)diff * diff;
                            count += 1.0;
                        }
                }
            }
        }
        free(copy);
    }
    h264bsdShutdown(&d);
    if (out_frames) *out_frames = outs;
    if (err_mbs) *err_mbs = errs;
    if (psnr)
        *psnr = count > 0 ? 10.0 * log10(255.0 * 255.0 * count / (noise + 1e-9)) : 0.0;
    return 0;
}

/*
 * The full two-pass replay on a mixed-content clip:
 *   pass 1 (measurement) -> stats file -> planner -> pass 2 (constant QP),
 * decoded with the bundled decoder. Then, as a cross-check, re-encode the same
 * per-frame QP sequence through the legacy constant-QP path: the two
 * bitstreams must be identical, and both decode to identical pixels with a
 * clean (concealment-free) decode and a sane PSNR.
 */
static int case_replay_roundtrip(void)
{
    enum { W = 160, H = 128, NF = 16 };
    static TP_ALIGN8 unsigned char pix[160 * 128 * 3 / 2];
    static TP_ALIGN8 unsigned char srcbuf[NF][160 * 128 * 3 / 2];
    const unsigned char *sources[NF];
    H264E_io_yuv_t y;
    tp_enc_t e1, e2, eref;
    static H264E_mb_stats_t mb[4000];
    H264E_twopass_stats_t ms;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, f;
    minih264e_2pass_stats_t S, R;
    minih264e_2pass_planner_t pl;
    int qps[NF];
    long total = 0, target;
    au_set_t a2, aref;
    int out2 = 0, outref = 0, err2 = 0, errref = 0;
    double psnr2 = 0.0;

    memset(&a2, 0, sizeof(a2));
    memset(&aref, 0, sizeof(aref));
    /* Each AU is decoded against the *source* frame of the same index. Note
       the source is coded before the (reordered-free) encoder writes it, so
       capture it once per frame. */
    for (f = 0; f < NF; f++)
    {
        gen_frame(srcbuf[f], W, H, f, 3);
        sources[f] = srcbuf[f];
    }

    /* pass 1 */
    TASK_CHECK(tp_enc_open(&e1, W, H, 4, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    minih264e_2pass_stats_init(&S);
    S.gop = 4;
    for (f = 0; f < NF; f++)
    {
        minih264e_2pass_record_t rec;
        gen_frame(pix, W, H, f, 3);
        TASK_CHECK(minih264e_2pass_measure_begin(e1.enc, &ms, mb, 4000) == 0);
        memset(&r, 0, sizeof(r));
        r.qp_min = 20; r.qp_max = 44; r.desired_frame_bytes = 1500;
        r.desired_nalu_bytes = 600; r.encode_speed = 5;
        TASK_CHECK(H264E_encode(e1.enc, e1.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(minih264e_2pass_measure_finish(e1.enc, &rec, &ms, f, out, n, &y, W, H) == 0);
        TASK_CHECK(minih264e_2pass_stats_append(&S, &rec) == 0);
    }
    tp_enc_close(&e1);
    TASK_CHECK(minih264e_2pass_stats_write(".twopass_tmp_replay.txt", &S) == 0);
    minih264e_2pass_stats_free(&S);

    /* read in a fresh stats object (file round-trip) */
    TASK_CHECK(minih264e_2pass_stats_read(".twopass_tmp_replay.txt", &R) == 0);
    TASK_CHECK(R.num_frames == NF);
    target = 0;
    for (f = 0; f < NF; f++) target += R.frames[f].annexb_bytes;
    target = target * 65 / 100;
    TASK_CHECK(minih264e_2pass_planner_init(&pl, &R, target, 10, 51) == 0);

    /* pass 2 */
    TASK_CHECK(tp_enc_open(&e2, W, H, 4, 1) == 0);
    for (f = 0; f < NF; f++)
    {
        minih264e_2pass_plan_t plan;
        minih264e_2pass_diag_t dg;
        gen_frame(pix, W, H, f, 3);
        TASK_CHECK(minih264e_2pass_planner_next(&pl, f, f % 4 == 0, &y, W, H, &plan, &dg) == 0);
        TASK_CHECK(plan.qp >= 10 && plan.qp <= 51);
        qps[f] = plan.qp;
        H264E_twopass_set_fixed_qp(e2.enc, plan.qp);
        memset(&r, 0, sizeof(r));
        r.qp_min = r.qp_max = plan.qp; r.encode_speed = 5; r.desired_frame_bytes = 1000000;
        TASK_CHECK(H264E_encode(e2.enc, e2.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(minih264e_2pass_planner_commit(&pl, &plan, n, &dg) == 0);
        TASK_CHECK(dg.actual_bits == (long)n * 8);       /* diagnostics report actual bytes */
        total += n;
        a2.au[f] = (unsigned char *)malloc((size_t)n);
        memcpy(a2.au[f], out, (size_t)n);
        a2.au_len[f] = n;
    }
    a2.count = NF;
    tp_enc_close(&e2);
    TASK_CHECK(minih264e_2pass_planner_done(&pl));
    TASK_CHECK(total > 0);

    /* reference: legacy continuous encode with the same per-frame constant QP */
    TASK_CHECK(tp_enc_open(&eref, W, H, 4, 1) == 0);
    for (f = 0; f < NF; f++)
    {
        gen_frame(pix, W, H, f, 3);
        memset(&r, 0, sizeof(r));
        r.qp_min = r.qp_max = qps[f]; r.encode_speed = 5; r.desired_frame_bytes = 1000000;
        TASK_CHECK(H264E_encode(eref.enc, eref.scratch, &r, &y, &out, &n) == 0);
        aref.au[f] = (unsigned char *)malloc((size_t)n);
        memcpy(aref.au[f], out, (size_t)n);
        aref.au_len[f] = n;
    }
    aref.count = NF;
    tp_enc_close(&eref);

    /* bit-identical to the legacy constant-QP path */
    for (f = 0; f < NF; f++)
    {
        TASK_CHECK(a2.au_len[f] == aref.au_len[f]);
        TASK_CHECK(!memcmp(a2.au[f], aref.au[f], (size_t)a2.au_len[f]));
    }

    /* decode both; identical clean reconstructions */
    TASK_CHECK(decode_all(&a2, &out2, &err2, &psnr2, sources, W, H) == 0);
    TASK_CHECK(decode_all(&aref, &outref, &errref, NULL, sources, W, H) == 0);
    TASK_CHECK(out2 == NF);
    TASK_CHECK(outref == NF);
    TASK_CHECK(err2 == 0);
    TASK_CHECK(errref == 0);
    /* reconstruction is real (not garbage): require a decent PSNR */
    TASK_CHECK(psnr2 > 20.0);

    au_set_free(&a2);
    au_set_free(&aref);
    minih264e_2pass_stats_free(&R);
    remove(".twopass_tmp_replay.txt");
    return 0;
}

/* Per-frame QP must stay constant across every MB in a pass-2 frame. */
static int case_fixed_qp_per_mb(void)
{
    enum { W = 128, H = 96 };
    static TP_ALIGN8 unsigned char pix[128 * 96 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t e;
    static H264E_mb_stats_t mb[2000];
    H264E_twopass_stats_t ms;
    H264E_run_param_t r;
    unsigned char *out = NULL;
    int n = 0, f, i, nmb;

    TASK_CHECK(tp_enc_open(&e, W, H, 4, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    nmb = (W / 16) * (H / 16);
    for (f = 0; f < 4; f++)
    {
        int qp = 22 + f * 7;
        gen_frame(pix, W, H, f, 1);
        H264E_twopass_set_fixed_qp(e.enc, qp);
        memset(&r, 0, sizeof(r));
        r.qp_min = 10; r.qp_max = 51; r.encode_speed = 5; r.desired_frame_bytes = 1000000;
        TASK_CHECK(minih264e_2pass_measure_begin(e.enc, &ms, mb, 2000) == 0);
        TASK_CHECK(H264E_encode(e.enc, e.scratch, &r, &y, &out, &n) == 0);
        TASK_CHECK(ms.count == nmb);
        for (i = 0; i < ms.count; i++)
            TASK_CHECK(mb[i].qp == qp);
    }
    H264E_twopass_set_fixed_qp(e.enc, -1);
    tp_enc_close(&e);
    return 0;
}

/* ====================================================================== */
/*  COMPAT group                                                          */
/* ====================================================================== */

/* Byte-for-byte identity between the legacy constant-QP path and fixed QP. */
static int case_legacy_identity(void)
{
    enum { W = 128, H = 96, NF = 6 };
    static TP_ALIGN8 unsigned char pix[128 * 96 * 3 / 2];
    H264E_io_yuv_t y;
    tp_enc_t a, b;
    H264E_run_param_t r;
    unsigned char *oa = NULL, *ob = NULL;
    int na = 0, nb = 0, f;
    const int QP = 33;

    TASK_CHECK(tp_enc_open(&a, W, H, 4, 1) == 0);
    TASK_CHECK(tp_enc_open(&b, W, H, 4, 1) == 0);
    yuv_wrap(&y, pix, W, H);
    for (f = 0; f < NF; f++)
    {
        gen_frame(pix, W, H, f, 3);
        memset(&r, 0, sizeof(r));
        r.qp_min = r.qp_max = QP; r.encode_speed = 5;
        r.desired_frame_bytes = 5000;
        TASK_CHECK(H264E_encode(a.enc, a.scratch, &r, &y, &oa, &na) == 0);
        H264E_twopass_set_fixed_qp(b.enc, QP);
        TASK_CHECK(H264E_encode(b.enc, b.scratch, &r, &y, &ob, &nb) == 0);
        TASK_CHECK(na == nb);
        TASK_CHECK(!memcmp(oa, ob, (size_t)na));
    }
    tp_enc_close(&a);
    tp_enc_close(&b);
    return 0;
}

/*
 * Cross-process stats round-trip: a child process performs pass 1 and writes
 * the stats file, then exits; the parent (an independent process image) reads
 * it back and checks a field.
 */
static int case_cross_process_roundtrip(void)
{
    enum { W = 64, H = 48, NF = 5 };
    static TP_ALIGN8 unsigned char pix[64 * 48 * 3 / 2];
    H264E_io_yuv_t y;
    int f, status = -1;

    fflush(NULL);
    {
        pid_t pid = fork();
        TASK_CHECK(pid >= 0);
        if (pid == 0)
        {
            /* child: pass 1 */
            tp_enc_t e;
            H264E_mb_stats_t mb[2000];
            H264E_twopass_stats_t ms;
            H264E_run_param_t r;
            unsigned char *out = NULL;
            int n = 0, rc = 0;
            minih264e_2pass_stats_t S;
            if (tp_enc_open(&e, W, H, 4, 1)) _exit(11);
            yuv_wrap(&y, pix, W, H);
            minih264e_2pass_stats_init(&S); S.gop = 4;
            for (f = 0; f < NF; f++)
            {
                minih264e_2pass_record_t rec;
                gen_frame(pix, W, H, f, 3);
                if (minih264e_2pass_measure_begin(e.enc, &ms, mb, 2000)) _exit(12);
                memset(&r, 0, sizeof(r));
                r.qp_min = 22; r.qp_max = 40; r.desired_frame_bytes = 500;
                r.desired_nalu_bytes = 250; r.encode_speed = 5;
                if (H264E_encode(e.enc, e.scratch, &r, &y, &out, &n)) _exit(13);
                if (minih264e_2pass_measure_finish(e.enc, &rec, &ms, f, out, n, &y, W, H)) _exit(14);
                if (minih264e_2pass_stats_append(&S, &rec)) _exit(15);
            }
            rc = minih264e_2pass_stats_write(".twopass_tmp_xproc.txt", &S);
            minih264e_2pass_stats_free(&S);
            _exit(rc ? 16 : 0);
        }
        {
            int st = 0;
            TASK_CHECK(waitpid(pid, &st, 0) == pid);
            TASK_CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
            status = WEXITSTATUS(st);
        }
    }
    (void)status;
    {
        minih264e_2pass_stats_t R;
        TASK_CHECK(minih264e_2pass_stats_read(".twopass_tmp_xproc.txt", &R) == 0);
        TASK_CHECK(R.num_frames == NF);
        TASK_CHECK(R.width == W && R.height == H);
        TASK_CHECK(R.frames[0].is_idr == 1);
        TASK_CHECK(R.frames[1].is_idr == 0);
        minih264e_2pass_stats_free(&R);
    }
    remove(".twopass_tmp_xproc.txt");
    return 0;
}

/*
 * Cross-process wrong-frame rejection: the child writes stats for source A;
 * the parent feeds source B (same size) to the planner and must get an
 * identity mismatch, not a silent re-use.
 */
static int case_cross_process_rejects(void)
{
    enum { W = 64, H = 48, NF = 4 };
    static TP_ALIGN8 unsigned char pix[64 * 48 * 3 / 2];
    H264E_io_yuv_t y;
    int f;

    fflush(NULL);
    {
        pid_t pid = fork();
        TASK_CHECK(pid >= 0);
        if (pid == 0)
        {
            tp_enc_t e;
            H264E_mb_stats_t mb[2000];
            H264E_twopass_stats_t ms;
            H264E_run_param_t r;
            unsigned char *out = NULL;
            int n = 0, rc = 0;
            minih264e_2pass_stats_t S;
            if (tp_enc_open(&e, W, H, 4, 1)) _exit(21);
            yuv_wrap(&y, pix, W, H);
            minih264e_2pass_stats_init(&S); S.gop = 4;
            for (f = 0; f < NF; f++)
            {
                minih264e_2pass_record_t rec;
                gen_frame(pix, W, H, f, 1);       /* source A */
                if (minih264e_2pass_measure_begin(e.enc, &ms, mb, 2000)) _exit(22);
                memset(&r, 0, sizeof(r));
                r.qp_min = r.qp_max = 30; r.desired_frame_bytes = 100000;
                r.encode_speed = 5;
                if (H264E_encode(e.enc, e.scratch, &r, &y, &out, &n)) _exit(23);
                if (minih264e_2pass_measure_finish(e.enc, &rec, &ms, f, out, n, &y, W, H)) _exit(24);
                if (minih264e_2pass_stats_append(&S, &rec)) _exit(25);
            }
            rc = minih264e_2pass_stats_write(".twopass_tmp_xproc_bad.txt", &S);
            minih264e_2pass_stats_free(&S);
            _exit(rc ? 26 : 0);
        }
        {
            int st = 0;
            TASK_CHECK(waitpid(pid, &st, 0) == pid);
            TASK_CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        }
    }
    {
        minih264e_2pass_stats_t R;
        minih264e_2pass_planner_t p;
        minih264e_2pass_plan_t plan;
        minih264e_2pass_diag_t dg;
        TASK_CHECK(minih264e_2pass_stats_read(".twopass_tmp_xproc_bad.txt", &R) == 0);
        TASK_CHECK(minih264e_2pass_planner_init(&p, &R, 10000, 10, 51) == 0);
        gen_frame(pix, W, H, 0, 0);            /* source B: flat, not A */
        yuv_wrap(&y, pix, W, H);
        TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, &y, W, H, &plan, &dg) ==
                   MINIH264E_2PASS_ERR_IDENTITY);
        /* Cursor did not move: the correct source still works. */
        gen_frame(pix, W, H, 0, 1);
        TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, &y, W, H, &plan, &dg) == 0);
        minih264e_2pass_stats_free(&R);
    }
    remove(".twopass_tmp_xproc_bad.txt");
    return 0;
}

/* Retry after a failed planner call: abort/retry must succeed cleanly. */
static int case_retry_after_failure(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_plan_t plan;
    minih264e_2pass_diag_t dg;
    int idr[1] = {1};
    double c[1] = {50.0};
    long h[1] = {10};
    long bytes[1] = {60};

    TASK_CHECK(build_stats(&S, 1, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 10, 51) == 0);
    /* First attempt fails on identity (wrong size). */
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 96, 64, &plan, &dg) ==
               MINIH264E_2PASS_ERR_IDENTITY);
    minih264e_2pass_planner_abort(&p);
    TASK_CHECK(p.cursor == 0);
    /* Retry with correct identity succeeds. */
    TASK_CHECK(minih264e_2pass_planner_next(&p, 0, 1, NULL, 64, 48, &plan, &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_commit(&p, &plan, bytes[0], &dg) == 0);
    TASK_CHECK(minih264e_2pass_planner_done(&p));
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* A stats container with zero frames is rejected by planner_init. */
static int case_empty_stats_rejected(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    minih264e_2pass_stats_init(&S);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 10, 51) ==
               MINIH264E_2PASS_ERR_ARG);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, -5, 10, 51) ==
               MINIH264E_2PASS_ERR_ARG);
    return 0;
}

/* QP window validation: outside [10,51] or inverted => error. */
static int case_qp_window_rejected(void)
{
    minih264e_2pass_stats_t S;
    minih264e_2pass_planner_t p;
    int idr[1] = {1};
    double c[1] = {10.0};
    long h[1] = {1};
    long bytes[1] = {10};
    TASK_CHECK(build_stats(&S, 1, idr, c, h, bytes, 64, 48) == 0);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 9, 51) ==
               MINIH264E_2PASS_ERR_RANGE);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 10, 52) ==
               MINIH264E_2PASS_ERR_RANGE);
    TASK_CHECK(minih264e_2pass_planner_init(&p, &S, 1000, 40, 20) ==
               MINIH264E_2PASS_ERR_RANGE);
    minih264e_2pass_stats_free(&S);
    return 0;
}

/* ====================================================================== */
/*  Registry                                                              */
/* ====================================================================== */

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

const struct task_case task_cases[] = {
    {"measurement", "hash_padding", case_hash_padding},
    {"measurement", "c_h_identity", case_c_h_identity},
    {"measurement", "skip_run_attribution", case_skip_run_attribution},
    {"measurement", "multislice_accounting", case_multislice_accounting},
    {"measurement", "zero_complexity_roundtrip", case_zero_complexity_and_double_roundtrip},
    {"measurement", "corrupt_file_rejected", case_corrupt_file_rejected},

    {"planner", "qp_minimality", case_qp_minimality},
    {"planner", "qp_saturation", case_qp_saturation},
    {"planner", "budget_overrun", case_budget_overrun},
    {"planner", "zero_complexity", case_zero_complexity_planner},
    {"planner", "feedback_split", case_feedback_split},
    {"planner", "abort_keeps_state", case_abort_keeps_state},
    {"planner", "rejects", case_planner_rejects},

    {"replay", "roundtrip", case_replay_roundtrip},
    {"replay", "fixed_qp_per_mb", case_fixed_qp_per_mb},

    {"compat", "legacy_identity", case_legacy_identity},
    {"compat", "cross_process_roundtrip", case_cross_process_roundtrip},
    {"compat", "cross_process_rejects", case_cross_process_rejects},
    {"compat", "retry_after_failure", case_retry_after_failure},
    {"compat", "empty_stats_rejected", case_empty_stats_rejected},
    {"compat", "qp_window_rejected", case_qp_window_rejected},
};
const size_t task_case_count = COUNT(task_cases);


