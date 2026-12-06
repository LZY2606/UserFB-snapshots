/*
 * xll_fixture.c - Synthetic legal XLL frame generator and production path
 * runner for the independent reconstruction contract.
 *
 * The bit writer emits the exact on-wire bit order of the XLL common header,
 * channel-set sub-header, NAVI table and per-segment band blocks.  CRC16 is
 * computed with the same CRC-16/CCITT-FALSE-style register used by the
 * parser checks.  Generated frames are decoded only through xll_parse() and
 * the existing xll_filter_band_data()/xll_assemble_msbs_lsbs() entry points.
 */
#include "tests/xll_fixture.h"

#include "libdcadec/common.h"

#include <stdio.h>

#define XLL_FX_BLOCK_CAP     2048
#define XLL_FX_SUBH_CAP       512
#define XLL_FX_NAVI_CAP       128

/* ------------------------------------------------------------------ */
/* Minimal MSB-first C bit writer                                      */
/* ------------------------------------------------------------------ */

struct xll_bw {
    uint8_t *p;
    size_t cap;
    size_t pos; /* bit position */
};

static void bw_init(struct xll_bw *w, uint8_t *p, size_t cap)
{
    w->p = p;
    w->cap = cap;
    w->pos = 0;
}

static void bw_put(struct xll_bw *w, uint32_t value, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        unsigned bit = (value >> (n - 1 - i)) & 1u;
        size_t byte = w->pos >> 3;
        unsigned off = (unsigned)(w->pos & 7);
        assert(byte < w->cap);
        w->p[byte] |= (uint8_t)(bit << (7 - off));
        w->pos++;
    }
}

static void bw_put1(struct xll_bw *w, int bit)
{
    bw_put(w, (uint32_t)(bit & 1), 1);
}

static void bw_align_byte(struct xll_bw *w)
{
    while (w->pos & 7)
        bw_put1(w, 0);
}

static void bw_append_bits(struct xll_bw *w, const uint8_t *src, size_t nbits)
{
    for (size_t i = 0; i < nbits; i++) {
        unsigned bit = (src[i >> 3] >> (7 - (i & 7))) & 1u;
        bw_put1(w, (int)bit);
    }
}

/* CRC16 with init 0xffff / poly 0x1021, bitwise MSB-first.  Appending the
 * returned register big-endian makes the parser's CRC over data+CRC read 0. */
static uint16_t fx_crc16_range(const uint8_t *p, size_t first, size_t last)
{
    unsigned crc = 0xffffu;
    for (size_t i = first; i < last; i++) {
        for (int b = 7; b >= 0; b--) {
            unsigned top = crc >> 15;
            unsigned bit = (p[i] >> b) & 1u;
            crc = ((crc << 1) & 0xffffu) ^ ((bit ^ top) ? 0x1021u : 0u);
        }
    }
    return (uint16_t)crc;
}

/* ------------------------------------------------------------------ */
/* Entropy encoding (mirrors bits_get_signed_linear / Rice decoding)  */
/* ------------------------------------------------------------------ */

static void put_width_field(struct xll_bw *w, const struct xll_fx_set *set,
                            int part_b, int nabits)
{
    int width = part_b ? set->b_width : set->a_width;
    if (set->code == XLL_FX_LINEAR) {
        /* Parser: raw field r; actual linear bits = r ? r+1 : 0. */
        unsigned raw = width > 0 ? (unsigned)(width - 1) : 0u;
        bw_put(w, raw, (unsigned)nabits);
    } else {
        /* Rice parameter k is stored verbatim. */
        bw_put(w, (uint32_t)width, (unsigned)nabits);
    }
}

static void put_residual(struct xll_bw *w, int code, int width, int value)
{
    if (code == XLL_FX_LINEAR) {
        if (width <= 0)
            return; /* n == 0: the decoder writes zeros */
        bw_put(w, xllm_zigzag_encode(value), (unsigned)width);
        return;
    }

    /* Signed Rice: zigzag then unsigned Rice (q zero bits, 1, k remainder). */
    unsigned u = xllm_zigzag_encode(value);
    int k = width < 0 ? 0 : width;
    if (k > 31)
        k = 31;
    unsigned rem_mask = k ? ((1u << k) - 1u) : 0u;
    unsigned q = u >> k;
    unsigned r = u & rem_mask;
    bw_put(w, 0, q);
    bw_put1(w, 1);
    if (k)
        bw_put(w, r, (unsigned)k);
}

/* Encode all residuals of one segment.  `pg' is the parameter block that
 * defines the per-set widths and the part-A split: the segment's own block
 * for seg0/fresh seg1, or seg0's block when seg1 reuses it. */
static void encode_segment_residuals(const struct xllm_spec *s,
                                    const struct xllm_frame *mf, int seg,
                                    const struct xll_fx_seg *pg,
                                    int reused_layout, struct xll_bw *w)
{
    int N = s->nch;
    int S = s->seg_samples;
    int common = pg->common;
    int highest = 0;
    for (int i = 0; i < N; i++)
        if (s->adapt_order[i] > highest)
            highest = s->adapt_order[i];

    for (int i = 0; i < N; i++) {
        int part_a_count;
        const struct xll_fx_set *sa;
        const struct xll_fx_set *sb;

        if (seg == 0) {
            if (common) {
                part_a_count = highest;
                sa = sb = &pg->set[0];
            } else {
                part_a_count = s->adapt_order[i];
                sa = sb = &pg->set[i];
            }
        } else if (reused_layout) {
            /* seg1 with reuse: the parser keeps seg0's part-A counts. */
            if (common) {
                part_a_count = highest;
                sa = sb = &pg->set[0];
            } else {
                part_a_count = s->adapt_order[i];
                sa = sb = &pg->set[i];
            }
        } else {
            /* Fresh seg1 block forces nsamples_part_a = 0. */
            part_a_count = 0;
            sb = common ? &pg->set[0] : &pg->set[i];
            sa = sb;
        }

        for (int j = 0; j < S; j++) {
            int n = seg * S + j;
            if (j < part_a_count)
                put_residual(w, sa->code, sa->a_width, mf->resid[i][n]);
            else
                put_residual(w, sb->code, sb->b_width, mf->resid[i][n]);
        }
    }
}

static void encode_segment_msb(const struct xllm_spec *s,
                               const struct xllm_frame *mf,
                               const struct xll_fx_plan *plan,
                               int seg, struct xll_bw *w)
{
    int N = s->nch;
    int nabits = s->pcm_bits > 16 ? 5 : 4;
    const struct xll_fx_seg *sg = &plan->seg[seg];

    if (seg > 0 && sg->reuse) {
        bw_put1(w, 1); /* reuse flag: skip the parameter block */
        encode_segment_residuals(s, mf, seg, &plan->seg[0], 1, w);
        return;
    }

    if (seg > 0)
        bw_put1(w, 0); /* reuse flag: fresh parameter block follows */

    int common = sg->common;
    bw_put1(w, common ? 1 : 0);
    int nparamsets = common ? 1 : N;

    /* Rice flags (hybrid-Rice flag is always written 0). */
    for (int p = 0; p < nparamsets; p++) {
        bw_put1(w, sg->set[p].code == XLL_FX_RICE);
        if (!common && sg->set[p].code == XLL_FX_RICE)
            bw_put1(w, 0);
    }

    /* Coding parameter widths, per parameter set. */
    for (int p = 0; p < nparamsets; p++) {
        if (seg == 0)
            put_width_field(w, &sg->set[p], 0, nabits); /* part A */
        put_width_field(w, &sg->set[p], 1, nabits);     /* part B */
    }

    encode_segment_residuals(s, mf, seg, sg, 0, w);
}

/* Build one segment block = MSB bitstream at the front + byte-aligned LSB
 * section of lsb_section_size bytes at the end. */
static int build_segment_block(const struct xllm_spec *s,
                               const struct xllm_frame *mf,
                               const struct xll_fx_plan *plan,
                               int seg, uint8_t *block, size_t cap,
                               size_t *block_len, int *lsb_section_size)
{
    uint8_t msb[XLL_FX_BLOCK_CAP];
    memset(msb, 0, sizeof(msb));
    struct xll_bw wm;
    bw_init(&wm, msb, sizeof(msb));
    encode_segment_msb(s, mf, plan, seg, &wm);

    size_t msb_bytes = (wm.pos + 7) / 8;
    if (msb_bytes > sizeof(msb))
        return -10;

    int S = s->seg_samples;
    size_t lsb_bits = 0;
    for (int ch = 0; ch < s->nch; ch++) {
        int L = s->lsb_l[ch]; /* LSB channels are packed in original-plane order */
        if (L > 0)
            lsb_bits += (size_t)S * (unsigned)L;
    }
    size_t lsb_size = (lsb_bits + 7) / 8;
    size_t total = msb_bytes + lsb_size;
    if (total > cap)
        return -11;

    memset(block, 0, total);
    memcpy(block, msb, msb_bytes);

    if (lsb_size) {
        struct xll_bw wl;
        bw_init(&wl, block + msb_bytes, lsb_size);
        for (int ch = 0; ch < s->nch; ch++) {
            int L = s->lsb_l[ch];
            if (!L)
                continue;
            uint32_t mask = (1u << L) - 1u;
            for (int j = 0; j < S; j++) {
                int n = seg * S + j;
                bw_put(&wl, (uint32_t)mf->lsb[ch][n] & mask, (unsigned)L);
            }
        }
        if (wl.pos > lsb_size * 8)
            return -12;
    }

    *block_len = total;
    *lsb_section_size = (int)lsb_size;
    return 0;
}

/* Channel-set sub-header.  The 10-bit header size is emitted after measuring
 * the body, so the declared length exactly covers fields + zero reserve +
 * the two CRC bytes. */
static int build_subheader(const struct xllm_spec *s,
                           const struct xll_fx_plan *plan,
                           int lsb_section_size, uint8_t *out, size_t cap,
                           size_t *out_len)
{
    uint8_t body[XLL_FX_SUBH_CAP];
    memset(body, 0, sizeof(body));
    struct xll_bw w;
    bw_init(&w, body, sizeof(body));

    int N = s->nch;
    int ch_nbits = N <= 2 ? 1 : 2; /* ch_nbits[N-1]: N=2->1, N=3/4->2 */
    int nabits = s->pcm_bits > 16 ? 5 : 4;

    bw_put(&w, (uint32_t)(N - 1), 4);                 /* nchannels */
    bw_put(&w, (uint32_t)((1u << N) - 1u), (unsigned)N); /* residual_encode */
    bw_put(&w, (uint32_t)(s->pcm_bits - 1), 5);        /* pcm_bit_res */
    bw_put(&w, (uint32_t)(s->pcm_bits - 1), 5);        /* storage_bit_res */
    bw_put(&w, 12, 4);                                 /* 48000 Hz index */
    bw_put(&w, 0, 2);                                  /* interpolate */
    bw_put(&w, 0, 2);                                  /* replace_set_index */
    bw_put1(&w, 0);                                    /* no speaker map coeffs */

    /* One frequency band (48 kHz). */
    bw_put1(&w, s->decor_enabled ? 1 : 0);
    if (s->decor_enabled && N > 1) {
        for (int i = 0; i < N; i++)
            bw_put(&w, (uint32_t)s->orig_order[i], (unsigned)ch_nbits);
        for (int p = 0; p < N / 2; p++) {
            int c = s->decor_coeff[p];
            if (c != 0) {
                bw_put1(&w, 1);
                bw_put(&w, xllm_zigzag_encode(c), 7);
            } else {
                bw_put1(&w, 0);
            }
        }
    }

    for (int i = 0; i < N; i++)
        bw_put(&w, (uint32_t)s->adapt_order[i], 4);
    for (int i = 0; i < N; i++) {
        if (s->adapt_order[i] == 0)
            bw_put(&w, (uint32_t)s->fixed_order[i], 2);
    }
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < s->adapt_order[i]; j++)
            bw_put(&w, xllm_zigzag_encode(s->refl_idx[i][j]), 8);
    }

    /* Band-0 LSB section descriptor (present because common scalable_lsbs=1). */
    bw_put(&w, (uint32_t)lsb_section_size, (unsigned)plan->sn_bits);
    for (int i = 0; i < N; i++)
        bw_put(&w, (uint32_t)s->lsb_l[i], 4);
    for (int i = 0; i < N; i++)
        bw_put(&w, (uint32_t)s->lsb_adj[i], 4);
    (void)nabits;

    size_t body_bits = w.pos;
    size_t field_bits = 10 + body_bits;             /* + header_size field */
    size_t sh_len = (field_bits + 7) / 8 + 2;       /* + CRC16 */
    if (sh_len > cap)
        return -20;

    memset(out, 0, sh_len);
    struct xll_bw wo;
    bw_init(&wo, out, sh_len);
    bw_put(&wo, (uint32_t)(sh_len - 1), 10);
    bw_append_bits(&wo, body, body_bits);
    while (wo.pos < (sh_len - 2) * 8)
        bw_put1(&wo, 0);
    uint16_t crc = fx_crc16_range(out, 0, sh_len - 2);
    bw_put(&wo, crc, 16);
    assert(wo.pos == sh_len * 8);
    *out_len = sh_len;
    return 0;
}

static int build_navi(const struct xll_fx_plan *plan, const size_t block_len[2],
                      uint8_t *out, size_t cap, size_t *out_len)
{
    memset(out, 0, cap);
    struct xll_bw w;
    bw_init(&w, out, cap);
    for (int seg = 0; seg < 2; seg++)
        bw_put(&w, (uint32_t)(block_len[seg] - 1), (unsigned)plan->sn_bits);
    bw_align_byte(&w);
    size_t data_bytes = w.pos / 8;
    uint16_t crc = fx_crc16_range(out, 0, data_bytes);
    bw_put(&w, crc, 16);
    *out_len = data_bytes + 2;
    if (*out_len > cap)
        return -30;
    return 0;
}

int xll_fx_build_frame(const struct xllm_spec *spec,
                       const struct xll_fx_plan *plan,
                       uint8_t *out, size_t cap, size_t *out_size)
{
    if (!spec || !plan || !out || !out_size)
        return -1;
    if (spec->nseg != 2 || plan->sn_bits < 8 || plan->sn_bits > 24 ||
        plan->fn_bits < 8 || plan->fn_bits > 24)
        return -2;

    struct xllm_frame mf;
    int mrc = xllm_build(spec, &mf);
    if (mrc != 0)
        return -100 - mrc;

    uint8_t block0[XLL_FX_BLOCK_CAP];
    uint8_t block1[XLL_FX_BLOCK_CAP];
    size_t blen[2] = {0, 0};
    int lsb_size0 = 0, lsb_size1 = 0;

    int rc = build_segment_block(spec, &mf, plan, 0, block0, sizeof(block0),
                                 &blen[0], &lsb_size0);
    if (rc)
        return rc;
    rc = build_segment_block(spec, &mf, plan, 1, block1, sizeof(block1),
                             &blen[1], &lsb_size1);
    if (rc)
        return rc;
    if (lsb_size0 != lsb_size1)
        return -3; /* lsb_section_size is shared by all segments */

    uint8_t subh[XLL_FX_SUBH_CAP];
    size_t sh_len = 0;
    rc = build_subheader(spec, plan, lsb_size0, subh, sizeof(subh), &sh_len);
    if (rc)
        return rc;

    uint8_t navi[XLL_FX_NAVI_CAP];
    size_t nav_len = 0;
    rc = build_navi(plan, blen, navi, sizeof(navi), &nav_len);
    if (rc)
        return rc;

    size_t total = XLL_FX_HEADER_BYTES + sh_len + nav_len + blen[0] + blen[1];
    if (total > cap)
        return -4;

    memset(out, 0, cap);

    /* Common header (fixed 20 bytes, CRC in its last two bytes). */
    struct xll_bw wh;
    bw_init(&wh, out, XLL_FX_HEADER_BYTES);
    bw_put(&wh, SYNC_WORD_XLL, 32);
    bw_put(&wh, 0, 4);                          /* stream version field -> 1 */
    bw_put(&wh, XLL_FX_HEADER_BYTES - 1, 8);   /* header_size */
    bw_put(&wh, (uint32_t)(plan->fn_bits - 1), 5);
    bw_put(&wh, (uint32_t)(total - 1), (unsigned)plan->fn_bits);
    bw_put(&wh, 0, 4);                          /* one channel set */
    bw_put(&wh, (uint32_t)__builtin_ctz((unsigned)spec->nseg), 4);
    bw_put(&wh, (uint32_t)__builtin_ctz((unsigned)spec->seg_samples), 4);
    bw_put(&wh, (uint32_t)(plan->sn_bits - 1), 5);
    bw_put(&wh, 0, 2);                          /* no in-band CRC */
    bw_put1(&wh, 1);                            /* scalable LSBs present */
    bw_put(&wh, 1, 5);                          /* ch_mask_nbits-1 -> 2 */
    bw_put(&wh, (uint32_t)spec->fixed_lsb_width, 4);
    while (wh.pos < (XLL_FX_HEADER_BYTES - 2) * 8)
        bw_put1(&wh, 0);
    uint16_t hcrc = fx_crc16_range(out, 4, XLL_FX_HEADER_BYTES - 2);
    bw_put(&wh, hcrc, 16);
    assert(wh.pos == XLL_FX_HEADER_BYTES * 8);

    size_t off = XLL_FX_HEADER_BYTES;
    memcpy(out + off, subh, sh_len);
    off += sh_len;
    memcpy(out + off, navi, nav_len);
    off += nav_len;
    memcpy(out + off, block0, blen[0]);
    off += blen[0];
    memcpy(out + off, block1, blen[1]);
    off += blen[1];
    assert(off == total);

    *out_size = total;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Instance lifecycle and production path execution                    */
/* ------------------------------------------------------------------ */

int xll_fx_instance_create(struct xll_fx_instance **out)
{
    if (!out)
        return -1;
    struct xll_fx_instance *inst = calloc(1, sizeof(*inst));
    if (!inst)
        return -2;

    inst->ctx = dcadec_context_create(DCADEC_FLAG_STRICT);
    if (!inst->ctx) {
        free(inst);
        return -3;
    }
    inst->xll = ta_zalloc_size(inst->ctx, sizeof(*inst->xll));
    if (!inst->xll) {
        dcadec_context_destroy(inst->ctx);
        free(inst);
        return -4;
    }
    inst->xll->ctx = inst->ctx;
    inst->xll->flags = DCADEC_FLAG_STRICT;
    *out = inst;
    return 0;
}

void xll_fx_instance_destroy(struct xll_fx_instance *inst)
{
    if (!inst)
        return;
    dcadec_context_destroy(inst->ctx); /* frees the TA-allocated xll too */
    free(inst);
}

int xll_fx_execute(struct xll_fx_instance *inst, uint8_t *data, size_t size)
{
    if (!inst || !inst->xll || !data || size == 0)
        return -1;

    struct exss_asset asset;
    memset(&asset, 0, sizeof(asset));
    asset.xll_size = (int)size;

    struct xll_fx_result *r = &inst->res;
    memset(r, 0, sizeof(*r));
    r->build_size = (int)size;

    int ret = xll_parse(inst->xll, data, &asset);
    r->parse_ret = ret;
    r->parse_crc_ok = (ret == 0);
    if (ret != 0)
        return ret;

    struct xll_decoder *x = inst->xll;
    r->nfailedsegs = x->nfailedsegs;
    r->nframesamples = x->nframesamples;
    r->nchsets = x->nchsets;

    if (x->nchsets < 1 || !x->chset)
        return -2;
    struct xll_chset *chs = &x->chset[0];
    struct xll_band *b = &chs->bands[0];
    int N = chs->nchannels;
    int NS = x->nframesamples;
    if (N < 1 || N > XLLM_MAX_CH || NS < 1 || NS > XLLM_MAX_SAMPLES)
        return -3;

    r->nchannels = N;
    r->freq = chs->freq;
    r->seg_common = chs->seg_common;
    r->fixed_lsb_width = x->fixed_lsb_width;
    r->lsb_section_size = b->lsb_section_size;

    for (int i = 0; i < N; i++) {
        r->rice_flag[i] = chs->rice_code_flag[i];
        r->bitalloc_part_a[i] = chs->bitalloc_part_a[i];
        r->bitalloc_part_b[i] = chs->bitalloc_part_b[i];
        r->nsamples_part_a[i] = chs->nsamples_part_a[i];
        r->adapt_order[i] = b->adapt_pred_order[i];
        r->fixed_order[i] = b->fixed_pred_order[i];
        r->orig_order[i] = b->orig_order[i];
        r->nscalablelsbs[i] = b->nscalablelsbs[i];
        r->bit_width_adjust[i] = b->bit_width_adjust[i];
        for (int j = 0; j < XLLM_MAX_ORDER; j++)
            r->adapt_rc[i][j] = b->adapt_refl_coeff[i][j];
    }
    for (int p = 0; p < N / 2; p++)
        r->decor_coeff[p] = b->decor_coeff[p];

    /* Snapshot unpacked residuals/LSB and canonical pointer layout BEFORE
     * the filter permutes MSB pointers. */
    for (int i = 0; i < N; i++) {
        r->parse_msb_ptr[i] = b->msb_sample_buffer[i];
        r->parse_lsb_ptr[i] = b->lsb_sample_buffer[i];
        memcpy(r->resid[i], b->msb_sample_buffer[i], (size_t)NS * sizeof(int));
        if (b->lsb_sample_buffer[i])
            memcpy(r->lsb[i], b->lsb_sample_buffer[i], (size_t)NS * sizeof(int));
        /*
         * The MSB allocation strides by NS+XLL_DECI_HISTORY, so the 8 slots
         * after plane i's valid samples are inside the allocation only for
         * canonical slots i < N-1 (they are the history prefix of slot i+1).
         * For the last slot there is no in-allocation post guard; the
         * guarded direct-filter cases cover post-buffer sentinels there.
         */
        if (i + 1 < N) {
            for (int g = 0; g < 8; g++)
                r->tail_before[i][g] = b->msb_sample_buffer[i][NS + g];
        } else {
            for (int g = 0; g < 8; g++)
                r->tail_before[i][g] = XLL_FX_TAIL_SKIP;
        }

        int *canonical = chs->sample_buffer1 + XLL_DECI_HISTORY +
                         i * (NS + XLL_DECI_HISTORY);
        r->msb_ptr_canonical[i] = (b->msb_sample_buffer[i] == canonical);
    }

    /* Existing production order. */
    xll_filter_band_data(chs, XLL_BAND_0);

    for (int i = 0; i < N; i++) {
        r->postfilter_msb_ptr[i] = b->msb_sample_buffer[i];
        r->out_ptr[i] = chs->out_sample_buffer[i];
        memcpy(r->msb_plane[i], b->msb_sample_buffer[i],
               (size_t)NS * sizeof(int));
    }

    xll_assemble_msbs_lsbs(chs, XLL_BAND_0);

    for (int i = 0; i < N; i++) {
        memcpy(r->pcm[i], chs->out_sample_buffer[i],
               (size_t)NS * sizeof(int));
        if (i + 1 < N) {
            for (int g = 0; g < 8; g++)
                r->tail_after[i][g] = r->parse_msb_ptr[i][NS + g];
        } else {
            for (int g = 0; g < 8; g++)
                r->tail_after[i][g] = XLL_FX_TAIL_SKIP;
        }
    }

    return 0;
}

int xll_fx_run(struct xll_fx_instance *inst,
               const struct xllm_spec *spec,
               const struct xll_fx_plan *plan)
{
    if (!inst)
        return -1;
    size_t size = 0;
    int rc = xll_fx_build_frame(spec, plan, (uint8_t *)inst->words,
                                sizeof(inst->words), &size);
    if (rc != 0)
        return rc;
    return xll_fx_execute(inst, (uint8_t *)inst->words, size);
}
