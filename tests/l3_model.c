#include "l3_model.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* Independent MSB-first bit cursor. No production bit reader is used. */
/* ------------------------------------------------------------------ */
void l3_cursor_init(l3_cursor *c, const uint8_t *buf, int bytes, int start_bit)
{
    c->buf = buf; c->bytes = bytes; c->bit = start_bit;
}

unsigned l3_cursor_read(l3_cursor *c, int n)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < n; i++)
    {
        int absbit = c->bit++;
        int byte = absbit >> 3, off = 7 - (absbit & 7);
        unsigned bit = (byte < c->bytes) ? ((c->buf[byte] >> off) & 1u) : 0u;
        v = (v << 1) | bit;
    }
    return v;
}

int l3_cursor_pos(const l3_cursor *c) { return c->bit; }

/* ------------------------------------------------------------------ */
/* Scalefactor field plan. The partition and modulus tables are copied */
/* here (independent plan); only the format band-width tables are      */
/* reused, passed in by the caller.                                    */
/* ------------------------------------------------------------------ */

/* Production g_scf_partitions, indexed by (!!n_short + !n_long): 0 long,
 * 1 mixed, 2 short. Each entry is one partition's band count; LSF decoding
 * advances the pointer by one or two quartets. */
static const int k_part[3][28] =
{
    { 6,5,5,5, 6,5,5,5, 6,5,7,3, 11,10,0,0, 7,7,7,0, 6,6,6,3, 8,8,5,0 },
    { 8,9,6,12, 6,9,9,9, 6,9,12,6, 15,18,0,0, 6,15,12,0, 6,12,9,6, 6,18,9,0 },
    { 9,9,6,12, 9,9,9,9, 9,9,12,6, 18,18,0,0, 12,12,12,0, 12,9,9,6, 15,12,9,0 }
};

static const int k_scfc_decode[16] =
    { 0,1,2,3, 12,5,6,7, 9,10,11,13, 14,15,18,19 };
static const int k_mod[24] =
    { 5,5,4,4, 5,5,4,1, 4,3,1,1, 5,6,6,1, 4,4,4,1, 4,3,1,1 };

/* Fills scf_size and returns the partition-table byte offset. */
static int plan_widths(const l3_gr_cfg *cfg, int scf_size[4])
{
    if (cfg->mpeg1)
    {
        int part = k_scfc_decode[cfg->scalefac_compress & 15];
        scf_size[0] = scf_size[1] = part >> 2;
        scf_size[2] = scf_size[3] = part & 3;
        return 0;
    }

    /* LSF mixed-radix decode, reproduced independently. The right channel of
     * an intensity-stereo frame shifts the code and starts at modulus block 3. */
    int ist = cfg->i_stereo && cfg->ch;
    int sfc = cfg->scalefac_compress >> ist;
    int k = ist * 12, i, modprod;
    while (sfc >= 0)
    {
        for (modprod = 1, i = 3; i >= 0; i--)
        {
            scf_size[i] = (sfc / modprod) % k_mod[k + i];
            modprod *= k_mod[k + i];
        }
        sfc -= modprod;
        k += 4;
    }
    /* production advances scf_partition by the final k, which already includes
     * the intensity-stereo starting block (ist*12) plus one quartet per pass */
    return k;
}

int l3_plan_partitions(const l3_gr_cfg *cfg, int scf_size[4], int part_count[4])
{
    int mode = (!!cfg->n_short) + (!cfg->n_long);   /* 0 long, 1 mixed, 2 short */
    const int *table = k_part[mode];
    int offset = plan_widths(cfg, scf_size);
    int p, n = 0;
    for (p = 0; p < 4; p++)
    {
        part_count[p] = table[offset + p];
        if (part_count[p]) n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Scalefactor parsing with the independent cursor.                    */
/* ------------------------------------------------------------------ */
void l3_parse_scalefactors(l3_cursor *c, const l3_gr_cfg *cfg,
                           const uint8_t *sfb_widths,
                           const l3_scale_result *prev, l3_scale_result *out)
{
    int scf_size[4], part_count[4];
    int scfsi = cfg->scfsi & 15;
    int band = 0, p, k, fi = 0;

    memset(out, 0, sizeof(*out));
    l3_plan_partitions(cfg, scf_size, part_count);

    for (p = 0; p < 4; p++)
    {
        int cnt = part_count[p];
        int reuse = (scfsi & 8) != 0;
        scfsi <<= 1;
        if (!cnt) continue;

        out->fields[fi].start_bit = c->bit;
        out->fields[fi].width = scf_size[p];
        out->fields[fi].count = cnt;
        out->fields[fi].reused = reuse;

        if (reuse && prev)
        {
            for (k = 0; k < cnt; k++)
            {
                out->base_iscf[band + k] = prev->base_iscf[band + k];
                out->fields[fi].values[k] = prev->base_iscf[band + k];
                out->fields[fi].reserved[k] = prev->ist_marker[band + k];
                out->ist_marker[band + k] = prev->ist_marker[band + k];
            }
        } else if (scf_size[p] == 0)
        {
            /* zero-width field: nothing is read, every scalefactor is zero */
            for (k = 0; k < cnt; k++)
            {
                out->base_iscf[band + k] = 0;
                out->fields[fi].values[k] = 0;
            }
        } else
        {
            int maxv = (1 << scf_size[p]) - 1;
            for (k = 0; k < cnt; k++)
            {
                int s = (int)l3_cursor_read(c, scf_size[p]);
                out->fields[fi].values[k] = s;
                out->base_iscf[band + k] = s;
                /* the all-ones reserved marker exists only for LSF frames */
                if (!cfg->mpeg1 && s == maxv)
                {
                    out->ist_marker[band + k] = 1;
                    out->fields[fi].reserved[k] = 1;
                }
            }
        }
        band += cnt;
        fi++;
    }
    out->nfields = fi;
    /* Production always exposes every configured band; the bands past the last
     * readable partition are explicitly zeroed (already zero from the memset). */
    out->nbands = cfg->n_long + cfg->n_short;
    out->end_bit = c->bit;

    /* effective integers: subblock gain (short blocks) or preflag (long). */
    memcpy(out->iscf, out->base_iscf, sizeof(out->iscf));
    if (cfg->n_short)
    {
        int sh = 3 - (cfg->scalefac_scale + 1);
        for (k = 0; k < cfg->n_short; k += 3)
        {
            int b = cfg->n_long + k;
            out->iscf[b + 0] += cfg->subblock_gain[0] << sh;
            out->iscf[b + 1] += cfg->subblock_gain[1] << sh;
            out->iscf[b + 2] += cfg->subblock_gain[2] << sh;
        }
    } else if (cfg->preflag)
    {
        static const int k_preamp[10] = { 1,1,1,1,2,2,3,3,3,2 };
        for (k = 0; k < 10; k++) out->iscf[11 + k] += k_preamp[k];
    }

    /* dequantized scale from first principles, over every configured band */
    for (k = 0; k < out->nbands; k++) out->scf[k] = l3_band_scale(cfg, out->iscf[k]);

    (void)sfb_widths; /* band widths are supplied by the caller where needed */
}

/* Production gain_exp carries BITS_DEQUANTIZER_OUT*4 = -4 on top of the ISO
 * -210 term; reproducing it keeps the independent pre-synthesis spectrum bit
 * for bit comparable with the observed one. The scalefactor term is a left
 * shift by (scalefac_scale+1), i.e. each unit costs 2^(sfs+1) quarter steps. */
double l3_band_scale(const l3_gr_cfg *cfg, int iscf_value)
{
    int gain_exp = cfg->global_gain + (-1)*4 - 210 - (cfg->ms_stereo ? 2 : 0);
    int quarter = gain_exp - (iscf_value << (cfg->scalefac_scale + 1));
    return pow(2.0, 0.25 * quarter);
}

int l3_close(double expected, double actual)
{
    if (!isfinite(expected) || !isfinite(actual)) return 0;
    double tol = 3e-6 * (1.0 + fabs(expected));
    return fabs(expected - actual) <= tol;
}

/* ------------------------------------------------------------------ */
/* Independent intensity / mid-side stereo.                            */
/* ------------------------------------------------------------------ */
static const double k_pan[14] =
{
    0.0, 1.0,
    0.21132487, 0.78867513,
    0.36602540, 0.63397460,
    0.5, 0.5,
    0.63397460, 0.36602540,
    0.78867513, 0.21132487,
    1.0, 0.0
};

void l3_apply_stereo(const l3_gr_cfg *cfg, const int huff[2][L3_GRANULE_SAMPLES],
                     const l3_scale_result scales[2], const uint8_t *sfb_widths,
                     double left[L3_GRANULE_SAMPLES], double right[L3_GRANULE_SAMPLES],
                     int last_band[3])
{
    int i, k, off;
    double base[2][L3_GRANULE_SAMPLES];

    /* dequantized pre-stereo spectrum: sign * |h|^(4/3) * scale */
    for (k = 0; k < L3_GRANULE_SAMPLES; k++)
    {
        int ch;
        for (ch = 0; ch < 2; ch++)
        {
            int m = huff[ch][k];
            if (!m) { base[ch][k] = 0.0; continue; }
            int band = 0, off = 0;
            while (band < scales[ch].nbands && off + sfb_widths[band] <= k)
                off += sfb_widths[band++];
            double mag = pow((double)abs(m), 4.0 / 3.0);
            base[ch][k] = (m < 0 ? -mag : mag) * scales[ch].scf[band];
        }
    }
    for (k = 0; k < L3_GRANULE_SAMPLES; k++) { left[k] = base[0][k]; right[k] = base[1][k]; }

    last_band[0] = last_band[1] = last_band[2] = -1;
    int nbands = scales[0].nbands;
    int max_blocks = cfg->n_short ? 3 : 1;

    /* independent "last nonzero band" derived from the right channel only */
    off = 0;
    for (i = 0; i < nbands; i++)
    {
        for (k = 0; k < (int)sfb_widths[i]; k++)
        {
            if (base[1][off + k] != 0.0) { last_band[i % 3] = i; break; }
        }
        off += sfb_widths[i];
    }
    if (cfg->n_long)
    {
        int m = last_band[0];
        if (last_band[1] > m) m = last_band[1];
        if (last_band[2] > m) m = last_band[2];
        last_band[0] = last_band[1] = last_band[2] = m;
    }

    /* implicit top-band inheritance of the intensity position */
    int ist_pos[L3_MAX_BANDS];
    for (i = 0; i < nbands; i++)
    {
        /* marker bands carry no normal scalefactor; represent as -1 like production */
        ist_pos[i] = scales[1].ist_marker[i] ? -1 : scales[1].base_iscf[i];
    }
    for (i = 0; i < max_blocks; i++)
    {
        int default_pos = cfg->mpeg1 ? 3 : 0;
        int itop = nbands - max_blocks + i;
        int prev = itop - max_blocks;
        ist_pos[itop] = (last_band[i] >= prev) ? default_pos : ist_pos[prev];
    }

    unsigned max_pos = cfg->mpeg1 ? 7u : 64u;
    off = 0;
    for (i = 0; i < nbands && sfb_widths[i]; i++)
    {
        int width = sfb_widths[i];
        unsigned ipos = (unsigned)ist_pos[i];
        if (cfg->i_stereo && (int)i > last_band[i % 3] && ipos < max_pos)
        {
            double s = cfg->ms_stereo ? sqrt(2.0) : 1.0;
            double kl, kr;
            if (cfg->mpeg1)
            {
                kl = k_pan[2*ipos];
                kr = k_pan[2*ipos + 1];
            } else
            {
                /* production takes this shift from the RIGHT channel granule */
                int mpeg2_sh = cfg[1].scalefac_compress & 1;
                int e = ((int)ipos + 1) >> 1;
                e <<= mpeg2_sh;
                kr = pow(2.0, -0.25 * e);
                kl = 1.0;
                if (ipos & 1) { kl = kr; kr = 1.0; }
            }
            for (k = 0; k < width; k++)
            {
                double orig = base[0][off + k];
                left[off + k]  = orig * kl * s;
                right[off + k] = orig * kr * s;
            }
        } else if (cfg->ms_stereo)
        {
            for (k = 0; k < width; k++)
            {
                double a = base[0][off + k], b = base[1][off + k];
                left[off + k]  = a + b;
                right[off + k] = a - b;
            }
        }
        off += width;
    }
}

/* ------------------------------------------------------------------ */
/* Read-only observation storage, compiled only with the test hooks.   */
/* ------------------------------------------------------------------ */
#ifdef L3_TEST_HOOKS
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

static l3_obs_snap l3_snaps[L3_OBS_MAX_SNAPS];
static const float *l3_huff_base[L3_OBS_MAX_SNAPS];
static int l3_nsnaps;
static int l3_cur_granule, l3_cur_ch, l3_cur_nch;
static float l3_post[2][2][L3_GRANULE_SAMPLES];
static int l3_post_valid[2], l3_post_nch[2], l3_post_nbands[2];
static uint8_t l3_post_sfb[2][L3_MAX_BANDS];
static uint8_t l3_hdr[4];
static int l3_frame_bytes;

void l3_obs_frame_begin(const uint8_t *hdr, int frame_bytes)
{
    l3_nsnaps = 0;
    l3_post_valid[0] = l3_post_valid[1] = 0;
    memcpy(l3_hdr, hdr, 4);
    l3_frame_bytes = frame_bytes;
}

void l3_obs_granule(int granule, int nch)
{
    l3_cur_granule = granule;
    l3_cur_nch = nch;
}

void l3_obs_channel(int ch) { l3_cur_ch = ch; }

static l3_obs_snap *snap_for(int granule, int ch)
{
    int idx = granule * 2 + ch;
    if (idx >= L3_OBS_MAX_SNAPS) idx = L3_OBS_MAX_SNAPS - 1;
    l3_obs_snap *s = &l3_snaps[idx];
    if (l3_nsnaps <= idx) l3_nsnaps = idx + 1;
    return s;
}

void l3_obs_scalefactors(int ch, const void *grp, const uint8_t *iscf,
                         const uint8_t *ist_pos, const float *scf, int nbands,
                         const uint8_t *sfb_widths,
                         const uint8_t *maindata, int maindata_bytes,
                         int start_bit, int end_bit)
{
    const L3_gr_info_t *gr = (const L3_gr_info_t *)grp;
    l3_obs_snap *s = snap_for(l3_cur_granule, ch);
    int i;
    memset(s, 0, sizeof(*s));
    s->granule = l3_cur_granule; s->ch = ch;
    s->nbands = nbands; s->n_long = gr->n_long_sfb; s->n_short = gr->n_short_sfb;
    s->start_bit = start_bit; s->end_bit = end_bit;
    s->scalefac_compress = gr->scalefac_compress;
    s->global_gain = gr->global_gain;
    s->scalefac_scale = gr->scalefac_scale;
    s->preflag = gr->preflag;
    s->scfsi = gr->scfsi;
    for (i = 0; i < 3; i++) s->subblock_gain[i] = gr->subblock_gain[i];
    for (i = 0; i < nbands; i++)
    {
        s->iscf[i] = iscf[i];
        s->ist[i] = (int8_t)ist_pos[i];
        s->scf[i] = scf[i];
        s->sfb[i] = sfb_widths[i];
    }
    s->maindata = maindata; s->maindata_bytes = maindata_bytes;
    /* keep a stable copy: production's assembled main-data buffer is stack-local */
    {
        int ncopy = maindata_bytes < (int)sizeof(s->maindata_copy)
                        ? maindata_bytes : (int)sizeof(s->maindata_copy);
        memcpy(s->maindata_copy, maindata, ncopy);
    }
    l3_huff_base[l3_cur_granule * 2 + ch] = 0;
}

void l3_obs_huff_begin(int ch, const float *base)
{
    (void)ch;
    l3_huff_base[l3_cur_granule * 2 + ch] = base;
}

void l3_obs_huff_val(const float *at, int signed_magnitude)
{
    int idx = l3_cur_granule * 2 + l3_cur_ch;
    l3_obs_snap *s = &l3_snaps[idx];
    long k = at - l3_huff_base[idx];
    if (k >= 0 && k < L3_GRANULE_SAMPLES) s->huff[k] = signed_magnitude;
}

void l3_obs_post_stereo(const float *grbuf, int nch, int nbands, const uint8_t *sfb_widths)
{
    int i, g = l3_cur_granule;
    l3_post_nch[g] = nch; l3_post_nbands[g] = nbands; l3_post_valid[g] = 1;
    for (i = 0; i < 576; i++)
    {
        l3_post[g][0][i] = grbuf[i];
        if (nch > 1) l3_post[g][1][i] = grbuf[576 + i];
    }
    for (i = 0; i < nbands && i < L3_MAX_BANDS; i++) l3_post_sfb[g][i] = sfb_widths[i];
}

/* Accessors for the contract test. */
int l3_obs_snap_count(void) { return l3_nsnaps; }
const l3_obs_snap *l3_obs_get_snap(int idx) { return idx < l3_nsnaps ? &l3_snaps[idx] : 0; }
const uint8_t *l3_obs_hdr(void) { return l3_hdr; }
int l3_obs_frame_bytes(void) { return l3_frame_bytes; }
int l3_obs_post(int granule, float out[2][L3_GRANULE_SAMPLES], int *nch, int *nbands,
                uint8_t sfb[L3_MAX_BANDS])
{
    int i, g = granule;
    if (g < 0 || g > 1 || !l3_post_valid[g]) return 0;
    for (i = 0; i < 576; i++) { out[0][i] = l3_post[g][0][i]; out[1][i] = l3_post[g][1][i]; }
    *nch = l3_post_nch[g]; *nbands = l3_post_nbands[g];
    for (i = 0; i < l3_post_nbands[g]; i++) sfb[i] = l3_post_sfb[g][i];
    return 1;
}
#endif /* L3_TEST_HOOKS */
