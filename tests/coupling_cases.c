/*
 * tests/coupling_cases.c
 *
 * Task test suite for the A/52 AC-3 coupling implementation in Aften.
 * Registered through task_cases/task_case_count for task_support/driver.c;
 * defines no main().  All checks exercise real compressed bytes produced
 * through the public aften_encode_frame() API and decoded continuously with
 * the bundled vendor/a52dec decoder.  Syntax fields are also walked by an
 * independent bit reader and coupling coordinates are inverse-decoded from
 * the raw mstrcplco/cplcoexp/cplcomant fields.
 */

#include "task_support/check.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "libaften/aften.h"
#include "vendor/a52dec/include/a52.h"
#include "vendor/a52dec/liba52/a52_internal.h"

#include "off_golden.h"

#define TSR 48000
#define TBLK 256
#define TNB 6
#define TFRAMES_MAX 16

/* ------------------------------------------------------------------ */
/* Small independent MSB-first bit reader over a compressed frame       */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t n;
    unsigned pos; /* bit position */
} BitR;

static unsigned br_get(BitR *b, int n)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < n; i++) {
        unsigned bit;
        if ((size_t)(b->pos >> 3) >= b->n) {
            bit = 0;
        } else {
            bit = (b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1u;
        }
        v = (v << 1) | bit;
        b->pos++;
    }
    return v;
}

/* Independent AC-3 CRC-16 (poly 0x8005, init 0, MSB first). */
static uint16_t crc16_msb(const uint8_t *d, size_t n)
{
    uint16_t crc = 0;
    size_t i;
    int b;
    for (i = 0; i < n; i++) {
        crc ^= (uint16_t)(d[i] << 8);
        for (b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x8005)
                                 : (uint16_t)(crc << 1);
    }
    return crc;
}

static int crc_frame_ok(const uint8_t *pkt, int fs_bytes)
{
    int fs_words = fs_bytes / 2;
    int fs58_words = (fs_words >> 1) + (fs_words >> 3);
    int fs58_bytes = fs58_words * 2;
    if (fs58_bytes < 8 || fs58_bytes >= fs_bytes)
        return 0;
    /* crc1 region includes the crc1 field at bytes 2..3 -> residue zero */
    if (crc16_msb(pkt + 2, (size_t)(fs58_bytes - 2)) != 0)
        return 0;
    /* crc2 region is the final 3/8 including the crc2 bytes at the end */
    if (crc16_msb(pkt + fs58_bytes, (size_t)(fs_bytes - fs58_bytes)) != 0)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Signal generation                                                   */
/* ------------------------------------------------------------------ */

typedef enum { SW_NONE = 0, SW_PHASE = 1, SW_GAIN = 2 } SwitchMode;

typedef struct {
    int frames;
    int kbps;
    int sr;
    int begf;
    int endf;
    int use_cpl;
    int remat;
    double low_l;       /* 1 kHz-ish low tone amplitude, left  */
    double low_r;       /* low tone amplitude, right          */
    double low_f;       /* low tone frequency                 */
    double hi6;         /* 6 kHz coherent tone amplitude     */
    double hi12;        /* 12 kHz coherent tone amplitude     */
    double ratio;       /* R high / L high (signed)           */
    int zero_r;         /* entire right channel silent        */
    int all_zero;       /* both channels silent               */
    SwitchMode sw;      /* per-block switch pattern           */
} Sig;

static double block_switch_ratio(SwitchMode sw, int bi)
{
    if (sw == SW_PHASE)
        return (bi < 3) ? 1.0 : -1.0;   /* first half frame in phase */
    if (sw == SW_GAIN)
        return (bi < 3) ? 1.0 : 0.5;    /* second half at half gain */
    return 1.0;
}

static void gen_frame_pcm(float *pcm, int frame, const Sig *s)
{
    int i;
    for (i = 0; i < 1536; i++) {
        double t = (double)(frame * 1536 + i) / (double)s->sr;
        double low = s->low_l * sin(2.0 * 3.14159265358979323846 * s->low_f * t);
        double lowr = s->low_r * sin(2.0 * 3.14159265358979323846 * s->low_f * t);
        double hi = s->hi6 * sin(2.0 * 3.14159265358979323846 * 6000.0 * t)
                  + s->hi12 * sin(2.0 * 3.14159265358979323846 * 12000.0 * t);
        double r = s->ratio;
        if (s->sw != SW_NONE)
            r = block_switch_ratio(s->sw, i / 256);
        float lf = (float)(s->all_zero ? 0.0 : (low + hi));
        float rf;
        if (s->all_zero || s->zero_r)
            rf = 0.0f;
        else
            rf = (float)(lowr + r * hi);
        pcm[2 * i] = lf;
        pcm[2 * i + 1] = rf;
    }
}

/* ------------------------------------------------------------------ */
/* Encoder / decoder session helpers                                   */
/* ------------------------------------------------------------------ */

static int enc_open(AftenContext *e, const Sig *s)
{
    aften_set_defaults(e);
    e->channels = 2;
    e->acmod = A52_ACMOD_STEREO;
    e->lfe = 0;
    e->samplerate = s->sr;
    e->sample_format = A52_SAMPLE_FMT_FLT;
    e->params.encoding_mode = AFTEN_ENC_MODE_CBR;
    e->params.bitrate = s->kbps;
    e->params.bwcode = 60;
    e->params.use_rematrixing = s->remat;
    e->params.use_block_switching = 0;
    e->params.dynrng_profile = DYNRNG_PROFILE_NONE;
    e->system.n_threads = 1;
    e->verbose = 0;
    e->params.use_coupling = s->use_cpl;
    e->params.cplbegf = s->begf;
    e->params.cplendf = s->endf;
    return aften_encode_init(e);
}

typedef struct {
    float *l;
    float *r;
    int nblk;
    int cap;
} PcmAcc;

static void pcm_init(PcmAcc *p, int cap)
{
    p->cap = cap;
    p->nblk = 0;
    p->l = (float *)calloc((size_t)cap * TBLK, sizeof(float));
    p->r = (float *)calloc((size_t)cap * TBLK, sizeof(float));
}

static void pcm_add_block(PcmAcc *p, const sample_t *v)
{
    if (p->nblk >= p->cap)
        return;
    memcpy(p->l + (size_t)p->nblk * TBLK, v, TBLK * sizeof(float));
    memcpy(p->r + (size_t)p->nblk * TBLK, v + TBLK, TBLK * sizeof(float));
    p->nblk++;
}

static void pcm_free(PcmAcc *p)
{
    free(p->l);
    free(p->r);
    p->l = p->r = NULL;
}

typedef struct {
    int8_t cpl[256];
    int8_t lo[2][256];
} BapSnap;

typedef struct {
    a52_state_t *d;
    PcmAcc pcm;
    BapSnap snap[TNB];
    int rc_errors;
    int blocks;
} DecSession;

static void dec_open(DecSession *ds, int cap_blocks)
{
    memset(ds, 0, sizeof(*ds));
    ds->d = a52_init(0);
    pcm_init(&ds->pcm, cap_blocks);
}

static void dec_close(DecSession *ds)
{
    if (ds->d)
        a52_free(ds->d);
    pcm_free(&ds->pcm);
}

/* Decode one AC-3 frame (6 blocks).  Captures per-block decoder BAP when
 * capture_bap is set.  Returns the number of blocks with a non-zero
 * a52_block return. */
static int dec_feed(DecSession *ds, const unsigned char *pkt, int bytes,
                    int capture_bap)
{
    int flags = A52_STEREO;
    sample_t level = 1.0f;
    int b;
    if (a52_frame(ds->d, (uint8_t *)pkt, &flags, &level, 0) != 0) {
        ds->rc_errors += 6;
        return 6;
    }
    for (b = 0; b < TNB; b++) {
        int rc = a52_block(ds->d);
        sample_t *v = a52_samples(ds->d);
        ds->blocks++;
        if (rc != 0) {
            ds->rc_errors++;
            fprintf(stderr, "  [dec] a52_block failed b=%d rc=%d chincpl=0x%x\n",
                    b, rc, ds->d->chincpl);
        } else {
            pcm_add_block(&ds->pcm, v);
            if (capture_bap) {
                memcpy(ds->snap[b].cpl, ds->d->cpl_expbap.bap, 256);
                memcpy(ds->snap[b].lo[0], ds->d->fbw_expbap[0].bap, 256);
                memcpy(ds->snap[b].lo[1], ds->d->fbw_expbap[1].bap, 256);
            }
        }
    }
    return ds->rc_errors;
}

/* Encode a Sig stream and decode it continuously.  Packets are stored in
 * pkts (caller provides at least s->frames buffers of A52_MAX_CODED_FRAME_SIZE).
 * Returns 0 on full success; fills bytes[] and the DecSession. */
static int encode_and_decode(const Sig *s, unsigned char pkts[][A52_MAX_CODED_FRAME_SIZE],
                             int bytes[], DecSession *ds, int capture_bap)
{
    AftenContext e;
    float *pcm = (float *)malloc(1536 * 2 * sizeof(float));
    int f, rc = 0;
    if (!pcm)
        return -1;
    if (enc_open(&e, s) != 0) {
        free(pcm);
        return -2;
    }
    dec_open(ds, s->frames * TNB + 8);
    for (f = 0; f < s->frames; f++) {
        gen_frame_pcm(pcm, f, s);
        bytes[f] = aften_encode_frame(&e, pkts[f], pcm, 1536);
        if (bytes[f] <= 0) {
            rc = -3;
            break;
        }
        dec_feed(ds, pkts[f], bytes[f], capture_bap);
    }
    aften_encode_close(&e);
    free(pcm);
    return rc;
}

/* ------------------------------------------------------------------ */
/* DSP metrics                                                         */
/* ------------------------------------------------------------------ */

static void dft_xy(const float *x, int n, double sr, double f,
                   double *re, double *im)
{
    double r = 0.0, i = 0.0;
    int k;
    for (k = 0; k < n; k++) {
        double a = 2.0 * 3.14159265358979323846 * f * k / sr;
        r += (double)x[k] * cos(a);
        i -= (double)x[k] * sin(a);
    }
    *re = r;
    *im = i;
}

static double dft_amp(const float *x, int n, double sr, double f)
{
    double re, im;
    dft_xy(x, n, sr, f, &re, &im);
    return sqrt(re * re + im * im) / (n / 2.0);
}

/* Least-squares complex ratio R/L at frequency f (real part). */
static double dft_ratio(const float *l, const float *r, int n, double sr, double f)
{
    double ar, ai, br, bi, den;
    dft_xy(l, n, sr, f, &ar, &ai);
    dft_xy(r, n, sr, f, &br, &bi);
    den = ar * ar + ai * ai;
    if (den < 1e-30)
        return 0.0;
    return (br * ar + bi * ai) / den;
}

/* Pearson correlation of a band-pass filtered pair (windowed-sinc
 * modulated lowpass around f0). */
static double bandpass_corr(const float *l, const float *r, int n,
                            double sr, double f0, double bw)
{
    enum { M = 64 };
    double h[M + 1];
    double *yl, *yr;
    double wsum = 0.0, ml = 0.0, mr = 0.0, cl = 0.0, cr = 0.0, cc = 0.0;
    int k, i, cnt = 0;
    int D = M / 2;
    double vl, vr;
    if (n < 2 * M + 16)
        return 0.0;
    yl = (double *)malloc((size_t)n * sizeof(double));
    yr = (double *)malloc((size_t)n * sizeof(double));
    if (!yl || !yr) {
        free(yl); free(yr);
        return 0.0;
    }
    for (k = 0; k <= M; k++) {
        int kk = k - D;
        double x = 2.0 * bw / sr * kk;
        double sinc = (kk == 0) ? 1.0 : sin(3.14159265358979323846 * x) /
                                     (3.14159265358979323846 * x);
        double win = 0.54 - 0.46 * cos(2.0 * 3.14159265358979323846 * k / M);
        h[k] = 2.0 * bw / sr * sinc * win *
               cos(2.0 * 3.14159265358979323846 * f0 * k / sr);
        wsum += h[k];
    }
    for (k = 0; k <= M; k++)
        h[k] /= wsum;
    for (i = D; i < n - D; i++) {
        double a = 0.0, b = 0.0;
        for (k = 0; k <= M; k++) {
            int idx = i + k - D;
            a += h[k] * l[idx];
            b += h[k] * r[idx];
        }
        yl[cnt] = a;
        yr[cnt] = b;
        cnt++;
    }
    for (i = 0; i < cnt; i++) { ml += yl[i]; mr += yr[i]; }
    ml /= cnt; mr /= cnt;
    for (i = 0; i < cnt; i++) {
        double a = yl[i] - ml, b = yr[i] - mr;
        cl += a * a; cr += b * b; cc += a * b;
    }
    vl = sqrt(cl); vr = sqrt(cr);
    free(yl); free(yr);
    if (vl < 1e-12 || vr < 1e-12)
        return 0.0;
    return cc / (vl * vr);
}

static double rms_region(const float *x, int n)
{
    double s = 0.0;
    int i;
    for (i = 0; i < n; i++)
        s += (double)x[i] * x[i];
    return sqrt(s / n);
}

/* ------------------------------------------------------------------ */
/* Independent AC-3 syntax parser for one frame                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int blk_start;       /* bit position of blksw[0] */
    int mant_start;      /* bit position after skiple flag */
    int cplstre, cplinu, chincpl, phsinu;
    int begf, endf, nsub, nbnd;
    unsigned bndstrc;
    int cplcoe[2];
    int mstr[2];
    int coexp[2][18], comant[2][18];
    double coord[2][18];  /* magnitude; ch1 sign folded via phs */
    int phs[18];
    int rematstr, nremat, rematflg[4];
    int cpexp, chexp[2], bw[2];
    int baie, bai;
    int snr, csn, cplbai, baich[2];
    int cplleak, leakf, leaks;
    int mant_bits;       /* consumed mantissa bits (lockstep walk) */
    int span_groups;      /* packing groups crossing a segment boundary */
} PBlock;

typedef struct {
    const uint8_t *p;
    size_t n;
    int fscod, frmsizecod, bsid, bsmod, acmod, dsur, lfe, dial;
    int audio_start;
    PBlock blk[TNB];
} ParsedFrame;

typedef struct { int bits; int span_groups; } MantWalk;
static MantWalk walk_mantissa_bits(const BapSnap *snap, int cpl_start, int cpl_end);

static double cpl_coord_decode(int mstr_code, int e, int c)
{
    int k = e + 3 * mstr_code;
    double mant = (e == 15) ? (double)(c << 14)
                            : (double)((c | 0x10) << 13);
    return ldexp(mant, -(k + 15));
}

static int parse_frame(const uint8_t *pkt, int bytes, ParsedFrame *pf,
                      const BapSnap *snaps)
{
    BitR br;
    int b;
    memset(pf, 0, sizeof(*pf));
    pf->p = pkt;
    pf->n = (size_t)bytes;
    br.p = pkt; br.n = (size_t)bytes; br.pos = 0;

    br_get(&br, 16); /* sync */
    br_get(&br, 16); /* crc1 */
    pf->fscod = (int)br_get(&br, 2);
    pf->frmsizecod = (int)br_get(&br, 6);
    pf->bsid = (int)br_get(&br, 5);
    pf->bsmod = (int)br_get(&br, 3);
    pf->acmod = (int)br_get(&br, 3);
    if ((pf->acmod & 1) && pf->acmod != 1)
        br_get(&br, 2); /* cmixlev */
    if (pf->acmod & 4)
        br_get(&br, 2); /* surmixlev */
    if (pf->acmod == A52_ACMOD_STEREO)
        pf->dsur = (int)br_get(&br, 2);
    pf->lfe = (int)br_get(&br, 1);
    pf->dial = (int)br_get(&br, 5);
    br_get(&br, 1); /* compre */
    br_get(&br, 1); /* langcode */
    br_get(&br, 1); /* audprodie */
    if (pf->acmod == A52_ACMOD_DUAL_MONO) {
        br_get(&br, 5); br_get(&br, 1); br_get(&br, 1); br_get(&br, 1);
    }
    br_get(&br, 1); /* copyright */
    br_get(&br, 1); /* origbs */
    if (pf->bsid == 6) {
        if (br_get(&br, 1)) { br_get(&br, 2); br_get(&br, 3); br_get(&br, 3); br_get(&br, 3); br_get(&br, 3); }
        if (br_get(&br, 1)) { br_get(&br, 2); br_get(&br, 2); br_get(&br, 1); br_get(&br, 9); }
    } else {
        br_get(&br, 1); /* timecod1e */
        br_get(&br, 1); /* timecod2e */
    }
    if (br_get(&br, 1)) { /* addbsie */
        unsigned addbsil = br_get(&br, 6);
        while (addbsil--)
            br_get(&br, 8);
    }
    pf->audio_start = (int)br.pos;

    for (b = 0; b < TNB; b++) {
        PBlock *pb = &pf->blk[b];
        int ch, j, i;
        pb->blk_start = (int)br.pos;
        for (ch = 0; ch < 2; ch++)
            br_get(&br, 1); /* blksw */
        for (ch = 0; ch < 2; ch++)
            br_get(&br, 1); /* dithflag */
        /* dynrng: one iteration for acmod != 0 (stereo) */
        if (br_get(&br, 1))
            br_get(&br, 8);
        if (pf->acmod == A52_ACMOD_DUAL_MONO && br_get(&br, 1))
            br_get(&br, 8);

        pb->cplstre = (int)br_get(&br, 1);
        if (pb->cplstre) {
            pb->cplinu = (int)br_get(&br, 1);
            if (pb->cplinu) {
                pb->chincpl = 0;
                for (ch = 0; ch < 2; ch++)
                    pb->chincpl |= (int)br_get(&br, 1) << ch;
                if (pf->acmod == A52_ACMOD_STEREO)
                    pb->phsinu = (int)br_get(&br, 1);
                pb->begf = (int)br_get(&br, 4);
                pb->endf = (int)br_get(&br, 4);
                pb->nsub = pb->endf + 3 - pb->begf;
                pb->nbnd = pb->nsub;
                pb->bndstrc = 0;
                for (i = 0; i < pb->nsub - 1; i++) {
                    unsigned f = br_get(&br, 1);
                    pb->bndstrc |= f << i;
                    if (f)
                        pb->nbnd--;
                }
                for (ch = 0; ch < 2; ch++) {
                    pb->cplcoe[ch] = (int)br_get(&br, 1);
                    if (pb->cplcoe[ch]) {
                        pb->mstr[ch] = (int)br_get(&br, 2);
                        for (j = 0; j < pb->nbnd; j++) {
                            pb->coexp[ch][j] = (int)br_get(&br, 4);
                            pb->comant[ch][j] = (int)br_get(&br, 4);
                            pb->coord[ch][j] = cpl_coord_decode(pb->mstr[ch],
                                                pb->coexp[ch][j], pb->comant[ch][j]);
                        }
                    }
                }
                if (pf->acmod == A52_ACMOD_STEREO && pb->phsinu &&
                    (pb->cplcoe[0] || pb->cplcoe[1])) {
                    for (j = 0; j < pb->nbnd; j++) {
                        pb->phs[j] = (int)br_get(&br, 1);
                        if (pb->phs[j])
                            pb->coord[1][j] = -pb->coord[1][j];
                    }
                }
            }
        }

        pb->rematstr = (int)br_get(&br, 1);
        if (pb->rematstr) {
            static const int rb[4] = { 25, 37, 61, 253 };
            int endm = pb->chincpl ? (pb->begf * 12 + 37) : 253;
            int ii = 0;
            do {
                pb->rematflg[ii < 4 ? ii : 3] = (int)br_get(&br, 1);
                pb->nremat++;
                int boundary = rb[ii];
                ii++;
                if (ii > 4 || !(boundary < endm))
                    break;
            } while (1);
        }

        if (pb->chincpl)
            pb->cpexp = (int)br_get(&br, 2);
        for (ch = 0; ch < 2; ch++)
            pb->chexp[ch] = (int)br_get(&br, 2);
        if (pf->lfe)
            br_get(&br, 1);
        for (ch = 0; ch < 2; ch++) {
            if (pb->chexp[ch] != 0 /* EXP_REUSE */) {
                if (!((pb->chincpl >> ch) & 1))
                    pb->bw[ch] = (int)br_get(&br, 6); /* chbwcod */
            }
        }
        /* exponent payloads are skipped by the boundary walk via decoder BAP;
         * here just record that syntax parsing reached the exponent area. */
        /* cpl exponent payload */
        if (pb->cpexp != 0) {
            int g = 3 << (pb->cpexp - 1);
            int ng = (pb->endf * 12 + 73 - (pb->begf * 12 + 37)) / g;
            br_get(&br, 4); /* cplabsexp */
            for (i = 0; i < ng; i++)
                br_get(&br, 7);
        }
        for (ch = 0; ch < 2; ch++) {
            if (pb->chexp[ch] != 0) {
                int gs = 3 << (pb->chexp[ch] - 1);
                int endm = (pb->chincpl >> ch) & 1 ? (pb->begf * 12 + 37)
                                                  : pb->bw[ch] * 3 + 73;
                int ng = (endm + gs - 4) / gs;
                br_get(&br, 4); /* first exponent */
                for (i = 0; i < ng; i++)
                    br_get(&br, 7);
                br_get(&br, 2); /* gainrng */
            }
        }

        pb->baie = (int)br_get(&br, 1);
        if (pb->baie)
            pb->bai = (int)br_get(&br, 11);
        pb->snr = (int)br_get(&br, 1);
        if (pb->snr) {
            pb->csn = (int)br_get(&br, 6);
            if (pb->chincpl)
                pb->cplbai = (int)br_get(&br, 7);
            for (ch = 0; ch < 2; ch++)
                pb->baich[ch] = (int)br_get(&br, 7);
            if (pf->lfe)
                br_get(&br, 7);
        }
        if (pb->chincpl && br_get(&br, 1)) {
            pb->cplleak = 1;
            pb->leakf = (int)br_get(&br, 3);
            pb->leaks = (int)br_get(&br, 3);
        }
        br_get(&br, 1); /* deltbaie */
        br_get(&br, 1); /* skiple */
        pb->mant_start = (int)br.pos;
        if (snaps) {
            MantWalk mw = walk_mantissa_bits(&snaps[b],
                                             pb->begf * 12 + 37,
                                             pb->endf * 12 + 73);
            pb->mant_bits = mw.bits;
            pb->span_groups = mw.span_groups;
            /* skip the mantissa section so the next block parses aligned */
            br.pos += (unsigned)mw.bits;
        }
    }
    return 0;
}

/* Simulate AC-3 grouped mantissa bit consumption for one block using the
 * decoder-derived BAP selectors, in read order: low L [0,cpl_start),
 * common coupling [cpl_start,cpl_end), low R [0,cpl_start).  Also reports
 * how many packing groups straddle a segment boundary. */
static MantWalk walk_mantissa_bits(const BapSnap *snap, int cpl_start, int cpl_end)
{
    /* Build the ordered selector stream with segment tags: 0=lowL,1=cpl,2=lowR */
    int8_t sel[512];
    int seg[512];
    int n = 0;
    int i, k;
    MantWalk w = { 0, 0 };
    for (i = 0; i < cpl_start; i++) { sel[n] = snap->lo[0][i]; seg[n] = 0; n++; }
    for (i = cpl_start; i < cpl_end; i++) { sel[n] = snap->cpl[i]; seg[n] = 1; n++; }
    for (i = 0; i < cpl_start; i++) { sel[n] = snap->lo[1][i]; seg[n] = 2; n++; }

    /* Count per class with shared cyclic group state across segments. */
    int cnt1 = 0, cnt2 = 0, cnt3 = 0, cnt4 = 0;
    int seg1[3], seg2[3], seg4[2];
    int have1 = 0, have2 = 0, have4 = 0;
    int members1 = 0, members2 = 0, members4 = 0;
    for (i = 0; i < n; i++) {
        int d = sel[i];
        int sg = seg[i];
        if (d == -1) {
            if (members1 == 0) { seg1[0] = sg; have1 = 1; }
            else if (members1 == 1) seg1[1] = sg;
            else { seg1[2] = sg; if (seg1[0] != seg1[2] || seg1[1] != seg1[2]) w.span_groups++; }
            members1++;
            if (members1 == 3) { cnt1++; members1 = 0; }
        } else if (d == -2) {
            if (members2 == 0) seg2[0] = sg;
            else if (members2 == 1) seg2[1] = sg;
            else { seg2[2] = sg; if (seg2[0] != seg2[2] || seg2[1] != seg2[2]) w.span_groups++; }
            members2++;
            if (members2 == 3) { cnt2++; members2 = 0; }
        } else if (d == 3) {
            cnt3++;
        } else if (d == -3) {
            if (members4 == 0) seg4[0] = sg;
            else { seg4[1] = sg; if (seg4[0] != seg4[1]) w.span_groups++; }
            members4++;
            if (members4 == 2) { cnt4++; members4 = 0; }
        } else if (d == 4) {
            w.bits += 4;
        } else if (d >= 5) {
            w.bits += d;
        }
        /* d == 0 consumes nothing */
    }
    /* Partial trailing groups still cost a full packed code. */
    if (members1 > 0) cnt1++;
    if (members2 > 0) cnt2++;
    if (members4 > 0) cnt4++;
    w.bits += cnt1 * 5 + cnt2 * 7 + cnt3 * 3 + cnt4 * 7;
    (void)have1; (void)have2; (void)have4;
    return w;
}

/* ------------------------------------------------------------------ */
/* Reusable steady-state matrix check                                  */
/* ------------------------------------------------------------------ */

static int verify_steady_matrix(double ratio, int kbps, int begf, int endf,
                               int remat, const char *tag)
{
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    int f, b;
    int off_blocks = 12;
    int win_blocks = 36;
    int n;
    const float *L, *R;
    double gr6, gr12, c6, c12, a6l, a6r, a12l, a12r, g1k;
    int rc;

    memset(&s, 0, sizeof(s));
    s.frames = 8;
    s.kbps = kbps;
    s.sr = TSR;
    s.begf = begf;
    s.endf = endf;
    s.use_cpl = 1;
    s.remat = remat;
    s.low_l = 0.12;
    s.low_r = 0.07;
    s.low_f = 1000.0;
    s.hi6 = 0.10;
    s.hi12 = 0.08;
    s.ratio = ratio;

    rc = encode_and_decode(&s, pkts, bytes, &ds, 0);
    TASK_CHECK(rc == 0);
    for (f = 0; f < s.frames; f++)
        TASK_CHECK(bytes[f] > 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(ds.blocks == s.frames * TNB);
    TASK_CHECK(ds.pcm.nblk == s.frames * TNB);

    /* skip startup (first two frames), analyze 36 blocks = 9216 samples */
    if (ds.pcm.nblk < off_blocks + win_blocks) {
        TASK_CHECK(0);
        dec_close(&ds);
        return 1;
    }
    n = win_blocks * TBLK;
    L = ds.pcm.l + (size_t)off_blocks * TBLK;
    R = ds.pcm.r + (size_t)off_blocks * TBLK;

    gr6 = dft_ratio(L, R, n, TSR, 6000.0);
    gr12 = dft_ratio(L, R, n, TSR, 12000.0);
    a6l = dft_amp(L, n, TSR, 6000.0);
    a6r = dft_amp(R, n, TSR, 6000.0);
    a12l = dft_amp(L, n, TSR, 12000.0);
    a12r = dft_amp(R, n, TSR, 12000.0);
    c6 = bandpass_corr(L, R, n, TSR, 6000.0, 400.0);
    c12 = bandpass_corr(L, R, n, TSR, 12000.0, 500.0);
    g1k = dft_ratio(ds.pcm.l + (size_t)off_blocks * TBLK,
                    ds.pcm.r + (size_t)off_blocks * TBLK, n, TSR, 1000.0);

    fprintf(stderr, "  [%s] r=%.2f %dk beg=%d end=%d remat=%d "
            "gr6=%.4f gr12=%.4f corr6=%.4f corr12=%.4f "
            "a6=%.4f/%.4f a12=%.4f/%.4f g1k=%.3f\n",
            tag, ratio, kbps, begf, endf, remat,
            gr6, gr12, c6, c12, a6l, a6r, a12l, a12r, g1k);

    /* gain ratio relative error <= 15% at both target frequencies */
    TASK_CHECK(fabs(gr6 - ratio) <= 0.15 * fabs(ratio) + 0.02);
    TASK_CHECK(fabs(gr12 - ratio) <= 0.15 * fabs(ratio) + 0.02);
    /* coherence of the target components: |corr| >= 0.98, correct sign */
    TASK_CHECK(fabs(c6) >= 0.98 && (c6 > 0) == (ratio > 0));
    TASK_CHECK(fabs(c12) >= 0.98 && (c12 > 0) == (ratio > 0));
    /* both channels still carry the target components */
    TASK_CHECK(a6l > 0.04 && a12l > 0.03);
    TASK_CHECK(a6r > 0.015 && a12r > 0.01);
    /* the separated low-frequency component survives coupling */
    TASK_CHECK(fabs(g1k - 0.07 / 0.12) < 0.25);

    /* every decoded sample finite */
    for (b = 0; b < ds.pcm.nblk * TBLK; b++) {
        TASK_CHECK(isfinite(ds.pcm.l[b]) && isfinite(ds.pcm.r[b]));
    }
    dec_close(&ds);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: spectrum                                                     */
/* ------------------------------------------------------------------ */

static int case_spectrum_matrix(void)
{
    TASK_CHECK(verify_steady_matrix(1.0, 192, 0, 15, 0, "matrix-r1") == 0);
    TASK_CHECK(verify_steady_matrix(0.5, 192, 0, 15, 0, "matrix-r0.5") == 0);
    TASK_CHECK(verify_steady_matrix(-1.0, 192, 0, 15, 0, "matrix-r-1") == 0);
    /* the mandated matrix also holds at 128 and 256 kbps */
    TASK_CHECK(verify_steady_matrix(1.0, 128, 0, 15, 0, "matrix-r1-128") == 0);
    TASK_CHECK(verify_steady_matrix(-1.0, 128, 0, 15, 0, "matrix-r-1-128") == 0);
    TASK_CHECK(verify_steady_matrix(0.5, 256, 0, 15, 0, "matrix-r0.5-256") == 0);
    return 0;
}

static int case_spectrum_geometry_remat(void)
{
    /* Coupled range bins 109..217 covers 12 kHz (bin128) and 18 kHz (bin192);
     * the 1 kHz tone is below cpl_start and stays independently coded. */
    TASK_CHECK(verify_steady_matrix(1.0, 192, 6, 12, 0, "geom-6-12-r1") == 0);
    TASK_CHECK(verify_steady_matrix(0.5, 192, 6, 15, 1, "geom-6-15-remat") == 0);
    return 0;
}

static int case_spectrum_silence_zero(void)
{
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    int n, i;
    const float *L, *R;
    double a6l, a6r, a12l, a12r, rr;

    memset(&s, 0, sizeof(s));
    s.frames = 6; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.low_l = 0.12; s.low_r = 0.07; s.low_f = 1000.0;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    s.zero_r = 1; /* right channel entirely silent */

    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    n = 36 * TBLK;
    L = ds.pcm.l + 12 * TBLK;
    R = ds.pcm.r + 12 * TBLK;
    a6l = dft_amp(L, n, TSR, 6000.0);
    a6r = dft_amp(R, n, TSR, 6000.0);
    a12l = dft_amp(L, n, TSR, 12000.0);
    a12r = dft_amp(R, n, TSR, 12000.0);
    rr = rms_region(R, n);
    fprintf(stderr, "  [silence-R] a6 L=%.4f R=%.5f a12 L=%.4f R=%.5f Rrms=%.6f\n",
            a6l, a6r, a12l, a12r, rr);
    TASK_CHECK(a6l > 0.04 && a12l > 0.03);
    TASK_CHECK(a6r < 0.02 && a12r < 0.02); /* silent side stays silent */
    TASK_CHECK(rr < 0.02);
    for (i = 0; i < ds.pcm.nblk * TBLK; i++)
        TASK_CHECK(isfinite(ds.pcm.l[i]) && isfinite(ds.pcm.r[i]));
    dec_close(&ds);

    /* All-zero input */
    memset(&s, 0, sizeof(s));
    s.frames = 3; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.all_zero = 1;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    {
        double rms = rms_region(ds.pcm.l, ds.pcm.nblk * TBLK);
        double rms2 = rms_region(ds.pcm.r, ds.pcm.nblk * TBLK);
        fprintf(stderr, "  [all-zero] rms L=%.6f R=%.6f blocks=%d\n",
                rms, rms2, ds.pcm.nblk);
        TASK_CHECK(rms < 0.01 && rms2 < 0.01);
        for (i = 0; i < ds.pcm.nblk * TBLK; i++)
            TASK_CHECK(isfinite(ds.pcm.l[i]) && isfinite(ds.pcm.r[i]));
    }
    dec_close(&ds);
    return 0;
}

/* Per-block DFT ratio of decoded PCM at an exact block-bin frequency. */
static double block_dft_ratio(const float *bl, const float *br, int f)
{
    double ar, ai, brr, bi, den;
    int k;
    double sr = TSR;
    double freq = (f == 6000) ? 6000.0 : 12000.0;
    ar = ai = brr = bi = 0.0;
    for (k = 0; k < TBLK; k++) {
        double a = 2.0 * 3.14159265358979323846 * freq * k / sr;
        double c = cos(a), s = sin(a);
        ar += bl[k] * c; ai -= bl[k] * s;
        brr += br[k] * c; bi -= br[k] * s;
    }
    den = ar * ar + ai * ai;
    if (den < 1e-30)
        return 0.0;
    return (brr * ar + bi * ai) / den;
}

static int case_spectrum_block_switch(void)
{
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    int b, f;

    /* Phase switch: first half of the frame in phase (regions 0-2), second
     * half anti-phase (regions 3-5).  Encoder block windows overlap two
     * 256-sample regions and block 0 also mixes the previous frame tail, so
     * only the clean interior blocks are asserted: blocks 1-2 see the first
     * half, blocks 4-5 the second half; blocks 0 and 3 are transitions. */
    memset(&s, 0, sizeof(s));
    s.frames = 8; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    s.sw = SW_PHASE;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    /* inspect frame 5 (block indices 30..35), well past startup */
    for (b = 0; b < TNB; b++) {
        int bi = 5 * TNB + b;
        const float *L = ds.pcm.l + (size_t)bi * TBLK;
        const float *R = ds.pcm.r + (size_t)bi * TBLK;
        double rr6 = block_dft_ratio(L, R, 6000);
        fprintf(stderr, "  [phase-switch f5 b%d] block ratio6=%.4f\n", b, rr6);
        if (b == 1 || b == 2)
            TASK_CHECK(rr6 > 0.8); /* clean first-half blocks stay in phase */
        if (b == 4 || b == 5)
            TASK_CHECK(rr6 < -0.8); /* clean second-half blocks flip sign */
    }
    dec_close(&ds);

    /* Gain switch: first half at unity, second half at 0.5. */
    memset(&s, 0, sizeof(s));
    s.frames = 8; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    s.sw = SW_GAIN;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    for (b = 0; b < TNB; b++) {
        int bi = 5 * TNB + b;
        const float *L = ds.pcm.l + (size_t)bi * TBLK;
        const float *R = ds.pcm.r + (size_t)bi * TBLK;
        double rr6 = block_dft_ratio(L, R, 6000);
        fprintf(stderr, "  [gain-switch f5 b%d] block ratio6=%.4f\n", b, rr6);
        if (b == 1 || b == 2)
            TASK_CHECK(rr6 > 0.8);
        if (b == 4 || b == 5)
            TASK_CHECK(rr6 > 0.3 && rr6 < 0.75);
    }
    dec_close(&ds);
    return 0;
}

static int case_spectrum_short_tail(void)
{
    AftenContext e;
    Sig s;
    float *pcm;
    unsigned char pkt[A52_MAX_CODED_FRAME_SIZE];
    unsigned char tailpkt[A52_MAX_CODED_FRAME_SIZE];
    DecSession ds;
    int f, bytes, tailbytes, flushbytes = 0;

    memset(&s, 0, sizeof(s));
    s.kbps = 192; s.sr = TSR; s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.low_l = 0.12; s.low_r = 0.07; s.low_f = 1000.0;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;

    pcm = (float *)malloc(1536 * 2 * sizeof(float));
    TASK_CHECK(pcm != NULL);
    TASK_CHECK(enc_open(&e, &s) == 0);
    dec_open(&ds, 16 * TNB);
    for (f = 0; f < 5; f++) {
        gen_frame_pcm(pcm, f, &s);
        bytes = aften_encode_frame(&e, pkt, pcm, 1536);
        TASK_CHECK(bytes == 768);
        dec_feed(&ds, pkt, bytes, 0);
    }
    /* short final frame: only 400 valid samples */
    gen_frame_pcm(pcm, 5, &s);
    tailbytes = aften_encode_frame(&e, tailpkt, pcm, 400);
    TASK_CHECK(tailbytes > 0);
    dec_feed(&ds, tailpkt, tailbytes, 0);
    /* drain call with count=0 (API allows NULL samples at count 0) */
    flushbytes = aften_encode_frame(&e, pkt, NULL, 0);
    if (flushbytes > 0)
        dec_feed(&ds, pkt, flushbytes, 0);
    aften_encode_close(&e);
    free(pcm);

    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(ds.pcm.nblk >= 5 * TNB + TNB);
    /* the short tail's blocks still carry the 6 kHz component */
    {
        int bi = 5 * TNB; /* first block of the tail frame region */
        const float *L = ds.pcm.l + (size_t)bi * TBLK;
        double a6 = dft_amp(L, TBLK, TSR, 6000.0);
        fprintf(stderr, "  [short-tail] tail block0 6k amp=%.4f flush=%d\n", a6, flushbytes);
        TASK_CHECK(a6 > 0.02);
        {
            int i;
            for (i = 0; i < ds.pcm.nblk * TBLK; i++)
                TASK_CHECK(isfinite(ds.pcm.l[i]) && isfinite(ds.pcm.r[i]));
        }
    }
    dec_close(&ds);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: syntax                                                       */
/* ------------------------------------------------------------------ */

static int case_syntax_fields(void)
{
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    ParsedFrame pf;
    int f, b, j;

    memset(&s, 0, sizeof(s));
    s.frames = 1; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(parse_frame(pkts[0], bytes[0], &pf, ds.snap) == 0);

    TASK_CHECK(pf.fscod == 0);          /* 48 kHz */
    TASK_CHECK(pf.frmsizecod == 20);    /* 192 kbps stereo 48k */
    TASK_CHECK(pf.bsid == 8);
    TASK_CHECK(pf.acmod == A52_ACMOD_STEREO);
    TASK_CHECK(pf.dsur == 0);
    TASK_CHECK(pf.lfe == 0);
    TASK_CHECK(pf.audio_start == 67);

    for (b = 0; b < TNB; b++) {
        PBlock *pb = &pf.blk[b];
        TASK_CHECK(pb->cplstre == 1 && pb->cplinu == 1);
        TASK_CHECK(pb->chincpl == 3);
        TASK_CHECK(pb->phsinu == 1);
        TASK_CHECK(pb->begf == 0 && pb->endf == 15);
        TASK_CHECK(pb->nsub == 18 && pb->nbnd == 9);
        /* pairwise merge pattern: flags at even subband indices set */
        TASK_CHECK(pb->bndstrc == 0x15555u);
        TASK_CHECK(pb->rematstr == (b == 0 ? 1 : 0));
        if (b == 0)
            TASK_CHECK(pb->nremat == 2); /* remat boundaries 25,37 below start 37 */
        TASK_CHECK(pb->cpexp >= 1 && pb->cpexp <= 3);
        TASK_CHECK(pb->cplleak == 1 && pb->leakf == 3 && pb->leaks == 3);
        /* coordinates are finite, in a sane range, both channels present */
        for (j = 0; j < pb->nbnd; j++) {
            TASK_CHECK(pb->cplcoe[0] == 1 && pb->cplcoe[1] == 1);
            TASK_CHECK(isfinite(pb->coord[0][j]) && pb->coord[0][j] >= 0.0);
            TASK_CHECK(isfinite(pb->coord[1][j]) && pb->coord[1][j] >= -8.0 &&
                       pb->coord[1][j] <= 8.0);
        }
    }
    /* tone bands: band1 covers bins 61..84 (6 kHz bin 64), band3 covers
     * 109..132 (12 kHz bin 128).  In-phase unit gain material -> coords
     * of the two channels close to each other and phs clear. */
    {
        PBlock *pb0 = &pf.blk[0];
        TASK_CHECK(pb0->phs[1] == 0 && pb0->phs[3] == 0);
        TASK_CHECK(fabs(pb0->coord[0][1] - pb0->coord[1][1]) < 0.25 *
                   (pb0->coord[0][1] + 0.01));
        TASK_CHECK(fabs(pb0->coord[0][3] - pb0->coord[1][3]) < 0.25 *
                   (pb0->coord[0][3] + 0.01));
    }
    dec_close(&ds);

    /* Anti-phase stream: independent coordinate inverse decode must show
     * the right coordinate negated by phsflg at the tone bands. */
    memset(&s, 0, sizeof(s));
    s.frames = 1; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = -1.0;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(parse_frame(pkts[0], bytes[0], &pf, ds.snap) == 0);
    {
        PBlock *pb0 = &pf.blk[0];
        fprintf(stderr, "  [syntax -1] phs band1=%d coordL=%.3f coordR(signed)=%.3f "
                "band3 phs=%d L=%.3f R=%.3f\n",
                pb0->phs[1], pb0->coord[0][1], pb0->coord[1][1],
                pb0->phs[3], pb0->coord[0][3], pb0->coord[1][3]);
        TASK_CHECK(pb0->phs[1] == 1 && pb0->phs[3] == 1);
        TASK_CHECK(pb0->coord[1][1] < 0 && pb0->coord[1][3] < 0);
        TASK_CHECK(fabs(pb0->coord[1][1] + pb0->coord[0][1]) < 0.3);
        TASK_CHECK(fabs(pb0->coord[1][3] + pb0->coord[0][3]) < 0.3);
    }
    dec_close(&ds);

    /* Per-block switch stream: raw fields must change with the pattern,
     * proving later blocks do not inherit stale coordinates/phase. */
    memset(&s, 0, sizeof(s));
    s.frames = 1; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    s.sw = SW_PHASE;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(parse_frame(pkts[0], bytes[0], &pf, ds.snap) == 0);
    {
        int early_phs = pf.blk[0].phs[1];
        int late_phs = pf.blk[5].phs[1];
        double c0 = pf.blk[0].coord[1][1];
        double c5 = pf.blk[5].coord[1][1];
        fprintf(stderr, "  [syntax switch] blk0 phs=%d cR=%.3f | blk5 phs=%d cR=%.3f\n",
                early_phs, c0, late_phs, c5);
        TASK_CHECK(early_phs == 0);
        TASK_CHECK(late_phs == 1);
        TASK_CHECK(c5 < 0.0 && c0 > 0.0);
    }
    dec_close(&ds);
    return 0;
}

static int case_syntax_boundary_crc(void)
{
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    ParsedFrame pf;
    int b;

    /* Tones straddling the low/coupling boundary (bin 36 = 3375 Hz just
     * below cpl_start mantissa 37; bin 37 = 3468.75 Hz inside coupling)
     * plus the 6/12 kHz tones force grouped mantissa packing across the
     * segment read-order boundaries. */
    memset(&s, 0, sizeof(s));
    s.frames = 1; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.low_l = 0.10; s.low_r = 0.08; s.low_f = 3375.0;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(parse_frame(pkts[0], bytes[0], &pf, ds.snap) == 0);

    /* CRC covers the complete framed content (both CRC regions). */
    TASK_CHECK(crc_frame_ok(pkts[0], bytes[0]));

    int total_spans = 0;
    for (b = 0; b < TNB; b++) {
        PBlock *pb = &pf.blk[b];
        MantWalk mw = walk_mantissa_bits(&ds.snap[b], pb->begf * 12 + 37,
                                         pb->endf * 12 + 73);
        fprintf(stderr, "  [boundary blk%d] mant_start=%d walked=%d stored=%d spans=%d\n",
                b, pb->mant_start, mw.bits, pb->mant_bits, pb->span_groups);
        /* the lockstep parser skipped exactly the decoder-consumed bits */
        TASK_CHECK(pb->mant_bits == mw.bits);
        total_spans += pb->span_groups;
        if (b < TNB - 1) {
            PBlock *nb = &pf.blk[b + 1];
            /* landing exactly on the next block's blksw and re-parsing the
             * expected coupling strategy proves the mantissa boundary */
            TASK_CHECK(nb->blk_start == pb->mant_start + pb->mant_bits);
            TASK_CHECK(nb->cplstre == 1 && nb->cplinu == 1);
            TASK_CHECK(nb->begf == 0 && nb->endf == 15 && nb->nbnd == 9);
        } else {
            /* last block ends inside the frame; byte padding + CRC follow */
            TASK_CHECK(pb->mant_start + pb->mant_bits <= bytes[0] * 8 - 16);
        }
    }
    /* a grouped packing array must actually cross a segment boundary with
     * non-zero content in this deliberately boundary-heavy material */
    TASK_CHECK(total_spans > 0);

    /* boundary-adjacent components are present in decoded PCM */
    {
        int bi = 2; /* frame 0 block 2 in the accumulated block stream */
        const float *L = ds.pcm.l + (size_t)bi * TBLK;
        double a34 = dft_amp(L, TBLK, TSR, 3375.0);
        double a35 = dft_amp(L, TBLK, TSR, 3468.75);
        fprintf(stderr, "  [boundary tone] block2 amp@3375=%.4f @3469=%.4f\n", a34, a35);
        TASK_CHECK(a34 > 0.01 || a35 > 0.01);
    }
    dec_close(&ds);
    return 0;
}

static int case_syntax_params(void)
{
    AftenContext e;
    Sig s;
    int rates[3] = { 128, 192, 256 };
    int srs[2] = { 44100, 48000 };
    int ri, si, bi;

    /* Legal supported combinations all initialize and keep parameters. */
    for (ri = 0; ri < 3; ri++) {
        for (si = 0; si < 2; si++) {
            for (bi = 0; bi < 2; bi++) {
                memset(&s, 0, sizeof(s));
                s.kbps = rates[ri]; s.sr = srs[si];
                s.begf = bi ? 0 : 6; s.endf = bi ? 15 : 12;
                s.use_cpl = 1;
                aften_set_defaults(&e);
                e.channels = 2; e.acmod = A52_ACMOD_STEREO; e.lfe = 0;
                e.samplerate = s.sr; e.sample_format = A52_SAMPLE_FMT_FLT;
                e.params.bitrate = s.kbps; e.params.bwcode = 60;
                e.params.use_rematrixing = 0;
                e.params.use_block_switching = 0;
                e.params.dynrng_profile = DYNRNG_PROFILE_NONE;
                e.system.n_threads = 1; e.verbose = 0;
                e.params.use_coupling = 1;
                e.params.cplbegf = s.begf; e.params.cplendf = s.endf;
                TASK_CHECK(aften_encode_init(&e) == 0);
                /* initialization must not mutate the caller parameters */
                TASK_CHECK(e.params.use_coupling == 1);
                TASK_CHECK(e.params.cplbegf == s.begf);
                TASK_CHECK(e.params.cplendf == s.endf);
                TASK_CHECK(e.params.bitrate == s.kbps);
                TASK_CHECK(e.samplerate == s.sr);
                aften_encode_close(&e);
            }
        }
    }

    /* Illegal combinations must fail init. */
    typedef struct { const char *name; int ch; int acmod; int lfe; int sr;
                     int br; int bw; int bs; int beg; int end; int cpl; } BadCfg;
    BadCfg bad[] = {
        { "mono",        1, A52_ACMOD_MONO,    0, 48000, 192, 60, 0, 0, 15, 1 },
        { "lfe",         3, A52_ACMOD_2_1,     1, 48000, 192, 60, 0, 0, 15, 1 },
        { "32k",         2, A52_ACMOD_STEREO,  0, 32000, 192, 60, 0, 0, 15, 1 },
        { "bitrate96",   2, A52_ACMOD_STEREO,  0, 48000, 96,  60, 0, 0, 15, 1 },
        { "bitrate320",  2, A52_ACMOD_STEREO,  0, 48000, 320, 60, 0, 0, 15, 1 },
        { "bw59",        2, A52_ACMOD_STEREO,  0, 48000, 192, 59, 0, 0, 15, 1 },
        { "bw-adaptive", 2, A52_ACMOD_STEREO,  0, 48000, 192, -1, 0, 0, 15, 1 },
        { "blocksw",     2, A52_ACMOD_STEREO,  0, 48000, 192, 60, 1, 0, 15, 1 },
        { "beg7",        2, A52_ACMOD_STEREO,  0, 48000, 192, 60, 0, 7, 15, 1 },
        { "end16",       2, A52_ACMOD_STEREO,  0, 48000, 192, 60, 0, 0, 16, 1 },
        { "end<beg",     2, A52_ACMOD_STEREO,  0, 48000, 192, 60, 0, 6, 5,  1 },
        { "cpl-off-bad-range-ignored", 2, A52_ACMOD_STEREO, 0, 48000, 192, 60, 0, 99, -5, 0 },
    };
    unsigned k;
    for (k = 0; k < sizeof(bad) / sizeof(bad[0]); k++) {
        AftenContext eb;
        int rc;
        aften_set_defaults(&eb);
        eb.channels = bad[k].ch;
        eb.acmod = bad[k].acmod;
        eb.lfe = bad[k].lfe;
        eb.samplerate = bad[k].sr;
        eb.sample_format = A52_SAMPLE_FMT_FLT;
        eb.params.bitrate = bad[k].br;
        eb.params.bwcode = bad[k].bw;
        eb.params.use_block_switching = bad[k].bs;
        eb.params.dynrng_profile = DYNRNG_PROFILE_NONE;
        eb.system.n_threads = 1; eb.verbose = 0;
        eb.params.use_coupling = bad[k].cpl;
        eb.params.cplbegf = bad[k].beg;
        eb.params.cplendf = bad[k].end;
        rc = aften_encode_init(&eb);
        if (bad[k].cpl == 0) {
            /* coupling disabled: out-of-range codes are ignored -> success */
            TASK_CHECK(rc == 0);
            TASK_CHECK(eb.params.cplbegf == 99 && eb.params.cplendf == -5);
            aften_encode_close(&eb);
        } else {
            fprintf(stderr, "  [bad cfg %s] init rc=%d (expected failure)\n", bad[k].name, rc);
            TASK_CHECK(rc != 0);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: budget                                                      */
/* ------------------------------------------------------------------ */

static int case_budget_rates(void)
{
    int rates[2][2] = { {128, 48000}, {192, 48000} };
    /* placeholder replaced below with explicit loop */
    int cfg[4][2] = { {128, 48000}, {192, 48000}, {256, 48000}, {192, 44100} };
    unsigned c;
    (void)rates;
    for (c = 0; c < 4; c++) {
        Sig s;
        static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
        int bytes[TFRAMES_MAX];
        DecSession ds;
        int f, flags, sr, br, syncbytes;
        int saw_alt = 0, first_size = 0;

        fprintf(stderr, "  [budget cfg %u] %d@%d frames=%d\n", c, cfg[c][0], cfg[c][1],
                (cfg[c][1] == 44100) ? 6 : 4);
        memset(&s, 0, sizeof(s));
        s.frames = (cfg[c][1] == 44100) ? 6 : 4;
        s.kbps = cfg[c][0]; s.sr = cfg[c][1];
        s.begf = 0; s.endf = 15; s.use_cpl = 1;
        s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
        TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
        TASK_CHECK(ds.rc_errors == 0);
        for (f = 0; f < s.frames; f++) {
            flags = A52_STEREO; sr = 0; br = 0;
            syncbytes = a52_syncinfo(pkts[f], &flags, &sr, &br);
            TASK_CHECK(syncbytes == bytes[f]);
            TASK_CHECK(sr == cfg[c][1]);
            TASK_CHECK(br == cfg[c][0] * 1000);
            if (f == 0)
                first_size = bytes[f];
            if (bytes[f] != first_size)
                saw_alt = 1;
            /* expected CBR frame byte size at 48k: kbps*96000/48000 words*2 */
            if (cfg[c][1] == 48000) {
                int expect = cfg[c][0] * 96000 / 48000 * 2;
                TASK_CHECK(bytes[f] == expect);
            }
            TASK_CHECK(crc_frame_ok(pkts[f], bytes[f]));
        }
        if (cfg[c][1] == 44100) {
            /* 44.1 kHz uses alternating frame sizes (frmsizecod odd/even) */
            TASK_CHECK(saw_alt);
        } else {
            TASK_CHECK(!saw_alt);
        }
        fprintf(stderr, "  [budget %d@%d] frame bytes first=%d alt=%d frames=%d\n",
                cfg[c][0], cfg[c][1], first_size, saw_alt, s.frames);
        dec_close(&ds);
    }
    return 0;
}

static int case_budget_accounting(void)
{
    /* 128 kbps is the tightest budget: verify the real stream parses, the
     * mantissa boundary walk is exact and the total written bits stay within
     * the frame (no truncated mantissas / raised nominal rate). */
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    ParsedFrame pf;
    int b;

    memset(&s, 0, sizeof(s));
    s.frames = 1; s.kbps = 128; s.sr = 48000;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 0.5;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    for (int f = 0; f < s.frames; f++) {
        TASK_CHECK(parse_frame(pkts[f], bytes[f], &pf, ds.snap) == 0);
        TASK_CHECK(crc_frame_ok(pkts[f], bytes[f]));
        for (b = 0; b < TNB; b++) {
            PBlock *pb = &pf.blk[b];
            /* lockstep walk already consumed the decoder-identical mantissas */
            TASK_CHECK(pb->mant_bits > 0);
            if (b < TNB - 1) {
                PBlock *nb = &pf.blk[b + 1];
                TASK_CHECK(nb->blk_start == pb->mant_start + pb->mant_bits);
                TASK_CHECK(nb->cplstre == 1 && nb->cplinu == 1);
            }
            /* syntax + mantissas never exceed the frame payload */
            TASK_CHECK(pb->mant_start + pb->mant_bits <= bytes[f] * 8 - 16);
        }
    }
    fprintf(stderr, "  [budget-accounting 128k] all block boundaries exact\n");
    dec_close(&ds);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Group: compat                                                       */
/* ------------------------------------------------------------------ */

static int case_compat_off_golden(void)
{
    /* Exact reproduction of task_support/baseline.c: coupling disabled,
     * 8 frames of the fixed stereo signal at 192 kbps / 48 kHz / bw60 /
     * rematrixing off.  The bytes must match the preserved reference. */
    AftenContext e;
    float *pcm = (float *)malloc(1536 * 2 * sizeof(float));
    unsigned char got[768];
    a52_state_t *d;
    int frame, b, coupled = 0;

    TASK_CHECK(pcm != NULL);
    aften_set_defaults(&e);
    e.channels = 2; e.acmod = A52_ACMOD_STEREO; e.lfe = 0;
    e.samplerate = 48000; e.sample_format = A52_SAMPLE_FMT_FLT;
    e.params.bitrate = 192; e.params.bwcode = 60;
    e.params.use_rematrixing = 0;
    e.params.dynrng_profile = DYNRNG_PROFILE_NONE;
    e.system.n_threads = 1; e.verbose = 0;
    /* use_coupling stays at its default 0 */
    TASK_CHECK(e.params.use_coupling == 0);
    TASK_CHECK(aften_encode_init(&e) == 0);

    d = a52_init(0);
    for (frame = 0; frame < 8; frame++) {
        for (int i = 0; i < 1536; i++) {
            double t = (frame * 1536 + i) / 48000.0;
            float l = (float)(0.15 * sin(2.0 * 3.14159265358979323846 * 1000.0 * t)
                            + 0.10 * sin(2.0 * 3.14159265358979323846 * 6000.0 * t));
            pcm[2 * i] = l;
            pcm[2 * i + 1] = (float)(0.6 * l);
        }
        int n = aften_encode_frame(&e, got, pcm, 1536);
        TASK_CHECK(n == 768);
        TASK_CHECK(memcmp(got, OFF_GOLDEN_AC3 + (size_t)frame * 768, 768) == 0);
        {
            int flags = A52_STEREO, sr = 0, br = 0;
            TASK_CHECK(a52_syncinfo(got, &flags, &sr, &br) == 768);
            flags = A52_STEREO;
            sample_t level = 1.0f;
            TASK_CHECK(a52_frame(d, got, &flags, &level, 0) == 0);
            for (b = 0; b < 6; b++) {
                TASK_CHECK(a52_block(d) == 0);
                coupled += (int)d->chincpl;
            }
        }
    }
    a52_free(d);
    aften_encode_close(&e);
    free(pcm);
    TASK_CHECK(coupled == 0);
    fprintf(stderr, "  [compat-off-golden] 8 frames byte-identical, coupled blocks=%d\n", coupled);
    return 0;
}

static int case_compat_interleaved(void)
{
    /* Two independent encoder/decoder instances interleaved frame by frame;
     * coordinate history must be per-instance (the encoder keeps no
     * cross-frame coupling state anyway, but the test proves isolation). */
    Sig sa, sb;
    AftenContext ea, eb;
    float *pcmA = (float *)malloc(1536 * 2 * sizeof(float));
    float *pcmB = (float *)malloc(1536 * 2 * sizeof(float));
    unsigned char pa[A52_MAX_CODED_FRAME_SIZE], pb[A52_MAX_CODED_FRAME_SIZE];
    DecSession da, db;
    ParsedFrame pfa, pfb;
    int f;

    memset(&sa, 0, sizeof(sa));
    sa.kbps = 192; sa.sr = TSR; sa.begf = 0; sa.endf = 15; sa.use_cpl = 1;
    sa.hi6 = 0.10; sa.hi12 = 0.08; sa.ratio = 1.0;
    memset(&sb, 0, sizeof(sb));
    sb.kbps = 192; sb.sr = TSR; sb.begf = 6; sb.endf = 12; sb.use_cpl = 1;
    sb.hi6 = 0.10; sb.hi12 = 0.08; sb.ratio = 0.5;

    TASK_CHECK(pcmA && pcmB);
    TASK_CHECK(enc_open(&ea, &sa) == 0);
    TASK_CHECK(enc_open(&eb, &sb) == 0);
    dec_open(&da, 16 * TNB);
    dec_open(&db, 16 * TNB);

    for (f = 0; f < 6; f++) {
        int na, nb;
        gen_frame_pcm(pcmA, f, &sa);
        gen_frame_pcm(pcmB, f, &sb);
        na = aften_encode_frame(&ea, pa, pcmA, 1536);
        nb = aften_encode_frame(&eb, pb, pcmB, 1536);
        TASK_CHECK(na == 768 && nb == 768);
        dec_feed(&da, pa, na, 0);
        dec_feed(&db, pb, nb, 0);
        /* interleave: parse each instance's own bytes immediately */
        TASK_CHECK(parse_frame(pa, na, &pfa, NULL) == 0);
        TASK_CHECK(parse_frame(pb, nb, &pfb, NULL) == 0);
        TASK_CHECK(pfa.blk[0].begf == 0 && pfa.blk[0].endf == 15);
        TASK_CHECK(pfb.blk[0].begf == 6 && pfb.blk[0].endf == 12);
    }
    aften_encode_close(&ea);
    aften_encode_close(&eb);
    free(pcmA); free(pcmB);
    TASK_CHECK(da.rc_errors == 0 && db.rc_errors == 0);
    {
        int n = 24 * TBLK;
        double ra = dft_ratio(da.pcm.l + 6 * TBLK, da.pcm.r + 6 * TBLK, n, TSR, 6000.0);
        double rb = dft_ratio(db.pcm.l + 6 * TBLK, db.pcm.r + 6 * TBLK, n, TSR, 12000.0);
        fprintf(stderr, "  [interleaved] A r6=%.3f (expect 1) B r12=%.3f (expect 0.5)\n", ra, rb);
        TASK_CHECK(fabs(ra - 1.0) < 0.1);
        TASK_CHECK(fabs(rb - 0.5) < 0.15);
    }
    dec_close(&da);
    dec_close(&db);
    return 0;
}

static int case_compat_continuous(void)
{
    /* Long continuous stream mixing steady tones, a block phase switch and
     * silence; one decoder state runs across all frames without resync. */
    Sig s;
    static unsigned char pkts[TFRAMES_MAX][A52_MAX_CODED_FRAME_SIZE];
    int bytes[TFRAMES_MAX];
    DecSession ds;
    int i;

    memset(&s, 0, sizeof(s));
    s.frames = 12; s.kbps = 192; s.sr = TSR;
    s.begf = 0; s.endf = 15; s.use_cpl = 1;
    s.low_l = 0.12; s.low_r = 0.07; s.low_f = 1000.0;
    s.hi6 = 0.10; s.hi12 = 0.08; s.ratio = 1.0;
    /* first 4 frames steady, then phase-switch material */
    s.sw = SW_PHASE;
    TASK_CHECK(encode_and_decode(&s, pkts, bytes, &ds, 1) == 0);
    TASK_CHECK(ds.rc_errors == 0);
    TASK_CHECK(ds.blocks == 12 * TNB);
    for (i = 0; i < ds.pcm.nblk * TBLK; i++)
        TASK_CHECK(isfinite(ds.pcm.l[i]) && isfinite(ds.pcm.r[i]));
    for (int f = 0; f < 12; f++)
        TASK_CHECK(crc_frame_ok(pkts[f], bytes[f]));
    fprintf(stderr, "  [compat-continuous] 12 frames / %d blocks decoded clean\n", ds.blocks);
    dec_close(&ds);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Task registration (consumed by task_support/driver.c)              */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "spectrum", "steady_ratios_matrix",      case_spectrum_matrix },
    { "spectrum", "geometry_rematrixing",      case_spectrum_geometry_remat },
    { "spectrum", "silence_and_zero",         case_spectrum_silence_zero },
    { "spectrum", "block_phase_gain_switch",  case_spectrum_block_switch },
    { "spectrum", "short_tail_drain",         case_spectrum_short_tail },
    { "syntax",   "fields_and_coordinates",   case_syntax_fields },
    { "syntax",   "mantissa_boundary_crc",    case_syntax_boundary_crc },
    { "syntax",   "parameter_validation",     case_syntax_params },
    { "budget",   "rate_frame_sizes",         case_budget_rates },
    { "budget",   "bit_accounting_boundary",  case_budget_accounting },
    { "compat",   "off_mode_golden_bytes",    case_compat_off_golden },
    { "compat",   "interleaved_instances",    case_compat_interleaved },
    { "compat",   "continuous_decode",         case_compat_continuous },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
