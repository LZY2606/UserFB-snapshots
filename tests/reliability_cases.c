/*
 * Per-sample regression suite for h264bsd reliability tracking.
 *
 * Registered with task_support/check.h under the three groups required by
 * task_support/driver.c: "support", "filter" and "lifetime".  This file has
 * no main(); the driver supplies it.
 *
 * The expected masks are computed by an independent in-test oracle:
 *   - a small C bit writer builds real Baseline I/P streams (I_PCM,
 *     P-skip and explicit P inter partitions with chosen motion vectors),
 *   - complete slices are dropped to trigger the real concealment path,
 *   - the oracle simulates the initial marks, the deblock edge rules in
 *     production order and the interpolation tap footprints with its own
 *     coordinate tables (it never calls the production propagation code).
 */

#include "task_support/check.h"
#include "src/h264bsd_reliability.h"
#include "task_support/fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* Independent dynamic bit writer / NAL encapsulation                 */
/* ================================================================== */

typedef struct
{
    unsigned char *b;
    size_t cap;
    size_t bits;
} rt_bits_t;

static void rt_bw_init(rt_bits_t *w)
{
    w->cap = 4096;
    w->bits = 0;
    w->b = (unsigned char *)malloc(w->cap);
    if (w->b)
        memset(w->b, 0, w->cap);
}

static void rt_bw_free(rt_bits_t *w)
{
    free(w->b);
    w->b = NULL;
}

static void rt_bw_ensure(rt_bits_t *w, size_t need_bytes)
{
    if (need_bytes <= w->cap)
        return;
    while (w->cap < need_bytes)
        w->cap *= 2;
    w->b = (unsigned char *)realloc(w->b, w->cap);
}

static void rt_bw_put(rt_bits_t *w, unsigned v, unsigned n)
{
    unsigned i;
    rt_bw_ensure(w, (w->bits + n + 7) / 8);
    for (i = 0; i < n; i++)
    {
        size_t k = w->bits++;
        unsigned bit = (v >> (n - 1 - i)) & 1u;
        if (bit)
            w->b[k >> 3] |= (unsigned char)(1u << (7 - (k & 7)));
    }
}

static void rt_bw_ue(rt_bits_t *w, unsigned v)
{
    unsigned x = v + 1;
    unsigned n = 0;
    unsigned t = x;
    while (t >>= 1)
        n++;
    rt_bw_put(w, 0, n);
    rt_bw_put(w, x, n + 1);
}

static void rt_bw_se(rt_bits_t *w, int v)
{
    rt_bw_ue(w, v > 0 ? (unsigned)(2 * v - 1) : (unsigned)(-2 * v));
}

static void rt_bw_align(rt_bits_t *w)
{
    while (w->bits & 7)
        rt_bw_put(w, 0, 1);
}

static void rt_bw_tail(rt_bits_t *w)
{
    rt_bw_put(w, 1, 1);
    rt_bw_align(w);
}

/* Add emulation prevention bytes and the NAL header.  Returns a malloc'd
 * NAL buffer (without start code); *out_len is its length. */
static unsigned char *rt_nal(rt_bits_t *rbsp, unsigned header,
    size_t *out_len)
{
    size_t rbsp_len = (rbsp->bits + 7) / 8;
    size_t cap = rbsp_len + rbsp_len / 2 + 4;
    unsigned char *out = (unsigned char *)malloc(cap);
    size_t w = 0, i;
    unsigned zeros = 0;

    out[w++] = (unsigned char)header;
    for (i = 0; i < rbsp_len; i++)
    {
        unsigned char c = rbsp->b[i];
        if (zeros == 2 && c <= 3)
        {
            out[w++] = 3;
            zeros = 0;
        }
        out[w++] = c;
        zeros = (c == 0) ? zeros + 1 : 0;
    }
    *out_len = w;
    return out;
}

/* ================================================================== */
/* Stream builders                                                     */
/* ================================================================== */

static unsigned char *rt_sps(unsigned wmb, unsigned hmb, unsigned pocType,
    unsigned maxRef, unsigned level, size_t *len)
{
    rt_bits_t w;
    unsigned char *nal;
    rt_bw_init(&w);
    rt_bw_put(&w, 66, 8);        /* profile_idc = Baseline */
    rt_bw_put(&w, 0, 8);         /* constraint flags / reserved */
    rt_bw_put(&w, level, 8);     /* level_idc */
    rt_bw_ue(&w, 0);             /* sps id */
    rt_bw_ue(&w, 0);             /* log2_max_frame_num_minus4 */
    rt_bw_ue(&w, pocType);       /* pic_order_cnt_type */
    if (pocType == 0)
        rt_bw_ue(&w, 0);         /* log2_max_pic_order_cnt_lsb_minus4 */
    rt_bw_ue(&w, maxRef);        /* max_num_ref_frames */
    rt_bw_put(&w, 0, 1);         /* gaps_in_frame_num_allowed */
    rt_bw_ue(&w, wmb - 1);       /* pic_width_in_mbs_minus1 */
    rt_bw_ue(&w, hmb - 1);       /* pic_height_in_map_units_minus1 */
    rt_bw_put(&w, 1, 1);         /* frame_mbs_only_flag */
    rt_bw_put(&w, 1, 1);         /* direct_8x8_inference_flag */
    rt_bw_put(&w, 0, 1);         /* frame_cropping_flag */
    rt_bw_put(&w, 0, 1);         /* vui_present */
    rt_bw_tail(&w);
    nal = rt_nal(&w, 0x67, len);
    rt_bw_free(&w);
    return nal;
}

static unsigned char *rt_pps(size_t *len)
{
    rt_bits_t w;
    unsigned char *nal;
    rt_bw_init(&w);
    rt_bw_ue(&w, 0);             /* pps id */
    rt_bw_ue(&w, 0);             /* sps id */
    rt_bw_put(&w, 0, 1);         /* entropy_coding_mode = CAVLC */
    rt_bw_put(&w, 0, 1);         /* pic_order_present */
    rt_bw_ue(&w, 0);             /* num_slice_groups_minus1 */
    rt_bw_ue(&w, 0);             /* num_ref_idx_l0_active_minus1 */
    rt_bw_ue(&w, 0);             /* num_ref_idx_l1_active_minus1 */
    rt_bw_put(&w, 0, 1);         /* weighted_pred_flag */
    rt_bw_put(&w, 0, 2);         /* weighted_bipred_idc */
    rt_bw_se(&w, 0);             /* pic_init_qp_minus26 */
    rt_bw_se(&w, 0);             /* pic_init_qs_minus26 */
    rt_bw_se(&w, 0);             /* chroma_qp_index_offset */
    rt_bw_put(&w, 1, 1);         /* deblocking_filter_control_present */
    rt_bw_put(&w, 0, 1);         /* constrained_intra_pred */
    rt_bw_put(&w, 0, 1);         /* redundant_pic_cnt_present */
    rt_bw_tail(&w);
    nal = rt_nal(&w, 0x68, len);
    rt_bw_free(&w);
    return nal;
}

typedef struct
{
    unsigned firstMb;
    unsigned sliceType;    /* 2 = I, 0 = P */
    unsigned frameNum;     /* 4 bits */
    unsigned idr;
    unsigned pocType;      /* active SPS pic_order_cnt_type */
    unsigned pocLsb;       /* poc_type 0 only: 4 bits */
    unsigned deblockIdc;  /* 0, 1 or 2 */
    unsigned nalRefIdc;    /* 0..3 (drives NAL header) */
    unsigned reorder;      /* write a list reordering flag=1 + cmd0 + end */
} rt_hdr_t;

/* Write a slice header (everything up to slice data). */
static void rt_slice_header(rt_bits_t *w, const rt_hdr_t *h)
{
    rt_bw_ue(w, h->firstMb);
    rt_bw_ue(w, h->sliceType);
    rt_bw_ue(w, 0);                       /* pps id */
    rt_bw_put(w, h->frameNum & 0xf, 4);
    if (h->idr)
    {
        rt_bw_ue(w, 0);                   /* idr_pic_id */
        rt_bw_put(w, 0, 1);              /* no_output_of_prior_pics */
        rt_bw_put(w, 0, 1);              /* long_term_reference_flag */
    }
    /* poc_type 0: pic_order_cnt_lsb (4 bits); poc_type 2 has no POC bits */
    if (h->pocType == 0)
        rt_bw_put(w, h->pocLsb & 0xf, 4);

    if (h->sliceType == 0)
    {
        rt_bw_put(w, 0, 1);              /* num_ref_idx_active_override */
        /* ref_pic_list_reordering */
        rt_bw_put(w, h->reorder ? 1 : 0, 1);
        if (h->reorder)
        {
            rt_bw_ue(w, 0);               /* reordering_of_pic_nums_idc = 0 */
            rt_bw_ue(w, 0);               /* abs_diff_pic_num_minus1 = 0 */
            rt_bw_ue(w, 3);               /* end of commands */
        }
    }

    if (h->nalRefIdc != 0 && !h->idr)
    {
        rt_bw_put(w, 0, 1);              /* adaptive_ref_pic_marking = 0 */
    }

    rt_bw_se(w, 0);                       /* slice_qp_delta */
    rt_bw_ue(w, h->deblockIdc);          /* disable_deblocking_filter_idc */
    if (h->deblockIdc != 1)
    {
        rt_bw_se(w, 0);                  /* slice_alpha_c0_offset_div2 */
        rt_bw_se(w, 0);                  /* slice_beta_offset_div2 */
    }
}

/* NAL header byte for a slice. */
static unsigned rt_slice_header_byte(const rt_hdr_t *h)
{
    unsigned type = h->idr ? 5 : 1;
    return (unsigned char)(((h->nalRefIdc & 3) << 5) | type);
}

/* One I_PCM macroblock (384 raw bytes, all filled with `val`).
 * In a P slice a mb_skip_run=0 precedes every non-skip MB. */
static void rt_mb_ipcm(rt_bits_t *w, int isISlice, unsigned val)
{
    unsigned codeNum = isISlice ? 25u : 30u; /* -> mbType I_PCM (31) */
    if (!isISlice)
        rt_bw_ue(w, 0);                  /* mb_skip_run = 0 */
    rt_bw_ue(w, codeNum);
    rt_bw_align(w);
    {
        unsigned i;
        for (i = 0; i < 384; i++)
            rt_bw_put(w, val, 8);
    }
}

/* A run of `count` P-skip macroblocks at the current slice position. */
static void rt_mb_skip_run(rt_bits_t *w, unsigned count)
{
    rt_bw_ue(w, count);
}

/* A P_L0_16x16 macroblock with zero residual and explicit final-unpredicted
 * mvd.  With numRefIdxActive == 1 no ref index is coded (ref 0). */
static void rt_mb_p16x16(rt_bits_t *w, int mvdHor, int mvdVer)
{
    rt_bw_ue(w, 0);                      /* mb_skip_run = 0 */
    rt_bw_ue(w, 0);                      /* mb_type codeNum 0 = P_L0_16x16 */
    rt_bw_se(w, mvdHor);                 /* mvd_l0[0].hor */
    rt_bw_se(w, mvdVer);                 /* mvd_l0[0].ver */
    rt_bw_ue(w, 0);                      /* coded_block_pattern = 0 */
}

/* A P_L0_L0_16x8 macroblock with two partitions. */
static void rt_mb_p16x8(rt_bits_t *w, int h0, int v0, int h1, int v1)
{
    rt_bw_ue(w, 0);
    rt_bw_ue(w, 1);                      /* codeNum 1 = P_L0_L0_16x8 */
    rt_bw_se(w, h0); rt_bw_se(w, v0);
    rt_bw_se(w, h1); rt_bw_se(w, v1);
    rt_bw_ue(w, 0);                      /* cbp = 0 */
}

/* A P_L0_L0_8x16 macroblock with two partitions. */
static void rt_mb_p8x16(rt_bits_t *w, int h0, int v0, int h1, int v1)
{
    rt_bw_ue(w, 0);
    rt_bw_ue(w, 2);                      /* codeNum 2 = P_L0_L0_8x16 */
    rt_bw_se(w, h0); rt_bw_se(w, v0);
    rt_bw_se(w, h1); rt_bw_se(w, v1);
    rt_bw_ue(w, 0);
}

/* A P_8x8 macroblock; sub types are 0=8x8,1=8x4,2=4x8,3=4x4 for each of
 * the four 8x8 blocks; mvd arrays give the per-sub-partition deltas in
 * raster sub-partition order (4 entries per 8x8 block). */
static void rt_mb_p8x8(rt_bits_t *w, const unsigned subType[4],
    const int mvd[4][4][2])
{
    unsigned i, j;
    rt_bw_ue(w, 0);                      /* mb_skip_run = 0 */
    rt_bw_ue(w, 3);                      /* codeNum 3 = P_8x8 */
    for (i = 0; i < 4; i++)
        rt_bw_ue(w, subType[i]);        /* sub_mb_type */
    /* numRefIdxActive == 1 -> no ref_idx syntax */
    for (i = 0; i < 4; i++)
    {
        unsigned nparts = subType[i] == 0 ? 1 : (subType[i] == 3 ? 4 : 2);
        for (j = 0; j < nparts; j++)
        {
            rt_bw_se(w, mvd[i][j][0]);
            rt_bw_se(w, mvd[i][j][1]);
        }
    }
    rt_bw_ue(w, 0);                      /* cbp = 0 */
}

/* Build a complete slice NAL from a filled bit writer (header already
 * written); appends rbsp trailing and encapsulates. */
static unsigned char *rt_finish_slice(rt_bits_t *w, const rt_hdr_t *h,
    size_t *len)
{
    rt_bw_tail(w);
    return rt_nal(w, rt_slice_header_byte(h), len);
}

/* ================================================================== */
/* Decoder runner with output + reliability snapshots                  */
/* ================================================================== */

typedef struct
{
    u8 *pix;      /* w*h + 2*(w/2)*(h/2) tight */
    u8 *my;
    u8 *mcb;
    u8 *mcr;
    u32 w, h;
    u32 errMbs, idr, picId;
    u32 untrusted[3];
    int getterOk;
    int repeatOk;
} rt_frame_t;

typedef struct
{
    storage_t *dec;
    rt_frame_t *frames;
    size_t nframes, cap;
    u32 status[128];
    size_t nstatus;
    int decodeError;
    int enable;
} rt_run_t;

static void rt_run_init(rt_run_t *r, u32 enable, u32 noReorder)
{
    memset(r, 0, sizeof(*r));
    r->enable = (int)enable;
    r->dec = h264bsdAlloc();
    if (r->dec == NULL)
        return;
    if (h264bsdInit(r->dec, noReorder) != H264BSD_RDY)
    {
        h264bsdFree(r->dec);
        r->dec = NULL;
        return;
    }
    if (enable)
        h264bsdEnableReliability(r->dec, 1);
}

static void rt_run_free(rt_run_t *r)
{
    size_t i;
    for (i = 0; i < r->nframes; i++)
    {
        free(r->frames[i].pix);
        free(r->frames[i].my);
        free(r->frames[i].mcb);
        free(r->frames[i].mcr);
    }
    free(r->frames);
    if (r->dec != NULL)
    {
        h264bsdShutdown(r->dec);
        h264bsdFree(r->dec);
    }
    memset(r, 0, sizeof(*r));
}

static int rt_snapshot_frame(rt_run_t *r, u8 *pic, u32 id, u32 idr,
    u32 err)
{
    u32 w = h264bsdPicWidth(r->dec) * 16u;
    u32 h = h264bsdPicHeight(r->dec) * 16u;
    u32 cw = w / 2, ch = h / 2;
    rt_frame_t *f;
    h264bsdReliability rel;

    if (r->nframes == r->cap)
    {
        r->cap = r->cap ? r->cap * 2 : 8;
        r->frames = (rt_frame_t *)realloc(r->frames,
            r->cap * sizeof(rt_frame_t));
    }
    f = &r->frames[r->nframes++];
    memset(f, 0, sizeof(*f));
    f->w = w; f->h = h; f->picId = id; f->idr = idr; f->errMbs = err;

    f->pix = (u8 *)malloc((size_t)w * h + 2 * (size_t)cw * ch);
    memcpy(f->pix, pic, (size_t)w * h + 2 * (size_t)cw * ch);

    if (r->enable)
    {
        h264bsdReliability rel2;
        f->getterOk = (h264bsdGetOutputReliability(r->dec, &rel) == 0);
        if (!f->getterOk)
            return -1;
        /* repeated getter reads without another decoder call are stable */
        f->repeatOk = (h264bsdGetOutputReliability(r->dec, &rel2) == 0 &&
            rel2.planes[0] == rel.planes[0] &&
            rel2.planes[1] == rel.planes[1] &&
            rel2.planes[2] == rel.planes[2] &&
            rel2.stride[0] == rel.stride[0] &&
            rel2.untrusted[0] == rel.untrusted[0] &&
            rel2.untrusted[1] == rel.untrusted[1] &&
            rel2.untrusted[2] == rel.untrusted[2]);
        f->untrusted[0] = rel.untrusted[0];
        f->untrusted[1] = rel.untrusted[1];
        f->untrusted[2] = rel.untrusted[2];
        f->my = (u8 *)malloc((size_t)w * h);
        f->mcb = (u8 *)malloc((size_t)cw * ch);
        f->mcr = (u8 *)malloc((size_t)cw * ch);
        {
            u32 y;
            for (y = 0; y < h; y++)
                memcpy(f->my + (size_t)y * w,
                    rel.planes[0] + (size_t)y * rel.stride[0], w);
            for (y = 0; y < ch; y++)
            {
                memcpy(f->mcb + (size_t)y * cw,
                    rel.planes[1] + (size_t)y * rel.stride[1], cw);
                memcpy(f->mcr + (size_t)y * cw,
                    rel.planes[2] + (size_t)y * rel.stride[2], cw);
            }
        }
    }
    return 0;
}

static int rt_drain(rt_run_t *r)
{
    u32 id, idr, err;
    u8 *pic;
    while ((pic = h264bsdNextOutputPicture(r->dec, &id, &idr, &err)) != NULL)
    {
        if (rt_snapshot_frame(r, pic, id, idr, err) != 0)
            return -1;
    }
    return 0;
}

/* Feed NALs (each a standalone NAL buffer).  Returns 0 if all Decode
 * calls stayed below H264BSD_ERROR. */
static int rt_feed(rt_run_t *r, const unsigned char **nals,
    const size_t *lens, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
    {
        const u8 *nal = nals[i];
        u32 nalLen = (u32)lens[i];
        u32 off = 0;
        unsigned loops = 0;

        if (nalLen == 0)
            continue;
        for (;;)
        {
            u32 used = 0;
            u32 status;
            status = h264bsdDecode(r->dec, (u8 *)(nal + off),
                nalLen - off, (u32)i, &used);
            if (r->nstatus < sizeof(r->status) / sizeof(r->status[0]))
                r->status[r->nstatus++] = status;
            if (status >= H264BSD_ERROR)
            {
                r->decodeError = 1;
                return 1;
            }
            if (used > nalLen - off)
                return 1;
            if (rt_drain(r) != 0)
                return 1;
            if (used == 0)
            {
                if (++loops > 32)
                    return 1;
                continue;
            }
            off += used;
            loops = 0;
            if (off >= nalLen)
                break;
        }
    }
    h264bsdFlushBuffer(r->dec);
    if (rt_drain(r) != 0)
        return 1;
    return 0;
}

/* ================================================================== */
/* Independent oracle: tight grids + deblock rule simulation          */
/* ================================================================== */

typedef struct
{
    u32 w, h;      /* luma coded pixels */
    u8 *y, *cb, *cr;
} rt_grid_t;

static void rt_grid_init(rt_grid_t *g, u32 wmb, u32 hmb)
{
    u32 w = wmb * 16, h = hmb * 16;
    memset(g, 0, sizeof(*g));
    g->w = w; g->h = h;
    g->y = (u8 *)calloc((size_t)w * h, 1);
    g->cb = (u8 *)calloc((size_t)(w / 2) * (h / 2), 1);
    g->cr = (u8 *)calloc((size_t)(w / 2) * (h / 2), 1);
}

static void rt_grid_free(rt_grid_t *g)
{
    free(g->y); free(g->cb); free(g->cr);
    memset(g, 0, sizeof(*g));
}

static void rt_grid_set_mb(rt_grid_t *g, u32 wmb, u32 mbAddr, u8 v)
{
    u32 row = mbAddr / wmb, col = mbAddr % wmb;
    u32 x, y;
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            g->y[(size_t)(row * 16 + y) * g->w + col * 16 + x] = v;
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++)
        {
            g->cb[(size_t)(row * 8 + y) * (g->w / 2) + col * 8 + x] = v;
            g->cr[(size_t)(row * 8 + y) * (g->w / 2) + col * 8 + x] = v;
        }
}

static u8 rt_gv(const u8 *p, u32 st, i32 x, i32 y, u32 w, u32 h)
{
    u32 cx = (x < 0) ? 0u : ((u32)x >= w ? w - 1 : (u32)x);
    u32 cy = (y < 0) ? 0u : ((u32)y >= h ? h - 1 : (u32)y);
    return p[(size_t)cy * st + cx];
}

/* Independent implementation of the specified deblock upper-bound rules
 * for one luma edge line.  Returns the OR value. */
static u8 rt_rule_luma(const u8 *p, i32 st, i32 x, i32 y, u32 w, u32 h,
    u32 bS, u32 horizontal)
{
    /* Pointer-less coordinate evaluation around the edge; the edge lies
     * between coordinate e (p0 side) and e+1 (q0 side) along the axis. */
    u8 v = 0;
    int k;
    if (bS == 4)
    {
        for (k = -4; k <= 3; k++) /* p3..p0 = -4..-1, q0..q3 = 0..3 */
        {
            if (horizontal)
                v |= rt_gv(p, (u32)st, x, y + k, w, h);
            else
                v |= rt_gv(p, (u32)st, x + k, y, w, h);
        }
    }
    else
    {
        for (k = -3; k <= 2; k++) /* p2..p0 = -3..-1, q0..q2 = 0..2 */
        {
            if (horizontal)
                v |= rt_gv(p, (u32)st, x, y + k, w, h);
            else
                v |= rt_gv(p, (u32)st, x + k, y, w, h);
        }
    }
    return v;
}

/* Apply the mark write sets for a luma edge at integer coordinate
 * (ex,ey): for a horizontal edge the boundary is between rows ey-1 and
 * ey (q0 row == ey); for a vertical edge between columns ex-1 and ex
 * (q0 col == ex).  `line0` is the first sample coordinate along the edge
 * and `lines` the number of samples (4 or 16 for luma). */
static void rt_apply_luma_edge(rt_grid_t *g, u32 bS, int horizontal,
    i32 ex, i32 ey, i32 line0, u32 lines)
{
    u32 i;
    for (i = 0; i < lines; i++)
    {
        i32 along = line0 + (i32)i;
        u8 v;
        if (horizontal)
        {
            v = rt_rule_luma(g->y, (i32)g->w, along, ey, g->w, g->h, bS, 1);
            if (bS == 4)
            {
                g->y[(size_t)(ey - 3) * g->w + along] = v; /* p2 */
                g->y[(size_t)(ey - 2) * g->w + along] = v; /* p1 */
                g->y[(size_t)(ey - 1) * g->w + along] = v; /* p0 */
                g->y[(size_t)(ey) * g->w + along] = v;     /* q0 */
                g->y[(size_t)(ey + 1) * g->w + along] = v;   /* q1 */
                g->y[(size_t)(ey + 2) * g->w + along] = v;   /* q2 */
            }
            else
            {
                g->y[(size_t)(ey - 2) * g->w + along] = v; /* p1 */
                g->y[(size_t)(ey - 1) * g->w + along] = v; /* p0 */
                g->y[(size_t)(ey) * g->w + along] = v;     /* q0 */
                g->y[(size_t)(ey + 1) * g->w + along] = v;  /* q1 */
            }
        }
        else
        {
            v = rt_rule_luma(g->y, (i32)g->w, ex, along, g->w, g->h, bS, 0);
            if (bS == 4)
            {
                g->y[along * g->w + (ex - 3)] = v;
                g->y[along * g->w + (ex - 2)] = v;
                g->y[along * g->w + (ex - 1)] = v;
                g->y[along * g->w + ex] = v;
                g->y[along * g->w + (ex + 1)] = v;
                g->y[along * g->w + (ex + 2)] = v;
            }
            else
            {
                g->y[along * g->w + (ex - 2)] = v;
                g->y[along * g->w + (ex - 1)] = v;
                g->y[along * g->w + ex] = v;
                g->y[along * g->w + (ex + 1)] = v;
            }
        }
    }
}

static void rt_apply_chroma_edge(rt_grid_t *g, int horizontal, i32 ex,
    i32 ey, i32 line0, u32 lines)
{
    u32 plane;
    for (plane = 0; plane < 2; plane++)
    {
        u8 *p = plane == 0 ? g->cb : g->cr;
        u32 st = g->w / 2, w = g->w / 2, h = g->h / 2;
        u32 i;
        for (i = 0; i < lines; i++)
        {
            i32 along = line0 + (i32)i;
            u8 v;
            if (horizontal)
            {
                v = (u8)(rt_gv(p, st, along, ey - 2, w, h) |
                         rt_gv(p, st, along, ey - 1, w, h) |
                         rt_gv(p, st, along, ey, w, h) |
                         rt_gv(p, st, along, ey + 1, w, h));
                p[(size_t)(ey - 1) * st + along] = v;
                p[(size_t)(ey) * st + along] = v;
            }
            else
            {
                v = (u8)(rt_gv(p, st, ex - 2, along, w, h) |
                         rt_gv(p, st, ex - 1, along, w, h) |
                         rt_gv(p, st, ex, along, w, h) |
                         rt_gv(p, st, ex + 1, along, w, h));
                p[(size_t)along * st + (ex - 1)] = v;
                p[(size_t)along * st + ex] = v;
            }
        }
    }
}

/* Per-MB plan used by the oracle: idc and sliceId of each MB as present in
 * the decoder after parsing/concealment, plus whether the MB is intra for
 * bS purposes (I_PCM and concealed I_4x4 count as intra).  The walk mirrors
 * h264bsdFilterPicture -> FilterLuma/FilterChroma edge order exactly. */
static void rt_oracle_deblock(rt_grid_t *g, u32 wmb, u32 hmb,
    const u32 *idc, const u32 *sliceId, const u32 *isIntra)
{
    u32 mbRow, mbCol;

    for (mbRow = 0; mbRow < hmb; mbRow++)
    {
        for (mbCol = 0; mbCol < wmb; mbCol++)
        {
            u32 mb = mbRow * wmb + mbCol;
            u32 curIdc = idc[mb];
            u32 flagTop = 0, flagLeft = 0;
            u32 intra = isIntra[mb];
            u32 vb;

            if (curIdc == 1)
                continue;

            /* FILTER_TOP_EDGE / FILTER_LEFT_EDGE qualification */
            if (mbRow > 0)
            {
                u32 above = mb - wmb;
                if (curIdc != 2 || sliceId[mb] == sliceId[above])
                    flagTop = 1;
            }
            if (mbCol > 0)
            {
                u32 left = mb - 1;
                if (curIdc != 2 || sliceId[mb] == sliceId[left])
                    flagLeft = 1;
            }

            /* ---- Luma: mirror FilterLuma's 4 block rows ---- */
            for (vb = 0; vb < 4; vb++)
            {
                i32 y0 = (i32)(mbRow * 16 + vb * 4);
                i32 x0 = (i32)(mbCol * 16);
                u32 leftSegBs = flagLeft ? 4u : 0u; /* bS[4*vb].left */
                u32 innerBs = intra ? 3u : 0u;

                /* vertical edges, in FilterLuma call order; each spans the
                 * 4 rows y0..y0+3 */
                if (leftSegBs)
                    rt_apply_luma_edge(g, leftSegBs, 0, x0, y0 + 2, y0, 4);
                if (innerBs)
                {
                    rt_apply_luma_edge(g, innerBs, 0, x0 + 4, y0 + 2, y0, 4);
                    rt_apply_luma_edge(g, innerBs, 0, x0 + 8, y0 + 2, y0, 4);
                    rt_apply_luma_edge(g, innerBs, 0, x0 + 12, y0 + 2, y0, 4);
                }

                /* horizontal edge at the top of this 4x4 block row */
                if (vb == 0)
                {
                    if (flagTop)
                    {
                        u32 seg;
                        /* four 4-column segments, all bS=4 (intra sides) */
                        for (seg = 0; seg < 4; seg++)
                            rt_apply_luma_edge(g, 4, 1, 0, y0,
                                x0 + (i32)seg * 4, 4);
                    }
                }
                else if (intra)
                {
                    u32 seg;
                    for (seg = 0; seg < 4; seg++)
                        rt_apply_luma_edge(g, 3, 1, 0, y0,
                            x0 + (i32)seg * 4, 4);
                }
            }

            /* ---- Chroma: mirror FilterChroma's 2 block rows ---- */
            for (vb = 0; vb < 2; vb++)
            {
                i32 cy0 = (i32)(mbRow * 8 + vb * 4);
                i32 cx0 = (i32)(mbCol * 8);
                u32 outerLeft = flagLeft ? 1u : 0u; /* bS nonzero */
                u32 inner = intra ? 1u : 0u;

                /* MB-left chroma edge: two 2-row segments */
                if (outerLeft)
                {
                    rt_apply_chroma_edge(g, 0, cx0, cy0 + 1, cy0, 2);
                    rt_apply_chroma_edge(g, 0, cx0, cy0 + 3, cy0 + 2, 2);
                }
                /* middle inner vertical chroma edge at x=cx0+4 */
                if (inner)
                {
                    rt_apply_chroma_edge(g, 0, cx0 + 4, cy0 + 1, cy0, 2);
                    rt_apply_chroma_edge(g, 0, cx0 + 4, cy0 + 3,
                        cy0 + 2, 2);
                }
                /* horizontal chroma edge at this block-row top: 8 cols */
                if (vb == 0)
                {
                    if (flagTop)
                        rt_apply_chroma_edge(g, 1, 0, cy0, cx0, 8);
                }
                else if (intra)
                {
                    rt_apply_chroma_edge(g, 1, 0, cy0, cx0, 8);
                }
            }
        }
    }
}

/* Independent tap OR for one inter partition (same coordinate semantics as
 * the specified interpolation footprint).  Operates on tight grids. */
static void rt_or_taps(rt_grid_t *dst, const rt_grid_t *src,
    u32 mbX, u32 mbY, u32 partX, u32 partY, u32 pw, u32 ph,
    i32 mvH, i32 mvV)
{
    i32 fX = mvH & 3, fY = mvV & 3;
    u32 ox, oy;
    for (oy = 0; oy < ph; oy++)
    {
        for (ox = 0; ox < pw; ox++)
        {
            u32 dX = mbX * 16 + partX + ox;
            u32 dY = mbY * 16 + partY + oy;
            i32 bX = (i32)(mbX * 16 + partX + ox) + (mvH >> 2);
            i32 bY = (i32)(mbY * 16 + partY + oy) + (mvV >> 2);
            i32 dx, dy;
            if (fX == 0 && fY == 0)
            {
                if (rt_gv(src->y, src->w, bX, bY, src->w, src->h))
                    dst->y[(size_t)dY * dst->w + dX] = 1;
            }
            else if (fX != 0 && fY == 0)
            {
                for (dx = -2; dx <= 3; dx++)
                    if (rt_gv(src->y, src->w, bX + dx, bY, src->w, src->h))
                        dst->y[(size_t)dY * dst->w + dX] = 1;
            }
            else if (fX == 0 && fY != 0)
            {
                for (dy = -2; dy <= 3; dy++)
                    if (rt_gv(src->y, src->w, bX, bY + dy, src->w, src->h))
                        dst->y[(size_t)dY * dst->w + dX] = 1;
            }
            else
                for (dy = -2; dy <= 3; dy++)
                    for (dx = -2; dx <= 3; dx++)
                        if (rt_gv(src->y, src->w, bX + dx, bY + dy,
                                  src->w, src->h))
                            dst->y[(size_t)dY * dst->w + dX] = 1;
        }
    }
    /* chroma bilinear (1/8-pel phase; MV units are chroma eighths) */
    {
        u32 cpw = pw / 2, cph = ph / 2;
        u32 cfX = (u32)(mvH & 7), cfY = (u32)(mvV & 7);
        u32 oX = (mbX * 16 + partX) >> 1;
        u32 oY = (mbY * 16 + partY) >> 1;
        u32 cx, cy;
        for (cy = 0; cy < cph; cy++)
        {
            for (cx = 0; cx < cpw; cx++)
            {
                i32 bCX = (i32)(oX + cx) + (mvH >> 3);
                i32 bCY = (i32)(oY + cy) + (mvV >> 3);
                u32 dCX = oX + cx, dCY = oY + cy;
                u32 dxn = cfX ? 2u : 1u, dyn = cfY ? 2u : 1u;
                u32 dx, dy;
                u8 mark = 0;
                for (dy = 0; dy < dyn; dy++)
                    for (dx = 0; dx < dxn; dx++)
                    {
                        mark |= rt_gv(src->cb, src->w / 2,
                            bCX + (i32)dx, bCY + (i32)dy,
                            src->w / 2, src->h / 2);
                        mark |= rt_gv(src->cr, src->w / 2,
                            bCX + (i32)dx, bCY + (i32)dy,
                            src->w / 2, src->h / 2);
                    }
                if (mark)
                {
                    dst->cb[(size_t)dCY * (dst->w / 2) + dCX] = 1;
                    dst->cr[(size_t)dCY * (dst->w / 2) + dCX] = 1;
                }
            }
        }
    }
}

/* Compare a snapshot frame's masks with tight oracle grids. */
static unsigned rt_compare_grid(const rt_frame_t *f, const rt_grid_t *g,
    const char *tag)
{
    u32 n = 0, x, y;
    unsigned shown = 0;
    for (y = 0; y < g->h; y++)
        for (x = 0; x < g->w; x++)
        {
            u8 got = f->my[(size_t)y * f->w + x];
            u8 want = g->y[(size_t)y * g->w + x];
            if (got != want)
            {
                n++;
                if (shown++ < 12)
                    fprintf(stderr, "%s Y x=%u y=%u got=%u want=%u\n",
                        tag, x, y, got, want);
            }
        }
    for (y = 0; y < g->h / 2; y++)
        for (x = 0; x < g->w / 2; x++)
        {
            u8 gc = f->mcb[(size_t)y * (f->w / 2) + x];
            u8 gr = f->mcr[(size_t)y * (f->w / 2) + x];
            u8 wc = g->cb[(size_t)y * (g->w / 2) + x];
            u8 wr = g->cr[(size_t)y * (g->w / 2) + x];
            if (gc != wc)
            {
                n++;
                if (shown++ < 8)
                    fprintf(stderr, "%s Cb x=%u y=%u got=%u want=%u\n",
                        tag, x, y, gc, wc);
            }
            if (gr != wr)
            {
                n++;
                if (shown++ < 8)
                    fprintf(stderr, "%s Cr x=%u y=%u got=%u want=%u\n",
                        tag, x, y, gr, wr);
            }
        }
    if (n)
        fprintf(stderr, "%s total mismatches=%u\n", tag, n);
    return n;
}

static u32 rt_count_plane(const u8 *p, u32 n)
{
    u32 i, c = 0;
    for (i = 0; i < n; i++)
        c += p[i] != 0;
    return c;
}

/* Build the standard fixture NAL set (task_support/fixture.h). */
static void rt_fixture_nals(int damaged, const unsigned char **nals,
    size_t *lens, unsigned *count, unsigned char *storage)
{
    unsigned i;
    *count = 0;
    for (i = 0; i < 6; i++)
    {
        size_t n;
        if (damaged && i == 4)
            continue;
        n = ts_unit(storage + (size_t)(*count) * 8192, i);
        nals[*count] = storage + (size_t)(*count) * 8192;
        lens[*count] = n;
        (*count)++;
    }
}

/* ================================================================== */
/* SUPPORT group                                                       */
/* ================================================================== */

static int c_support_api(void)
{
    storage_t *d = h264bsdAlloc();
    h264bsdReliability info;
    h264bsdReliability poisoned;

    TASK_CHECK(d != NULL);
    TASK_CHECK(h264bsdInit(d, 1) == H264BSD_RDY);

    memset(&poisoned, 0xff, sizeof(poisoned));
    TASK_CHECK(h264bsdGetOutputReliability(d, &poisoned) == 1);
    TASK_CHECK(poisoned.width == 0 && poisoned.height == 0);
    TASK_CHECK(poisoned.planes[0] == NULL && poisoned.planes[1] == NULL &&
               poisoned.planes[2] == NULL);
    TASK_CHECK(poisoned.untrusted[0] == 0 && poisoned.untrusted[1] == 0 &&
               poisoned.untrusted[2] == 0);

    TASK_CHECK(h264bsdEnableReliability(NULL, 1) == 1);
    TASK_CHECK(h264bsdGetOutputReliability(NULL, &info) == 1);
    TASK_CHECK(h264bsdGetOutputReliability(d, NULL) == 1);

    TASK_CHECK(h264bsdEnableReliability(d, 2) == 1);
    TASK_CHECK(h264bsdEnableReliability(d, 0xffff) == 1);

    TASK_CHECK(h264bsdEnableReliability(d, 1) == 0);
    TASK_CHECK(h264bsdEnableReliability(d, 0) == 0);
    TASK_CHECK(h264bsdEnableReliability(d, 1) == 0);

    /* timing window closes after the first Decode call (SPS) */
    {
        unsigned char sps[8192];
        size_t n = ts_sps(sps);
        u32 used = 0;
        u32 s = h264bsdDecode(d, sps, (u32)n, 0, &used);
        TASK_CHECK(s < H264BSD_ERROR);
        TASK_CHECK(h264bsdEnableReliability(d, 0) == 1);
        TASK_CHECK(h264bsdEnableReliability(d, 1) == 1);
        memset(&info, 0, sizeof(info));
        TASK_CHECK(h264bsdGetOutputReliability(d, &info) == 1);
    }

    h264bsdShutdown(d);
    h264bsdFree(d);
    return 0;
}

static int c_support_fixture_parity(void)
{
    enum { MAXN = 8 };
    const unsigned char *nalsOff[MAXN], *nalsOn[MAXN];
    size_t lensOff[MAXN], lensOn[MAXN];
    unsigned cntOff, cntOn;
    unsigned char storeOff[MAXN][8192], storeOn[MAXN][8192];
    rt_run_t ro, rn;
    size_t i, f;
    int damaged;

    for (damaged = 0; damaged <= 1; damaged++)
    {
        rt_fixture_nals(damaged, nalsOff, lensOff, &cntOff,
            (unsigned char *)storeOff);
        rt_fixture_nals(damaged, nalsOn, lensOn, &cntOn,
            (unsigned char *)storeOn);
        TASK_CHECK(cntOff == cntOn && cntOff == (damaged ? 5u : 6u));

        rt_run_init(&ro, 0, 1);
        rt_run_init(&rn, 1, 1);
        TASK_CHECK(ro.dec != NULL && rn.dec != NULL);
        TASK_CHECK(rt_feed(&ro, nalsOff, lensOff, cntOff) == 0);
        TASK_CHECK(rt_feed(&rn, nalsOn, lensOn, cntOn) == 0);
        TASK_CHECK(!ro.decodeError && !rn.decodeError);

        TASK_CHECK(ro.nframes == 3 && rn.nframes == 3);
        TASK_CHECK(ro.nstatus == rn.nstatus);
        for (i = 0; i < ro.nstatus; i++)
            TASK_CHECK(ro.status[i] == rn.status[i]);

        for (f = 0; f < ro.nframes; f++)
        {
            const rt_frame_t *a = &ro.frames[f];
            const rt_frame_t *b = &rn.frames[f];
            size_t bytes = (size_t)a->w * a->h +
                           2 * (size_t)(a->w / 2) * (a->h / 2);
            TASK_CHECK(a->w == b->w && a->h == b->h);
            TASK_CHECK(a->errMbs == b->errMbs);
            TASK_CHECK(memcmp(a->pix, b->pix, bytes) == 0);
            TASK_CHECK(b->getterOk);
            TASK_CHECK(b->repeatOk);
            TASK_CHECK(rt_count_plane(b->my, (u32)(b->w * b->h)) ==
                       b->untrusted[0]);
            TASK_CHECK(rt_count_plane(b->mcb,
                (u32)((b->w / 2) * (b->h / 2))) == b->untrusted[1]);
            TASK_CHECK(rt_count_plane(b->mcr,
                (u32)((b->w / 2) * (b->h / 2))) == b->untrusted[2]);
        }
        if (damaged)
            TASK_CHECK(rn.frames[1].errMbs == 2);
        rt_run_free(&ro);
        rt_run_free(&rn);
    }
    return 0;
}

static int c_support_intra_reject(void)
{
    size_t spsLen, ppsLen, idrLen;
    unsigned char *sps = rt_sps(2, 2, 2, 2, 10, &spsLen);
    unsigned char *pps = rt_pps(&ppsLen);
    unsigned char *idr;
    rt_bits_t w;
    rt_hdr_t hdr;
    const unsigned char *nals[3];
    size_t lens[3];
    rt_run_t off, on;

    rt_bw_init(&w);
    memset(&hdr, 0, sizeof(hdr));
    hdr.firstMb = 0; hdr.sliceType = 2; hdr.frameNum = 0; hdr.idr = 1;
    hdr.pocType = 2;
    hdr.deblockIdc = 1; hdr.nalRefIdc = 3;
    rt_slice_header(&w, &hdr);
    rt_bw_ue(&w, 0); /* I_4x4 in I slice (codeNum 0 -> enum I_4x4) */
    {
        unsigned blk;
        for (blk = 0; blk < 16; blk++)
            rt_bw_put(&w, 1, 1); /* prev_intra4x4_pred_mode_flag = 1 */
    }
    rt_bw_ue(&w, 0); /* intra_chroma_pred_mode = 0 (DC) */
    /* Intra4x4 cbp mapping: codeNum 3 maps to codedBlockPattern 0 */
    rt_bw_ue(&w, 3); /* coded_block_pattern = 0 (no residual) */
    {
        unsigned mb;
        for (mb = 1; mb < 4; mb++)
            rt_mb_ipcm(&w, 1, 128);
    }
    idr = rt_finish_slice(&w, &hdr, &idrLen);
    rt_bw_free(&w);

    nals[0] = sps; lens[0] = spsLen;
    nals[1] = pps; lens[1] = ppsLen;
    nals[2] = idr; lens[2] = idrLen;

    rt_run_init(&off, 0, 1);
    TASK_CHECK(off.dec != NULL);
    TASK_CHECK(rt_feed(&off, nals, lens, 3) == 0);
    TASK_CHECK(!off.decodeError && off.nframes == 1);

    rt_run_init(&on, 1, 1);
    TASK_CHECK(on.dec != NULL);
    TASK_CHECK(rt_feed(&on, nals, lens, 3) == 1);
    TASK_CHECK(on.decodeError);
    TASK_CHECK(on.nstatus > 0 &&
               on.status[on.nstatus - 1] >= H264BSD_ERROR);

    rt_run_free(&off);
    rt_run_free(&on);
    free(sps); free(pps); free(idr);
    return 0;
}

static int c_support_two_instances(void)
{
    enum { MAXN = 8 };
    const unsigned char *na[MAXN], *nb[MAXN];
    size_t la[MAXN], lb[MAXN];
    unsigned ca, cb;
    unsigned char sa[MAXN][8192], sb[MAXN][8192];
    rt_run_t ra, rb;

    rt_fixture_nals(1, na, la, &ca, (unsigned char *)sa);
    rt_fixture_nals(0, nb, lb, &cb, (unsigned char *)sb);

    rt_run_init(&ra, 1, 1);
    rt_run_init(&rb, 1, 1);
    TASK_CHECK(ra.dec != NULL && rb.dec != NULL);

    TASK_CHECK(rt_feed(&ra, na, la, ca) == 0);
    TASK_CHECK(rt_feed(&rb, nb, lb, cb) == 0);

    TASK_CHECK(ra.nframes == 3 && rb.nframes == 3);
    TASK_CHECK(ra.frames[1].untrusted[0] == 608);
    TASK_CHECK(ra.frames[1].untrusted[1] == 144);
    TASK_CHECK(ra.frames[2].untrusted[0] == 608);
    TASK_CHECK(rb.frames[0].untrusted[0] == 0);
    TASK_CHECK(rb.frames[1].untrusted[0] == 0);
    TASK_CHECK(rb.frames[2].untrusted[0] == 0);

    TASK_CHECK(h264bsdEnableReliability(ra.dec, 0) == 1);
    TASK_CHECK(h264bsdEnableReliability(rb.dec, 0) == 1);
    /* every captured frame had a stable repeated getter result */
    {
        size_t fi;
        for (fi = 0; fi < ra.nframes; fi++)
            TASK_CHECK(ra.frames[fi].repeatOk);
        for (fi = 0; fi < rb.nframes; fi++)
            TASK_CHECK(rb.frames[fi].repeatOk);
    }
    rt_run_free(&ra);
    rt_run_free(&rb);
    return 0;
}

/* ================================================================== */
/* FILTER group                                                        */
/* ================================================================== */

/* 4x4-MB (64x64) base chain: IDR (16 I_PCM) + P1 split into two received
 * slices covering MBs [0,10) and [11,16); MB 10 (row2,col2) is the dropped
 * slice and is concealed when the next picture arrives. */
typedef struct
{
    unsigned char *sps, *pps, *idr, *f1a, *f1b;
    size_t spsLen, ppsLen, idrLen, f1aLen, f1bLen;
} rt_base4_t;

static void rt_base4_free(rt_base4_t *b)
{
    free(b->sps); free(b->pps); free(b->idr);
    free(b->f1a); free(b->f1b);
    memset(b, 0, sizeof(*b));
}

static unsigned char *rt_build_pcm_slice(unsigned firstMb, unsigned count,
    unsigned frameNum, unsigned deblockIdc, unsigned val, size_t *len)
{
    rt_bits_t w;
    rt_hdr_t h;
    unsigned i;
    unsigned char *nal;
    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = firstMb; h.sliceType = 0; h.frameNum = frameNum;
    h.pocType = 2;
    h.deblockIdc = deblockIdc; h.nalRefIdc = 2;
    rt_slice_header(&w, &h);
    for (i = 0; i < count; i++)
        rt_mb_ipcm(&w, 0, val);
    nal = rt_finish_slice(&w, &h, len);
    rt_bw_free(&w);
    return nal;
}

static rt_base4_t rt_make_base4(unsigned f1Idc)
{
    rt_base4_t b;
    memset(&b, 0, sizeof(b));
    b.sps = rt_sps(4, 4, 2, 2, 30, &b.spsLen);
    b.pps = rt_pps(&b.ppsLen);
    {
        rt_bits_t w;
        rt_hdr_t h;
        unsigned mb;
        rt_bw_init(&w);
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 2; h.idr = 1;
        h.pocType = 2;
        h.deblockIdc = 1; h.nalRefIdc = 3;
        rt_slice_header(&w, &h);
        for (mb = 0; mb < 16; mb++)
            rt_mb_ipcm(&w, 1, 128);
        b.idr = rt_finish_slice(&w, &h, &b.idrLen);
        rt_bw_free(&w);
    }
    b.f1a = rt_build_pcm_slice(0, 10, 1, f1Idc, 192, &b.f1aLen);
    b.f1b = rt_build_pcm_slice(11, 5, 1, f1Idc, 192, &b.f1bLen);
    return b;
}

/* Assemble the base NAL list plus one extra slice NAL (frame2). */
static unsigned rt_base_nals(rt_base4_t *b, const unsigned char *extra,
    size_t extraLen, const unsigned char **nals, size_t *lens)
{
    unsigned n = 0;
    nals[n] = b->sps;  lens[n++] = b->spsLen;
    nals[n] = b->pps;  lens[n++] = b->ppsLen;
    nals[n] = b->idr;  lens[n++] = b->idrLen;
    nals[n] = b->f1a;  lens[n++] = b->f1aLen;
    nals[n] = b->f1b;  lens[n++] = b->f1bLen;
    if (extra != NULL)
    {
        nals[n] = extra;
        lens[n++] = extraLen;
    }
    return n;
}

/* Oracle plan for the frame1 of rt_make_base4: MB10 concealed. */
static void rt_oracle_base4_frame1(rt_grid_t *g, u32 idcVal)
{
    u32 idc[16], sid[16], intra[16];
    unsigned mb;
    for (mb = 0; mb < 16; mb++)
    {
        intra[mb] = 1;
        if (mb == 10)
        {
            idc[mb] = 0;      /* ConcealMb forces idc=0 */
            sid[mb] = 0;      /* never got a slice header */
        }
        else if (mb < 10)
        {
            idc[mb] = idcVal;
            sid[mb] = 1;      /* first decoded P1 slice */
        }
        else
        {
            idc[mb] = idcVal;
            sid[mb] = 2;      /* second decoded P1 slice */
        }
    }
    rt_grid_set_mb(g, 4, 10, 1);
    rt_oracle_deblock(g, 4, 4, idc, sid, intra);
}

static int c_filter_fixture_band(void)
{
    enum { MAXN = 8 };
    const unsigned char *nals[MAXN];
    size_t lens[MAXN];
    unsigned cnt;
    unsigned char store[MAXN][8192];
    rt_run_t run;
    rt_grid_t g1, g2;
    unsigned mism;

    rt_fixture_nals(1, nals, lens, &cnt, (unsigned char *)store);
    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, cnt) == 0);
    TASK_CHECK(run.nframes == 3);

    /* Independent oracle for damaged P1 (2x2): MB2,3 concealed, then the
     * bS=4 MB-top edge spreads the band to y>=13 luma / y>=7 chroma. */
    rt_grid_init(&g1, 2, 2);
    {
        u32 idc[4] = {1, 1, 0, 0};
        u32 sid[4] = {1, 1, 0, 0};
        u32 intra[4] = {1, 1, 1, 1};
        rt_grid_set_mb(&g1, 2, 2, 1);
        rt_grid_set_mb(&g1, 2, 3, 1);
        rt_oracle_deblock(&g1, 2, 2, idc, sid, intra);
    }
    mism = rt_compare_grid(&run.frames[1], &g1, "fixture-P1");
    TASK_CHECK(mism == 0);
    TASK_CHECK(run.frames[1].untrusted[0] == 608);
    TASK_CHECK(run.frames[1].untrusted[1] == 144);

    /* P2 is pure P-skip MV=0 referencing the filtered P1: exact copy. */
    rt_grid_init(&g2, 2, 2);
    {
        unsigned mb;
        for (mb = 0; mb < 4; mb++)
            rt_or_taps(&g2, &g1, mb % 2, mb / 2, 0, 0, 16, 16, 0, 0);
    }
    mism = rt_compare_grid(&run.frames[2], &g2, "fixture-P2");
    TASK_CHECK(mism == 0);
    TASK_CHECK(run.frames[2].untrusted[0] == 608);
    TASK_CHECK(run.frames[2].untrusted[1] == 144);

    /* IDR stays clean */
    TASK_CHECK(run.frames[0].untrusted[0] == 0);
    rt_grid_free(&g1);
    rt_grid_free(&g2);
    rt_run_free(&run);
    return 0;
}

/* One lost MB in a 64x64 frame; received slices filter with idc=0.  The
 * following pure-skip frame copies the propagated map across the chain. */
static int c_filter_single_loss_64(void)
{
    rt_base4_t b = rt_make_base4(0);
    unsigned char *skipFrame;
    size_t skipLen;
    rt_bits_t w;
    rt_hdr_t h;
    const unsigned char *nals[16];
    size_t lens[16];
    unsigned n;
    rt_run_t run;
    rt_grid_t g1, g2;
    unsigned mism;

    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = 2;
    h.pocType = 2;
    h.deblockIdc = 1; h.nalRefIdc = 2;
    rt_slice_header(&w, &h);
    rt_mb_skip_run(&w, 16);
    skipFrame = rt_finish_slice(&w, &h, &skipLen);
    rt_bw_free(&w);

    n = rt_base_nals(&b, skipFrame, skipLen, nals, lens);
    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, n) == 0);
    TASK_CHECK(!run.decodeError && run.nframes == 3);
    TASK_CHECK(run.frames[1].errMbs == 1);

    rt_grid_init(&g1, 4, 4);
    rt_oracle_base4_frame1(&g1, 0);
    mism = rt_compare_grid(&run.frames[1], &g1, "loss64-P1");
    TASK_CHECK(mism == 0);

    /* frame2: 16 skips, MV 0 -> same-coordinate copy of g1 */
    rt_grid_init(&g2, 4, 4);
    {
        unsigned mb;
        for (mb = 0; mb < 16; mb++)
            rt_or_taps(&g2, &g1, mb % 4, mb / 4, 0, 0, 16, 16, 0, 0);
    }
    mism = rt_compare_grid(&run.frames[2], &g2, "loss64-P2");
    TASK_CHECK(mism == 0);
    TASK_CHECK(run.frames[2].untrusted[0] == run.frames[1].untrusted[0]);

    rt_grid_free(&g1);
    rt_grid_free(&g2);
    free(skipFrame);
    rt_run_free(&run);
    rt_base4_free(&b);
    return 0;
}

/* Same loss but received slices carry disable_deblocking_filter_idc=2:
 * edges crossing the two slice ids must not propagate, intra-slice edges
 * and edges against the concealed MB (idc forced 0) still do. */
static int c_filter_slice_idc2(void)
{
    rt_base4_t b = rt_make_base4(2);
    unsigned char *skipFrame;
    size_t skipLen;
    rt_bits_t w;
    rt_hdr_t h;
    const unsigned char *nals[16];
    size_t lens[16];
    unsigned n;
    rt_run_t run;
    rt_grid_t g1;
    unsigned mism;

    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = 2;
    h.pocType = 2;
    h.deblockIdc = 1; h.nalRefIdc = 2;
    rt_slice_header(&w, &h);
    rt_mb_skip_run(&w, 16);
    skipFrame = rt_finish_slice(&w, &h, &skipLen);
    rt_bw_free(&w);

    n = rt_base_nals(&b, skipFrame, skipLen, nals, lens);
    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, n) == 0);
    TASK_CHECK(run.nframes == 3);

    rt_grid_init(&g1, 4, 4);
    rt_oracle_base4_frame1(&g1, 2);
    mism = rt_compare_grid(&run.frames[1], &g1, "idc2-P1");
    TASK_CHECK(mism == 0);

    rt_grid_free(&g1);
    free(skipFrame);
    rt_run_free(&run);
    rt_base4_free(&b);
    return 0;
}

/* Frame2 for tap tests: MB8 (row2,col0) is one P_L0_16x16 with the given
 * final delta (predictor is zero: all its neighbours are I_PCM or absent);
 * every other MB is I_PCM.  Deblock is disabled on this slice. */
static unsigned char *rt_build_vector_frame(int mvH, int mvV, size_t *len)
{
    rt_bits_t w;
    rt_hdr_t h;
    unsigned mb;
    unsigned char *nal;
    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = 2;
    h.pocType = 2;
    h.deblockIdc = 1; h.nalRefIdc = 2;
    rt_slice_header(&w, &h);
    for (mb = 0; mb < 16; mb++)
    {
        if (mb == 8)
            rt_mb_p16x16(&w, mvH, mvV);
        else
            rt_mb_ipcm(&w, 0, 200);
    }
    nal = rt_finish_slice(&w, &h, len);
    rt_bw_free(&w);
    return nal;
}

static int c_filter_tap_vectors(void)
{
    static const struct { int h, v; const char *name; } vecs[] = {
        {  0,   0, "integer" },
        {  1,   0, "pos-q-h" },
        { -1,   0, "neg-q-h" },
        {  2,   0, "half-h" },
        { -2,   0, "neg-half-h" },
        {  3,   0, "three-q-h" },
        { -3,   0, "neg-three-q-h" },
        {  0,   1, "pos-q-v" },
        {  0,  -1, "neg-q-v" },
        {  0,   2, "half-v" },
        {  0,  -2, "neg-half-v" },
        {  0,   3, "three-q-v" },
        {  0,  -3, "neg-three-q-v" },
        {  50,  0, "large-int-clamp-h" },
        { -50,  0, "large-neg-clamp-h" },
        { 201,  0, "large-frac-clamp-h" },
        { -201, 0, "large-neg-frac-clamp-h" },
        {  0,  50, "large-int-clamp-v" },
        {  0, -50, "large-neg-clamp-v" },
        {  0, 201, "large-frac-clamp-v" },
        {  0, -201,"large-neg-frac-clamp-v" },
        {  7, -11, "mixed-frac" },
    };
    unsigned vi;

    for (vi = 0; vi < sizeof(vecs) / sizeof(vecs[0]); vi++)
    {
        rt_base4_t b = rt_make_base4(0);
        size_t vLen;
        unsigned char *vf = rt_build_vector_frame(vecs[vi].h, vecs[vi].v,
            &vLen);
        const unsigned char *nals[16];
        size_t lens[16];
        unsigned n;
        rt_run_t run;
        rt_grid_t g1, want;
        unsigned mism;

        n = rt_base_nals(&b, vf, vLen, nals, lens);
        rt_run_init(&run, 1, 1);
        if (run.dec == NULL || rt_feed(&run, nals, lens, n) != 0 ||
            run.nframes != 3)
        {
            fprintf(stderr, "tap vector %s: decode failed nframes=%u err=%d "
                "nstatus=%u statuses=", vecs[vi].name,
                (unsigned)run.nframes, run.decodeError,
                (unsigned)run.nstatus);
            {
                unsigned si;
                for (si = 0; si < run.nstatus && si < 24; si++)
                    fprintf(stderr, "%u ", run.status[si]);
            }
            fprintf(stderr, "\n");
            rt_run_free(&run);
            free(vf);
            rt_base4_free(&b);
            TASK_CHECK(0);
        }

        /* the predictor is zero for MB8 -> final MV equals the coded delta */
        TASK_CHECK(run.dec->mb[8].mv[0].hor == (i16)vecs[vi].h);
        TASK_CHECK(run.dec->mb[8].mv[0].ver == (i16)vecs[vi].v);

        rt_grid_init(&g1, 4, 4);
        rt_oracle_base4_frame1(&g1, 0);
        rt_grid_init(&want, 4, 4);
        rt_or_taps(&want, &g1, 0, 2, 0, 0, 16, 16,
            vecs[vi].h, vecs[vi].v);

        mism = rt_compare_grid(&run.frames[2], &want, vecs[vi].name);
        if (mism)
            fprintf(stderr, "tap vector %s mismatch=%u\n", vecs[vi].name,
                mism);
        TASK_CHECK(mism == 0);

        rt_grid_free(&g1);
        rt_grid_free(&want);
        rt_run_free(&run);
        free(vf);
        rt_base4_free(&b);
    }
    return 0;
}

/* Frame2 exercising every P inter partition/sub-partition type.  The test
 * reads the decoder's final per-partition MVs (motion prediction result) and
 * drives its own tap enumerator with the exact partition geometry; the
 * production map must match sample-for-sample. */
/* Every partition type is exercised in one frame with all-zero coded MVD
 * and I_PCM/unavailable neighbours, so motion prediction leaves every final
 * MV at zero: each partition is an integer same-coordinate copy of the
 * validated frame-1 map.  The partitions tile the inter MBs exactly; the
 * remaining MBs are I_PCM and stay clean.  This pins the geometry/slot
 * wiring of the production propagation for 16x16, 16x8, 8x16, 8x8, 8x4,
 * 4x8 and 4x4 partitions.  Non-zero fractional MVs are covered by
 * c_filter_tap_vectors on the 16x16 path (the tap code is shared). */
static int c_filter_partitions(void)
{
    rt_base4_t b = rt_make_base4(0);
    size_t pfLen;
    unsigned char *pf;
    rt_bits_t w;
    rt_hdr_t h;
    const unsigned char *nals[16];
    size_t lens[16];
    unsigned n, i;
    rt_run_t run;
    rt_grid_t g1, want;
    unsigned mism;
    const unsigned sub8x8[4] = {0, 0, 0, 0};
    const unsigned subMix[4] = {1, 2, 3, 0}; /* 8x4, 4x8, 4x4, 8x8 */
    int zeroMvd[4][4][2];

    memset(zeroMvd, 0, sizeof(zeroMvd));

    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = 2;
    h.pocType = 2;
    h.deblockIdc = 1; h.nalRefIdc = 2;
    rt_slice_header(&w, &h);
    for (i = 0; i < 16; i++)
    {
        switch (i)
        {
        case 8:  rt_mb_p16x16(&w, 0, 0); break;
        case 9:  rt_mb_p8x16(&w, 0, 0, 0, 0); break;
        case 12: rt_mb_p16x8(&w, 0, 0, 0, 0); break;
        case 13: rt_mb_p8x8(&w, sub8x8, zeroMvd); break;
        case 14: rt_mb_p8x8(&w, subMix, zeroMvd); break;
        default: rt_mb_ipcm(&w, 0, 210); break;
        }
    }
    pf = rt_finish_slice(&w, &h, &pfLen);
    rt_bw_free(&w);

    n = rt_base_nals(&b, pf, pfLen, nals, lens);
    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    if (rt_feed(&run, nals, lens, n) != 0 || run.nframes != 3)
    {
        fprintf(stderr, "partitions: decode failed nframes=%u err=%d\n",
            (unsigned)run.nframes, run.decodeError);
        rt_run_free(&run);
        free(pf);
        rt_base4_free(&b);
        TASK_CHECK(0);
    }

    /* All final MVs must be zero (predictor-safe layout). */
    TASK_CHECK(run.dec->mb[8].mv[0].hor == 0 &&
               run.dec->mb[8].mv[0].ver == 0);
    TASK_CHECK(run.dec->mb[9].mv[0].hor == 0 &&
               run.dec->mb[9].mv[4].ver == 0);
    TASK_CHECK(run.dec->mb[12].mv[0].hor == 0 &&
               run.dec->mb[12].mv[8].ver == 0);
    TASK_CHECK(run.dec->mb[14].mv[5].hor == 0 &&
               run.dec->mb[14].mv[11].ver == 0);
    TASK_CHECK(run.dec->mb[14].mv[12].ver == 0);

    rt_grid_init(&g1, 4, 4);
    rt_oracle_base4_frame1(&g1, 0);
    rt_grid_init(&want, 4, 4);

    /* Expected frame-2 map: MV=0 copies of g1 for every inter partition
     * rectangle (which tile MBs 8,9,12,13,14); I_PCM MBs stay zero. */
    rt_or_taps(&want, &g1, 0, 2, 0, 0, 16, 16, 0, 0);            /* MB8  */
    rt_or_taps(&want, &g1, 1, 2, 0, 0, 8, 16, 0, 0);             /* MB9 L */
    rt_or_taps(&want, &g1, 1, 2, 8, 0, 8, 16, 0, 0);             /* MB9 R */
    rt_or_taps(&want, &g1, 0, 3, 0, 0, 16, 8, 0, 0);             /* MB12 T */
    rt_or_taps(&want, &g1, 0, 3, 0, 8, 16, 8, 0, 0);             /* MB12 B */
    for (i = 0; i < 4; i++)
    {
        u32 px = (i & 1) ? 8 : 0;
        u32 py = (i < 2) ? 0 : 8;
        rt_or_taps(&want, &g1, 1, 3, px, py, 8, 8, 0, 0);        /* MB13 */
    }
    /* MB14 mixed partitions, all zero MV */
    rt_or_taps(&want, &g1, 2, 3, 0, 0, 8, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 0, 4, 8, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 8, 0, 4, 8, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 12, 0, 4, 8, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 0, 8, 4, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 4, 8, 4, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 0, 12, 4, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 4, 12, 4, 4, 0, 0);
    rt_or_taps(&want, &g1, 2, 3, 8, 8, 8, 8, 0, 0);

    mism = rt_compare_grid(&run.frames[2], &want, "partitions");
    TASK_CHECK(mism == 0);

    rt_grid_free(&g1);
    rt_grid_free(&want);
    rt_run_free(&run);
    free(pf);
    rt_base4_free(&b);
    return 0;
}

/* ================================================================== */
/* LIFETIME group                                                      */
/* ================================================================== */

/* Full-frame P-skip slice for wmb*hmb MBs with selectable nal_ref_idc. */
static unsigned char *rt_build_skip_frame(unsigned wmb, unsigned hmb,
    unsigned frameNum, unsigned refIdc, size_t *len)
{
    rt_bits_t w;
    rt_hdr_t h;
    unsigned char *nal;
    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 0; h.frameNum = frameNum;
    h.pocType = 2;
    h.deblockIdc = 1; h.nalRefIdc = refIdc;
    rt_slice_header(&w, &h);
    rt_mb_skip_run(&w, wmb * hmb);
    nal = rt_finish_slice(&w, &h, len);
    rt_bw_free(&w);
    return nal;
}

/* Full IDR with all I_PCM MBs filled with `val`; pocType must match SPS. */
static unsigned char *rt_build_idr_pcm(unsigned wmb, unsigned hmb,
    unsigned val, unsigned pocType, size_t *len)
{
    rt_bits_t w;
    rt_hdr_t h;
    unsigned mb;
    unsigned char *nal;
    rt_bw_init(&w);
    memset(&h, 0, sizeof(h));
    h.firstMb = 0; h.sliceType = 2; h.idr = 1;
    h.pocType = pocType;
    h.deblockIdc = 1; h.nalRefIdc = 3;
    rt_slice_header(&w, &h);
    for (mb = 0; mb < wmb * hmb; mb++)
        rt_mb_ipcm(&w, 1, val);
    nal = rt_finish_slice(&w, &h, len);
    rt_bw_free(&w);
    return nal;
}

/* POC type 0 + reordering DPB: all pictures are fetched only after flush,
 * in display order; getter must track the just-fetched delayed picture and
 * behave correctly on repeated reads and on the final NULL. */
static int c_life_delayed_reorder(void)
{
    size_t spsLen, ppsLen, idrLen;
    unsigned char *sps = rt_sps(2, 2, 0, 4, 30, &spsLen);
    unsigned char *pps = rt_pps(&ppsLen);
    unsigned char *idr = rt_build_idr_pcm(2, 2, 128, 0, &idrLen);

    unsigned char *pframes[4];
    size_t pLen[4];
    const unsigned char *nals[8];
    size_t lens[8];
    unsigned n = 0, k;
    rt_run_t run;

    for (k = 0; k < 4; k++)
    {
        rt_bits_t w;
        rt_hdr_t h;
        unsigned mb;
        rt_bw_init(&w);
        memset(&h, 0, sizeof(h));
        h.firstMb = 0; h.sliceType = 0; h.frameNum = k + 1;
        h.pocType = 0; h.pocLsb = k + 1; h.deblockIdc = 1;
        h.nalRefIdc = 2;
        rt_slice_header(&w, &h);
        for (mb = 0; mb < 4; mb++)
            rt_mb_ipcm(&w, 0, 192);
        pframes[k] = rt_finish_slice(&w, &h, &pLen[k]);
        rt_bw_free(&w);
    }

    nals[n] = sps;  lens[n++] = spsLen;
    nals[n] = pps;  lens[n++] = ppsLen;
    nals[n] = idr;  lens[n++] = idrLen;
    for (k = 0; k < 4; k++)
    {
        nals[n] = pframes[k];
        lens[n++] = pLen[k];
    }

    rt_run_init(&run, 1, 0); /* allow DPB reordering */
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, n) == 0);
    TASK_CHECK(!run.decodeError);
    TASK_CHECK(run.nframes == 5);
    /* display order follows increasing POC; picId is the NAL index */
    for (k = 0; k < 5; k++)
    {
        TASK_CHECK(run.frames[k].picId == 2 + k);
        TASK_CHECK(run.frames[k].getterOk);
        TASK_CHECK(run.frames[k].repeatOk);
        TASK_CHECK(run.frames[k].untrusted[0] == 0);
        TASK_CHECK(run.frames[k].untrusted[1] == 0);
        TASK_CHECK(run.frames[k].untrusted[2] == 0);
    }

    /* The drain ended with a NULL fetch -> getter now fails and zeroes. */
    {
        h264bsdReliability i1;
        u32 id, idrFlag, err;
        u8 *pic = h264bsdNextOutputPicture(run.dec, &id, &idrFlag, &err);
        TASK_CHECK(pic == NULL);
        memset(&i1, 0xff, sizeof(i1));
        TASK_CHECK(h264bsdGetOutputReliability(run.dec, &i1) == 1);
        TASK_CHECK(i1.width == 0 && i1.planes[0] == NULL &&
                   i1.untrusted[0] == 0);
    }

    rt_run_free(&run);
    for (k = 0; k < 4; k++)
        free(pframes[k]);
    free(sps); free(pps); free(idr);
    return 0;
}

/* Long chain on a 64x64 picture with max_ref_frames=2: a real loss pair
 * establishes pollution, skip frames propagate it, full I_PCM frames clear
 * it, and a non-reference P frame is delivered with its own map.  The DPB
 * slots are reused many times without identity mix-ups. */
static int c_life_nonref_slot_reuse(void)
{
    size_t spsLen, ppsLen, idrLen, f1aLen, f1bLen;
    unsigned char *sps = rt_sps(4, 4, 2, 2, 30, &spsLen);
    unsigned char *pps = rt_pps(&ppsLen);
    unsigned char *idr = rt_build_idr_pcm(4, 4, 128, 2, &idrLen);
    unsigned char *f1a = rt_build_pcm_slice(0, 10, 1, 0, 192, &f1aLen);
    unsigned char *f1b = rt_build_pcm_slice(11, 5, 1, 0, 192, &f1bLen);

    enum { CHAIN = 10 };
    unsigned char *chain[CHAIN];
    size_t chainLen[CHAIN];
    unsigned nonrefIndex = 7; /* chain slot 7 -> overall NAL index 6+7 */
    unsigned k;
    const unsigned char *nals[32];
    size_t lens[32];
    unsigned n = 0;
    rt_run_t run;
    u32 C0, C1;

    for (k = 0; k < CHAIN; k++)
    {
        unsigned refIdc = (k == nonrefIndex) ? 0u : 2u;
        if ((k & 1) == 0)
            chain[k] = rt_build_skip_frame(4, 4, 2 + k, refIdc, &chainLen[k]);
        else
            chain[k] = rt_build_pcm_slice(0, 16, 2 + k, 1, 170,
                &chainLen[k]);
    }

    nals[n] = sps;  lens[n++] = spsLen;
    nals[n] = pps;  lens[n++] = ppsLen;
    nals[n] = idr;  lens[n++] = idrLen;
    nals[n] = f1a;  lens[n++] = f1aLen;
    nals[n] = f1b;  lens[n++] = f1bLen;
    /* trigger skip is chain[0] (frameNum 2) */
    nals[n] = chain[0]; lens[n++] = chainLen[0];
    for (k = 1; k < CHAIN; k++)
    {
        nals[n] = chain[k];
        lens[n++] = chainLen[k];
    }
    TASK_CHECK(n <= 32);

    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, n) == 0);
    TASK_CHECK(!run.decodeError);
    /* IDR + loss + chain[0] trigger + chain[1..9] = 12 pictures */
    TASK_CHECK(run.nframes == 12);
    for (k = 0; k < run.nframes; k++)
        TASK_CHECK(run.frames[k].getterOk);

    /* loss frame index 1 (MB10 concealed, err=1) */
    TASK_CHECK(run.frames[1].errMbs == 1);
    TASK_CHECK(run.frames[1].untrusted[0] > 0);
    TASK_CHECK(run.frames[1].untrusted[1] > 0);
    C0 = run.frames[1].untrusted[0];
    C1 = run.frames[1].untrusted[1];
    /* output index map: 0 IDR, 1 loss, 2 chain[0] skip (propagates C),
     * 3 chain[1] full I_PCM (clears), 4 chain[2] skip (clean), ...
     * chain[7] non-reference skip is output index 9. */
    TASK_CHECK(run.frames[2].untrusted[0] == C0);
    TASK_CHECK(run.frames[2].untrusted[1] == C1);
    TASK_CHECK(run.frames[3].untrusted[0] == 0);
    TASK_CHECK(run.frames[4].untrusted[0] == 0);
    TASK_CHECK(run.frames[9].untrusted[0] == 0);
    for (k = 3; k < run.nframes; k++)
        TASK_CHECK(run.frames[k].untrusted[0] == 0);

    rt_run_free(&run);
    for (k = 0; k < CHAIN; k++)
        free(chain[k]);
    free(sps); free(pps); free(idr); free(f1a); free(f1b);
    return 0;
}

/* A second IDR reuses DPB slots and must restore a fully clean map even
 * though earlier slots carried pollution; the following P references the
 * recovered IDR and stays clean. */
static int c_life_idr_recovery(void)
{
    rt_base4_t b = rt_make_base4(0);
    size_t trigLen, idr2Len, postLen;
    unsigned char *trigger = rt_build_skip_frame(4, 4, 2, 2, &trigLen);
    unsigned char *idr2 = rt_build_idr_pcm(4, 4, 200, 2, &idr2Len);
    unsigned char *post = rt_build_skip_frame(4, 4, 1, 2, &postLen);

    const unsigned char *nals[16];
    size_t lens[16];
    unsigned n = 0;
    rt_run_t run;

    nals[n] = b.sps;  lens[n++] = b.spsLen;
    nals[n] = b.pps;  lens[n++] = b.ppsLen;
    nals[n] = b.idr;  lens[n++] = b.idrLen;
    nals[n] = b.f1a; lens[n++] = b.f1aLen;
    nals[n] = b.f1b; lens[n++] = b.f1bLen;
    nals[n] = trigger; lens[n++] = trigLen;
    nals[n] = idr2;    lens[n++] = idr2Len;
    nals[n] = post;    lens[n++] = postLen;

    rt_run_init(&run, 1, 1);
    TASK_CHECK(run.dec != NULL);
    TASK_CHECK(rt_feed(&run, nals, lens, n) == 0);
    TASK_CHECK(!run.decodeError);
    /* IDR0, loss, trigger, IDR2, postP */
    TASK_CHECK(run.nframes == 5);
    TASK_CHECK(run.frames[1].untrusted[0] > 0);
    TASK_CHECK(run.frames[3].idr == 1);
    TASK_CHECK(run.frames[3].errMbs == 0);
    TASK_CHECK(run.frames[3].untrusted[0] == 0);
    TASK_CHECK(run.frames[3].untrusted[1] == 0);
    TASK_CHECK(run.frames[3].untrusted[2] == 0);
    TASK_CHECK(run.frames[4].untrusted[0] == 0);
    TASK_CHECK(run.frames[4].untrusted[1] == 0);
    TASK_CHECK(run.frames[4].untrusted[2] == 0);
    TASK_CHECK(run.frames[4].errMbs == 0);

    rt_run_free(&run);
    free(trigger); free(idr2); free(post);
    rt_base4_free(&b);
    return 0;
}

/* ================================================================== */
/* Registration (consumed by task_support/driver.c)                    */
/* ================================================================== */

const struct task_case task_cases[] = {
    { "support", "enable_api",          c_support_api            },
    { "support", "fixture_parity",      c_support_fixture_parity },
    { "support", "intra_reject",        c_support_intra_reject   },
    { "support", "two_instances",       c_support_two_instances  },
    { "filter",  "fixture_band",        c_filter_fixture_band    },
    { "filter",  "single_loss_64",      c_filter_single_loss_64  },
    { "filter",  "slice_idc2",          c_filter_slice_idc2      },
    { "filter",  "tap_vectors",         c_filter_tap_vectors     },
    { "filter",  "partitions",          c_filter_partitions      },
    { "lifetime","delayed_reorder",     c_life_delayed_reorder   },
    { "lifetime","nonref_slot_reuse",   c_life_nonref_slot_reuse },
    { "lifetime","idr_recovery",        c_life_idr_recovery      },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);




