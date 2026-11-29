#include "l3_model.h"
#include "minimp3.h"
#include "../task_support/check.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* ================================================================== */
/* Local MSB-first bit writer used only to synthesize independent     */
/* expected main data. It never calls any production bit routine.      */
/* ================================================================== */
typedef struct { uint8_t *p; int bit; } l3_writer;

static void w_init(l3_writer *w, uint8_t *p) { w->p = p; w->bit = 0; }
static void w_put(l3_writer *w, unsigned v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--)
    {
        int b = w->bit++;
        if ((v >> i) & 1u) w->p[b >> 3] |= (uint8_t)(1u << (7 - (b & 7)));
    }
}

static int close_d(double e, double a)
{
    if (!isfinite(e) || !isfinite(a)) return 0;
    return fabs(e - a) <= 3e-6 * (1.0 + fabs(e));
}

/* Independent MPEG-1 scalefactor compression decode (the 16-entry table). */
static const int k_scfc[16] = { 0,1,2,3, 12,5,6,7, 9,10,11,13, 14,15,18,19 };

/* ================================================================== */
/* SCFSI group: exhaustive 16 granule-1 SCFSI nibbles over every       */
/* scalefac_compress / preflag / scalefac_scale, long MPEG-1 window.   */
/* Granule 0 and granule 1 scales are deliberately different.          */
/* ================================================================== */
static int scfsi_case(int nibble)
{
    int sfc, preflag, sfs;
    for (sfc = 0; sfc < 16; sfc++)
    for (preflag = 0; preflag < 2; preflag++)
    for (sfs = 0; sfs < 2; sfs++)
    {
        int part = k_scfc[sfc];
        int widths[4], counts[4], p, band, k;
        static uint8_t md0[512], md1[512];
        l3_writer w0, w1;
        l3_gr_cfg c0, c1;
        l3_scale_result r0, r1;
        l3_cursor cur0, cur1;
        int expect_bit = 0;

        memset(&c0, 0, sizeof c0);
        c0.mpeg1 = 1; c0.channels = 2; c0.n_long = 22;
        c0.scalefac_compress = sfc; c0.global_gain = 200;
        l3_plan_partitions(&c0, widths, counts);
        TASK_CHECK(widths[0] == (part >> 2) && widths[2] == (part & 3));

        memset(md0, 0, sizeof md0); memset(md1, 0, sizeof md1);
        w_init(&w0, md0); w_init(&w1, md1);

        /* write granule 0: every field fresh, deterministic distinct values */
        band = 0;
        for (p = 0; p < 4; p++)
        {
            int k;
            for (k = 0; k < counts[p]; k++, band++)
                if (widths[p]) w_put(&w0, (unsigned)((1 + band*3) & ((1 << widths[p]) - 1)), widths[p]);
        }
        int g0_bits = w0.bit;

        /* granule 1: reused partitions copy g0; fresh ones carry other values */
        band = 0;
        for (p = 0; p < 4; p++)
        {
            int reuse = (nibble >> (3 - p)) & 1;
            int k;
            for (k = 0; k < counts[p]; k++, band++)
            {
                if (!reuse && widths[p])
                    w_put(&w1, (unsigned)((9 + band*5) & ((1 << widths[p]) - 1)), widths[p]);
            }
        }

        memset(&c0, 0, sizeof c0); memset(&c1, 0, sizeof c1);
        c0.mpeg1 = c1.mpeg1 = 1; c0.channels = c1.channels = 2;
        c0.n_long = c1.n_long = 22;
        c0.scalefac_compress = c1.scalefac_compress = sfc;
        c0.preflag = c1.preflag = (uint8_t)preflag;
        c0.scalefac_scale = c1.scalefac_scale = (uint8_t)sfs;
        c0.global_gain = c1.global_gain = 200;
        c0.scfsi = 0; c1.scfsi = nibble; c1.ch = 0;

        l3_cursor_init(&cur0, md0, sizeof md0, 0);
        l3_parse_scalefactors(&cur0, &c0, 0, 0, &r0);
        TASK_CHECK(cur0.bit == g0_bits);
        TASK_CHECK(r0.nbands == 22);

        l3_cursor_init(&cur1, md1, sizeof md1, 0);
        l3_parse_scalefactors(&cur1, &c1, 0, &r0, &r1);
        TASK_CHECK(r1.nbands == 22);

        /* logical bit positions: only non-reused, non-zero-width fields read */
        expect_bit = 0;
        band = 0;
        for (p = 0; p < 4; p++)
        {
            int reuse = (nibble >> (3 - p)) & 1;
            int fi = 0, q;
            /* locate this partition's field record */
            for (q = 0; q < p; q++) if (counts[q]) fi++;
            if (!counts[p]) continue;
            TASK_CHECK(r1.fields[fi].count == counts[p]);
            TASK_CHECK(r1.fields[fi].width == widths[p]);
            TASK_CHECK(r1.fields[fi].reused == reuse);
            if (reuse || widths[p] == 0)
            {
                TASK_CHECK(r1.fields[fi].start_bit == expect_bit);
            } else
            {
                TASK_CHECK(r1.fields[fi].start_bit == expect_bit);
                expect_bit += widths[p] * counts[p];
            }
            /* reused integer scales must equal granule 0 */
            for (k = 0; k < counts[p]; k++)
            {
                int global_band = band + k;
                if (reuse)
                    TASK_CHECK(r1.base_iscf[global_band] == r0.base_iscf[global_band]);
                else if (widths[p])
                    TASK_CHECK(r1.base_iscf[global_band] ==
                               ((9 + global_band*5) & ((1 << widths[p]) - 1)));
            }
            band += counts[p];
        }
        TASK_CHECK(cur1.bit == expect_bit);
        TASK_CHECK(r1.end_bit == expect_bit);

        /* dequantized scales: independent pow quarter-power, finite then tolerance */
        for (band = 0; band < 22; band++)
        {
            int gain_exp = 200 - 4 - 210;
            int quarter = gain_exp - (r1.iscf[band] << (sfs + 1));
            double expect_scf = pow(2.0, 0.25 * quarter);
            TASK_CHECK(isfinite(r1.scf[band]));
            TASK_CHECK(close_d(expect_scf, r1.scf[band]));
            /* preflag raises the integer scalefactor of bands 11..20 */
            if (preflag)
            {
                static const int preamp[10] = { 1,1,1,1,2,2,3,3,3,2 };
                TASK_CHECK(r1.iscf[band] == r1.base_iscf[band] +
                            (band >= 11 && band <= 20 ? preamp[band - 11] : 0));
            }
        }
    }
    return 0;
}

static int scfsi_0(void){ return scfsi_case(0); }
static int scfsi_1(void){ return scfsi_case(1); }
static int scfsi_2(void){ return scfsi_case(2); }
static int scfsi_3(void){ return scfsi_case(3); }
static int scfsi_4(void){ return scfsi_case(4); }
static int scfsi_5(void){ return scfsi_case(5); }
static int scfsi_6(void){ return scfsi_case(6); }
static int scfsi_7(void){ return scfsi_case(7); }
static int scfsi_8(void){ return scfsi_case(8); }
static int scfsi_9(void){ return scfsi_case(9); }
static int scfsi_10(void){ return scfsi_case(10); }
static int scfsi_11(void){ return scfsi_case(11); }
static int scfsi_12(void){ return scfsi_case(12); }
static int scfsi_13(void){ return scfsi_case(13); }
static int scfsi_14(void){ return scfsi_case(14); }
static int scfsi_15(void){ return scfsi_case(15); }

/* ================================================================== */
/* LSF group helpers                                                    */
/* ================================================================== */
static const int k_mod[24] =
    { 5,5,4,4, 5,5,4,1, 4,3,1,1, 5,6,6,1, 4,4,4,1, 4,3,1,1 };

/* independent iteration count mirroring the production LSF loop */
static int lsf_iters(int sfc_in, int ist)
{
    int sfc = sfc_in >> ist, k = ist*12, i, modprod, n = 0;
    while (sfc >= 0)
    {
        for (modprod = 1, i = 3; i >= 0; i--) modprod *= k_mod[k + i];
        sfc -= modprod; k += 4; n++;
    }
    return n;
}

/* All normal-channel legal compression partitions: zero-width, one- and
 * two-iteration, long and short, with bit-position and scale checks. */
static int lsf_partitions(void)
{
    int sfc, short_win;
    for (short_win = 0; short_win < 2; short_win++)
    for (sfc = 0; sfc < 500; sfc++)
    {
        l3_gr_cfg cfg; l3_scale_result sr; l3_cursor cur;
        static uint8_t md[1024]; l3_writer w;
        int widths[4], counts[4], nparts, p, band, expect_end = 0, total_parsed = 0;

        TASK_CHECK(lsf_iters(sfc, 0) <= 2);
        memset(&cfg, 0, sizeof cfg);
        cfg.mpeg1 = 0; cfg.ch = 0; cfg.global_gain = 180;
        if (short_win) { cfg.n_short = 39; } else { cfg.n_long = 22; }
        cfg.scalefac_compress = sfc;
        nparts = l3_plan_partitions(&cfg, widths, counts);
        TASK_CHECK(nparts >= 1 && nparts <= 4);
        for (p = 0; p < 4; p++) total_parsed += counts[p];
        TASK_CHECK(total_parsed <= cfg.n_long + cfg.n_short);

        memset(md, 0, sizeof md); w_init(&w, md);
        band = 0;
        for (p = 0; p < 4; p++)
        {
            int k;
            for (k = 0; k < counts[p]; k++, band++)
                if (widths[p]) w_put(&w, (unsigned)((3 + band*7) & ((1 << widths[p]) - 1)), widths[p]);
            expect_end += widths[p] * counts[p];
        }
        TASK_CHECK(band == total_parsed);

        l3_cursor_init(&cur, md, sizeof md, 0);
        l3_parse_scalefactors(&cur, &cfg, 0, 0, &sr);
        TASK_CHECK(cur.bit == expect_end);
        TASK_CHECK(sr.end_bit == expect_end);
        TASK_CHECK(sr.nbands == cfg.n_long + cfg.n_short);

        for (band = 0; band < total_parsed; band++)
        {
            int expect_v = 0, q, acc = 0;
            for (q = 0; q < 4; q++)
            {
                if (band < acc + counts[q])
                {
                    if (widths[q]) expect_v = (3 + band*7) & ((1 << widths[q]) - 1);
                    break;
                }
                acc += counts[q];
            }
            TASK_CHECK(sr.base_iscf[band] == expect_v);
            TASK_CHECK(isfinite(sr.scf[band]));
        }
    }
    return 0;
}

/* Right-channel intensity: the ist shift, partition offset and all-ones
 * reserved marker identity. */
static int lsf_intensity_right(void)
{
    int sfc;
    for (sfc = 0; sfc < 512; sfc++)
    {
        int it = lsf_iters(sfc, 1);
        l3_gr_cfg cfg; l3_scale_result sr; l3_cursor cur;
        static uint8_t md[1024]; l3_writer w;
        int widths[4], counts[4], p, band;
        if (it > 2) continue;   /* only legal 1-2 iteration partitions */

        memset(&cfg, 0, sizeof cfg);
        cfg.mpeg1 = 0; cfg.ch = 1; cfg.i_stereo = 1; cfg.n_long = 22;
        cfg.global_gain = 190; cfg.scalefac_compress = sfc;
        l3_plan_partitions(&cfg, widths, counts);
        {
            int total = 0, q;
            for (q = 0; q < 4; q++) total += counts[q];
            TASK_CHECK(total <= 22);
        }

        memset(md, 0, sizeof md); w_init(&w, md);
        band = 0;
        for (p = 0; p < 4; p++)
        {
            int k;
            /* write the all-ones reserved value in every non-zero-width field */
            for (k = 0; k < counts[p]; k++, band++)
                if (widths[p]) w_put(&w, (unsigned)((1 << widths[p]) - 1), widths[p]);
        }

        l3_cursor_init(&cur, md, sizeof md, 0);
        l3_parse_scalefactors(&cur, &cfg, 0, 0, &sr);
        TASK_CHECK(sr.nbands == 22);
        for (band = 0; band < 22; band++)
        {
            /* find the width of the band's partition */
            int wb = 0, acc = 0, q, total = 0;
            for (q = 0; q < 4; q++) total += counts[q];
            for (q = 0; q < 4; q++)
            {
                if (band < acc + counts[q]) { wb = widths[q]; break; }
                acc += counts[q];
            }
            if (band < total && wb)
            {
                TASK_CHECK(sr.ist_marker[band] == 1);       /* reserved identity kept */
                TASK_CHECK(sr.base_iscf[band] == (1 << wb) - 1);
            } else
            {
                TASK_CHECK(sr.ist_marker[band] == 0);
                TASK_CHECK(sr.base_iscf[band] == 0);
            }
            TASK_CHECK(isfinite(sr.scf[band]));
        }
    }
    return 0;
}

/* Explicit zero-width and all-ones reserved value round trip. */
static int lsf_zero_and_reserved(void)
{
    l3_gr_cfg cfg; l3_scale_result sr; l3_cursor cur;
    static uint8_t md[256];
    int widths[4], counts[4], band;

    /* sfc=0 -> every field zero width, nothing may be read */
    memset(&cfg, 0, sizeof cfg);
    cfg.mpeg1 = 0; cfg.n_long = 22; cfg.global_gain = 170; cfg.scalefac_compress = 0;
    l3_plan_partitions(&cfg, widths, counts);
    TASK_CHECK(widths[0] == 0 && widths[1] == 0 && widths[2] == 0 && widths[3] == 0);
    memset(md, 0xAB, sizeof md);
    l3_cursor_init(&cur, md, sizeof md, 0);
    l3_parse_scalefactors(&cur, &cfg, 0, 0, &sr);
    TASK_CHECK(cur.bit == 0);
    for (band = 0; band < 22; band++) TASK_CHECK(sr.base_iscf[band] == 0);

    /* a width-3 field: all-ones (7) is reserved, ordinary values are not */
    memset(&cfg, 0, sizeof cfg);
    cfg.mpeg1 = 0; cfg.n_long = 22; cfg.global_gain = 170; cfg.scalefac_compress = 80;
    l3_plan_partitions(&cfg, widths, counts);
    TASK_CHECK(widths[0] == 1);
    {
        l3_writer w; memset(md, 0, sizeof md); w_init(&w, md);
        int p, b = 0;
        for (p = 0; p < 4; p++)
        {
            int k;
            for (k = 0; k < counts[p]; k++, b++)
            {
                if (!widths[p]) continue;
                w_put(&w, (b % 2) ? (unsigned)((1 << widths[p]) - 1) : 2u, widths[p]);
            }
        }
        l3_cursor_init(&cur, md, sizeof md, 0);
        l3_parse_scalefactors(&cur, &cfg, 0, 0, &sr);
        b = 0;
        {
            int p;
            for (p = 0; p < 4; p++)
            {
                int k;
                for (k = 0; k < counts[p]; k++, b++)
                {
                    if (!widths[p]) { TASK_CHECK(sr.ist_marker[b] == 0); continue; }
                    TASK_CHECK(sr.ist_marker[b] == (b % 2));
                }
            }
        }
    }
    return 0;
}

/* Pure short window keeps three distinct subblock gains. */
static int lsf_short_subgain(void)
{
    l3_gr_cfg cfg; l3_scale_result sr; l3_cursor cur;
    static uint8_t md[1024]; l3_writer w;
    int widths[4], counts[4], p, band;
    int subg[3] = { 2, 5, 7 };

    memset(&cfg, 0, sizeof cfg);
    cfg.mpeg1 = 0; cfg.n_short = 39; cfg.global_gain = 200;
    cfg.scalefac_compress = 40; cfg.scalefac_scale = 0;
    cfg.subblock_gain[0] = 2; cfg.subblock_gain[1] = 5; cfg.subblock_gain[2] = 7;
    l3_plan_partitions(&cfg, widths, counts);

    memset(md, 0, sizeof md); w_init(&w, md);
    band = 0;
    for (p = 0; p < 4; p++)
    {
        int k;
        for (k = 0; k < counts[p]; k++, band++)
            if (widths[p]) w_put(&w, (unsigned)(band & ((1 << widths[p]) - 1)), widths[p]);
    }
    l3_cursor_init(&cur, md, sizeof md, 0);
    l3_parse_scalefactors(&cur, &cfg, 0, 0, &sr);
    TASK_CHECK(sr.nbands == 39);
    TASK_CHECK(cur.bit == sr.end_bit);
    for (band = 0; band < 39; band++)
    {
        int which = band % 3;
        int expect_iscf = sr.base_iscf[band] + (subg[which] << 2);
        TASK_CHECK(sr.iscf[band] == expect_iscf);
        {
            int quarter = (200 - 4 - 210) - (sr.iscf[band] << 1);
            double e = pow(2.0, 0.25 * quarter);
            TASK_CHECK(isfinite(sr.scf[band]));
            TASK_CHECK(close_d(e, sr.scf[band]));
        }
    }
    return 0;
}

/* Deterministic intensity / mid-side stereo: MS both on, asymmetric L/R and
 * implicit top-band inheritance, with hand-controlled magnitudes and scales. */
static int lsf_stereo_unit(void)
{
    /* 44.1 kHz MPEG-1 long-window per-band widths (sum to 576), a format table. */
    static const uint8_t widths[23] =
        { 12,12,12,12,12,12, 16,20,24,28,32,40,48,56,64,76,90, 2,2,2,2,2, 0 };
    static int huff[2][L3_GRANULE_SAMPLES];
    l3_scale_result scales[2]; l3_gr_cfg cfg[2];
    double L[L3_GRANULE_SAMPLES], R[L3_GRANULE_SAMPLES];
    int last[3], k, band;
    const double s2 = 1.4142135623730951;

    memset(huff, 0, sizeof huff);
    memset(cfg, 0, sizeof cfg);
    memset(scales, 0, sizeof scales);
    cfg[0].mpeg1 = 1; cfg[0].channels = 2; cfg[0].i_stereo = 1; cfg[0].ms_stereo = 1;
    cfg[0].n_long = 22; cfg[0].scalefac_compress = 0;
    cfg[1] = cfg[0];

    for (band = 0; band < 2; band++)
    {
        scales[band].nbands = 22;
        for (k = 0; k < 22; k++) scales[band].scf[k] = 1.0;  /* unit dequantized scale */
    }
    /* right-channel intensity positions; top band (21) is left unset to verify
     * implicit inheritance from band 20 (position 4). */
    scales[1].base_iscf[2] = 2;    /* pan kl=0.3660 kr=0.6340 */
    scales[1].base_iscf[20] = 4;   /* pan kl=0.6340 kr=0.3660 */

    /* left nonzero across the granule; right nonzero only inside band 0 */
    for (k = 0; k < L3_GRANULE_SAMPLES; k++) huff[0][k] = 1;
    for (k = 0; k < widths[0]; k++) huff[1][k] = 1;

    l3_apply_stereo(cfg, huff, scales, widths, L, R, last);
    TASK_CHECK(last[0] == 0 && last[1] == 0 && last[2] == 0);

    /* band 0 is not intensity: MS both-on gives L=a+b, R=a-b (a=b=1) */
    TASK_CHECK(close_d(2.0, L[0]));
    TASK_CHECK(close_d(0.0, R[0]));

    /* band 2 lies beyond the last nonzero right band -> intensity, position 2.
     * band 2 starts after two 12-wide bands. */
    {
        int band2_off = widths[0] + widths[1];
        TASK_CHECK(band2_off == 24);
        TASK_CHECK(close_d(0.36602540 * s2, L[band2_off]));   /* asymmetric left */
        TASK_CHECK(close_d(0.63397460 * s2, R[band2_off]));   /* asymmetric right */
    }

    /* top band 21 inherits position 4 from band 20; its start is 576-widths[21] */
    {
        int top_off = 0;
        for (band = 0; band < 21; band++) top_off += widths[band];
        TASK_CHECK(top_off == 574);
        TASK_CHECK(close_d(0.63397460 * s2, L[top_off]));
        TASK_CHECK(close_d(0.36602540 * s2, R[top_off]));
    }

    /* LSF intensity: the ldexp shift must come from the RIGHT channel's
     * scalefac_compress. Make left even (sh=0) and right odd (sh=1); an odd
     * intensity position 1 then yields kl = 2^-0.5 (not 2^-0.25). */
    {
        static int h2[2][L3_GRANULE_SAMPLES];
        l3_scale_result sc2[2]; l3_gr_cfg c2[2];
        double L2[L3_GRANULE_SAMPLES], R2[L3_GRANULE_SAMPLES];
        int last2[3], t;
        memset(h2, 0, sizeof h2); memset(c2, 0, sizeof c2); memset(sc2, 0, sizeof sc2);
        c2[0].mpeg1 = c2[1].mpeg1 = 0; c2[0].channels = c2[1].channels = 2;
        c2[0].i_stereo = c2[1].i_stereo = 1;
        c2[0].n_long = c2[1].n_long = 22;
        c2[0].scalefac_compress = 0;   /* even: would imply sh=0 if source were wrong */
        c2[1].scalefac_compress = 1;   /* odd : production uses this -> sh=1 */
        for (t = 0; t < 2; t++)
        {
            sc2[t].nbands = 22;
            for (k = 0; k < 22; k++) sc2[t].scf[k] = 1.0;
        }
        sc2[1].base_iscf[1] = 1;       /* odd intensity position in band 1 */
        for (k = 0; k < L3_GRANULE_SAMPLES; k++) h2[0][k] = 1;
        for (k = 0; k < widths[0]; k++) h2[1][k] = 1;   /* right ends inside band 0 */
        l3_apply_stereo(&c2[0], h2, sc2, widths, L2, R2, last2);
        TASK_CHECK(last2[0] == 0);
        /* band 1 starts at widths[0]=12 and is intensity with ipos=1, sh=1 */
        TASK_CHECK(close_d(pow(2.0, -0.5), L2[widths[0]]));
        TASK_CHECK(close_d(1.0, R2[widths[0]]));
    }
    return 0;
}

/* ================================================================== */
/* Stream group: real frames through mp3dec_decode_frame               */
/* ================================================================== */
#define M1_FRAME 417
#define M1_SIDE  36
#define M1_REGION (M1_FRAME - M1_SIDE)
#define M2_FRAME 208
#define M2_SIDE  21
#define M2_REGION (M2_FRAME - M2_SIDE)
#define SENTINEL 12345.0f

static void putb(uint8_t *p, int *pos, unsigned v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--)
    {
        int b = (*pos)++;
        if ((v >> i) & 1u) p[b >> 3] |= (uint8_t)(1u << (7 - (b & 7)));
    }
}

static void m1_sideinfo(uint8_t *f, int mdb, int scfsi11, int part23, int sfc,
                        int preflag, int sfs, int gg, int mode_ext)
{
    int pos = 32, g;
    f[0]=0xff; f[1]=0xfb; f[2]=0x90; f[3]=(uint8_t)(0x40 | ((mode_ext & 3) << 4));
    putb(f, &pos, (unsigned)mdb, 9);
    putb(f, &pos, (unsigned)scfsi11, 11);
    for (g = 0; g < 4; g++)
    {
        putb(f,&pos,(unsigned)part23,12); putb(f,&pos,0,9); putb(f,&pos,(unsigned)gg,8);
        putb(f,&pos,(unsigned)sfc,4); putb(f,&pos,0,1); putb(f,&pos,0,15);
        putb(f,&pos,0,4); putb(f,&pos,0,3);
        putb(f,&pos,(unsigned)preflag,1); putb(f,&pos,(unsigned)sfs,1); putb(f,&pos,0,1);
    }
}

static int m1_sf_block(uint8_t *p, int bp, int seed)
{
    /* sfc=4 => widths {3,3,0,0}, long partitions {6,5,5,5} (band 21 zeroed) */
    int widths[4] = {3,3,0,0}, counts[4] = {6,5,5,5}, q, k, band = 0;
    for (q = 0; q < 4; q++)
        for (k = 0; k < counts[q]; k++, band++)
            if (widths[q]) putb(p, &bp, (unsigned)((seed + band*7) & 7), widths[q]);
    return bp;
}

/* Compare one decoded granule against the independent oracle end to end.
 * expected_main is the independently built intended main-data buffer (the
 * reservoir prefix plus this frame's local region), so a wrong restore in
 * production cannot make both sides agree. */
static int check_granule_oracle(int frame, int granule, int nch, int mpeg1,
                                const uint8_t *expected_main, int expected_bytes)
{
    int ch, g, k;
    l3_scale_result sr[2]; l3_gr_cfg cfg[2]; l3_scale_result prev[2];
    const uint8_t *hdr = l3_obs_hdr();
    int i_st = (hdr[3] & 0x10) != 0, ms_st = (hdr[3] & 0x20) != 0;

    for (ch = 0; ch < nch; ch++)
    {
        const l3_obs_snap *sp = l3_obs_get_snap(granule*nch + ch);
        TASK_CHECK(sp != 0);
        memset(&cfg[ch], 0, sizeof cfg[ch]);
        cfg[ch].mpeg1 = mpeg1; cfg[ch].channels = nch;
        cfg[ch].i_stereo = i_st; cfg[ch].ms_stereo = ms_st;
        cfg[ch].n_long = sp->n_long; cfg[ch].n_short = sp->n_short;
        cfg[ch].scfsi = sp->scfsi; cfg[ch].scalefac_compress = sp->scalefac_compress;
        cfg[ch].global_gain = sp->global_gain; cfg[ch].scalefac_scale = sp->scalefac_scale;
        cfg[ch].preflag = sp->preflag; cfg[ch].ch = ch;
        for (g = 0; g < 3; g++) cfg[ch].subblock_gain[g] = sp->subblock_gain[g];

        {
            l3_cursor cur;
            /* parse the independent expected buffer at the observed bit window */
            l3_cursor_init(&cur, expected_main, expected_bytes, sp->start_bit);
            l3_parse_scalefactors(&cur, &cfg[ch], sp->sfb,
                                  (granule > 0) ? &prev[ch] : 0, &sr[ch]);
            /* logical bit positions stay aligned even if values were corrupted */
            TASK_CHECK(cur.bit == sp->end_bit);
            TASK_CHECK(sr[ch].end_bit == sp->end_bit);
            TASK_CHECK(sr[ch].nbands == sp->nbands);
        }
        for (k = 0; k < sp->nbands; k++)
        {
            TASK_CHECK(sr[ch].iscf[k] == sp->iscf[k]);
            TASK_CHECK(sr[ch].ist_marker[k] == (sp->ist[k] == -1));
            TASK_CHECK(close_d((double)sp->scf[k], sr[ch].scf[k]));
        }
        prev[ch] = sr[ch];
    }

    if (nch == 2)
    {
        static int huff[2][L3_GRANULE_SAMPLES];
        double L[L3_GRANULE_SAMPLES], R[L3_GRANULE_SAMPLES];
        static float op[2][L3_GRANULE_SAMPLES];
        static uint8_t osfb[L3_MAX_BANDS];
        int onch, onb, last[3], mm = 0;
        for (ch = 0; ch < 2; ch++)
        {
            const l3_obs_snap *sp = l3_obs_get_snap(granule*nch + ch);
            memcpy(huff[ch], sp->huff, sizeof huff[ch]);
        }
        l3_apply_stereo(&cfg[0], huff, sr, l3_obs_get_snap(granule*nch)->sfb, L, R, last);
        TASK_CHECK(l3_obs_post(granule, op, &onch, &onb, osfb));
        TASK_CHECK(onch == 2);
        for (k = 0; k < L3_GRANULE_SAMPLES; k++)
        {
            if (!close_d(op[0][k], L[k]) || !close_d(op[1][k], R[k]))
            {
                if (mm < 4)
                    fprintf(stderr, "spec diff frame=%d granule=%d k=%d obs=(%.8g,%.8g) model=(%.8g,%.8g)\n",
                            frame, granule, k, op[0][k], op[1][k], L[k], R[k]);
                mm++;
            }
        }
        TASK_CHECK(mm == 0);
    }
    return 0;
}

/* Continuous MPEG-1 frames: one frame borrows main data from the tail of the
 * previous physical frame, borrowed and local scales differ; SCFSI and the
 * stereo position change across consecutive frames. */
static int stream_mpeg1_reservoir(void)
{
    static uint8_t stream[M1_FRAME*3];
    static uint8_t fa[M1_FRAME], fb[M1_FRAME], fc[M1_FRAME];
    static uint8_t rA[M1_REGION], rB[M1_REGION], rC[M1_REGION], fullB[M1_REGION + 16];
    /* independently intended main data per frame (prefix + local region) */
    static uint8_t expB[12 + M1_REGION];
    const uint8_t *exp_main[3]; int exp_bytes[3];
    int bp, mdb = 12, fr, off = 0;
    mp3dec_t d; mp3dec_frame_info_t info;
    static float pcm[MINIMP3_MAX_SAMPLES_PER_FRAME + 8];

    memset(fa,0,sizeof fa); memset(fb,0,sizeof fb); memset(fc,0,sizeof fc);
    memset(rA,0,sizeof rA); memset(rB,0,sizeof rB); memset(rC,0,sizeof rC);
    memset(fullB,0,sizeof fullB); memset(expB,0,sizeof expB);

    bp = 0; { int b; for (b = 0; b < 4; b++) bp = m1_sf_block(rA, bp, 1 + b); }
    bp = 0; { int b; for (b = 0; b < 4; b++) bp = m1_sf_block(fullB, bp, 40 + b*13); }
    memcpy(rA + M1_REGION - mdb, fullB, mdb);            /* B prefix saved in A tail */
    memcpy(rB, fullB + mdb, M1_REGION);                   /* B local region differs */
    bp = 0; { int b; for (b = 0; b < 4; b++) bp = m1_sf_block(rC, bp, 80 + b*7); }

    m1_sideinfo(fa, 0, 0x000, 400, 4, 0, 0, 200, 1);      /* I-stereo */
    m1_sideinfo(fb, mdb, 0x111, 400, 4, 0, 0, 200, 2);    /* borrow, I+MS, reuse */
    m1_sideinfo(fc, 0, 0x0A5, 400, 4, 1, 1, 205, 1);      /* no borrow, other SCFSI */
    memcpy(fa + M1_SIDE, rA, M1_REGION);
    memcpy(fb + M1_SIDE, rB, M1_REGION);
    memcpy(fc + M1_SIDE, rC, M1_REGION);
    memcpy(stream, fa, M1_FRAME);
    memcpy(stream + M1_FRAME, fb, M1_FRAME);
    memcpy(stream + 2*M1_FRAME, fc, M1_FRAME);

    /* frame A and C own their region (no borrow); B = borrowed prefix + local */
    memcpy(expB, fullB, mdb);
    memcpy(expB + mdb, rB, M1_REGION);
    exp_main[0] = rA;   exp_bytes[0] = M1_REGION;
    exp_main[1] = expB; exp_bytes[1] = mdb + M1_REGION;
    exp_main[2] = rC;   exp_bytes[2] = M1_REGION;

    mp3dec_init(&d);
    for (fr = 0; fr < 3; fr++)
    {
        int n, i, nz = 0, ngr;
        for (i = 0; i < (int)(sizeof(pcm)/sizeof(pcm[0])); i++) pcm[i] = SENTINEL;
        n = mp3dec_decode_frame(&d, stream + off, (int)sizeof(stream) - off, pcm, &info);
        TASK_CHECK(n == 1152);
        TASK_CHECK(info.frame_bytes == M1_FRAME);
        TASK_CHECK(info.channels == 2);
        TASK_CHECK(info.hz == 44100);
        for (i = 0; i < n*2; i++) { TASK_CHECK(isfinite(pcm[i])); if (pcm[i] != 0.0f) nz++; }
        TASK_CHECK(nz > 0);
        /* output sentinel beyond the produced interleaved samples is untouched */
        for (i = n*2; i < n*2 + 8; i++) TASK_CHECK(pcm[i] == SENTINEL);

        ngr = l3_obs_snap_count() / 2;
        TASK_CHECK(ngr == 2);
        {
            int g, ch;
            for (ch = 0; ch < 2; ch++)
            {
                const l3_obs_snap *sp = l3_obs_get_snap(ch);
                TASK_CHECK(sp->maindata_bytes == exp_bytes[fr]);
            }
            for (g = 0; g < ngr; g++)
                TASK_CHECK(check_granule_oracle(fr, g, 2, 1,
                                                exp_main[fr], exp_bytes[fr]) == 0);
        }
        off += info.frame_bytes;
    }
    TASK_CHECK(off == 3*M1_FRAME);
    return 0;
}

/* MPEG-2 LSF continuous frames: long normal frame then a pure short I-stereo
 * frame, exercised through the real decoder end to end. */
static void m2_sideinfo(uint8_t *f, int sfc, int short_win, const int subg[3],
                        int mode_ext, int sfs, int gg, int mdb)
{
    int pos = 32, g;
    f[0]=0xff; f[1]=0xf3; f[2]=0x80; f[3]=(uint8_t)(0x40 | ((mode_ext & 3) << 4));
    putb(f, &pos, (unsigned)mdb, 10);
    for (g = 0; g < 2; g++)
    {
        putb(f,&pos,500,12); putb(f,&pos,0,9); putb(f,&pos,(unsigned)gg,8);
        putb(f,&pos,(unsigned)sfc,9); putb(f,&pos,short_win?1:0,1);
        if (short_win)
        {
            putb(f,&pos,2,2); putb(f,&pos,0,1); putb(f,&pos,0,10);
            putb(f,&pos,(unsigned)subg[0],3); putb(f,&pos,(unsigned)subg[1],3); putb(f,&pos,(unsigned)subg[2],3);
        } else
        {
            putb(f,&pos,0,15); putb(f,&pos,0,4); putb(f,&pos,0,3);
        }
        putb(f,&pos,(unsigned)sfs,1); putb(f,&pos,0,1);
    }
}

static int stream_mpeg2_lsf(void)
{
    static uint8_t stream[M2_FRAME*2];
    static uint8_t fl[M2_FRAME], fs[M2_FRAME];
    int subg[3] = { 2, 5, 7 }, fr, off = 0;
    mp3dec_t d; mp3dec_frame_info_t info;
    static float pcm[MINIMP3_MAX_SAMPLES_PER_FRAME + 8];

    memset(fl, 0, sizeof fl); memset(fs, 0, sizeof fs);
    m2_sideinfo(fl, 100, 0, subg, 0, 0, 200, 0);   /* long, normal partitions */
    m2_sideinfo(fs, 50, 1, subg, 1, 0, 200, 0);    /* pure short, I-stereo, subgains */
    memcpy(stream, fl, M2_FRAME);
    memcpy(stream + M2_FRAME, fs, M2_FRAME);

    mp3dec_init(&d);
    for (fr = 0; fr < 2; fr++)
    {
        int n, i, nz = 0;
        for (i = 0; i < (int)(sizeof(pcm)/sizeof(pcm[0])); i++) pcm[i] = SENTINEL;
        n = mp3dec_decode_frame(&d, stream + off, (int)sizeof(stream) - off, pcm, &info);
        TASK_CHECK(n == 576);
        TASK_CHECK(info.frame_bytes == M2_FRAME);
        TASK_CHECK(info.channels == 2);
        TASK_CHECK(info.hz == 22050);
        for (i = 0; i < n*2; i++) { TASK_CHECK(isfinite(pcm[i])); if (pcm[i] != 0.0f) nz++; }
        TASK_CHECK(nz > 0);
        for (i = n*2; i < n*2 + 8; i++) TASK_CHECK(pcm[i] == SENTINEL);
        TASK_CHECK(l3_obs_snap_count() == 2);
        TASK_CHECK(l3_obs_get_snap(0)->maindata_bytes == M2_REGION);
        /* mdb=0: intended main data is exactly this frame's local region */
        TASK_CHECK(check_granule_oracle(fr, 0, 2, 0,
                                        stream + off + M2_SIDE, M2_REGION) == 0);
        off += info.frame_bytes;
    }
    TASK_CHECK(off == 2*M2_FRAME);
    return 0;
}

/* MPEG-2 I-stereo frame whose right channel carries an all-ones reserved
 * scalefactor (production maps it to ist_pos -1), with nonzero count1 energy.
 * The independent expected buffer is the frame's own local region (mdb=0). */
static int stream_lsf_reserved(void)
{
    static uint8_t frame[M2_FRAME];
    static uint8_t region[M2_REGION];
    int subg[3] = { 0, 0, 0 }, sfc = 300;
    mp3dec_t d; mp3dec_frame_info_t info;
    static float pcm[MINIMP3_MAX_SAMPLES_PER_FRAME + 8];

    memset(frame, 0, sizeof frame); memset(region, 0, sizeof region);
    m2_sideinfo(frame, sfc, 0, subg, 1, 0, 200, 0);   /* joint, I-stereo, long */

    /* independently lay out both channels' scalefactors in the local region */
    {
        int ch;
        for (ch = 0; ch < 2; ch++)
        {
            l3_gr_cfg cfg; l3_writer w; int widths[4], counts[4], p, band;
            memset(&cfg, 0, sizeof cfg);
            cfg.mpeg1 = 0; cfg.ch = ch; cfg.i_stereo = 1; cfg.n_long = 22;
            cfg.global_gain = 200; cfg.scalefac_compress = sfc;
            l3_plan_partitions(&cfg, widths, counts);
            /* right channel starts its main data at part_23_length (500 bits) */
            w_init(&w, region); w.bit = ch ? 500 : 0;
            band = 0;
            for (p = 0; p < 4; p++)
            {
                int k;
                for (k = 0; k < counts[p]; k++, band++)
                {
                    if (!widths[p]) continue;
                    if (ch == 1)
                        w_put(&w, (unsigned)((1 << widths[p]) - 1), widths[p]); /* reserved */
                    else
                        w_put(&w, (unsigned)((2 + band) & ((1 << widths[p]) - 1)), widths[p]);
                }
            }
        }
    }
    /* huffman area stays zero: tab32 count1 codes still produce nonzero output */
    memcpy(frame + M2_SIDE, region, M2_REGION);

    mp3dec_init(&d);
    {
        int n, i, nz = 0;
        for (i = 0; i < (int)(sizeof(pcm)/sizeof(pcm[0])); i++) pcm[i] = SENTINEL;
        n = mp3dec_decode_frame(&d, frame, (int)sizeof frame, pcm, &info);
        TASK_CHECK(n == 576);
        TASK_CHECK(info.frame_bytes == M2_FRAME);
        TASK_CHECK(info.channels == 2);
        TASK_CHECK(info.hz == 22050);
        for (i = 0; i < n*2; i++) { TASK_CHECK(isfinite(pcm[i])); if (pcm[i] != 0.0f) nz++; }
        TASK_CHECK(nz > 0);
        for (i = n*2; i < n*2 + 8; i++) TASK_CHECK(pcm[i] == SENTINEL);
        TASK_CHECK(l3_obs_snap_count() == 2);
        /* the right channel must expose at least one reserved (-1) marker */
        {
            const l3_obs_snap *sp = l3_obs_get_snap(1);
            int saw_marker = 0, b;
            for (b = 0; b < sp->nbands; b++) if (sp->ist[b] == -1) saw_marker = 1;
            TASK_CHECK(saw_marker == 1);
        }
        TASK_CHECK(check_granule_oracle(0, 0, 2, 0, region, M2_REGION) == 0);
    }
    return 0;
}

/* Two decoder instances interleaved must match running one instance alone. */
static int stream_interleave(void)
{
    static uint8_t stream[M1_FRAME*3];
    static uint8_t fa[M1_FRAME], fb[M1_FRAME], fc[M1_FRAME];
    static uint8_t rA[M1_REGION], rB[M1_REGION], rC[M1_REGION], fullB[M1_REGION + 16];
    int bp, mdb = 12, fr;
    mp3dec_t solo, ia, ib; mp3dec_frame_info_t ia_info, ib_info;
    static float solo_pcm[3][2304], a_pcm[2304], b_pcm[2304];

    memset(fa,0,sizeof fa); memset(fb,0,sizeof fb); memset(fc,0,sizeof fc);
    memset(rA,0,sizeof rA); memset(rB,0,sizeof rB); memset(rC,0,sizeof rC);
    memset(fullB,0,sizeof fullB);
    bp=0; { int b; for (b=0;b<4;b++) bp=m1_sf_block(rA,bp,1+b); }
    bp=0; { int b; for (b=0;b<4;b++) bp=m1_sf_block(fullB,bp,40+b*13); }
    memcpy(rA + M1_REGION - mdb, fullB, mdb);
    memcpy(rB, fullB + mdb, M1_REGION);
    bp=0; { int b; for (b=0;b<4;b++) bp=m1_sf_block(rC,bp,80+b*7); }
    m1_sideinfo(fa,0,0x000,400,4,0,0,200,1);
    m1_sideinfo(fb,mdb,0x111,400,4,0,0,200,2);
    m1_sideinfo(fc,0,0x0A5,400,4,1,1,205,1);
    memcpy(fa+M1_SIDE,rA,M1_REGION); memcpy(fb+M1_SIDE,rB,M1_REGION); memcpy(fc+M1_SIDE,rC,M1_REGION);
    memcpy(stream,fa,M1_FRAME); memcpy(stream+M1_FRAME,fb,M1_FRAME); memcpy(stream+2*M1_FRAME,fc,M1_FRAME);

    mp3dec_init(&solo); mp3dec_init(&ia); mp3dec_init(&ib);
    {
        int off = 0; mp3dec_frame_info_t info;
        for (fr = 0; fr < 3; fr++)
        {
            int n = mp3dec_decode_frame(&solo, stream + off, (int)sizeof(stream) - off,
                                       solo_pcm[fr], &info);
            TASK_CHECK(n == 1152 && info.frame_bytes == M1_FRAME);
            off += info.frame_bytes;
        }
    }
    /* interleave: a0, b0, a1, b1, a2, b2 */
    for (fr = 0; fr < 3; fr++)
    {
        int na = mp3dec_decode_frame(&ia, stream + fr*M1_FRAME,
                                    (int)sizeof(stream) - fr*M1_FRAME, a_pcm, &ia_info);
        int nb = mp3dec_decode_frame(&ib, stream + fr*M1_FRAME,
                                    (int)sizeof(stream) - fr*M1_FRAME, b_pcm, &ib_info);
        int i;
        TASK_CHECK(na == 1152 && nb == 1152);
        TASK_CHECK(ia_info.frame_bytes == M1_FRAME && ib_info.frame_bytes == M1_FRAME);
        for (i = 0; i < 2304; i++)
        {
            TASK_CHECK(close_d((double)solo_pcm[fr][i], (double)a_pcm[i]));
            TASK_CHECK(close_d((double)solo_pcm[fr][i], (double)b_pcm[i]));
        }
    }
    return 0;
}

const struct task_case task_cases[] =
{
    { "scfsi", "nibble_0",  scfsi_0 },
    { "scfsi", "nibble_1",  scfsi_1 },
    { "scfsi", "nibble_2",  scfsi_2 },
    { "scfsi", "nibble_3",  scfsi_3 },
    { "scfsi", "nibble_4",  scfsi_4 },
    { "scfsi", "nibble_5",  scfsi_5 },
    { "scfsi", "nibble_6",  scfsi_6 },
    { "scfsi", "nibble_7",  scfsi_7 },
    { "scfsi", "nibble_8",  scfsi_8 },
    { "scfsi", "nibble_9",  scfsi_9 },
    { "scfsi", "nibble_10", scfsi_10 },
    { "scfsi", "nibble_11", scfsi_11 },
    { "scfsi", "nibble_12", scfsi_12 },
    { "scfsi", "nibble_13", scfsi_13 },
    { "scfsi", "nibble_14", scfsi_14 },
    { "scfsi", "nibble_15", scfsi_15 },
    { "lsf", "partitions",      lsf_partitions },
    { "lsf", "intensity_right", lsf_intensity_right },
    { "lsf", "zero_reserved",   lsf_zero_and_reserved },
    { "lsf", "short_subgain",   lsf_short_subgain },
    { "lsf", "stereo_unit",     lsf_stereo_unit },
    { "stream", "mpeg1_reservoir", stream_mpeg1_reservoir },
    { "stream", "mpeg2_lsf",       stream_mpeg2_lsf },
    { "stream", "lsf_reserved",    stream_lsf_reserved },
    { "stream", "interleave",      stream_interleave },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
