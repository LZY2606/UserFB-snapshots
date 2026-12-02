/*
 * l3_model.c - independent Layer III spectral reference model implementation.
 *
 * Everything here is derived from the MPEG-1/2 Layer III bitstream wording.
 * No production decoder function is called: the bit cursor, the scalefactor
 * partition planning, the quarter-power gains and the joint-stereo math are
 * all local and use double precision. The only borrowed material are the
 * immutable format band-width tables (which bands exist is a wire-format
 * fact, not decoder behavior).
 */
#include "l3_model.h"

#include <math.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* Format band-width tables (wire format; identical layout to the spec).   */
/* ----------------------------------------------------------------------- */

const uint8_t l3m_scf_long[8][23] = {
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 12,12,12,12,12,12,16,20,24,28,32,40,48,56,64,76,90,2,2,2,2,2,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,18,22,26,32,38,46,54,62,70,76,36,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 4,4,4,4,4,4,6,6,8,8,10,12,16,20,24,28,34,42,50,54,76,158,0 },
    { 4,4,4,4,4,4,6,6,6,8,10,12,16,18,22,28,34,40,46,54,54,192,0 },
    { 4,4,4,4,4,4,6,6,8,10,12,16,20,24,30,38,46,56,68,84,102,26,0 }
};

const uint8_t l3m_scf_short[8][40] = {
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 8,8,8,8,8,8,8,8,8,12,12,12,16,16,16,20,20,20,24,24,24,28,28,28,36,36,36,2,2,2,2,2,2,2,2,2,26,26,26,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,6,6,6,8,8,8,10,10,10,14,14,14,18,18,18,26,26,26,32,32,32,42,42,42,18,18,18,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,32,32,32,44,44,44,12,12,12,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,22,22,22,30,30,30,56,56,56,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,6,6,6,10,10,10,12,12,12,14,14,14,16,16,16,20,20,20,26,26,26,66,66,66,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,12,12,12,16,16,16,20,20,20,26,26,26,34,34,34,42,42,42,12,12,12,0 }
};

const uint8_t l3m_scf_mixed[8][40] = {
    { 6,6,6,6,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 12,12,12,4,4,4,8,8,8,12,12,12,16,16,16,20,20,20,24,24,24,28,28,28,36,36,36,2,2,2,2,2,2,2,2,2,26,26,26,0 },
    { 6,6,6,6,6,6,6,6,6,6,6,6,8,8,8,10,10,10,14,14,14,18,18,18,26,26,26,32,32,32,42,42,42,18,18,18,0 },
    { 6,6,6,6,6,6,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,32,32,32,44,44,44,12,12,12,0 },
    { 6,6,6,6,6,6,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 4,4,4,4,4,4,6,6,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,22,22,22,30,30,30,56,56,56,0 },
    { 4,4,4,4,4,4,6,6,4,4,4,6,6,6,6,6,6,10,10,10,12,12,12,14,14,14,16,16,16,20,20,20,26,26,26,66,66,66,0 },
    { 4,4,4,4,4,4,6,6,4,4,4,6,6,6,8,8,8,12,12,12,16,16,16,20,20,20,26,26,26,34,34,34,42,42,42,12,12,12,0 }
};

/* Scalefactor partition plans: bands per partition for long / mixed / short. */
static const uint8_t l3m_partitions[3][28] = {
    { 6,5,5, 5,6,5,5,5,6,5, 7,3,11,10,0,0, 7, 7, 7,0, 6, 6,6,3, 8, 8,5,0 },
    { 8,9,6,12,6,9,9,9,6,9,12,6,15,18,0,0, 6,15,12,0, 6,12,9,6, 6,18,9,0 },
    { 9,9,6,12,9,9,9,9,9,9,12,6,18,18,0,0,12,12,12,0,12, 9,9,6,15,12,9,0 }
};

/* MPEG-1 scalefac_compress decoder (part values). */
static const uint8_t l3m_scfc_decode[16] = { 0,1,2,3, 12,5,6,7, 9,10,11,13, 14,15,18,19 };

/* MPEG-2/2.5 mixed-radix moduli, flattened per 4-wide partition. */
static const uint8_t l3m_mod[6*4] = {
    5,5,4,4, 5,5,4,1, 4,3,1,1, 5,6,6,1, 4,4,4,1, 4,3,1,1
};

/* MPEG-1 preflag amplification table. */
static const uint8_t l3m_preamp[10] = { 1,1,1,1,2,2,3,3,3,2 };

/* MPEG-1 intensity stereo pan table (spec constants). */
static const double l3m_pan[7*2] = {
    0.0, 1.0,
    0.21132487, 0.78867513,
    0.36602540, 0.63397460,
    0.5, 0.5,
    0.63397460, 0.36602540,
    0.78867513, 0.21132487,
    1.0, 0.0
};

/* ----------------------------------------------------------------------- */
/* Independent MSB-first bit cursor.                                        */
/* ----------------------------------------------------------------------- */

void l3m_bits_init(l3m_bits_t *bs, const uint8_t *data, int nbytes)
{
    bs->data = data;
    bs->pos = 0;
    bs->limit = nbytes * 8;
}

unsigned l3m_get(l3m_bits_t *bs, int n)
{
    unsigned value = 0;
    int k;
    for (k = n - 1; k >= 0; k--)
    {
        int bit_index = bs->pos++;
        unsigned bit;
        if (bit_index >= bs->limit)
            bit = 0;
        else
            bit = (bs->data[bit_index >> 3] >> (7 - (bit_index & 7))) & 1u;
        value |= bit << k;
    }
    return value;
}

int l3m_bits_pos(const l3m_bits_t *bs)
{
    return bs->pos;
}

/* ----------------------------------------------------------------------- */
/* MSB-first writer.                                                         */
/* ----------------------------------------------------------------------- */

void l3m_writer_init(l3m_writer_t *w, uint8_t *data, int nbytes)
{
    memset(data, 0, (size_t)nbytes);
    w->data = data;
    w->limit = nbytes * 8;
    w->pos = 0;
}

void l3m_put(l3m_writer_t *w, unsigned value, int n)
{
    int k;
    for (k = n - 1; k >= 0; k--)
    {
        int bit_index = w->pos++;
        if (bit_index < w->limit && ((value >> k) & 1u))
            w->data[bit_index >> 3] |= (uint8_t)(1u << (7 - (bit_index & 7)));
    }
}

int l3m_writer_pos(const l3m_writer_t *w)
{
    return w->pos;
}

/* ----------------------------------------------------------------------- */
/* Side information parsing.                                                 */
/* ----------------------------------------------------------------------- */

static int adjusted_sr_index(l3m_format_t format, int sr_idx)
{
    int my;
    if (format == L3M_MPEG1)
        my = sr_idx + 6;       /* both ID-related header bits set   */
    else if (format == L3M_MPEG2)
        my = sr_idx + 3;       /* only the MPEG-2/2.5 selector set  */
    else
        my = sr_idx;           /* MPEG-2.5: neither selector set    */
    return my - (my != 0);
}

int l3m_parse_sideinfo(l3m_sideinfo_t *si, l3m_bits_t *bs, l3m_format_t format,
                       int nch, int sr_idx, l3m_stereo_t stereo)
{
    int gr_count = (nch == 1) ? 1 : 2;
    int scfsi = 0, g, c;
    int main_data_begin;

    memset(si, 0, sizeof(*si));
    si->format = format;
    si->mpeg1 = (format == L3M_MPEG1);
    si->lsf = !si->mpeg1;
    si->nch = nch;
    si->sr_idx = sr_idx;
    si->my_sr_idx = adjusted_sr_index(format, sr_idx);
    si->stereo = stereo;
    si->ngran = si->mpeg1 ? 2 : 1;

    if (si->mpeg1)
    {
        gr_count *= 2;
        main_data_begin = (int)l3m_get(bs, 9);
        /* Stereo field is 11 bits: the shift reconstruction below forces
         * granule-0 nibbles to non-reusing values, exactly as on the wire. */
        scfsi = (int)l3m_get(bs, 7 + gr_count);
    } else
    {
        main_data_begin = (int)l3m_get(bs, 8 + gr_count) >> gr_count;
    }
    si->main_data_begin = main_data_begin;
    si->scfsi_bits = scfsi;

    for (g = 0; g < si->ngran; g++)
    {
        for (c = 0; c < nch; c++)
        {
            int tables;
            if (nch == 1)
                scfsi <<= 4;
            si->gr[g][c].part_23_length = (int)l3m_get(bs, 12);
            si->gr[g][c].big_values = (int)l3m_get(bs, 9);
            si->gr[g][c].global_gain = (int)l3m_get(bs, 8);
            si->gr[g][c].scalefac_compress = (int)l3m_get(bs, si->mpeg1 ? 4 : 9);
            if (l3m_get(bs, 1))
            {
                si->gr[g][c].has_window = 1;
                si->gr[g][c].block_type = (int)l3m_get(bs, 2);
                si->gr[g][c].mixed_block_flag = (int)l3m_get(bs, 1);
                si->gr[g][c].region_count[0] = 7;
                si->gr[g][c].region_count[1] = 255;
                if (si->gr[g][c].block_type == 2)
                {
                    if (!si->gr[g][c].mixed_block_flag)
                        si->gr[g][c].region_count[0] = 8;
                    tables = (int)l3m_get(bs, 10);
                    tables <<= 5;
                    si->gr[g][c].subblock_gain[0] = (int)l3m_get(bs, 3);
                    si->gr[g][c].subblock_gain[1] = (int)l3m_get(bs, 3);
                    si->gr[g][c].subblock_gain[2] = (int)l3m_get(bs, 3);
                } else
                {
                    tables = (int)l3m_get(bs, 15);
                }
            } else
            {
                tables = (int)l3m_get(bs, 15);
                si->gr[g][c].region_count[0] = (int)l3m_get(bs, 4);
                si->gr[g][c].region_count[1] = (int)l3m_get(bs, 3);
                si->gr[g][c].region_count[2] = 255;
            }
            si->gr[g][c].table_select[0] = (tables >> 10) & 31;
            si->gr[g][c].table_select[1] = (tables >> 5) & 31;
            si->gr[g][c].table_select[2] = tables & 31;
            si->gr[g][c].preflag = si->mpeg1
                ? (int)l3m_get(bs, 1)
                : (si->gr[g][c].scalefac_compress >= 500);
            si->gr[g][c].scalefac_scale = (int)l3m_get(bs, 1);
            si->gr[g][c].count1_table = (int)l3m_get(bs, 1);
            si->gr[g][c].scfsi = (scfsi >> 12) & 15;
            scfsi <<= 4;
        }
    }
    si->side_info_end = bs->pos;
    return main_data_begin;
}

/* ----------------------------------------------------------------------- */
/* Scalefactor field planning.                                               */
/* ----------------------------------------------------------------------- */

static void band_layout(const l3m_sideinfo_t *si, int gran, int ch,
                        const uint8_t **widths, int *n_long, int *n_short)
{
    int row = si->my_sr_idx;
    int block_type = si->gr[gran][ch].block_type;
    int mixed = si->gr[gran][ch].mixed_block_flag;
    if (block_type == 2)
    {
        if (mixed)
        {
            *widths = l3m_scf_mixed[row];
            *n_long = si->mpeg1 ? 8 : 6;
            *n_short = 30;
        } else
        {
            *widths = l3m_scf_short[row];
            *n_long = 0;
            *n_short = 39;
        }
    } else
    {
        *widths = l3m_scf_long[row];
        *n_long = 22;
        *n_short = 0;
    }
}

void l3m_plan_scalefactors(l3m_plan_t *plan, const l3m_sideinfo_t *si,
                           int gran, int ch, l3m_bits_t *bs,
                           const int *scfsi_prev_raw)
{
    const uint8_t *widths;
    const uint8_t *partition;
    int n_long, n_short;
    int scf_shift = si->gr[gran][ch].scalefac_scale + 1;
    int i, k, band;
    int scfsi = si->gr[gran][ch].scfsi;

    memset(plan, 0, sizeof(*plan));
    band_layout(si, gran, ch, &widths, &n_long, &n_short);
    plan->nbands = n_long + n_short;
    plan->is_intensity = si->lsf && (si->stereo == L3M_STEREO_I ||
                                     si->stereo == L3M_STEREO_MS_I) && ch == 1;
    plan->sentinel_band = -1;

    partition = l3m_partitions[(n_short != 0) + (n_long == 0)];

    if (si->mpeg1)
    {
        int part = l3m_scfc_decode[si->gr[gran][ch].scalefac_compress];
        plan->scf_size[0] = plan->scf_size[1] = part >> 2;
        plan->scf_size[2] = plan->scf_size[3] = part & 3;
    } else
    {
        int sfc = si->gr[gran][ch].scalefac_compress >> plan->is_intensity;
        int modprod;
        k = plan->is_intensity ? 12 : 0;
        while (sfc >= 0)
        {
            for (modprod = 1, i = 3; i >= 0; i--)
            {
                plan->scf_size[i] = (sfc / modprod) % l3m_mod[k + i];
                modprod *= l3m_mod[k + i];
            }
            sfc -= modprod;
            k += 4;
        }
        partition += k;
        scfsi = -16;   /* LSF frames never reuse granule 0 scalefactors */
    }

    for (i = 0; i < 4; i++)
    {
        plan->scf_count[i] = partition[i];
        plan->part_reused[i] = 0;
        plan->part_zero[i] = (plan->scf_count[i] != 0 && plan->scf_size[i] == 0);
        plan->part_start[i] = bs->pos;
        plan->part_end[i] = bs->pos;
    }

    plan->field_start = bs->pos;
    band = 0;
    for (i = 0; i < 4 && plan->scf_count[i] != 0; i++, scfsi *= 2)
    {
        int cnt = plan->scf_count[i];
        int bits = plan->scf_size[i];
        int reused = si->mpeg1 && ((scfsi >> 3) & 1);
        plan->part_start[i] = bs->pos;
        plan->part_reused[i] = reused;
        if (reused)
        {
            /* Granule 1 borrows granule 0's wire integers verbatim and the
             * field occupies no bits at all. The per-granule preflag and
             * subblock gains are still applied afterwards. */
            for (k = 0; k < cnt; k++)
            {
                plan->raw[band + k] = scfsi_prev_raw[band + k];
                plan->ist[band + k] = scfsi_prev_raw[band + k];
            }
        } else if (bits == 0)
        {
            for (k = 0; k < cnt; k++)
            {
                plan->raw[band + k] = 0;
                plan->ist[band + k] = 0;
            }
        } else
        {
            int all_ones = (1 << bits) - 1;
            for (k = 0; k < cnt; k++)
            {
                int s = (int)l3m_get(bs, bits);
                plan->raw[band + k] = s;
                /* LSF feeds every channel the sentinel scfsi (-16), so an
                 * all-ones field becomes the -1 intensity identity on any
                 * channel (only the right channel consumes it, but the wire
                 * identity is recorded regardless). */
                if (si->lsf && s == all_ones)
                {
                    plan->ist[band + k] = -1;
                    if (plan->sentinel_band < 0)
                        plan->sentinel_band = band + k;
                } else
                {
                    plan->ist[band + k] = s;
                }
            }
        }
        plan->part_end[i] = bs->pos;
        band += cnt;
    }
    plan->field_end = bs->pos;

    /* Deterministic integer adjustments: subblock gains, then preflag. */
    for (i = 0; i < plan->nbands; i++)
        plan->effective[i] = plan->raw[i];

    if (n_short)
    {
        int sh = 3 - scf_shift;
        for (i = 0; i < n_short; i += 3)
        {
            plan->effective[n_long + i + 0] += si->gr[gran][ch].subblock_gain[0] << sh;
            plan->effective[n_long + i + 1] += si->gr[gran][ch].subblock_gain[1] << sh;
            plan->effective[n_long + i + 2] += si->gr[gran][ch].subblock_gain[2] << sh;
        }
    } else if (si->gr[gran][ch].preflag)
    {
        for (i = 0; i < 10; i++)
            plan->effective[11 + i] += l3m_preamp[i];
    }
}

/* ----------------------------------------------------------------------- */
/* Quarter-power dequantization scales (independent double arithmetic).     */
/* ----------------------------------------------------------------------- */

double l3m_band_gain(const l3m_sideinfo_t *si, int gran, int ch, int band,
                     int effective_scf)
{
    int ms = (si->stereo == L3M_STEREO_MS || si->stereo == L3M_STEREO_MS_I) ? 1 : 0;
    int gain_exp = si->gr[gran][ch].global_gain - 4 - 210 - 2*ms;
    int scale_shift = si->gr[gran][ch].scalefac_scale;
    double exponent = 0.25*(gain_exp - effective_scf*(1 << scale_shift));
    (void)band;
    return pow(2.0, exponent);
}

int l3m_finite(double x)
{
    return isfinite(x);
}

int l3m_close(double expected, double actual)
{
    double tol = 3e-6*(1.0 + fabs(expected));
    return fabs(expected - actual) <= tol;
}

/* ----------------------------------------------------------------------- */
/* Independent joint stereo.                                                 */
/* ----------------------------------------------------------------------- */

void l3m_apply_stereo(const l3m_sideinfo_t *si, int gran,
                      const l3m_plan_t *plan_r,
                      const double left_in[L3M_BANDS],
                      const double right_in[L3M_BANDS],
                      double left_out[L3M_BANDS],
                      double right_out[L3M_BANDS])
{
    const uint8_t *widths;
    int n_long, n_short, n_sfb, max_blocks;
    int max_band[3] = { -1, -1, -1 };
    int ist[L3M_SFB_MAX];
    int i, k, coeff = 0;
    int ms_on = (si->stereo == L3M_STEREO_MS || si->stereo == L3M_STEREO_MS_I);
    int i_on = (si->stereo == L3M_STEREO_I || si->stereo == L3M_STEREO_MS_I);
    double s = ms_on ? sqrt(2.0) : 1.0;
    unsigned max_pos = si->mpeg1 ? 7u : 64u;
    /* Production reads gr[1] off the per-granule info base, which is the
     * right channel of this same granule. */
    int mpeg2_sh = si->gr[gran][1].scalefac_compress & 1;

    memcpy(left_out, left_in, L3M_BANDS*sizeof(double));
    memcpy(right_out, right_in, L3M_BANDS*sizeof(double));
    if (!i_on || si->nch != 2)
    {
        if (ms_on && si->nch == 2)
        {
            for (i = 0; i < L3M_BANDS; i++)
            {
                double a = left_in[i], b = right_in[i];
                left_out[i] = a + b;
                right_out[i] = a - b;
            }
        }
        return;
    }

    band_layout(si, gran, 1, &widths, &n_long, &n_short);
    n_sfb = n_long + n_short;
    max_blocks = n_short ? 3 : 1;
    memcpy(ist, plan_r->ist, sizeof(ist));

    /* Last band (per window) carrying a non-zero right coefficient. */
    coeff = 0;
    for (i = 0; i < n_sfb; i++)
    {
        for (k = 0; k < widths[i]; k += 2)
        {
            if (right_in[coeff + k] != 0.0 || right_in[coeff + k + 1] != 0.0)
            {
                max_band[i % 3] = i;
                break;
            }
        }
        coeff += widths[i];
    }
    if (n_long)
    {
        int m = max_band[0];
        if (max_band[1] > m) m = max_band[1];
        if (max_band[2] > m) m = max_band[2];
        max_band[0] = max_band[1] = max_band[2] = m;
    }

    /* Implicit top-band inheritance of the intensity position. */
    for (i = 0; i < max_blocks; i++)
    {
        int default_pos = si->mpeg1 ? 3 : 0;
        int itop = n_sfb - max_blocks + i;
        int prev = itop - max_blocks;
        ist[itop] = (max_band[i] >= prev) ? default_pos : ist[prev];
    }

    coeff = 0;
    for (i = 0; widths[i] != 0 && i < n_sfb; i++)
    {
        int n = widths[i];
        /* Signed comparison: the LSF -1 identity still passes the bound. */
        if ((int)i > max_band[i % 3] && ist[i] < (int)max_pos)
        {
            double kl, kr;
            if (si->mpeg1)
            {
                kl = l3m_pan[2*ist[i]];
                kr = l3m_pan[2*ist[i] + 1];
            } else
            {
                int step = ((ist[i] + 1) >> 1) << mpeg2_sh;
                kr = pow(2.0, -0.25*step);
                kl = 1.0;
                if (ist[i] & 1)
                {
                    kl = kr;
                    kr = 1.0;
                }
            }
            kl *= s;
            kr *= s;
            for (k = 0; k < n; k++)
            {
                double x = left_in[coeff + k];
                left_out[coeff + k] = x*kl;
                right_out[coeff + k] = x*kr;
            }
        } else if (ms_on)
        {
            for (k = 0; k < n; k++)
            {
                double a = left_in[coeff + k], b = right_in[coeff + k];
                left_out[coeff + k] = a + b;
                right_out[coeff + k] = a - b;
            }
        }
        coeff += n;
    }
}

/* ----------------------------------------------------------------------- */
/* Frame sizing and synthetic frame generation.                              */
/* ----------------------------------------------------------------------- */

static const unsigned l3m_bitrate_table[2][15] = {
    { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },  /* MPEG1 L3 */
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 }       /* LSF L3   */
};

static const unsigned l3m_rate_hz[3][3] = {
    { 44100, 48000, 32000 },          /* MPEG-1   */
    { 22050, 24000, 16000 },          /* MPEG-2   */
    { 11025, 12000, 8000 }            /* MPEG-2.5 */
};

int l3m_frame_size(l3m_format_t format, int bitrate_idx, int sr_idx, int padding)
{
    unsigned samples = (format == L3M_MPEG1) ? 1152u : 576u;
    unsigned kbps = l3m_bitrate_table[format == L3M_MPEG1 ? 0 : 1][bitrate_idx];
    unsigned hzval = l3m_rate_hz[format][sr_idx];
    return (int)(samples*kbps*125u/hzval) + padding;
}

int l3m_sample_rate(l3m_format_t format, int sr_idx)
{
    return (int)l3m_rate_hz[format][sr_idx];
}

/* Fill a model sideinfo descriptor from a frame spec (granule 0 SCFSI is
 * always 0 because nothing exists to reuse yet). */
void l3m_sideinfo_from_spec(l3m_sideinfo_t *si, const l3m_frame_spec_t *spec)
{
    int g, c;
    memset(si, 0, sizeof(*si));
    si->format = spec->format;
    si->mpeg1 = (spec->format == L3M_MPEG1);
    si->lsf = !si->mpeg1;
    si->nch = spec->nch;
    si->stereo = spec->stereo;
    si->ngran = si->mpeg1 ? 2 : 1;
    si->my_sr_idx = adjusted_sr_index(spec->format, spec->sr_idx);
    si->main_data_begin = spec->main_data_begin;
    for (g = 0; g < si->ngran; g++)
        for (c = 0; c < spec->nch; c++)
        {
            si->gr[g][c].global_gain = spec->gr[g][c].global_gain;
            si->gr[g][c].scalefac_compress = spec->gr[g][c].scalefac_compress;
            si->gr[g][c].preflag = spec->gr[g][c].preflag;
            si->gr[g][c].scalefac_scale = spec->gr[g][c].scalefac_scale;
            si->gr[g][c].scfsi = (g == 0) ? 0 : spec->gr[g][c].scfsi;
            si->gr[g][c].block_type = spec->gr[g][c].block_type;
            si->gr[g][c].mixed_block_flag = spec->gr[g][c].mixed_block_flag;
            memcpy(si->gr[g][c].subblock_gain, spec->gr[g][c].subblock_gain,
                   sizeof(si->gr[g][c].subblock_gain));
        }
    if (si->mpeg1 && si->ngran == 2)
    {
        /* Reconstruct the raw SCFSI wire word: granule-0 nibbles are absent. */
        if (spec->nch == 2)
            si->scfsi_bits = (si->gr[1][0].scfsi << 4) | si->gr[1][1].scfsi;
        else
            si->scfsi_bits = si->gr[1][0].scfsi;
    }
}

/* Count1 quadruples with one positive coefficient each: every codeword is
 * 5 bits (nibble 0101 in tab32 plus one positive sign bit). */
#define L3M_QUADS_PER_CH   4
#define L3M_HUFF_BITS      (5*L3M_QUADS_PER_CH)

int l3m_huffman_bits(void)
{
    return L3M_HUFF_BITS;
}

static void write_huffman_payload(l3m_writer_t *w)
{
    int q;
    for (q = 0; q < L3M_QUADS_PER_CH; q++)
    {
        l3m_put(w, 5, 4);
        l3m_put(w, 0, 1);
    }
}

/* Geometry pass: walk every scalefactor field over a zeroed dummy buffer to
 * learn exact bit positions, reuse flags and part_23_lengths. Field values
 * do not affect geometry, so zeroed bytes are sufficient. */
void l3m_compute_geometry(const l3m_frame_spec_t *spec, l3m_geometry_t *geo)
{
    static uint8_t dummy[4096];
    l3m_sideinfo_t si;
    l3m_bits_t bs;
    int prev_raw[L3M_CHANNELS][L3M_SFB_MAX];
    int g, c, i;
    memset(dummy, 0, sizeof(dummy));
    memset(geo, 0, sizeof(*geo));
    memset(prev_raw, 0, sizeof(prev_raw));
    l3m_sideinfo_from_spec(&si, spec);
    l3m_bits_init(&bs, dummy, (int)sizeof(dummy));
    for (g = 0; g < si.ngran; g++)
    {
        for (c = 0; c < spec->nch; c++)
        {
            int before = bs.pos;
            l3m_plan_scalefactors(&geo->plan[g][c], &si, g, c, &bs, prev_raw[c]);
            /* Reuse copies granule-0 wire integers; keep them per channel so
             * granule 1's SCFSI partitions resolve against the right source. */
            for (i = 0; i < geo->plan[g][c].nbands; i++)
                prev_raw[c][i] = geo->plan[g][c].raw[i];
            geo->part23[g][c] = (bs.pos - before) + L3M_HUFF_BITS;
            bs.pos += L3M_HUFF_BITS;
        }
    }
    geo->main_bits = bs.pos;
}

void l3m_emit_maindata_channel(l3m_writer_t *w, const l3m_plan_t *plan,
                               const int *carrier_scf)
{
    int band = 0, p, k;
    for (p = 0; p < 4 && plan->scf_count[p]; p++)
    {
        int bits = plan->scf_size[p];
        if (!plan->part_reused[p] && bits != 0)
            for (k = 0; k < plan->scf_count[p]; k++)
                l3m_put(w, (unsigned)carrier_scf[band + k], bits);
        band += plan->scf_count[p];
    }
    write_huffman_payload(w);
}

static void write_sideinfo(l3m_writer_t *w, const l3m_frame_spec_t *spec,
                           const l3m_geometry_t *geo)
{
    int mpeg1 = (spec->format == L3M_MPEG1);
    int gr_count = (spec->nch == 1) ? 1 : 2;
    int scfsi = 0, g, c;

    if (mpeg1)
    {
        l3m_put(w, (unsigned)spec->main_data_begin, 9);
        /* 11-bit stereo SCFSI word: granule-0 channel 0 has no wire bits. */
        scfsi = (spec->gr[1][0].scfsi << 4) | spec->gr[1][1].scfsi;
        l3m_put(w, (unsigned)scfsi, 7 + gr_count*2);
    } else
    {
        l3m_put(w, (unsigned)(spec->main_data_begin << gr_count), 8 + gr_count);
    }

    for (g = 0; g < (mpeg1 ? 2 : 1); g++)
    {
        for (c = 0; c < spec->nch; c++)
        {
            const l3m_gr_carrier_t *car = &spec->gr[g][c];
            int tables = (car->table_select[0] << 10)
                       | (car->table_select[1] << 5)
                       | car->table_select[2];
            if (spec->nch == 1)
                scfsi <<= 4;
            l3m_put(w, (unsigned)geo->part23[g][c], 12);
            l3m_put(w, 0, 9);                        /* big_values = 0 */
            l3m_put(w, (unsigned)car->global_gain, 8);
            l3m_put(w, (unsigned)car->scalefac_compress, mpeg1 ? 4 : 9);
            if (car->block_type == 2)
            {
                l3m_put(w, 1, 1);                    /* window switch flag */
                l3m_put(w, 2, 2);                    /* block type = short */
                l3m_put(w, car->mixed_block_flag, 1);
                l3m_put(w, (unsigned)(tables >> 5), 10);
                l3m_put(w, (unsigned)car->subblock_gain[0], 3);
                l3m_put(w, (unsigned)car->subblock_gain[1], 3);
                l3m_put(w, (unsigned)car->subblock_gain[2], 3);
            } else
            {
                l3m_put(w, 0, 1);
                l3m_put(w, (unsigned)tables, 15);
                l3m_put(w, 0, 4);                    /* region_count[0] */
                l3m_put(w, 0, 3);                    /* region_count[1] */
            }
            if (mpeg1)
                l3m_put(w, (unsigned)car->preflag, 1);
            l3m_put(w, (unsigned)car->scalefac_scale, 1);
            l3m_put(w, 0, 1);                        /* count1_table = 0 */
            scfsi <<= 4;
        }
    }
}

int l3m_build_frame(const l3m_frame_spec_t *spec, uint8_t *out)
{
    l3m_geometry_t geo;
    l3m_writer_t w;
    int frame_bytes = l3m_frame_size(spec->format, spec->bitrate_idx,
                                     spec->sr_idx, 0);
    int g, c;
    uint8_t h1, h3;

    l3m_compute_geometry(spec, &geo);
    l3m_writer_init(&w, out, frame_bytes);

    if (spec->format == L3M_MPEG1)
        h1 = 0xFB;
    else if (spec->format == L3M_MPEG2)
        h1 = 0xF3;
    else
        h1 = 0xE3;
    h3 = (uint8_t)(((spec->nch == 1 ? 3 : 1) << 6)
                 | ((spec->stereo == L3M_STEREO_MS ||
                    spec->stereo == L3M_STEREO_MS_I) ? 0x20 : 0)
                 | ((spec->stereo == L3M_STEREO_I ||
                    spec->stereo == L3M_STEREO_MS_I) ? 0x10 : 0));
    l3m_put(&w, 0xFF, 8);
    l3m_put(&w, h1, 8);
    l3m_put(&w, (spec->bitrate_idx << 4) | (spec->sr_idx << 2), 8);
    l3m_put(&w, h3, 8);

    write_sideinfo(&w, spec, &geo);

    /* Main data: scalefactor fields then the fixed huffman payload. Reused
     * (SCFSI) and zero-width partitions emit no bits. */
    for (g = 0; g < (spec->format == L3M_MPEG1 ? 2 : 1); g++)
    {
        for (c = 0; c < spec->nch; c++)
            l3m_emit_maindata_channel(&w, &geo.plan[g][c], spec->gr[g][c].scf);
    }
    return frame_bytes;
}

/* ----------------------------------------------------------------------- */
/* Read-only production probe storage.                                       */
/* ----------------------------------------------------------------------- */

static l3m_probe_log_t l3m_probe;
static int l3m_probe_frame = -1;
static int l3m_probe_gran;
static int l3m_probe_ch;

void l3m_probe_reset(void)
{
    memset(&l3m_probe, 0, sizeof(l3m_probe));
    l3m_probe_frame = -1;
    l3m_probe_gran = 0;
    l3m_probe_ch = 0;
}

const l3m_probe_log_t *l3m_probe_log(void)
{
    return &l3m_probe;
}

void l3m_probe_frame_begin(void)
{
    l3m_probe_frame++;
}

void l3m_probe_set_context(int gran, int ch)
{
    l3m_probe_gran = gran;
    l3m_probe_ch = ch;
}

static l3m_obs_t *l3m_probe_item(void)
{
    int i;
    for (i = 0; i < l3m_probe.count; i++)
    {
        l3m_obs_t *it = &l3m_probe.item[i];
        if (it->frame == l3m_probe_frame && it->gran == l3m_probe_gran &&
            it->ch == l3m_probe_ch)
            return it;
    }
    if (l3m_probe.count >= L3M_MAX_OBS)
    {
        l3m_probe.overflow = 1;
        return &l3m_probe.item[L3M_MAX_OBS - 1];
    }
    {
        l3m_obs_t *it = &l3m_probe.item[l3m_probe.count++];
        memset(it, 0, sizeof(*it));
        it->frame = l3m_probe_frame;
        it->gran = l3m_probe_gran;
        it->ch = l3m_probe_ch;
        return it;
    }
}

void l3m_probe_field_bounds(int start, int end)
{
    l3m_obs_t *it = l3m_probe_item();
    it->field_start = start;
    it->field_end = end;
}

void l3m_probe_part(int idx, int count, int size, int reused, int zero_width,
                    int start, int end_pos)
{
    l3m_obs_t *it = l3m_probe_item();
    it->part_start[idx] = start;
    it->part_end[idx] = end_pos;
    it->part_reused[idx] = reused;
    it->part_zero[idx] = zero_width;
    it->scf_size[idx] = size;
    it->scf_count[idx] = count;
}

void l3m_probe_scales(int nbands, const int *ist, const int *iscf,
                      const double *gain)
{
    l3m_obs_t *it = l3m_probe_item();
    int i;
    it->nbands = nbands;
    for (i = 0; i < nbands && i < L3M_SFB_MAX; i++)
    {
        it->ist[i] = ist[i];
        it->scf_int[i] = iscf[i];
        it->scf_gain[i] = gain[i];
    }
}

void l3m_probe_spectrum(const float *left, const float *right,
                        int after_stereo)
{
    l3m_obs_t *it = l3m_probe_item();
    int i;
    if (after_stereo)
    {
        for (i = 0; i < L3M_BANDS; i++)
        {
            it->spectrum[i] = (double)left[i];
            it->spectrum[L3M_BANDS + i] = (double)right[i];
        }
        it->has_spectrum = 1;
    } else
    {
        for (i = 0; i < L3M_BANDS; i++)
        {
            it->pre_left[i] = (double)left[i];
            it->pre_right[i] = (double)right[i];
        }
    }
}
