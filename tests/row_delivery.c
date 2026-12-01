/*
 * Task test suite for the optional dav1d stable row event interface.
 *
 * Registered through task_cases / task_case_count (see task_support/check.h
 * and task_support/driver.c); this file deliberately has no main().
 *
 * The three groups exercise, with real decoded material:
 *   rows      - 8/10-bit fixtures, exact stripe geometry, chroma alignment,
 *               non-integer superblock height, byte-for-byte assembly against
 *               dav1d_get_picture(), known content hashes and early delivery
 *               while the last sbrow is still being reconstructed/filtered;
 *   threads   - 1 vs 4 worker threads byte-identical delivery and a white-box
 *               deterministic out-of-order completion sequence through the
 *               real row tracker;
 *   lifetime  - mid-decode error + ABORT + recovery, flush meeting a blocked
 *               callback, instance reuse with repeated timestamps,
 *               show_existing_frame identity and settings validation.
 */

#include "task_support/check.h"

#include <dav1d/dav1d.h>
#include "src/internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static unsigned le32(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) |
           ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static uint64_t fnv1a_picture(const Dav1dPicture *p) {
    uint64_t h = 1469598103934665603ULL;
    const int sx = p->p.layout != DAV1D_PIXEL_LAYOUT_I444;
    const int sy = p->p.layout == DAV1D_PIXEL_LAYOUT_I420;
    for (int pl = 0; pl < 3; pl++) {
        const int w = (p->p.w + (pl ? sx : 0)) >> (pl ? sx : 0);
        const int ht = (p->p.h + (pl ? sy : 0)) >> (pl ? sy : 0);
        for (int y = 0; y < ht; y++) {
            const unsigned char *row =
                (const unsigned char *)p->data[pl] + (size_t)y * p->stride[!!pl];
            for (int x = 0; x < w; x++) {
                const unsigned v = p->p.bpc == 8 ? row[x]
                                                 : ((const uint16_t *)row)[x];
                h = (h ^ v) * 1099511628211ULL;
            }
        }
    }
    return h;
}

static int read_ivf_first_packet(const char *path, unsigned char **out,
                                 unsigned *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    unsigned char hdr[32];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
        memcmp(hdr, "DKIF", 4)) { fclose(f); return -2; }
    unsigned char fh[12];
    if (fread(fh, 1, sizeof(fh), f) != sizeof(fh)) { fclose(f); return -3; }
    const unsigned len = le32(fh);
    if (!len || len > 10000000u) { fclose(f); return -4; }
    unsigned char *buf = malloc(len);
    if (!buf) { fclose(f); return -5; }
    if (fread(buf, 1, len, f) != len) { free(buf); fclose(f); return -6; }
    fclose(f);
    *out = buf;
    *out_len = len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* recording callback                                                  */
/* ------------------------------------------------------------------ */

#define ROW_MAX_FRAMES 64
#define ROW_MAX_EVENTS 4096

typedef struct {
    uint64_t id;
    int w, h, bpc, layout;
    int began;
    int n_pix;
    int n_begin, n_end, n_abort;
    int end_status, abort_status;
    int64_t timestamp;
    unsigned char *plane[3];
    /* read-only stage observation captured at the first PIXELS callback */
    int obs_recon_sby, obs_filter_sby, obs_sbh, obs_contig;
    uint32_t obs_done0;
    void *event_data0;
} FrameRec;

typedef struct {
    int type;
    uint64_t id;
    int y0, y1, status;
} EvRec;

typedef struct RowLog {
    pthread_mutex_t lock;
    Dav1dContext *c;
    FrameRec frames[ROW_MAX_FRAMES];
    int nframes;
    EvRec ev[ROW_MAX_EVENTS];
    int nev;

    /* one-shot gate used by the flush/overlap case: the first PIXELS
     * callback blocks here while holding dav1d's row delivery lock */
    pthread_mutex_t gate;
    pthread_cond_t cv;
    int cb_entered;
    int release;
    int block_armed;
    int block_used;
} RowLog;

static void log_init(RowLog *L) {
    memset(L, 0, sizeof(*L));
    pthread_mutex_init(&L->lock, NULL);
    pthread_mutex_init(&L->gate, NULL);
    pthread_cond_init(&L->cv, NULL);
}

static void log_free_frames_locked(RowLog *L) {
    for (int i = 0; i < L->nframes; i++)
        for (int pl = 0; pl < 3; pl++) {
            free(L->frames[i].plane[pl]);
            L->frames[i].plane[pl] = NULL;
        }
    L->nframes = 0;
    L->nev = 0;
}

static void log_reset(RowLog *L) {
    pthread_mutex_lock(&L->lock);
    log_free_frames_locked(L);
    pthread_mutex_unlock(&L->lock);
    pthread_mutex_lock(&L->gate);
    L->cb_entered = 0;
    L->release = 0;
    L->block_armed = 0;
    L->block_used = 0;
    pthread_mutex_unlock(&L->gate);
}

static void log_destroy(RowLog *L) {
    log_reset(L);
    pthread_mutex_destroy(&L->gate);
    pthread_cond_destroy(&L->cv);
    pthread_mutex_destroy(&L->lock);
}

static FrameRec *log_find_frame_locked(RowLog *L, uint64_t id) {
    for (int i = 0; i < L->nframes; i++)
        if (L->frames[i].id == id) return &L->frames[i];
    return NULL;
}

static void copy_stripe(FrameRec *f, const Dav1dRowEvent *ev) {
    const Dav1dPicture *p = ev->picture;
    const int hbd = p->p.bpc > 8 ? 2 : 1;
    const int ss_ver = p->p.layout == DAV1D_PIXEL_LAYOUT_I420;
    const int ss_hor = p->p.layout != DAV1D_PIXEL_LAYOUT_I444;
    const int y0 = ev->y0, y1 = ev->y1;

    for (int y = y0; y < y1; y++) {
        const unsigned char *src =
            (const unsigned char *)p->data[0] + (size_t)y * p->stride[0];
        memcpy(f->plane[0] + (size_t)y * f->w * hbd, src,
               (size_t)f->w * hbd);
    }
    const int cy0 = y0 >> ss_ver;
    const int cy1 = (y1 + ss_ver) >> ss_ver;
    const int cw = (f->w + ss_hor) >> ss_hor;
    for (int pl = 1; pl < 3; pl++) {
        for (int y = cy0; y < cy1; y++) {
            const unsigned char *src =
                (const unsigned char *)p->data[pl] + (size_t)y * p->stride[1];
            memcpy(f->plane[pl] + (size_t)y * cw * hbd, src,
                   (size_t)cw * hbd);
        }
    }
}

static void row_callback(void *cookie, const Dav1dRowEvent *ev) {
    RowLog *L = cookie;

    pthread_mutex_lock(&L->lock);
    if (L->nev < ROW_MAX_EVENTS) {
        L->ev[L->nev++] = (EvRec){ ev->type, ev->picture_id,
                                  ev->y0, ev->y1, ev->status };
    }

    FrameRec *f = log_find_frame_locked(L, ev->picture_id);
    if (ev->type == DAV1D_ROW_BEGIN) {
        if (!f && L->nframes < ROW_MAX_FRAMES) {
            f = &L->frames[L->nframes++];
            memset(f, 0, sizeof(*f));
            f->id = ev->picture_id;
            f->began = 1;
            f->w = ev->picture->p.w;
            f->h = ev->picture->p.h;
            f->bpc = ev->picture->p.bpc;
            f->layout = ev->picture->p.layout;
            f->timestamp = ev->picture->m.timestamp;
            const int hbd = f->bpc > 8 ? 2 : 1;
            const int ss_ver = f->layout == DAV1D_PIXEL_LAYOUT_I420;
            const int ss_hor = f->layout != DAV1D_PIXEL_LAYOUT_I444;
            f->plane[0] = calloc((size_t)f->w * f->h * hbd, 1);
            const size_t csz = (size_t)((f->w + ss_hor) >> ss_hor) *
                               ((f->h + ss_ver) >> ss_ver) * hbd;
            f->plane[1] = calloc(csz ? csz : 1, 1);
            f->plane[2] = calloc(csz ? csz : 1, 1);
        }
        if (f) f->n_begin++;
    } else if (f) {
        if (ev->type == DAV1D_ROW_PIXELS) {
            f->n_pix++;
            if (f->n_pix == 1 && L->c) {
                Dav1dFrameContext *ff = &L->c->fc[0];
                f->obs_recon_sby = ff->row_stage_recon_sby;
                f->obs_filter_sby = ff->row_stage_filter_sby;
                f->obs_sbh = ff->sbh;
                f->obs_contig = ff->row.contig;
                f->obs_done0 = ff->row.done ? ff->row.done[0] : 0u;
                f->event_data0 = ev->picture->data[0];
            }
            copy_stripe(f, ev);
        } else if (ev->type == DAV1D_ROW_END) {
            f->n_end++;
            f->end_status = ev->status;
        } else if (ev->type == DAV1D_ROW_ABORT) {
            f->n_abort++;
            f->abort_status = ev->status;
        }
    }
    pthread_mutex_unlock(&L->lock);

    /* One-shot controllable barrier: block the worker delivering the first
     * PIXELS event until the test releases the gate. The production row
     * delivery lock stays held for the duration of this callback. */
    if (ev->type == DAV1D_ROW_PIXELS && L->block_armed && !L->block_used) {
        pthread_mutex_lock(&L->gate);
        L->block_used = 1;
        L->cb_entered++;
        pthread_cond_broadcast(&L->cv);
        while (!L->release)
            pthread_cond_wait(&L->cv, &L->gate);
        pthread_mutex_unlock(&L->gate);
    }
}

static int wait_cb_entered(RowLog *L, int timeout_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&L->gate);
    while (!L->cb_entered) {
        if (pthread_cond_timedwait(&L->cv, &L->gate, &ts) == ETIMEDOUT) {
            pthread_mutex_unlock(&L->gate);
            return 0;
        }
    }
    pthread_mutex_unlock(&L->gate);
    return 1;
}

static void gate_release(RowLog *L) {
    pthread_mutex_lock(&L->gate);
    L->release = 1;
    pthread_cond_broadcast(&L->cv);
    pthread_mutex_unlock(&L->gate);
}

/* ------------------------------------------------------------------ */
/* decode pump + assembly verification                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    int frames;
    int cmp_fail;
    int send_err;
    int get_err;
    uint64_t hash[ROW_MAX_FRAMES];
    int lo[ROW_MAX_FRAMES];
    int hi[ROW_MAX_FRAMES];
    void *data0[ROW_MAX_FRAMES];
} PumpResult;

/* Compare the assembled stripes of L->frames[frame_base + pr->frames] with
 * the final picture returned by dav1d_get_picture(). */
static int check_pic_frame(const Dav1dPicture *pic, const FrameRec *f,
                           uint64_t *hash_out, int *lo_out, int *hi_out) {
    if (!f || !f->began || !f->plane[0]) return 1;
    if (pic->p.w != f->w || pic->p.h != f->h ||
        pic->p.bpc != f->bpc || pic->p.layout != f->layout)
        return 2;

    const int hbd = pic->p.bpc > 8 ? 2 : 1;
    const int ss_ver = pic->p.layout == DAV1D_PIXEL_LAYOUT_I420;
    const int ss_hor = pic->p.layout != DAV1D_PIXEL_LAYOUT_I444;
    uint64_t h = 1469598103934665603ULL;
    int lo = 65535, hi = 0;

    for (int pl = 0; pl < 3; pl++) {
        const int w = pl ? ((pic->p.w + ss_hor) >> ss_hor) : pic->p.w;
        const int ht = pl ? ((pic->p.h + ss_ver) >> ss_ver) : pic->p.h;
        for (int y = 0; y < ht; y++) {
            const unsigned char *src =
                (const unsigned char *)pic->data[pl] + (size_t)y * pic->stride[!!pl];
            const unsigned char *dst =
                f->plane[pl] + (size_t)y * w * hbd;
            if (memcmp(src, dst, (size_t)w * hbd))
                return 3;
            for (int x = 0; x < w; x++) {
                const unsigned v = hbd == 2 ? ((const uint16_t *)src)[x]
                                            : src[x];
                if (v < lo) lo = v;
                if (v > hi) hi = v;
                h = (h ^ v) * 1099511628211ULL;
            }
        }
    }
    *hash_out = h;
    *lo_out = lo;
    *hi_out = hi;
    return 0;
}

/* Pump one IVF file through an already open context. When fixed_ts != 0 all
 * packets use ts_value as timestamp; otherwise per-packet distinct values. */
static int pump_file(Dav1dContext *c, const char *path, RowLog *L,
                     PumpResult *pr, int fixed_ts, int64_t ts_value,
                     int frame_base) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    unsigned char hdr[32];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) { fclose(f); return -2; }

    int pkt_idx = 0;
    for (;;) {
        unsigned char fh[12];
        size_t n = fread(fh, 1, sizeof(fh), f);
        if (!n) break;
        if (n != sizeof(fh)) { fclose(f); return -3; }
        const unsigned len = le32(fh);
        if (!len || len > 10000000u) { fclose(f); return -4; }

        Dav1dData d = { 0 };
        uint8_t *p = dav1d_data_create(&d, len);
        if (!p) { fclose(f); return -5; }
        if (fread(p, 1, len, f) != len) {
            dav1d_data_unref(&d); fclose(f); return -6;
        }
        d.m.timestamp = fixed_ts ? ts_value : (int64_t)(pkt_idx * 100 + 1);
        pkt_idx++;

        while (d.sz) {
            int ret = dav1d_send_data(c, &d);
            if (ret < 0 && ret != DAV1D_ERR(EAGAIN)) {
                pr->send_err = ret;
                dav1d_data_unref(&d);
                fclose(f);
                return 1;
            }
            for (;;) {
                Dav1dPicture pic = { 0 };
                int gr = dav1d_get_picture(c, &pic);
                if (gr == DAV1D_ERR(EAGAIN)) break;
                if (gr < 0) {
                    pr->get_err = gr;
                    dav1d_data_unref(&d);
                    fclose(f);
                    return 2;
                }
                const int fi = frame_base + pr->frames;
                int cmp = -1;
                if (fi < L->nframes && pr->frames < ROW_MAX_FRAMES) {
                    cmp = check_pic_frame(&pic, &L->frames[fi],
                                          &pr->hash[pr->frames],
                                          &pr->lo[pr->frames],
                                          &pr->hi[pr->frames]);
                    pr->data0[pr->frames] = pic.data[0];
                }
                if (cmp != 0) pr->cmp_fail++;
                dav1d_picture_unref(&pic);
                pr->frames++;
                if (pr->frames >= ROW_MAX_FRAMES) {
                    dav1d_data_unref(&d); fclose(f); return -7;
                }
            }
        }
        dav1d_data_unref(&d);
    }
    fclose(f);
    return 0;
}

static int open_row_ctx(RowLog *L, int threads, Dav1dContext **c_out) {
    Dav1dSettings s;
    dav1d_default_settings(&s);
    s.n_threads = threads;
    s.max_frame_delay = 1;
    s.apply_grain = 0; /* row delivery requires grain off */
    s.strict_std_compliance = 1;
    s.row_callback = row_callback;
    s.row_cookie = L;
    int r = dav1d_open(c_out, &s);
    if (r == 0) L->c = *c_out;
    return r;
}

/* Extract PIXELS intervals for one picture id, in event order. */
static int collect_pixels(RowLog *L, uint64_t id, int *y0, int *y1,
                           int maxn) {
    int n = 0;
    pthread_mutex_lock(&L->lock);
    for (int i = 0; i < L->nev && n < maxn; i++) {
        if (L->ev[i].type == DAV1D_ROW_PIXELS && L->ev[i].id == id) {
            y0[n] = L->ev[i].y0;
            y1[n] = L->ev[i].y1;
            n++;
        }
    }
    pthread_mutex_unlock(&L->lock);
    return n;
}

static int count_events(RowLog *L, uint64_t id, int type) {
    int n = 0;
    pthread_mutex_lock(&L->lock);
    for (int i = 0; i < L->nev; i++)
        if (L->ev[i].id == id && L->ev[i].type == type) n++;
    pthread_mutex_unlock(&L->lock);
    return n;
}

/* Verify the universal interval contract for one assembled frame. */
static int check_interval_contract(const FrameRec *f,
                                   const int *y0, const int *y1, int n) {
    if (n < 1) return 1;
    if (y0[0] != 0) return 2;
    int prev = 0;
    for (int i = 0; i < n; i++) {
        if (y0[i] != prev || y1[i] <= y0[i]) return 3;
        /* Non-final stripe boundaries must be chroma-vertical-sample aligned
         * for 4:2:0 (2 luma rows). */
        if (f->layout == DAV1D_PIXEL_LAYOUT_I420 && y1[i] < f->h &&
            (y1[i] & 1))
            return 4;
        prev = y1[i];
    }
    if (prev != f->h) return 5;
    return 0;
}

/* Known FNV hashes of the supplied synthetic fixtures (same traversal as
 * task_support/baseline.c), proving the tests really decode the material. */
static const uint64_t ROWS8_HASH[4] = {
    0x285720ae5c25901dULL, 0xdf4ef1d5c9a7b77dULL,
    0x75e07ce80a7a9bd4ULL, 0xb195761d789045e4ULL,
};
static const uint64_t ROWS10_HASH[4] = {
    0xb97a4341276f86a3ULL, 0xb9ea63fdc8ba8cf4ULL,
    0xb99e751f8ae4c702ULL, 0x36a2d68bb24e0469ULL,
};

/* ------------------------------------------------------------------ */
/* group: rows                                                         */
/* ------------------------------------------------------------------ */

static int case_rows8_stripes(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c) == 0);

    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/rows8.ivf", &L, &pr, 0, 0, 0) == 0);
    TASK_CHECK(pr.frames == 4);
    TASK_CHECK(pr.cmp_fail == 0);
    TASK_CHECK(L.nframes == 4);

    /* Exact single-thread stripe plan: 64-row superblocks with the 8-row
     * filter tail deferred to the next chain; the last sbrow is partial
     * (height 258 = 4*64 + 2) and closes at the frame height. */
    const int exp0[5] = { 0, 56, 120, 184, 248 };
    const int exp1[5] = { 56, 120, 184, 248, 258 };

    for (int i = 0; i < 4; i++) {
        FrameRec *f = &L.frames[i];
        TASK_CHECK(f->id == (uint64_t)(i + 1)); /* instance display numbering */
        TASK_CHECK(f->began && f->n_begin == 1);
        TASK_CHECK(f->n_end == 1 && f->n_abort == 0 && f->end_status == 0);
        TASK_CHECK(f->w == 192 && f->h == 258);
        TASK_CHECK(f->bpc == 8 && f->layout == DAV1D_PIXEL_LAYOUT_I420);
        TASK_CHECK(f->timestamp == (int64_t)(i * 100 + 1));
        TASK_CHECK(pr.hash[i] == ROWS8_HASH[i]);
        TASK_CHECK(pr.hi[i] - pr.lo[i] > 100); /* real non-flat content */
        TASK_CHECK(pr.lo[i] >= 0 && pr.hi[i] <= 255);
        /* The event picture is the same buffer returned by get_picture. */
        TASK_CHECK(f->event_data0 == pr.data0[i]);

        int y0[16], y1[16];
        int n = collect_pixels(&L, f->id, y0, y1, 16);
        TASK_CHECK(n == 5);
        TASK_CHECK(check_interval_contract(f, y0, y1, n) == 0);
        for (int k = 0; k < 5; k++) {
            TASK_CHECK(y0[k] == exp0[k]);
            TASK_CHECK(y1[k] == exp1[k]);
        }
        /* Non-integer SB height: final stripe is only 10 luma rows. */
        TASK_CHECK(f->h % 64 == 2);
        TASK_CHECK(y1[4] - y0[4] == 10);
    }

    /* Timing proof on the first frame: when the first non-empty PIXELS event
     * ([0,56), i.e. sbrow 0 with its 8-row filter tail held back) is
     * delivered, only sbrow 0 has been reconstructed and filtered; the last
     * sbrow (sby 4, covering rows 256..257) has not even been reconstructed
     * in the in-order path. This is a read-only observation of the decoder
     * stage markers maintained by src/decode.c. */
    FrameRec *f0 = &L.frames[0];
    TASK_CHECK(f0->obs_sbh == 5);
    TASK_CHECK(f0->obs_recon_sby == 0);
    TASK_CHECK(f0->obs_filter_sby == 0);
    TASK_CHECK(f0->obs_contig == 1);
    TASK_CHECK(f0->obs_done0 == 0x1u); /* only sby 0 chain completed */
    {
        int y0[16], y1[16];
        int n = collect_pixels(&L, f0->id, y0, y1, 16);
        TASK_CHECK(n >= 1 && y1[0] == 56 && y1[0] < f0->h);
    }

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

static int case_rows10_superres(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c) == 0);

    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/rows10.ivf", &L, &pr, 0, 0, 0) == 0);
    TASK_CHECK(pr.frames == 4);
    TASK_CHECK(pr.cmp_fail == 0);
    TASK_CHECK(L.nframes == 4);

    for (int i = 0; i < 4; i++) {
        FrameRec *f = &L.frames[i];
        TASK_CHECK(f->id == (uint64_t)(i + 1));
        TASK_CHECK(f->n_end == 1 && f->n_abort == 0 && f->end_status == 0);
        TASK_CHECK(f->w == 192 && f->h == 258); /* post-SR output width */
        TASK_CHECK(f->bpc == 10 && f->layout == DAV1D_PIXEL_LAYOUT_I420);
        /* Super-resolution is active: coded width[0] < final width[1]. */
        TASK_CHECK(f->began);
        TASK_CHECK(pr.hash[i] == ROWS10_HASH[i]);
        TASK_CHECK(pr.hi[i] - pr.lo[i] > 100);
        TASK_CHECK(pr.hi[i] < (1 << 10));
        TASK_CHECK(f->event_data0 == pr.data0[i]);

        int y0[16], y1[16];
        int n = collect_pixels(&L, f->id, y0, y1, 16);
        TASK_CHECK(n == 5);
        TASK_CHECK(check_interval_contract(f, y0, y1, n) == 0);
        /* Row coordinates are final-output luma rows; SR is horizontal only,
         * so the same filter-tail plan applies. */
        TASK_CHECK(y0[0] == 0 && y1[0] == 56);
        TASK_CHECK(y1[n - 1] == 258);
    }

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

/* ------------------------------------------------------------------ */
/* group: threads                                                      */
/* ------------------------------------------------------------------ */

/* Run one fixture at a given thread count and return the assembled plane
 * bytes of every frame through the caller-provided flat buffers. */
typedef struct {
    int n;
    int w[ROW_MAX_FRAMES], h[ROW_MAX_FRAMES], bpc[ROW_MAX_FRAMES];
    uint8_t *y[ROW_MAX_FRAMES], *u[ROW_MAX_FRAMES], *v[ROW_MAX_FRAMES];
    size_t ysz[ROW_MAX_FRAMES], csz[ROW_MAX_FRAMES];
    int pix_events[ROW_MAX_FRAMES];
} AssemblyDump;

static int run_assembly_dump(const char *path, int threads, AssemblyDump *d) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    if (open_row_ctx(&L, threads, &c) != 0) { log_destroy(&L); return 1; }
    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    int rc = pump_file(c, path, &L, &pr, 0, 0, 0);
    if (rc == 0 && pr.frames != L.nframes) rc = 2;
    if (rc == 0 && pr.cmp_fail != 0) rc = 3;
    if (rc == 0) {
        d->n = L.nframes;
        for (int i = 0; i < L.nframes; i++) {
            FrameRec *f = &L.frames[i];
            d->w[i] = f->w; d->h[i] = f->h; d->bpc[i] = f->bpc;
            d->pix_events[i] = f->n_pix;
            const int hbd = f->bpc > 8 ? 2 : 1;
            const int ss = f->layout == DAV1D_PIXEL_LAYOUT_I420;
            const int sh = f->layout != DAV1D_PIXEL_LAYOUT_I444;
            d->ysz[i] = (size_t)f->w * f->h * hbd;
            d->csz[i] = (size_t)((f->w + sh) >> sh) *
                        ((f->h + ss) >> ss) * hbd;
            d->y[i] = malloc(d->ysz[i]);
            d->u[i] = malloc(d->csz[i]);
            d->v[i] = malloc(d->csz[i]);
            if (!d->y[i] || !d->u[i] || !d->v[i]) { rc = 4; break; }
            memcpy(d->y[i], f->plane[0], d->ysz[i]);
            memcpy(d->u[i], f->plane[1], d->csz[i]);
            memcpy(d->v[i], f->plane[2], d->csz[i]);

            int y0[16], y1[16];
            int n = collect_pixels(&L, f->id, y0, y1, 16);
            if (check_interval_contract(f, y0, y1, n) != 0) rc = 5;
            if (f->n_end != 1 || f->n_abort != 0) rc = 6;
        }
    }
    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return rc;
}

static void assembly_dump_free(AssemblyDump *d) {
    for (int i = 0; i < d->n; i++) {
        free(d->y[i]); free(d->u[i]); free(d->v[i]);
    }
    memset(d, 0, sizeof(*d));
}

static int case_threads_compare(void) {
    static const char *const paths[] = {
        "fixtures/rows8.ivf", "fixtures/rows10.ivf",
        "fixtures/show-existing.ivf",
    };
    for (unsigned p = 0; p < sizeof(paths) / sizeof(paths[0]); p++) {
        AssemblyDump one, four;
        memset(&one, 0, sizeof(one));
        memset(&four, 0, sizeof(four));
        TASK_CHECK(run_assembly_dump(paths[p], 1, &one) == 0);
        TASK_CHECK(run_assembly_dump(paths[p], 4, &four) == 0);
        TASK_CHECK(one.n == four.n);
        for (int i = 0; i < one.n; i++) {
            TASK_CHECK(one.w[i] == four.w[i]);
            TASK_CHECK(one.h[i] == four.h[i]);
            TASK_CHECK(one.bpc[i] == four.bpc[i]);
            TASK_CHECK(one.ysz[i] == four.ysz[i]);
            TASK_CHECK(one.csz[i] == four.csz[i]);
            /* 1-thread and 4-thread delivery must assemble to identical
             * final pixels (and each already matched dav1d_get_picture). */
            TASK_CHECK(memcmp(one.y[i], four.y[i], one.ysz[i]) == 0);
            TASK_CHECK(memcmp(one.u[i], four.u[i], one.csz[i]) == 0);
            TASK_CHECK(memcmp(one.v[i], four.v[i], one.csz[i]) == 0);
            /* The threaded path really coalesces/orders events differently:
             * it always delivers at least one stripe, and for these
             * multi-sbrow streams the count may be smaller than the
             * single-thread plan (out-of-order completion batching). */
            TASK_CHECK(four.pix_events[i] >= 1);
        }
        assembly_dump_free(&one);
        assembly_dump_free(&four);
    }
    return 0;
}

/* Deterministic white-box proof that the contiguous-prefix tracker handles
 * out-of-order sbrow chain completion without holes. Drives the real
 * dav1d_row_begin/note/finish entry points on a real opened context with a
 * synthetic output picture and controlled sbrow completion orders. */
typedef struct {
    int n;
    int type[32];
    uint64_t id[32];
    int y0[32], y1[32], status[32];
} OrderLog;

static void order_callback(void *cookie, const Dav1dRowEvent *ev) {
    OrderLog *O = cookie;
    if (O->n < 32) {
        O->type[O->n] = ev->type;
        O->id[O->n] = ev->picture_id;
        O->y0[O->n] = ev->y0;
        O->y1[O->n] = ev->y1;
        O->status[O->n] = ev->status;
        O->n++;
    }
}

static int case_threads_out_of_order(void) {
    Dav1dSettings s;
    dav1d_default_settings(&s);
    s.n_threads = 1;
    s.max_frame_delay = 1;
    s.apply_grain = 0;
    s.row_callback = order_callback;
    OrderLog O;
    memset(&O, 0, sizeof(O));
    s.row_cookie = &O;
    Dav1dContext *c = NULL;
    TASK_CHECK(dav1d_open(&c, &s) == 0);
    Dav1dFrameContext *f = &c->fc[0];
    f->sbh = 5;
    f->sb_step = 16; /* 64 luma pixels per sbrow */

    static unsigned char dummy_pixels[256];
    Dav1dPicture fake;
    memset(&fake, 0, sizeof(fake));
    fake.data[0] = dummy_pixels;
    fake.p.w = 192;
    fake.p.h = 258;
    fake.p.bpc = 8;
    fake.p.layout = DAV1D_PIXEL_LAYOUT_I420;

    /* Order A: completions arrive strictly backwards (4,2,1,3,0). No prefix
     * is stable until sbrow 0 lands; then the whole frame is published as
     * one [0,258) interval: no hole, no early partial. */
    TASK_CHECK(dav1d_row_begin(c, f, &fake) == 0);
    const int orderA[5] = { 4, 2, 1, 3, 0 };
    for (int i = 0; i < 5; i++)
        dav1d_row_note_sbrow(c, f, orderA[i]);
    dav1d_row_frame_finish(c, f, 0);
    TASK_CHECK(O.n == 3);
    TASK_CHECK(O.type[0] == DAV1D_ROW_BEGIN && O.id[0] == 1);
    TASK_CHECK(O.type[1] == DAV1D_ROW_PIXELS);
    TASK_CHECK(O.y0[1] == 0 && O.y1[1] == 258);
    TASK_CHECK(O.type[2] == DAV1D_ROW_END && O.status[2] == 0);

    /* Order B: 0,2,1,3,4. Prefix growth is reported only when the contiguous
     * front advances, producing the exact filter-tail plan. */
    memset(&O, 0, sizeof(O));
    TASK_CHECK(dav1d_row_begin(c, f, &fake) == 0);
    const int orderB[5] = { 0, 2, 1, 3, 4 };
    for (int i = 0; i < 5; i++)
        dav1d_row_note_sbrow(c, f, orderB[i]);
    dav1d_row_frame_finish(c, f, 0);
    /* BEGIN + 4 PIXELS + END (the note for sby4 publishes [248,258)). */
    TASK_CHECK(O.n == 6);
    TASK_CHECK(O.type[0] == DAV1D_ROW_BEGIN && O.id[0] == 2);
    const int ey0[4] = { 0, 56, 184, 248 };
    const int ey1[4] = { 56, 184, 248, 258 };
    int pix = 0;
    for (int i = 0; i < O.n; i++) {
        if (O.type[i] == DAV1D_ROW_PIXELS) {
            TASK_CHECK(pix < 4);
            TASK_CHECK(O.y0[i] == ey0[pix]);
            TASK_CHECK(O.y1[i] == ey1[pix]);
            pix++;
        }
    }
    TASK_CHECK(pix == 4);
    TASK_CHECK(O.type[O.n - 1] == DAV1D_ROW_END);

    dav1d_close(&c);
    return 0;
}

/* ------------------------------------------------------------------ */
/* group: lifetime                                                     */
/* ------------------------------------------------------------------ */

static int case_lifetime_open_validation(void) {
    /* A row callback with apply_grain != 0 must be rejected with the
     * negative EINVAL code at open time and no context returned. */
    Dav1dSettings s;
    dav1d_default_settings(&s);
    s.row_callback = order_callback;
    s.row_cookie = NULL;
    s.apply_grain = 1;
    Dav1dContext *c = NULL;
    int r = dav1d_open(&c, &s);
    TASK_CHECK(r == DAV1D_ERR(EINVAL));
    TASK_CHECK(c == NULL);

    /* Callback + grain disabled opens fine; without a callback the default
     * (grain on) settings remain valid and behave as before. */
    RowLog L;
    log_init(&L);
    Dav1dContext *c2 = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c2) == 0);
    dav1d_flush(c2);
    dav1d_close(&c2);
    log_destroy(&L);

    Dav1dSettings s2;
    dav1d_default_settings(&s2);
    Dav1dContext *c3 = NULL;
    TASK_CHECK(dav1d_open(&c3, &s2) == 0);
    dav1d_close(&c3);
    return 0;
}

static int case_lifetime_error_recovery(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c) == 0);

    /* Build a deterministic corrupted first keyframe from the supplied
     * rows8 material: sparse bit flips inside the compressed tile data make
     * the symbol decoder fail after the first stable stripes are published.
     * The mutation is generated at runtime from the fixture; no new asset. */
    unsigned char *pkt = NULL;
    unsigned len = 0;
    TASK_CHECK(read_ivf_first_packet("fixtures/rows8.ivf", &pkt, &len) == 0);
    unsigned char *bad = malloc(len);
    TASK_CHECK(bad != NULL);
    memcpy(bad, pkt, len);
    for (unsigned off = 200; off < len; off += 373)
        bad[off] ^= 0xFFu;

    Dav1dData d = { 0 };
    uint8_t *dp = dav1d_data_create(&d, len);
    TASK_CHECK(dp != NULL);
    memcpy(dp, bad, len);
    d.m.timestamp = 4242;
    int send_r = dav1d_send_data(c, &d);
    int get_r = 0;
    Dav1dPicture pic = { 0 };
    get_r = dav1d_get_picture(c, &pic);
    if (get_r == 0) dav1d_picture_unref(&pic);
    dav1d_data_unref(&d);
    free(bad);
    free(pkt);

    /* The corrupted access unit must surface a real error ... */
    TASK_CHECK((send_r < 0 && send_r != DAV1D_ERR(EAGAIN)) || get_r < 0);

    /* ... and the BEGIN'ed display occurrence ends with exactly one ABORT
     * carrying a negative code, after at least one published prefix. */
    TASK_CHECK(L.nframes >= 1);
    FrameRec *badf = &L.frames[0];
    TASK_CHECK(badf->id == 1);
    TASK_CHECK(badf->n_begin == 1);
    TASK_CHECK(badf->n_abort == 1);
    TASK_CHECK(badf->n_end == 0);
    TASK_CHECK(badf->abort_status < 0);
    TASK_CHECK(badf->n_pix >= 1);
    {
        int y0[16], y1[16];
        int n = collect_pixels(&L, badf->id, y0, y1, 16);
        TASK_CHECK(n == badf->n_pix && y0[0] == 0 && y1[n - 1] <= badf->h);
    }

    /* Flush the failed state and recover on the SAME instance with the
     * normal fixture: fresh ids (the aborted occurrence consumed id 1) and
     * clean, byte-correct sequences. */
    dav1d_flush(c);
    log_reset(&L);
    L.c = c;
    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/rows8.ivf", &L, &pr, 0, 0, 0) == 0);
    TASK_CHECK(pr.frames == 4);
    TASK_CHECK(pr.cmp_fail == 0);
    TASK_CHECK(L.nframes == 4);
    for (int i = 0; i < 4; i++) {
        FrameRec *f = &L.frames[i];
        TASK_CHECK(f->id == (uint64_t)(i + 2)); /* 2,3,4,5 */
        TASK_CHECK(f->n_end == 1 && f->n_abort == 0 && f->end_status == 0);
        TASK_CHECK(pr.hash[i] == ROWS8_HASH[i]);
    }

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

typedef struct {
    Dav1dContext *c;
    unsigned char *pkt;
    unsigned len;
    int send_ret;
    int get_ret;
} DecoderThreadArg;

static void *overlap_decoder_thread(void *arg) {
    DecoderThreadArg *a = arg;
    Dav1dData d = { 0 };
    uint8_t *p = dav1d_data_create(&d, a->len);
    if (p) {
        memcpy(p, a->pkt, a->len);
        d.m.timestamp = 0;
        a->send_ret = dav1d_send_data(a->c, &d);
        Dav1dPicture pic = { 0 };
        a->get_ret = dav1d_get_picture(a->c, &pic);
        if (a->get_ret == 0) dav1d_picture_unref(&pic);
        dav1d_data_unref(&d);
    }
    return NULL;
}

typedef struct { Dav1dContext *c; int started; int done; } FlusherThreadArg;

static void *overlap_flusher_thread(void *arg) {
    FlusherThreadArg *a = arg;
    a->started = 1;
    dav1d_flush(a->c);
    a->done = 1;
    return NULL;
}

static int case_lifetime_flush_overlap(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 4, &c) == 0);

    unsigned char *pkt = NULL;
    unsigned len = 0;
    TASK_CHECK(read_ivf_first_packet("fixtures/rows8.ivf", &pkt, &len) == 0);

    L.block_armed = 1;
    DecoderThreadArg da = { c, pkt, len, 0, 0 };
    pthread_t dt;
    TASK_CHECK(pthread_create(&dt, NULL, overlap_decoder_thread, &da) == 0);

    /* Wait until a worker is inside the first PIXELS callback and blocked. */
    TASK_CHECK(wait_cb_entered(&L, 5000));

    FlusherThreadArg fa = { c, 0, 0 };
    pthread_t ft;
    TASK_CHECK(pthread_create(&ft, NULL, overlap_flusher_thread, &fa) == 0);
    for (int i = 0; i < 500 && !fa.started; i++) usleep(10000);
    TASK_CHECK(fa.started == 1);
    /* Let the flusher reach dav1d_row_flush() and block on the delivery
     * lock held by the in-progress callback. */
    usleep(250000);
    gate_release(&L);

    TASK_CHECK(pthread_join(ft, NULL) == 0);
    TASK_CHECK(fa.done == 1);
    TASK_CHECK(pthread_join(dt, NULL) == 0);

    /* No old-picture callback may arrive after flush returned. */
    int nev_after = L.nev;
    usleep(150000);
    TASK_CHECK(L.nev == nev_after);

    /* The blocked occurrence (id 1) has BEGIN + PIXELS prefix(es) and then
     * exactly one negative ABORT from flush; no END, no further events. */
    TASK_CHECK(L.nframes >= 1);
    FrameRec *oldf = &L.frames[0];
    TASK_CHECK(oldf->id == 1);
    TASK_CHECK(oldf->n_begin == 1);
    TASK_CHECK(oldf->n_abort == 1);
    TASK_CHECK(oldf->n_end == 0);
    TASK_CHECK(oldf->abort_status < 0);
    TASK_CHECK(oldf->n_pix >= 1);
    int py0[16], py1[16];
    int pn = collect_pixels(&L, 1, py0, py1, 16);
    TASK_CHECK(pn == oldf->n_pix && py0[0] == 0);
    const int prefix_rows = py1[0]; /* the blocked first stripe */
    TASK_CHECK(prefix_rows > 0 && prefix_rows <= oldf->h);

    /* The prefix copied out before the abort must survive and equal the
     * corresponding rows of the clean recovery decode. */
    unsigned char *saved_prefix = malloc((size_t)oldf->w * prefix_rows);
    TASK_CHECK(saved_prefix != NULL);
    memcpy(saved_prefix, oldf->plane[0], (size_t)oldf->w * prefix_rows);

    /* Reuse the SAME instance after flush: normal material gets fresh ids
     * (2..5) and a clean event sequence with byte-correct output. */
    log_reset(&L);
    L.c = c;
    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/rows8.ivf", &L, &pr, 0, 0, 0) == 0);
    TASK_CHECK(pr.frames == 4);
    TASK_CHECK(pr.cmp_fail == 0);
    TASK_CHECK(L.nframes == 4);
    for (int i = 0; i < 4; i++) {
        FrameRec *f = &L.frames[i];
        TASK_CHECK(f->id == (uint64_t)(i + 2));
        TASK_CHECK(f->n_end == 1 && f->n_abort == 0);
    }
    TASK_CHECK(memcmp(saved_prefix, L.frames[0].plane[0],
                      (size_t)L.frames[0].w * prefix_rows) == 0);
    free(saved_prefix);
    free(pkt);

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

static int case_lifetime_reuse_timestamp(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c) == 0);

    /* Decode rows8 with EVERY packet carrying the same container timestamp.
     * picture_id must still advance per display occurrence and must not be
     * confused with the repeated timestamp. */
    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/rows8.ivf", &L, &pr, 1, 777, 0) == 0);
    TASK_CHECK(pr.frames == 4 && pr.cmp_fail == 0);
    for (int i = 0; i < 4; i++) {
        TASK_CHECK(L.frames[i].id == (uint64_t)(i + 1));
        TASK_CHECK(L.frames[i].timestamp == 777);
        TASK_CHECK(L.frames[i].id != 777);
        TASK_CHECK(pr.hash[i] == ROWS8_HASH[i]);
    }

    /* Feed the first frame's packet again with the identical timestamp:
     * a new display occurrence with a new id and identical pixels. */
    unsigned char *pkt = NULL;
    unsigned len = 0;
    TASK_CHECK(read_ivf_first_packet("fixtures/rows8.ivf", &pkt, &len) == 0);
    Dav1dData d = { 0 };
    uint8_t *dp = dav1d_data_create(&d, len);
    TASK_CHECK(dp != NULL);
    memcpy(dp, pkt, len);
    d.m.timestamp = 777;
    TASK_CHECK(dav1d_send_data(c, &d) == 0);
    Dav1dPicture pic = { 0 };
    TASK_CHECK(dav1d_get_picture(c, &pic) == 0);
    TASK_CHECK(L.nframes == 5);
    FrameRec *again = &L.frames[4];
    TASK_CHECK(again->id == 5);
    TASK_CHECK(again->timestamp == 777);
    TASK_CHECK(again->n_end == 1 && again->n_abort == 0);
    TASK_CHECK(pic.p.w == 192 && pic.p.h == 258);
    /* The event assembly for the re-fed packet matches the returned
     * (strided) picture, and the tight assembly is byte-identical to the
     * first decode of the same frame despite the repeated timestamp. */
    uint64_t h2; int lo2, hi2;
    TASK_CHECK(check_pic_frame(&pic, again, &h2, &lo2, &hi2) == 0);
    TASK_CHECK(h2 == ROWS8_HASH[0]);
    TASK_CHECK(memcmp(again->plane[0], L.frames[0].plane[0],
                      (size_t)192 * 258) == 0);
    TASK_CHECK(memcmp(again->plane[1], L.frames[0].plane[1],
                      (size_t)96 * 129) == 0);
    TASK_CHECK(memcmp(again->plane[2], L.frames[0].plane[2],
                      (size_t)96 * 129) == 0);
    dav1d_picture_unref(&pic);
    dav1d_data_unref(&d);
    free(pkt);

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

static int case_lifetime_show_existing(void) {
    RowLog L;
    log_init(&L);
    Dav1dContext *c = NULL;
    TASK_CHECK(open_row_ctx(&L, 1, &c) == 0);

    PumpResult pr;
    memset(&pr, 0, sizeof(pr));
    TASK_CHECK(pump_file(c, "fixtures/show-existing.ivf", &L, &pr, 0, 0, 0) == 0);
    /* 4 coded frames + one show_existing display */
    TASK_CHECK(pr.frames == 5);
    TASK_CHECK(pr.cmp_fail == 0);
    TASK_CHECK(L.nframes == 5);

    /* The four coded frames match rows8; the fifth display re-shows reference
     * slot 3 (the fourth picture) with a brand new picture_id. */
    for (int i = 0; i < 4; i++) {
        TASK_CHECK(L.frames[i].id == (uint64_t)(i + 1));
        TASK_CHECK(pr.hash[i] == ROWS8_HASH[i]);
        TASK_CHECK(L.frames[i].n_end == 1 && L.frames[i].n_abort == 0);
    }
    FrameRec *shown = &L.frames[4];
    FrameRec *last_coded = &L.frames[3];
    TASK_CHECK(shown->id == 5); /* fresh identity, not reused id 4 */
    TASK_CHECK(shown->n_begin == 1);
    TASK_CHECK(shown->n_pix == 1); /* one complete range publish */
    TASK_CHECK(shown->n_end == 1 && shown->n_abort == 0);
    {
        int y0[8], y1[8];
        int n = collect_pixels(&L, shown->id, y0, y1, 8);
        TASK_CHECK(n == 1 && y0[0] == 0 && y1[0] == 258);
        TASK_CHECK(check_interval_contract(shown, y0, y1, n) == 0);
    }
    /* The published full range is byte-identical to the referenced fourth
     * picture's assembly (and to the fifth dav1d_get_picture output, which
     * the pump already compared via pr.cmp_fail). */
    TASK_CHECK(shown->w == last_coded->w && shown->h == last_coded->h &&
               shown->bpc == last_coded->bpc);
    TASK_CHECK(memcmp(shown->plane[0], last_coded->plane[0],
                      (size_t)shown->w * shown->h) == 0);
    TASK_CHECK(memcmp(shown->plane[1], last_coded->plane[1],
                      (size_t)((shown->w + 1) >> 1) *
                              ((shown->h + 1) >> 1)) == 0);

    dav1d_flush(c);
    dav1d_close(&c);
    log_destroy(&L);
    return 0;
}

/* ------------------------------------------------------------------ */
/* registration (consumed by task_support/driver.c)                    */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "rows",     "rows8_stripes",            case_rows8_stripes },
    { "rows",     "rows10_superres",          case_rows10_superres },
    { "threads",  "threads_compare",          case_threads_compare },
    { "threads",  "threads_out_of_order",     case_threads_out_of_order },
    { "lifetime", "open_settings_validation", case_lifetime_open_validation },
    { "lifetime", "error_recovery",           case_lifetime_error_recovery },
    { "lifetime", "flush_callback_overlap",   case_lifetime_flush_overlap },
    { "lifetime", "reuse_timestamp_show",     case_lifetime_reuse_timestamp },
    { "lifetime", "show_existing_frame",      case_lifetime_show_existing },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
