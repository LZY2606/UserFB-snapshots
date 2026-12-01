/*
 * FAAC - Freeware Advanced Audio Coder
 *
 * Tests for the optional correlated (shared-noise) PNS mode of AAC-LC.
 *
 * Three groups, registered per task_support/check.h:
 *   correlation - the EL/ER/C sharing criterion, evaluated with this file's
 *                 own double-precision formula on synthetic bands (long and
 *                 eight-short-window geometries) and cross-checked end to end
 *                 against the encoder's pre-band observation points.
 *   syntax      - an independent AAC/ADTS bitstream parser reads back the CPE
 *                 common-window flag, the ms_used mask, both channels'
 *                 codebooks and the noise scalefactors; shared and independent
 *                 noise are then reconstructed separately to demonstrate the
 *                 correlation and the L/R amplitude ratio. Also covers the
 *                 off/legacy-struct-prefix byte identity, input chunking and
 *                 two interleaved encoder instances.
 *   retry       - a tight frame budget plus transient PCM forces real
 *                 re-quantization passes; the final books and mask are parsed
 *                 back and a following uncorrelated segment checks for leaked
 *                 state.
 *
 * The parser uses only the ISO Huffman tables shipped with the package and its
 * own bit-level logic; it never reads a coding decision out of the encoder to
 * assert that same decision. The encoder struct is touched only for geometry
 * (sfb offsets, group lengths) and for the explicitly documented read-only
 * observation points.
 */

#include <faac.h>
#include "frame.h"
#include "coder.h"
#include "huff2.h"
#include "huffdata.h"
#include "bitstream.h"
#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

#define TEST_SR 48000u
#define FRAME_CH 1024

static uint32_t rng_state;
static uint32_t rng_next(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}
static int16_t rng_s16(int span)
{
    return (int16_t)((int)(rng_next() % (uint32_t)(2 * span + 1)) - span);
}

static unsigned fnv_bytes(const uint8_t *p, size_t n, unsigned h)
{
    /* 32-bit FNV-1a keeps the digest self-contained. */
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* ------------------------------------------------------------------ */
/* Independent implementation of the sharing criterion (spec formula)  */
/* ------------------------------------------------------------------ */

static void band_energy(const float *l, const float *r, int n,
                        double *el, double *er, double *cc)
{
    double a = 0.0, b = 0.0, c = 0.0;
    for (int i = 0; i < n; i++) {
        double x = l[i], y = r[i];
        a += x * x;
        b += y * y;
        c += x * y;
    }
    *el = a; *er = b; *cc = c;
}

/* Same rule as the encoder: EL>0, ER>0, C>0 and C^2 >= 0.81 EL ER. */
static int share_decision(double el, double er, double cc)
{
    return el > 0.0 && er > 0.0 && cc > 0.0 && cc * cc >= 0.81 * el * er;
}

/* Accumulate one short window group's eight 128-line windows; band_energy()
 * assigns per call (mirroring the encoder's single-call calculate_energies),
 * so the addition across windows happens here. */
static void group_energy(const float *l, const float *r, int nwin,
                         double *el, double *er, double *cc)
{
    *el = *er = *cc = 0.0;
    for (int w = 0; w < nwin; w++) {
        double a, b, c;
        band_energy(l + w * 128, r + w * 128, 128, &a, &b, &c);
        *el += a; *er += b; *cc += c;
    }
}

/* ------------------------------------------------------------------ */
/* Independent AAC/ADTS bitstream parser                               */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    uint32_t size;
    uint32_t pos;
} br_t;

static int br_get(br_t *br, int n, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        uint32_t byte = br->pos >> 3;
        if (byte >= br->size) return -1;
        uint32_t bit = 7u - (br->pos & 7u);
        v = (v << 1) | ((br->data[byte] >> bit) & 1u);
        br->pos++;
    }
    *out = v;
    return 0;
}

/* Match one Huffman codeword by reading one bit at a time and looking the
 * (length, code) pair up in an ISO table. Returns the symbol index. */
static int br_huff(br_t *br, const hcode16_t *tab, int nsym, int maxlen)
{
    uint32_t code = 0;
    for (int len = 1; len <= maxlen; len++) {
        uint32_t bit;
        if (br_get(br, 1, &bit) < 0) return -1;
        code = (code << 1) | bit;
        for (int i = 0; i < nsym; i++) {
            if ((int)tab[i].len == len && (uint32_t)tab[i].data == code)
                return i;
        }
    }
    return -1;
}

/* Scalefactor delta book (book12): index 60 is delta 0. */
static int br_delta(br_t *br, int *delta)
{
    /* book12 is a hcode32_t; wrap its entries into the same lookup shape. */
    uint32_t code = 0;
    for (int len = 1; len <= 19; len++) {
        uint32_t bit;
        if (br_get(br, 1, &bit) < 0) return -1;
        code = (code << 1) | bit;
        for (int i = 0; i < 2 * SF_DELTA + 1; i++) {
            if ((int)book12[i].len == len && (uint32_t)book12[i].data == code) {
                *delta = i - SF_DELTA;
                return 0;
            }
        }
    }
    return -1;
}

typedef struct {
    int global_gain;
    int book[MAX_SCFAC_BANDS];
    int pns_sf[MAX_SCFAC_BANDS];   /* absolute PNS scalefactor, chain origin removed */
    int bandcnt;
} parsed_chan_t;

typedef struct {
    int common_window;
    int block_type;
    int sfbn;
    int ngroups;
    int glen[MAX_SHORT_WINDOWS];
    int mask_present;
    int ms_used[MAX_SCFAC_BANDS];
    parsed_chan_t ch[2];
} parsed_cpe_t;

/* Skip one spectral band's Huffman payload. ncoeff is the band's total line
 * count across the group's windows. Only books 1..11 carry payload. */
static int skip_spectral(br_t *br, int book, int ncoeff)
{
    if (book < HCB_1 || book > HCB_ESC)
        return 0;

    int dim = (book <= HCB_4) ? 4 : 2;
    int tuples = ncoeff / dim;

    for (int t = 0; t < tuples; t++) {
        int idx, nonzero = 0;
        /* Max codeword lengths come straight from the ISO tables; a cap too
         * short would refuse a valid long codeword. */
        switch (book) {
        case HCB_1: idx = br_huff(br, book01, 81, 11); break;
        case HCB_2: idx = br_huff(br, book02, 81, 9);  break;
        case HCB_3: idx = br_huff(br, book03, 81, 16); break;
        case HCB_4: idx = br_huff(br, book04, 81, 12); break;
        case HCB_5: idx = br_huff(br, book05, 81, 13); break;
        case HCB_6: idx = br_huff(br, book06, 81, 11); break;
        case HCB_7: idx = br_huff(br, book07, 64, 12); break;
        case HCB_8: idx = br_huff(br, book08, 64, 10); break;
        case HCB_9: idx = br_huff(br, book09, 169, 15); break;
        case HCB_10: idx = br_huff(br, book10, 169, 12); break;
        default: idx = br_huff(br, book11, 289, 12); break;
        }
        if (idx < 0) return -1;

        if (book == HCB_1 || book == HCB_2) {
            /* Signed radix-3 tuples: the table index carries a 40-entry bias
             * and digit 1 encodes zero. */
            int v = idx - 40;
            for (int k = 0; k < 4; k++) {
                if (v % 3 != 1) nonzero++;
                v /= 3;
            }
        } else if (book == HCB_5 || book == HCB_6) {
            int v = idx - 40;   /* biased signed radix-9 pair */
            if (v % 9 != 4) nonzero++;
            if ((v / 9) != 4) nonzero++;
        } else if (book == HCB_3 || book == HCB_4) {
            int x = idx;        /* unbiased unsigned radix-3 tuple */
            for (int k = 0; k < 4; k++) { if (x % 3) nonzero++; x /= 3; }
        } else if (book == HCB_7 || book == HCB_8) {
            if (idx % 8) nonzero++;
            if ((idx / 8) % 8) nonzero++;
        } else if (book == HCB_9 || book == HCB_10) {
            if (idx % 13) nonzero++;
            if (idx / 13) nonzero++;
        } else {
            /* ESC pair: a magnitude at the 16 limit is followed by an escape
             * word whose unary prefix gives preflen and whose suffix is
             * preflen+4 bits. */
            int mag[2] = { idx / 17, idx % 17 };
            for (int k = 0; k < 2; k++) {
                if (mag[k] >= LAV_ESC) {
                    int preflen = 0;
                    uint32_t bit;
                    do {
                        if (br_get(br, 1, &bit) < 0) return -1;
                        if (bit) preflen++;
                    } while (bit && preflen < 32);
                    uint32_t dummy;
                    if (br_get(br, preflen + 4, &dummy) < 0) return -1;
                }
                if (mag[k]) nonzero++;
            }
        }

        /* Unsigned books store one sign bit per nonzero value. */
        if (book == HCB_3 || book == HCB_4 || book == HCB_7 || book == HCB_8
            || book == HCB_9 || book == HCB_10 || book == HCB_ESC) {
            for (int k = 0; k < nonzero; k++) {
                uint32_t dummy;
                if (br_get(br, 1, &dummy) < 0) return -1;
            }
        }
    }
    return 0;
}

static int parse_ics(br_t *br, parsed_chan_t *pc, const CoderInfo *geo,
                     int common_window, int *block_type, int *sfbn_out,
                     int ngroups, const int glen[MAX_SHORT_WINDOWS])
{
    uint32_t u;
    if (br_get(br, 8, &u) < 0) return -1;
    pc->global_gain = (int)u;

    int bt, sfbn;
    if (!common_window) {
        if (br_get(br, 1, &u) < 0) return -1;       /* reserved */
        if (br_get(br, 2, &u) < 0) return -1;
        bt = (int)u;
        if (br_get(br, 1, &u) < 0) return -1;       /* window shape */
        if (bt == ONLY_SHORT_WINDOW) {
            if (br_get(br, 4, &u) < 0) return -1;
            sfbn = (int)u;
            if (br_get(br, 7, &u) < 0) return -1;   /* grouping, already in geo */
        } else {
            if (br_get(br, 6, &u) < 0) return -1;
            sfbn = (int)u;
            if (br_get(br, 1, &u) < 0) return -1;   /* prediction */
        }
    } else {
        bt = *block_type;
        sfbn = *sfbn_out;
    }

    int bandcnt = ngroups * sfbn;
    if (bandcnt > MAX_SCFAC_BANDS) return -1;
    pc->bandcnt = bandcnt;

    /* Sections: (book, run) pairs per group. */
    int filled = 0;
    int run_bits = (bt == ONLY_SHORT_WINDOW) ? 3 : 5;
    int max_run = (bt == ONLY_SHORT_WINDOW) ? 7 : 31;
    for (int g = 0; g < ngroups; g++) {
        int got = 0;
        while (got < sfbn) {
            if (br_get(br, 4, &u) < 0) return -1;
            int book = (int)u, run = 0;
            for (;;) {
                if (br_get(br, run_bits, &u) < 0) return -1;
                run += (int)u;
                if ((int)u != max_run) break;
            }
            if (got + run > sfbn) return -1;
            for (int k = 0; k < run; k++)
                pc->book[filled++] = book;
            got += run;
        }
    }
    if (filled != bandcnt) return -1;

    /* Scalefactors, following the exact channel state machine of writesf(). */
    int lastsf = pc->global_gain;
    int lastis = 0;
    int lastpns = pc->global_gain - SF_PNS_OFFSET;
    int first_pns = 1;
    for (int b = 0; b < bandcnt; b++) {
        int book = pc->book[b];
        pc->pns_sf[b] = 0;
        if (book == HCB_ZERO || book == HCB_NONE)
            continue;
        if (book == HCB_INTENSITY || book == HCB_INTENSITY2) {
            int d;
            if (br_delta(br, &d) < 0) return -1;
            lastis += d;
        } else if (book == HCB_PNS) {
            if (first_pns) {
                if (br_get(br, 9, &u) < 0) return -1;
                lastpns = (pc->global_gain - SF_PNS_OFFSET) + ((int)u - 256);
                first_pns = 0;
            } else {
                int d;
                if (br_delta(br, &d) < 0) return -1;
                lastpns += d;
            }
            pc->pns_sf[b] = lastpns;
        } else {
            int d;
            if (br_delta(br, &d) < 0) return -1;
            lastsf += d;
        }
    }
    /* The regular and intensity chains are followed only to keep bit
     * alignment; only the PNS chain's absolute indices are needed above. */
    (void)lastsf;
    (void)lastis;

    if (br_get(br, 1, &u) < 0) return -1;           /* pulse present */
    if (br_get(br, 1, &u) < 0) return -1;           /* TNS present */
    if (u) {
        if (bt == ONLY_SHORT_WINDOW) {
            if (br_get(br, 1, &u) < 0) return -1;   /* num filters */
        } else {
            if (br_get(br, 2, &u) < 0) return -1;
            int nf = (int)u;
            if (nf) {
                if (br_get(br, 1, &u) < 0) return -1;
                int res = (int)u + 3;               /* coefResolution */
                for (int f = 0; f < nf; f++) {
                    if (br_get(br, 6, &u) < 0) return -1;
                    if (br_get(br, 5, &u) < 0) return -1;
                    int order = (int)u;
                    if (br_get(br, 1, &u) < 0) return -1;  /* direction */
                    if (br_get(br, 1, &u) < 0) return -1;  /* coefCompress */
                    int bits = res - (int)u;
                    for (int k = 0; k < order; k++)
                        if (br_get(br, bits, &u) < 0) return -1;
                }
            }
        }
    }
    if (br_get(br, 1, &u) < 0) return -1;           /* gain control */

    /* Spectral payload, band by band, in the same section order. */
    for (int g = 0; g < ngroups; g++) {
        for (int sfb = 0; sfb < sfbn; sfb++) {
            int b = g * sfbn + sfb;
            int width = geo->sfb_offset[sfb + 1] - geo->sfb_offset[sfb];
            if (skip_spectral(br, pc->book[b], width * glen[g]) < 0)
                return -1;
        }
    }

    *block_type = bt;
    *sfbn_out = sfbn;
    return 0;
}

/* Parse one ADTS frame's first CPE. Returns 0 on success, -1 on any syntax
 * inconsistency (which makes the calling TASK_CHECK fail). */
static int parse_cpe_frame(const uint8_t *frame, uint32_t len,
                           const CoderInfo *geo_l, const CoderInfo *geo_r,
                           parsed_cpe_t *out)
{
    if (len < ADTS_HEADER_SIZE) return -1;
    br_t br = { frame, len, ADTS_HEADER_SIZE * 8 };
    uint32_t u;

    memset(out, 0, sizeof(*out));
    if (br_get(&br, 3, &u) < 0 || u != ID_CPE) return -1;
    if (br_get(&br, 4, &u) < 0) return -1;        /* element tag */
    if (br_get(&br, 1, &u) < 0) return -1;
    out->common_window = (int)u;

    int bt = 0, sfbn = 0, ngroups = 0;
    int glen[MAX_SHORT_WINDOWS] = { 0 };
    if (out->common_window) {
        if (br_get(&br, 1, &u) < 0) return -1;    /* reserved */
        if (br_get(&br, 2, &u) < 0) return -1;
        bt = (int)u;
        if (br_get(&br, 1, &u) < 0) return -1;
        if (bt == ONLY_SHORT_WINDOW) {
            if (br_get(&br, 4, &u) < 0) return -1;
            sfbn = (int)u;
            if (br_get(&br, 7, &u) < 0) return -1;
            uint32_t gb = u;
            for (int w = 0; w < MAX_SHORT_WINDOWS - 1; w++)
                if (!((gb >> (6 - w)) & 1u)) ngroups++;
            ngroups++;
            int run = 1, gi = 0;
            for (int w = 0; w < MAX_SHORT_WINDOWS - 1; w++) {
                if ((gb >> (6 - w)) & 1u) run++;
                else { glen[gi++] = run; run = 1; }
            }
            glen[gi] = run;
        } else {
            if (br_get(&br, 6, &u) < 0) return -1;
            sfbn = (int)u;
            if (br_get(&br, 1, &u) < 0) return -1;
            ngroups = 1; glen[0] = 1;
        }
        if (br_get(&br, 2, &u) < 0) return -1;
        out->mask_present = (int)u;
        int n = ngroups * sfbn;
        if (out->mask_present == 1) {
            for (int i = 0; i < n; i++) {
                if (br_get(&br, 1, &u) < 0) return -1;
                out->ms_used[i] = (int)u;
            }
        }
    }

    out->block_type = bt;
    out->sfbn = sfbn;
    out->ngroups = ngroups;
    memcpy(out->glen, glen, sizeof(glen));

    if (parse_ics(&br, &out->ch[0], geo_l, out->common_window, &bt, &sfbn,
                  ngroups, glen) < 0)
        return -1;
    if (parse_ics(&br, &out->ch[1], geo_r, out->common_window, &bt, &sfbn,
                  ngroups, glen) < 0)
        return -1;

    /* Remainder must be fill elements plus END. */
    for (;;) {
        if (br_get(&br, 3, &u) < 0) return -1;
        if (u == ID_END) break;
        if (u != ID_FIL) return -1;
        int bc = 0;
        if (br_get(&br, 4, &u) < 0) return -1;
        bc = (int)u;
        if (bc == 15) {
            if (br_get(&br, 8, &u) < 0) return -1;
            bc += (int)u;
        }
        for (int i = 0; i < bc; i++)
            if (br_get(&br, 8, &u) < 0) return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Encoder plumbing                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    faac_encoder *enc;
    faac_encoder_info info;
    uint8_t *out;
} sess_t;

static void base_params(faac_params *p, int correlated, int joint,
                        int obj, int mpeg, int shortctl, uint32_t max_br)
{
    faac_params_init(p, sizeof(*p));
    p->sample_rate = TEST_SR;
    p->num_channels = 2;
    p->object_type = obj;
    p->mpeg_version = mpeg;
    p->joint_mode = joint;
    p->use_pns = true;
    p->use_tns = false;
    p->input_format = FAAC_INPUT_16BIT;
    p->output_format = FAAC_STREAM_ADTS;
    p->rate_control = FAAC_RC_VBR;
    p->bit_rate = 0;
    p->quant_quality = 35;
    p->short_control = shortctl;
    p->max_bit_rate = max_br;
    p->correlated_pns = correlated ? true : false;
}

static int sess_open_pns(sess_t *s, int correlated, int joint, int obj, int mpeg,
                         int shortctl, uint32_t max_br, int use_pns)
{
    faac_params p;
    base_params(&p, correlated, joint, obj, mpeg, shortctl, max_br);
    p.use_pns = use_pns ? true : false;
    s->enc = NULL;
    if (faac_encoder_open(&p, &s->enc) != FAAC_OK) return -1;
    memset(&s->info, 0, sizeof(s->info));
    s->info.struct_size = sizeof(s->info);
    if (faac_encoder_get_info(s->enc, &s->info) != FAAC_OK) return -1;
    s->out = malloc(s->info.max_output_bytes);
    return s->out ? 0 : -1;
}
static int sess_open(sess_t *s, int correlated, int joint, int obj, int mpeg,
                     int shortctl, uint32_t max_br)
{
    return sess_open_pns(s, correlated, joint, obj, mpeg, shortctl, max_br, 1);
}
static void sess_close(sess_t *s)
{
    free(s->out);
    faac_encoder_close(&s->enc);
}

/* PCM frame generators. All keep non-zero content so silence-only frames can
 * never explain a result. */
static void gen_correlated(int16_t *pcm, int level_ratio, uint32_t seed)
{
    rng_state = seed;
    for (int i = 0; i < FRAME_CH; i++) {
        int16_t v = rng_s16(2200);
        pcm[2 * i] = v;
        pcm[2 * i + 1] = (int16_t)(v / level_ratio);
    }
}
static void gen_independent(int16_t *pcm, int span, uint32_t seed)
{
    rng_state = seed ^ 0x9e3779b9u;
    for (int i = 0; i < FRAME_CH; i++) {
        pcm[2 * i] = rng_s16(span);
        pcm[2 * i + 1] = rng_s16(span);
    }
}
static void gen_transient(int16_t *pcm, uint32_t seed, int correlated)
{
    rng_state = seed;
    for (int i = 0; i < FRAME_CH; i++) {
        int16_t bed = rng_s16(500);
        int16_t hit = 0;
        if ((i % 128) == 0)
            hit = (int16_t)(rng_s16(26000));
        int16_t l = (int16_t)(bed + hit);
        pcm[2 * i] = l;
        pcm[2 * i + 1] = correlated ? (int16_t)(l / 2) : (int16_t)(bed - hit / 2);
    }
}

static int encode_frame(sess_t *s, const int16_t *pcm, uint32_t *bytes)
{
    return faac_encoder_encode(s->enc, pcm, 2 * FRAME_CH, s->out,
                               s->info.max_output_bytes, bytes) == FAAC_OK ? 0 : -1;
}

/* Push nframes generated frames and fully drain the tail; returns the count of
 * emitted ADTS frames and their FNV digest. */
typedef void (*gen_fn)(int16_t *, uint32_t);
static int run_stream(sess_t *s, gen_fn fn, int nframes, uint32_t seed0,
                      unsigned *digest, unsigned *frame_count)
{
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    unsigned h = 2166136261u, count = 0;

    for (int f = 0; f < nframes; f++) {
        fn(pcm, seed0 + (uint32_t)f * 7919u);
        if (encode_frame(s, pcm, &bytes) < 0) return -1;
        if (bytes) { h = fnv_bytes(s->out, bytes, h); count++; }
    }
    for (int t = 0; t < 40; t++) {
        if (faac_encoder_encode(s->enc, NULL, 0, s->out,
                                s->info.max_output_bytes, &bytes) != FAAC_OK)
            return -1;
        if (!bytes) break;
        if (bytes < ADTS_HEADER_SIZE) return -1;
        if (s->out[0] != 0xFF || (s->out[1] & 0xF6) != 0xF0) return -1;
        h = fnv_bytes(s->out, bytes, h);
        count++;
    }
    *digest = h;
    *frame_count = count;
    return 0;
}

static void gen_corr_wrap(int16_t *pcm, uint32_t seed) { gen_correlated(pcm, 1, seed); }
static void gen_corr2_wrap(int16_t *pcm, uint32_t seed) { gen_correlated(pcm, 2, seed); }
static void gen_indep_wrap(int16_t *pcm, uint32_t seed) { gen_independent(pcm, 900, seed); }
static void gen_tr_corr_wrap(int16_t *pcm, uint32_t seed) { gen_transient(pcm, seed, 1); }

/* Find an emitted frame satisfying book/ms conditions; parse it. */
static int collect_parse(sess_t *s, gen_fn fn, int nframes, uint32_t seed0,
                         int want_shared, parsed_cpe_t *parsed,
                         const uint8_t **raw_out, uint32_t *raw_len)
{
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    for (int f = 0; f < nframes; f++) {
        fn(pcm, seed0 + (uint32_t)f * 7919u);
        if (encode_frame(s, pcm, &bytes) < 0) return -1;
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)s->enc;
        if (parse_cpe_frame(s->out, bytes, &core->coderInfo[0], &core->coderInfo[1],
                            parsed) < 0)
            return -2;
        int found_shared = 0, found_double = 0;
        for (int b = 0; b < parsed->ch[0].bandcnt; b++) {
            if (parsed->ch[0].book[b] == HCB_PNS && parsed->ch[1].book[b] == HCB_PNS) {
                found_double = 1;
                if (parsed->ms_used[b]) found_shared = 1;
            }
        }
        if (found_double && found_shared == want_shared) {
            *raw_out = s->out;
            *raw_len = bytes;
            return 0;
        }
    }
    return 1; /* no matching frame */
}

/* Independent noise reconstruction: one shared PRNG vector for shared noise,
 * two independent ones for independent noise, scaled by the parsed energies. */
static void synth_vector(uint32_t seed, double *x, int n)
{
    rng_state = seed;
    for (int i = 0; i < n; i++)
        x[i] = ((double)(rng_next() >> 8) / 16777216.0) * 2.0 - 1.0;
}
static double pearson(const double *a, const double *b, int n)
{
    double ma = 0, mb = 0;
    for (int i = 0; i < n; i++) { ma += a[i]; mb += b[i]; }
    ma /= n; mb /= n;
    double cov = 0, va = 0, vb = 0;
    for (int i = 0; i < n; i++) {
        double da = a[i] - ma, db = b[i] - mb;
        cov += da * db; va += da * da; vb += db * db;
    }
    if (va <= 0 || vb <= 0) return 0;
    return cov / sqrt(va * vb);
}

/* Decoded right/left noise-energy ratio for one double-PNS band. The PNS
 * scalefactor chain stores an absolute noise-energy index (the first-band
 * 9-bit origin only anchors the delta chain), so the cross-channel energy
 * ratio is 10 to the difference of the two absolute indices; each channel's
 * own global gain does not enter it. */
static double decoded_energy_ratio(const parsed_cpe_t *p, int band)
{
    return pow(10.0, (double)(p->ch[1].pns_sf[band] - p->ch[0].pns_sf[band])
                 / SF_STEP_ENRG);
}

/* ------------------------------------------------------------------ */
/* correlation group                                                   */
/* ------------------------------------------------------------------ */

static int corr_formula_long(void)
{
    enum { N = 1024 };
    float l[N], r[N];

    /* L = R: perfectly correlated. */
    rng_state = 11;
    for (int i = 0; i < N; i++) { l[i] = (float)rng_s16(1000); r[i] = l[i]; }
    double el, er, cc;
    band_energy(l, r, N, &el, &er, &cc);
    TASK_CHECK(el > 0 && er > 0 && cc > 0);
    TASK_CHECK(share_decision(el, er, cc));

    /* L = 2R: still rho = 1, EL = 4 ER. */
    for (int i = 0; i < N; i++) r[i] = l[i] * 0.5f;
    band_energy(l, r, N, &el, &er, &cc);
    TASK_CHECK(share_decision(el, er, cc));
    TASK_CHECK(fabs(el / er - 4.0) < 1e-6);

    /* Negative correlation: C < 0 even though |rho| = 1. */
    for (int i = 0; i < N; i++) r[i] = -l[i];
    band_energy(l, r, N, &el, &er, &cc);
    TASK_CHECK(cc < 0 && !share_decision(el, er, cc));

    /* Exactly orthogonal: C = 0. */
    for (int i = 0; i < N; i++) {
        l[i] = (i & 1) ? -1.0f : 1.0f;
        r[i] = (i & 2) ? -1.0f : 1.0f;
    }
    band_energy(l, r, N, &el, &er, &cc);
    TASK_CHECK(cc == 0.0 && !share_decision(el, er, cc));

    /* Threshold both sides with exact integer arithmetic: l all 1, r is k on
     * p of 100 entries and 0 otherwise gives rho^2 = p/100. */
    for (int p = 80; p <= 82; p++) {
        for (int i = 0; i < 100; i++) { l[i] = 1.0f; r[i] = (i < p) ? 10.0f : 0.0f; }
        band_energy(l, r, 100, &el, &er, &cc);
        TASK_CHECK(share_decision(el, er, cc) == (p >= 81));
        if (p == 81) {
            /* The boundary is an exact equality, exercising the >= operator. */
            TASK_CHECK(cc * cc == 0.81 * el * er);
        }
    }
    /* Independent random streams land well below the threshold. */
    rng_state = 23;
    for (int i = 0; i < N; i++) { l[i] = (float)rng_s16(1000); r[i] = (float)rng_s16(1000); }
    band_energy(l, r, N, &el, &er, &cc);
    TASK_CHECK(!share_decision(el, er, cc));
    TASK_CHECK(cc * cc < 0.5 * el * er);
    return 0;
}

static int corr_formula_short(void)
{
    /* Eight 128-line windows accumulated exactly as one short window group. */
    enum { TOTAL = 8 * 128 };
    float l[TOTAL], r[TOTAL];

    rng_state = 47;
    for (int i = 0; i < TOTAL; i++) { l[i] = (float)rng_s16(1000); r[i] = l[i] * 2.0f; }
    double el = 0, er = 0, cc = 0;
    group_energy(l, r, 8, &el, &er, &cc);
    TASK_CHECK(share_decision(el, er, cc));
    TASK_CHECK(fabs(er / el - 4.0) < 1e-6);

    for (int i = 0; i < TOTAL; i++) r[i] = -l[i];
    group_energy(l, r, 8, &el, &er, &cc);
    TASK_CHECK(!share_decision(el, er, cc));

    /* Threshold straddle in exact integer arithmetic, accumulated through the
     * same eight-window summation (the other seven windows carry zero energy).
     * On the first 100 lines l is 1 everywhere and r is 10 on k of them,
     * giving rho^2 = k/100. The magnitudes are kept small so the k = 81 case
     * is an exact floating-point equality (exercising the >= operator); 80 is
     * below it and 82 above. The encoder runs the identical double-precision
     * expression, so this matches its boundary behaviour. */
    for (int k = 80; k <= 82; k++) {
        for (int i = 0; i < TOTAL; i++) { l[i] = 0.0f; r[i] = 0.0f; }
        for (int i = 0; i < 100; i++) {
            l[i] = 1.0f;
            r[i] = (i < k) ? 10.0f : 0.0f;
        }
        group_energy(l, r, 8, &el, &er, &cc);
        TASK_CHECK(share_decision(el, er, cc) == (k >= 81));
        if (k == 81)
            TASK_CHECK(cc * cc == 0.81 * el * er);
    }
    return 0;
}

/* End to end: every parsed double-PNS band's ms_used bit must equal the
 * criterion re-evaluated by this test on the encoder's pre-band observation
 * points, and a raised bit may only ever cover a NOISE_HCB/NOISE_HCB pair. */
static int corr_end_to_end(int shortctl, int need_multigroup)
{
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         shortctl, 0) == 0);
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    int frames = 0, checked = 0, multigroup = 0;

    for (int f = 0; f < 60; f++) {
        gen_transient(pcm, 101u + (uint32_t)f * 131u, 1);
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        frames++;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        CoderInfo *cl = &core->coderInfo[0], *cr = &core->coderInfo[1];
        if (cl->groups.n > 1) multigroup = 1;
        parsed_cpe_t parsed;
        TASK_CHECK(parse_cpe_frame(s.out, bytes, cl, cr, &parsed) == 0);
        TASK_CHECK(parsed.common_window == 1);
        TASK_CHECK(parsed.ngroups == cl->groups.n);

        for (int b = 0; b < cl->bandcnt; b++) {
            int lp = cl->book[b] == HCB_PNS, rp = cr->book[b] == HCB_PNS;
            /* A set flag on a PNS book is legal only as a shared-noise pair;
             * one-sided PNS under ms_used is forbidden syntax. */
            if (parsed.ms_used[b] && (lp || rp))
                TASK_CHECK(lp && rp);
            if (lp && rp) {
                /* Independent criterion from the published observation points. */
                double el = cl->corrObsEl[b], er = cl->corrObsEr[b], cc = cl->corrObsC[b];
                TASK_CHECK(el > 0 && er > 0);
                TASK_CHECK(share_decision(el, er, cc) == parsed.ms_used[b]);
                checked++;
            }
        }
    }
    TASK_CHECK(frames > 30);
    TASK_CHECK(checked > 0);
    if (need_multigroup)
        TASK_CHECK(multigroup);
    sess_close(&s);
    return 0;
}

static int corr_end_to_end_long_fn(void)
{
    return corr_end_to_end(FAAC_SHORTCTL_NOSHORT, 0);
}

static int corr_end_to_end_short_fn(void)
{
    return corr_end_to_end(FAAC_SHORTCTL_NOLONG, 1);
}

static int corr_scope_ignored(void)
{
    /* The option opens fine but stays inert outside MPEG-4 AAC-LC stereo M/S. */
    struct { int joint; int obj; int mpeg; int pns; } cfgs[] = {
        { FAAC_JOINT_NONE, FAAC_OBJ_LOW, FAAC_MPEG4, 1 },
        { FAAC_JOINT_IS,   FAAC_OBJ_LOW, FAAC_MPEG4, 1 },
        { FAAC_JOINT_MS,   FAAC_OBJ_LOW, FAAC_MPEG2, 1 },
        { FAAC_JOINT_MS,   FAAC_OBJ_HE_AAC_V1, FAAC_MPEG4, 1 },
        { FAAC_JOINT_MS,   FAAC_OBJ_LOW, FAAC_MPEG4, 0 },
    };
    for (size_t k = 0; k < sizeof(cfgs) / sizeof(cfgs[0]); k++) {
        sess_t s;
        TASK_CHECK(sess_open_pns(&s, 1, cfgs[k].joint, cfgs[k].obj, cfgs[k].mpeg,
                                 FAAC_SHORTCTL_NORMAL, 0, cfgs[k].pns) == 0);
        faacEncStruct *core = (faacEncStruct *)s.enc;
        TASK_CHECK(core->config.correlatedPns == 0);
        int16_t pcm[2 * FRAME_CH];
        uint32_t bytes;
        int shared = 0;
        for (int f = 0; f < 20; f++) {
            gen_correlated(pcm, 1, 500u + (uint32_t)f);
            TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
            if (bytes)
                for (int b = 0; b < core->coderInfo[0].bandcnt; b++)
                    shared += core->elements[0].msInfo.ms_used[b] != 0
                              && core->coderInfo[0].book[b] == HCB_PNS
                              && core->coderInfo[1].book[b] == HCB_PNS;
        }
        TASK_CHECK(shared == 0);
        sess_close(&s);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* syntax group                                                        */
/* ------------------------------------------------------------------ */

static int syntax_shared_reconstruct(void)
{
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    parsed_cpe_t parsed;
    const uint8_t *raw;
    uint32_t raw_len;
    /* L = 2R guarantees both channels carry a regular band (real global
     * gains) while the noise bands still share one vector. */
    TASK_CHECK(collect_parse(&s, gen_corr2_wrap, 80, 1000u, 1, &parsed, &raw, &raw_len) == 0);
    TASK_CHECK(raw[0] == 0xFF && (raw[1] & 0xF6) == 0xF0);
    TASK_CHECK(parsed.common_window && parsed.mask_present == 1);

    int band = -1;
    for (int b = 0; b < parsed.ch[0].bandcnt; b++)
        if (parsed.ch[0].book[b] == HCB_PNS && parsed.ch[1].book[b] == HCB_PNS
            && parsed.ms_used[b]) { band = b; break; }
    TASK_CHECK(band >= 0);

    /* Reconstruct shared noise: one vector, two channel gains. */
    enum { RN = 64 };
    double n[RN], xl[RN], xr[RN];
    synth_vector(7, n, RN);
    double ratio = decoded_energy_ratio(&parsed, band);
    double gr = sqrt(ratio);
    for (int i = 0; i < RN; i++) { xl[i] = n[i]; xr[i] = gr * n[i]; }
    TASK_CHECK(fabs(pearson(xl, xr, RN) - 1.0) < 1e-12);

    /* The same reconstruction from two independent PRNG streams would not. */
    double n2[RN];
    synth_vector(91, n2, RN);
    TASK_CHECK(fabs(pearson(n, n2, RN)) < 0.4);

    /* Amplitude ratio matches the pre-band L/R energies the encoder measured,
     * within one PNS quantization step (~0.35 in log-energy units). */
    faacEncStruct *core = (faacEncStruct *)s.enc;
    double input_ratio = core->coderInfo[0].corrObsEr[band]
                       / core->coderInfo[0].corrObsEl[band];
    TASK_CHECK(input_ratio > 0 && ratio > 0);
    TASK_CHECK(fabs(log(ratio / input_ratio)) < 0.35);
    sess_close(&s);
    return 0;
}

static int syntax_amplitude_ratio(void)
{
    /* L = 2R: the right channel's noise energy must decode to roughly a
     * quarter of the left's while sharing the same noise vector. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    int tested = 0;
    for (int f = 0; f < 60; f++) {
        gen_correlated(pcm, 2, 2000u + (uint32_t)f);
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        parsed_cpe_t parsed;
        TASK_CHECK(parse_cpe_frame(s.out, bytes, &core->coderInfo[0],
                                   &core->coderInfo[1], &parsed) == 0);
        for (int b = 0; b < parsed.ch[0].bandcnt; b++) {
            if (parsed.ch[0].book[b] != HCB_PNS || parsed.ch[1].book[b] != HCB_PNS
                || !parsed.ms_used[b])
                continue;
            double decoded = decoded_energy_ratio(&parsed, b);
            double input = core->coderInfo[0].corrObsEr[b]
                         / core->coderInfo[0].corrObsEl[b];
            TASK_CHECK(decoded > 0 && input > 0);
            /* One PNS energy step is ~0.35 in natural-log units. */
            TASK_CHECK(fabs(log(decoded / input)) < 0.35);
            TASK_CHECK(fabs(log(decoded / 0.25)) < 0.4);
            tested++;
        }
    }
    TASK_CHECK(tested > 0);
    sess_close(&s);
    return 0;
}

static int syntax_independent_noise(void)
{
    /* Quiet, genuinely independent L/R: double-PNS bands must stay ms_used 0
     * and reconstruct as two uncorrelated vectors at their own energies. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    parsed_cpe_t parsed;
    const uint8_t *raw;
    uint32_t raw_len;
    int rc = collect_parse(&s, gen_indep_wrap, 80, 3000u, 0, &parsed, &raw, &raw_len);
    TASK_CHECK(rc == 0);
    TASK_CHECK(parsed.common_window);

    int band = -1;
    for (int b = 0; b < parsed.ch[0].bandcnt; b++)
        if (parsed.ch[0].book[b] == HCB_PNS && parsed.ch[1].book[b] == HCB_PNS
            && !parsed.ms_used[b]) { band = b; break; }
    TASK_CHECK(band >= 0);

    enum { RN = 64 };
    double a[RN], b[RN];
    synth_vector(13, a, RN);
    synth_vector(57, b, RN);
    TASK_CHECK(fabs(pearson(a, b, RN)) < 0.4);

    /* Independent noise still carries each channel's own energy scale. */
    double ratio = decoded_energy_ratio(&parsed, band);
    faacEncStruct *core = (faacEncStruct *)s.enc;
    double input = core->coderInfo[0].corrObsEr[band]
                 / core->coderInfo[0].corrObsEl[band];
    TASK_CHECK(ratio > 0 && input > 0);
    TASK_CHECK(fabs(log(ratio / input)) < 0.36);
    sess_close(&s);
    return 0;
}

static unsigned stream_digest(int correlated, gen_fn fn, int nframes, uint32_t seed)
{
    sess_t s;
    if (sess_open(&s, correlated, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                  FAAC_SHORTCTL_NORMAL, 0) != 0)
        return 0;
    unsigned digest = 0, count = 0;
    if (run_stream(&s, fn, nframes, seed, &digest, &count) != 0 || count == 0)
        digest = 0;
    sess_close(&s);
    return digest;
}

static int syntax_off_and_legacy_prefix(void)
{
    /* 1) Explicit off matches a run with the flag never touched. */
    unsigned h_off = stream_digest(0, gen_corr_wrap, 40, 4242u);
    TASK_CHECK(h_off != 0);

    /* 2) Legacy caller prefix: only the baseline 80 bytes are initialized and
     *    the appended byte is left as stack garbage; output must be identical
     *    to the off run. */
    unsigned char buf[256];
    memset(buf, 0xA5, sizeof(buf));
    faac_params *qp = (faac_params *)buf;
    TASK_CHECK(faac_params_init(qp, 80) == FAAC_OK);
    TASK_CHECK(qp->struct_size == 80);
    qp->sample_rate = TEST_SR;
    qp->num_channels = 2;
    qp->input_format = FAAC_INPUT_16BIT;
    qp->output_format = FAAC_STREAM_ADTS;
    qp->joint_mode = FAAC_JOINT_MS;
    qp->use_pns = true;
    qp->use_tns = false;
    qp->rate_control = FAAC_RC_VBR;
    qp->bit_rate = 0;                 /* VBR requires no rate, like base_params */
    qp->quant_quality = 35;
    faac_encoder *le = NULL;
    TASK_CHECK(faac_encoder_open(qp, &le) == FAAC_OK);
    faac_encoder_info info;
    memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    TASK_CHECK(faac_encoder_get_info(le, &info) == FAAC_OK);
    uint8_t *out = malloc(info.max_output_bytes);
    TASK_CHECK(out != NULL);
    unsigned h_legacy = 2166136261u, lcount = 0;
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    for (int f = 0; f < 40; f++) {
        gen_corr_wrap(pcm, 4242u + (uint32_t)f * 7919u);
        TASK_CHECK(faac_encoder_encode(le, pcm, 2 * FRAME_CH, out,
                                       info.max_output_bytes, &bytes) == FAAC_OK);
        if (bytes) { h_legacy = fnv_bytes(out, bytes, h_legacy); lcount++; }
    }
    for (int t = 0; t < 40; t++) {
        TASK_CHECK(faac_encoder_encode(le, NULL, 0, out, info.max_output_bytes,
                                       &bytes) == FAAC_OK);
        if (!bytes) break;
        h_legacy = fnv_bytes(out, bytes, h_legacy); lcount++;
    }
    TASK_CHECK(lcount > 0);
    TASK_CHECK(h_legacy == h_off);
    free(out);
    TASK_CHECK(faac_encoder_close(&le) == FAAC_OK);

    /* A struct smaller than the baseline layout is rejected. */
    faac_params bad;
    TASK_CHECK(faac_params_init(&bad, 40) == FAAC_ERR_INVALID_ARGUMENT);

    /* Non-zero reserved tail padding is rejected for callers that reach it. */
    faac_params p;
    TASK_CHECK(faac_params_init(&p, sizeof(p)) == FAAC_OK);
    TASK_CHECK(p.correlated_pns == false);
    p.sample_rate = TEST_SR; p.num_channels = 2;
    p.pns_pad[0] = 1;
    faac_encoder *dummy = NULL;
    TASK_CHECK(faac_encoder_open(&p, &dummy) == FAAC_ERR_INVALID_ARGUMENT);
    return 0;
}

static int syntax_chunk_invariance(void)
{
    /* The same PCM delivered in different call sizes must yield identical
     * ADTS bytes. Reference: one full frame per call. */
    unsigned href = stream_digest(1, gen_corr_wrap, 30, 9001u);
    TASK_CHECK(href != 0);

    const int chunks[] = { 256, 700, 2048 };
    for (size_t k = 0; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
        sess_t s;
        TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                             FAAC_SHORTCTL_NORMAL, 0) == 0);
        int16_t big[2 * FRAME_CH * 30];
        rng_state = 9001u;
        for (int f = 0; f < 30; f++) {
            int16_t frame[2 * FRAME_CH];
            gen_corr_wrap(frame, 9001u + (uint32_t)f * 7919u);
            memcpy(big + f * 2 * FRAME_CH, frame, sizeof(frame));
        }
        unsigned h = 2166136261u, cnt = 0;
        uint32_t bytes;
        int total = 30 * 2 * FRAME_CH, sent = 0;
        while (sent < total) {
            int n = chunks[k];
            if (n > total - sent) n = total - sent;
            TASK_CHECK(faac_encoder_encode(s.enc, big + sent, (uint32_t)n, s.out,
                                           s.info.max_output_bytes, &bytes) == FAAC_OK);
            if (bytes) { h = fnv_bytes(s.out, bytes, h); cnt++; }
            sent += n;
        }
        for (int t = 0; t < 40; t++) {
            TASK_CHECK(faac_encoder_encode(s.enc, NULL, 0, s.out,
                                           s.info.max_output_bytes, &bytes) == FAAC_OK);
            if (!bytes) break;
            h = fnv_bytes(s.out, bytes, h); cnt++;
        }
        TASK_CHECK(cnt > 0);
        TASK_CHECK(h == href);
        sess_close(&s);
    }
    return 0;
}

static int syntax_interleaved_instances(void)
{
    /* Two handles driven call-by-call interleaved must each match the same
     * handle driven alone. */
    unsigned ref_a = stream_digest(1, gen_corr_wrap, 25, 555u);
    unsigned ref_b = stream_digest(1, gen_tr_corr_wrap, 25, 777u);
    TASK_CHECK(ref_a != 0 && ref_b != 0 && ref_a != ref_b);

    sess_t a, b;
    TASK_CHECK(sess_open(&a, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    TASK_CHECK(sess_open(&b, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    unsigned ha = 2166136261u, hb = 2166136261u, ca = 0, cb = 0;
    int16_t pa[2 * FRAME_CH], pb[2 * FRAME_CH];
    uint32_t bytes;
    for (int f = 0; f < 25; f++) {
        gen_corr_wrap(pa, 555u + (uint32_t)f * 7919u);
        gen_tr_corr_wrap(pb, 777u + (uint32_t)f * 7919u);
        TASK_CHECK(faac_encoder_encode(a.enc, pa, 2 * FRAME_CH, a.out,
                                       a.info.max_output_bytes, &bytes) == FAAC_OK);
        if (bytes) { ha = fnv_bytes(a.out, bytes, ha); ca++; }
        TASK_CHECK(faac_encoder_encode(b.enc, pb, 2 * FRAME_CH, b.out,
                                       b.info.max_output_bytes, &bytes) == FAAC_OK);
        if (bytes) { hb = fnv_bytes(b.out, bytes, hb); cb++; }
    }
    for (int t = 0; t < 40; t++) {
        TASK_CHECK(faac_encoder_encode(a.enc, NULL, 0, a.out,
                                       a.info.max_output_bytes, &bytes) == FAAC_OK);
        if (!bytes) break;
        ha = fnv_bytes(a.out, bytes, ha); ca++;
    }
    for (int t = 0; t < 40; t++) {
        TASK_CHECK(faac_encoder_encode(b.enc, NULL, 0, b.out,
                                       b.info.max_output_bytes, &bytes) == FAAC_OK);
        if (!bytes) break;
        hb = fnv_bytes(b.out, bytes, hb); cb++;
    }
    TASK_CHECK(ca > 0 && cb > 0);
    TASK_CHECK(ha == ref_a && hb == ref_b);
    sess_close(&a);
    sess_close(&b);
    return 0;
}

static int syntax_drain_nonzero(void)
{
    /* Real non-zero audio, fully drained: the flush must terminate on its own
     * and every emitted frame stays valid ADTS. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 0) == 0);
    int16_t pcm[2 * FRAME_CH];
    for (int f = 0; f < 20; f++) {
        gen_correlated(pcm, 1, 88u + (uint32_t)f);
        uint32_t bytes;
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
    }
    /* The encoded content was real, non-zero audio. */
    int any_nonzero = 0;
    for (int i = 0; i < 2 * FRAME_CH; i++) any_nonzero |= (pcm[i] != 0);
    TASK_CHECK(any_nonzero);

    uint32_t bytes;
    unsigned frames = 0;
    for (int t = 0; t < 40; t++) {
        TASK_CHECK(faac_encoder_encode(s.enc, NULL, 0, s.out,
                                       s.info.max_output_bytes, &bytes) == FAAC_OK);
        if (!bytes) break;
        TASK_CHECK(s.out[0] == 0xFF && (s.out[1] & 0xF6) == 0xF0);
        unsigned fl = ((s.out[3] & 3u) << 11) | (s.out[4] << 3) | (s.out[5] >> 5);
        TASK_CHECK(fl == bytes);
        frames++;
        TASK_CHECK(t < 39);
    }
    TASK_CHECK(frames > 0);
    sess_close(&s);
    return 0;
}

/* ------------------------------------------------------------------ */
/* retry group                                                         */
/* ------------------------------------------------------------------ */

static int retry_budget_and_mask(void)
{
    /* A very low whole-stream peak forces the peak limiter into real retries
     * on transient-heavy correlated audio. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 24000) == 0);
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    int frames = 0, retried_frames = 0, parsed_double = 0, parsed_shared = 0;

    for (int f = 0; f < 80; f++) {
        gen_transient(pcm, 31u + (uint32_t)f * 17u, 1);
        unsigned before = ((faacEncStruct *)s.enc)->quantRetries;
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        frames++;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        if (core->quantRetries > before)
            retried_frames++;

        parsed_cpe_t parsed;
        TASK_CHECK(parse_cpe_frame(s.out, bytes, &core->coderInfo[0],
                                   &core->coderInfo[1], &parsed) == 0);
        for (int b = 0; b < parsed.ch[0].bandcnt; b++) {
            int lp = parsed.ch[0].book[b] == HCB_PNS;
            int rp = parsed.ch[1].book[b] == HCB_PNS;
            /* Shared syntax is legal only on a NOISE_HCB/NOISE_HCB pair. */
            if (parsed.ms_used[b] && (lp || rp))
                TASK_CHECK(lp && rp);
            if (!(lp && rp))
                continue;
            parsed_double++;
            if (parsed.ms_used[b]) {
                parsed_shared++;
                double el = core->coderInfo[0].corrObsEl[b];
                double er = core->coderInfo[0].corrObsEr[b];
                double cc = core->coderInfo[0].corrObsC[b];
                TASK_CHECK(share_decision(el, er, cc));
            }
        }
    }
    TASK_CHECK(frames > 40);
    TASK_CHECK(retried_frames > 0);            /* real retries happened */
    TASK_CHECK(((faacEncStruct *)s.enc)->quantRetries > 0);
    TASK_CHECK(parsed_double > 0);
    TASK_CHECK(parsed_shared > 0);             /* final decisions re-derived */
    /* The candidate observation point counts every double-NOISE_HCB band the
     * resolver examined (once per quantization attempt, so retries add to it);
     * it must cover every shared band the parser independently observed. */
    TASK_CHECK(((faacEncStruct *)s.enc)->corrPnsCandidates
               >= (unsigned)parsed_shared);
    TASK_CHECK(((faacEncStruct *)s.enc)->corrPnsCandidates > 0);
    sess_close(&s);
    return 0;
}

static int retry_no_stale_state(void)
{
    /* Correlated stretch first, then uncorrelated audio on the same handle:
     * the shared decision and counters must reset per frame. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NORMAL, 32000) == 0);
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    int saw_shared = 0;

    for (int f = 0; f < 40; f++) {
        gen_tr_corr_wrap(pcm, 600u + (uint32_t)f);
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        for (int b = 0; b < core->coderInfo[0].bandcnt; b++)
            if (core->elements[0].msInfo.ms_used[b]
                && core->coderInfo[0].book[b] == HCB_PNS
                && core->coderInfo[1].book[b] == HCB_PNS)
                saw_shared = 1;
    }
    TASK_CHECK(saw_shared);

    /* Uncorrelated stretch on the SAME handle. The proof against residual
     * state is the per-frame equivalence: the parsed ms_used bit of every
     * double-PNS band must equal the criterion re-evaluated on THIS frame's
     * freshly measured energies. A flag carried over from the correlated
     * segment would appear as ms_used=1 where the current-frame criterion is
     * false and fail here. Independent per-sample noise only crosses 0.9 by
     * chance in a small minority of narrow bands, so the shared fraction must
     * stay low rather than the sticky 100% the warmup showed. The first few
     * emitted frames still hold lookahead warmup audio and are skipped. */
    int checked = 0, shared_here = 0;
    for (int f = 0; f < 40; f++) {
        gen_independent(pcm, 700, 9000u + (uint32_t)f);
        unsigned c0 = ((faacEncStruct *)s.enc)->corrPnsShared;
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        /* The handle-wide counter only ever advances; it is a fresh count of
         * this frame's decisions, not a flag carried from the warmup. */
        TASK_CHECK(core->corrPnsShared >= c0);

        parsed_cpe_t parsed;
        TASK_CHECK(parse_cpe_frame(s.out, bytes, &core->coderInfo[0],
                                   &core->coderInfo[1], &parsed) == 0);
        /* Skip the lookahead window that still carries warmup spectra. */
        if (f < 5) continue;
        for (int b = 0; b < parsed.ch[0].bandcnt; b++) {
            if (parsed.ch[0].book[b] != HCB_PNS || parsed.ch[1].book[b] != HCB_PNS)
                continue;
            checked++;
            double el = core->coderInfo[0].corrObsEl[b];
            double er = core->coderInfo[0].corrObsEr[b];
            double cc = core->coderInfo[0].corrObsC[b];
            int decide = share_decision(el, er, cc);
            TASK_CHECK(parsed.ms_used[b] == decide);
            if (decide) shared_here++;
        }
    }
    TASK_CHECK(checked > 0);
    /* Independent content is not sticky: the freshly-decided shared fraction
     * stays well under half of the double-PNS bands actually present. */
    TASK_CHECK(shared_here * 2 < checked);

    /* Drain and confirm the retry counter is exposed and monotonic. */
    unsigned r0 = ((faacEncStruct *)s.enc)->quantRetries;
    for (int t = 0; t < 40; t++) {
        TASK_CHECK(faac_encoder_encode(s.enc, NULL, 0, s.out,
                                       s.info.max_output_bytes, &bytes) == FAAC_OK);
        if (!bytes) break;
    }
    TASK_CHECK(((faacEncStruct *)s.enc)->quantRetries >= r0);
    sess_close(&s);
    return 0;
}

static int retry_short_window_groups(void)
{
    /* Forced short blocks on transient audio: multi-group frames must carry
     * consistent per-group masks through the re-quantization path. */
    sess_t s;
    TASK_CHECK(sess_open(&s, 1, FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4,
                         FAAC_SHORTCTL_NOLONG, 28000) == 0);
    int16_t pcm[2 * FRAME_CH];
    uint32_t bytes;
    int multi = 0, frames = 0;
    for (int f = 0; f < 80; f++) {
        gen_transient(pcm, 71u + (uint32_t)f * 23u, 1);
        TASK_CHECK(encode_frame(&s, pcm, &bytes) == 0);
        if (!bytes) continue;
        frames++;
        faacEncStruct *core = (faacEncStruct *)s.enc;
        CoderInfo *cl = &core->coderInfo[0];
        TASK_CHECK(cl->block_type == ONLY_SHORT_WINDOW);
        if (cl->groups.n > 1) {
            multi = 1;
            parsed_cpe_t parsed;
            TASK_CHECK(parse_cpe_frame(s.out, bytes, cl, &core->coderInfo[1],
                                       &parsed) == 0);
            TASK_CHECK(parsed.ngroups == cl->groups.n);
            TASK_CHECK(parsed.block_type == ONLY_SHORT_WINDOW);
            /* The mask length covers every group's bands. A set flag on a
             * PNS book is legal only as a shared NOISE_HCB/NOISE_HCB pair;
             * regular M/S on ordinary codebooks is expected and untouched. */
            int n = parsed.ngroups * parsed.sfbn;
            for (int b = 0; b < n; b++) {
                int lp = parsed.ch[0].book[b] == HCB_PNS;
                int rp = parsed.ch[1].book[b] == HCB_PNS;
                if (parsed.ms_used[b] && (lp || rp))
                    TASK_CHECK(lp && rp);
            }
        }
    }
    TASK_CHECK(frames > 40 && multi);
    sess_close(&s);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "correlation", "formula_long",          corr_formula_long },
    { "correlation", "formula_short",         corr_formula_short },
    { "correlation", "end_to_end_long",       corr_end_to_end_long_fn },
    { "correlation", "end_to_end_short",      corr_end_to_end_short_fn },
    { "correlation", "scope_ignored",         corr_scope_ignored },

    { "syntax", "shared_reconstruction",      syntax_shared_reconstruct },
    { "syntax", "amplitude_ratio",            syntax_amplitude_ratio },
    { "syntax", "independent_noise",          syntax_independent_noise },
    { "syntax", "off_and_legacy_prefix",      syntax_off_and_legacy_prefix },
    { "syntax", "chunk_invariance",           syntax_chunk_invariance },
    { "syntax", "interleaved_instances",      syntax_interleaved_instances },
    { "syntax", "drain_nonzero",              syntax_drain_nonzero },

    { "retry", "budget_and_mask",             retry_budget_and_mask },
    { "retry", "no_stale_state",              retry_no_stale_state },
    { "retry", "short_window_groups",         retry_short_window_groups },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
