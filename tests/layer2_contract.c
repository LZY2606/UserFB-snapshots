/*
    tests/layer2_contract.c — independent contract regression for the MPEG Audio Layer II
    branch of minimp3 (grouped quantization, SCFSI scalefactor multiplexing, whole frames).

    The expectations in this file come from an independent model of the format:
    a private bit writer/reader, the ISO bit-allocation tables as format constants,
    the SCFSI slot map, and the scale formula 2*2^(-index/3)/levels computed in double.
    The model never calls the production get_bits / de-grouping / dequantize helpers and
    never caches production output as expected values, so a difference is localized to a
    specific codeword, subband and bit position instead of just re-decoding PCM.

    Build contract (see task_support/build.sh): this file is compiled together with
    task_support/main.c, which provides main() and task_check().  We only implement
    task_group() here.
*/

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD

/* Read-only observation point: the production decoder calls this right after
   L12_apply_scf_384() and before synthesis, only in this test build. */
static void l12_test_observe(int igr, const float *grbuf);
#define MINIMP3_L12_TEST_OBSERVE(igr, grbuf) l12_test_observe((igr), (grbuf))

#include "minimp3.h"
#include "task_support/check.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* localized comparisons: on mismatch, print the exact codeword / subband / */
/* bit position before TASK_CHECK reports CONTENT_MISMATCH                  */
/* ------------------------------------------------------------------------ */

static void expect_eq(long actual, long want, const char *what, long p1, long p2, long p3)
{
    if (actual != want)
        fprintf(stderr, "L2CONTRACT %s: got=%ld want=%ld at (%ld,%ld,%ld)\n",
                what, actual, want, p1, p2, p3);
    TASK_CHECK(actual == want, what);
}

static void expect_close(double actual, double want, const char *what, long p1, long p2, long p3)
{
    double tol = 2e-6*(1.0 + fabs(want));
    if (!(fabs(actual - want) <= tol))
        fprintf(stderr, "L2CONTRACT %s: got=%.9g want=%.9g tol=%.3g at (%ld,%ld,%ld)\n",
                what, actual, want, tol, p1, p2, p3);
    TASK_CHECK(fabs(actual - want) <= tol, what);
}

/* ------------------------------------------------------------------------ */
/* independent bit stream writer / reader (MSB first, as in the format)     */
/* ------------------------------------------------------------------------ */

typedef struct { uint8_t *buf; long pos; } bitw_t;
typedef struct { const uint8_t *buf; long pos; } bitr_t;

static void bw_init(bitw_t *w, uint8_t *buf) { w->buf = buf; w->pos = 0; }

static void bw_put(bitw_t *w, unsigned v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--)
    {
        long p = w->pos++;
        if ((v >> i) & 1)
            w->buf[p >> 3] |= (uint8_t)(0x80 >> (p & 7));
    }
}

static unsigned br_get(bitr_t *r, int n)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < n; i++)
    {
        long p = r->pos++;
        v = (v << 1) | ((r->buf[p >> 3] >> (7 - (p & 7))) & 1u);
    }
    return v;
}

/* ------------------------------------------------------------------------ */
/* format constants (ISO/IEC 11172-3 Layer II): bit-allocation code tables, */
/* MPEG-1 allocation table bounds, bitrate table, SCFSI slot multiplexing   */
/* ------------------------------------------------------------------------ */

static const uint8_t k_ba_tab[] = {
    0,17, 3, 4, 5,6,7, 8,9,10,11,12,13,14,15,16,
    0,17,18, 3,19,4,5, 6,7, 8, 9,10,11,12,13,16,
    0,17,18, 3,19,4,5,16,
    0,17,18,16,
    0,17,18,19, 4,5,6, 7,8, 9,10,11,12,13,14,15,
    0,17,18, 3,19,4,5, 6,7, 8, 9,10,11,12,13,14,
    0, 2, 3, 4, 5,6,7, 8,9,10,11,12,13,14,15,16
};
static const struct { uint8_t off, width, bands; } k_alloc_mpeg1_l2[4] = {
    { 0, 4, 3 }, { 16, 4, 8 }, { 32, 3, 12 }, { 40, 2, 7 }
};
/* effective MPEG-1 Layer II bitrate row as implemented in minimp3.h (kbps per index) */
static const int k_brate_mpeg1_l2[16] = { 0,32,48,56,64,80,96,112,128,160,192,224,256,320,384,0 };

/* scfcod -> which transmitted 6-bit field feeds each of the three 12-subband slots */
static const int k_scf_slot_map[4][3] = { {0,1,2}, {0,0,1}, {0,0,0}, {0,1,1} };
static const int k_scf_field_count[4] = { 3, 2, 1, 2 };

static int ba_levels(int ba)      { return ba < 17 ? (1 << ba) - 1 : (2 << (ba - 17)) + 1; }
static int ba_group_mod(int ba)   { return (2 << (ba - 17)) + 1; }              /* 3, 5, 9 */
static int ba_group_bits(int mod) { return mod == 3 ? 5 : mod == 5 ? 7 : 10; }  /* mod^3-1 fits */

static double scf_model(int idx, int levels)
{
    return 2.0*pow(2.0, -idx/3.0)/levels;
}

static void ba_row_for_band(int band, int *tab_off, int *width)
{
    int r, start = 0;
    for (r = 0; r < 4; r++)
    {
        if (band < start + k_alloc_mpeg1_l2[r].bands)
        {
            *tab_off = k_alloc_mpeg1_l2[r].off;
            *width   = k_alloc_mpeg1_l2[r].width;
            return;
        }
        start += k_alloc_mpeg1_l2[r].bands;
    }
    *tab_off = 40; *width = 2; /* unreachable for band < 30 */
}

static int ba_code_for(const uint8_t *tab, int width, int ba)
{
    int i, n = 1 << width;
    for (i = 0; i < n; i++)
        if (tab[i] == ba)
            return i;
    return -1;
}

/* ------------------------------------------------------------------------ */
/* observation storage for the frames group                                 */
/* ------------------------------------------------------------------------ */

static float g_obs[3][1152];
static int   g_obs_seq[8];
static int   g_obs_count;

static void l12_test_observe(int igr, const float *grbuf)
{
    if (g_obs_count < 8)
        g_obs_seq[g_obs_count] = igr;
    if (igr >= 0 && igr < 3)
        memcpy(g_obs[igr], grbuf, sizeof g_obs[0]);
    g_obs_count++;
}

/* ------------------------------------------------------------------------ */
/* digits: how 3 samples of 3/5/9 levels form one 5/7/10-bit codeword       */
/* ------------------------------------------------------------------------ */

static int group_digits(void)
{
    static const int mods[3]   = { 3, 5, 9 };
    static const int cwbits[3] = { 5, 7, 10 }; /* bits that hold mod^3-1 = 26, 124, 728 */
    int g, off, t0, t1, t2, j, k;

    for (g = 0; g < 3; g++)
    {
        int mod = mods[g], cwb = cwbits[g], ba_grp = 17 + g;
        for (off = 0; off < 8; off++) /* start bit offset: force reads across byte edges */
        {
            for (t0 = 0; t0 < mod; t0++)
            for (t1 = 0; t1 < mod; t1++)
            for (t2 = 0; t2 < mod; t2++)
            {
                uint8_t buf[32];
                bitw_t w;
                bs_t bs;
                L12_scale_info sci;
                float gr[576*2];
                int t[3], pre_v[4][3], post_v[4][3], r;
                /* independent packing: the first sample is the least significant
                   base-mod digit of the codeword */
                unsigned code;
                t[0] = t0; t[1] = t1; t[2] = t2;
                code = (unsigned)(t0 + mod*(t1 + mod*t2));

                memset(buf, 0, sizeof buf);
                bw_init(&w, buf);
                for (j = 0; j < off; j++)
                    bw_put(&w, 1, 1); /* filler bits shift the start offset */
                for (j = 0; j < 4; j++) /* one j-pass per 3-sample group in a granule */
                {
                    for (k = 0; k < 3; k++)
                    {
                        pre_v[j][k]  = (j*5 + k*9 + 1) & 15;
                        post_v[j][k] = (j*3 + k*5 + 2) & 7;
                        bw_put(&w, (unsigned)pre_v[j][k], 4); /* leading plain samples */
                    }
                    bw_put(&w, code, cwb);                    /* the grouped codeword under test */
                    for (k = 0; k < 3; k++)
                        bw_put(&w, (unsigned)post_v[j][k], 3); /* trailing plain samples */
                }

                memset(&sci, 0, sizeof sci);
                sci.total_bands  = 2;
                sci.stereo_bands = 2;
                sci.bitalloc[0] = 4;              /* plain, ch0 band0 */
                sci.bitalloc[1] = (uint8_t)ba_grp;/* grouped, ch1 band0 */
                sci.bitalloc[2] = 3;              /* plain, ch0 band1 */
                sci.bitalloc[3] = 0;              /* zero allocation, ch1 band1 */
                for (j = 0; j < 576*2; j++)
                    gr[j] = 1.0e30f;

                bs_init(&bs, buf, sizeof buf);
                bs.pos = off;
                r = L12_dequantize_granule(gr, &bs, &sci, 3);

                expect_eq(r, 12, "digits: granule sample count", g, off, (long)code);
                expect_eq(bs.pos, off + 4*(3*4 + cwb + 3*3),
                          "digits: consumed bits (zero-alloc subband reads nothing)", g, off, (long)code);
                for (j = 0; j < 4; j++)
                    for (k = 0; k < 3; k++)
                    {
                        expect_eq((long)gr[3*j + k], pre_v[j][k] - 7,
                                  "digits: leading plain sample", (long)code, j*3 + k, off);
                        expect_eq((long)gr[576 + 3*j + k], t[k] - mod/2,
                                  "digits: grouped sample order/value", (long)code, k, j);
                        expect_eq((long)gr[18 + 3*j + k], post_v[j][k] - 3,
                                  "digits: trailing plain sample", (long)code, j*3 + k, off);
                        TASK_CHECK(gr[576 + 18 + 3*j + k] == 1.0e30f,
                                   "digits: zero-allocation subband untouched");
                    }
            }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* shared frame plan / independent model for the scfsi and frames groups    */
/* ------------------------------------------------------------------------ */

#define MAX_BANDS 30

typedef struct
{
    int nch;      /* 1 = mono, 2 = two-channel */
    int joint;    /* joint stereo: subbands >= sbands share ch0 sample codewords */
    int nbands;   /* total subbands per channel */
    int sbands;   /* joint-stereo boundary (0 for mono, nbands for plain stereo) */
    int seed;
    int ba[2][MAX_BANDS];      /* transmitted bit allocation (ch1 only inside boundary) */
    int scode[2][MAX_BANDS];   /* 2-bit scfsi per subband with nonzero allocation */
    int sidx[2][MAX_BANDS][3]; /* transmitted 6-bit scalefactor indices */
} l2_plan_t;

typedef struct
{
    double scf[2][MAX_BANDS][3];   /* scale per subband and 12-subband slot */
    int    deq[2][MAX_BANDS][3][12]; /* de-centered integers per granule */
    long   bits_after_scf, bits_total;
} l2_model_t;

/* allocation visible in the stream for a subband (ch1 outside the joint
   boundary shares the ch0 allocation code; mono has no ch1 allocation) */
static int ba_stream(const l2_plan_t *p, int c, int b)
{
    if (c == 0) return p->ba[0][b];
    if (b < p->sbands) return p->ba[1][b];
    return p->joint ? p->ba[0][b] : 0;
}

/* allocation used for sample codewords (ch1 outside the boundary sends none) */
static int sample_ba(const l2_plan_t *p, int c, int b)
{
    if (c == 1 && b >= p->sbands) return 0;
    return ba_stream(p, c, b);
}

static int plan_lin(const l2_plan_t *p, int c, int b, int igr, int j, int k, int ba)
{
    return (int)((unsigned)(b*3 + c*5 + igr*13 + j*7 + k*11 + p->seed*17) % (unsigned)(1 << ba));
}

static int plan_grp(const l2_plan_t *p, int c, int b, int igr, int j, int k, int mod)
{
    return (b + c*2 + igr*2 + j + k*3 + p->seed) % mod;
}

static void plan_defaults(l2_plan_t *p, int nch, int joint, int ext, int seed)
{
    int b, c, f;
    memset(p, 0, sizeof *p);
    p->nch   = nch;
    p->joint = joint;
    p->seed  = seed;
    p->nbands = 30; /* MPEG-1, 44.1 kHz, per-channel bitrate >= 96 kbps */
    p->sbands = (nch == 1) ? 0 : (joint ? 4*ext + 4 : 30);
    for (b = 0; b < MAX_BANDS; b++)
        for (c = 0; c < 2; c++)
        {
            p->scode[c][b] = (b + 2*c) & 3; /* all four SCFSI patterns appear */
            for (f = 0; f < 3; f++)
                p->sidx[c][b][f] = (b*3 + c*17 + f*29 + 5 + seed) & 63; /* distinct per segment */
        }
    /* forced coverage of the boundary scalefactor indices */
    p->sidx[0][0][0] = 0;
    p->sidx[0][1][0] = 1;
    p->sidx[0][3][0] = 2;
    p->sidx[0][4][0] = 62;
    p->sidx[0][2][0] = 63;
}

/* serialize the plan into a Layer II payload (everything after the header) */
static long l2_write_payload(const l2_plan_t *p, uint8_t *out)
{
    bitw_t w;
    int b, c, t, igr, j, k;
    bw_init(&w, out);
    for (b = 0; b < p->nbands; b++) /* bit allocation */
    {
        int off, wd, code;
        ba_row_for_band(b, &off, &wd);
        code = ba_code_for(k_ba_tab + off, wd, p->ba[0][b]);
        TASK_CHECK(code >= 0, "payload: ch0 bitalloc code exists");
        bw_put(&w, (unsigned)code, wd);
        if (b < p->sbands)
        {
            code = ba_code_for(k_ba_tab + off, wd, p->ba[1][b]);
            TASK_CHECK(code >= 0, "payload: ch1 bitalloc code exists");
            bw_put(&w, (unsigned)code, wd);
        }
    }
    for (b = 0; b < p->nbands; b++) /* scfsi, subband order (band, channel) */
        for (c = 0; c < 2; c++)
            if (ba_stream(p, c, b))
                bw_put(&w, (unsigned)p->scode[c][b], 2);
    for (b = 0; b < p->nbands; b++) /* scalefactor indices per SCFSI slot map */
        for (c = 0; c < 2; c++)
        {
            int sc;
            if (!ba_stream(p, c, b))
                continue;
            sc = p->scode[c][b];
            for (t = 0; t < 3; t++)
                if (!t || k_scf_slot_map[sc][t] != k_scf_slot_map[sc][t - 1])
                    bw_put(&w, (unsigned)p->sidx[c][b][k_scf_slot_map[sc][t]], 6);
        }
    for (igr = 0; igr < 3; igr++) /* subband samples, granule by granule */
        for (j = 0; j < 4; j++)
            for (b = 0; b < p->nbands; b++)
                for (c = 0; c < 2; c++)
                {
                    int ba = sample_ba(p, c, b);
                    if (!ba)
                        continue;
                    if (ba < 17)
                    {
                        for (k = 0; k < 3; k++)
                            bw_put(&w, (unsigned)plan_lin(p, c, b, igr, j, k, ba), ba);
                    } else
                    {
                        int mod = ba_group_mod(ba);
                        unsigned code = (unsigned)(plan_grp(p, c, b, igr, j, 0, mod)
                                        + mod*(plan_grp(p, c, b, igr, j, 1, mod)
                                        + mod* plan_grp(p, c, b, igr, j, 2, mod)));
                        bw_put(&w, code, ba_group_bits(mod));
                    }
                }
    return w.pos;
}

/* independently read the payload back and derive the expected scales and
   de-centered integers; read-back values are checked against the plan */
static void l2_read_model(const l2_plan_t *p, const uint8_t *payload, l2_model_t *m)
{
    bitr_t r;
    int b, c, t, igr, j, k;
    int sidx[2][MAX_BANDS][3];
    memset(m, 0, sizeof *m);
    memset(sidx, 0, sizeof sidx);
    r.buf = payload;
    r.pos = 0;
    for (b = 0; b < p->nbands; b++)
    {
        int off, wd, code;
        ba_row_for_band(b, &off, &wd);
        code = (int)br_get(&r, wd);
        expect_eq(k_ba_tab[off + code], p->ba[0][b], "model: ch0 bitalloc readback", b, code, 0);
        if (b < p->sbands)
        {
            code = (int)br_get(&r, wd);
            expect_eq(k_ba_tab[off + code], p->ba[1][b], "model: ch1 bitalloc readback", b, code, 0);
        }
    }
    for (b = 0; b < p->nbands; b++)
        for (c = 0; c < 2; c++)
            if (ba_stream(p, c, b))
                expect_eq((long)br_get(&r, 2), p->scode[c][b], "model: scfsi readback", b, c, 0);
    for (b = 0; b < p->nbands; b++)
        for (c = 0; c < 2; c++)
        {
            int ba = ba_stream(p, c, b), sc;
            if (!ba)
                continue;
            sc = p->scode[c][b];
            for (t = 0; t < 3; t++)
                if (!t || k_scf_slot_map[sc][t] != k_scf_slot_map[sc][t - 1])
                {
                    int f = k_scf_slot_map[sc][t];
                    sidx[c][b][f] = (int)br_get(&r, 6);
                    expect_eq(sidx[c][b][f], p->sidx[c][b][f], "model: scalefactor index readback", b, c, f);
                }
        }
    m->bits_after_scf = r.pos;
    for (b = 0; b < p->nbands; b++)
        for (c = 0; c < 2; c++)
        {
            int ba = ba_stream(p, c, b), sc = p->scode[c][b];
            if (!ba)
                continue;
            for (t = 0; t < 3; t++)
                m->scf[c][b][t] = scf_model(sidx[c][b][k_scf_slot_map[sc][t]], ba_levels(ba));
        }
    for (igr = 0; igr < 3; igr++)
        for (j = 0; j < 4; j++)
            for (b = 0; b < p->nbands; b++)
                for (c = 0; c < 2; c++)
                {
                    int ba = sample_ba(p, c, b);
                    if (!ba)
                        continue;
                    if (ba < 17)
                    {
                        int half = (1 << (ba - 1)) - 1;
                        for (k = 0; k < 3; k++)
                        {
                            int v = (int)br_get(&r, ba);
                            expect_eq(v, plan_lin(p, c, b, igr, j, k, ba),
                                      "model: plain sample readback", b, c, igr*12 + 3*j + k);
                            m->deq[c][b][igr][3*j + k] = v - half;
                        }
                    } else
                    {
                        int mod = ba_group_mod(ba);
                        unsigned code = br_get(&r, ba_group_bits(mod));
                        unsigned want = (unsigned)(plan_grp(p, c, b, igr, j, 0, mod)
                                        + mod*(plan_grp(p, c, b, igr, j, 1, mod)
                                        + mod* plan_grp(p, c, b, igr, j, 2, mod)));
                        expect_eq((long)code, (long)want, "model: grouped codeword readback", b, c, igr*4 + j);
                        for (k = 0; k < 3; k++) /* forward description from the plan */
                            m->deq[c][b][igr][3*j + k] = plan_grp(p, c, b, igr, j, k, mod) - mod/2;
                    }
                }
    m->bits_total = r.pos;
}

/* expected subband value after scalefactor application */
static double l2_expected(const l2_plan_t *p, const l2_model_t *m, int c, int b, int igr, int t)
{
    int src = (c == 1 && b >= p->sbands) ? 0 : c; /* joint: ch1 reuses ch0 samples */
    return m->deq[src][b][igr][t]*m->scf[c][b][igr];
}

/* ------------------------------------------------------------------------ */
/* scfsi: scalefactor multiplexing and joint-stereo boundary                */
/* ------------------------------------------------------------------------ */

static int group_scfsi(void)
{
    /* Part A: raw 6-bit field multiplexing for all four scfcod patterns */
    {
        uint8_t ba[8]       = { 17, 4, 19, 2, 0, 18, 5, 16 };
        uint8_t scfcode[8]  = {  0, 1,  2, 3, 6,  3, 2,  0 };
        int idx[8][3] = { /* deliberately different per segment, incl. 0,1,2,62,63 */
            {  0, 31, 63 }, /* scfcod 0: three fields */
            {  1, 62,  0 }, /* scfcod 1: slots 0 and 2 */
            {  2,  0,  0 }, /* scfcod 2: single field reused for all slots */
            { 63,  1,  0 }, /* scfcod 3: slots 0 and 1 */
            {  0,  0,  0 }, /* no allocation: nothing transmitted */
            { 60,  5,  0 }, /* scfcod 3 */
            { 17,  0,  0 }, /* scfcod 2 */
            { 42, 21,  7 }, /* scfcod 0 */
        };
        int off, b, t;
        for (off = 0; off < 8; off++)
        {
            uint8_t buf[64];
            bitw_t w;
            bs_t bs;
            float scf[3*8];
            int nfields = 0;
            memset(buf, 0, sizeof buf);
            bw_init(&w, buf);
            for (b = 0; b < off; b++)
                bw_put(&w, 1, 1);
            for (b = 0; b < 8; b++)
            {
                int sc;
                if (!ba[b])
                    continue;
                sc = scfcode[b];
                nfields += k_scf_field_count[sc];
                for (t = 0; t < 3; t++)
                    if (!t || k_scf_slot_map[sc][t] != k_scf_slot_map[sc][t - 1])
                        bw_put(&w, (unsigned)idx[b][k_scf_slot_map[sc][t]], 6);
            }
            bs_init(&bs, buf, sizeof buf);
            bs.pos = off;
            memset(scf, 0, sizeof scf);
            L12_read_scalefactors(&bs, ba, scfcode, 8, scf);
            expect_eq(bs.pos, off + 6*nfields, "scfsi: number of 6-bit fields consumed", off, 0, 0);
            for (b = 0; b < 8; b++)
            {
                if (!ba[b])
                {
                    for (t = 0; t < 3; t++)
                        TASK_CHECK(scf[3*b + t] == 0.0f, "scfsi: zero-allocation subband keeps zero scale");
                    continue;
                }
                for (t = 0; t < 3; t++)
                    expect_close(scf[3*b + t],
                                 scf_model(idx[b][k_scf_slot_map[scfcode[b]][t]], ba_levels(ba[b])),
                                 "scfsi: scale per 12-subband slot", b, t, off);
            }
        }
    }

    /* Part B: joint-stereo boundary at function level — own codewords inside,
       shared sample codewords but two distinct scale sets outside */
    {
        static const int ba0[MAX_BANDS] = {
            17,17,17, 19,19,19,19, 4,4,4,4, 18,18,18,18, 3,3,3,3,3,3,3,3, 0,0,0,0,0,0,0
        };
        static const int ba1[MAX_BANDS] = {
            5,5,5, 18,18,18,18, 6,6,6,6, 4, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
        };
        uint8_t hdr[4];
        uint8_t payload[768];
        l2_plan_t p;
        l2_model_t m;
        bs_t bs;
        L12_scale_info sci;
        float gr[1152];
        long bits;
        int b, c, t, igr, r;

        hdr[0] = 0xFF;
        hdr[1] = 0xFD;                          /* MPEG-1, Layer II, no CRC */
        hdr[2] = (uint8_t)(10 << 4);            /* 192 kbps, 44.1 kHz */
        hdr[3] = (uint8_t)((1 << 6) | (2 << 4));/* joint stereo, ext=2 -> 12 stereo bands */

        plan_defaults(&p, 2, 1, 2, 3);
        memcpy(p.ba[0], ba0, sizeof ba0);
        memcpy(p.ba[1], ba1, sizeof ba1);
        memset(payload, 0, sizeof payload);
        bits = l2_write_payload(&p, payload);
        TASK_CHECK(bits <= (long)sizeof payload*8, "scfsi: payload fits buffer");
        l2_read_model(&p, payload, &m);

        bs_init(&bs, payload, (int)((bits + 7)/8) + 8);
        L12_read_scale_info(hdr, &bs, &sci);
        expect_eq(sci.total_bands, 30, "scfsi: total subbands", 0, 0, 0);
        expect_eq(sci.stereo_bands, 12, "scfsi: joint-stereo boundary", 0, 0, 0);
        expect_eq(bs.pos, m.bits_after_scf, "scfsi: scale-info bit consumption", 0, 0, 0);
        for (b = 0; b < 30; b++)
        {
            expect_eq(sci.bitalloc[2*b], p.ba[0][b], "scfsi: ch0 bitalloc", b, 0, 0);
            expect_eq(sci.bitalloc[2*b + 1], b < 12 ? p.ba[1][b] : 0,
                      "scfsi: ch1 bitalloc (zeroed outside boundary)", b, 1, 0);
            for (c = 0; c < 2; c++)
            {
                int bas = ba_stream(&p, c, b);
                expect_eq(sci.scfcod[2*b + c], bas ? p.scode[c][b] : 6,
                          "scfsi: scfcod per subband", b, c, 0);
                for (t = 0; t < 3; t++)
                    expect_close(sci.scf[(2*b + c)*3 + t], m.scf[c][b][t],
                                 "scfsi: scalefactor value (ch1 keeps its own set)", b, c, t);
            }
        }
        /* the two scale sets must actually differ on shared subbands, otherwise
           the reconstruction check below could not catch a left-to-right copy */
        TASK_CHECK(m.scf[1][12][0] != m.scf[0][12][0], "scfsi: distinct scales on shared subband");

        for (igr = 0; igr < 3; igr++)
        {
            memset(gr, 0, sizeof gr);
            r = L12_dequantize_granule(gr, &bs, &sci, 3);
            expect_eq(r, 12, "scfsi: granule sample count", igr, 0, 0);
            L12_apply_scf_384(&sci, sci.scf + igr, gr);
            for (b = 0; b < 30; b++)
                for (t = 0; t < 12; t++)
                    for (c = 0; c < 2; c++)
                        expect_close(gr[c*576 + b*18 + t], l2_expected(&p, &m, c, b, igr, t),
                                     "scfsi: reconstructed subband value", b, c, igr*12 + t);
        }
        expect_eq(bs.pos, m.bits_total, "scfsi: total bit consumption", 0, 0, 0);
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* frames: whole Layer II frames through mp3dec_decode_frame                */
/* ------------------------------------------------------------------------ */

static int l2_frame_bytes(int kbps)
{
    return 1152*kbps*125/44100; /* Layer II frame length formula, padding 0 */
}

static void l2_make_header(uint8_t h[4], int br_idx, int mode, int ext)
{
    h[0] = 0xFF;
    h[1] = 0xFD;                            /* MPEG-1, Layer II, no CRC */
    h[2] = (uint8_t)(br_idx << 4);          /* 44.1 kHz, no padding */
    h[3] = (uint8_t)((mode << 6) | (ext << 4));
}

#define PCM_GUARD 32

static void run_frame_config(const char *name, int br_idx, int mode, int ext,
                             const int *ba0, const int *ba1)
{
    uint8_t hdr[4], stream[2*768];
    l2_plan_t plan[2];
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    int fr, kbps = k_brate_mpeg1_l2[br_idx], fbytes = l2_frame_bytes(kbps);
    int nch = (mode == 3) ? 1 : 2;
    long off;

    l2_make_header(hdr, br_idx, mode, ext);
    off = 0;
    for (fr = 0; fr < 2; fr++) /* two consecutive frames, different payloads */
    {
        long bits;
        plan_defaults(&plan[fr], nch, mode == 1, ext, fr + 1);
        memcpy(plan[fr].ba[0], ba0, sizeof(int)*MAX_BANDS);
        if (ba1)
            memcpy(plan[fr].ba[1], ba1, sizeof(int)*MAX_BANDS);
        memcpy(stream + off, hdr, 4);
        memset(stream + off + 4, 0, (size_t)fbytes - 4);
        bits = l2_write_payload(&plan[fr], stream + off + 4);
        TASK_CHECK(bits <= (long)(fbytes - 4)*8, "frames: plan fits the frame");
        off += fbytes;
    }

    mp3dec_init(&dec);
    off = 0;
    for (fr = 0; fr < 2; fr++)
    {
        l2_model_t model;
        mp3d_sample_t pcm[PCM_GUARD + MINIMP3_MAX_SAMPLES_PER_FRAME + PCM_GUARD];
        int n, i, c, b, t, igr, nonzero = 0;

        l2_read_model(&plan[fr], stream + off + 4, &model);
        for (i = 0; i < (int)(sizeof pcm/sizeof pcm[0]); i++)
            pcm[i] = (mp3d_sample_t)0x5A5A;
        g_obs_count = 0;

        n = mp3dec_decode_frame(&dec, stream + off, (int)(2*(long)fbytes - off), pcm + PCM_GUARD, &info);

        expect_eq(n, 1152, "frames: decoded samples per frame", fr, 0, 0);
        expect_eq(info.frame_bytes, fbytes, "frames: consumed bytes", fr, 0, 0);
        expect_eq(info.frame_offset, 0, "frames: frame offset", fr, 0, 0);
        expect_eq(info.channels, nch, "frames: channel count", fr, 0, 0);
        expect_eq(info.hz, 44100, "frames: sample rate", fr, 0, 0);
        expect_eq(info.layer, 2, "frames: layer", fr, 0, 0);
        expect_eq(info.bitrate_kbps, kbps, "frames: bitrate", fr, 0, 0);
        expect_eq(g_obs_count, 3, "frames: observation points per frame", fr, 0, 0);
        for (igr = 0; igr < 3; igr++)
            expect_eq(g_obs_seq[igr], igr, "frames: observation order", fr, igr, 0);

        for (igr = 0; igr < 3; igr++) /* the three scalefactor segments */
            for (c = 0; c < 2; c++)
                for (b = 0; b < plan[fr].nbands; b++)
                    for (t = 0; t < 12; t++)
                        expect_close(g_obs[igr][c*576 + b*18 + t],
                                     l2_expected(&plan[fr], &model, c, b, igr, t),
                                     name, b, c, igr*12 + t);

        for (i = 0; i < PCM_GUARD; i++)
            TASK_CHECK(pcm[i] == (mp3d_sample_t)0x5A5A, "frames: leading output guard intact");
        for (i = PCM_GUARD + 1152*nch; i < (int)(sizeof pcm/sizeof pcm[0]); i++)
            TASK_CHECK(pcm[i] == (mp3d_sample_t)0x5A5A, "frames: trailing output guard intact");
        for (i = 0; i < 1152*nch; i++)
            if (pcm[PCM_GUARD + i] != 0)
                nonzero++;
        TASK_CHECK(nonzero > 0, "frames: PCM output is non-zero");

        off += fbytes;
    }
}

static int group_frames(void)
{
    static const int mono_ba0[MAX_BANDS] = {
        17,17,17, 19,19,19, 4,4,4,4,4, 18,18,18,18, 3,3,3,3,3,3,3,3, 17, 0,0,0,0,0,0
    };
    static const int stereo_ba0[MAX_BANDS] = {
        17,17,17, 4,4,4,4,4,4,4,4, 17,17,17,17, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0
    };
    static const int stereo_ba1[MAX_BANDS] = {
        5,5,5, 19,19,19,19, 6,6,6,6, 4,4,4,4, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0
    };
    static const int joint_ba0[MAX_BANDS] = {
        17,17,17, 19,19,19,19, 4,4,4,4, 18,18,18,18, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0
    };
    static const int joint_ba1[MAX_BANDS] = {
        5,5,5, 18,18,18,18, 6,6,6,6, 4, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
    };
    run_frame_config("frames: mono subband value",   8, 3, 0, mono_ba0, NULL);
    run_frame_config("frames: stereo subband value", 10, 0, 0, stereo_ba0, stereo_ba1);
    run_frame_config("frames: joint subband value",  10, 1, 2, joint_ba0, joint_ba1);
    return 1;
}

/* ------------------------------------------------------------------------ */

int task_group(const char *group)
{
    if (!strcmp(group, "digits")) return group_digits();
    if (!strcmp(group, "scfsi"))  return group_scfsi();
    if (!strcmp(group, "frames")) return group_frames();
    return 0;
}
