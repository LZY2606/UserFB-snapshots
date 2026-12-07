/*
 * Row delivery tests for the Dav1dRowCallback interface.
 *
 * Registered groups:
 *  - rows:     band geometry, chroma alignment, non-integral SB heights,
 *              byte-exact reassembly and filter-pipeline lag of row events.
 *  - threads:  1 vs 4 thread equivalence, early delivery proven with a
 *              controllable barrier, hole-free prefixes under out-of-order
 *              task completion.
 *  - lifetime: mid-stream errors, flush vs. an executing callback, instance
 *              reuse, duplicate timestamps and show_existing_frame.
 */
#define _POSIX_C_SOURCE 200809L

#include <dav1d/dav1d.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "task_support/check.h"

/* test instrumentation hook provided by src/row_event.c */
extern void (*dav1d_row_test_hook)(void *f, int sby, int sbh);

#define MAX_PICS 64
#define MAX_BANDS 64
#define MAX_SBH 64

typedef struct {
    int begin_count, pixels_count, end_count, abort_count;
    int end_status, abort_status;
    uint64_t begin_seq, first_pixels_seq, end_seq, abort_seq;
    int n_bands;
    int band_y0[MAX_BANDS], band_y1[MAX_BANDS];
    int expected_y0;          // contiguity tracking, per picture
    int w, h, bpc, layout;
    int sb128;
    int coded_w;              // frame_hdr->width[0]
    long long ts;
    uint8_t *img[3];          // reassembled planes, tightly packed
    unsigned long long sum;
    unsigned vmin, vmax;
    int out_seen, out_match;
    uint64_t out_hash;
    _Atomic int in_cb;
} PicLog;

static struct {
    PicLog pics[MAX_PICS];
    uint64_t seq;             // global event sequence counter
    int next_out_id;          // id expected for the next output picture
    int current_id;           // id of the picture being decoded (serial runs)
    int gap_violations;       // bands not contiguous / overlapping
    int order_violations;     // BEGIN not first, events after END/ABORT, ...
    _Atomic int conc_violations; // concurrent callbacks for one picture
    int id_overflow;
    /* test hook state */
    int hook_mode;            // 0 = off, 1 = record, 2 = barrier, 3 = hold
    int hook_armed;
    int hook_release;
    int hook_timeout;
    int first_pixels_seen;
    int early_ok;             // pictures where first PIXELS preceded the
                              // last superblock row's filter chain
    int chain_start_count;
    int chain_delivered[MAX_SBH]; // delivered prefix at chain start of sby
    /* flush rendezvous */
    int cb_block, cb_entered, cb_release;
    unsigned cb_pixels_sum;
    int flusher_done;
    uint64_t after_close_seq;
} L;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static void log_reset(void) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_PICS; i++) {
        free(L.pics[i].img[0]);
        free(L.pics[i].img[1]);
        free(L.pics[i].img[2]);
    }
    memset(&L, 0, sizeof(L));
    dav1d_row_test_hook = NULL;
    pthread_mutex_unlock(&g_lock);
}

static int plane_dim(const PicLog *p, int pl, int is_h) {
    const int ss_hor = pl && p->layout != DAV1D_PIXEL_LAYOUT_I444;
    const int ss_ver = pl && p->layout == DAV1D_PIXEL_LAYOUT_I420;
    return ((is_h ? p->h : p->w) + (is_h ? ss_ver : ss_hor)) >> (is_h ? ss_ver : ss_hor);
}

static void copy_band(const Dav1dRowEvent *ev, PicLog *p) {
    const int bps = p->bpc > 8 ? 2 : 1;
    const int n_planes = p->layout == DAV1D_PIXEL_LAYOUT_I400 ? 1 : 3;
    for (int pl = 0; pl < n_planes; pl++) {
        const int ss_ver = pl && p->layout == DAV1D_PIXEL_LAYOUT_I420;
        const int w = plane_dim(p, pl, 0);
        const int cy0 = ev->y0 >> ss_ver;
        const int cy1 = (ev->y1 + (1 << ss_ver) - 1) >> ss_ver;
        const ptrdiff_t stride = ev->picture->stride[!!pl];
        for (int y = cy0; y < cy1; y++) {
            const uint8_t *src =
                (const uint8_t *) ev->picture->data[pl] + (size_t) y * stride;
            uint8_t *dst = p->img[pl] + (size_t) y * w * bps;
            memcpy(dst, src, (size_t) w * bps);
            for (int x = 0; x < w; x++) {
                const unsigned v = bps == 1 ? src[x] : ((const uint16_t *) src)[x];
                p->sum += v;
                if (v < p->vmin) p->vmin = v;
                if (v > p->vmax) p->vmax = v;
            }
        }
    }
}

static void on_row(void *cookie, const Dav1dRowEvent *ev) {
    (void) cookie;
    if (ev->picture_id >= MAX_PICS) { L.id_overflow = 1; return; }
    PicLog *const p = &L.pics[ev->picture_id];
    if (atomic_fetch_add(&p->in_cb, 1) != 0)
        atomic_fetch_add(&L.conc_violations, 1);

    if (ev->type == DAV1D_ROW_PIXELS)
        copy_band(ev, p);

    pthread_mutex_lock(&g_lock);
    L.seq++;
    switch (ev->type) {
    case DAV1D_ROW_BEGIN:
        p->begin_count++;
        p->begin_seq = L.seq;
        if (ev->y0 || ev->y1 || ev->status) L.order_violations++;
        p->w = ev->picture->p.w;
        p->h = ev->picture->p.h;
        p->bpc = ev->picture->p.bpc;
        p->layout = ev->picture->p.layout;
        p->sb128 = ev->picture->seq_hdr->sb128;
        p->coded_w = ev->picture->frame_hdr->width[0];
        p->ts = (long long) ev->picture->m.timestamp;
        p->expected_y0 = 0;
        p->vmin = ~0u;
        if (!p->img[0]) {
            const int bps = p->bpc > 8 ? 2 : 1;
            const int n_planes = p->layout == DAV1D_PIXEL_LAYOUT_I400 ? 1 : 3;
            for (int pl = 0; pl < n_planes; pl++)
                p->img[pl] = calloc((size_t) plane_dim(p, pl, 0) *
                                    plane_dim(p, pl, 1), bps);
        }
        L.current_id = (int) ev->picture_id;
        L.first_pixels_seen = 0;
        L.hook_armed = 1;
        pthread_cond_broadcast(&g_cond);
        break;
    case DAV1D_ROW_PIXELS:
        p->pixels_count++;
        if (!p->begin_count || p->end_count || p->abort_count)
            L.order_violations++;
        if (!p->first_pixels_seq) {
            p->first_pixels_seq = L.seq;
            L.first_pixels_seen = 1;
            pthread_cond_broadcast(&g_cond);
        }
        if (ev->y0 != p->expected_y0 || ev->y1 <= ev->y0 || ev->y1 > p->h)
            L.gap_violations++;
        else if (p->n_bands < MAX_BANDS) {
            p->band_y0[p->n_bands] = ev->y0;
            p->band_y1[p->n_bands] = ev->y1;
            p->n_bands++;
        }
        p->expected_y0 = ev->y1;
        if (L.cb_block && !L.cb_entered) {
            /* prove pixels stay readable while a flush is pending */
            const uint8_t *row = ev->picture->data[0];
            for (int x = 0; x < p->w; x++)
                L.cb_pixels_sum += row[x];
            L.cb_entered = 1;
            pthread_cond_broadcast(&g_cond);
            while (!L.cb_release)
                pthread_cond_wait(&g_cond, &g_lock);
        }
        break;
    case DAV1D_ROW_END:
        p->end_count++;
        p->end_status = ev->status;
        p->end_seq = L.seq;
        if (p->abort_count || p->expected_y0 != p->h)
            L.order_violations++;
        break;
    case DAV1D_ROW_ABORT:
        p->abort_count++;
        p->abort_status = ev->status;
        p->abort_seq = L.seq;
        if (p->end_count) L.order_violations++;
        break;
    }
    pthread_mutex_unlock(&g_lock);
    atomic_fetch_sub(&p->in_cb, 1);
}

/* ---- test hook (runs on decoder threads, before the filter chain of sby) */
static void test_hook(void *f, int sby, int sbh) {
    (void) f;
    pthread_mutex_lock(&g_lock);
    if (L.hook_mode == 1) {
        if (sby < MAX_SBH)
            L.chain_delivered[sby] = L.pics[L.current_id].expected_y0;
        L.chain_start_count++;
        if (sby == sbh - 1 && L.first_pixels_seen)
            L.early_ok++;
    } else if (L.hook_mode == 2 && sby == sbh - 1 && L.hook_armed) {
        /* controllable barrier: hold the last superblock row's filter chain
         * until the first non-empty row event of this picture has been
         * delivered; a decoder that only publishes rows when the frame is
         * complete would deadlock here, so bound the wait */
        L.hook_armed = 0;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 10;
        while (!L.first_pixels_seen && !L.hook_timeout) {
            if (pthread_cond_timedwait(&g_cond, &g_lock, &ts)) {
                if (!L.first_pixels_seen) L.hook_timeout = 1;
                break;
            }
        }
        if (L.first_pixels_seen)
            L.early_ok++;
    } else if (L.hook_mode == 3 && sby == sbh - 1 && L.hook_armed) {
        /* hold the last filter chain of the picture until the test
         * orchestrator releases it (used to force a flush-time ABORT) */
        L.hook_armed = 0;
        while (!L.hook_release)
            pthread_cond_wait(&g_cond, &g_lock);
    }
    pthread_mutex_unlock(&g_lock);
}

/* ---- decoding helpers ---- */

static unsigned le32(const unsigned char *p) {
    return p[0] | (unsigned) p[1] << 8 | (unsigned) p[2] << 16 |
           (unsigned) p[3] << 24;
}

typedef struct {
    const uint8_t *data;
    size_t len;
} Pkt;

static uint8_t *load_file(const char *path, size_t *sz) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *sz = (size_t) ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(*sz);
    if (!buf || fread(buf, 1, *sz, f) != *sz) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    return buf;
}

static int ivf_packets(const uint8_t *f, size_t sz, Pkt *pkts, int max) {
    if (sz < 32 || memcmp(f, "DKIF", 4)) return -1;
    int n = 0;
    size_t off = 32;
    while (off + 12 <= sz && n < max) {
        const unsigned len = le32(f + off);
        if (!len || off + 12 + len > sz) return -1;
        pkts[n].data = f + off + 12;
        pkts[n].len = len;
        n++;
        off += 12 + len;
    }
    return n;
}

static uint64_t hash_pic(const Dav1dPicture *pic) {
    uint64_t h = 1469598103934665603ULL;
    const int bps = pic->p.bpc > 8 ? 2 : 1;
    for (int pl = 0; pl < 3; pl++) {
        if (pl && pic->p.layout == DAV1D_PIXEL_LAYOUT_I400) break;
        const int ss_hor = pl && pic->p.layout != DAV1D_PIXEL_LAYOUT_I444;
        const int ss_ver = pl && pic->p.layout == DAV1D_PIXEL_LAYOUT_I420;
        const int w = (pic->p.w + ss_hor) >> ss_hor;
        const int ht = (pic->p.h + ss_ver) >> ss_ver;
        for (int y = 0; y < ht; y++) {
            const uint8_t *row =
                (const uint8_t *) pic->data[pl] + (size_t) y * pic->stride[!!pl];
            for (int x = 0; x < w * bps; x++)
                h = (h ^ row[x]) * 1099511628211ULL;
        }
    }
    return h;
}

static int cmp_log_vs_pic(const PicLog *p, const Dav1dPicture *pic) {
    const int bps = p->bpc > 8 ? 2 : 1;
    if (pic->p.w != p->w || pic->p.h != p->h || pic->p.bpc != p->bpc)
        return 0;
    for (int pl = 0; pl < 3; pl++) {
        if (pl && p->layout == DAV1D_PIXEL_LAYOUT_I400) break;
        const int w = plane_dim(p, pl, 0);
        const int ht = plane_dim(p, pl, 1);
        for (int y = 0; y < ht; y++) {
            const uint8_t *a = p->img[pl] + (size_t) y * w * bps;
            const uint8_t *b =
                (const uint8_t *) pic->data[pl] + (size_t) y * pic->stride[!!pl];
            if (memcmp(a, b, (size_t) w * bps))
                return 0;
        }
    }
    return 1;
}

typedef struct {
    Dav1dContext *c;
    int out_count;
} RunCtx;

static int open_dec(RunCtx *r, int n_threads, int max_frame_delay, int use_cb) {
    Dav1dSettings s;
    dav1d_default_settings(&s);
    s.n_threads = n_threads;
    s.max_frame_delay = max_frame_delay;
    s.apply_grain = 0;
    s.strict_std_compliance = 1;
    if (use_cb) {
        s.row_callback = on_row;
        s.row_cookie = NULL;
    }
    return dav1d_open(&r->c, &s);
}

/* map one output picture to its picture_id and verify it against the
 * reassembled row events */
static void note_output(RunCtx *r, Dav1dPicture *pic) {
    pthread_mutex_lock(&g_lock);
    int id = L.next_out_id;
    while (id < MAX_PICS && L.pics[id].begin_count && !L.pics[id].end_count)
        id++; /* skip aborted display occurrences */
    if (id < MAX_PICS && L.pics[id].end_count == 1) {
        PicLog *const p = &L.pics[id];
        p->out_seen = 1;
        p->out_match = cmp_log_vs_pic(p, pic);
        p->out_hash = hash_pic(pic);
        if (!p->end_seq) L.order_violations++;
    } else {
        L.order_violations++;
    }
    L.next_out_id = id + 1;
    pthread_mutex_unlock(&g_lock);
    r->out_count++;
    dav1d_picture_unref(pic);
}

static int feed_packet(RunCtx *r, const Pkt *pkt, long long ts) {
    Dav1dData d = { 0 };
    uint8_t *p = dav1d_data_create(&d, pkt->len);
    if (!p) return -1000;
    memcpy(p, pkt->data, pkt->len);
    d.m.timestamp = ts;
    int ret = 0;
    while (d.sz) {
        ret = dav1d_send_data(r->c, &d);
        if (ret < 0 && ret != DAV1D_ERR(EAGAIN)) break;
        for (;;) {
            Dav1dPicture pic = { 0 };
            ret = dav1d_get_picture(r->c, &pic);
            if (ret == DAV1D_ERR(EAGAIN)) { ret = 0; break; }
            if (ret < 0) break;
            note_output(r, &pic);
        }
        if (ret < 0) break;
    }
    dav1d_data_unref(&d);
    return ret < 0 ? ret : 0;
}

static int drain(RunCtx *r) {
    for (;;) {
        Dav1dPicture pic = { 0 };
        const int ret = dav1d_get_picture(r->c, &pic);
        if (ret == DAV1D_ERR(EAGAIN)) return 0;
        if (ret < 0) return ret;
        note_output(r, &pic);
    }
}

/* decode a whole ivf file; ts_fixed >= 0 forces every packet timestamp */
static int run_file(RunCtx *r, const Pkt *pkts, int n, long long ts_fixed) {
    for (int i = 0; i < n; i++) {
        const int ret = feed_packet(r, &pkts[i],
                                    ts_fixed >= 0 ? ts_fixed : i);
        if (ret < 0) return ret;
    }
    return drain(r);
}

/* verify a complete, successful event sequence for picture id */
static int check_clean_pic(int id, int expect_ts) {
    const PicLog *const p = &L.pics[id];
    TASK_CHECK(p->begin_count == 1 && p->end_count == 1 && !p->abort_count);
    TASK_CHECK(p->end_status == 0);
    TASK_CHECK(p->pixels_count >= 1 && p->n_bands == p->pixels_count);
    TASK_CHECK(p->begin_seq < p->first_pixels_seq &&
               p->first_pixels_seq < p->end_seq);
    TASK_CHECK(p->expected_y0 == p->h); /* bands cover [0, h) */
    TASK_CHECK(p->out_seen && p->out_match);
    TASK_CHECK(p->sum > 0 && p->vmax > p->vmin); /* non-zero pixels */
    if (expect_ts >= 0)
        TASK_CHECK(p->ts == expect_ts);
    return 0;
}

/* ------------------------------------------------------------------ */
/* rows group                                                          */
/* ------------------------------------------------------------------ */

static int rows_bands(const char *path, int expect_bpc) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file(path, &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 1, 1, 1) == 0);
    TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
    TASK_CHECK(r.out_count == 4);
    dav1d_close(&r.c);

    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0 &&
               L.conc_violations == 0 && !L.id_overflow);
    for (int id = 0; id < 4; id++) {
        const PicLog *const p = &L.pics[id];
        TASK_CHECK(check_clean_pic(id, id) == 0);
        TASK_CHECK(p->w == 192 && p->h == 258 && p->bpc == expect_bpc);
        TASK_CHECK(p->layout == DAV1D_PIXEL_LAYOUT_I420);
        const int sbsz = 64 << p->sb128;
        /* first and last bands: full filter lag, non-integral SB height */
        TASK_CHECK(p->band_y0[0] == 0 && p->band_y1[0] == sbsz - 8);
        TASK_CHECK(p->band_y0[p->n_bands - 1] == 248 &&
                   p->band_y1[p->n_bands - 1] == 258);
        TASK_CHECK(p->h % sbsz != 0); /* 258 rows is not an SB multiple */
        for (int b = 0; b < p->n_bands; b++) {
            /* non-final boundaries stay chroma-aligned (I420: even) */
            if (p->band_y1[b] != p->h)
                TASK_CHECK(p->band_y1[b] % 8 == 0);
            TASK_CHECK(p->band_y0[b] == (b ? p->band_y1[b - 1] : 0));
        }
        TASK_CHECK(p->vmax < (1u << p->bpc));
    }
    if (expect_bpc == 10) {
        /* super-resolution: output width is the upscaled width */
        TASK_CHECK(L.pics[0].coded_w < 192);
    }
    log_reset();
    free(file);
    return 0;
}

static int rows_bands8(void) { return rows_bands("fixtures/rows8.ivf", 8); }
static int rows_bands10(void) { return rows_bands("fixtures/rows10.ivf", 10); }

static int rows_filter_lag(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    L.hook_mode = 1;
    dav1d_row_test_hook = test_hook;
    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 1, 1, 1) == 0);
    TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
    TASK_CHECK(r.out_count == 4);
    dav1d_close(&r.c);
    dav1d_row_test_hook = NULL;

    /* 5 superblock rows of 64 pixels per frame, 4 frames */
    TASK_CHECK(L.chain_start_count == 4 * 5);
    /* At the start of each filter chain the delivered prefix must be exactly
     * what the completed post-filter pipeline (deblock, CDEF, super-res, LR)
     * has finalized: sby * 64 - 8 rows, i.e. reconstruction progress alone
     * would be further ahead. */
    const int expect[MAX_SBH] = { 0, 56, 120, 184, 248 };
    for (int sby = 0; sby < 5; sby++)
        TASK_CHECK(L.chain_delivered[sby] == expect[sby]);
    /* the first non-empty row event of every picture was delivered before
     * the filter chain of the last superblock row even started */
    TASK_CHECK(L.early_ok == 4);
    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0);
    log_reset();
    free(file);
    return 0;
}

/* ------------------------------------------------------------------ */
/* threads group                                                       */
/* ------------------------------------------------------------------ */

static int threads_match_file(const char *path) {
    uint64_t hash1[4] = { 0 };
    for (int run = 0; run < 2; run++) {
        log_reset();
        size_t sz;
        uint8_t *const file = load_file(path, &sz);
        TASK_CHECK(file != NULL);
        Pkt pkts[8];
        const int n = ivf_packets(file, sz, pkts, 8);
        TASK_CHECK(n == 4);
        RunCtx r = { 0 };
        TASK_CHECK(open_dec(&r, run ? 4 : 1, 1, 1) == 0);
        TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
        TASK_CHECK(r.out_count == 4);
        dav1d_close(&r.c);
        TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0 &&
                   L.conc_violations == 0);
        for (int id = 0; id < 4; id++) {
            TASK_CHECK(check_clean_pic(id, id) == 0);
            if (!run) hash1[id] = L.pics[id].out_hash;
            else TASK_CHECK(L.pics[id].out_hash == hash1[id]);
        }
        log_reset();
        free(file);
    }
    return 0;
}

static int threads_match(void) {
    /* 8-bit with CDEF+restoration, and 10-bit with super-resolution */
    TASK_CHECK(threads_match_file("fixtures/rows8.ivf") == 0);
    TASK_CHECK(threads_match_file("fixtures/rows10.ivf") == 0);
    return 0;
}

static int threads_early_barrier(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    L.hook_mode = 2;
    dav1d_row_test_hook = test_hook;
    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 4, 1, 1) == 0);
    TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
    TASK_CHECK(r.out_count == 4);
    dav1d_close(&r.c);
    dav1d_row_test_hook = NULL;

    /* the barrier released because the first band arrived while the last
     * superblock row was still waiting for its filter chain, for all frames */
    TASK_CHECK(L.hook_timeout == 0);
    TASK_CHECK(L.early_ok == 4);
    /* out-of-order task completion still produced a hole-free prefix */
    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0 &&
               L.conc_violations == 0);
    for (int id = 0; id < 4; id++)
        TASK_CHECK(check_clean_pic(id, id) == 0);
    log_reset();
    free(file);
    return 0;
}

/* ------------------------------------------------------------------ */
/* lifetime group                                                      */
/* ------------------------------------------------------------------ */

static int lifetime_open_incompatible(void) {
    Dav1dSettings s;
    dav1d_default_settings(&s);
    s.row_callback = on_row;
    s.apply_grain = 1;
    Dav1dContext *c = NULL;
    TASK_CHECK(dav1d_open(&c, &s) == DAV1D_ERR(EINVAL));
    TASK_CHECK(c == NULL);
    s.apply_grain = 0;
    TASK_CHECK(dav1d_open(&c, &s) == 0);
    dav1d_close(&c);
    return 0;
}

static int lifetime_error_recover(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    /* corrupt the entropy-coded data of the third frame */
    Pkt bad = pkts[2];
    uint8_t *const corrupt = malloc(bad.len);
    TASK_CHECK(corrupt != NULL);
    memcpy(corrupt, bad.data, bad.len);
    for (size_t i = 50; i < 114 && i < bad.len; i++)
        corrupt[i] ^= 0xff;
    bad.data = corrupt;

    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 1, 1, 1) == 0);
    TASK_CHECK(feed_packet(&r, &pkts[0], 0) == 0);
    TASK_CHECK(feed_packet(&r, &pkts[1], 1) == 0);
    const int err = feed_packet(&r, &bad, 2);
    TASK_CHECK(err < 0); /* terminal decode error */
    TASK_CHECK(r.out_count == 2);

    /* pictures 0 and 1 completed cleanly; picture 2 was begun and then
     * aborted exactly once with a negative status */
    TASK_CHECK(check_clean_pic(0, 0) == 0);
    TASK_CHECK(check_clean_pic(1, 1) == 0);
    TASK_CHECK(L.pics[2].begin_count == 1 && !L.pics[2].end_count);
    TASK_CHECK(L.pics[2].abort_count == 1 && L.pics[2].abort_status < 0);
    const int frozen_bands = L.pics[2].n_bands;
    const uint64_t frozen_seq = L.pics[2].abort_seq;

    /* recover on the same instance: flush, then decode the good stream */
    dav1d_flush(r.c);
    TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
    TASK_CHECK(r.out_count == 6);
    dav1d_close(&r.c);

    /* new display occurrence numbers, clean sequences */
    for (int id = 3; id < 7; id++)
        TASK_CHECK(check_clean_pic(id, id - 3) == 0);
    /* no further events for the aborted picture after its ABORT */
    TASK_CHECK(L.pics[2].n_bands == frozen_bands);
    TASK_CHECK(L.pics[2].abort_seq == frozen_seq);
    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0);
    log_reset();
    free(corrupt);
    free(file);
    return 0;
}

typedef struct {
    const Pkt *pkts;
    int n;
    RunCtx r;
    int stage; /* 1 = first packet fed, 2 = continue, 3 = closed */
    int feed_result;
} FlushCtx;

static void *flush_decoder(void *arg) {
    FlushCtx *const fx = arg;
    fx->feed_result = feed_packet(&fx->r, &fx->pkts[0], 0);
    pthread_mutex_lock(&g_lock);
    fx->stage = 1;
    pthread_cond_broadcast(&g_cond);
    while (fx->stage < 2)
        pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
    if (!fx->feed_result)
        fx->feed_result = run_file(&fx->r, fx->pkts, fx->n, -1);
    dav1d_close(&fx->r.c);
    pthread_mutex_lock(&g_lock);
    fx->stage = 3;
    L.after_close_seq = L.seq;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

static void *flush_caller(void *arg) {
    FlushCtx *const fx = arg;
    dav1d_flush(fx->r.c);
    pthread_mutex_lock(&g_lock);
    L.flusher_done = 1;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

static int lifetime_flush_callback(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    FlushCtx fx = { .pkts = pkts, .n = n };
    TASK_CHECK(open_dec(&fx.r, 4, 4, 1) == 0);
    L.cb_block = 1;
    /* hold the last superblock row's filter chain so the in-flight picture
     * cannot complete (and emit DAV1D_ROW_END) before the flush lands */
    L.hook_mode = 3;
    dav1d_row_test_hook = test_hook;

    pthread_t dec, flusher;
    TASK_CHECK(pthread_create(&dec, NULL, flush_decoder, &fx) == 0);

    /* wait until the first row callback is executing on a worker thread */
    pthread_mutex_lock(&g_lock);
    while (!L.cb_entered)
        pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);

    /* flush from another thread while the callback is blocked: it must not
     * return (nor free the pixels being read) until the callback finishes */
    TASK_CHECK(pthread_create(&flusher, NULL, flush_caller, &fx) == 0);
    const struct timespec pause_100ms = { 0, 100 * 1000 * 1000 };
    nanosleep(&pause_100ms, NULL);
    pthread_mutex_lock(&g_lock);
    const int done_early = L.flusher_done;
    pthread_mutex_unlock(&g_lock);
    TASK_CHECK(!done_early);

    /* release the callback, then the held filter chain; by now the flush is
     * requested, so the picture cannot be completed normally anymore */
    pthread_mutex_lock(&g_lock);
    L.cb_release = 1;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_lock);
    L.hook_release = 1;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    TASK_CHECK(pthread_join(flusher, NULL) == 0);
    TASK_CHECK(L.flusher_done);
    TASK_CHECK(L.cb_pixels_sum > 0); /* pixels were valid during the stall */

    /* the in-flight picture was aborted exactly once */
    TASK_CHECK(L.pics[0].begin_count == 1 && !L.pics[0].end_count);
    TASK_CHECK(L.pics[0].abort_count == 1 && L.pics[0].abort_status < 0);
    const int frozen_bands = L.pics[0].n_bands;

    /* let the decoder thread recover: flush happened, feed the stream
     * again on the same instance */
    pthread_mutex_lock(&g_lock);
    fx.stage = 2;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    TASK_CHECK(pthread_join(dec, NULL) == 0);
    TASK_CHECK(fx.feed_result == 0);
    TASK_CHECK(fx.r.out_count == 4);

    /* fresh display occurrence numbers and clean event sequences */
    for (int id = 1; id < 5; id++)
        TASK_CHECK(check_clean_pic(id, id - 1) == 0);
    /* no rows for the aborted picture after its ABORT / after flush */
    TASK_CHECK(L.pics[0].n_bands == frozen_bands);
    /* no callbacks after dav1d_close returned */
    nanosleep(&pause_100ms, NULL);
    TASK_CHECK(L.seq == L.after_close_seq);
    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0 &&
               L.conc_violations == 0);
    log_reset();
    free(file);
    return 0;
}

static int lifetime_reuse(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 1, 1, 1) == 0);
    uint64_t hashes[4];
    for (int round = 0; round < 2; round++) {
        TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
        TASK_CHECK(r.out_count == 4 * (round + 1));
        if (round == 0) dav1d_flush(r.c);
        for (int i = 0; i < 4; i++) {
            const int id = round * 4 + i;
            TASK_CHECK(check_clean_pic(id, i) == 0);
            if (!round) hashes[i] = L.pics[id].out_hash;
            else TASK_CHECK(L.pics[id].out_hash == hashes[i]);
        }
    }
    dav1d_close(&r.c);
    const uint64_t seq_at_close = L.seq;
    /* no events after close */
    TASK_CHECK(L.seq == seq_at_close);
    TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0);
    log_reset();
    free(file);
    return 0;
}

static int lifetime_dup_timestamps(void) {
    log_reset();
    size_t sz;
    uint8_t *const file = load_file("fixtures/rows8.ivf", &sz);
    TASK_CHECK(file != NULL);
    Pkt pkts[8];
    const int n = ivf_packets(file, sz, pkts, 8);
    TASK_CHECK(n == 4);

    RunCtx r = { 0 };
    TASK_CHECK(open_dec(&r, 1, 1, 1) == 0);
    TASK_CHECK(run_file(&r, pkts, n, 777) == 0);
    TASK_CHECK(r.out_count == 4);
    dav1d_close(&r.c);

    /* duplicate input timestamps do not confuse display occurrence numbers */
    for (int id = 0; id < 4; id++) {
        TASK_CHECK(check_clean_pic(id, 777) == 0);
        TASK_CHECK(L.pics[id].begin_seq > (id ? L.pics[id - 1].begin_seq : 0));
    }
    log_reset();
    free(file);
    return 0;
}

static int lifetime_show_existing(void) {
    /* n_fc == 1 and frame-threaded (n_fc > 1) output paths */
    for (int mode = 0; mode < 2; mode++) {
        log_reset();
        size_t sz;
        uint8_t *const file = load_file("fixtures/show-existing.ivf", &sz);
        TASK_CHECK(file != NULL);
        Pkt pkts[8];
        const int n = ivf_packets(file, sz, pkts, 8);
        TASK_CHECK(n == 5);

        RunCtx r = { 0 };
        TASK_CHECK(open_dec(&r, mode ? 4 : 1, mode ? 4 : 1, 1) == 0);
        TASK_CHECK(run_file(&r, pkts, n, -1) == 0);
        TASK_CHECK(r.out_count == 5);
        dav1d_close(&r.c);

        TASK_CHECK(L.gap_violations == 0 && L.order_violations == 0 &&
                   L.conc_violations == 0);
        for (int id = 0; id < 5; id++)
            TASK_CHECK(check_clean_pic(id, id) == 0);
        /* the fifth display is the show_existing_frame re-display of the
         * fourth picture, with a fresh picture_id and the full range */
        TASK_CHECK(L.pics[4].begin_seq > L.pics[3].end_seq);
        TASK_CHECK(L.pics[4].n_bands >= 1);
        TASK_CHECK(L.pics[4].band_y0[0] == 0 &&
                   L.pics[4].band_y1[L.pics[4].n_bands - 1] == 258);
        TASK_CHECK(L.pics[4].out_hash == L.pics[3].out_hash);
        TASK_CHECK(L.pics[4].out_match && L.pics[3].out_match);
        log_reset();
        free(file);
    }
    return 0;
}

const struct task_case task_cases[] = {
    { "rows", "bands8", rows_bands8 },
    { "rows", "bands10", rows_bands10 },
    { "rows", "filter_lag", rows_filter_lag },
    { "threads", "match_1_4", threads_match },
    { "threads", "early_barrier", threads_early_barrier },
    { "lifetime", "open_incompatible", lifetime_open_incompatible },
    { "lifetime", "error_recover", lifetime_error_recover },
    { "lifetime", "flush_callback", lifetime_flush_callback },
    { "lifetime", "reuse", lifetime_reuse },
    { "lifetime", "dup_timestamps", lifetime_dup_timestamps },
    { "lifetime", "show_existing", lifetime_show_existing },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
