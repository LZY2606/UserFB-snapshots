/* Layer III spectral-path contract tests.
 *
 * The independent model (tests/l3_model.c) computes expected bit positions,
 * integer scales, reserved-value identities, dequantized scales and the
 * post-stereo/pre-reorder spectrum from self-generated frame plans. The
 * production decoder is only observed through the MINIMP3_L3_CONTRACT
 * read-only hooks; its outputs are never used as expectations.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "task_support/check.h"
#include "l3_model.h"

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#define SENTINEL 1.0e30f
#define OBS_MAX_EV 4096
#define PCM_CAP (MINIMP3_MAX_SAMPLES_PER_FRAME + 64)

/* ---------------- observation collector (hook implementations) ----------- */

static struct
{
    int n_ev, cur_igr, n_granules, nch;
    struct { int igr, ch, kind; long pos; int nbits; unsigned value; } ev[OBS_MAX_EV];
    uint8_t iscf[2][2][40], ist[2][2][39];
    float scf[2][2][40];
    int nbands[2][2];
    float spec[2][2][576];
    L3_gr_info_t grinfo[2][2];
    uint8_t hdr[4];
} obs;

static void obs_reset(void)
{
    memset(&obs, 0, sizeof obs);
}

void l3c_granule(const uint8_t *hdr, const L3_gr_info_t *gr, int nch, int igr)
{
    int ch;
    obs.cur_igr = igr;
    obs.nch = nch;
    if (igr == 0)
    {
        obs.n_granules = 0;
        memcpy(obs.hdr, hdr, 4);
    }
    obs.n_granules++;
    for (ch = 0; ch < nch && ch < 2; ch++)
        obs.grinfo[igr][ch] = gr[ch];
}

void l3c_event_scf(int ch, int kind, int pos, int nbits, unsigned value)
{
    if (obs.n_ev >= OBS_MAX_EV)
        return;
    obs.ev[obs.n_ev].igr = obs.cur_igr;
    obs.ev[obs.n_ev].ch = ch;
    obs.ev[obs.n_ev].kind = kind;
    obs.ev[obs.n_ev].pos = pos;
    obs.ev[obs.n_ev].nbits = nbits;
    obs.ev[obs.n_ev].value = value;
    obs.n_ev++;
}

void l3c_state_iscf(int ch, const uint8_t *iscf, const uint8_t *ist_pos)
{
    if (obs.cur_igr > 1 || ch > 1)
        return;
    memcpy(obs.iscf[obs.cur_igr][ch], iscf, 40);
    memcpy(obs.ist[obs.cur_igr][ch], ist_pos, 39);
}

void l3c_state_scf(int ch, const float *scf, int n)
{
    if (obs.cur_igr > 1 || ch > 1 || n > 40)
        return;
    memcpy(obs.scf[obs.cur_igr][ch], scf, (size_t)n*sizeof(float));
    obs.nbands[obs.cur_igr][ch] = n;
}

void l3c_spectrum(int nch, const float *left, const float *right)
{
    if (obs.cur_igr > 1)
        return;
    memcpy(obs.spec[obs.cur_igr][0], left, 576*sizeof(float));
    if (nch > 1)
        memcpy(obs.spec[obs.cur_igr][1], right, 576*sizeof(float));
}

/* ---------------- comparison helpers ------------------------------------- */

static int g_frame_no;

static int ctx_check(int ok, const char *what, int a, int b, int c)
{
    if (!ok)
        fprintf(stderr, "CONTEXT %s frame=%d x=%d y=%d z=%d\n", what, g_frame_no, a, b, c);
    TASK_CHECK(ok);
    return 0;
}
#define CTX_CHECK(cond, what, a, b, c) do { if (ctx_check(!!(cond), what, a, b, c)) return 1; } while (0)

static int real_ok(double got, double exp)
{
    return isfinite(got) && isfinite(exp) && fabs(got - exp) <= 3e-6*(1.0 + fabs(exp));
}

static int compare_model(const l3m_frame_t *f, const l3m_model_t *m)
{
    int igr, ch, k;
    CTX_CHECK(obs.n_granules == m->n_gr, "granule-count", 0, 0, 0);
    CTX_CHECK(obs.n_ev == m->n_ev, "scf-event-count", 0, 0, 0);
    for (k = 0; k < m->n_ev && k < obs.n_ev; k++)
    {
        CTX_CHECK(obs.ev[k].igr == m->ev[k].igr &&
                  obs.ev[k].ch == m->ev[k].ch &&
                  obs.ev[k].kind == m->ev[k].kind &&
                  obs.ev[k].pos == m->ev[k].pos &&
                  obs.ev[k].nbits == m->ev[k].nbits &&
                  obs.ev[k].value == (unsigned)m->ev[k].value,
                  "scf-event", k, m->ev[k].igr*2 + m->ev[k].ch, m->ev[k].kind);
    }
    for (igr = 0; igr < m->n_gr; igr++)
    {
        for (ch = 0; ch < m->n_ch; ch++)
        {
            const l3m_ch_model_t *cm = &m->gc[igr][ch];
            CTX_CHECK(obs.grinfo[igr][ch].part_23_length == f->gr[igr][ch].part_23, "part23", igr, ch, 0);
            CTX_CHECK(obs.grinfo[igr][ch].scalefac_compress == f->gr[igr][ch].scalefac_compress, "compress", igr, ch, 0);
            CTX_CHECK(obs.grinfo[igr][ch].block_type == f->gr[igr][ch].block_type, "blocktype", igr, ch, 0);
            CTX_CHECK(obs.nbands[igr][ch] == cm->nbands, "nbands", igr, ch, 0);
            for (k = 0; k < cm->iscf_n; k++)
                CTX_CHECK(obs.iscf[igr][ch][k] == cm->iscf[k], "iscf", igr, ch, k);
            for (k = 0; k < 39; k++)
                CTX_CHECK(obs.ist[igr][ch][k] == cm->ist[k], "ist-pos", igr, ch, k);
            for (k = 0; k < cm->nbands; k++)
                CTX_CHECK(real_ok(obs.scf[igr][ch][k], cm->scf[k]), "scf-real", igr, ch, k);
        }
    }
    for (igr = 0; igr < m->n_gr; igr++)
    {
        for (ch = 0; ch < m->n_ch; ch++)
        {
            for (k = 0; k < 576; k++)
                CTX_CHECK(real_ok(obs.spec[igr][ch][k], m->gc[igr][ch].coef[k]), "spectrum", igr, ch, k);
        }
    }
    return 0;
}

/* ---------------- frame content helpers ---------------------------------- */

static int fitv(int v, int size)
{
    return size ? (v & ((1 << size) - 1)) : 0;
}

static void set_long_gr(l3m_gr_t *g, int bv, int gg, int compress, int sfs)
{
    memset(g, 0, sizeof *g);
    g->big_values = bv;
    g->global_gain = gg;
    g->scalefac_compress = compress;
    g->block_type = L3M_LONG;
    g->table_select[0] = g->table_select[1] = g->table_select[2] = 1;
    g->region_count[0] = 7;
    g->region_count[1] = 7;
    g->scalefac_scale = sfs;
    g->count1_table = 1;
}

static void fill_coef_pattern(l3m_frame_t *f, int igr, int ch, int seed, int max_band)
{
    l3m_gr_t *g = &f->gr[igr][ch];
    int n_long = 0, n_short = 0, b, k, pos = 0, nb;
    const uint8_t *sfb = l3m_sfbtab(f, igr, ch, &n_long, &n_short);
    nb = n_long + n_short;
    for (b = 0; b < nb; b++)
    {
        for (k = 0; k < sfb[b]; k++, pos++)
        {
            int v = ((pos + seed) % 5 == 0) ? 0 : ((pos + seed) & 1 ? 1 : -1);
            if (max_band >= 0 && b > max_band)
                v = 0;
            g->coef[pos] = (int8_t)v;
        }
    }
    for (; pos < 576; pos++)
        g->coef[pos] = 0;
}

/* ---------------- decode-and-check drivers ------------------------------- */

static int check_single_frame(l3m_frame_t *f)
{
    uint8_t logical[L3M_LOGICAL_MAX];
    uint8_t frame[1200];
    static float pcm[PCM_CAP];
    static l3m_model_t m;
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    int lb, flen, ret, i, expect = f->version == L3M_MPEG1 ? 1152 : 576;
    double energy = 0;
    lb = l3m_emit_maindata(f, logical, (int)sizeof logical);
    TASK_CHECK(lb > 0);
    flen = l3m_build_frame(f, logical, lb, NULL, 0, frame, (int)sizeof frame);
    TASK_CHECK(flen > 0);
    for (i = 0; i < PCM_CAP; i++)
        pcm[i] = SENTINEL;
    mp3dec_init(&dec);
    obs_reset();
    ret = mp3dec_decode_frame(&dec, frame, flen, pcm, &info);
    TASK_CHECK(ret == expect);
    if (ret != expect)
        return 1;
    TASK_CHECK(info.frame_bytes == flen);
    TASK_CHECK(info.channels == 2);
    TASK_CHECK(info.layer == 3);
    TASK_CHECK(info.hz == l3m_sample_rate_hz(f));
    TASK_CHECK(info.bitrate_kbps == l3m_bitrate_kbps(f));
    l3m_model_frame(f, logical, &m);
    if (compare_model(f, &m))
        return 1;
    for (i = 0; i < ret*2; i++)
    {
        TASK_CHECK(isfinite(pcm[i]));
        energy += fabs((double)pcm[i]);
    }
    TASK_CHECK(energy > 0.0);
    for (i = ret*2; i < PCM_CAP; i++)
        TASK_CHECK(pcm[i] == SENTINEL);
    return 0;
}

static int check_stream(l3m_frame_t *frames, int n, int expect_samples, int expect_hz)
{
    static uint8_t stream[16384], logical[8*L3M_LOGICAL_MAX];
    int logical_len[8];
    static float pcm[PCM_CAP];
    static l3m_model_t m;
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    int len, off = 0, i, k, ret;
    TASK_CHECK(n >= 2 && n <= 8);
    len = l3m_build_stream(frames, n, stream, (int)sizeof stream, logical, logical_len);
    TASK_CHECK(len > 0);
    if (len <= 0)
        return 1;
    mp3dec_init(&dec);
    for (i = 0; i < n; i++)
    {
        double el = 0, er = 0;
        for (k = 0; k < PCM_CAP; k++)
            pcm[k] = SENTINEL;
        obs_reset();
        g_frame_no = i;
        ret = mp3dec_decode_frame(&dec, stream + off, len - off, pcm, &info);
        TASK_CHECK(ret == expect_samples);
        if (ret != expect_samples)
            return 1;
        TASK_CHECK(info.frame_bytes == l3m_frame_bytes(&frames[i]));
        TASK_CHECK(info.channels == 2);
        TASK_CHECK(info.hz == expect_hz);
        TASK_CHECK(info.layer == 3);
        l3m_model_frame(&frames[i], logical + (size_t)i*L3M_LOGICAL_MAX, &m);
        if (compare_model(&frames[i], &m))
            return 1;
        for (k = 0; k < ret*2; k += 2)
        {
            TASK_CHECK(isfinite(pcm[k]) && isfinite(pcm[k + 1]));
            el += fabs((double)pcm[k]);
            er += fabs((double)pcm[k + 1]);
        }
        TASK_CHECK(el > 0.0 && er > 0.0);
        for (k = ret*2; k < PCM_CAP; k++)
            TASK_CHECK(pcm[k] == SENTINEL);
        off += info.frame_bytes;
    }
    TASK_CHECK(off == len);
    ret = mp3dec_decode_frame(&dec, stream + off, len - off, pcm, &info);
    TASK_CHECK(ret == 0);
    return 0;
}

/* ---------------- scfsi group: MPEG-1 long-window SCFSI reuse ------------ */

static int scfsi_case(int compress)
{
    int preflag, sfs, v, igr, ch, p, k;
    for (preflag = 0; preflag < 2; preflag++)
    {
        for (sfs = 0; sfs < 2; sfs++)
        {
            for (v = 0; v < 16; v++)
            {
                l3m_frame_t f;
                memset(&f, 0, sizeof f);
                f.version = L3M_MPEG1;
                f.bitrate_index = 14;
                f.sr_field = 0;
                f.mode = 0;
                f.mode_ext = 0;
                f.scfsi_ch[0] = v;
                f.scfsi_ch[1] = v;
                for (igr = 0; igr < 2; igr++)
                {
                    for (ch = 0; ch < 2; ch++)
                    {
                        l3m_gr_t *g = &f.gr[igr][ch];
                        int size[4], count[4], idx = 0;
                        set_long_gr(g, 288, igr ? 190 : 200, compress, sfs);
                        g->preflag = preflag;
                        l3m_scf_plan(&f, igr, ch, size, count);
                        for (p = 0; p < 4 && count[p]; p++)
                        {
                            for (k = 0; k < count[p]; k++, idx++)
                                g->scf[idx] = (uint8_t)fitv(idx + ch + igr, size[p]); /* granules differ */
                        }
                        fill_coef_pattern(&f, igr, ch, igr*2 + ch, -1);
                    }
                }
                g_frame_no = v + 16*(sfs + 2*preflag);
                if (check_single_frame(&f))
                    return 1;
            }
        }
    }
    return 0;
}

#define DEF_SCFSI_CASE(n) static int scfsi_case_##n(void) { return scfsi_case(n); }
DEF_SCFSI_CASE(0)  DEF_SCFSI_CASE(1)  DEF_SCFSI_CASE(2)  DEF_SCFSI_CASE(3)
DEF_SCFSI_CASE(4)  DEF_SCFSI_CASE(5)  DEF_SCFSI_CASE(6)  DEF_SCFSI_CASE(7)
DEF_SCFSI_CASE(8)  DEF_SCFSI_CASE(9)  DEF_SCFSI_CASE(10) DEF_SCFSI_CASE(11)
DEF_SCFSI_CASE(12) DEF_SCFSI_CASE(13) DEF_SCFSI_CASE(14) DEF_SCFSI_CASE(15)

/* ---------------- lsf group: MPEG-2/2.5 partitions and intensity --------- */

static int lsf_m2_long_normal(void)
{
    int sfc, ch, p, k;
    for (sfc = 0; sfc < 512; sfc++)
    {
        l3m_frame_t f;
        memset(&f, 0, sizeof f);
        f.version = L3M_MPEG2;
        f.bitrate_index = 14;
        f.sr_field = 0;
        f.mode = 0;
        f.mode_ext = 0;
        for (ch = 0; ch < 2; ch++)
        {
            l3m_gr_t *g = &f.gr[0][ch];
            int size[4], count[4], idx = 0;
            set_long_gr(g, 288, 200 + ch, sfc, sfc & 1);
            l3m_scf_plan(&f, 0, ch, size, count);
            for (p = 0; p < 4 && count[p]; p++)
            {
                for (k = 0; k < count[p]; k++, idx++)
                {
                    int maxv = size[p] ? (1 << size[p]) - 1 : 0;
                    int val = fitv(idx + ch, size[p]);
                    if (!(sfc & 1) && (idx % 3) == 0)
                        val = maxv; /* all-ones reserved identity */
                    g->scf[idx] = (uint8_t)val;
                }
            }
            fill_coef_pattern(&f, 0, ch, ch, -1);
        }
        g_frame_no = sfc;
        if (check_single_frame(&f))
            return 1;
    }
    return 0;
}

static int lsf_m2_long_intensity(void)
{
    int compress, ch, p, k;
    for (compress = 0; compress < 512; compress++)
    {
        l3m_frame_t f;
        memset(&f, 0, sizeof f);
        f.version = L3M_MPEG2;
        f.bitrate_index = 14;
        f.sr_field = 0;
        f.mode = 1;
        f.mode_ext = 1;
        for (ch = 0; ch < 2; ch++)
        {
            l3m_gr_t *g = &f.gr[0][ch];
            int size[4], count[4], idx = 0;
            set_long_gr(g, 288, 200 - ch*7, ch ? compress : 100, compress & 1);
            l3m_scf_plan(&f, 0, ch, size, count);
            for (p = 0; p < 4 && count[p]; p++)
            {
                for (k = 0; k < count[p]; k++, idx++)
                {
                    int maxv = size[p] ? (1 << size[p]) - 1 : 0;
                    int val = fitv(idx*9 + 3, size[p]);
                    if (ch == 1 && (idx % 5) == 4 && maxv > 0)
                        val = maxv; /* reserved: must not become a position */
                    g->scf[idx] = (uint8_t)val;
                }
            }
            fill_coef_pattern(&f, 0, ch, ch + 1, ch == 1 ? 8 : -1);
        }
        g_frame_no = compress;
        if (check_single_frame(&f))
            return 1;
    }
    return 0;
}

static int lsf_m2_ms_intensity(void)
{
    static const int comps[] = { 0, 1, 40, 100, 179, 180, 200, 243, 244, 360, 487, 500, 511 };
    int ci, limit, ch, p, k;
    for (ci = 0; ci < (int)(sizeof comps/sizeof comps[0]); ci++)
    {
        for (limit = 0; limit < 2; limit++)
        {
            l3m_frame_t f;
            memset(&f, 0, sizeof f);
            f.version = L3M_MPEG2;
            f.bitrate_index = 14;
            f.sr_field = 0;
            f.mode = 1;
            f.mode_ext = 3; /* ms_stereo and intensity_stereo together */
            for (ch = 0; ch < 2; ch++)
            {
                l3m_gr_t *g = &f.gr[0][ch];
                int size[4], count[4], idx = 0;
                set_long_gr(g, 288, 198 - ch*6, ch ? comps[ci] : 200, comps[ci] & 1);
                l3m_scf_plan(&f, 0, ch, size, count);
                for (p = 0; p < 4 && count[p]; p++)
                {
                    for (k = 0; k < count[p]; k++, idx++)
                    {
                        int maxv = size[p] ? (1 << size[p]) - 1 : 0;
                        int val = fitv(idx*5 + 1, size[p]);
                        if (ch == 1 && (idx % 4) == 1 && maxv > 0)
                            val = maxv;
                        g->scf[idx] = (uint8_t)val;
                    }
                }
                /* limited: top band inherits; full: top band takes the default */
                fill_coef_pattern(&f, 0, ch, ch, ch == 1 ? (limit ? 21 : 8) : -1);
            }
            g_frame_no = comps[ci];
            if (check_single_frame(&f))
                return 1;
        }
    }
    return 0;
}

static int lsf_m2_short(void)
{
    static const int sfcs[] = { 0, 55, 137, 399, 400, 450, 500, 511 };
    int si, sfs, ch, p, k;
    for (si = 0; si < (int)(sizeof sfcs/sizeof sfcs[0]); si++)
    {
        for (sfs = 0; sfs < 2; sfs++)
        {
            l3m_frame_t f;
            memset(&f, 0, sizeof f);
            f.version = L3M_MPEG2;
            f.bitrate_index = 14;
            f.sr_field = 0;
            f.mode = 1;
            f.mode_ext = 1;
            for (ch = 0; ch < 2; ch++)
            {
                l3m_gr_t *g = &f.gr[0][ch];
                int size[4], count[4], idx = 0;
                set_long_gr(g, 288, 195 - ch*5, ch ? (sfcs[si]*3 + 1) % 512 : sfcs[si], sfs);
                g->block_type = L3M_SHORT;
                g->subblock_gain[0] = 1; /* three distinct subblock gains */
                g->subblock_gain[1] = 5;
                g->subblock_gain[2] = 7;
                l3m_scf_plan(&f, 0, ch, size, count);
                for (p = 0; p < 4 && count[p]; p++)
                {
                    for (k = 0; k < count[p]; k++, idx++)
                        g->scf[idx] = (uint8_t)fitv(idx*2 + ch, size[p]);
                }
                /* right channel content only in low bands: per-window max_band
                   differs (6/7/8) and the top bands inherit */
                fill_coef_pattern(&f, 0, ch, ch, ch == 1 ? 8 : -1);
            }
            g_frame_no = sfcs[si];
            if (check_single_frame(&f))
                return 1;
        }
    }
    return 0;
}

static int lsf_m25_intensity(void)
{
    static const int comps[] = { 0, 90, 180, 243, 360, 487, 511 };
    int ci, limit, ch, p, k;
    for (ci = 0; ci < (int)(sizeof comps/sizeof comps[0]); ci++)
    {
        for (limit = 0; limit < 2; limit++)
        {
            l3m_frame_t f;
            memset(&f, 0, sizeof f);
            f.version = L3M_MPEG25;
            f.bitrate_index = 10;
            f.sr_field = 0;
            f.mode = 1;
            f.mode_ext = 1;
            for (ch = 0; ch < 2; ch++)
            {
                l3m_gr_t *g = &f.gr[0][ch];
                int size[4], count[4], idx = 0;
                set_long_gr(g, 288, 196 - ch*4, ch ? comps[ci] : 250, comps[ci] & 1);
                l3m_scf_plan(&f, 0, ch, size, count);
                for (p = 0; p < 4 && count[p]; p++)
                {
                    for (k = 0; k < count[p]; k++, idx++)
                    {
                        int maxv = size[p] ? (1 << size[p]) - 1 : 0;
                        int val = fitv(idx*7 + 2, size[p]);
                        if (ch == 1 && (idx % 3) == 1 && maxv > 0)
                            val = maxv;
                        g->scf[idx] = (uint8_t)val;
                    }
                }
                fill_coef_pattern(&f, 0, ch, ch + 2, ch == 1 ? (limit ? 21 : 8) : -1);
            }
            g_frame_no = comps[ci];
            if (check_single_frame(&f))
                return 1;
        }
    }
    return 0;
}

/* ---------------- stream group: continuous frames through the decoder ---- */

static void m1_joint_frame(l3m_frame_t *f, int mode_ext, int sc0, int sc1, int compress,
                           int preflag, int sfs, int mdb, int right_limit, int pos_seed,
                           int force7_band, int bv)
{
    int igr, ch, p, k;
    memset(f, 0, sizeof *f);
    f->version = L3M_MPEG1;
    f->bitrate_index = 14;
    f->sr_field = 0;
    f->mode = 1;
    f->mode_ext = mode_ext;
    f->main_data_begin = mdb;
    f->scfsi_ch[0] = sc0;
    f->scfsi_ch[1] = sc1;
    for (igr = 0; igr < 2; igr++)
    {
        for (ch = 0; ch < 2; ch++)
        {
            l3m_gr_t *g = &f->gr[igr][ch];
            int size[4], count[4], idx = 0, i;
            set_long_gr(g, bv, 200 - igr*10 - ch*5, compress, sfs);
            g->preflag = preflag;
            l3m_scf_plan(f, igr, ch, size, count);
            for (p = 0; p < 4 && count[p]; p++)
            {
                for (k = 0; k < count[p]; k++, idx++)
                {
                    int val;
                    if (ch == 1 && (mode_ext & 1) && idx > right_limit)
                        val = (idx == force7_band) ? 7 : fitv(idx + pos_seed, size[p]);
                    else
                        val = fitv(idx + igr + ch, size[p]);
                    g->scf[idx] = (uint8_t)val;
                }
            }
            fill_coef_pattern(f, igr, ch, igr*2 + ch, (ch == 1 && (mode_ext & 1)) ? right_limit : -1);
            if (bv < 288)
            {
                for (i = 2*bv; i < 576; i++)
                {
                    if (!g->coef[i])
                        g->coef[i] = (int8_t)(i & 1 ? 1 : -1);
                }
            }
        }
    }
}

static void m2_frame(l3m_frame_t *f, int mode_ext, int block, int comp0, int comp1, int sfs,
                     int mdb, int right_limit, const int *sg, int reserved)
{
    int ch, p, k;
    memset(f, 0, sizeof *f);
    f->version = L3M_MPEG2;
    f->bitrate_index = 14;
    f->sr_field = 0;
    f->mode = 1;
    f->mode_ext = mode_ext;
    f->main_data_begin = mdb;
    for (ch = 0; ch < 2; ch++)
    {
        l3m_gr_t *g = &f->gr[0][ch];
        int size[4], count[4], idx = 0;
        set_long_gr(g, 288, 200 - ch*7, ch ? comp1 : comp0, sfs);
        g->block_type = block;
        if (block == L3M_SHORT)
        {
            g->subblock_gain[0] = sg[0];
            g->subblock_gain[1] = sg[1];
            g->subblock_gain[2] = sg[2];
        }
        l3m_scf_plan(f, 0, ch, size, count);
        for (p = 0; p < 4 && count[p]; p++)
        {
            for (k = 0; k < count[p]; k++, idx++)
            {
                int maxv = size[p] ? (1 << size[p]) - 1 : 0;
                int val = fitv(idx*3 + ch, size[p]);
                if (ch == 1 && (mode_ext & 1) && idx > right_limit)
                    val = fitv(idx*5 + 1, size[p]);
                if (reserved && (idx % 4) == 2 && maxv > 0)
                    val = maxv;
                g->scf[idx] = (uint8_t)val;
            }
        }
        fill_coef_pattern(f, 0, ch, ch + 1, (ch == 1 && (mode_ext & 1)) ? right_limit : -1);
    }
}

static int stream_m1_joint(void)
{
    l3m_frame_t fr[4];
    /* consecutive frames change SCFSI fields and stereo positions; frames 1
       and 2 borrow their main-data head from the previous frame's tail, and
       the borrowed region carries different scales than the own region.
       Per-frame bitrates keep each tail (garbage + lend) within 511 bytes. */
    m1_joint_frame(&fr[0], 1, 5, 10, 3, 0, 0, 0, 10, 0, -1, 288);
    m1_joint_frame(&fr[1], 1, 10, 5, 7, 1, 0, 30, 15, 2, 18, 288);
    m1_joint_frame(&fr[2], 3, 15, 0, 11, 0, 1, 40, 20, 4, -1, 288);
    m1_joint_frame(&fr[3], 2, 0, 0, 13, 1, 1, 0, -1, 0, -1, 12);
    fr[0].bitrate_index = 13;
    fr[1].bitrate_index = 13;
    fr[2].bitrate_index = 13;
    return check_stream(fr, 4, 1152, 44100);
}

static int stream_m2_borrow(void)
{
    l3m_frame_t fr[3];
    static const int sg[3] = { 2, 4, 6 };
    m2_frame(&fr[0], 1, L3M_LONG, 100, 44, 0, 0, 8, NULL, 1);
    m2_frame(&fr[1], 1, L3M_SHORT, 300, 201, 1, 35, 8, sg, 1);
    m2_frame(&fr[2], 3, L3M_LONG, 510, 67, 0, 0, 20, NULL, 0);
    return check_stream(fr, 3, 576, 22050);
}

static int stream_dual_instance(void)
{
    l3m_frame_t fa[3], fb[3];
    static const int sg[3] = { 3, 1, 6 };
    static uint8_t sa[3*1200], sb[3*1200];
    static uint8_t la[3*L3M_LOGICAL_MAX], lb[3*L3M_LOGICAL_MAX];
    int la_len[3], lb_len[3], len_a, len_b, i, off_a, off_b, ret;
    static float refa[3][MINIMP3_MAX_SAMPLES_PER_FRAME];
    static float refb[3][MINIMP3_MAX_SAMPLES_PER_FRAME];
    static float pcm[PCM_CAP];
    mp3dec_t d1, d2;
    mp3dec_frame_info_t info;
    m1_joint_frame(&fa[0], 1, 3, 12, 5, 0, 0, 0, 10, 1, -1, 288);
    m1_joint_frame(&fa[1], 1, 12, 3, 9, 0, 1, 24, 12, 3, -1, 288);
    m1_joint_frame(&fa[2], 3, 6, 6, 13, 1, 0, 0, 20, 5, -1, 288);
    fa[0].bitrate_index = 13;
    fa[1].bitrate_index = 13;
    m2_frame(&fb[0], 1, L3M_LONG, 60, 30, 0, 0, 8, NULL, 0);
    m2_frame(&fb[1], 1, L3M_SHORT, 300, 121, 1, 20, 8, sg, 1);
    m2_frame(&fb[2], 1, L3M_LONG, 500, 67, 1, 0, 20, NULL, 0);
    len_a = l3m_build_stream(fa, 3, sa, (int)sizeof sa, la, la_len);
    len_b = l3m_build_stream(fb, 3, sb, (int)sizeof sb, lb, lb_len);
    TASK_CHECK(len_a > 0 && len_b > 0);
    /* reference: each stream decoded separately */
    mp3dec_init(&d1);
    off_a = 0;
    for (i = 0; i < 3; i++)
    {
        ret = mp3dec_decode_frame(&d1, sa + off_a, len_a - off_a, refa[i], &info);
        TASK_CHECK(ret == 1152);
        off_a += info.frame_bytes;
    }
    mp3dec_init(&d2);
    off_b = 0;
    for (i = 0; i < 3; i++)
    {
        ret = mp3dec_decode_frame(&d2, sb + off_b, len_b - off_b, refb[i], &info);
        TASK_CHECK(ret == 576);
        off_b += info.frame_bytes;
    }
    /* interleaved: two instances must produce the identical output */
    mp3dec_init(&d1);
    mp3dec_init(&d2);
    off_a = off_b = 0;
    for (i = 0; i < 3; i++)
    {
        ret = mp3dec_decode_frame(&d1, sa + off_a, len_a - off_a, pcm, &info);
        TASK_CHECK(ret == 1152);
        TASK_CHECK(memcmp(pcm, refa[i], (size_t)1152*2*sizeof(float)) == 0);
        off_a += info.frame_bytes;
        ret = mp3dec_decode_frame(&d2, sb + off_b, len_b - off_b, pcm, &info);
        TASK_CHECK(ret == 576);
        TASK_CHECK(memcmp(pcm, refb[i], (size_t)576*2*sizeof(float)) == 0);
        off_b += info.frame_bytes;
    }
    TASK_CHECK(off_a == len_a && off_b == len_b);
    return 0;
}

/* ---------------- case table --------------------------------------------- */

const struct task_case task_cases[] = {
    { "scfsi", "c00", scfsi_case_0 },
    { "scfsi", "c01", scfsi_case_1 },
    { "scfsi", "c02", scfsi_case_2 },
    { "scfsi", "c03", scfsi_case_3 },
    { "scfsi", "c04", scfsi_case_4 },
    { "scfsi", "c05", scfsi_case_5 },
    { "scfsi", "c06", scfsi_case_6 },
    { "scfsi", "c07", scfsi_case_7 },
    { "scfsi", "c08", scfsi_case_8 },
    { "scfsi", "c09", scfsi_case_9 },
    { "scfsi", "c10", scfsi_case_10 },
    { "scfsi", "c11", scfsi_case_11 },
    { "scfsi", "c12", scfsi_case_12 },
    { "scfsi", "c13", scfsi_case_13 },
    { "scfsi", "c14", scfsi_case_14 },
    { "scfsi", "c15", scfsi_case_15 },
    { "lsf", "m2_long_normal_partitions", lsf_m2_long_normal },
    { "lsf", "m2_long_intensity_partitions", lsf_m2_long_intensity },
    { "lsf", "m2_ms_intensity_combo", lsf_m2_ms_intensity },
    { "lsf", "m2_short_subblock_gain", lsf_m2_short },
    { "lsf", "m25_long_intensity", lsf_m25_intensity },
    { "stream", "mpeg1_joint_reservoir", stream_m1_joint },
    { "stream", "mpeg2_borrow_scfsi_stereo", stream_m2_borrow },
    { "stream", "dual_instance_interleave", stream_dual_instance },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
