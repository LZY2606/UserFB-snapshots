/*
 * tests/palette_checks.c
 *
 * Task test suite for the Thor palette (PAL) extension.  Registers the four
 * required groups (syntax, commit, rdo, stream) through task_support/check.h;
 * it deliberately has no main() (task_support/driver.c provides it).
 *
 * The syntax group contains an independent small reference bit parser that
 * checks the bytes produced by the production common/palette.c encoder.
 * The commit/rdo groups drive the real Thor encoder block machinery
 * (process_block_lbd) with read-only observer traces.  The stream group
 * runs the real Thorenc/Thordec entry points (and the built binaries via
 * system()) on generated I444 video.
 */

#include "task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* Match the scalar build configuration used by task_support/run.sh for this
 * translation unit's view of the SIMD facade.  The real objects are built
 * with -include task_support/portability.h; replicate its scalar defines. */
#undef __ARM_NEON
#undef __ARM_NEON__
#undef __SSE2__
#undef __SSE2__FAMILY
#ifndef CONFIG_BIG_ENDIAN
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define CONFIG_BIG_ENDIAN 1
#else
#define CONFIG_BIG_ENDIAN 0
#endif
#endif
#ifndef u32_zero
#define u32_zero() 0U
#endif

#include "../enc/encode_block.h" /* brings enc/mainenc.h and common/palette.h */
#include "common/common_frame.h"

extern int thor_encoder_entry(int argc, char **argv);
extern int thor_decoder_entry(int argc, char **argv);
extern const double squared_lambda_QP[52];

#define PT_W 64
#define PT_H 64
#define PT_FRAMES 5
#define PT_VIDEO ".task-build/palette_video444.yuv"

static int palette_color_eq(const palette_color_t *a, const palette_color_t *b)
{
    return a->y == b->y && a->u == b->u && a->v == b->v;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static void pt_mkdir_task(void)
{
    mkdir(".task-build", 0777);
}

static int pt_read_file(const char *path, uint8_t **out, long *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_len = n;
    return 0;
}

static int pt_file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

static int pt_run_shell(const char *cmd)
{
    int rc = system(cmd);
    if (rc == -1)
        return -1;
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

/* MSB-first bit writer used by the test's own reference packet builder. */
typedef struct {
    uint8_t *buf;
    int cap;
    int bitpos;
    int err;
} pt_bw_t;

static void pt_bw_init(pt_bw_t *w, uint8_t *buf, int cap)
{
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap = cap;
}

static void pt_bw_put(pt_bw_t *w, int n, uint32_t v)
{
    for (int i = n - 1; i >= 0; i--) {
        int byte = w->bitpos >> 3;
        int shift = 7 - (w->bitpos & 7);
        if (byte >= w->cap) {
            w->err = 1;
            return;
        }
        if ((v >> i) & 1u)
            w->buf[byte] |= (uint8_t)(1u << shift);
        else
            w->buf[byte] &= (uint8_t)~(1u << shift);
        w->bitpos++;
    }
}

/* ------------------------------------------------------------------ */
/* Independent reference parser for the palette block syntax          */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *b;
    int nbytes;
    int pos; /* bits */
    int err;
} pt_rb_t;

static void pt_rb_init(pt_rb_t *r, const uint8_t *b, int nbytes)
{
    memset(r, 0, sizeof(*r));
    r->b = b;
    r->nbytes = nbytes;
}

static int pt_rb_get(pt_rb_t *r, int n, uint32_t *v)
{
    uint32_t x = 0;
    for (int i = 0; i < n; i++) {
        if (r->pos >= r->nbytes * 8) {
            r->err = 1;
            return -1;
        }
        int bit = (r->b[r->pos >> 3] >> (7 - (r->pos & 7))) & 1;
        r->pos++;
        x = (x << 1) | (uint32_t)bit;
    }
    *v = x;
    return 0;
}

typedef struct {
    palette_color_t table[PALETTE_K_MAX];
    int k;
    int w;
    int sym[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    uint8_t y[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    uint8_t u[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    uint8_t v[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int escape_count;
    int pred[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int hit_bit[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX]; /* 1 = hit (single 0) */
    int pix_start[PALETTE_BLOCK_MAX * PALETTE_BLOCK_MAX];
    int bits_consumed;
} pt_refpal_t;

/* Independent decode of a production palette payload (no call into
 * palette_decode_block). */
static int pt_ref_parse(pt_rb_t *rb, int size, const palette_cache_t *cache,
                        pt_refpal_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t km1 = 0;
    if (pt_rb_get(rb, 3, &km1))
        return -1;
    out->k = (int)km1 + 1;
    if (out->k < 1 || out->k > 8)
        return -2;
    for (int j = 0; j < out->k; j++) {
        uint32_t flag = 0;
        if (pt_rb_get(rb, 1, &flag))
            return -1;
        if (flag) {
            uint32_t pos = 0;
            if (pt_rb_get(rb, 4, &pos))
                return -1;
            if ((int)pos >= cache->count)
                return -3;
            out->table[j] = cache->entry[pos];
        } else {
            uint32_t trip = 0;
            if (pt_rb_get(rb, 24, &trip))
                return -1;
            out->table[j].y = (uint8_t)((trip >> 16) & 0xff);
            out->table[j].u = (uint8_t)((trip >> 8) & 0xff);
            out->table[j].v = (uint8_t)(trip & 0xff);
        }
        for (int t = 0; t < j; t++)
            if (out->table[t].y == out->table[j].y &&
                out->table[t].u == out->table[j].u &&
                out->table[t].v == out->table[j].v)
                return -4;
    }
    out->w = palette_index_width(out->k);
    int npix = size * size;
    for (int p = 0; p < npix; p++) {
        int x = p % size, y = p / size;
        int pred = 0;
        if (x > 0 && out->sym[p - 1] != out->k)
            pred = out->sym[p - 1];
        else if (y > 0 && out->sym[p - size] != out->k)
            pred = out->sym[p - size];
        out->pred[p] = pred;
        out->pix_start[p] = rb->pos;
        uint32_t hit = 0;
        if (pt_rb_get(rb, 1, &hit))
            return -1;
        out->hit_bit[p] = (int)hit;
        int sym;
        palette_color_t c;
        if (hit == 0) {
            sym = pred;
            c = out->table[sym];
        } else {
            uint32_t idx = 0;
            if (pt_rb_get(rb, out->w, &idx))
                return -1;
            if ((int)idx > out->k)
                return -2;
            sym = (int)idx;
            if (sym == out->k) {
                uint32_t trip = 0;
                if (pt_rb_get(rb, 24, &trip))
                    return -1;
                c.y = (uint8_t)((trip >> 16) & 0xff);
                c.u = (uint8_t)((trip >> 8) & 0xff);
                c.v = (uint8_t)(trip & 0xff);
                out->escape_count++;
            } else {
                c = out->table[sym];
            }
        }
        out->sym[p] = sym;
        out->y[p] = c.y;
        out->u[p] = c.u;
        out->v[p] = c.v;
    }
    out->bits_consumed = rb->pos;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Crafted block sources                                              */
/* ------------------------------------------------------------------ */

static void pt_fill_const(uint8_t *y, uint8_t *u, uint8_t *v, int n,
                          palette_color_t c)
{
    for (int i = 0; i < n; i++) {
        y[i] = c.y;
        u[i] = c.u;
        v[i] = c.v;
    }
}

/* Palette-friendly repeating-pane I444 frame (used by the real encoder
 * harnesses and the generated five-frame video). */
static void pt_pane_pixel(int f, int x, int y, int p, uint8_t *out)
{
    static const unsigned char c[8][3] = {
        {235, 128, 128}, {128, 128, 240}, {128, 240, 128}, {200, 64, 200},
        {64, 200, 200},  {240, 200, 64},  {90, 90, 200},   {210, 210, 60}
    };
    int tile = 8;
    int tx = x / tile, ty = y / tile;
    int idx = (tx + 3 * ty + f) & 7;
    /* A few out-of-table speck pixels inside the top-left 32x32 region,
     * which contains all eight dominant pane colors. */
    static const int sx[4] = {7, 15, 23, 31};
    static const int sy[4] = {7, 23, 15, 31};
    static const unsigned char sp[4][3] = {
        {10, 10, 10}, {250, 250, 250}, {1, 128, 128}, {255, 128, 128}
    };
    for (int i = 0; i < 4; i++) {
        if (x == sx[i] && y == sy[i]) {
            *out = sp[i][p];
            return;
        }
    }
    *out = c[idx][p];
}

static void pt_fill_pane_frame(yuv_frame_t *fr, int f, int W, int H)
{
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t vy = 0, vu = 0, vv = 0;
            pt_pane_pixel(f, x, y, 0, &vy);
            pt_pane_pixel(f, x, y, 1, &vu);
            pt_pane_pixel(f, x, y, 2, &vv);
            fr->y[y * fr->stride_y + x] = vy;
            fr->u[y * fr->stride_c + x] = vu;
            fr->v[y * fr->stride_c + x] = vv;
        }
    }
}

static int pt_write_video(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    for (int n = 0; n < PT_FRAMES; n++)
        for (int p = 0; p < 3; p++)
            for (int y = 0; y < PT_H; y++)
                for (int x = 0; x < PT_W; x++) {
                    uint8_t v = 0;
                    pt_pane_pixel(n, x, y, p, &v);
                    if (fputc(v, f) == EOF) {
                        fclose(f);
                        return -1;
                    }
                }
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Real encoder context for process_block_lbd tests                   */
/* ------------------------------------------------------------------ */

typedef struct {
    enc_params params;
    encoder_info_t enc;
    yuv_frame_t orig;
    yuv_frame_t rec;
    stream_t estream;
    uint8_t *bitbuf;
    deblock_data_t *deblock;
} pt_enc_ctx_t;

static int pt_enc_ctx_init(pt_enc_ctx_t *ctx, int W, int H, int palette, int qp)
{
    memset(ctx, 0, sizeof(*ctx));
    enc_params *p = &ctx->params;
    p->width = (unsigned)W;
    p->height = (unsigned)H;
    p->log2_sb_size = 6;
    p->qp = (unsigned)qp;
    p->subsample = 444;
    p->palette = palette;
    p->max_num_ref = 1;
    p->num_reorder_pics = 0;
    p->interp_ref = 0;
    p->enable_tb_split = 1;
    p->enable_pb_split = 1;
    p->encoder_speed = 2;
    p->sync = 0;
    p->early_skip_thr = 0.0f;
    p->max_delta_qp = 0;
    p->bitrate = 0;
    p->enable_bipred = 0;
    p->intra_rdo = 0;
    p->use_block_contexts = 0;
    p->cfl_intra = 0;
    p->cfl_inter = 0;
    p->bitdepth = 8;
    p->input_bitdepth = 8;
    p->frame_bitdepth = 8;
    p->qmtx = 0;
    p->qmtx_offset = 0;
    p->cdef = 0;
    p->lambda_coeffI = 1.0f;
    p->lambda_coeffP = 1.0f;

    create_yuv_frame_lbd(&ctx->orig, W, H, 444, 0, 0, 8, 8);
    create_yuv_frame_lbd(&ctx->rec, W, H, 444, 0, 0, 8, 8);
    memset(ctx->rec.y, 0, (size_t)H * ctx->rec.stride_y);
    memset(ctx->rec.u, 0, (size_t)H * ctx->rec.stride_c);
    memset(ctx->rec.v, 0, (size_t)H * ctx->rec.stride_c);
    pt_fill_pane_frame(&ctx->orig, 0, W, H);

    ctx->bitbuf = malloc(MAX_BUFFER_SIZE);
    memset(&ctx->estream, 0, sizeof(ctx->estream));
    ctx->estream.bitstream = ctx->bitbuf;
    ctx->estream.bytesize = MAX_BUFFER_SIZE;
    ctx->estream.bitbuf = 0;
    ctx->estream.bitrest = 32;
    ctx->estream.bytepos = 0;

    ctx->deblock = calloc((size_t)(H / MIN_PB_SIZE) * (W / MIN_PB_SIZE),
                          sizeof(deblock_data_t));

    encoder_info_t *e = &ctx->enc;
    memset(e, 0, sizeof(*e));
    e->params = p;
    e->orig = &ctx->orig;
    e->rec = &ctx->rec;
    e->stream = &ctx->estream;
    e->deblock_data = ctx->deblock;
    e->width = W;
    e->height = H;
    e->frame_info.frame_type = I_FRAME;
    e->frame_info.qp = (uint8_t)qp;
    e->frame_info.num_intra_modes = 4;
    e->frame_info.num_ref = 0;
    e->frame_info.interp_ref = 0;
    e->frame_info.prev_qp = qp;
    e->frame_info.lambda_coeff = 1.0;
    e->frame_info.lambda = squared_lambda_QP[qp];
    palette_cache_reset(&e->palette_cache);
    return 0;
}

static void pt_enc_ctx_free(pt_enc_ctx_t *ctx)
{
    close_yuv_frame_lbd(&ctx->orig);
    close_yuv_frame_lbd(&ctx->rec);
    free(ctx->bitbuf);
    free(ctx->deblock);
}

static const palette_event_t *pt_find_event(int kind, int x, int y, int size,
                                          int phase)
{
    for (int i = 0; i < palette_observer.count; i++) {
        const palette_event_t *ev = &palette_observer.events[i];
        if (ev->kind == kind && ev->xpos == x && ev->ypos == y &&
            ev->size == size && ev->phase == phase)
            return ev;
    }
    return NULL;
}

static int pt_event_has_reuse(void)
{
    for (int i = 0; i < palette_observer.count; i++) {
        const palette_event_t *ev = &palette_observer.events[i];
        if (ev->kind != PAL_EV_ENCODE || ev->phase != 1)
            continue;
        for (int j = 0; j < ev->k; j++) {
            if (ev->table_hit[j]) {
                int pos = ev->table_pos[j];
                if (pos >= 0 && pos < ev->cache_count_before &&
                    palette_color_eq(&ev->cache_before[pos], &ev->table[j]))
                    return 1;
            }
        }
    }
    return 0;
}

static void pt_dump_trace(const char *tag)
{
    printf("PALTEST trace[%s] events=%d enc=%d final=%d dec=%d commits=%d "
           "restores=%d committed_blocks=%d esc_px=%d\n",
           tag, palette_observer.count, palette_observer.encode_calls,
           palette_observer.final_encode_calls, palette_observer.decode_calls,
           palette_observer.cache_commits, palette_observer.cache_restores,
           palette_observer.committed_blocks, palette_observer.escape_pixels);
    for (int i = 0; i < palette_observer.count && i < 200; i++) {
        const palette_event_t *ev = &palette_observer.events[i];
        if (ev->kind == PAL_EV_ENCODE)
            printf("  EV ENC %s at (%d,%d) sz=%d K=%d esc=%d cb=%d\n",
                   ev->phase ? "FINAL" : "trial", ev->xpos, ev->ypos,
                   ev->size, ev->k, ev->escape_count, ev->cache_count_before);
        else if (ev->kind == PAL_EV_COMMIT)
            printf("  EV COMMIT K=%d after_n=%d\n", ev->k,
                   ev->cache_count_after);
        else if (ev->kind == PAL_EV_RESTORE)
            printf("  EV RESTORE before=%d after=%d\n",
                   ev->cache_count_before, ev->cache_count_after);
    }
}

/* ------------------------------------------------------------------ */
/* Group: syntax                                                      */
/* ------------------------------------------------------------------ */

static int syntax_cache_reuse_and_literal_mix(void)
{
    enum { SZ = 8, N = SZ * SZ };
    uint8_t y[N], u[N], v[N];
    palette_color_t A = {10, 20, 30};
    palette_color_t B = {40, 50, 60};
    palette_color_t C = {70, 80, 90};
    /* 40 A, 16 B, 8 C in raster runs. */
    for (int i = 0; i < N; i++) {
        palette_color_t c = i < 40 ? A : (i < 56 ? B : C);
        y[i] = c.y; u[i] = c.u; v[i] = c.v;
    }
    palette_cache_t cache;
    palette_cache_reset(&cache);
    cache.entry[0] = C;
    cache.entry[1] = A;
    cache.entry[2] = (palette_color_t){1, 2, 3};
    cache.entry[3] = (palette_color_t){4, 5, 6};
    cache.count = 4;
    palette_cache_t cache_before = cache;

    uint8_t buf[256];
    palette_writer_t w;
    palette_writer_init(&w, buf, sizeof(buf));
    palette_color_t tab[8];
    int k = -1, esc = -1;
    int rc = palette_encode_block(palette_writer_io(), &w, 0, 0, SZ,
                                 y, u, v, &cache, 0, tab, &k, &esc);
    TASK_CHECK(rc == PALETTE_OK);
    TASK_CHECK(k == 3);
    TASK_CHECK(palette_color_eq(&tab[0], &A));
    TASK_CHECK(palette_color_eq(&tab[1], &B));
    TASK_CHECK(palette_color_eq(&tab[2], &C));
    TASK_CHECK(esc == 0);
    /* The encoder must not mutate the block-start cache. */
    TASK_CHECK(memcmp(&cache, &cache_before, sizeof(cache)) == 0);
    /* First byte: K-1=2 (010), A cache-hit flag=1, A pos=1 (0001) -> 0x51. */
    TASK_CHECK(w.bitpos >= 8);
    TASK_CHECK(buf[0] == 0x51);

    int nbytes = palette_writer_byte_length(&w);
    pt_rb_t rb;
    pt_rb_init(&rb, buf, nbytes);
    pt_refpal_t ref;
    TASK_CHECK(pt_ref_parse(&rb, SZ, &cache, &ref) == 0);
    TASK_CHECK(ref.k == 3);
    TASK_CHECK(ref.bits_consumed == w.bitpos);
    for (int i = 0; i < N; i++) {
        TASK_CHECK(ref.y[i] == y[i] && ref.u[i] == u[i] && ref.v[i] == v[i]);
    }

    /* Production decoder on the same bytes. */
    palette_reader_t rd;
    palette_reader_init(&rd, buf, nbytes);
    uint8_t dy[N], du[N], dv[N];
    palette_color_t dtab[8];
    int dk = 0, desc = 0;
    rc = palette_decode_block(palette_reader_io(), &rd, 0, 0, SZ, &cache,
                              dy, du, dv, dtab, &dk, &desc);
    TASK_CHECK(rc == PALETTE_OK);
    TASK_CHECK(dk == 3 && desc == 0);
    for (int i = 0; i < N; i++)
        TASK_CHECK(dy[i] == y[i] && du[i] == u[i] && dv[i] == v[i]);
    return 0;
}

static int syntax_escape_before_right_neighbor(void)
{
    enum { SZ = 8, N = SZ * SZ };
    uint8_t y[N], u[N], v[N];
    /* Eight equal-count dominants D0..D7 with ascending Y so the sorted
     * table is D0..D7 and table[0] = (10,0,0). */
    for (int p = 0; p < N; p++) {
        int d = p % 8;
        y[p] = (uint8_t)(10 * (d + 1));
        u[p] = 0;
        v[p] = 0;
    }
    /* One unique escape at raster index 2 (x=2,y=0); its right neighbor
     * index 3 (x=3,y=0) is D3 in the cyclic fill, so force it to D0. */
    y[2] = 250; u[2] = 250; v[2] = 250; /* escape E */
    y[3] = 10;  u[3] = 0;   v[3] = 0;    /* D0 == table[0] */
    /* Replace seven more D0-ish slots (one per residue class away from
     * index 2/3) with distinct rare colors so the eight dominants stay the
     * top-8 colors.  Chosen indices keep every dominant present. */
    static const int rare_idx[7] = {9, 16, 23, 30, 37, 44, 51};
    for (int i = 0; i < 7; i++) {
        int p = rare_idx[i];
        y[p] = (uint8_t)(200 + i);
        u[p] = (uint8_t)(30 + i * 7);
        v[p] = (uint8_t)(90 + i * 5);
    }

    palette_cache_t cache;
    palette_cache_reset(&cache); /* empty cache: every table entry is literal */

    uint8_t buf[512];
    palette_writer_t w;
    palette_writer_init(&w, buf, sizeof(buf));
    palette_color_t tab[8];
    int k = 0, esc = 0;
    TASK_CHECK(palette_encode_block(palette_writer_io(), &w, 0, 0, SZ,
                                     y, u, v, &cache, 0, tab, &k, &esc)
                == PALETTE_OK);
    TASK_CHECK(k == 8);
    TASK_CHECK(esc >= 1);

    int nbytes = palette_writer_byte_length(&w);
    pt_rb_t rb;
    pt_rb_init(&rb, buf, nbytes);
    pt_refpal_t ref;
    TASK_CHECK(pt_ref_parse(&rb, SZ, &cache, &ref) == 0);
    /* Pixel index 2 is the escape; pixel 3 is immediately after it. */
    TASK_CHECK(ref.sym[2] == 8);
    TASK_CHECK(ref.y[2] == 250 && ref.u[2] == 250 && ref.v[2] == 250);
    /* The right neighbor must not treat the escape as a prediction: with
     * no top neighbor on row 0 and an escape left, prediction is 0. */
    TASK_CHECK(ref.pred[3] == 0);
    TASK_CHECK(ref.sym[3] == 0);
    TASK_CHECK(ref.hit_bit[3] == 0); /* single hit bit (value 0) */
    /* The bit coding of pixel 3 starts right after pixel 2's 24-bit literal
     * and is exactly the one-bit hit. */
    TASK_CHECK(ref.pix_start[3] == ref.pix_start[2] + 1 + ref.w + 24);
    TASK_CHECK(ref.bits_consumed == w.bitpos);

    uint8_t dy[N], du[N], dv[N];
    palette_reader_t rd;
    palette_reader_init(&rd, buf, nbytes);
    palette_color_t dtab[8];
    int dk = 0, desc = 0;
    TASK_CHECK(palette_decode_block(palette_reader_io(), &rd, 0, 0, SZ,
                                     &cache, dy, du, dv, dtab, &dk, &desc)
                == PALETTE_OK);
    TASK_CHECK(dk == 8 && desc == esc);
    for (int i = 0; i < N; i++)
        TASK_CHECK(dy[i] == y[i] && du[i] == u[i] && dv[i] == v[i]);
    return 0;
}

static int syntax_same_frequency_order(void)
{
    enum { SZ = 8, N = SZ * SZ };
    uint8_t y[N], u[N], v[N];
    palette_color_t c0 = {10, 100, 200};
    palette_color_t c1 = {10, 100, 210}; /* same Y,U, larger V */
    palette_color_t c2 = {10, 110, 200}; /* same Y, larger U */
    palette_color_t c3 = {20, 100, 200}; /* larger Y */
    /* Equal counts for c0/c1/c2 (16 each), c3 gets 16 too -> all tied. */
    for (int i = 0; i < N; i++) {
        palette_color_t c = i < 16 ? c0 : (i < 32 ? c1 : (i < 48 ? c2 : c3));
        y[i] = c.y; u[i] = c.u; v[i] = c.v;
    }
    palette_color_t tab[8];
    int k = palette_build_table(y, u, v, SZ, tab);
    TASK_CHECK(k == 4);
    /* Equal counts -> Y/U/V lexicographic ascending. */
    TASK_CHECK(palette_color_eq(&tab[0], &c0));
    TASK_CHECK(palette_color_eq(&tab[1], &c1));
    TASK_CHECK(palette_color_eq(&tab[2], &c2));
    TASK_CHECK(palette_color_eq(&tab[3], &c3));

    /* Count dominance overrides lex order. */
    for (int i = 0; i < N; i++) {
        palette_color_t c = i < 40 ? c3 : (i < 56 ? c0 : (i < 60 ? c1 : c2));
        y[i] = c.y; u[i] = c.u; v[i] = c.v;
    }
    k = palette_build_table(y, u, v, SZ, tab);
    TASK_CHECK(k == 4);
    TASK_CHECK(palette_color_eq(&tab[0], &c3)); /* count 40 first */
    return 0;
}

static int syntax_two_index_widths(void)
{
    /* K=3 block with exactly three distinct colors (30+20+14=64 px):
     * the index field width is ceil(log2(3+1)) = 2. */
    {
        enum { SZ = 8, N = 64 };
        uint8_t y[N], u[N], v[N];
        palette_color_t A = {10, 10, 10}, B = {100, 100, 100}, C = {200, 200, 200};
        for (int i = 0; i < N; i++) {
            palette_color_t c = i < 30 ? A : (i < 50 ? B : C);
            y[i] = c.y; u[i] = c.u; v[i] = c.v;
        }
        palette_cache_t cache;
        palette_cache_reset(&cache);
        uint8_t buf[512];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_color_t tab[8];
        int k = 0, esc = 0;
        TASK_CHECK(palette_encode_block(palette_writer_io(), &w, 0, 0, SZ,
                                         y, u, v, &cache, 0, tab, &k, &esc)
                    == PALETTE_OK);
        TASK_CHECK(k == 3);
        TASK_CHECK(esc == 0);
        TASK_CHECK(palette_index_width(k) == 2);
        int nbytes = palette_writer_byte_length(&w);
        pt_rb_t rb;
        pt_rb_init(&rb, buf, nbytes);
        pt_refpal_t ref;
        TASK_CHECK(pt_ref_parse(&rb, SZ, &cache, &ref) == 0);
        TASK_CHECK(ref.w == 2);
        TASK_CHECK(ref.bits_consumed == w.bitpos);
        /* Independent bit-count model with the documented rules. */
        int model = 3;
        for (int j = 0; j < k; j++)
            model += 1 + 24; /* empty cache -> all table entries literal */
        int wbits = palette_index_width(k);
        int sym[64];
        for (int p = 0; p < N; p++) {
            int idx = -1;
            for (int t = 0; t < k; t++)
                if (tab[t].y == y[p] && tab[t].u == u[p] && tab[t].v == v[p])
                    idx = t;
            TASK_CHECK(idx >= 0);
            sym[p] = idx;
        }
        for (int p = 0; p < N; p++) {
            int x = p % 8, yy = p / 8, pred = 0;
            if (x > 0) pred = sym[p - 1];
            else if (yy > 0) pred = sym[p - 8];
            model += 1;
            if (sym[p] != pred)
                model += wbits;
        }
        TASK_CHECK(w.bitpos == model);
    }
    /* K=4 block with exactly four distinct colors (22+18+14+10=64 px):
     * w = ceil(log2(5)) = 3, different from the K=3 width 2. */
    {
        enum { SZ = 8, N = 64 };
        uint8_t y[N], u[N], v[N];
        palette_color_t A = {10, 10, 10}, B = {80, 80, 80},
                        C = {160, 160, 160}, D = {220, 220, 220};
        for (int i = 0; i < N; i++) {
            palette_color_t c = i < 22 ? A : (i < 40 ? B : (i < 54 ? C : D));
            y[i] = c.y; u[i] = c.u; v[i] = c.v;
        }
        palette_cache_t cache;
        palette_cache_reset(&cache);
        uint8_t buf[512];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_color_t tab[8];
        int k = 0, esc = 0;
        TASK_CHECK(palette_encode_block(palette_writer_io(), &w, 0, 0, SZ,
                                         y, u, v, &cache, 0, tab, &k, &esc)
                    == PALETTE_OK);
        TASK_CHECK(k == 4);
        TASK_CHECK(palette_index_width(k) == 3);
        TASK_CHECK(esc == 0);
        int nbytes = palette_writer_byte_length(&w);
        pt_rb_t rb;
        pt_rb_init(&rb, buf, nbytes);
        pt_refpal_t ref;
        TASK_CHECK(pt_ref_parse(&rb, SZ, &cache, &ref) == 0);
        TASK_CHECK(ref.w == 3);
        TASK_CHECK(ref.bits_consumed == w.bitpos);
    }
    return 0;
}

static int syntax_bad_references_and_truncation(void)
{
    palette_cache_t cache;
    palette_cache_reset(&cache);
    cache.entry[0] = (palette_color_t){1, 2, 3};
    cache.entry[1] = (palette_color_t){4, 5, 6};
    cache.count = 2;
    uint8_t outy[64], outu[64], outv[64];
    palette_color_t tab[8];
    int k = 0;

    /* 1) Cache position invalid (pos 15 with count 2). */
    {
        uint8_t buf[64];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_writer_put(&w, 3, 0);   /* K-1 = 0 -> K=1 */
        palette_writer_put(&w, 1, 1);   /* cache hit */
        palette_writer_put(&w, 4, 15);  /* position 15 out of range */
        palette_reader_t rd;
        palette_reader_init(&rd, buf, palette_writer_byte_length(&w));
        int rc = palette_decode_block(palette_reader_io(), &rd, 0, 0, 8,
                                      &cache, outy, outu, outv, tab, &k, NULL);
        TASK_CHECK(rc == PALETTE_ERR_CACHE_POS);
    }
    /* 2) Duplicate table entries. */
    {
        uint8_t buf[64];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_writer_put(&w, 3, 1); /* K=2 */
        palette_writer_put(&w, 1, 0);  /* literal entry 0 */
        palette_writer_put(&w, 24, 0x112233);
        palette_writer_put(&w, 1, 0);  /* literal entry 1, same color */
        palette_writer_put(&w, 24, 0x112233);
        palette_reader_t rd;
        palette_reader_init(&rd, buf, palette_writer_byte_length(&w));
        int rc = palette_decode_block(palette_reader_io(), &rd, 0, 0, 8,
                                      &cache, outy, outu, outv, tab, &k, NULL);
        TASK_CHECK(rc == PALETTE_ERR_DUP_TABLE);
    }
    /* 3) Out-of-range index (K=2 -> w=2, index 3 is illegal). */
    {
        uint8_t buf[128];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_writer_put(&w, 3, 1); /* K=2 */
        palette_writer_put(&w, 1, 0); palette_writer_put(&w, 24, 0x100000);
        palette_writer_put(&w, 1, 0); palette_writer_put(&w, 24, 0x200000);
        palette_writer_put(&w, 1, 1); /* pixel miss */
        palette_writer_put(&w, 2, 3); /* idx=3 > K=2 */
        palette_reader_t rd;
        palette_reader_init(&rd, buf, palette_writer_byte_length(&w));
        int rc = palette_decode_block(palette_reader_io(), &rd, 0, 0, 8,
                                      &cache, outy, outu, outv, tab, &k, NULL);
        TASK_CHECK(rc == PALETTE_ERR_RANGE);
    }
    /* 4) Truncation of a valid payload at several cut points. */
    {
        uint8_t y[64], u[64], v[64];
        pt_fill_const(y, u, v, 64, (palette_color_t){12, 34, 56});
        palette_cache_t empty;
        palette_cache_reset(&empty);
        uint8_t buf[256];
        palette_writer_t w;
        palette_writer_init(&w, buf, sizeof(buf));
        palette_color_t t[8];
        int kk = 0, ee = 0;
        TASK_CHECK(palette_encode_block(palette_writer_io(), &w, 0, 0, 8,
                                         y, u, v, &empty, 0, t, &kk, &ee)
                    == PALETTE_OK);
        int nbytes = palette_writer_byte_length(&w);
        /* Control: full payload decodes. */
        palette_reader_t rd0;
        palette_reader_init(&rd0, buf, nbytes);
        TASK_CHECK(palette_decode_block(palette_reader_io(), &rd0, 0, 0, 8,
                                        &empty, outy, outu, outv, tab, &k, NULL)
                   == PALETTE_OK);
        int cuts[] = {0, 1, 2, nbytes / 2, nbytes - 1};
        for (unsigned ci = 0; ci < sizeof(cuts) / sizeof(cuts[0]); ci++) {
            int cut = cuts[ci];
            if (cut > nbytes)
                cut = nbytes;
            palette_reader_t rd;
            palette_reader_init(&rd, buf, cut);
            int rc = palette_decode_block(palette_reader_io(), &rd, 0, 0, 8,
                                          &empty, outy, outu, outv, tab, &k,
                                          NULL);
            TASK_CHECK(rc != PALETTE_OK);
        }
    }
    return 0;
}

/* Adapter bridging palette_bitio_t writes to the test pt_bw_t. */
typedef struct {
    pt_bw_t *w;
} pt_bw_ctx_t;

static int pt_bw_palette_write(void *ctx, int n, uint32_t value)
{
    pt_bw_ctx_t *c = (pt_bw_ctx_t *)ctx;
    if (c->w->err)
        return -1;
    pt_bw_put(c->w, n, value);
    return c->w->err ? -1 : 0;
}

/* Build a complete minimal standalone packet: a 32x32 I444 sequence with
 * log2_sb_size=5 (one 32x32 superblock), the TP prefix, an I-frame header
 * with CDEF off, a leaf split flag 0 + palette flag 1, and one production
 * palette block (four 8x8 pane colors plus two escape pixels).  Returns the
 * packet bytes in `out`, prints the hex for doc/palette.md, and optionally
 * verifies it through the real decoder entry. */
static int pt_build_doc_example(uint8_t *out, int cap, int *out_len,
                                int verify_decoder)
{
    uint8_t payload[512];
    pt_bw_t pw;
    pt_bw_init(&pw, payload, sizeof(payload));

    /* One 32x32 block: eight 8x8 pane colors (all present) plus two unique
     * speck triplets outside the top-8, so the example exercises K=8,
     * cache-miss table literals and escape pixels with 4-bit indices. */
    uint8_t y[32 * 32], u[32 * 32], v[32 * 32];
    for (int yy = 0; yy < 32; yy++) {
        for (int xx = 0; xx < 32; xx++) {
            palette_color_t c;
            int tx = xx / 8, ty = yy / 8;
            static const palette_color_t cols[8] = {
                {235, 128, 128}, {128, 128, 240}, {128, 240, 128},
                {200, 64, 200},  {64, 200, 200},  {240, 200, 64},
                {90, 90, 200},   {210, 210, 60}
            };
            c = cols[(tx + 3 * ty) & 7];
            if (xx == 3 && yy == 3)
                c = (palette_color_t){255, 255, 255}; /* escape */
            if (xx == 29 && yy == 29)
                c = (palette_color_t){11, 222, 188};  /* escape */
            int p = yy * 32 + xx;
            y[p] = c.y; u[p] = c.u; v[p] = c.v;
        }
    }
    palette_cache_t cache;
    palette_cache_reset(&cache); /* empty cache -> all table entries literal */

    /* ---- TP prefix (byte aligned, 6 bytes) ---- */
    pt_bw_put(&pw, 16, 0x0000);
    pt_bw_put(&pw, 16, 0x5450);
    pt_bw_put(&pw, 8, PALETTE_VERSION);
    pt_bw_put(&pw, 8, PALETTE_FLAG_PALETTE);

    /* ---- Original sequence header for 32x32 I444, sb log2=5 ---- */
    pt_bw_put(&pw, 16, 32);          /* width */
    pt_bw_put(&pw, 16, 32);          /* height */
    pt_bw_put(&pw, 3, 5);            /* log2_sb_size (SB = 32) */
    pt_bw_put(&pw, 1, 1);            /* enable_pb_split */
    pt_bw_put(&pw, 1, 1);            /* enable_tb_split */
    pt_bw_put(&pw, 2, 0);            /* max_num_ref-1 = 1 */
    pt_bw_put(&pw, 2, 0);            /* interp_ref */
    pt_bw_put(&pw, 1, 0);            /* max_delta_qp/bitrate */
    pt_bw_put(&pw, 1, 0);            /* deblocking off */
    pt_bw_put(&pw, 1, 0);            /* clpf off */
    pt_bw_put(&pw, 1, 0);            /* use_block_contexts */
    pt_bw_put(&pw, 2, 0);            /* enable_bipred */
    pt_bw_put(&pw, 1, 0);            /* qmtx */
    pt_bw_put(&pw, 2, 3);            /* subsample = 444 code 3 */
    pt_bw_put(&pw, 4, 0);            /* num_reorder_pics */
    pt_bw_put(&pw, 1, 1);            /* cfl_intra */
    pt_bw_put(&pw, 1, 0);            /* cfl_inter */
    pt_bw_put(&pw, 1, 0);            /* bitdepth != 8 */
    pt_bw_put(&pw, 1, 0);            /* input_bitdepth != 8 */

    /* ---- I-frame header, qp=26, 4 intra modes, frame num 0, cdef off ---- */
    pt_bw_put(&pw, 1, 0);            /* I frame */
    pt_bw_put(&pw, 8, 26);           /* qp */
    pt_bw_put(&pw, 4, 4);            /* num_intra_modes */
    pt_bw_put(&pw, 16, 0);           /* display frame num */
    /* write_cdef_params with cdef=0 for non-400: 18 zero bits. */
    pt_bw_put(&pw, 18, 0);

    /* ---- The single 32x32 SB is a leaf: I split flag 0, palette flag 1. */
    pt_bw_put(&pw, 1, 0);            /* size32 I leaf split flag */
    pt_bw_put(&pw, 1, 1);            /* palette_flag */

    /* ---- Production palette block syntax appended to the same bitstream ---- */
    pt_bw_ctx_t bwctx = {&pw};
    palette_bitio_t pio;
    pio.write_bits = pt_bw_palette_write;
    pio.read_bits = NULL;
    palette_color_t tab[8];
    int k = 0, esc = 0;
    int prc = palette_encode_block(&pio, &bwctx, 0, 0, 32,
                                   y, u, v, &cache, 1, tab, &k, &esc);
    if (prc != PALETTE_OK)
        return -1;

    int payload_bytes = (pw.bitpos + 7) / 8;
    if (payload_bytes > (int)sizeof(payload))
        return -1;
    memset(payload + payload_bytes, 0, 8); /* trailing padding */

    /* Wrap in the outer 4-byte big-endian packet length (includes prefix). */
    if (4 + payload_bytes > cap)
        return -1;
    out[0] = (uint8_t)((payload_bytes >> 24) & 0xff);
    out[1] = (uint8_t)((payload_bytes >> 16) & 0xff);
    out[2] = (uint8_t)((payload_bytes >> 8) & 0xff);
    out[3] = (uint8_t)(payload_bytes & 0xff);
    memcpy(out + 4, payload, payload_bytes);
    *out_len = 4 + payload_bytes;

    printf("PALTEST DOC_EXAMPLE K=%d esc=%d bytes=%d hex:", k, esc, *out_len);
    for (int i = 0; i < *out_len; i++)
        printf(" %02x", out[i]);
    printf("\n");

    if (verify_decoder) {
        const char *bitpath = ".task-build/palette_doc_example.bit";
        const char *decdir = ".task-build/palette_doc_example.yuv";
        FILE *f = fopen(bitpath, "wb");
        if (!f)
            return -1;
        fwrite(out, 1, (size_t)*out_len, f);
        fclose(f);
        char *argv[] = {"Thordec", (char *)bitpath, (char *)decdir, NULL};
        int rc = thor_decoder_entry(3, argv);
        if (rc != 0)
            return -2;
        uint8_t *dec = NULL;
        long declen = 0;
        if (pt_read_file(decdir, &dec, &declen) != 0 ||
            declen != 32 * 32 * 3) {
            free(dec);
            return -3;
        }
        /* The whole 32x32 frame is the palette block and must equal the
         * source triplets exactly (lossless; deblock/CLPF/CDEF off). */
        for (int p = 0; p < 3; p++) {
            const uint8_t *srcp = p == 0 ? y : (p == 1 ? u : v);
            const uint8_t *dstp = dec + (long)p * 32 * 32;
            for (int i = 0; i < 32 * 32; i++)
                if (dstp[i] != srcp[i])
                    return -4;
        }
        free(dec);
    }
    return 0;
}


static int syntax_doc_example_packet(void)
{
    pt_mkdir_task();
    uint8_t packet[1024];
    int len = 0;
    TASK_CHECK(pt_build_doc_example(packet, sizeof(packet), &len, 1) == 0);
    TASK_CHECK(len > 12);
    TASK_CHECK(packet[4] == 0x00 && packet[5] == 0x00);
    TASK_CHECK(packet[6] == 'T' && packet[7] == 'P');
    TASK_CHECK(packet[8] == PALETTE_VERSION &&
               packet[9] == PALETTE_FLAG_PALETTE);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: commit                                                      */
/* ------------------------------------------------------------------ */

static int commit_cache_rules(void)
{
    palette_cache_t c;
    palette_cache_reset(&c);
    palette_color_t A = {1, 2, 3}, B = {4, 5, 6}, C = {7, 8, 9},
                    D = {10, 11, 12};
    palette_color_t t1[2] = {A, B};
    palette_cache_commit(&c, t1, 2);
    TASK_CHECK(c.count == 2);
    TASK_CHECK(palette_color_eq(&c.entry[0], &A));
    TASK_CHECK(palette_color_eq(&c.entry[1], &B));

    palette_cache_t snap;
    palette_cache_snapshot(&c, &snap);
    palette_color_t t2[2] = {C, A}; /* C new, A already cached */
    palette_cache_commit(&c, t2, 2);
    /* New order: C, A (table order), then old non-duplicates: B. */
    TASK_CHECK(c.count == 3);
    TASK_CHECK(palette_color_eq(&c.entry[0], &C));
    TASK_CHECK(palette_color_eq(&c.entry[1], &A));
    TASK_CHECK(palette_color_eq(&c.entry[2], &B));

    palette_cache_restore(&c, &snap);
    TASK_CHECK(c.count == 2);
    TASK_CHECK(palette_color_eq(&c.entry[0], &A));
    TASK_CHECK(palette_color_eq(&c.entry[1], &B));

    /* Fill to 16 distinct entries, then commit K=8 with 4 overlapping. */
    palette_cache_reset(&c);
    for (int i = 0; i < 16; i++)
        c.entry[i] = (palette_color_t){(uint8_t)(i + 1), 100, 200};
    c.count = 16;
    palette_color_t t8[8];
    for (int i = 0; i < 8; i++)
        t8[i] = (palette_color_t){(uint8_t)(i + 1), 100, 200}; /* overlap 0..7 */
    palette_color_t newcol = {250, 250, 250};
    t8[0] = newcol; /* put a fresh color first; keep 7 overlaps */
    palette_cache_commit(&c, t8, 8);
    TASK_CHECK(c.count == 16); /* truncation */
    TASK_CHECK(palette_color_eq(&c.entry[0], &newcol));
    /* table entries t8[1..7] are old colors y=2..8 -> positions 1..7 */
    for (int i = 1; i < 8; i++)
        TASK_CHECK(palette_color_eq(&c.entry[i], &t8[i]));
    /* Old y=1 is not duplicated by the table (t8[0] was replaced by
     * newcol), so it is appended first at slot 8; then old y=9..15 fill
     * slots 9..15 in order; old y=16 is truncated. */
    TASK_CHECK(c.entry[8].y == 1 && c.entry[8].u == 100);
    for (int i = 9; i < 16; i++)
        TASK_CHECK(c.entry[i].y == (uint8_t)i);
    TASK_CHECK(palette_cache_find(&c, newcol) == 0);
    TASK_CHECK(palette_cache_find(&c, (palette_color_t){16, 100, 200}) == -1);
    TASK_CHECK(palette_cache_find(&c, D) == -1);
    return 0;
}

static int commit_real_tree_transactions(void)
{
    pt_mkdir_task();
    palette_observer_reset();
    pt_enc_ctx_t ctx;
    TASK_CHECK(pt_enc_ctx_init(&ctx, PT_W, PT_H, 1, 26) == 0);

    int cost0 = process_block_lbd(&ctx.enc, 64, 0, 0, 26, 0);
    (void)cost0;
    pt_dump_trace("commit-real-64");

    TASK_CHECK(palette_observer.final_encode_calls >= 1);
    /* Every surviving final palette write commits exactly one table. */
    TASK_CHECK(palette_observer.cache_commits ==
               palette_observer.final_encode_calls);
    /* Real selected sub-blocks reuse earlier committed tables via cache
     * hit positions in the production table coding. */
    TASK_CHECK(pt_event_has_reuse());
    /* Transaction rollback points are exercised by the real tree. */
    TASK_CHECK(palette_observer.cache_restores >= 1);

    /* The live encoder cache must equal the last COMMIT trajectory state;
     * sanity: count within bounds and entries unique. */
    TASK_CHECK(ctx.enc.palette_cache.count >= 1 &&
               ctx.enc.palette_cache.count <= 16);
    for (int i = 0; i < ctx.enc.palette_cache.count; i++)
        for (int j = i + 1; j < ctx.enc.palette_cache.count; j++)
            TASK_CHECK(!palette_color_eq(&ctx.enc.palette_cache.entry[i],
                                        &ctx.enc.palette_cache.entry[j]));
    pt_enc_ctx_free(&ctx);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: rdo                                                        */
/* ------------------------------------------------------------------ */

static int rdo_real_big_vs_split(void)
{
    pt_mkdir_task();
    /* Two 64-wide superblocks in a 128x64 frame so adjacent SBs observe
     * the committed cache of the previous one. */
    palette_observer_reset();
    pt_enc_ctx_t ctx;
    TASK_CHECK(pt_enc_ctx_init(&ctx, 128, PT_H, 1, 26) == 0);
    /* Refill the wide frame with the pane pattern (helper fills W x H). */
    pt_fill_pane_frame(&ctx.orig, 0, 128, PT_H);

    int c1 = process_block_lbd(&ctx.enc, 64, 0, 0, 26, 0);
    int c2 = process_block_lbd(&ctx.enc, 64, 0, 64, 26, 0);
    (void)c1; (void)c2;
    pt_dump_trace("rdo-wide");

    /* The big 32x32 palette candidate is actually evaluated by RDO. */
    TASK_CHECK(pt_find_event(PAL_EV_ENCODE, 0, 0, 32, 0) != NULL ||
               pt_find_event(PAL_EV_ENCODE, 32, 0, 32, 0) != NULL ||
               pt_find_event(PAL_EV_ENCODE, 0, 32, 32, 0) != NULL ||
               pt_find_event(PAL_EV_ENCODE, 32, 32, 32, 0) != NULL);
    /* Palette is naturally selected somewhere in the real competition. */
    TASK_CHECK(palette_observer.committed_blocks >= 1);
    /* Palette was tried at a node but not selected there (no final event at
     * the same coordinate/size): the mode is not forced. */
    int lost_trial = 0;
    for (int i = 0; i < palette_observer.count; i++) {
        const palette_event_t *ev = &palette_observer.events[i];
        if (ev->kind == PAL_EV_ENCODE && ev->phase == 0) {
            if (!pt_find_event(PAL_EV_ENCODE, ev->xpos, ev->ypos, ev->size, 1))
                lost_trial = 1;
        }
    }
    TASK_CHECK(lost_trial);
    /* Selected sub-blocks reuse earlier tables. */
    TASK_CHECK(pt_event_has_reuse());

    /* Palette-off run on the same content still goes through the ordinary
     * candidates and produces a real bitstream. */
    palette_observer_reset();
    pt_enc_ctx_t ctx0;
    TASK_CHECK(pt_enc_ctx_init(&ctx0, 128, PT_H, 0, 26) == 0);
    pt_fill_pane_frame(&ctx0.orig, 0, 128, PT_H);
    process_block_lbd(&ctx0.enc, 64, 0, 0, 26, 0);
    process_block_lbd(&ctx0.enc, 64, 0, 64, 26, 0);
    TASK_CHECK(palette_observer.encode_calls == 0);
    TASK_CHECK(get_bit_pos(&ctx0.estream) > 100);
    pt_enc_ctx_free(&ctx0);
    pt_enc_ctx_free(&ctx);
    return 0;
}

static int rdo_sequence_natural_select(void)
{
    pt_mkdir_task();
    TASK_CHECK(pt_write_video(PT_VIDEO) == 0);
    const char *bit = ".task-build/pal_rdo.bit";
    const char *rec = ".task-build/pal_rdo.enc.yuv";
    char *argv[] = {
        "Thorenc", "-if", (char *)PT_VIDEO, "-of", (char *)bit,
        "-rf", (char *)rec, "-width", "64", "-height", "64", "-n", "5",
        "-subsample", "444", "-log2_sb_size", "6", "-qp", "26",
        "-intra_period", "4", "-num_reorder_pics", "0", "-interp_ref", "0",
        "-enable_bipred", "0", "-encoder_speed", "2",
        "-enable_tb_split", "1", "-enable_pb_split", "1",
        "-deblocking", "0", "-clpf", "0", "-cdef", "0", "-palette", "1",
        NULL
    };
    palette_observer_reset();
    int rc = thor_encoder_entry((int)(sizeof(argv) / sizeof(argv[0]) - 1),
                                 argv);
    pt_dump_trace("rdo-sequence");
    TASK_CHECK(rc == 0);
    TASK_CHECK(pt_file_exists(bit));
    TASK_CHECK(palette_observer.committed_blocks >= 1);
    printf("PALTEST RDO_SEQUENCE committed=%d escape_px=%d\n",
           palette_observer.committed_blocks, palette_observer.escape_pixels);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: stream                                                      */
/* ------------------------------------------------------------------ */

static int stream_palette_roundtrip_inproc(void)
{
    pt_mkdir_task();
    TASK_CHECK(pt_write_video(PT_VIDEO) == 0);
    const char *bit = ".task-build/pal_stream.bit";
    const char *ency = ".task-build/pal_stream.enc.yuv";
    const char *decy = ".task-build/pal_stream.dec.yuv";
    char *eargv[] = {
        "Thorenc", "-if", (char *)PT_VIDEO, "-of", (char *)bit,
        "-rf", (char *)ency, "-width", "64", "-height", "64", "-n", "5",
        "-subsample", "444", "-log2_sb_size", "6", "-qp", "26",
        "-intra_period", "4", "-num_reorder_pics", "0", "-interp_ref", "0",
        "-enable_bipred", "0", "-encoder_speed", "2",
        "-enable_tb_split", "1", "-enable_pb_split", "1",
        "-deblocking", "0", "-clpf", "0", "-cdef", "0", "-palette", "1",
        NULL
    };
    palette_observer_reset();
    int erc = thor_encoder_entry((int)(sizeof(eargv) / sizeof(eargv[0]) - 1),
                                 eargv);
    int committed = palette_observer.committed_blocks;
    int escpx = palette_observer.escape_pixels;
    TASK_CHECK(erc == 0);
    TASK_CHECK(committed >= 1);

    char *dargv[] = {"Thordec", (char *)bit, (char *)decy, NULL};
    int drc = thor_decoder_entry(3, dargv);
    TASK_CHECK(drc == 0);

    uint8_t *encp = NULL, *decp = NULL;
    long enclen = 0, declen = 0;
    TASK_CHECK(pt_read_file(ency, &encp, &enclen) == 0);
    TASK_CHECK(pt_read_file(decy, &decp, &declen) == 0);
    long frame = PT_W * PT_H;
    TASK_CHECK(enclen == frame * 3 * PT_FRAMES);
    TASK_CHECK(declen == frame * 3 * PT_FRAMES);
    /* Per-plane equality for every frame: Y, U, V. */
    for (int f = 0; f < PT_FRAMES; f++) {
        for (int p = 0; p < 3; p++) {
            const uint8_t *a = encp + (long)f * 3 * frame + (long)p * frame;
            const uint8_t *b = decp + (long)f * 3 * frame + (long)p * frame;
            TASK_CHECK(memcmp(a, b, (size_t)frame) == 0);
        }
    }
    free(encp);
    free(decp);

    /* Container prefix and packet framing. */
    uint8_t *bits = NULL;
    long bitlen = 0;
    TASK_CHECK(pt_read_file(bit, &bits, &bitlen) == 0);
    TASK_CHECK(bitlen > 10);
    uint32_t len0 = ((uint32_t)bits[0] << 24) | ((uint32_t)bits[1] << 16) |
                    ((uint32_t)bits[2] << 8) | bits[3];
    TASK_CHECK(memcmp(bits + 4, "\x00\x00\x54\x50\x01\x01", 6) == 0);
    TASK_CHECK((long)len0 + 4 <= bitlen);
    long off = 0;
    int packets = 0;
    while (off + 4 <= bitlen) {
        uint32_t L = ((uint32_t)bits[off] << 24) |
                     ((uint32_t)bits[off + 1] << 16) |
                     ((uint32_t)bits[off + 2] << 8) | bits[off + 3];
        TASK_CHECK(L > 0 && off + 4 + (long)L <= bitlen);
        off += 4 + (long)L;
        packets++;
    }
    TASK_CHECK(off == bitlen);
    TASK_CHECK(packets == PT_FRAMES);
    free(bits);
    printf("PALTEST STREAM_ROUNDTRIP ok committed=%d escape_px=%d packets=%d\n",
           committed, escpx, packets);
    return 0;
}

static int stream_filters_real_binaries(void)
{
    pt_mkdir_task();
    TASK_CHECK(pt_write_video(PT_VIDEO) == 0);
    const char *bit = ".task-build/pal_filt.bit";
    const char *ency = ".task-build/pal_filt.enc.yuv";
    const char *decy = ".task-build/pal_filt.dec.yuv";
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "build/Thorenc -if %s -of %s -rf %s -width 64 -height 64 -n 5 "
             "-subsample 444 -log2_sb_size 6 -qp 26 -intra_period 4 "
             "-num_reorder_pics 0 -interp_ref 0 -enable_bipred 0 "
             "-encoder_speed 2 -enable_tb_split 1 -enable_pb_split 1 "
             "-deblocking 1 -clpf 1 -cdef 0 -palette 1 "
             "> .task-build/pal_filt.enc.log 2>&1",
             PT_VIDEO, bit, ency);
    TASK_CHECK(pt_run_shell(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "build/Thordec %s %s > .task-build/pal_filt.dec.log 2>&1",
             bit, decy);
    TASK_CHECK(pt_run_shell(cmd) == 0);

    uint8_t *encp = NULL, *decp = NULL;
    long enclen = 0, declen = 0;
    TASK_CHECK(pt_read_file(ency, &encp, &enclen) == 0);
    TASK_CHECK(pt_read_file(decy, &decp, &declen) == 0);
    long total = PT_W * PT_H * 3 * PT_FRAMES;
    TASK_CHECK(enclen == total && declen == total);
    TASK_CHECK(memcmp(encp, decp, (size_t)total) == 0);
    free(encp);
    free(decp);

    uint8_t *bits = NULL;
    long bitlen = 0;
    TASK_CHECK(pt_read_file(bit, &bits, &bitlen) == 0);
    TASK_CHECK(memcmp(bits + 4, "\x00\x00\x54\x50\x01\x01", 6) == 0);
    free(bits);
    printf("PALTEST STREAM_FILTERS ok deblock+clpf via real binaries\n");
    return 0;
}

static int stream_palette_off_and_reject(void)
{
    pt_mkdir_task();
    TASK_CHECK(pt_write_video(PT_VIDEO) == 0);
    /* Palette-off run on the new content: ordinary modes still encode and
     * the stream is a legacy-format byte stream (width field first). */
    const char *bit = ".task-build/pal_off.bit";
    const char *ency = ".task-build/pal_off.enc.yuv";
    const char *decy = ".task-build/pal_off.dec.yuv";
    char *eargv[] = {
        "Thorenc", "-if", (char *)PT_VIDEO, "-of", (char *)bit,
        "-rf", (char *)ency, "-width", "64", "-height", "64", "-n", "5",
        "-subsample", "444", "-log2_sb_size", "6", "-qp", "26",
        "-intra_period", "4", "-num_reorder_pics", "0", "-interp_ref", "0",
        "-enable_bipred", "0", "-encoder_speed", "2",
        "-enable_tb_split", "1", "-enable_pb_split", "1",
        "-deblocking", "1", "-clpf", "1", "-cdef", "0", "-palette", "0",
        NULL
    };
    TASK_CHECK(thor_encoder_entry((int)(sizeof(eargv) / sizeof(eargv[0]) - 1),
                                 eargv) == 0);
    char *dargv[] = {"Thordec", (char *)bit, (char *)decy, NULL};
    TASK_CHECK(thor_decoder_entry(3, dargv) == 0);
    uint8_t *encp = NULL, *decp = NULL;
    long enclen = 0, declen = 0;
    TASK_CHECK(pt_read_file(ency, &encp, &enclen) == 0);
    TASK_CHECK(pt_read_file(decy, &decp, &declen) == 0);
    long total = PT_W * PT_H * 3 * PT_FRAMES;
    TASK_CHECK(enclen == total && declen == total);
    TASK_CHECK(memcmp(encp, decp, (size_t)total) == 0);
    free(encp);
    free(decp);
    uint8_t *bits = NULL;
    long bitlen = 0;
    TASK_CHECK(pt_read_file(bit, &bits, &bitlen) == 0);
    TASK_CHECK(bitlen > 10);
    TASK_CHECK(memcmp(bits + 4, "\x00\x00\x54\x50", 4) != 0);
    TASK_CHECK(bits[4] == 0x00 && bits[5] == 64); /* width=64 legacy */
    free(bits);

    /* Unsupported palette combination must fail before/at startup with a
     * nonzero status through the real Thorenc binary. */
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "build/Thorenc -if %s -of .task-build/pal_bad.bit "
             "-width 64 -height 64 -n 1 -subsample 420 -palette 1 "
             "-cdef 2 > .task-build/pal_bad.enc.log 2>&1", PT_VIDEO);
    TASK_CHECK(pt_run_shell(cmd) != 0);
    TASK_CHECK(!pt_file_exists(".task-build/pal_bad.bit"));

    /* Unknown extension version through the real Thordec binary. */
    {
        uint8_t bad[16];
        memset(bad, 0, sizeof(bad));
        bad[0] = 0; bad[1] = 0; bad[2] = 0; bad[3] = 10; /* length 10 */
        bad[4] = 0x00; bad[5] = 0x00; bad[6] = 'T'; bad[7] = 'P';
        bad[8] = 9; /* unknown version */
        bad[9] = 1;
        FILE *f = fopen(".task-build/pal_unknown_ver.bit", "wb");
        TASK_CHECK(f != NULL);
        fwrite(bad, 1, sizeof(bad), f);
        fclose(f);
        TASK_CHECK(pt_run_shell("build/Thordec .task-build/pal_unknown_ver.bit "
                                ".task-build/pal_unknown_ver.yuv "
                                "> .task-build/pal_unknown.log 2>&1") != 0);
    }
    printf("PALTEST STREAM_OFF_AND_REJECT ok\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"syntax", "cache_reuse_and_literal_mix", syntax_cache_reuse_and_literal_mix},
    {"syntax", "escape_before_right_neighbor", syntax_escape_before_right_neighbor},
    {"syntax", "same_frequency_color_order", syntax_same_frequency_order},
    {"syntax", "two_table_sizes_index_widths", syntax_two_index_widths},
    {"syntax", "bad_cache_dup_index_truncation", syntax_bad_references_and_truncation},
    {"syntax", "doc_minimal_hex_packet", syntax_doc_example_packet},
    {"commit", "cache_commit_snapshot_rules", commit_cache_rules},
    {"commit", "real_tree_commit_and_reuse", commit_real_tree_transactions},
    {"rdo", "real_big_block_vs_split_competition", rdo_real_big_vs_split},
    {"rdo", "five_frame_sequence_natural_select", rdo_sequence_natural_select},
    {"stream", "palette_roundtrip_per_plane_inproc", stream_palette_roundtrip_inproc},
    {"stream", "deblock_clpf_real_binaries", stream_filters_real_binaries},
    {"stream", "palette_off_legacy_and_reject", stream_palette_off_and_reject},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
