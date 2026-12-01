/*
 * Bitstream fixture: a self-contained C bit writer that emits a normal,
 * single-channel-set, 48 kHz, single-band XLL frame whose common header,
 * channel-set sub-header, NAVI table and band-data segments all close with
 * real lengths and CRC16 values.
 *
 * Only plain linear or Rice residual coding is emitted: no hybrid Rice, no
 * core residual, no hierarchical downmix, no PBR and no second frequency band.
 */

#include "xll_model.h"

#include <stdio.h>
#include <string.h>

#define FW_FRAME_SIZE_NBITS   12
#define FW_SEG_SIZE_NBITS     10
#define FW_CH_MASK_NBITS_VAL  7   /* 8-bit channel mask field */
#define FW_BAND_CRC_MODE      1   /* CRC16 at the end of MSB0 only */

struct fw {
    uint8_t *buf;     /* NULL means counting pass */
    int capacity;
    int bitpos;
};

static void fw_put(struct fw *w, unsigned value, int nbits)
{
    if (nbits == 0)
        return;
    if (w->buf && (w->bitpos + nbits + 7) / 8 > w->capacity) {
        fprintf(stderr, "FW overflow\n");
        return;
    }
    for (int i = nbits - 1; i >= 0; i--) {
        if (w->buf && ((value >> i) & 1))
            w->buf[w->bitpos / 8] |= (uint8_t)(1u << (7 - w->bitpos % 8));
        w->bitpos++;
    }
}

static void fw_put1(struct fw *w, int bit)
{
    fw_put(w, (unsigned)bit, 1);
}

static void fw_align_byte(struct fw *w)
{
    while (w->bitpos & 7)
        fw_put1(w, 0);
}

static void fw_pad_to_byte(struct fw *w, int target_byte)
{
    while (w->bitpos < target_byte * 8)
        fw_put1(w, 0);
}

static int fw_crc_nibble(uint16_t crc)
{
    return crc >> 12;
}

static uint16_t fw_crc16(const uint8_t *data, int nbytes)
{
    static const uint16_t tab[16] = {
        0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50a5, 0x60c6, 0x70e7,
        0x8108, 0x9129, 0xa14a, 0xb16b, 0xc18c, 0xd1ad, 0xe1ce, 0xf1ef
    };
    uint16_t crc = 0xffff;
    for (int i = 0; i < nbytes; i++) {
        crc = (uint16_t)((crc << 4) ^ tab[(data[i] >> 4) ^ fw_crc_nibble(crc)]);
        crc = (uint16_t)((crc << 4) ^ tab[(data[i] & 15) ^ fw_crc_nibble(crc)]);
    }
    return crc;
}

static void fw_put_signed_linear(struct fw *w, int value, int nbits)
{
    fw_put(w, xmd_zigzag(value), nbits);
}

static void fw_put_rice(struct fw *w, int value, int k)
{
    unsigned z = xmd_zigzag(value);
    unsigned q = k > 0 ? z >> k : z;
    for (unsigned i = 0; i < q; i++)
        fw_put1(w, 0);
    fw_put1(w, 1);
    if (k > 0)
        fw_put(w, z & ((1u << k) - 1), k);
}

static int fits_linear(int value, int width)
{
    if (width == 0)
        return value == 0;
    return xmd_zigzag(value) < (1u << width);
}

/* Per-segment measured geometry.  msb_bits excludes the 16-bit CRC; the CRC
 * and byte padding extend the region to msb_bytes. */
struct fw_seg_geom {
    int msb_bits;
    int msb_bytes;      /* ceil(msb_bits/8) + 2 CRC bytes */
    int lsb_bits;
    int seg_bytes;      /* msb_bytes + common LSB section size */
};

static int highest_adapt_order(const struct xmd_frame_cfg *cfg)
{
    int highest = 0;
    for (int i = 0; i < cfg->nchannels; i++)
        if (cfg->pred[i].adapt_order > highest)
            highest = cfg->pred[i].adapt_order;
    return highest;
}

/* Emits coding parameters and entropy codes for one segment.  When geom is
 * NULL, only the MSB bits are counted (no CRC, no padding). */
static int write_segment_msb(struct fw *w, const struct xmd_frame_cfg *cfg,
                             const struct xmd_frame_model *m,
                             const struct xmd_seg_coding *sc, int seg,
                             int nsegsamples, int nabits)
{
    int nch = cfg->nchannels;
    int highest = highest_adapt_order(cfg);

    /* Segment 0 has no reuse flag; every later segment always consumes one
     * bit that selects parameter reuse, even when it does not reuse. */
    if (seg > 0)
        fw_put1(w, sc->reuse);

    if (!(seg && sc->reuse)) {
        fw_put1(w, sc->common);
        int nparams = sc->common ? 1 : nch;
        /* First pass: all Rice/hybrid flags, exactly as the production
         * parser consumes them in one loop. */
        for (int p = 0; p < nparams; p++) {
            fw_put1(w, sc->rice[p]);
            if (!sc->common && sc->rice[p])
                fw_put1(w, 0);               /* no hybrid Rice */
        }
        /* Second pass: all bit-allocation parameters in a separate loop. */
        for (int p = 0; p < nparams; p++) {
            if (seg == 0) {
                int raw_a = sc->rice[p] ? sc->pa[p]
                                        : (sc->pa[p] ? sc->pa[p] - 1 : 0);
                fw_put(w, raw_a, nabits);
            }
            int raw_b = sc->rice[p] ? sc->pb[p]
                                    : (sc->pb[p] ? sc->pb[p] - 1 : 0);
            fw_put(w, raw_b, nabits);
        }
    }

    for (int i = 0; i < nch; i++) {
        int k = sc->common ? 0 : i;
        /* A reused segment keeps segment 0's part-A length and widths,
         * because the production parser never resets them.  A fresh
         * parameter set after segment 0 has no part A. */
        int has_part_a = (seg == 0) || (seg && sc->reuse);
        int part_a = has_part_a ? (sc->common ? highest
                                              : cfg->pred[i].adapt_order)
                                : 0;
        int base = seg * nsegsamples;
        for (int n = 0; n < nsegsamples; n++) {
            int value = m->resid[i][base + n];
            int param = n < part_a ? sc->pa[k] : sc->pb[k];
            if (sc->rice[k]) {
                fw_put_rice(w, value, param);
            } else {
                if (!fits_linear(value, param))
                    return -1;
                fw_put_signed_linear(w, value, param);
            }
        }
    }
    return 0;
}

static void write_segment_lsb(struct fw *w, const struct xmd_frame_cfg *cfg,
                              const struct xmd_frame_model *m, int seg,
                              int nsegsamples)
{
    for (int i = 0; i < cfg->nchannels; i++) {
        int width = cfg->lsb[i].nscalablelsbs;
        if (!width)
            continue;
        int base = seg * nsegsamples;
        for (int n = 0; n < nsegsamples; n++)
            fw_put(w, (unsigned)m->lsb[i][base + n], width);
    }
}

static void patch_bits(uint8_t *out, int bitpos, unsigned value, int nbits)
{
    for (int b = 0; b < nbits; b++) {
        if ((value >> (nbits - 1 - b)) & 1) {
            int index = bitpos + b;
            out[index / 8] |= (uint8_t)(1u << (7 - index % 8));
        }
    }
}

int xmd_build_frame(const struct xmd_frame_cfg *cfg,
                    const struct xmd_frame_model *m,
                    const struct xmd_seg_coding *segs, int nsegs,
                    int nsegsamples_log2,
                    uint8_t *out, int out_capacity)
{
    int nch = cfg->nchannels;
    int nsegsamples = 1 << nsegsamples_log2;
    if (nsegs < 2 || nsegs > XMD_MAX_SEGS || nch < 1 || nch > XMD_MAX_CH)
        return -1;
    if (cfg->nsamples != nsegsamples * nsegs)
        return -1;
    if (cfg->storage_bits != 16 && cfg->storage_bits != 24)
        return -1;
    int nabits = cfg->storage_bits > 16 ? 5 : 4;

    int scalable = 0;
    for (int i = 0; i < nch; i++)
        if (cfg->lsb[i].nscalablelsbs || cfg->lsb[i].bit_width_adjust)
            scalable = 1;
    if (cfg->fixed_lsb_width)
        scalable = 1;

    struct fw_seg_geom geom[XMD_MAX_SEGS];
    int lsb_section_bytes = 0;

    /* Pass 1: measure every segment. */
    for (int seg = 0; seg < nsegs; seg++) {
        struct fw count = { NULL, 0, 0 };
        if (write_segment_msb(&count, cfg, m, &segs[seg], seg, nsegsamples,
                              nabits) < 0)
            return -1;
        geom[seg].msb_bits = count.bitpos;
        geom[seg].msb_bytes = (count.bitpos + 7) / 8 + 2;

        struct fw lcount = { NULL, 0, 0 };
        write_segment_lsb(&lcount, cfg, m, seg, nsegsamples);
        geom[seg].lsb_bits = lcount.bitpos;
        int lsb_bytes = (lcount.bitpos + 7) / 8;
        if (lsb_bytes > lsb_section_bytes)
            lsb_section_bytes = lsb_bytes;
    }
    for (int seg = 0; seg < nsegs; seg++) {
        geom[seg].seg_bytes = geom[seg].msb_bytes + lsb_section_bytes;
        if (geom[seg].seg_bytes >= (1 << FW_SEG_SIZE_NBITS))
            return -1;
    }

    int nframesegs_log2 = 0;
    while ((1 << nframesegs_log2) < nsegs)
        nframesegs_log2++;
    if ((1 << nframesegs_log2) != nsegs)
        return -1;

    struct fw w = { NULL, 0, 0 };
    int frame_size = 0;
    int header_size_field_pos, frame_size_pos, header_crc_pos, header_bytes;
    int sub_start, sub_size_field_pos, sub_crc_pos, sub_bytes;
    int navi_start, navi_crc_pos, navi_bytes;
    int band_start;

    for (int pass = 0; pass < 2; pass++) {
        w.buf = pass ? out : NULL;
        w.capacity = out_capacity;
        w.bitpos = 0;
        if (w.buf)
            memset(out, 0, (size_t)out_capacity);

        /* ---- Common header ---- */
        fw_put(&w, 0x41a29547u, 32);            /* SYNC_WORD_XLL */
        fw_put(&w, 0, 4);                       /* version 1 */
        header_size_field_pos = w.bitpos;
        fw_put(&w, 0, 8);                       /* patched below */
        fw_put(&w, FW_FRAME_SIZE_NBITS - 1, 5);
        frame_size_pos = w.bitpos;
        fw_put(&w, 0, FW_FRAME_SIZE_NBITS);     /* patched below */
        fw_put(&w, 0, 4);                       /* one channel set */
        fw_put(&w, nframesegs_log2, 4);
        fw_put(&w, nsegsamples_log2, 4);
        fw_put(&w, FW_SEG_SIZE_NBITS - 1, 5);
        fw_put(&w, FW_BAND_CRC_MODE, 2);
        fw_put1(&w, scalable);
        fw_put(&w, FW_CH_MASK_NBITS_VAL, 5);
        if (scalable)
            fw_put(&w, cfg->fixed_lsb_width, 4);
        fw_align_byte(&w);
        header_crc_pos = w.bitpos;
        fw_put(&w, 0, 16);
        header_bytes = w.bitpos / 8;

        /* ---- Channel-set sub-header ---- */
        sub_start = w.bitpos / 8;
        sub_size_field_pos = w.bitpos;
        fw_put(&w, 0, 10);                      /* patched below */
        fw_put(&w, nch - 1, 4);
        for (int i = 0; i < nch; i++)
            fw_put1(&w, 0);                     /* residual_encode: residual */
        fw_put(&w, cfg->pcm_bits - 1, 5);
        fw_put(&w, cfg->storage_bits - 1, 5);
        fw_put(&w, 12, 4);                      /* exss_sample_rates[12] */
        fw_put(&w, 0, 2);                       /* interpolate */
        fw_put(&w, 0, 2);                       /* replace_set_index */
        fw_put1(&w, 0);                         /* no speaker mapping coeffs */

        fw_put1(&w, cfg->decor_enabled);
        if (cfg->decor_enabled && nch > 1) {
            int order_nbits = ch_nbits[nch - 1];
            for (int i = 0; i < nch; i++)
                fw_put(&w, cfg->orig_order[i], order_nbits);
            for (int p = 0; p < nch / 2; p++) {
                if (cfg->decor_coeff[p]) {
                    fw_put1(&w, 1);
                    fw_put_signed_linear(&w, cfg->decor_coeff[p], 7);
                } else {
                    fw_put1(&w, 0);
                }
            }
        }
        for (int i = 0; i < nch; i++)
            fw_put(&w, cfg->pred[i].adapt_order, 4);
        for (int i = 0; i < nch; i++)
            if (cfg->pred[i].adapt_order == 0)
                fw_put(&w, cfg->pred[i].fixed_order, 2);
        for (int i = 0; i < nch; i++)
            for (int j = 0; j < cfg->pred[i].adapt_order; j++)
                fw_put_signed_linear(&w, cfg->pred[i].refl_index[j], 8);
        if (scalable) {
            fw_put(&w, lsb_section_bytes, FW_SEG_SIZE_NBITS);
            for (int i = 0; i < nch; i++)
                fw_put(&w, cfg->lsb[i].nscalablelsbs, 4);
            for (int i = 0; i < nch; i++)
                fw_put(&w, cfg->lsb[i].bit_width_adjust, 4);
        }
        fw_align_byte(&w);
        sub_crc_pos = w.bitpos;
        fw_put(&w, 0, 16);
        sub_bytes = w.bitpos / 8 - sub_start;

        /* ---- NAVI ---- */
        navi_start = w.bitpos / 8;
        for (int seg = 0; seg < nsegs; seg++)
            fw_put(&w, geom[seg].seg_bytes - 1, FW_SEG_SIZE_NBITS);
        fw_align_byte(&w);
        navi_crc_pos = w.bitpos;
        fw_put(&w, 0, 16);
        navi_bytes = w.bitpos / 8 - navi_start;

        band_start = w.bitpos / 8;
        for (int seg = 0; seg < nsegs; seg++) {
            int seg_start = w.bitpos / 8;
            if (write_segment_msb(&w, cfg, m, &segs[seg], seg, nsegsamples,
                                  nabits) < 0)
                return -1;
            fw_align_byte(&w);
            fw_put(&w, 0, 16);                  /* band MSB CRC */
            fw_pad_to_byte(&w, seg_start + geom[seg].msb_bytes);
            write_segment_lsb(&w, cfg, m, seg, nsegsamples);
            fw_pad_to_byte(&w, seg_start + geom[seg].seg_bytes);
        }
        frame_size = w.bitpos / 8;
        if (frame_size >= (1 << FW_FRAME_SIZE_NBITS) ||
            frame_size > out_capacity)
            return -1;
        if (pass == 0)
            continue;

        /* Patch length fields. */
        patch_bits(out, header_size_field_pos, (unsigned)(header_bytes - 1), 8);
        patch_bits(out, frame_size_pos, (unsigned)(frame_size - 1),
                   FW_FRAME_SIZE_NBITS);
        patch_bits(out, sub_size_field_pos, (unsigned)(sub_bytes - 1), 10);

        /* Materialize the header, sub-header, NAVI and band CRCs.  The
         * common-header CRC excludes both the 4-byte sync word and the
         * 2-byte CRC field itself. */
        uint16_t crc = fw_crc16(out + 4, header_bytes - 6);
        out[header_crc_pos / 8] = (uint8_t)(crc >> 8);
        out[header_crc_pos / 8 + 1] = (uint8_t)crc;

        crc = fw_crc16(out + sub_start, sub_bytes - 2);
        out[sub_crc_pos / 8] = (uint8_t)(crc >> 8);
        out[sub_crc_pos / 8 + 1] = (uint8_t)crc;

        crc = fw_crc16(out + navi_start, navi_bytes - 2);
        out[navi_crc_pos / 8] = (uint8_t)(crc >> 8);
        out[navi_crc_pos / 8 + 1] = (uint8_t)crc;

        int pos = band_start;
        for (int seg = 0; seg < nsegs; seg++) {
            int crc_byte = pos + (geom[seg].msb_bits + 7) / 8;
            uint16_t bcrc = fw_crc16(out + pos, crc_byte - pos);
            out[crc_byte] = (uint8_t)(bcrc >> 8);
            out[crc_byte + 1] = (uint8_t)bcrc;
            pos += geom[seg].seg_bytes;
        }
        return frame_size;
    }
    return -1;
}
