/*
 * l3_contract.c - independent Layer III spectral regression contract.
 *
 * Three test groups:
 *   scfsi  - MPEG-1 long windows: all 16 SCFSI patterns, every
 *            scalefac_compress, preflag and scalefac_scale combination, with
 *            deliberately different granule scalefactors.
 *   lsf    - MPEG-2/2.5: every legal compression partition for the normal
 *            channel and the intensity right channel, zero-width partitions,
 *            the all-ones reserved identity, pure short windows with three
 *            distinct subblock gains, and the joint-stereo math.
 *   stream - continuous MPEG-1 and MPEG-2 frames decoded through the real
 *            mp3dec_decode_frame() entry point, including a main-data borrow
 *            across a physical frame boundary, validated against the
 *            independent model through read-only observation points.
 *
 * Expected integers and doubles are derived in this file from the wire
 * carrier and the spec formulas; production observations are only compared
 * against those expectations, never reused as expectations.
 */
#define MINIMP3_IMPLEMENTATION
#ifndef MINIMP3_NO_SIMD
#define MINIMP3_NO_SIMD
#endif
#ifndef MINIMP3_FLOAT_OUTPUT
#define MINIMP3_FLOAT_OUTPUT
#endif
#define L3_CONTRACT_PROBES
#include "minimp3.h"

#include "l3_model.h"
#include "task_support/check.h"

#include <math.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* Small shared helpers.                                                     */
/* ----------------------------------------------------------------------- */

static int close_check(double expected, double actual)
{
    if (!l3m_finite(expected) || !l3m_finite(actual))
        return 0;
    return l3m_close(expected, actual);
}

/* Independent test-side expectation for the quarter-power gain, written as a
 * separate expression from the model's implementation. */
static double expected_gain(const l3m_sideinfo_t *si, int gran, int ch,
                            int effective)
{
    int ms = (si->stereo == L3M_STEREO_MS || si->stereo == L3M_STEREO_MS_I);
    int gain_exp = si->gr[gran][ch].global_gain - 4 - 210 - 2*ms;
    int shift = si->gr[gran][ch].scalefac_scale;
    return pow(2.0, 0.25*(double)(gain_exp - effective*(1 << shift)));
}

static void default_carrier(l3m_gr_carrier_t *car, int sfc, int scfsi,
                            int global_gain, int scale)
{
    memset(car, 0, sizeof(*car));
    car->scalefac_compress = sfc;
    car->scfsi = scfsi;
    car->global_gain = global_gain;
    car->scalefac_scale = scale;
}

/* Fill width-legal, deliberately distinct wire scalefactors per partition. */
static void fill_carrier(l3m_frame_spec_t *spec, int gran, int ch, int salt)
{
    l3m_geometry_t geo;
    const l3m_plan_t *plan;
    int band = 0, p, k;
    l3m_compute_geometry(spec, &geo);
    plan = &geo.plan[gran][ch];
    for (p = 0; p < 4 && plan->scf_count[p]; p++)
    {
        int width = plan->scf_size[p];
        for (k = 0; k < plan->scf_count[p]; k++)
            spec->gr[gran][ch].scf[band + k] =
                width ? ((3 + 11*(band + k) + 7*salt) & ((1 << width) - 1)) : 0;
        band += plan->scf_count[p];
    }
}

/* Plan every scalefactor field of a synthesized frame using a model cursor
 * over the frame bytes (side info is skipped by re-deriving it from the
 * spec, so the cursor starts at the main-data boundary). */
static void plan_frame_from_spec(const l3m_frame_spec_t *spec,
                                 const uint8_t *frame, int frame_bytes,
                                 l3m_sideinfo_t *si,
                                 l3m_plan_t plans[2][2], l3m_bits_t *bs)
{
    int side_bytes = 4 + (spec->format == L3M_MPEG1
                              ? (spec->nch == 2 ? 32 : 21)
                              : (spec->nch == 2 ? 17 : 9));
    int prev_raw[L3M_CHANNELS][L3M_SFB_MAX];
    int g, c;
    memset(prev_raw, 0, sizeof(prev_raw));
    l3m_sideinfo_from_spec(si, spec);
    l3m_bits_init(bs, frame + side_bytes, frame_bytes - side_bytes);
    for (g = 0; g < si->ngran; g++)
        for (c = 0; c < spec->nch; c++)
        {
            l3m_plan_scalefactors(&plans[g][c], si, g, c, bs, prev_raw[c]);
            memcpy(prev_raw[c], plans[g][c].raw,
                   (size_t)plans[g][c].nbands*sizeof(int));
            /* Skip the fixed count1 huffman payload that follows each
             * channel's scalefactor field. */
            l3m_get(bs, l3m_huffman_bits());
        }
}

/* ----------------------------------------------------------------------- */
/* Group scfsi: MPEG-1 long-window SCFSI reuse.                              */
/* ----------------------------------------------------------------------- */

static int case_scfsi_reuse_16(void)
{
    int scfsi;
    for (scfsi = 0; scfsi < 16; scfsi++)
    {
        l3m_frame_spec_t spec;
        uint8_t frame[L3M_MAX_FRAME_BYTES];
        l3m_sideinfo_t si;
        l3m_plan_t plans[2][2];
        l3m_bits_t bs;
        int frame_bytes, g, c, b, p, covered;
        int sfc = 5;                       /* decoded part 5: 1-bit fields */
        memset(&spec, 0, sizeof(spec));
        spec.format = L3M_MPEG1;
        spec.nch = 2;
        spec.sr_idx = 0;
        spec.stereo = L3M_STEREO_DUAL;
        spec.bitrate_idx = 9;             /* 128 kbps, 417-byte frames */
        for (g = 0; g < 2; g++)
            for (c = 0; c < 2; c++)
            {
                default_carrier(&spec.gr[g][c], sfc, g == 0 ? 0 : scfsi,
                                120 + 7*g + 5*c, 0);
                fill_carrier(&spec, g, c, g*2 + c + 1);
            }
        frame_bytes = l3m_build_frame(&spec, frame);
        TASK_CHECK(frame_bytes == l3m_frame_size(L3M_MPEG1, 9, 0, 0));
        plan_frame_from_spec(&spec, frame, frame_bytes, &si, plans, &bs);

        TASK_CHECK(si.ngran == 2);
        TASK_CHECK(si.scfsi_bits == ((scfsi << 4) | scfsi));

        for (c = 0; c < 2; c++)
        {
            covered = 0;
            for (p = 0; p < 4; p++)
            {
                TASK_CHECK(plans[0][c].part_reused[p] == 0);
                covered += plans[0][c].scf_count[p];
            }
            /* MPEG-1 long partitions cover the first 21 of 22 bands; band 21
             * is an implicit zero. */
            TASK_CHECK(covered == 21);
            TASK_CHECK(plans[0][c].raw[21] == 0);

            for (g = 1; g < 2; g++)
            {
                int band = 0;
                for (p = 0; p < 4; p++)
                {
                    int expect_reuse = (scfsi >> (3 - p)) & 1;
                    TASK_CHECK(plans[g][c].part_reused[p] == expect_reuse);
                    TASK_CHECK(plans[g][c].scf_size[p] == 1);
                    if (expect_reuse)
                    {
                        /* No bits consumed and granule-0 wire integers copied. */
                        TASK_CHECK(plans[g][c].part_end[p] ==
                                   plans[g][c].part_start[p]);
                        for (b = 0; b < plans[g][c].scf_count[p]; b++)
                            TASK_CHECK(plans[g][c].raw[band + b] ==
                                       plans[0][c].raw[band + b]);
                    } else
                    {
                        TASK_CHECK(plans[g][c].part_end[p] -
                                   plans[g][c].part_start[p] ==
                                   plans[g][c].scf_count[p]);
                        for (b = 0; b < plans[g][c].scf_count[p]; b++)
                            TASK_CHECK(plans[g][c].raw[band + b] ==
                                       spec.gr[g][c].scf[band + b]);
                    }
                    band += plans[g][c].scf_count[p];
                }
                TASK_CHECK(band == 21);
            }
            /* Every reused integer still feeds a finite quarter-power gain. */
            for (b = 0; b < L3M_SFB_LONG; b++)
            {
                double gain = l3m_band_gain(&si, 1, c, b,
                                            plans[1][c].effective[b]);
                TASK_CHECK(close_check(expected_gain(&si, 1, c,
                                                      plans[1][c].effective[b]),
                                       gain));
            }
        }
        /* Fields pack contiguously: the last field ends exactly where the
         * four huffman payloads begin. */
        TASK_CHECK(plans[1][1].field_end + l3m_huffman_bits() == bs.pos);
    }
    return 0;
}

static int case_scfsi_compress_gain(void)
{
    static const uint8_t expect_part[16] = {
        0,1,2,3, 12,5,6,7, 9,10,11,13, 14,15,18,19
    };
    static const uint8_t preamp[10] = { 1,1,1,1,2,2,3,3,3,2 };
    int sfc, preflag, scale;
    for (sfc = 0; sfc < 16; sfc++)
      for (preflag = 0; preflag < 2; preflag++)
        for (scale = 0; scale < 2; scale++)
        {
            l3m_frame_spec_t spec;
            uint8_t frame[L3M_MAX_FRAME_BYTES];
            l3m_sideinfo_t si;
            l3m_plan_t plans[2][2];
            l3m_bits_t bs;
            int frame_bytes, b, width_lo, width_hi, g, c;
            memset(&spec, 0, sizeof(spec));
            spec.format = L3M_MPEG1;
            spec.nch = 2;
            spec.sr_idx = 1;                  /* 48 kHz */
            spec.stereo = L3M_STEREO_MS;
            spec.bitrate_idx = 9;
            for (g = 0; g < 2; g++)
                for (c = 0; c < 2; c++)
                {
                    default_carrier(&spec.gr[g][c], sfc,
                                    (g == 1) ? 0x5 : 0,
                                    100 + 13*g + 3*c, scale);
                    spec.gr[g][c].preflag = preflag;
                    fill_carrier(&spec, g, c, g*2 + c);
                }
            width_lo = expect_part[sfc] >> 2;
            width_hi = expect_part[sfc] & 3;

            frame_bytes = l3m_build_frame(&spec, frame);
            plan_frame_from_spec(&spec, frame, frame_bytes, &si, plans, &bs);

            TASK_CHECK(plans[0][0].scf_size[0] == width_lo);
            TASK_CHECK(plans[0][0].scf_size[1] == width_lo);
            TASK_CHECK(plans[0][0].scf_size[2] == width_hi);
            TASK_CHECK(plans[0][0].scf_size[3] == width_hi);
            TASK_CHECK(plans[0][0].nbands == L3M_SFB_LONG);

            for (b = 0; b < L3M_SFB_LONG; b++)
            {
                int expect_eff = plans[0][0].raw[b];
                if (preflag && b >= 11 && b < 21)
                    expect_eff += preamp[b - 11];
                TASK_CHECK(plans[0][0].effective[b] == expect_eff);
                TASK_CHECK(close_check(
                    expected_gain(&si, 0, 0, expect_eff),
                    l3m_band_gain(&si, 0, 0, b, expect_eff)));
            }
            /* SCFSI 0x5 (0101b): the nibble MSB is partition 0's flag, so
             * partitions 1 and 3 are reused while 0 and 2 are transmitted.
             * The granule-specific preflag adjustment stays independent. */
            TASK_CHECK(plans[1][0].part_reused[0] == 0);
            TASK_CHECK(plans[1][0].part_reused[1] == 1);
            TASK_CHECK(plans[1][0].part_reused[2] == 0);
            TASK_CHECK(plans[1][0].part_reused[3] == 1);
            for (b = 0; b < L3M_SFB_LONG; b++)
            {
                int expect_eff = plans[1][0].raw[b];
                if (preflag && b >= 11 && b < 21)
                    expect_eff += preamp[b - 11];
                TASK_CHECK(plans[1][0].effective[b] == expect_eff);
            }
        }
    return 0;
}

/* ----------------------------------------------------------------------- */
/* Group lsf: MPEG-2/2.5 partition planning and reserved identities.        */
/* ----------------------------------------------------------------------- */

static void lsf_spec_init(l3m_frame_spec_t *spec, l3m_format_t format,
                          l3m_stereo_t stereo, int sr_idx, int bitrate_idx)
{
    int g, c;
    memset(spec, 0, sizeof(*spec));
    spec->format = format;
    spec->nch = 2;
    spec->sr_idx = sr_idx;
    spec->stereo = stereo;
    spec->bitrate_idx = bitrate_idx;
    for (g = 0; g < 2; g++)
        for (c = 0; c < 2; c++)
            default_carrier(&spec->gr[g][c], 0, 0, 110 + 9*g + 6*c, 0);
}

static int case_lsf_normal_partitions(void)
{
    int saw_zero_width = 0, saw_nonzero_width = 0;
    int sfc;
    /* Every legal normal-channel scalefac_compress for a long window. */
    for (sfc = 0; sfc <= 511; sfc++)
    {
        l3m_frame_spec_t spec;
        uint8_t frame[L3M_MAX_FRAME_BYTES];
        l3m_sideinfo_t si;
        l3m_plan_t plans[2][2];
        l3m_bits_t bs;
        int frame_bytes, p, total = 0, b, band = 0;
        lsf_spec_init(&spec, L3M_MPEG2, L3M_STEREO_DUAL, 1, 8);
        spec.gr[0][0].scalefac_compress = sfc;
        spec.gr[0][1].scalefac_compress = sfc;
        fill_carrier(&spec, 0, 0, sfc & 7);
        fill_carrier(&spec, 0, 1, (sfc >> 3) & 7);
        frame_bytes = l3m_build_frame(&spec, frame);
        plan_frame_from_spec(&spec, frame, frame_bytes, &si, plans, &bs);

        TASK_CHECK(plans[0][0].nbands == L3M_SFB_LONG);
        for (p = 0; p < 4; p++)
        {
            total += plans[0][0].scf_count[p];
            if (plans[0][0].scf_count[p])
            {
                if (plans[0][0].scf_size[p] == 0)
                    saw_zero_width = 1;
                else
                    saw_nonzero_width = 1;
                TASK_CHECK(plans[0][0].part_end[p] -
                           plans[0][0].part_start[p] ==
                           plans[0][0].scf_count[p]*plans[0][0].scf_size[p]);
            }
        }
        /* LSF long windows carry 21 partitioned bands. */
        TASK_CHECK(total == 21);
        for (b = 0; b < 21; b++)
        {
            TASK_CHECK(close_check(
                expected_gain(&si, 0, 0, plans[0][0].effective[b]),
                l3m_band_gain(&si, 0, 0, b, plans[0][0].effective[b])));
            (void)band;
        }
    }
    TASK_CHECK(saw_zero_width);
    TASK_CHECK(saw_nonzero_width);
    return 0;
}

static int case_lsf_intensity_reserved(void)
{
    int sfc_ist;
    int saw_ones = 0, saw_sentinel = 0;
    for (sfc_ist = 0; sfc_ist <= 255; sfc_ist++)
    {
        l3m_frame_spec_t spec;
        uint8_t frame[L3M_MAX_FRAME_BYTES];
        l3m_sideinfo_t si;
        l3m_plan_t plans[2][2];
        l3m_bits_t bs;
        int frame_bytes, p, band, b, total = 0;
        int any_ones = 0;
        lsf_spec_init(&spec, L3M_MPEG2, L3M_STEREO_I, 1, 8);
        /* Right-channel wire code is twice the intensity-plan selector. */
        spec.gr[0][1].scalefac_compress = 2*sfc_ist;
        spec.gr[0][0].scalefac_compress = 2*sfc_ist;
        {
            /* Geometry first, then force every transmittable right-channel
             * value to the all-ones reserved identity. */
            l3m_geometry_t geo;
            l3m_compute_geometry(&spec, &geo);
            band = 0;
            for (p = 0; p < 4; p++)
            {
                int w = geo.plan[0][1].scf_size[p];
                for (b = 0; b < geo.plan[0][1].scf_count[p]; b++)
                {
                    spec.gr[0][1].scf[band + b] = w ? (1 << w) - 1 : 0;
                    spec.gr[0][0].scf[band + b] =
                        w ? (b + 1) & ((1 << w) - 1) : 0;
                    if (w) any_ones = 1;
                }
                band += geo.plan[0][1].scf_count[p];
            }
        }
        frame_bytes = l3m_build_frame(&spec, frame);
        plan_frame_from_spec(&spec, frame, frame_bytes, &si, plans, &bs);

        TASK_CHECK(plans[0][1].is_intensity == 1);
        TASK_CHECK(plans[0][0].is_intensity == 0);
        for (p = 0; p < 4; p++)
            total += plans[0][1].scf_count[p];
        TASK_CHECK(total == 21);

        band = 0;
        for (p = 0; p < 4; p++)
        {
            int width = plans[0][1].scf_size[p];
            for (b = 0; b < plans[0][1].scf_count[p]; b++)
            {
                int idx = band + b;
                if (width)
                {
                    int all_ones = (1 << width) - 1;
                    TASK_CHECK(plans[0][1].raw[idx] == all_ones);
                    TASK_CHECK(plans[0][1].ist[idx] == -1);
                    /* Reserved identity keeps the integer for gain math. */
                    TASK_CHECK(plans[0][1].effective[idx] == all_ones);
                    TASK_CHECK(close_check(
                        expected_gain(&si, 0, 1, all_ones),
                        l3m_band_gain(&si, 0, 1, idx, all_ones)));
                } else
                {
                    TASK_CHECK(plans[0][1].raw[idx] == 0);
                    TASK_CHECK(plans[0][1].ist[idx] == 0);
                }
            }
            band += plans[0][1].scf_count[p];
        }
        /* sfc_ist == 0 has all-zero widths and therefore no transmittable
         * reserved value; only aggregate identities that actually occur. */
        if (any_ones)
        {
            saw_ones = 1;
            TASK_CHECK(plans[0][1].sentinel_band >= 0);
            if (plans[0][1].sentinel_band >= 0)
                saw_sentinel = 1;
        }
    }
    TASK_CHECK(saw_ones);
    TASK_CHECK(saw_sentinel);
    return 0;
}

static int case_lsf_short_subblock(void)
{
    static const l3m_format_t formats[2] = { L3M_MPEG2, L3M_MPEG25 };
    static const int sr[2] = { 1, 2 };
    int fi;
    for (fi = 0; fi < 2; fi++)
    {
        l3m_frame_spec_t spec;
        uint8_t frame[L3M_MAX_FRAME_BYTES];
        l3m_sideinfo_t si;
        l3m_plan_t plans[2][2];
        l3m_bits_t bs;
        int frame_bytes, b, scale;
        lsf_spec_init(&spec, formats[fi], L3M_STEREO_DUAL, sr[fi], 8);
        spec.gr[0][0].block_type = 2;
        spec.gr[0][1].block_type = 2;
        spec.gr[0][0].subblock_gain[0] = 5;
        spec.gr[0][0].subblock_gain[1] = 2;
        spec.gr[0][0].subblock_gain[2] = 7;
        spec.gr[0][1].subblock_gain[0] = 1;
        spec.gr[0][1].subblock_gain[1] = 6;
        spec.gr[0][1].subblock_gain[2] = 3;
        spec.gr[0][0].scalefac_compress = 100;   /* mixed widths 0,1,2,4 */
        spec.gr[0][1].scalefac_compress = 100;
        fill_carrier(&spec, 0, 0, 1);
        fill_carrier(&spec, 0, 1, 3);

        for (scale = 0; scale < 2; scale++)
        {
            spec.gr[0][0].scalefac_scale = scale;
            spec.gr[0][1].scalefac_scale = scale;
            frame_bytes = l3m_build_frame(&spec, frame);
            plan_frame_from_spec(&spec, frame, frame_bytes, &si, plans, &bs);

            TASK_CHECK(plans[0][0].nbands == L3M_SFB_SHORT);
            for (b = 0; b < L3M_SFB_SHORT; b++)
            {
                int window = b % 3;
                int gain = spec.gr[0][0].subblock_gain[window];
                int shift = 3 - (scale + 1);   /* production: 3 - scf_shift */
                int expect_eff = plans[0][0].raw[b] + (gain << shift);
                TASK_CHECK(plans[0][0].effective[b] == expect_eff);
                TASK_CHECK(close_check(
                    expected_gain(&si, 0, 0, expect_eff),
                    l3m_band_gain(&si, 0, 0, b, expect_eff)));
            }
            /* Three subblock gains must remain distinct. */
            TASK_CHECK(spec.gr[0][0].subblock_gain[0] !=
                       spec.gr[0][0].subblock_gain[1]);
            TASK_CHECK(spec.gr[0][0].subblock_gain[1] !=
                       spec.gr[0][0].subblock_gain[2]);
        }
    }
    return 0;
}

/* Model-level joint stereo: MS engaged, asymmetric channels and the implicit
 * top-band inheritance, including an LSF -1 reserved identity. Inputs are
 * hand-built doubles, so no production output participates. */
static int case_lsf_stereo_math(void)
{
    static const double pan[14] = {
        0.0, 1.0, 0.21132487, 0.78867513, 0.36602540, 0.63397460,
        0.5, 0.5, 0.63397460, 0.36602540, 0.78867513, 0.21132487,
        1.0, 0.0
    };
    l3m_sideinfo_t si;
    l3m_plan_t plan_r;
    double left_in[L3M_BANDS], right_in[L3M_BANDS];
    double left_out[L3M_BANDS], right_out[L3M_BANDS];
    double expect_l[L3M_BANDS], expect_r[L3M_BANDS];
    int i, b;

    memset(&si, 0, sizeof(si));
    si.format = L3M_MPEG1;
    si.mpeg1 = 1;
    si.nch = 2;
    si.ngran = 2;
    si.stereo = L3M_STEREO_MS_I;
    si.my_sr_idx = 5;
    memset(&plan_r, 0, sizeof(plan_r));
    plan_r.nbands = L3M_SFB_LONG;
    for (i = 0; i < L3M_BANDS; i++)
    {
        left_in[i] = 0.0;
        right_in[i] = 0.0;
        expect_l[i] = expect_r[i] = 0.0;
    }
    /* Asymmetric content: left and right lines differ in the first bands. */
    left_in[2] = 0.5;
    left_in[7] = -0.25;
    right_in[3] = 0.75;
    right_in[8] = 0.4;
    for (b = 0; b < L3M_SFB_LONG; b++)
        plan_r.ist[b] = b % 7;      /* legal MPEG-1 positions 0..6 */

    l3m_apply_stereo(&si, 0, &plan_r, left_in, right_in,
                     left_out, right_out);

    {
        const uint8_t *widths = l3m_scf_long[si.my_sr_idx];
        int coeff = 0, max_band = -1, k;
        /* Independently locate the last band with a non-zero right line. */
        for (b = 0; widths[b]; b++)
        {
            for (k = 0; k < widths[b]; k += 2)
                if (right_in[coeff + k] != 0.0 || right_in[coeff + k + 1] != 0.0)
                {
                    max_band = b;
                    break;
                }
            coeff += widths[b];
        }
        coeff = 0;
        for (b = 0; widths[b]; b++)
        {
            int n = widths[b];
            if (b > max_band)
            {
                double kl = pan[2*plan_r.ist[b]]*sqrt(2.0);
                double kr = pan[2*plan_r.ist[b] + 1]*sqrt(2.0);
                for (i = 0; i < n; i++)
                {
                    expect_l[coeff + i] = left_in[coeff + i]*kl;
                    expect_r[coeff + i] = left_in[coeff + i]*kr;
                }
            } else
            {
                for (i = 0; i < n; i++)
                {
                    expect_l[coeff + i] = left_in[coeff + i] + right_in[coeff + i];
                    expect_r[coeff + i] = left_in[coeff + i] - right_in[coeff + i];
                }
            }
            coeff += n;
        }
        for (i = 0; i < L3M_BANDS; i++)
        {
            TASK_CHECK(close_check(expect_l[i], left_out[i]));
            TASK_CHECK(close_check(expect_r[i], right_out[i]));
        }
    }

    /* LSF: the reserved -1 identity flows through the intensity math, and
     * the implicit top-band inheritance overrides a decoy position there. */
    memset(&si, 0, sizeof(si));
    si.format = L3M_MPEG2;
    si.lsf = 1;
    si.nch = 2;
    si.ngran = 1;
    si.stereo = L3M_STEREO_I;
    si.my_sr_idx = 2;
    si.gr[0][1].scalefac_compress = 0;      /* mpeg2_sh = 0 */
    memset(&plan_r, 0, sizeof(plan_r));
    plan_r.nbands = L3M_SFB_LONG;
    for (b = 0; b < L3M_SFB_LONG - 2; b++)
        plan_r.ist[b] = -1;                  /* reserved identity: unity */
    plan_r.ist[L3M_SFB_LONG - 2] = 2;        /* real LSF position */
    plan_r.ist[L3M_SFB_LONG - 1] = 5;        /* decoy, must be inherited over */
    for (i = 0; i < L3M_BANDS; i++)
    {
        left_in[i] = 0.0;
        right_in[i] = 0.0;
    }
    right_in[0] = 0.4;                       /* band 0 only -> max_band = 0 */
    right_in[2] = -0.2;
    left_in[1] = 0.6;
    left_in[100] = 0.9;                      /* mid intensity band */
    left_in[530] = 0.7;                      /* inside the top band (21) */
    l3m_apply_stereo(&si, 0, &plan_r, left_in, right_in,
                     left_out, right_out);
    {
        const uint8_t *widths = l3m_scf_long[si.my_sr_idx];
        double kr_pos2 = pow(2.0, -0.25);
        int coeff = 0;
        for (b = 0; widths[b]; b++)
        {
            int n = widths[b];
            for (i = 0; i < n; i++)
            {
                int idx = coeff + i;
                if (b == 0)
                {
                    TASK_CHECK(close_check(left_in[idx], left_out[idx]));
                    TASK_CHECK(close_check(right_in[idx], right_out[idx]));
                } else if (b >= L3M_SFB_LONG - 2)
                {
                    /* Inherited position 2 (even): kl = 1, kr = 2^-0.25.
                     * The decoy position 5 would instead scale the LEFT line
                     * by 2^-0.75, so left unity proves inheritance won. */
                    TASK_CHECK(close_check(left_in[idx], left_out[idx]));
                    TASK_CHECK(close_check(left_in[idx]*kr_pos2,
                                           right_out[idx]));
                } else
                {
                    /* Reserved -1 resolves to unity on both lines. */
                    TASK_CHECK(close_check(left_in[idx], left_out[idx]));
                    TASK_CHECK(close_check(left_in[idx], right_out[idx]));
                }
            }
            coeff += n;
        }
        /* Observable inheritance at a specific top-band coefficient. */
        TASK_CHECK(close_check(0.7*kr_pos2, right_out[530]));
        TASK_CHECK(close_check(0.7, left_out[530]));
    }
    return 0;
}

/* ----------------------------------------------------------------------- */
/* Group stream: real continuous frames through mp3dec_decode_frame.        */
/* ----------------------------------------------------------------------- */

#define L3M_STREAM_FRAMES  4
#define L3M_GUARD          16

typedef struct
{
    l3m_frame_spec_t spec;
    int              mdb;        /* main_data_begin for this frame */
} l3m_frame_def_t;

typedef struct
{
    uint8_t  maindata[2048];             /* contiguous logical main data */
    int      main_bytes[L3M_STREAM_FRAMES];
    int      main_start[L3M_STREAM_FRAMES];
    int      frame_bytes[L3M_STREAM_FRAMES];
    int      side_bytes[L3M_STREAM_FRAMES];
    int      area_bytes[L3M_STREAM_FRAMES];
    int      mdb[L3M_STREAM_FRAMES];
    int      count;
    int      total_bytes;
} l3m_stream_t;

static int sideinfo_bytes(l3m_format_t format, int nch)
{
    if (format == L3M_MPEG1)
        return nch == 2 ? 32 : 21;
    return nch == 2 ? 17 : 9;
}

/* Physical layout:
 *   - each frame's main-data block is built contiguously in `maindata`;
 *   - a borrowing frame's first mdb bytes are placed at the TAIL of the
 *     previous physical frame's main-data area (so the decoder's reservoir
 *     save/restore hands them over verbatim);
 *   - the remainder starts at the current frame's own area.
 * Borrowed and local regions therefore hold different scalefactor bytes. */
static int assemble_stream(const l3m_frame_def_t *defs, int count,
                           uint8_t *out, int out_cap, l3m_stream_t *layout)
{
    l3m_writer_t mw;
    int f, off = 0, cursor = 0, g, c, k;
    memset(layout, 0, sizeof(*layout));
    l3m_writer_init(&mw, layout->maindata, (int)sizeof(layout->maindata));
    layout->count = count;

    /* Logical blocks + recorded geometry. */
    for (f = 0; f < count; f++)
    {
        l3m_geometry_t geo;
        const l3m_frame_spec_t *spec = &defs[f].spec;
        int main_bytes;
        l3m_compute_geometry(spec, &geo);
        layout->main_start[f] = cursor;
        for (g = 0; g < (spec->format == L3M_MPEG1 ? 2 : 1); g++)
            for (c = 0; c < spec->nch; c++)
                l3m_emit_maindata_channel(&mw, &geo.plan[g][c],
                                          spec->gr[g][c].scf);
        while (mw.pos & 7)
            l3m_put(&mw, 0, 1);
        main_bytes = mw.pos/8 - cursor;
        layout->main_bytes[f] = main_bytes;
        cursor += main_bytes;

        layout->frame_bytes[f] = l3m_frame_size(spec->format,
                                                spec->bitrate_idx,
                                                spec->sr_idx, 0);
        layout->side_bytes[f] = 4 + sideinfo_bytes(spec->format, spec->nch);
        layout->area_bytes[f] = layout->frame_bytes[f] - layout->side_bytes[f];
        layout->mdb[f] = defs[f].mdb;
    }

    /* Fit checks against physical areas. */
    for (f = 0; f < count; f++)
    {
        if (layout->mdb[f] < 0 || layout->mdb[f] > 511)
            return -1;
        if (f > 0 && layout->mdb[f] > layout->area_bytes[f - 1])
            return -2;
        if (layout->main_bytes[f] - layout->mdb[f] > layout->area_bytes[f])
            return -3;
        if (f == 0 && layout->main_bytes[0] > layout->area_bytes[0])
            return -4;
        if (f > 0)
        {
            int prev_local = layout->main_bytes[f - 1] - layout->mdb[f - 1];
            /* Frame f-1's own local bytes and frame f's borrowed bytes must
             * not overlap inside frame f-1's physical area. */
            if (prev_local + layout->mdb[f] > layout->area_bytes[f - 1])
                return -5;
        }
    }

    /* Emit frames, then overwrite physical areas. */
    off = 0;
    for (f = 0; f < count; f++)
    {
        l3m_frame_spec_t spec = defs[f].spec;
        spec.main_data_begin = layout->mdb[f];
        l3m_build_frame(&spec, out + off);
        off += layout->frame_bytes[f];
        if (off > out_cap)
            return -6;
    }
    layout->total_bytes = off;

    /* Place each logical block: local bytes at the start of the frame's own
     * main-data area, borrowed bytes at the tail of the previous frame's
     * area, exactly where L3_save_reservoir will read them back. */
    {
        int frame_off = 0;
        for (f = 0; f < count; f++)
        {
            int m = layout->mdb[f];
            int local_bytes = layout->main_bytes[f] - m;
            int src = layout->main_start[f];
            for (k = 0; k < local_bytes; k++)
                out[frame_off + layout->side_bytes[f] + k] =
                    layout->maindata[src + m + k];
            if (m > 0)
            {
                int prev_off = frame_off - layout->frame_bytes[f - 1];
                int tail = layout->area_bytes[f - 1];
                for (k = 0; k < m; k++)
                    out[prev_off + layout->side_bytes[f - 1] + tail - m + k] =
                        layout->maindata[src + k];
            }
            frame_off += layout->frame_bytes[f];
        }
    }
    return off;
}

/* Compare one frame's probe observations against the independent model. */
static int verify_frame(const l3m_stream_t *layout, int f,
                        const l3m_frame_def_t *def)
{
    const l3m_probe_log_t *log = l3m_probe_log();
    l3m_sideinfo_t si;
    l3m_bits_t bs;
    int nch = def->spec.nch, g, c, b, i, k;
    int prev_raw[L3M_CHANNELS][L3M_SFB_MAX];
    l3m_plan_t plans[2][2];
    memset(prev_raw, 0, sizeof(prev_raw));

    l3m_sideinfo_from_spec(&si, &def->spec);
    si.main_data_begin = layout->mdb[f];
    TASK_CHECK(si.main_data_begin == def->mdb);

    /* The model cursor walks the same reconstructed main-data block the
     * decoder assembles from reservoir plus the physical area. */
    l3m_bits_init(&bs, layout->maindata + layout->main_start[f],
                  layout->main_bytes[f]);

    for (g = 0; g < si.ngran; g++)
        for (c = 0; c < nch; c++)
        {
            const l3m_obs_t *obs = NULL;
            l3m_plan_t *plan = &plans[g][c];
            l3m_plan_scalefactors(plan, &si, g, c, &bs, prev_raw[c]);
            memcpy(prev_raw[c], plan->raw, (size_t)plan->nbands*sizeof(int));
            /* Keep the model cursor aligned with the real main-data stream. */
            l3m_get(&bs, l3m_huffman_bits());

            for (k = 0; k < log->count; k++)
                if (log->item[k].frame == f && log->item[k].gran == g &&
                    log->item[k].ch == c)
                    obs = &log->item[k];
            TASK_CHECK(obs != NULL);
            if (!obs)
                return 1;

            TASK_CHECK(obs->field_start == plan->field_start);
            TASK_CHECK(obs->field_end == plan->field_end);
            TASK_CHECK(obs->nbands == plan->nbands);
            for (i = 0; i < 4; i++)
            {
                TASK_CHECK(obs->scf_size[i] == plan->scf_size[i]);
                TASK_CHECK(obs->scf_count[i] == plan->scf_count[i]);
                /* A zero-count partition is never visited by the production
                 * reader, so it has no field position; geometry is only
                 * defined for partitions that actually carry bands. */
                if (plan->scf_count[i] == 0)
                    continue;
                TASK_CHECK(obs->part_start[i] == plan->part_start[i]);
                TASK_CHECK(obs->part_end[i] == plan->part_end[i]);
                TASK_CHECK(obs->part_reused[i] == plan->part_reused[i]);
                TASK_CHECK(obs->part_zero[i] == plan->part_zero[i]);
            }
            /* The intensity identity is only defined for transmitted
             * scalefactor bands; long-window band 21 (and the LSF tail) are
             * never partitioned, and production's ist_pos there is scratch
             * residue that intensity inheritance overwrites - its real
             * effect is covered by the post-stereo spectrum check below. */
            {
                int transmitted = plan->scf_count[0] + plan->scf_count[1]
                                + plan->scf_count[2] + plan->scf_count[3];
                for (b = 0; b < transmitted; b++)
                    TASK_CHECK(obs->ist[b] == plan->ist[b]);
            }
            for (b = 0; b < plan->nbands; b++)
            {
                TASK_CHECK(obs->scf_int[b] == plan->effective[b]);
                TASK_CHECK(close_check(
                    expected_gain(&si, g, c, plan->effective[b]),
                    obs->scf_gain[b]));
                TASK_CHECK(close_check(
                    l3m_band_gain(&si, g, c, b, plan->effective[b]),
                    obs->scf_gain[b]));
            }

            /* Spectral cross-check once per granule: the channel-0 snapshot
             * carries both channels before and after stereo. */
            if (c == 0 && obs->has_spectrum)
            {
                double lo[L3M_BANDS], ro[L3M_BANDS];
                l3m_apply_stereo(&si, g, &plans[g][1],
                                 obs->pre_left, obs->pre_right, lo, ro);
                for (i = 0; i < L3M_BANDS; i++)
                {
                    TASK_CHECK(close_check(lo[i], obs->spectrum[i]));
                    TASK_CHECK(close_check(ro[i],
                                           obs->spectrum[L3M_BANDS + i]));
                }
            }
        }
    return 0;
}

static int decode_stream(const l3m_frame_def_t *defs,
                         const uint8_t *stream, const l3m_stream_t *layout,
                         int expect_samples, int expect_hz,
                         float *pcm_seq, int seq_cap)
{
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    float pcm[MINIMP3_MAX_SAMPLES_PER_FRAME + 2*L3M_GUARD];
    int f, off = 0, total = 0, i;
    int nonzero_l = 0, nonzero_r = 0;
    static const float guard_value = -12345.5f;

    mp3dec_init(&dec);
    l3m_probe_reset();
    for (f = 0; f < layout->count; f++)
    {
        int n, ch;
        for (i = 0; i < MINIMP3_MAX_SAMPLES_PER_FRAME + 2*L3M_GUARD; i++)
            pcm[i] = guard_value;

        n = mp3dec_decode_frame(&dec, stream + off,
                                layout->total_bytes - off,
                                pcm + L3M_GUARD, &info);
        TASK_CHECK(n == expect_samples);
        TASK_CHECK(info.frame_bytes == layout->frame_bytes[f]);
        TASK_CHECK(info.hz == expect_hz);
        TASK_CHECK(info.channels == 2);
        ch = info.channels;
        for (i = 0; i < n*ch; i++)
        {
            TASK_CHECK(isfinite(pcm[L3M_GUARD + i]));
            /* Interleaved layout: even index is the left line, odd right. */
            if (pcm[L3M_GUARD + i] != 0.0f)
            {
                if ((i & 1) == 0)
                    nonzero_l = 1;
                else
                    nonzero_r = 1;
            }
            if (pcm_seq)
            {
                TASK_CHECK(total + i < seq_cap);
                pcm_seq[total + i] = pcm[L3M_GUARD + i];
            }
        }
        /* Output sentinel: low and high guard slots never get touched. */
        for (i = 0; i < L3M_GUARD; i++)
        {
            TASK_CHECK(pcm[i] == guard_value);
            TASK_CHECK(pcm[L3M_GUARD + n*ch + i] == guard_value);
        }
        total += n*ch;
        off += info.frame_bytes;

        if (verify_frame(layout, f, &defs[f]))
            return 1;
    }
    /* Both stereo lines must carry real energy, not just one channel. */
    TASK_CHECK(nonzero_l);
    TASK_CHECK(nonzero_r);
    TASK_CHECK(off == layout->total_bytes);
    TASK_CHECK(!l3m_probe_log()->overflow);
    return 0;
}

static void mpeg1_stream_defs(l3m_frame_def_t *defs)
{
    int f, g, c, b;
    for (f = 0; f < L3M_STREAM_FRAMES; f++)
    {
        memset(&defs[f], 0, sizeof(defs[f]));
        defs[f].spec.format = L3M_MPEG1;
        defs[f].spec.nch = 2;
        defs[f].spec.sr_idx = 0;
        defs[f].spec.bitrate_idx = 9;
        defs[f].spec.stereo = (f & 1) ? L3M_STEREO_MS_I : L3M_STEREO_MS;
        defs[f].mdb = (f == 1) ? 5 : 0;
        for (g = 0; g < 2; g++)
            for (c = 0; c < 2; c++)
            {
                l3m_gr_carrier_t *car = &defs[f].spec.gr[g][c];
                car->global_gain = 105 + 11*f + 7*g + 3*c;
                car->scalefac_compress = 13;      /* 3-bit fields */
                car->scalefac_scale = (f + g) & 1;
                car->preflag = (f == 2 && g == 1);
                car->scfsi = (f >= 2 && g == 1) ? (0x9 ^ (f & 1)) : 0;
                for (b = 0; b < L3M_SFB_LONG; b++)
                    car->scf[b] = (2 + 5*b + 3*f + 7*g + 11*c) & 7;
            }
    }
}

static int case_stream_mpeg1_reservoir(void)
{
    l3m_frame_def_t defs[L3M_STREAM_FRAMES];
    uint8_t stream[L3M_MAX_STREAM_BYTES];
    float pcm_seq[1152*2*L3M_STREAM_FRAMES];
    l3m_stream_t layout;
    int len;
    mpeg1_stream_defs(defs);
    len = assemble_stream(defs, L3M_STREAM_FRAMES, stream, (int)sizeof(stream),
                          &layout);
    TASK_CHECK(len > 0);
    TASK_CHECK(layout.mdb[1] == 5);
    {
        /* The borrow boundary (mdb*8 bits) lands strictly inside the first
         * channel's scalefactor field, so borrowed and local bytes carry
         * different scalefactor values of the same field. */
        l3m_geometry_t geo;
        int boundary = layout.mdb[1]*8;
        int p;
        l3m_compute_geometry(&defs[1].spec, &geo);
        TASK_CHECK(geo.plan[0][0].field_start == 0);
        TASK_CHECK(boundary > 0);
        TASK_CHECK(boundary < geo.plan[0][0].field_end);
        for (p = 0; p < 4; p++)
        {
            int ps = geo.plan[0][0].part_start[p];
            int pe = geo.plan[0][0].part_end[p];
            if (ps < boundary && pe > boundary)
                break;   /* straddling partition located */
        }
        TASK_CHECK(p < 4);
        /* The first transmitted band is borrowed; find the first band whose
         * field starts past the boundary to prove the two physical regions
         * hold distinct scalefactor integers. */
        {
            int first_local_band = -1, acc = 0, band_index = 0, q;
            for (q = 0; q < 4 && geo.plan[0][0].scf_count[q]; q++)
            {
                int w = geo.plan[0][0].scf_size[q];
                int k;
                for (k = 0; k < geo.plan[0][0].scf_count[q]; k++)
                {
                    if (acc >= boundary && first_local_band < 0)
                        first_local_band = band_index;
                    acc += w;
                    band_index++;
                }
            }
            TASK_CHECK(first_local_band > 0);
            TASK_CHECK(first_local_band < geo.plan[0][0].nbands);
            TASK_CHECK(defs[1].spec.gr[0][0].scf[0] !=
                       defs[1].spec.gr[0][0].scf[first_local_band]);
        }
    }
    /* Consecutive frames change SCFSI and stereo positions. */
    TASK_CHECK(defs[1].spec.gr[1][0].scfsi != defs[2].spec.gr[1][0].scfsi);
    TASK_CHECK(defs[1].spec.stereo != defs[2].spec.stereo);
    TASK_CHECK(defs[1].spec.gr[0][1].scf[3] !=
               defs[2].spec.gr[0][1].scf[3]);
    return decode_stream(defs, stream, &layout, 1152, 44100,
                         pcm_seq, (int)(sizeof(pcm_seq)/sizeof(pcm_seq[0])));
}

static void mpeg2_stream_defs(l3m_frame_def_t *defs)
{
    int f, c, b;
    for (f = 0; f < L3M_STREAM_FRAMES; f++)
    {
        int short_win = (f == 1);
        memset(&defs[f], 0, sizeof(defs[f]));
        defs[f].spec.format = L3M_MPEG2;
        defs[f].spec.nch = 2;
        defs[f].spec.sr_idx = 1;                  /* 24 kHz */
        defs[f].spec.bitrate_idx = 8;
        defs[f].spec.stereo = (f & 1) ? L3M_STEREO_MS_I : L3M_STEREO_I;
        defs[f].mdb = (f == 2) ? 4 : 0;
        for (c = 0; c < 2; c++)
        {
            l3m_gr_carrier_t *car = &defs[f].spec.gr[0][c];
            car->global_gain = 100 + 9*f + 5*c;
            car->scalefac_compress = short_win ? 100 : (c ? 40 : 30);
            car->block_type = short_win ? 2 : 0;
            if (short_win)
            {
                car->subblock_gain[0] = 3 + (f & 1);
                car->subblock_gain[1] = 1 + (f & 1);
                car->subblock_gain[2] = 6 - (f & 1);
            }
            for (b = 0; b < (short_win ? L3M_SFB_SHORT : L3M_SFB_LONG); b++)
                car->scf[b] = 0;
        }
        fill_carrier(&defs[f].spec, 0, 0, f + 1);
        fill_carrier(&defs[f].spec, 0, 1, f + 5);
        /* Reserve an all-ones identity in a right-channel transmittable band. */
        {
            l3m_geometry_t geo;
            l3m_compute_geometry(&defs[f].spec, &geo);
            b = 2;
            if (geo.plan[0][1].scf_size[0] > 0)
                defs[f].spec.gr[0][1].scf[b] =
                    (1 << geo.plan[0][1].scf_size[0]) - 1;
        }
    }
}

static int case_stream_mpeg2_lsf(void)
{
    l3m_frame_def_t defs[L3M_STREAM_FRAMES];
    uint8_t stream[L3M_MAX_STREAM_BYTES];
    float pcm_seq[576*2*L3M_STREAM_FRAMES];
    l3m_stream_t layout;
    int len;
    mpeg2_stream_defs(defs);
    len = assemble_stream(defs, L3M_STREAM_FRAMES, stream, (int)sizeof(stream),
                          &layout);
    TASK_CHECK(len > 0);
    TASK_CHECK(layout.mdb[2] == 4);
    return decode_stream(defs, stream, &layout, 576,
                         l3m_sample_rate(L3M_MPEG2, 1),
                         pcm_seq, (int)(sizeof(pcm_seq)/sizeof(pcm_seq[0])));
}

static int case_stream_instance_interleave(void)
{
    l3m_frame_def_t defs[L3M_STREAM_FRAMES];
    uint8_t stream[L3M_MAX_STREAM_BYTES];
    l3m_stream_t layout;
    float seq_ref[1152*2*L3M_STREAM_FRAMES];
    int cap = (int)(sizeof(seq_ref)/sizeof(seq_ref[0]));
    int len, f;
    mp3dec_t dec_a, dec_b;
    mp3dec_frame_info_t info_a, info_b;
    float pcm_a[MINIMP3_MAX_SAMPLES_PER_FRAME];
    float pcm_b[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int off_a = 0, off_b = 0, total = 0;
    mpeg1_stream_defs(defs);
    len = assemble_stream(defs, L3M_STREAM_FRAMES, stream, (int)sizeof(stream),
                          &layout);
    TASK_CHECK(len > 0);

    /* Reference: one instance decoding the whole stream sequentially. */
    if (decode_stream(defs, stream, &layout, 1152, 44100, seq_ref, cap))
        return 1;

    /* Two independent instances advanced in lockstep (A frame f, then B
     * frame f) must produce identical PCM to each other and to the single
     * sequential run, proving the decoder keeps no shared mutable state. */
    mp3dec_init(&dec_a);
    mp3dec_init(&dec_b);
    for (f = 0; f < layout.count; f++)
    {
        int n_a, n_b, i, per;
        n_a = mp3dec_decode_frame(&dec_a, stream + off_a,
                                  layout.total_bytes - off_a, pcm_a, &info_a);
        n_b = mp3dec_decode_frame(&dec_b, stream + off_b,
                                  layout.total_bytes - off_b, pcm_b, &info_b);
        TASK_CHECK(n_a == 1152);
        TASK_CHECK(n_b == 1152);
        TASK_CHECK(info_a.frame_bytes == layout.frame_bytes[f]);
        TASK_CHECK(info_b.frame_bytes == layout.frame_bytes[f]);
        TASK_CHECK(info_a.channels == 2 && info_b.channels == 2);
        per = n_a*info_a.channels;
        for (i = 0; i < per; i++)
        {
            TASK_CHECK(isfinite(pcm_a[i]) && isfinite(pcm_b[i]));
            TASK_CHECK(pcm_a[i] == pcm_b[i]);
            TASK_CHECK(pcm_a[i] == seq_ref[total + i]);
        }
        total += per;
        off_a += info_a.frame_bytes;
        off_b += info_b.frame_bytes;
    }
    TASK_CHECK(off_a == layout.total_bytes);
    TASK_CHECK(off_b == layout.total_bytes);
    TASK_CHECK(total == cap);
    return 0;
}

/* ----------------------------------------------------------------------- */
/* Registration.                                                             */
/* ----------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "scfsi",  "reuse_16",              case_scfsi_reuse_16 },
    { "scfsi",  "compress_gain",         case_scfsi_compress_gain },
    { "lsf",    "normal_partitions",     case_lsf_normal_partitions },
    { "lsf",    "intensity_reserved",    case_lsf_intensity_reserved },
    { "lsf",    "short_subblock",        case_lsf_short_subblock },
    { "lsf",    "stereo_math",           case_lsf_stereo_math },
    { "stream", "mpeg1_reservoir",       case_stream_mpeg1_reservoir },
    { "stream", "mpeg2_lsf",             case_stream_mpeg2_lsf },
    { "stream", "instance_interleave",   case_stream_instance_interleave },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
