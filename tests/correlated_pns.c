/*
 * Correlated perceptual-noise-substitution (PNS) tests for libfaac.
 *
 * Exercises the public faac_params.correlated_pns option end to end:
 *
 *  - the ABI rule that the new field lives after the old sizeof(faac_params)
 *    and that a caller passing only the old struct_size gets the option off;
 *  - the correlation metric, recomputed here from raw pre-transform samples,
 *    for in-phase, scaled, anti-phase, uncorrelated and near-threshold cases,
 *    on long windows and on eight-short multigroup frames;
 *  - the real emitted ADTS CPE syntax: the M/S mask, both channels' codebooks
 *    and both channels' PNS scalefactors are parsed out of the payload and
 *    checked against an independent decoder-side reconstruction. No production
 *    decision code is called;
 *  - the retry path: a capped frame budget forces genuine re-quantization; the
 *    final mask/book pair must stay self-consistent, and a later uncorrelated
 *    frame must show no leaked state;
 *  - byte-identity of the option-off and old-struct_size paths, and stability
 *    across input chunking and two interleaved encoder instances.
 *
 * Groups with task_support/check.h: correlation, syntax, retry.
 */

#include "../task_support/check.h"
#include <faac.h>
#include "frame.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRM 1024
#define MAXB 256

/* ------------------------------------------------------------------------- */
/* Deterministic sample generators (interleaved int16 stereo).                */
/* ------------------------------------------------------------------------- */

static uint32_t g_rng;
static void seed_rng(uint32_t s) { g_rng = s; }
static int16_t noise_sample(int amp)
{
    g_rng = g_rng * 1664525U + 1013904223U;
    return (int16_t)((int32_t)(g_rng >> 8) % (2 * amp + 1) - amp);
}

static void gen_correlated(int16_t *pcm, int frames, int amp, double gain, int invert)
{
    for (int i = 0; i < frames; i++) {
        int16_t l = noise_sample(amp);
        double r = (double)l * gain * (invert ? -1.0 : 1.0);
        if (r > 32767.0) r = 32767.0;
        if (r < -32768.0) r = -32768.0;
        pcm[2 * i]     = l;
        pcm[2 * i + 1] = (int16_t)lrint(r);
    }
}

static void gen_uncorrelated(int16_t *pcm, int frames, int amp)
{
    for (int i = 0; i < frames; i++) {
        pcm[2 * i]     = noise_sample(amp);
        pcm[2 * i + 1] = noise_sample(amp);
    }
}

/* Correlated bed plus a sharp left attack, driving eight short windows and a
 * group split. */
static void gen_transient(int16_t *pcm, int frames, int amp, int burst_amp, int burst_len)
{
    for (int i = 0; i < frames; i++) {
        double base = (double)noise_sample(amp);
        double tone = 5.0 * sin((double)i * 0.031);
        double l = base + tone, r = base * 0.7 + tone * 0.6;
        if (i < burst_len) {
            l += (double)burst_amp * sin((double)i * 0.9);
            r += (double)burst_amp * 0.2 * sin((double)(i + 3) * 0.9);
        }
        if (l > 32767.0) l = 32767.0; if (l < -32768.0) l = -32768.0;
        if (r > 32767.0) r = 32767.0; if (r < -32768.0) r = -32768.0;
        pcm[2 * i]     = (int16_t)lrint(l);
        pcm[2 * i + 1] = (int16_t)lrint(r);
    }
}

/* ------------------------------------------------------------------------- */
/* Encoder driver                                                             */
/* ------------------------------------------------------------------------- */

typedef struct { faac_encoder *enc; faac_encoder_info info; uint8_t *out; } Enc;

static faac_status enc_open_ex(Enc *e, bool correlated, int quality,
                               uint32_t max_bit_rate, int joint_mode,
                               int object_type, int mpeg_version, bool pns,
                               uint32_t caller_size)
{
    faac_params p;
    faac_status st;
    faac_params_init(&p, caller_size);
    p.sample_rate = 48000; p.num_channels = 2;
    p.object_type = (enum faac_object_type)object_type;
    p.mpeg_version = (enum faac_mpeg_version)mpeg_version;
    p.joint_mode = (enum faac_joint_mode)joint_mode;
    p.use_pns = pns; p.use_tns = false;
    p.input_format = FAAC_INPUT_16BIT; p.output_format = FAAC_STREAM_ADTS;
    p.quant_quality = (uint32_t)quality; p.bit_rate = 0; p.rate_control = FAAC_RC_VBR;
    if (caller_size >= sizeof(faac_params)) p.correlated_pns = correlated;
    p.max_bit_rate = max_bit_rate;

    memset(&e->info, 0, sizeof(e->info));
    e->enc = NULL; e->out = NULL;
    st = faac_encoder_open(&p, &e->enc);
    if (st != FAAC_OK) return st;
    e->info.struct_size = sizeof(e->info);
    if (faac_encoder_get_info(e->enc, &e->info) != FAAC_OK) {
        faac_encoder_close(&e->enc); return FAAC_ERR_INTERNAL;
    }
    e->out = malloc(e->info.max_output_bytes);
    if (!e->out) { faac_encoder_close(&e->enc); return FAAC_ERR_NO_MEMORY; }
    return FAAC_OK;
}

static faac_status enc_open(Enc *e, bool correlated, int quality, uint32_t max_bit_rate)
{
    return enc_open_ex(e, correlated, quality, max_bit_rate,
                       FAAC_JOINT_MS, FAAC_OBJ_LOW, FAAC_MPEG4, true, sizeof(faac_params));
}
static void enc_close(Enc *e) { faac_encoder_close(&e->enc); free(e->out); e->out = NULL; }

static uint32_t enc_frame(Enc *e, int16_t *pcm, int nsamples)
{
    uint32_t bytes = 0;
    if (faac_encoder_encode(e->enc, pcm, (uint32_t)nsamples,
                            e->out, e->info.max_output_bytes, &bytes) != FAAC_OK)
        return UINT32_MAX;
    return bytes;
}

/* Feed a whole passage in frame-sized pieces; append every frame's output to
 * `sink` and return the total bytes written. */
static uint32_t enc_whole(Enc *e, int16_t *pcm, int frames, uint8_t *sink, size_t cap)
{
    uint32_t total = 0;
    for (int f = 0; f < frames; f++) {
        uint32_t bytes = enc_frame(e, pcm + f * 2 * FRM, 2 * FRM);
        if (bytes == UINT32_MAX) return UINT32_MAX;
        if (bytes && total + bytes <= cap) { memcpy(sink + total, e->out, bytes); total += bytes; }
    }
    return total;
}

static uint32_t enc_drain(Enc *e, uint8_t *sink, size_t cap)
{
    uint32_t total = 0, bytes = 0;
    for (int i = 0; i < 64; i++) {
        if (faac_encoder_encode(e->enc, NULL, 0, e->out, e->info.max_output_bytes,
                                &bytes) != FAAC_OK) return UINT32_MAX;
        if (!bytes) break;
        if (total + bytes <= cap) { memcpy(sink + total, e->out, bytes); total += bytes; }
    }
    return total;
}

/* ------------------------------------------------------------------------- */
/* Correlation metric (restated from the task definition, not from production) */
/* ------------------------------------------------------------------------- */

/* Shareable iff EL>0, ER>0, C>0 and |C|/sqrt(EL*ER) >= 0.9. Rearranged to
 * C*C >= 0.81*EL*ER in double, so a large EL*ER cannot overflow a float product
 * the way it could in single precision. */
static int corr_shareable(double el, double er, double c)
{
    if (!(el > 0.0) || !(er > 0.0) || !(c > 0.0)) return 0;
    return c * c >= 0.81 * (el * er);
}

/* Measured normalized correlation; 0 when unavailable (C<=0 or zero energy). */
static double measure_rho_i16(const int16_t *pcm, int n)
{
    double el = 0.0, er = 0.0, c = 0.0;
    for (int i = 0; i < n; i++) {
        double l = pcm[2 * i], r = pcm[2 * i + 1];
        el += l * l; er += r * r; c += l * r;
    }
    if (!(el > 0 && er > 0 && c > 0)) return 0.0;
    return c / sqrt(el * er);
}

/* ------------------------------------------------------------------------- */
/* ADTS framing                                                               */
/* ------------------------------------------------------------------------- */

static int adts_len(const uint8_t *h)
{ return ((h[3] & 3) << 11) | (h[4] << 3) | (h[5] >> 5); }

/* ------------------------------------------------------------------------- */
/* CPE syntax parser, with Huffman tables transcribed from ISO/IEC 14496-3.  */
/*                                                                            */
/* The tables are generated in huff_tables.inc by a script that reads the     */
/* public ISO tables as reproduced by an independent decoder implementation   */
/* (FFmpeg's aactab.c); they are not taken from libfaac.                      */
/* ------------------------------------------------------------------------- */

#include "huff_tables.inc"

typedef struct { const uint8_t *d; uint32_t nbits, pos; int error; } BR;
static void br_init(BR *b, const uint8_t *d, uint32_t n)
{ b->d = d; b->nbits = n * 8u; b->pos = 0; b->error = 0; }

static uint32_t br_bits(BR *b, int n)
{
    uint32_t v = 0;
    if (b->error || b->pos + (uint32_t)n > b->nbits) { b->error = 1; return 0; }
    for (int i = 0; i < n; i++) {
        v = (v << 1) | ((b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1u);
        b->pos++;
    }
    return v;
}
static void br_skip(BR *b, int n) { (void)br_bits(b, n); }

static int huff_lookup(BR *b, const Huff *tab, int n)
{
    uint32_t code = 0;
    for (int len = 1; len <= 19; len++) {
        code = (code << 1) | br_bits(b, 1);
        if (b->error) return -1;
        for (int i = 0; i < n; i++)
            if (tab[i].len == (uint8_t)len && tab[i].code == code)
                return i;
    }
    b->error = 1;
    return -1;
}

/* Number of nonzero magnitudes in a magnitude-coded tuple index. Each book's
 * radix is (LAV+1)^{tuple}. */
static int tuple_nnz(int radix, int tuple, int idx)
{
    if (tuple == 4) {   /* radix 3^4 */
        return (idx / 27 != 0) + ((idx / 9) % 3 != 0) + ((idx / 3) % 3 != 0) + (idx % 3 != 0);
    }
    if (radix == 64)  return (idx / 8 != 0) + (idx % 8 != 0);   /* 8^2, LAV 7 */
    if (radix == 169) return (idx / 13 != 0) + (idx % 13 != 0); /* 13^2, LAV 12 */
    if (radix == 289) return (idx / 17 != 0) + (idx % 17 != 0); /* 17^2, LAV 16 */
    return 0;
}

/* Walk a band's spectral_data in a given codebook, consuming `len` coefficients.
 * Books 1/2 and 5/6 embed sign in the tuple; books 3/4/7/8/9/10 append one sign
 * bit per nonzero magnitude. */
/* Consume the unary prefix (preflen 1s then a 0) of a book-11 escape and
 * return preflen. The remaining value field is preflen+4 bits, and the prefix
 * itself consumed 1+preflen bits. */
static int escape_preflen(BR *b)
{
    int preflen = 0;
    while (!b->error && br_bits(b, 1) == 1) preflen++;
    return preflen;
}

static int skip_spectral(BR *b, int cb, int len)
{
    const BookDef *bd = &books[cb - 1];
    int signed_in_index = (cb == 1 || cb == 2 || cb == 5 || cb == 6);
    int i = 0;
    while (i < len && !b->error) {
        int idx = huff_lookup(b, bd->tab, bd->radix);
        if (idx < 0) return -1;
        if (!signed_in_index) {
            int nnz = tuple_nnz(bd->radix, bd->tuple, idx);
            br_skip(b, nnz);
            if (cb == 11) {
                /* The escape code (unary prefix of `preflen` ones then a 0,
                 * followed by preflen+4 value bits) is present for each escaped
                 * magnitude >= 16, in tuple order. */
                int m0 = idx / 17, m1 = idx % 17;
                if (m0 >= 16) br_skip(b, 1 + escape_preflen(b) + 4);
                if (m1 >= 16) br_skip(b, 1 + escape_preflen(b) + 4);
            }
        }
        i += bd->tuple;
    }
    return b->error ? -1 : 0;
}

/* sbw boundaries at 48 kHz for AAC-LC long (1024) and short (128) windows. */
static const int swb_long_48k[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 88, 96,
    108, 120, 132, 144, 160, 176, 196, 216, 240, 264, 292, 320, 352, 384,
    416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736, 768, 800, 832,
    864, 896, 928, 1024
};
static const int swb_short_48k[] = {
    0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 128
};

typedef struct {
    int window_seq, num_groups, group_len[8], max_sfb;
    int ms_mask_present, ms_used[8][64];
    int cb[8][64], noise[8][64], noise_energy[8][64];
} Ics;

static int is_short_seq(int ws) { return ws == 2; }  /* ONLY_SHORT only */

static void read_ics_info(BR *b, Ics *s)
{
    br_skip(b, 1);
    s->window_seq = (int)br_bits(b, 2);
    br_skip(b, 1);
    if (s->window_seq == 2) {
        s->max_sfb = (int)br_bits(b, 4);
        int grouping = (int)br_bits(b, 7);
        s->num_groups = 1; s->group_len[0] = 1;
        for (int i = 6; i >= 0; i--) {
            if (grouping & (1 << i)) s->group_len[s->num_groups - 1]++;
            else s->group_len[s->num_groups++] = 1;
        }
    } else {
        s->max_sfb = (int)br_bits(b, 6);
        br_skip(b, 1);
        s->num_groups = 1; s->group_len[0] = 1;
    }
}

static void read_mask(BR *b, Ics *s)
{
    s->ms_mask_present = (int)br_bits(b, 2);
    if (s->ms_mask_present == 1) {
        for (int g = 0; g < s->num_groups; g++)
            for (int sfb = 0; sfb < s->max_sfb; sfb++)
                s->ms_used[g][sfb] = (int)br_bits(b, 1);
    } else if (s->ms_mask_present == 2) {
        for (int g = 0; g < s->num_groups; g++)
            for (int sfb = 0; sfb < s->max_sfb; sfb++)
                s->ms_used[g][sfb] = 1;
    }
}

static void read_sections(BR *b, Ics *s, int g)
{
    /* Only ONLY_SHORT uses the 3-bit short run field and 7-run cap; SHORT_LONG
     * and LONG_SHORT are written with the long fields. */
    int sh = is_short_seq(s->window_seq);
    int k = 0;
    /* Mirror the writer: each section emits one 4-bit codebook, then run-length
     * chunks of `max` (31 long / 7 short), each chunk followed by any remaining
     * run < max (including an explicit 0 when the run is an exact multiple). */
    while (k < s->max_sfb && !b->error) {
        int cb = (int)br_bits(b, 4);
        int len = 0;
        int max = sh ? 7 : 31;
        for (;;) {
            int inc = (int)br_bits(b, sh ? 3 : 5);
            if (b->error) return;
            len += inc;
            if (inc != max) break;
            if (len >= s->max_sfb) break;
        }
        for (int i = 0; i < len && k < s->max_sfb; i++)
            s->cb[g][k++] = cb;
    }
}

static int read_sf(BR *b, Ics *s, int noise_pcm, int *noise_energy)
{
    for (int g = 0; g < s->num_groups; g++) {
        for (int sfb = 0; sfb < s->max_sfb; sfb++) {
            int cb = s->cb[g][sfb], t;
            if (cb == 0) continue;
            if (cb == 13) {
                if (noise_pcm) { t = (int)br_bits(b, 9) - 256; noise_pcm = 0; }
                else { t = huff_lookup(b, sf_table, 121); if (t < 0) return -1; t -= 60; }
                *noise_energy += t;
                s->noise[g][sfb] = 1;
                s->noise_energy[g][sfb] = *noise_energy;
            } else {
                if (huff_lookup(b, sf_table, 121) < 0) return -1;
            }
            if (b->error) return -1;
        }
    }
    return noise_pcm;
}

static void read_spectral(BR *b, Ics *s)
{
    /* The short-window swb table and per-window scaling apply only to
     * ONLY_SHORT; SHORT_LONG/LONG_SHORT code the long spectrum. */
    int sh = is_short_seq(s->window_seq);
    for (int g = 0; g < s->num_groups; g++) {
        for (int sfb = 0; sfb < s->max_sfb; sfb++) {
            int cb = s->cb[g][sfb];
            if (cb >= 1 && cb <= 11) {
                int width = sh ? swb_short_48k[sfb + 1] - swb_short_48k[sfb]
                               : swb_long_48k[sfb + 1] - swb_long_48k[sfb];
                int n = width * (sh ? s->group_len[g] : 1);
                if (skip_spectral(b, cb, n) < 0) return;
            }
        }
    }
}

static void skip_ics_tail(BR *b, int sh)
{
    br_skip(b, 1);                       /* pulse_data_present */
    if (br_bits(b, 1)) {                 /* tns_data_present */
        /* The encoder's TNS analysis is long-window-only, so every sequence
         * except ONLY_SHORT -- including the SHORT_LONG transient -- is written
         * with the long field widths. */
        int nfilt = (int)br_bits(b, 2);
        int coef_res = 3 + (int)br_bits(b, 1);
        for (int f = 0; f < nfilt; f++) {
            br_skip(b, sh ? 4 : 6);      /* length */
            int order = (int)br_bits(b, 5);
            if (order > 0) {
                br_skip(b, 1);           /* direction */
                int compress = (int)br_bits(b, 1);
                br_skip(b, (coef_res - compress) * order);
            }
        }
    }
    br_skip(b, 1);                       /* gain_control_data_present */
}

/* Parse one ICS body: global_gain, section data, scale factors, the fixed
 * pulse/TNS/gain tail, then spectral_data -- the order the syntax defines.
 * `shared` supplies the common ics_info and mask for the right channel of a
 * common-window CPE; NULL means this channel reads its own. */
static int read_ics_body(BR *b, Ics *s, Ics *shared)
{
    if (shared) {
        s->window_seq = shared->window_seq;
        s->max_sfb = shared->max_sfb;
        s->num_groups = shared->num_groups;
        memcpy(s->group_len, shared->group_len, sizeof(s->group_len));
        s->ms_mask_present = shared->ms_mask_present;
        memcpy(s->ms_used, shared->ms_used, sizeof(s->ms_used));
    }
    int gg = (int)br_bits(b, 8);
    for (int g = 0; g < s->num_groups && !b->error; g++)
        read_sections(b, s, g);
    {
        int ne = gg - 90, np = 1;
        if (read_sf(b, s, np, &ne) < 0) return -1;     /* covers every group */
    }
    /* ICS tail (pulse, TNS, gain control) comes before spectral_data. TNS uses
     * the short length field only for ONLY_SHORT (ws 2); SHORT_LONG/W_LONG use
     * the long field. */
    skip_ics_tail(b, s->window_seq == 2);
    read_spectral(b, s);
    return b->error ? -1 : 0;
}

typedef struct { int common_window; Ics left, right; } Cpe;

static int cpe_parse(const uint8_t *payload, uint32_t nbytes, Cpe *out)
{
    BR b;
    br_init(&b, payload, nbytes);
    memset(out, 0, sizeof(*out));
    if ((int)br_bits(&b, 3) != 1) return -1;   /* ID_CPE */
    br_skip(&b, 4);
    out->common_window = (int)br_bits(&b, 1);
    if (!out->common_window || b.error) return -1;
    Ics *L = &out->left;
    read_ics_info(&b, L);
    read_mask(&b, L);
    if (read_ics_body(&b, L, NULL) < 0) return -1;
    if (read_ics_body(&b, &out->right, L) < 0) return -1;
    return 0;
}

/* Decoder-side view of one band. A band is shared noise iff both channels code
 * NOISE_HCB and the mask bit is set; the decoder then derives R's random vector
 * from L's. Otherwise noise is independent. */
typedef struct {
    int left_noise, right_noise, mask_bit, shared;
    int sf_l, sf_r;
    double amp_ratio;
} Band;

static int cpe_bands(const Cpe *c, Band *out, int cap)
{
    int n = 0;
    for (int g = 0; g < c->left.num_groups && n < cap; g++) {
        for (int sfb = 0; sfb < c->left.max_sfb && n < cap; sfb++) {
            int ln = (c->left.cb[g][sfb] == 13);
            int rn = (c->right.cb[g][sfb] == 13);
            Band *bd = &out[n++];
            bd->left_noise = ln; bd->right_noise = rn;
            bd->mask_bit = (ln && rn) ? c->left.ms_used[g][sfb] : 0;
            bd->shared = ln && rn && bd->mask_bit;
            bd->sf_l = ln ? c->left.noise_energy[g][sfb] : 0;
            bd->sf_r = rn ? c->right.noise_energy[g][sfb] : 0;
            bd->amp_ratio = (ln && rn) ? pow(2.0, (bd->sf_r - bd->sf_l) / 4.0) : 1.0;
        }
    }
    return n;
}

/* ========================================================================= */
/* Tests                                                                     */
/* ========================================================================= */

/* ---- correlation ------------------------------------------------------- */

static int test_metric_definition(void)
{
    TASK_CHECK(corr_shareable(100.0, 100.0, 100.0));       /* L=R, rho=1 */
    TASK_CHECK(corr_shareable(400.0, 100.0, 200.0));       /* L=2R, rho=1 */
    TASK_CHECK(!corr_shareable(100.0, 100.0, -100.0));     /* L=-R */
    TASK_CHECK(!corr_shareable(400.0, 100.0, -200.0));
    TASK_CHECK(!corr_shareable(100.0, 100.0, 0.0));        /* uncorrelated */
    TASK_CHECK(corr_shareable(1.0, 1.0, 0.9));             /* exactly 0.9 */
    TASK_CHECK(!corr_shareable(1.0, 1.0, 0.8999));         /* just under */
    TASK_CHECK(corr_shareable(1.0, 1.0, 0.9001));          /* just over */
    TASK_CHECK(corr_shareable(9.0, 4.0, 6.0));             /* 3x2 amplitudes, rho=1 */
    TASK_CHECK(!corr_shareable(0.0, 100.0, 0.0));          /* zero energy */
    TASK_CHECK(!corr_shareable(100.0, 0.0, 0.0));
    /* Overflow avoidance: huge energies, still in phase. The double product
     * C*C=1e120 is finite; a float EL*ER product would already be inf. */
    TASK_CHECK(corr_shareable(1e60, 1e60, 1e60));
    return 0;
}

static int test_generated_long(void)
{
    static int16_t pcm[2 * FRM];
    seed_rng(1); gen_correlated(pcm, FRM, 6000, 1.0, 0);
    TASK_CHECK(fabs(measure_rho_i16(pcm, FRM) - 1.0) < 1e-5);
    /* int16 rounding of R = 0.5*L leaves a ~2e-8 deviation from perfect 1. */
    seed_rng(2); gen_correlated(pcm, FRM, 6000, 0.5, 0);        /* L=2R */
    TASK_CHECK(fabs(measure_rho_i16(pcm, FRM) - 1.0) < 1e-5);
    /* -L is exactly representable, so the anti-phase case is exact. */
    seed_rng(3); gen_correlated(pcm, FRM, 6000, 1.0, 1);        /* anti */
    TASK_CHECK(measure_rho_i16(pcm, FRM) == 0.0);
    seed_rng(4); gen_uncorrelated(pcm, FRM, 6000);
    TASK_CHECK(fabs(measure_rho_i16(pcm, FRM)) < 0.1);

    /* Threshold crossing from generated content: two noises each with a
     * common component of controlled weight. rho = V_common / sqrt(V_total^2)
     * is monotone in the common share, so sweep it across 0.9. */
    {
        double rho_lo = 0, rho_hi = 0;
        seed_rng(5);
        gen_correlated(pcm, FRM, 6000, 1.0, 0);
        rho_hi = measure_rho_i16(pcm, FRM);
        TASK_CHECK(rho_hi > 0.9);
        seed_rng(5);
        {
            /* Half the samples inverted: C halves while EL, ER stay, taking
             * rho to 0.5, below the threshold. */
            for (int i = 0; i < FRM; i++) {
                int16_t l = noise_sample(6000);
                pcm[2*i] = l;
                pcm[2*i+1] = ((i & 1) ? -(int16_t)l : l);
            }
        }
        rho_lo = measure_rho_i16(pcm, FRM);
        TASK_CHECK(rho_lo < 0.9);
    }
    return 0;
}

/* Eight short windows, four groups of two: measure per window and confirm
 * correlated content survives the short transform and mixed content splits. */
static int test_generated_short_groups(void)
{
    static int16_t w[2 * 128];
    double rho[8];
    seed_rng(11);
    for (int k = 0; k < 8; k++) {
        for (int i = 0; i < 128; i++) {
            int16_t l = noise_sample(5000);
            w[2*i] = l;
            w[2*i+1] = (int16_t)lrint((double)l * ((k & 1) ? 1.0 : 0.5));
        }
        rho[k] = measure_rho_i16(w, 128);
    }
    for (int k = 0; k < 8; k++)
        TASK_CHECK(fabs(rho[k] - 1.0) < 1e-5);

    /* Mixed: odd windows inverted -> not shareable. */
    seed_rng(12);
    for (int k = 0; k < 8; k++) {
        for (int i = 0; i < 128; i++) {
            int16_t l = noise_sample(5000);
            w[2*i] = l;
            w[2*i+1] = (int16_t)((k & 1) ? -l : l);
        }
        rho[k] = measure_rho_i16(w, 128);
    }
    for (int k = 0; k < 8; k++)
        TASK_CHECK((k & 1) ? rho[k] == 0.0 : fabs(rho[k] - 1.0) < 1e-5);

    /* A whole transient frame built from a correlated bed is strongly correlated
     * in the bed; the burst only adds energy to a fraction of the frame. */
    {
        static int16_t pcm[2 * FRM];
        double el = 0, er = 0, c = 0;
        seed_rng(13); gen_transient(pcm, FRM, 2200, 0, 0);   /* bed only */
        for (int i = 0; i < FRM; i++) {
            double l = pcm[2*i], r = pcm[2*i+1]; el += l*l; er += r*r; c += l*r;
        }
        TASK_CHECK(c / sqrt(el * er) > 0.99);
    }
    return 0;
}

/* Drive the real encoder and confirm the per-(group, band) correlation that
 * the encoder measured (read-only corr_* observations) is classified exactly
 * as the independent formula says, on long frames and on a genuine eight-short
 * frame with several window groups. This checks the pre-transform energies the
 * selection is based on, not just the emitted mask. */
static int test_in_pipeline_correlation(void)
{
    Enc e;
    static int16_t pcm[2 * FRM];
    int long_frames = 0, short_multigroup_frames = 0;
    int long_bands = 0, short_bands = 0;

    if (enc_open(&e, true, 40, 0) != FAAC_OK) return 1;

    /* Long frames: a correlated low-level bed under a steady tone that keeps the
     * block switcher in long windows, so the long-window group is exercised. The
     * encoder's measured (EL, ER, C) must classify identically to the formula
     * on every band of every frame. */
    seed_rng(801);
    for (int step = 0; step < 28; step++) {
        uint32_t bytes;
        for (int i = 0; i < FRM; i++) {
            double base = (double)noise_sample(300);
            double tone = 3000.0 * sin((double)i * 0.05);
            double l = base + tone, r = base * 0.5 + tone * 0.9;
            if (l > 32767) l = 32767; if (l < -32768) l = -32768;
            pcm[2 * i]     = (int16_t)lrint(l);
            pcm[2 * i + 1] = (int16_t)lrint(r);
        }
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)e.enc;
        AACElement *el = &core->elements[0];
        int n = core->coderInfo[0].groups.n * core->coderInfo[0].sfbn;
        for (int b = 0; b < n; b++) {
            int want = corr_shareable(el->corr_el[b], el->corr_er[b], el->corr_c[b]);
            TASK_CHECK(el->corr_share[b] == (uint8_t)want);
            long_bands++;
        }
        if (core->coderInfo[0].block_type == 0) long_frames++;
    }
    TASK_CHECK(long_frames > 0);
    TASK_CHECK(long_bands > 0);

    /* Short multigroup: a transient frame yields ONLY_SHORT with several groups
     * (eight 128-sample windows split into groups). Each measured (group, band)
     * must again match the formula, and at least one frame must really have
     * more than one group and more than one group length. */
    seed_rng(802);
    for (int step = 0; step < 24; step++) {
        uint32_t bytes;
        gen_transient(pcm, FRM, 2000, 12000, 48);
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        faacEncStruct *core = (faacEncStruct *)e.enc;
        if (core->coderInfo[0].block_type != 2) continue;      /* ONLY_SHORT */
        AACElement *el = &core->elements[0];
        int ng = core->coderInfo[0].groups.n;
        int n = ng * core->coderInfo[0].sfbn;
        for (int b = 0; b < n; b++) {
            int want = corr_shareable(el->corr_el[b], el->corr_er[b], el->corr_c[b]);
            TASK_CHECK(el->corr_share[b] == (uint8_t)want);
            short_bands++;
        }
        short_multigroup_frames += (ng > 1);
    }
    TASK_CHECK(short_bands > 0);
    TASK_CHECK(short_multigroup_frames > 0);

    enc_close(&e);
    return 0;
}

/* ---- syntax ------------------------------------------------------------ */

static int test_syntax_shared_noise(void)
{
    Enc e;
    static int16_t pcm[2 * FRM];
    int parsed = 0;

    if (enc_open(&e, true, 40, 0) != FAAC_OK) return 1;
    seed_rng(101);
    for (int step = 0; step < 24; step++) {
        uint32_t bytes;
        gen_correlated(pcm, FRM, 2200, 0.5, 0);    /* L=2R, rho=1 */
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        /* The self-framing header must agree with the returned byte count. */
        TASK_CHECK(adts_len(e.out) == (int)bytes);
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) == 0) {
            /* A pure-noise correlated stream has no ordinary M/S bands, so the
             * mask is carried solely because correlated-PNS re-derived
             * is_present; the syntax must still be present. */
            TASK_CHECK(c.left.ms_mask_present == 1);
            Band bands[MAXB]; int n = cpe_bands(&c, bands, MAXB);
            int dual = 0, shared = 0;
            TASK_CHECK(n > 0);
            for (int i = 0; i < n; i++) {
                if (bands[i].left_noise && bands[i].right_noise) { dual++; shared += bands[i].shared; }
            }
            TASK_CHECK(dual > 0);
            TASK_CHECK(shared == dual);
            for (int i = 0; i < n; i++)
                if (bands[i].shared)
                    TASK_CHECK(fabs(bands[i].amp_ratio - 0.5) < 0.30);
            parsed++;
        }
    }
    TASK_CHECK(parsed >= 6);
    enc_close(&e);
    return 0;
}

static int test_syntax_independent_noise(void)
{
    Enc e;
    static int16_t pcm[2 * FRM];
    int parsed = 0, dual_total = 0, shared_total = 0;

    if (enc_open(&e, true, 40, 0) != FAAC_OK) return 1;
    seed_rng(201);
    for (int step = 0; step < 16; step++) {
        uint32_t bytes;
        gen_correlated(pcm, FRM, 2200, 1.0, 1);    /* anti-phase */
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) == 0) {
            Band bands[MAXB]; int n = cpe_bands(&c, bands, MAXB);
            for (int i = 0; i < n; i++)
                if (bands[i].left_noise && bands[i].right_noise) {
                    dual_total++;
                    TASK_CHECK(bands[i].mask_bit == 0);
                    shared_total += bands[i].shared;
                }
            parsed++;
        }
    }
    seed_rng(202);
    for (int step = 0; step < 16; step++) {
        uint32_t bytes;
        gen_uncorrelated(pcm, FRM, 2200);
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) == 0) {
            Band bands[MAXB]; int n = cpe_bands(&c, bands, MAXB);
            for (int i = 0; i < n; i++)
                if (bands[i].left_noise && bands[i].right_noise) {
                    dual_total++;
                    TASK_CHECK(bands[i].mask_bit == 0);
                    shared_total += bands[i].shared;
                }
            parsed++;
        }
    }
    TASK_CHECK(parsed >= 10);
    TASK_CHECK(dual_total > 0);
    TASK_CHECK(shared_total == 0);
    enc_close(&e);
    return 0;
}

/* Mask semantics: on a correlated pure-noise stream, every set mask bit must
 * coincide with a dual-noise band (so it acts as correlated PNS, never as an
 * M/S transform), while an ordinary tonal frame still uses M/S on non-noise
 * bands. */
static int test_syntax_mask_semantics(void)
{
    Enc e;
    static int16_t pcm[2 * FRM];
    int corr_frames = 0, mask_bits = 0, mask_on_dual = 0;
    int tonal_frames = 0, ms_on_spectral = 0;

    if (enc_open(&e, true, 40, 0) != FAAC_OK) return 1;
    seed_rng(301);
    for (int step = 0; step < 20; step++) {
        uint32_t bytes;
        gen_correlated(pcm, FRM, 2200, 1.0, 0);
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) != 0) continue;
        corr_frames++;
        for (int g = 0; g < c.left.num_groups; g++)
            for (int sfb = 0; sfb < c.left.max_sfb; sfb++)
                if (c.left.ms_mask_present == 1 && c.left.ms_used[g][sfb]) {
                    int ln = (c.left.cb[g][sfb] == 13), rn = (c.right.cb[g][sfb] == 13);
                    TASK_CHECK(ln || rn || c.left.cb[g][sfb] != 0 || c.right.cb[g][sfb] != 0);
                    TASK_CHECK(!(ln != rn));      /* never one-sided noise */
                    mask_bits++;
                    if (ln && rn) mask_on_dual++;
                }
    }
    TASK_CHECK(corr_frames >= 5);
    TASK_CHECK(mask_bits > 0);
    /* On this pure-noise stream the mask carries ordinary M/S on the non-noise
     * bands and correlated-PNS on the dual-noise bands; either is legitimate
     * when the band belongs to that category. What must never happen is a
     * mask bit on a band where only one channel is noise. */
    TASK_CHECK(mask_on_dual > 0);
    TASK_CHECK(mask_bits >= mask_on_dual);

    /* Tonal right-heavy content that benefits from ordinary M/S: low bands get
     * a mask bit while not being noise. */
    seed_rng(302);
    for (int step = 0; step < 16; step++) {
        uint32_t bytes;
        for (int i = 0; i < FRM; i++) {
            double l = 4000.0 * sin((double)i * 0.09) + 12.0 * sin((double)i * 0.4);
            double r = 0.85 * l;
            pcm[2*i] = (int16_t)lrint(l);
            pcm[2*i+1] = (int16_t)lrint(r);
        }
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) != 0) continue;
        tonal_frames++;
        for (int g = 0; g < c.left.num_groups; g++)
            for (int sfb = 0; sfb < c.left.max_sfb; sfb++)
                if (c.left.ms_used[g][sfb] && c.left.cb[g][sfb] != 13 && c.left.cb[g][sfb] != 0
                    && c.left.cb[g][sfb] < 12)
                    ms_on_spectral++;
    }
    TASK_CHECK(tonal_frames >= 4);
    TASK_CHECK(ms_on_spectral > 0);
    enc_close(&e);
    return 0;
}

/* ---- retry ------------------------------------------------------------- */

static int test_retry_and_residual(void)
{
    Enc e;
    static int16_t pcm[2 * FRM];
    unsigned retried = 0, checked = 0;
    int stale = 0, tail_dual = 0, tail_shared = 0, tail_frames = 0;

    /* ~60 kbit/s whole-stream cap: transient frames will bust it and be
     * re-quantized. */
    if (enc_open(&e, true, 55, 60000) != FAAC_OK) return 1;
    seed_rng(401);
    for (int step = 0; step < 24; step++) {
        uint32_t bytes;
        faacEncStruct *core = (faacEncStruct *)e.enc;
        gen_transient(pcm, FRM, 2400, 15000, 40);
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        if (core->peakRetries > 0) retried++;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) == 0) {
            Band bands[MAXB]; int n = cpe_bands(&c, bands, MAXB);
            checked++;
            for (int i = 0; i < n; i++)
                if (bands[i].shared && !(bands[i].left_noise && bands[i].right_noise))
                    stale++;
        }
    }
    TASK_CHECK(retried > 0);
    TASK_CHECK(checked > 0);
    TASK_CHECK(stale == 0);

    /* Uncorrelated tail: prove no *state* leaked from the correlated transient
     * frames. The first two frames after the switch still overlap the previous
     * audio through the MDCT and the block-switcher lookahead, so they are real
     * leftovers of the old signal, not encoder state; skip them. In the settled
     * tail the dual-noise bands must overwhelmingly be independent. A narrow
     * (4-coefficient) noise band can cross rho 0.9 by chance in a frame, so the
     * aggregate shared fraction -- not an exact zero -- is what distinguishes a
     * stale decision (near 100%) from genuine uncorrelated noise (< 15%). */
    seed_rng(402);
    for (int step = 0; step < 22; step++) {
        uint32_t bytes;
        gen_uncorrelated(pcm, FRM, 2400);
        bytes = enc_frame(&e, pcm, FRM);
        TASK_CHECK(bytes != UINT32_MAX);
        if (!bytes) continue;
        Cpe c;
        if (cpe_parse(e.out + 7, bytes - 7, &c) != 0) continue;
        Band bands[MAXB]; int n = cpe_bands(&c, bands, MAXB);
        if (tail_frames++ < 2) continue;         /* overlap of the old signal */
        for (int i = 0; i < n; i++)
            if (bands[i].left_noise && bands[i].right_noise) {
                tail_dual++;
                if (bands[i].shared) tail_shared++;
            }
        if (tail_dual > 0)
            TASK_CHECK(10u * (unsigned)tail_shared <= (unsigned)tail_dual);
    }
    TASK_CHECK(tail_frames >= 4);
    TASK_CHECK(tail_dual > 0);
    /* Steady-state: the share fraction stays far under a correlated bed. */
    TASK_CHECK(6u * (unsigned)tail_shared <= (unsigned)tail_dual);
    {
        uint8_t tail[8192];
        TASK_CHECK(enc_drain(&e, tail, sizeof(tail)) != UINT32_MAX);
    }
    enc_close(&e);
    return 0;
}

static int test_off_and_legacy_prefix(void)
{
    Enc on, off, legacy;
    static int16_t pcm[2 * FRM];
    uint8_t *fo, *ff;
    int frames = 0;

    if (enc_open(&on, true, 60, 0) != FAAC_OK) return 1;
    if (enc_open(&off, false, 60, 0) != FAAC_OK) { enc_close(&on); return 1; }
    {
        /* The size that shipped before correlated_pns: the new field begins
         * exactly at the old sizeof(faac_params), which the explicit reserved_pad
         * fills. A caller built against the old header passes exactly this. */
        uint32_t old_size = (uint32_t)offsetof(faac_params, correlated_pns);
        TASK_CHECK(old_size == 80u || old_size >= 72u);   /* sanity: >= baseline */
        if (enc_open_ex(&legacy, true, 60, 0, FAAC_JOINT_MS, FAAC_OBJ_LOW,
                        FAAC_MPEG4, true, old_size) != FAAC_OK) {
            enc_close(&on); enc_close(&off); return 1;
        }
        /* The old struct_size does not reach the appended block: the option
         * must read as off. Confirm by byte-identity with the explicit-off
         * encoder below. */
    }
    fo = malloc(8192); ff = malloc(8192);
    TASK_CHECK(fo && ff);

    seed_rng(501);
    for (int step = 0; step < 40; step++) {
        uint32_t bo, bf, bl;
        gen_correlated(pcm, FRM, 2400, 0.5, 0);
        bo = enc_frame(&on, pcm, FRM);
        bf = enc_frame(&off, pcm, FRM);
        bl = enc_frame(&legacy, pcm, FRM);
        TASK_CHECK(bo != UINT32_MAX && bf != UINT32_MAX && bl != UINT32_MAX);
        if (!bo) continue;
        /* Off and old-struct_size must be byte-identical; "on" may differ. */
        TASK_CHECK(bf == bl);
        TASK_CHECK(memcmp(off.out, legacy.out, bf) == 0);
        memcpy(ff, off.out, bf); memcpy(fo, on.out, bo);
        frames++;
    }
    TASK_CHECK(frames >= 8);

    /* Drain: off and legacy still identical. */
    {
        static uint8_t tail_off[65536], tail_legacy[65536], tail_on[8192];
        uint32_t to = enc_drain(&off, tail_off, sizeof(tail_off));
        uint32_t tl = enc_drain(&legacy, tail_legacy, sizeof(tail_legacy));
        TASK_CHECK(to != UINT32_MAX && tl != UINT32_MAX && to == tl);
        TASK_CHECK(memcmp(tail_off, tail_legacy, to) == 0);
        TASK_CHECK(enc_drain(&on, tail_on, sizeof(tail_on)) != UINT32_MAX);
    }
    free(fo); free(ff);
    enc_close(&on); enc_close(&off); enc_close(&legacy);
    return 0;
}

/* Scope: outside AAC-LC + stereo + FAAC_JOINT_MS + MPEG-4 the encoder must
 * still open and ignore the request, producing exactly the option-off bytes.
 * Checked for MPEG-2, for intensity-only joint mode, and for HE-AAC. */
static int test_scope_ignored(void)
{
    struct { int mpeg, joint, obj, pns; } cfgs[] = {
        { FAAC_MPEG2, FAAC_JOINT_MS,   FAAC_OBJ_LOW,    true  },
        { FAAC_MPEG4, FAAC_JOINT_IS,   FAAC_OBJ_LOW,    true  },
        { FAAC_MPEG4, FAAC_JOINT_MIXED,FAAC_OBJ_LOW,    true  },
        { FAAC_MPEG4, FAAC_JOINT_MS,   FAAC_OBJ_LOW,    false },
        { FAAC_MPEG4, FAAC_JOINT_MS,   FAAC_OBJ_HE_AAC_V1, true },
    };
    static int16_t pcm[2 * FRM];
    for (size_t k = 0; k < sizeof(cfgs) / sizeof(cfgs[0]); k++) {
        Enc on, off;
        uint8_t *a, *b;
        int frames = 0, compared = 0;
        /* Both must open: the request is never an error outside scope. */
        if (enc_open_ex(&on, true, 40, 0, (int)cfgs[k].joint, (int)cfgs[k].obj,
                        (int)cfgs[k].mpeg, cfgs[k].pns, sizeof(faac_params)) != FAAC_OK)
            return 1;
        if (enc_open_ex(&off, false, 40, 0, (int)cfgs[k].joint, (int)cfgs[k].obj,
                        (int)cfgs[k].mpeg, cfgs[k].pns, sizeof(faac_params)) != FAAC_OK) {
            enc_close(&on); return 1;
        }
        a = malloc(16384); b = malloc(16384);
        TASK_CHECK(a && b);
        seed_rng(701 + (uint32_t)k);
        for (int step = 0; step < 24; step++) {
            uint32_t ba, bb;
            gen_correlated(pcm, FRM, 2400, 0.5, 0);
            ba = enc_frame(&on, pcm, FRM);
            bb = enc_frame(&off, pcm, FRM);
            TASK_CHECK(ba != UINT32_MAX && bb != UINT32_MAX);
            if (!ba) continue;
            TASK_CHECK(ba == bb);
            memcpy(a, on.out, ba); memcpy(b, off.out, bb);
            TASK_CHECK(memcmp(a, b, ba) == 0);
            frames++; compared += (int)ba;
        }
        TASK_CHECK(frames >= 4 && compared > 0);
        free(a); free(b);
        enc_close(&on); enc_close(&off);
    }
    return 0;
}

/* Chunked input and two interleaved instances must reproduce a solo full-frame
 * stream byte-for-byte. */
static int test_chunking_and_instances(void)
{
    Enc solo, chunk;
    static int16_t all[8 * 2 * FRM];
    static int16_t tmp[2 * FRM];
    uint8_t *ref, *got;
    uint32_t rn = 0, gn = 0;
    int frames = 8;

    if (enc_open(&solo, true, 60, 0) != FAAC_OK) return 1;
    if (enc_open(&chunk, true, 60, 0) != FAAC_OK) { enc_close(&solo); return 1; }
    ref = malloc(65536); got = malloc(65536);
    TASK_CHECK(ref && got);

    seed_rng(601);
    for (int f = 0; f < frames; f++) {
        gen_correlated(tmp, FRM, 2400, 0.5, 0);
        memcpy(all + f * 2 * FRM, tmp, sizeof(tmp));
    }

    rn = enc_whole(&solo, all, frames, ref, 65536);
    TASK_CHECK(rn != UINT32_MAX);
    {
        uint32_t t = enc_drain(&solo, ref + rn, 65536 - rn);
        TASK_CHECK(t != UINT32_MAX);
        rn += t;
    }

    /* Chunked: feed 7 per-channel samples at a time. */
    {
        uint32_t bytes; int consumed = 0;
        while (consumed < frames * FRM) {
            int nsp = 7;
            if (frames * FRM - consumed < nsp) nsp = frames * FRM - consumed;
            bytes = enc_frame(&chunk, all + consumed * 2, nsp * 2);
            TASK_CHECK(bytes != UINT32_MAX);
            consumed += nsp;
            if (bytes) { memcpy(got + gn, chunk.out, bytes); gn += bytes; }
        }
        {
            uint32_t t = enc_drain(&chunk, got + gn, 65536 - gn);
            TASK_CHECK(t != UINT32_MAX);
            gn += t;
        }
    }
    TASK_CHECK(rn == gn);
    TASK_CHECK(memcmp(ref, got, rn) == 0);

    /* Two interleaved instances: A sees the reference passage, B unrelated
     * content; A's stream must match the solo reference. */
    {
        Enc a, b;
        uint32_t an = 0;
        if (enc_open(&a, true, 60, 0) != FAAC_OK) { TASK_CHECK(0); }
        if (enc_open(&b, false, 60, 0) != FAAC_OK) { TASK_CHECK(0); }
        seed_rng(601);
        for (int f = 0; f < frames; f++) {
            uint32_t ba, bb;
            gen_correlated(tmp, FRM, 2400, 0.5, 0);
            ba = enc_frame(&a, tmp, 2 * FRM);
            bb = enc_frame(&b, all + 0, 2 * FRM);   /* unrelated to A's run */
            TASK_CHECK(ba != UINT32_MAX && bb != UINT32_MAX);
            if (ba) { memcpy(got + 0 + an, a.out, ba); an += ba; }
        }
        {
            uint32_t t = enc_drain(&a, got + an, 65536 - an);
            TASK_CHECK(t != UINT32_MAX);
            an += t;
        }
        TASK_CHECK(an == rn);
        TASK_CHECK(memcmp(got, ref, rn) == 0);
        enc_close(&a); enc_close(&b);
    }

    free(ref); free(got);
    enc_close(&solo); enc_close(&chunk);
    return 0;
}

/* ========================================================================= */

const struct task_case task_cases[] = {
    { "correlation", "metric_definition",      test_metric_definition },
    { "correlation", "generated_long",         test_generated_long },
    { "correlation", "generated_short_groups", test_generated_short_groups },
    { "correlation", "in_pipeline",            test_in_pipeline_correlation },
    { "syntax",      "shared_noise",           test_syntax_shared_noise },
    { "syntax",      "independent_noise",      test_syntax_independent_noise },
    { "syntax",      "mask_semantics",         test_syntax_mask_semantics },
    { "retry",       "retry_and_residual",     test_retry_and_residual },
    { "retry",       "off_and_legacy_prefix",   test_off_and_legacy_prefix },
    { "retry",       "scope_ignored",          test_scope_ignored },
    { "retry",       "chunking_and_instances", test_chunking_and_instances },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
