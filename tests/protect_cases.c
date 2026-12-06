/*
 * tests/protect_cases.c - task test suite for the Thorenc/Thordec protect
 * extension.  Registered through task_support/check.h + the driver in
 * task_support/driver.c (no main() here).
 *
 * Three groups:
 *   Residual - independent bit writer + hand-computed predictions build
 *              protect blocks; the shared production reader/codec is checked
 *              for zero/extreme codes, cross-byte words, plane order and
 *              error rejection.
 *   Filter   - hand-made small images exercise deblock and CLPF with
 *              adjacent protected/unprotected 8x8 units, chroma mapping and
 *              filter enable/strength boundaries.
 *   Reference- real Thorenc/Thordec runs on six moving 96x64 frames with a
 *              mask that crosses a superblock boundary, plus all-zero /
 *              all-one maps, the no-parameter old stream, bad masks and
 *              truncated / unknown-version streams.
 */

#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "global.h"
#include "protect.h"
#include "common_frame.h"

/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static unsigned char *read_whole_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    unsigned char *buf;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    buf[sz] = 0;
    fclose(f);
    if (out_len)
        *out_len = (size_t)sz;
    return buf;
}

static int write_whole_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    return fclose(f) == 0 ? 0 : -1;
}

static int run_shell(const char *cmd)
{
    int rc = system(cmd);
    if (rc == -1)
        return -1;
    return WEXITSTATUS(rc);
}

static const char *thorenc_path(void)
{
    const char *e = getenv("THORENC");
    if (e && *e)
        return e;
    if (file_exists(".task-build/Thorenc"))
        return ".task-build/Thorenc";
    return "Thorenc";
}

static const char *thordec_path(void)
{
    const char *e = getenv("THORDEC");
    if (e && *e)
        return e;
    if (file_exists(".task-build/Thordec"))
        return ".task-build/Thordec";
    return "Thordec";
}

/* ------------------------------------------------------------------ */
/* Independent bit writer / signed EG encoder (test-side oracle)       */
/* ------------------------------------------------------------------ */

typedef struct
{
    unsigned char *buf;
    size_t cap;
    size_t pos;
    int err;
} ibw_t;

static void ibw_init(ibw_t *w, unsigned char *buf, size_t cap)
{
    memset(buf, 0, cap);
    w->buf = buf; w->cap = cap; w->pos = 0; w->err = 0;
}

static void ibw_bit(ibw_t *w, int b)
{
    if (w->err || w->pos >> 3 >= w->cap) { w->err = 1; return; }
    if (b)
        w->buf[w->pos >> 3] |= (unsigned char)(1u << (7 - (w->pos & 7)));
    else
        w->buf[w->pos >> 3] &= (unsigned char)~(1u << (7 - (w->pos & 7)));
    ++w->pos;
}

static void ibw_bits(ibw_t *w, int n, unsigned v)
{
    int i;
    for (i = n - 1; i >= 0; --i)
        ibw_bit(w, (v >> i) & 1u);
}

/* Spec signed EG, independently implemented from the prose. */
static void ibw_eg(ibw_t *w, int r)
{
    int u = r > 0 ? 2 * r - 1 : -2 * r;
    unsigned code = (unsigned)(u + 1);
    int L = 0, i;
    for (unsigned c = code; c; c >>= 1)
        ++L;
    for (i = 0; i < L - 1; ++i)
        ibw_bit(w, 0);
    ibw_bits(w, L, code);
}

static int ibw_eg_bits(int r)
{
    int u = r > 0 ? 2 * r - 1 : -2 * r;
    unsigned code = (unsigned)(u + 1);
    int L = 0;
    for (unsigned c = code; c; c >>= 1)
        ++L;
    return 2 * L - 1;
}

/* Build a complete protect leaf with the independent writer. */
static void ibw_leaf(ibw_t *w, int pred_type, int mode_or_ref,
                     int mvx, int mvy, const int16_t res[PROTECT_LEAF_RES_N])
{
    int i;
    ibw_bits(w, 1, (unsigned)pred_type);
    if (pred_type == 0) {
        ibw_bits(w, 4, (unsigned)mode_or_ref);
    } else {
        ibw_bits(w, 2, (unsigned)mode_or_ref); /* ref index */
        ibw_eg(w, mvx);
        ibw_eg(w, mvy);
    }
    for (i = 0; i < PROTECT_LEAF_RES_N; ++i)
        ibw_eg(w, res[i]);
}

/* ================================================================== */
/* Group: Residual                                                     */
/* ================================================================== */

static int case_residual_eg_codewords(void)
{
    static const int vals[] = { 0, 1, -1, 2, -2, 3, -4, 127, -128, 255, -255, 100, -100 };
    static const char *expect_bits_255 = "00000000111111110"; /* 17 bits */
    unsigned char buf[256];
    size_t used = 0;
    unsigned char seq[512];
    ibw_t w;
    protect_br_t br;
    int i;

    /* Canonical extreme codeword bit patterns and byte crossing. */
    ibw_init(&w, buf, sizeof buf);
    ibw_eg(&w, 255);
    TASK_CHECK(!w.err && w.pos == 17);
    TASK_CHECK(buf[0] == 0x00 && buf[1] == 0xFF && (buf[2] & 0x80) == 0x00);
    {
        char bits[32];
        int k;
        for (k = 0; k < 17; ++k)
            bits[k] = (char)('0' + ((buf[k >> 3] >> (7 - (k & 7))) & 1));
        bits[17] = 0;
        TASK_CHECK(strcmp(bits, expect_bits_255) == 0);
    }
    ibw_init(&w, buf, sizeof buf);
    ibw_eg(&w, -255);
    TASK_CHECK(w.pos == 17 && buf[0] == 0x00 && buf[1] == 0xFF && (buf[2] & 0x80) == 0x80);

    /* Sequence packed contiguously: covers cross-byte codewords and the
     * shared reader against the independent writer. */
    ibw_init(&w, seq, sizeof seq);
    for (i = 0; i < (int)(sizeof(vals) / sizeof(vals[0])); ++i)
        ibw_eg(&w, vals[i]);
    TASK_CHECK(!w.err);
    used = w.pos;

    protect_br_init(&br, seq, sizeof seq, 0);
    for (i = 0; i < (int)(sizeof(vals) / sizeof(vals[0])); ++i) {
        int out = 999;
        size_t before = br.bitpos;
        int rc = protect_eg_read_s(&br, &out);
        TASK_CHECK(rc == 0);
        TASK_CHECK(out == vals[i]);
        TASK_CHECK((int)(br.bitpos - before) == ibw_eg_bits(vals[i]));
        TASK_CHECK(protect_eg_s_bits(vals[i]) == ibw_eg_bits(vals[i]));
    }
    TASK_CHECK(br.bitpos == used);

    /* A codeword starting mid-byte and crossing a boundary. */
    ibw_init(&w, buf, sizeof buf);
    ibw_bits(&w, 5, 0x1F); /* 5 filler bits */
    ibw_eg(&w, 255);       /* 17-bit code now spans bits 5..21 */
    TASK_CHECK(!w.err && w.pos == 22);
    protect_br_init(&br, buf, sizeof buf, 5);
    {
        int out = 0;
        TASK_CHECK(protect_eg_read_s(&br, &out) == 0);
        TASK_CHECK(out == 255);
        TASK_CHECK(br.bitpos == 22);
    }
    return 0;
}

static int case_residual_hand_block_planes(void)
{
    /* Hand-computed 8-bit predictions and residuals; pred+res is the
     * hand-built original.  Plane sentinels make Y/U/V order observable. */
    uint8_t py[64], pu[16], pv[16];
    int16_t res[PROTECT_LEAF_RES_N];
    uint8_t origY[64], origU[16], origV[16];
    unsigned char wire[512];
    ibw_t w;
    protect_br_t br;
    protect_leaf_t leaf;
    uint8_t dy[64], du[16], dv[16];
    int i;

    for (i = 0; i < 64; ++i) {
        py[i] = 128;
        res[i] = (int16_t)(10 + (i % 7) - 3); /* Y sentinel-ish ramp */
        origY[i] = (uint8_t)(py[i] + res[i]);
    }
    for (i = 0; i < 16; ++i) {
        pu[i] = 128;
        res[64 + i] = (int16_t)(20 + (i % 5) - 2);
        origU[i] = (uint8_t)(pu[i] + res[64 + i]);
    }
    for (i = 0; i < 16; ++i) {
        pv[i] = 128;
        res[80 + i] = (int16_t)(30 + (i % 3) - 1);
        origV[i] = (uint8_t)(pv[i] + res[80 + i]);
    }

    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0 /*intra*/, 3 /*mode*/, 0, 0, res);
    TASK_CHECK(!w.err);

    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1 /*I frame*/, 4 /*modes*/, 1 /*refs*/) == 0);
    TASK_CHECK(leaf.pred_type == 0 && leaf.intra_mode == 3);
    TASK_CHECK(br.bitpos == w.pos);
    /* Three-plane order and raster order. */
    TASK_CHECK(leaf.res[0] == res[0] && leaf.res[63] == res[63]);
    TASK_CHECK(leaf.res[64] == res[64] && leaf.res[79] == res[79]);
    TASK_CHECK(leaf.res[80] == res[80] && leaf.res[95] == res[95]);

    TASK_CHECK(protect_apply_residual(py, 8, leaf.res, 8, dy, 8) == 0);
    TASK_CHECK(protect_apply_residual(pu, 4, leaf.res + 64, 4, du, 4) == 0);
    TASK_CHECK(protect_apply_residual(pv, 4, leaf.res + 80, 4, dv, 4) == 0);
    for (i = 0; i < 64; ++i) TASK_CHECK(dy[i] == origY[i]);
    for (i = 0; i < 16; ++i) { TASK_CHECK(du[i] == origU[i]); TASK_CHECK(dv[i] == origV[i]); }

    /* Inter leaf with absolute MVs in quarter luma pixels. */
    {
        int16_t r2[PROTECT_LEAF_RES_N];
        for (i = 0; i < PROTECT_LEAF_RES_N; ++i) r2[i] = (int16_t)((i * 17) % 51 - 25);
        ibw_init(&w, wire, sizeof wire);
        ibw_leaf(&w, 1 /*inter*/, 0 /*ref0*/, 16 /*+4 px x*/, -20 /*-5 px y*/, r2);
        TASK_CHECK(!w.err);
        protect_br_init(&br, wire, sizeof wire, 0);
        memset(&leaf, 0, sizeof leaf);
        TASK_CHECK(protect_leaf_read(&br, &leaf, 0 /*P*/, 4, 1) == 0);
        TASK_CHECK(leaf.pred_type == 1 && leaf.ref_idx == 0);
        TASK_CHECK(leaf.mvx == 16 && leaf.mvy == -20);
        TASK_CHECK(br.bitpos == w.pos);
        for (i = 0; i < PROTECT_LEAF_RES_N; ++i) TASK_CHECK(leaf.res[i] == r2[i]);
    }

    /* Strict range: pred + residual outside 0..255 must be rejected, never
     * clipped into a successful reconstruction. */
    {
        uint8_t badpred[1] = { 200 };
        int16_t badres[1] = { 100 }; /* 200+100 = 300 */
        uint8_t dst[1] = { 0 };
        TASK_CHECK(protect_apply_residual(badpred, 1, badres, 1, dst, 1) != 0);
        TASK_CHECK(dst[0] == 0); /* helper writes nothing on failure */
    }
    return 0;
}

static int case_residual_error_rejection(void)
{
    unsigned char wire[512];
    ibw_t w;
    protect_br_t br;
    protect_leaf_t leaf;
    int16_t res[PROTECT_LEAF_RES_N];
    int i;
    char text[1024];
    protect_map_t m;
    char err[256];

    for (i = 0; i < PROTECT_LEAF_RES_N; ++i) res[i] = 0;

    /* Truncated leaf: only the first 8 bits survive. */
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0, 0, 0, 0, res);
    TASK_CHECK(!w.err);
    protect_br_init(&br, wire, 1, 0); /* one byte only */
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1, 4, 1) != 0);

    /* Residual beyond -255..255. */
    res[5] = 300;
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0, 0, 0, 0, res);
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1, 4, 1) != 0);
    res[5] = -256;
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0, 0, 0, 0, res);
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1, 4, 1) != 0);
    res[5] = 0;

    /* Illegal intra mode relative to the frame header allowance. */
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0, 9, 0, 0, res); /* 9 not allowed when num_intra_modes=4 */
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1, 4, 1) != 0);
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 0, 10, 0, 0, res); /* beyond the 10-mode enum */
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1, 10, 1) != 0);

    /* Inter type inside an I frame. */
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 1, 0, 0, 0, res);
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 1 /*I*/, 4, 1) != 0);

    /* Reference index not available. */
    ibw_init(&w, wire, sizeof wire);
    ibw_leaf(&w, 1, 2, 0, 0, res);
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 0, 4, 1 /*only one ref*/) != 0);

    /* MV outside int16. */
    ibw_init(&w, wire, sizeof wire);
    ibw_bits(&w, 1, 1);      /* pred_type inter */
    ibw_bits(&w, 2, 0);      /* ref 0 */
    ibw_eg(&w, 40000);       /* far beyond int16 quarter-pel range */
    ibw_eg(&w, 0);
    for (i = 0; i < PROTECT_LEAF_RES_N; ++i) ibw_eg(&w, 0);
    protect_br_init(&br, wire, sizeof wire, 0);
    TASK_CHECK(protect_leaf_read(&br, &leaf, 0, 4, 1) != 0);

    /* Bad protection map texts. */
    protect_map_init(&m);
    TASK_CHECK(protect_map_parse_text("BAD_TAG 96 64 6\n", 17, 96, 64, 6, &m, err, sizeof err) != 0);
    protect_map_free(&m);

    /* A complete well-formed map parses and exposes geometry. */
    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 96 64 6\n", PROTECT_TAG);
    {
        size_t base = strlen(text);
        int b;
        for (b = 0; b < (96 / 8) * (64 / 8) * 6; ++b) {
            if (base + b < sizeof text - 2)
                text[base + b] = '0';
        }
        text[base + (96 / 8) * (64 / 8) * 6] = '\0';
    }
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 96, 64, 6, &m, err, sizeof err) == 0);
    TASK_CHECK(m.ux == 12 && m.uy == 8 && m.units_per_frame == 96 && m.frames == 6);
    protect_map_free(&m);

    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 96 64 6\n0 1 2\n", PROTECT_TAG); /* stray digit char */
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 96, 64, 6, &m, err, sizeof err) != 0);
    protect_map_free(&m);

    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 96 64 5\n", PROTECT_TAG); /* frame count mismatch */
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 96, 64, 6, &m, err, sizeof err) != 0);
    protect_map_free(&m);

    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 96 64 6\n0 1\n", PROTECT_TAG); /* far too few bits */
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 96, 64, 6, &m, err, sizeof err) != 0);
    protect_map_free(&m);

    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 100 64 6\n", PROTECT_TAG); /* geometry mismatch */
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 96, 64, 6, &m, err, sizeof err) != 0);
    protect_map_free(&m);

    /* Valid dense (no whitespace between bits) map is also accepted. */
    protect_map_init(&m);
    snprintf(text, sizeof text, "%s 16 16 1\n1010", PROTECT_TAG);
    TASK_CHECK(protect_map_parse_text(text, strlen(text), 16, 16, 1, &m, err, sizeof err) == 0);
    TASK_CHECK(m.ux == 2 && m.uy == 2 && m.units_per_frame == 4);
    TASK_CHECK(protect_map_unit(&m, 0, 0, 0) == 1);
    TASK_CHECK(protect_map_unit(&m, 0, 1, 0) == 0);
    TASK_CHECK(protect_map_unit(&m, 0, 0, 1) == 1);
    protect_map_free(&m);
    return 0;
}

static int case_residual_map_geometry(void)
{
    protect_map_t m;
    int x, y;
    protect_map_init(&m);
    TASK_CHECK(protect_map_init_geometry(&m, 96, 64) == 0);
    TASK_CHECK(protect_map_ensure_frame(&m, 0) == 0);
    TASK_CHECK(protect_map_ensure_frame(&m, 3) == 0); /* growth + publish */
    TASK_CHECK(m.frames == 4);
    /* Frame 3 must be queryable after capacity growth bookkeeping. */
    TASK_CHECK(protect_map_set_unit(&m, 3, 11, 7, 1) == 0);
    TASK_CHECK(protect_map_unit(&m, 3, 11, 7) == 1);
    TASK_CHECK(protect_map_unit(&m, 2, 11, 7) == 0);

    /* Frame 3 has only unit (ux=11,uy=7) set (bottom-right, x88..95,y56..63). */
    TASK_CHECK(protect_node_intersects(&m, 3, 0, 0, 64) == 0);   /* top-left 64 SB: cols 0..7 */
    TASK_CHECK(protect_node_intersects(&m, 3, 0, 64, 64) == 1);  /* right 64 SB clipped to cols 8..11 */
    TASK_CHECK(protect_node_intersects(&m, 3, 56, 88, 8) == 1);  /* 8x8 exactly at unit (11,7) */
    TASK_CHECK(protect_node_intersects(&m, 3, 0, 0, 8) == 0);

    /* Luma vs 4:2:0 chroma coordinate mapping. */
    protect_map_free(&m);
    protect_map_init(&m);
    TASK_CHECK(protect_map_init_geometry(&m, 16, 16) == 0);
    TASK_CHECK(protect_map_ensure_frame(&m, 0) == 0);
    TASK_CHECK(protect_map_set_unit(&m, 0, 1, 0, 1) == 0); /* luma unit ux=1,uy=0: x8..15,y0..7 */
    for (y = 0; y < 8; ++y)
        for (x = 0; x < 16; ++x)
            TASK_CHECK(protect_sample_plane(&m, 0, PROTECT_PLANE_Y, x, y) == ((x >> 3) == 1));
    /* Chroma sample (cx=4,cy=0) maps to luma unit (1,0) -> protected. */
    TASK_CHECK(protect_sample_plane(&m, 0, PROTECT_PLANE_U, 3, 0) == 0); /* cx3 -> ux0 */
    TASK_CHECK(protect_sample_plane(&m, 0, PROTECT_PLANE_U, 4, 0) == 1); /* cx4 -> ux1 */
    TASK_CHECK(protect_sample_plane(&m, 0, PROTECT_PLANE_V, 7, 7) == 0); /* cy7 -> uy1 */
    protect_map_free(&m);
    return 0;
}

/* ================================================================== */
/* Group: Filter                                                       */
/* ================================================================== */

static int build_quadrant_frame(yuv_frame_t *f, int w, int h)
{
    int y, x;
    create_yuv_frame_lbd(f, w, h, 420, 0, 0, 8, 8);
    if (!f->y || !f->u || !f->v)
        return -1;
    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x) {
            int v;
            if (x < w / 2 && y < h / 2) v = 200;       /* TL */
            else if (x >= w / 2 && y < h / 2) v = 120; /* TR */
            else if (x < w / 2) v = 60;                /* BL */
            else v = 40;                               /* BR */
            f->y[y * f->stride_y + x] = (uint8_t)v;
        }
    for (y = 0; y < h / 2; ++y)
        for (x = 0; x < w / 2; ++x)
            f->u[y * f->stride_c + x] = (uint8_t)((x < w / 4 && y < h / 4) ? 210 : 90);
    for (y = 0; y < h / 2; ++y)
        for (x = 0; x < w / 2; ++x)
            f->v[y * f->stride_c + x] = (uint8_t)((x >= w / 4 && y >= h / 4) ? 30 : 170);
    return 0;
}

static deblock_data_t *make_intra_deblock_data(int w, int h)
{
    int gw = w / MIN_PB_SIZE, gh = h / MIN_PB_SIZE;
    deblock_data_t *dd = (deblock_data_t *)calloc((size_t)gw * gh, sizeof(deblock_data_t));
    int i;
    if (!dd)
        return NULL;
    for (i = 0; i < gw * gh; ++i) {
        dd[i].mode = MODE_INTRA;
        dd[i].size = MIN_BLOCK_SIZE; /* 8 */
        dd[i].cbp.y = dd[i].cbp.u = dd[i].cbp.v = 1;
    }
    return dd;
}

static int case_filter_deblock_hand(void)
{
    enum { W = 16, H = 16 };
    yuv_frame_t f;
    deblock_data_t *dd;
    protect_map_t m;
    uint8_t ybefore[W * H];
    uint8_t ubefore[H / 2][W / 2];
    int y, x;
    int protected_unchanged = 1, unprotected_changed = 0;
    int protected_checked = 0;

    memset(&f, 0, sizeof f);
    TASK_CHECK(build_quadrant_frame(&f, W, H) == 0);
    dd = make_intra_deblock_data(W, H);
    TASK_CHECK(dd != NULL);

    memcpy(ybefore, f.y, W * H); /* W == stride_y == 16 here */
    for (y = 0; y < H / 2; ++y)
        for (x = 0; x < W / 2; ++x)
            ubefore[y][x] = f.u[y * f.stride_c + x];

    protect_map_init(&m);
    TASK_CHECK(protect_map_init_geometry(&m, W, H) == 0);
    TASK_CHECK(protect_map_ensure_frame(&m, 0) == 0);
    /* mask 2x2 units: [[0,1],[1,1]] -- only TL luma unit unprotected */
    TASK_CHECK(protect_map_set_unit(&m, 0, 0, 0, 0) == 0);
    TASK_CHECK(protect_map_set_unit(&m, 0, 1, 0, 1) == 0);
    TASK_CHECK(protect_map_set_unit(&m, 0, 0, 1, 1) == 0);
    TASK_CHECK(protect_map_set_unit(&m, 0, 1, 1, 1) == 0);

    deblock_frame_y_lbd(&f, dd, W, H, 40 /*qp*/, 8, &m, 0);
    deblock_frame_uv_lbd(&f, dd, W, H, 40, 8, &m, 0);

    /* Every protected luma sample must be bit-identical after the filter. */
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x) {
            if (protect_sample_plane(&m, 0, PROTECT_PLANE_Y, x, y)) {
                ++protected_checked;
                if (f.y[y * f.stride_y + x] != ybefore[y * W + x])
                    protected_unchanged = 0;
            }
        }
    TASK_CHECK(protected_checked == 3 * 64); /* 3 of 4 units */
    TASK_CHECK(protected_unchanged);

    /* The unprotected TL unit must actually receive deblock updates on the
     * edge-adjacent write positions (vertical edge x=8 writes cols 6,7 for
     * rows 0..7; horizontal edge y=8 writes rows 6,7 for cols 0..7). */
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x) {
            int in_tl = (x < 8 && y < 8);
            int edge_write =
                (y < 8 && (x == 6 || x == 7)) ||   /* vertical edge j=8 p-side */
                (x < 8 && (y == 6 || y == 7));      /* horizontal edge i=8 p-side */
            if (in_tl && edge_write &&
                f.y[y * f.stride_y + x] != ybefore[y * W + x])
                ++unprotected_changed;
        }
    TASK_CHECK(unprotected_changed > 0);

    /* Chroma: protected top-right/bottom units keep U samples; the one
     * unprotected chroma write at (cx=3, cy=0/1) must update. */
    {
        int cprotected_ok = 1, cchanged = 0;
        for (y = 0; y < H / 2; ++y)
            for (x = 0; x < W / 2; ++x) {
                if (protect_sample_plane(&m, 0, PROTECT_PLANE_U, x, y)) {
                    if (f.u[y * f.stride_c + x] != ubefore[y][x])
                        cprotected_ok = 0;
                } else if ((x == 3 && (y == 0 || y == 1)) &&
                           f.u[y * f.stride_c + x] != ubefore[y][x]) {
                    ++cchanged;
                }
            }
        TASK_CHECK(cprotected_ok);
        TASK_CHECK(cchanged > 0);
    }

    /* Control run with no map: the edge inside the protected TR unit must
     * now be written, proving the hand image actually exercises deblock. */
    {
        yuv_frame_t g;
        deblock_data_t *dd2 = make_intra_deblock_data(W, H);
        uint8_t snap[W * H];
        memset(&g, 0, sizeof g);
        TASK_CHECK(build_quadrant_frame(&g, W, H) == 0);
        TASK_CHECK(dd2 != NULL);
        memcpy(snap, g.y, W * H);
        deblock_frame_y_lbd(&g, dd2, W, H, 40, 8, NULL, 0);
        TASK_CHECK(g.y[0 * g.stride_y + 8] != snap[0 * W + 8]); /* TR edge q0 */
        close_yuv_frame_lbd(&g);
        free(dd2);
    }

    close_yuv_frame_lbd(&f);
    free(dd);
    protect_map_free(&m);
    return 0;
}

static int case_filter_clpf_hand(void)
{
    enum { W = 16, H = 16 };
    yuv_frame_t f;
    deblock_data_t *dd;
    protect_map_t m;
    uint8_t ybefore[W * H];
    uint8_t ubefore[H / 2][W / 2];
    int y, x;
    int prot_ok_y = 1, changed_out_y = 0;
    int prot_ok_u = 1, changed_out_u = 0;

    memset(&f, 0, sizeof f);
    create_yuv_frame_lbd(&f, W, H, 420, 0, 0, 8, 8);
    TASK_CHECK(f.y != NULL);
    /* Moderate-contrast checkerboard: CLPF's constrained taps actually move
     * these samples (a 0/255 board is beyond the filter's damping reach). */
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x)
            f.y[y * f.stride_y + x] = (uint8_t)((x ^ y) & 1 ? 140 : 120);
    for (y = 0; y < H / 2; ++y)
        for (x = 0; x < W / 2; ++x)
            f.u[y * f.stride_c + x] = (uint8_t)((x ^ y) & 1 ? 140 : 120);
    for (y = 0; y < H / 2; ++y)
        for (x = 0; x < W / 2; ++x)
            f.v[y * f.stride_c + x] = 128;

    dd = make_intra_deblock_data(W, H);
    TASK_CHECK(dd != NULL);
    memcpy(ybefore, f.y, W * H);
    for (y = 0; y < H / 2; ++y)
        for (x = 0; x < W / 2; ++x)
            ubefore[y][x] = f.u[y * f.stride_c + x];

    /* Protect only the top-left 8x8 luma unit (and its 4x4 chroma). */
    protect_map_init(&m);
    TASK_CHECK(protect_map_init_geometry(&m, W, H) == 0);
    TASK_CHECK(protect_map_ensure_frame(&m, 0) == 0);
    TASK_CHECK(protect_map_set_unit(&m, 0, 0, 0, 1) == 0);

    /* Strength 4, filter FB log2=4 (16px), no per-FB decision callback. */
    clpf_frame_lbd(&f, &f, dd, NULL, 0, 4, 4, 8, PLANE_Y, 32, NULL, &m, 0);
    for (y = 0; y < H; ++y)
        for (x = 0; x < W; ++x) {
            int now = f.y[y * f.stride_y + x];
            int before = ybefore[y * W + x];
            if (protect_sample_plane(&m, 0, PROTECT_PLANE_Y, x, y)) {
                if (now != before) prot_ok_y = 0;
            } else if (now != before) {
                ++changed_out_y;
            }
        }
    TASK_CHECK(prot_ok_y);
    TASK_CHECK(changed_out_y > 0);

    /* Chroma plane: top-left 4x4 maps to the protected unit. */
    clpf_frame_lbd(&f, &f, dd, NULL, 0, 4, 4, 8, PLANE_U, 32, NULL, &m, 0);
    for (y = 0; y < H / 2; ++y)
        for (x = 0; x < W / 2; ++x) {
            int now = f.u[y * f.stride_c + x];
            int before = ubefore[y][x];
            if (protect_sample_plane(&m, 0, PROTECT_PLANE_U, x, y)) {
                if (now != before) prot_ok_u = 0;
            } else if (now != before) {
                ++changed_out_u;
            }
        }
    TASK_CHECK(prot_ok_u);
    TASK_CHECK(changed_out_u > 0);

    /* Enable/strength boundary: strength=1 still filters unprotected samples
     * while the protected block stays exact. */
    memcpy(f.y, ybefore, W * H);
    clpf_frame_lbd(&f, &f, dd, NULL, 0, 1, 4, 8, PLANE_Y, 32, NULL, &m, 0);
    {
        int tl_ok = 1, out_changed = 0;
        for (y = 0; y < H; ++y)
            for (x = 0; x < W; ++x) {
                int now = f.y[y * f.stride_y + x];
                int before = ybefore[y * W + x];
                if (protect_sample_plane(&m, 0, PROTECT_PLANE_Y, x, y)) {
                    if (now != before) tl_ok = 0;
                } else if (now != before) {
                    ++out_changed;
                }
            }
        TASK_CHECK(tl_ok);
        TASK_CHECK(out_changed > 0);
    }

    close_yuv_frame_lbd(&f);
    free(dd);
    protect_map_free(&m);
    return 0;
}

static int case_filter_map_null_is_identity_path(void)
{
    /* With a NULL map the filter write path must behave like the original
     * codec: deblock changes the crafted edge and CLPF changes checkerboard. */
    enum { W = 16, H = 16 };
    yuv_frame_t f;
    deblock_data_t *dd;
    uint8_t snap[W * H];
    memset(&f, 0, sizeof f);
    TASK_CHECK(build_quadrant_frame(&f, W, H) == 0);
    dd = make_intra_deblock_data(W, H);
    TASK_CHECK(dd != NULL);
    memcpy(snap, f.y, W * H);
    deblock_frame_y_lbd(&f, dd, W, H, 40, 8, NULL, 0);
    TASK_CHECK(f.y[0 * f.stride_y + 7] != snap[0 * W + 7]);
    close_yuv_frame_lbd(&f);
    free(dd);

    memset(&f, 0, sizeof f);
    create_yuv_frame_lbd(&f, W, H, 420, 0, 0, 8, 8);
    TASK_CHECK(f.y != NULL);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            f.y[y * f.stride_y + x] = (uint8_t)((x ^ y) & 1 ? 140 : 120);
    dd = make_intra_deblock_data(W, H);
    memcpy(snap, f.y, W * H);
    clpf_frame_lbd(&f, &f, dd, NULL, 0, 4, 4, 8, PLANE_Y, 32, NULL, NULL, 0);
    {
        int changed = 0;
        for (int i = 0; i < W * H; ++i)
            if (f.y[i / W * f.stride_y + i % W] != snap[i])
                ++changed;
        TASK_CHECK(changed > 0);
    }
    close_yuv_frame_lbd(&f);
    free(dd);
    return 0;
}

/* ================================================================== */
/* Group: Reference (real binaries, six moving 96x64 frames)           */
/* ================================================================== */

#define REF_W 96
#define REF_H 64
#define REF_N 6
#define REF_FRAME_BYTES ((size_t)REF_W * REF_H * 3 / 2)
#define REF_TOTAL_BYTES (REF_FRAME_BYTES * REF_N)

/* Deterministic moving colored texture plus fine 1-pixel text strokes. */
static void ref_generate_material(const char *path)
{
    FILE *f = fopen(path, "wb");
    int k, y, x;
    /* 5x7 glyph patterns for a small "THOR"-like set of stroke shapes. */
    static const char *glyphs[4][7] = {
        { "11111", "00100", "00100", "00100", "00100", "00100", "00100" }, /* T */
        { "10001", "10001", "10001", "11111", "10001", "10001", "10001" }, /* H */
        { "01110", "10001", "10000", "10000", "10000", "10001", "01110" }, /* O */
        { "11110", "10001", "10001", "11110", "10100", "10010", "10001" }, /* R */
    };
    if (!f)
        return;
    for (k = 0; k < REF_N; ++k) {
        for (y = 0; y < REF_H; ++y) {
            for (x = 0; x < REF_W; ++x) {
                int v = 24 + ((x * 7 + y * 5 + k * 13) % 200);
                /* fine text band around y 8..16, x 12..47; glyphs slide */
                int gx = x - (12 + (k % 3));
                int gy = y - 8;
                if (gy >= 0 && gy < 7 && gx >= 0 && gx < 20) {
                    int gi = gx / 5, px = gx % 5;
                    if (gi < 4 && glyphs[gi][gy][px] == '1')
                        v = ((k + x + y) & 1) ? 245 : 12;
                }
                fputc((unsigned char)v, f);
            }
        }
        for (y = 0; y < REF_H / 2; ++y)
            for (x = 0; x < REF_W / 2; ++x)
                fputc((unsigned char)(128 + ((x * 3 + y * 2 + k * 17) % 61) - 30), f);
        for (y = 0; y < REF_H / 2; ++y)
            for (x = 0; x < REF_W / 2; ++x)
                fputc((unsigned char)(128 + ((x * 5 + y * 3 + k * 11) % 71) - 35), f);
    }
    fclose(f);
}

/* Moving 4x3 protected window whose column start walks 3..8: it crosses the
 * 64px superblock boundary (unit column 8) between frames 3 and 4. */
static void ref_write_moving_mask(const char *path)
{
    FILE *f = fopen(path, "w");
    int k, uy, ux;
    if (!f)
        return;
    fprintf(f, "%s %d %d %d\n", PROTECT_TAG, REF_W, REF_H, REF_N);
    for (k = 0; k < REF_N; ++k) {
        int c0 = 3 + k;
        for (uy = 0; uy < REF_H / 8; ++uy)
            for (ux = 0; ux < REF_W / 8; ++ux) {
                int v = (uy >= 1 && uy <= 3 && ux >= c0 && ux <= c0 + 2) ? 1 : 0;
                fprintf(f, "%d ", v);
            }
        fputc('\n', f);
    }
    fclose(f);
}

static void ref_write_const_mask(const char *path, int value)
{
    FILE *f = fopen(path, "w");
    int k, i;
    if (!f)
        return;
    fprintf(f, "%s %d %d %d\n", PROTECT_TAG, REF_W, REF_H, REF_N);
    for (k = 0; k < REF_N; ++k) {
        for (i = 0; i < (REF_W / 8) * (REF_H / 8); ++i)
            fprintf(f, "%d ", value);
        fputc('\n', f);
    }
    fclose(f);
}

static int ref_prepare_dir(const char *dir)
{
    char cmd[1024];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", dir, dir);
    if (run_shell(cmd) != 0)
        return -1;
    return 0;
}

/* Run the real encoder with the mandated demo-style configuration. */
static int ref_encode(const char *dir, const char *mask_name, const char *extra)
{
    char cmd[4096];
    const char *enc = thorenc_path();
    snprintf(cmd, sizeof cmd,
             "'%s' -if '%s/input.yuv' -of '%s/stream.bit' -rf '%s/encoder.yuv' "
             "-width %d -height %d -n %d -qp 32 -log2_sb_size 6 "
             "-deblocking 1 -clpf 1 -cdef 0 -enable_cfl_intra 0 -enable_cfl_inter 0 "
             "-enable_pb_split 0 -enable_tb_split 0 -num_reorder_pics 0 -interp_ref 0 "
             "-max_num_ref 1 -encoder_speed 2 -protect '%s/%s' %s > '%s/encode.log' 2>&1",
             enc, dir, dir, dir, REF_W, REF_H, REF_N, dir, mask_name,
             extra ? extra : "", dir);
    return run_shell(cmd);
}

static int ref_decode(const char *dir, const char *stream_name, const char *out_name)
{
    char cmd[2048];
    const char *dec = thordec_path();
    snprintf(cmd, sizeof cmd, "'%s' '%s/%s' '%s/%s' > '%s/decode.log' 2>&1",
             dec, dir, stream_name, dir, out_name, dir);
    return run_shell(cmd);
}

/* Compare three YUV files with frame/plane/coordinate first-failure reporting.
 * Returns 0 if encoder reconstruction equals decoder output everywhere. */
static int ref_compare_enc_dec(const char *dir)
{
    char pa[512], pb[512];
    size_t la, lb;
    unsigned char *a, *b;
    int k, p, y, x;
    snprintf(pa, sizeof pa, "%s/encoder.yuv", dir);
    snprintf(pb, sizeof pb, "%s/decoded.yuv", dir);
    a = read_whole_file(pa, &la);
    b = read_whole_file(pb, &lb);
    if (!a || !b || la != REF_TOTAL_BYTES || lb != REF_TOTAL_BYTES) {
        fprintf(stderr, "REF compare: bad yuv sizes enc=%zu dec=%zu (want %zu)\n",
                la, lb, REF_TOTAL_BYTES);
        free(a); free(b);
        return -1;
    }
    for (k = 0; k < REF_N; ++k) {
        for (p = 0; p < 3; ++p) {
            int pw = p ? REF_W / 2 : REF_W;
            int ph = p ? REF_H / 2 : REF_H;
            size_t plane_off = (size_t)k * REF_FRAME_BYTES +
                (p == 0 ? 0 : (size_t)REF_W * REF_H + (p == 2 ? (size_t)(REF_W / 2) * (REF_H / 2) : 0));
            for (y = 0; y < ph; ++y)
                for (x = 0; x < pw; ++x) {
                    size_t idx = plane_off + (size_t)y * pw + x;
                    if (a[idx] != b[idx]) {
                        fprintf(stderr, "REF enc/dec mismatch first at frame=%d plane=%d x=%d y=%d enc=%d dec=%d\n",
                                k, p, x, y, a[idx], b[idx]);
                        free(a); free(b);
                        return -1;
                    }
                }
        }
    }
    free(a); free(b);
    return 0;
}

/* Verify protected samples equal the source and count lossy unprotected
 * samples, using the mask file as the domain map. */
static int ref_check_protection(const char *dir, protect_map_t *pm,
                                long *protected_count, long *lossy_count)
{
    char pi[512], pd[512];
    size_t li, ld;
    unsigned char *inp, *dec;
    int k, p, y, x;
    long prot = 0, lossy = 0;
    snprintf(pi, sizeof pi, "%s/input.yuv", dir);
    snprintf(pd, sizeof pd, "%s/decoded.yuv", dir);
    inp = read_whole_file(pi, &li);
    dec = read_whole_file(pd, &ld);
    if (!inp || !dec || li != REF_TOTAL_BYTES || ld != REF_TOTAL_BYTES) {
        fprintf(stderr, "REF protect: bad yuv sizes\n");
        free(inp); free(dec);
        return -1;
    }
    for (k = 0; k < REF_N; ++k) {
        for (p = 0; p < 3; ++p) {
            int pw = p ? REF_W / 2 : REF_W;
            int ph = p ? REF_H / 2 : REF_H;
            size_t plane_off = (size_t)k * REF_FRAME_BYTES +
                (p == 0 ? 0 : (size_t)REF_W * REF_H + (p == 2 ? (size_t)(REF_W / 2) * (REF_H / 2) : 0));
            for (y = 0; y < ph; ++y)
                for (x = 0; x < pw; ++x) {
                    size_t idx = plane_off + (size_t)y * pw + x;
                    int isprot = protect_sample_plane(pm, k, p, x, y);
                    if (isprot) {
                        ++prot;
                        if (inp[idx] != dec[idx]) {
                            fprintf(stderr, "REF PROTECT mismatch frame=%d plane=%d x=%d y=%d input=%d decoded=%d\n",
                                    k, p, x, y, inp[idx], dec[idx]);
                            free(inp); free(dec);
                            return -1;
                        }
                    } else if (inp[idx] != dec[idx]) {
                        ++lossy;
                    }
                }
        }
    }
    if (protected_count) *protected_count = prot;
    if (lossy_count) *lossy_count = lossy;
    free(inp); free(dec);
    return 0;
}

static int ref_check_magic_and_packets(const char *dir, const char *stream_name)
{
    char ps[512];
    size_t len;
    unsigned char *s;
    unsigned packets = 0;
    size_t off = 0;
    snprintf(ps, sizeof ps, "%s/%s", dir, stream_name);
    s = read_whole_file(ps, &len);
    if (!s)
        return -1;
    if (len < 9 || memcmp(s + 4, protect_magic, PROTECT_MAGIC_LEN) != 0) {
        fprintf(stderr, "REF: missing TL magic in %s\n", ps);
        free(s);
        return -1;
    }
    while (off + 4 <= len) {
        unsigned size = ((unsigned)s[off] << 24) | ((unsigned)s[off + 1] << 16) |
                        ((unsigned)s[off + 2] << 8) | s[off + 3];
        if (size == 0 || off + 4 + size > len) {
            fprintf(stderr, "REF: bad packet framing at off=%zu size=%u len=%zu\n", off, size, len);
            free(s);
            return -1;
        }
        off += 4 + size;
        ++packets;
    }
    free(s);
    return packets == REF_N ? 0 : -1;
}

static int case_ref_six_frames_moving(void)
{
    const char *dir = ".task-build/protect-tests/moving";
    protect_map_t pm;
    long prot = 0, lossy = 0;
    char cmd[2048];

    TASK_CHECK(ref_prepare_dir(dir) == 0);
    ref_generate_material(".task-build/protect-tests/input.yuv");
    /* The shared material lives one level up; copy into the case dir. */
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    ref_write_moving_mask(".task-build/protect-tests/moving-mask.txt");
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/moving-mask.txt' '%s/mask.txt'", dir);
    TASK_CHECK(run_shell(cmd) == 0);

    protect_map_init(&pm);
    {
        char mp[512]; char err[256];
        snprintf(mp, sizeof mp, "%s/mask.txt", dir);
        TASK_CHECK(protect_map_load_file(mp, REF_W, REF_H, REF_N, &pm, err, sizeof err) == 0);
    }
    /* Mask must move and cross the SB boundary (unit col 8 appears). */
    {
        int k, moves = 0, cross = 0;
        for (k = 1; k < REF_N; ++k)
            if (memcmp(pm.unit + (size_t)(k - 1) * pm.units_per_frame,
                       pm.unit + (size_t)k * pm.units_per_frame,
                       (size_t)pm.units_per_frame) != 0)
                ++moves;
        for (k = 0; k < REF_N; ++k)
            if (protect_map_unit(&pm, k, 8, 1) || protect_map_unit(&pm, k, 8, 2) ||
                protect_map_unit(&pm, k, 8, 3))
                cross = 1;
        TASK_CHECK(moves > 0);
        TASK_CHECK(cross);
    }

    TASK_CHECK(ref_encode(dir, "mask.txt", NULL) == 0);
    {
        char p[512];
        snprintf(p, sizeof p, "%s/stream.bit", dir); TASK_CHECK(file_exists(p));
        snprintf(p, sizeof p, "%s/encoder.yuv", dir); TASK_CHECK(file_exists(p));
    }
    TASK_CHECK(ref_decode(dir, "stream.bit", "decoded.yuv") == 0);
    TASK_CHECK(ref_compare_enc_dec(dir) == 0);
    TASK_CHECK(ref_check_protection(dir, &pm, &prot, &lossy) == 0);
    TASK_CHECK(prot > 0);
    TASK_CHECK(lossy > 0); /* non-protected area stays lossy */
    TASK_CHECK(ref_check_magic_and_packets(dir, "stream.bit") == 0);

    /* Deterministic re-decode: running Thordec again gives identical YUV. */
    TASK_CHECK(ref_decode(dir, "stream.bit", "decoded2.yuv") == 0);
    {
        char a[512], b[512];
        size_t la, lb;
        unsigned char *x, *y;
        snprintf(a, sizeof a, "%s/decoded.yuv", dir);
        snprintf(b, sizeof b, "%s/decoded2.yuv", dir);
        x = read_whole_file(a, &la); y = read_whole_file(b, &lb);
        TASK_CHECK(x && y && la == lb && memcmp(x, y, la) == 0);
        free(x); free(y);
    }
    protect_map_free(&pm);
    return 0;
}

static int case_ref_all_zero_mask(void)
{
    const char *dir = ".task-build/protect-tests/allzero";
    protect_map_t pm;
    long prot = -1, lossy = 0;
    char cmd[1024], mp[512], err[256];
    TASK_CHECK(ref_prepare_dir(dir) == 0);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    ref_write_const_mask(".task-build/protect-tests/allzero-mask.txt", 0);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/allzero-mask.txt' '%s/mask.txt'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    snprintf(mp, sizeof mp, "%s/mask.txt", dir);
    protect_map_init(&pm);
    TASK_CHECK(protect_map_load_file(mp, REF_W, REF_H, REF_N, &pm, err, sizeof err) == 0);
    TASK_CHECK(ref_encode(dir, "mask.txt", NULL) == 0);
    TASK_CHECK(ref_decode(dir, "stream.bit", "decoded.yuv") == 0);
    TASK_CHECK(ref_compare_enc_dec(dir) == 0);
    TASK_CHECK(ref_check_protection(dir, &pm, &prot, &lossy) == 0);
    TASK_CHECK(prot == 0);
    TASK_CHECK(lossy > 0); /* all-zero map => ordinary lossy coding */
    TASK_CHECK(ref_check_magic_and_packets(dir, "stream.bit") == 0);
    protect_map_free(&pm);
    return 0;
}

static int case_ref_all_one_mask(void)
{
    const char *dir = ".task-build/protect-tests/allone";
    protect_map_t pm;
    long prot = 0, lossy = -1;
    char cmd[1024], mp[512], err[256], ip[512], dp[512];
    size_t li, ld;
    unsigned char *inp, *dec;
    TASK_CHECK(ref_prepare_dir(dir) == 0);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    ref_write_const_mask(".task-build/protect-tests/allone-mask.txt", 1);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/allone-mask.txt' '%s/mask.txt'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    snprintf(mp, sizeof mp, "%s/mask.txt", dir);
    protect_map_init(&pm);
    TASK_CHECK(protect_map_load_file(mp, REF_W, REF_H, REF_N, &pm, err, sizeof err) == 0);
    TASK_CHECK(ref_encode(dir, "mask.txt", NULL) == 0);
    TASK_CHECK(ref_decode(dir, "stream.bit", "decoded.yuv") == 0);
    TASK_CHECK(ref_compare_enc_dec(dir) == 0);
    TASK_CHECK(ref_check_protection(dir, &pm, &prot, &lossy) == 0);
    TASK_CHECK(prot == REF_TOTAL_BYTES); /* every Y/U/V sample protected */
    TASK_CHECK(lossy == 0);
    /* With every unit protected and deblock+CLPF on, the whole frame must be
     * pixel-identical to the source after the real pipeline. */
    snprintf(ip, sizeof ip, "%s/input.yuv", dir);
    snprintf(dp, sizeof dp, "%s/decoded.yuv", dir);
    inp = read_whole_file(ip, &li);
    dec = read_whole_file(dp, &ld);
    TASK_CHECK(inp && dec && li == REF_TOTAL_BYTES && ld == REF_TOTAL_BYTES);
    TASK_CHECK(memcmp(inp, dec, REF_TOTAL_BYTES) == 0);
    free(inp); free(dec);
    protect_map_free(&pm);
    return 0;
}

static int case_ref_old_stream_compat(void)
{
    const char *dir = ".task-build/protect-tests/old";
    char cmd[4096], dp[512];
    size_t slen;
    unsigned char *s;
    TASK_CHECK(ref_prepare_dir(dir) == 0);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", dir);
    TASK_CHECK(run_shell(cmd) == 0);
    /* No -protect: original encoder path and old-style stream (no TL magic). */
    snprintf(cmd, sizeof cmd,
             "'%s' -if '%s/input.yuv' -of '%s/stream.bit' -rf '%s/encoder.yuv' "
             "-width %d -height %d -n %d -qp 32 -log2_sb_size 6 "
             "-deblocking 1 -clpf 1 -cdef 0 -enable_cfl_intra 0 -enable_cfl_inter 0 "
             "-enable_pb_split 0 -enable_tb_split 0 -num_reorder_pics 0 -interp_ref 0 "
             "-max_num_ref 1 -encoder_speed 2 > '%s/encode.log' 2>&1",
             thorenc_path(), dir, dir, dir, REF_W, REF_H, REF_N, dir);
    TASK_CHECK(run_shell(cmd) == 0);
    TASK_CHECK(ref_decode(dir, "stream.bit", "decoded.yuv") == 0);
    TASK_CHECK(ref_compare_enc_dec(dir) == 0);
    snprintf(dp, sizeof dp, "%s/stream.bit", dir);
    s = read_whole_file(dp, &slen);
    TASK_CHECK(s && slen > 9);
    TASK_CHECK(memcmp(s + 4, protect_magic, PROTECT_MAGIC_LEN) != 0); /* old stream */
    free(s);
    return 0;
}

static int case_ref_bad_mask_and_config(void)
{
    const char *dir = ".task-build/protect-tests/bad";
    char cmd[2048];
    TASK_CHECK(ref_prepare_dir(dir) == 0);
    snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", dir);
    TASK_CHECK(run_shell(cmd) == 0);

    /* Bad tag. */
    {
        const char *s = "WRONG_TAG 96 64 6\n";
        TASK_CHECK(write_whole_file(".task-build/protect-tests/bad/tag.txt", s, strlen(s)) == 0);
    }
    /* Wrong bit count. */
    {
        const char *s = "THOR_PROTECT_V1 96 64 6\n0 1 0\n";
        TASK_CHECK(write_whole_file(".task-build/protect-tests/bad/short.txt", s, strlen(s)) == 0);
    }
    /* Illegal character in bitmap. */
    {
        const char *s = "THOR_PROTECT_V1 96 64 6\n0 2 1\n";
        TASK_CHECK(write_whole_file(".task-build/protect-tests/bad/char.txt", s, strlen(s)) == 0);
    }
    /* Frame count mismatch. */
    {
        const char *s = "THOR_PROTECT_V1 96 64 3\n";
        TASK_CHECK(write_whole_file(".task-build/protect-tests/bad/frames.txt", s, strlen(s)) == 0);
    }

    TASK_CHECK(ref_encode(dir, "../bad/tag.txt", NULL) != 0);
    TASK_CHECK(!file_exists(".task-build/protect-tests/bad/stream.bit"));
    TASK_CHECK(ref_encode(dir, "../bad/short.txt", NULL) != 0);
    TASK_CHECK(!file_exists(".task-build/protect-tests/bad/stream.bit"));
    TASK_CHECK(ref_encode(dir, "../bad/char.txt", NULL) != 0);
    TASK_CHECK(!file_exists(".task-build/protect-tests/bad/stream.bit"));
    TASK_CHECK(ref_encode(dir, "../bad/frames.txt", NULL) != 0);
    TASK_CHECK(!file_exists(".task-build/protect-tests/bad/stream.bit"));

    /* Unsupported QP for the protect path must fail before output creation. */
    ref_write_moving_mask(".task-build/protect-tests/bad/good.txt");
    TASK_CHECK(ref_encode(dir, "../bad/good.txt", "-qp 10") != 0);
    TASK_CHECK(!file_exists(".task-build/protect-tests/bad/stream.bit"));
    return 0;
}

static int case_ref_truncated_and_version(void)
{
    const char *src = ".task-build/protect-tests/allone/stream.bit";
    const char *dir = ".task-build/protect-tests/err";
    char cmd[2048];
    size_t len;
    unsigned char *s;
    TASK_CHECK(ref_prepare_dir(dir) == 0);

    /* The all-one case must have produced a valid stream earlier in the
     * group order; if not, encode one here. */
    if (!file_exists(src)) {
        const char *ad = ".task-build/protect-tests/allone";
        protect_map_t pm;
        char mp[512], err[256];
        TASK_CHECK(ref_prepare_dir(ad) == 0);
        snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/input.yuv' '%s/input.yuv'", ad);
        TASK_CHECK(run_shell(cmd) == 0);
        ref_write_const_mask(".task-build/protect-tests/allone-mask.txt", 1);
        snprintf(cmd, sizeof cmd, "cp '.task-build/protect-tests/allone-mask.txt' '%s/mask.txt'", ad);
        TASK_CHECK(run_shell(cmd) == 0);
        snprintf(mp, sizeof mp, "%s/mask.txt", ad);
        protect_map_init(&pm);
        TASK_CHECK(protect_map_load_file(mp, REF_W, REF_H, REF_N, &pm, err, sizeof err) == 0);
        TASK_CHECK(ref_encode(ad, "mask.txt", NULL) == 0);
        protect_map_free(&pm);
    }

    s = read_whole_file(src, &len);
    TASK_CHECK(s && len > 400);

    /* Truncate the tail: the last packet's length prefix stays but its
     * payload is short -> decoder must fail, never decode zero padding. */
    {
        size_t cut = len > 300 ? len - 300 : 0;
        TASK_CHECK(write_whole_file(".task-build/protect-tests/err/trunc.bit", s, cut) == 0);
    }
    TASK_CHECK(ref_decode(dir, "../err/trunc.bit", "trunc.yuv") != 0);

    /* Unknown extension version byte (magic[4] at file offset 8). */
    s[8] = (unsigned char)(PROTECT_VERSION + 1);
    TASK_CHECK(write_whole_file(".task-build/protect-tests/err/badver.bit", s, len) == 0);
    TASK_CHECK(ref_decode(dir, "../err/badver.bit", "badver.yuv") != 0);

    /* A valid stream still decodes in this same binary (sanity). */
    TASK_CHECK(ref_decode(".task-build/protect-tests/allone", "stream.bit", "decoded.yuv") == 0);
    free(s);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "Residual", "eg_codewords_cross_byte",      case_residual_eg_codewords },
    { "Residual", "hand_block_three_planes",      case_residual_hand_block_planes },
    { "Residual", "error_rejection",             case_residual_error_rejection },
    { "Residual", "map_geometry_mapping",         case_residual_map_geometry },

    { "Filter",   "deblock_hand_adjacent_units",  case_filter_deblock_hand },
    { "Filter",   "clpf_hand_adjacent_units",    case_filter_clpf_hand },
    { "Filter",   "null_map_original_path",      case_filter_map_null_is_identity_path },

    { "Reference", "six_frames_moving_mask",      case_ref_six_frames_moving },
    { "Reference", "all_zero_mask_lossy",        case_ref_all_zero_mask },
    { "Reference", "all_one_mask_lossless",       case_ref_all_one_mask },
    { "Reference", "old_stream_without_protect",  case_ref_old_stream_compat },
    { "Reference", "bad_mask_and_config_reject", case_ref_bad_mask_and_config },
    { "Reference", "truncated_and_version",      case_ref_truncated_and_version },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
