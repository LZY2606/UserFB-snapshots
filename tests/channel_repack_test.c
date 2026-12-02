/******************************************************************************
 *
 * Tests for compressed-frame channel repacking
 * (dual-channel <-> mono, coded-word domain, no PCM round-trip)
 *
 ******************************************************************************/

#include "task_support/check.h"
#include "sbc.h"
#include "src/bits.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>


/* ----------------------------------------------------------------------------
 *  Helpers
 * ------------------------------------------------------------------------- */

#define TEST_BUF_SIZE   512u
#define GUARD_LEN       0x77777777u
#define GUARD_BYTE      0xA5u

/**
 * Test-side mirror of the library mono-channel bit allocation rules
 * (see compute_nbits() in sbc.c). Dual-channel frames allocate each channel
 * independently with these exact same rules, so the parser below can recover
 * every sample width straight from the frame description and scale factors.
 */
static void test_compute_nbits(const struct sbc_frame *frame,
    const int *scale_factors, int *nbits)
{
    static const int loudness_offset_4[SBC_NUM_FREQ][4] = {
        [SBC_FREQ_16K ] = { -1,  0,  0,  0 },
        [SBC_FREQ_32K ] = { -2,  0,  0,  1 },
        [SBC_FREQ_44K1] = { -2,  0,  0,  1 },
        [SBC_FREQ_48K ] = { -2,  0,  0,  1 },
    };

    static const int loudness_offset_8[SBC_NUM_FREQ][8] = {
        [SBC_FREQ_16K ] = { -2,  0,  0,  0,  0,  0,  0,  1 },
        [SBC_FREQ_32K ] = { -3,  0,  0,  0,  0,  0,  1,  2 },
        [SBC_FREQ_44K1] = { -4,  0,  0,  0,  0,  0,  1,  2 },
        [SBC_FREQ_48K ] = { -4,  0,  0,  0,  0,  0,  1,  2 },
    };

    const int *loudness_offset = frame->nsubbands == 4 ?
        loudness_offset_4[frame->freq] : loudness_offset_8[frame->freq];

    int bitneeds[SBC_MAX_SUBBANDS];
    int max_bitneed = 0;

    for (int isb = 0; isb < frame->nsubbands; isb++) {
        int bitneed, scf = scale_factors[isb];

        if (frame->bam == SBC_BAM_LOUDNESS) {
            bitneed = scf ? scf - loudness_offset[isb] : -5;
            bitneed >>= (bitneed > 0);
        } else {
            bitneed = scf;
        }

        if (bitneed > max_bitneed)
            max_bitneed = bitneed;

        bitneeds[isb] = bitneed;
    }

    int bitpool = frame->bitpool;
    int bitcount = 0;
    int bitslice = max_bitneed + 1;

    for (int bc = 0; bc < bitpool; ) {
        int bs = bitslice--;
        bitcount = bc;
        if (bitcount == bitpool)
            break;

        for (int isb = 0; isb < frame->nsubbands; isb++) {
            int bn = bitneeds[isb];
            bc += (bn >= bs && bn < bs + 15) + (bn == bs);
        }
    }

    for (int isb = 0; isb < frame->nsubbands; isb++) {
        int nbit = bitneeds[isb] - bitslice;
        nbits[isb] = nbit < 2 ? 0 : nbit > 16 ? 16 : nbit;
    }

    for (int isb = 0; isb < frame->nsubbands && bitcount < bitpool; isb++) {
        int n = nbits[isb] && nbits[isb] < 16 ? 1 :
                bitneeds[isb] == bitslice + 1 &&
                bitpool > bitcount + 1 ? 2 : 0;

        nbits[isb] += n;
        bitcount += n;
    }

    for (int isb = 0; isb < frame->nsubbands && bitcount < bitpool; isb++) {
        int n = (nbits[isb] < 16);
        nbits[isb] += n;
        bitcount += n;
    }
}

/**
 * Coded content of a parsed frame, channel by channel.
 */
struct parsed_frame
{
    struct sbc_frame frame;
    int scf[2][SBC_MAX_SUBBANDS];
    uint8_t nbits[2][SBC_MAX_BLOCKS][SBC_MAX_SUBBANDS];
    uint16_t code[2][SBC_MAX_BLOCKS][SBC_MAX_SUBBANDS];
};

/**
 * Parse scale factors and every quantized sample (width + raw code,
 * zero-width sub-bands included) directly from the compressed bitstream.
 */
static int parse_coded(const uint8_t *data, unsigned size,
    struct parsed_frame *out)
{
    memset(out, 0, sizeof(*out));

    if (sbc_probe(data, &out->frame) != 0)
        return -1;

    unsigned frame_size = sbc_get_frame_size(&out->frame);
    if (size < frame_size)
        return -1;

    sbc_bits_t bits;
    sbc_setup_bits(&bits, SBC_BITS_READ,
        (void *)(data + SBC_HEADER_SIZE),
        frame_size - SBC_HEADER_SIZE);

    SBC_WITH_BITS(&bits);

    int nchannels = 1 + (out->frame.mode != SBC_MODE_MONO);
    int nsubbands = out->frame.nsubbands;
    int nbits[2][SBC_MAX_SUBBANDS];

    for (int ich = 0; ich < nchannels; ich++)
        for (int isb = 0; isb < nsubbands; isb++)
            out->scf[ich][isb] = SBC_GET_BITS("scale_factor", 4);

    test_compute_nbits(&out->frame, out->scf[0], nbits[0]);
    if (nchannels == 2)
        test_compute_nbits(&out->frame, out->scf[1], nbits[1]);

    for (int iblk = 0; iblk < out->frame.nblocks; iblk++)
        for (int ich = 0; ich < nchannels; ich++)
            for (int isb = 0; isb < nsubbands; isb++) {
                unsigned nbit = (uint8_t)nbits[ich][isb];

                out->nbits[ich][iblk][isb] = (uint8_t)nbit;
                out->code[ich][iblk][isb] =
                    (uint16_t)(nbit ? SBC_GET_BITS("audio_sample", nbit) : 0);
            }

    SBC_END_WITH_BITS();
    return sbc_bits_error(&bits) ? -1 : 0;
}

/**
 * Compare the coded payload of one channel between two parsed frames.
 * Each frame side carries its own channel index (mono frames only have 0).
 */
static int same_channel_coded(const struct parsed_frame *a, int ich_a,
    const struct parsed_frame *b, int ich_b)
{
    int nsubbands = a->frame.nsubbands;

    if (a->frame.nblocks != b->frame.nblocks ||
        a->frame.nsubbands != b->frame.nsubbands)
        return 0;

    for (int isb = 0; isb < nsubbands; isb++)
        if (a->scf[ich_a][isb] != b->scf[ich_b][isb])
            return 0;

    for (int iblk = 0; iblk < a->frame.nblocks; iblk++)
        for (int isb = 0; isb < nsubbands; isb++)
            if (a->nbits[ich_a][iblk][isb] != b->nbits[ich_b][iblk][isb] ||
                a->code[ich_a][iblk][isb] != b->code[ich_b][iblk][isb])
                return 0;

    return 1;
}

/**
 * Deterministic two-band PCM generation :
 * left  = slow triangle wave (low frequency band)
 * right = fast triangle wave + LCG noise (high frequency band)
 */
static uint32_t pcm_lcg;

static int16_t gen_left(unsigned i)
{
    unsigned period = 64;
    unsigned phase = (i % period) * 2;
    int tri = phase < period ? (int)phase : (int)(2 * period - phase);

    return (int16_t)((tri * 2 - period) * (11000 / (period / 2)));
}

static int16_t gen_right(unsigned i)
{
    unsigned period = 6;
    unsigned phase = (i % period) * 2;
    int tri = phase < period ? (int)phase : (int)(2 * period - phase);
    int wave = (tri * 2 - period) * (8000 / (period / 2));

    pcm_lcg = pcm_lcg * 1103515245u + 12345u;
    int noise = (int)((pcm_lcg >> 16) % 2001u) - 1000;

    int v = wave + noise;
    return (int16_t)(v > INT16_MAX ? INT16_MAX :
                     v < INT16_MIN ? INT16_MIN : v);
}

static void paint_guard(uint8_t *p, unsigned n)
{
    memset(p, GUARD_BYTE, n);
}

static int guard_untouched(const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (p[i] != GUARD_BYTE)
            return 0;
    return 1;
}

static int make_dual_frame(sbc_t *enc, const struct sbc_frame *cfg,
    unsigned sample_offset, uint8_t *out, unsigned *out_size)
{
    int16_t pcm_l[SBC_MAX_SAMPLES], pcm_r[SBC_MAX_SAMPLES];
    unsigned ns = (unsigned)cfg->nblocks * cfg->nsubbands;

    for (unsigned i = 0; i < ns; i++) {
        pcm_l[i] = gen_left(sample_offset + i);
        pcm_r[i] = gen_right(sample_offset + i);
    }

    unsigned size = sbc_get_frame_size(cfg);
    if (size == 0 || size > TEST_BUF_SIZE)
        return -1;

    if (sbc_encode(enc, pcm_l, 1, pcm_r, 1, cfg, out, size) != 0)
        return -1;

    *out_size = size;
    return 0;
}

static int make_mono_frame(sbc_t *enc, const struct sbc_frame *cfg,
    int right_channel, unsigned sample_offset, uint8_t *out,
    unsigned *out_size)
{
    int16_t pcm[SBC_MAX_SAMPLES];
    unsigned ns = (unsigned)cfg->nblocks * cfg->nsubbands;

    for (unsigned i = 0; i < ns; i++)
        pcm[i] = right_channel ?
            gen_right(sample_offset + i) : gen_left(sample_offset + i);

    unsigned size = sbc_get_frame_size(cfg);
    if (size == 0 || size > TEST_BUF_SIZE)
        return -1;

    if (sbc_encode(enc, pcm, 1, NULL, 0, cfg, out, size) != 0)
        return -1;

    *out_size = size;
    return 0;
}


/* ----------------------------------------------------------------------------
 *  repack group
 * ------------------------------------------------------------------------- */

/**
 * Full matrix : several frames per configuration, both allocation methods,
 * 4 and 8 sub-bands and several block counts. For every frame check :
 *  - dual decode == split mono decode (each mono independently decodable)
 *  - original per-channel scale factors and raw quantized codes survive
 *    (including zero-width sub-bands), no re-encode involved
 *  - merge rebuilds a byte-identical dual frame that decodes identically
 */
static int case_repack_roundtrip(void)
{
    static const struct sbc_frame cfgs[] = {
        { false, SBC_FREQ_16K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_LOUDNESS,  4, 4, 38 },
        { false, SBC_FREQ_32K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_SNR,       4, 4, 38 },
        { false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL, SBC_BAM_LOUDNESS,  8, 4, 45 },
        { false, SBC_FREQ_48K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_SNR,       8, 4, 45 },
        /* Low bitpools on 8 sub-bands produce zero-width high bands. */
        { false, SBC_FREQ_32K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_LOUDNESS,  4, 8, 20 },
        { false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL, SBC_BAM_SNR,       4, 8, 24 },
        /* Higher bitpools keep wide, multi-bit samples in the mix. */
        { false, SBC_FREQ_48K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_LOUDNESS,  8, 8, 60 },
        { false, SBC_FREQ_16K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_SNR,       8, 8, 70 },
        { false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL, SBC_BAM_LOUDNESS, 16, 8, 80 },
        { false, SBC_FREQ_48K,  SBC_MODE_DUAL_CHANNEL, SBC_BAM_SNR,      12, 4, 48 },
    };

    unsigned zero_widths = 0;

    for (unsigned c = 0; c < sizeof(cfgs) / sizeof(cfgs[0]); c++) {
        const struct sbc_frame *cfg = &cfgs[c];
        unsigned ns = (unsigned)cfg->nblocks * cfg->nsubbands;

        sbc_t enc, dec_dual, dec_ml, dec_mr, dec_merged;
        sbc_reset(&enc);
        sbc_reset(&dec_dual);
        sbc_reset(&dec_ml);
        sbc_reset(&dec_mr);
        sbc_reset(&dec_merged);

        unsigned offset = 0;

        for (int frame_no = 0; frame_no < 3; frame_no++) {
            uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
            uint8_t mono_r[TEST_BUF_SIZE], merged[TEST_BUF_SIZE];
            unsigned dual_sz = 0, ml_sz = 0, mr_sz = 0, merged_sz = 0;

            int16_t dl[SBC_MAX_SAMPLES], dr[SBC_MAX_SAMPLES];
            int16_t sll[SBC_MAX_SAMPLES], srr[SBC_MAX_SAMPLES];
            int16_t mdl[SBC_MAX_SAMPLES], mdr[SBC_MAX_SAMPLES];

            TASK_CHECK(make_dual_frame(&enc, cfg, offset, dual, &dual_sz) == 0);

            /* The source dual frame is valid for the public probe/decode. */
            struct sbc_frame got;
            TASK_CHECK(sbc_probe(dual, &got) == 0);
            TASK_CHECK(got.mode == SBC_MODE_DUAL_CHANNEL);
            TASK_CHECK(got.freq == cfg->freq);
            TASK_CHECK(got.nblocks == cfg->nblocks);
            TASK_CHECK(got.nsubbands == cfg->nsubbands);
            TASK_CHECK(got.bam == cfg->bam);
            TASK_CHECK(got.bitpool == cfg->bitpool);
            TASK_CHECK(sbc_get_frame_size(&got) == dual_sz);

            TASK_CHECK(sbc_decode(&dec_dual, dual, dual_sz, &got,
                dl, 1, dr, 1) == 0);

            /* Split into two mono frames. */
            TASK_CHECK(sbc_split_frame(dual, dual_sz,
                mono_l, sizeof(mono_l), &ml_sz,
                mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_OK);

            struct sbc_frame gl, gr;
            TASK_CHECK(sbc_probe(mono_l, &gl) == 0);
            TASK_CHECK(sbc_probe(mono_r, &gr) == 0);
            TASK_CHECK(gl.mode == SBC_MODE_MONO && gr.mode == SBC_MODE_MONO);
            TASK_CHECK(gl.freq == cfg->freq && gr.freq == cfg->freq);
            TASK_CHECK(gl.nblocks == cfg->nblocks &&
                       gr.nblocks == cfg->nblocks);
            TASK_CHECK(gl.nsubbands == cfg->nsubbands &&
                       gr.nsubbands == cfg->nsubbands);
            TASK_CHECK(gl.bam == cfg->bam && gr.bam == cfg->bam);
            TASK_CHECK(gl.bitpool == cfg->bitpool &&
                       gr.bitpool == cfg->bitpool);
            TASK_CHECK(ml_sz == sbc_get_frame_size(&gl));
            TASK_CHECK(mr_sz == sbc_get_frame_size(&gr));

            /* Each mono frame decodes on its own, exactly like the channel
             * decoded straight out of the dual frame. */
            TASK_CHECK(sbc_decode(&dec_ml, mono_l, ml_sz, &gl,
                sll, 1, NULL, 0) == 0);
            TASK_CHECK(sbc_decode(&dec_mr, mono_r, mr_sz, &gr,
                srr, 1, NULL, 0) == 0);

            for (unsigned i = 0; i < ns; i++) {
                TASK_CHECK(sll[i] == dl[i]);
                TASK_CHECK(srr[i] == dr[i]);
            }

            /* Coded-word preservation, parsed straight from the streams. */
            struct parsed_frame pdual, pml, pmr;
            TASK_CHECK(parse_coded(dual, dual_sz, &pdual) == 0);
            TASK_CHECK(parse_coded(mono_l, ml_sz, &pml) == 0);
            TASK_CHECK(parse_coded(mono_r, mr_sz, &pmr) == 0);
            TASK_CHECK(same_channel_coded(&pdual, 0, &pml, 0));
            TASK_CHECK(same_channel_coded(&pdual, 1, &pmr, 0));

            for (int ich = 0; ich < 2; ich++)
                for (int iblk = 0; iblk < cfg->nblocks; iblk++)
                    for (int isb = 0; isb < cfg->nsubbands; isb++)
                        if (pdual.nbits[ich][iblk][isb] == 0)
                            zero_widths++;

            /* Merge back : regenerated dual frame is byte-identical and
             * decodes to the same PCM as the original. */
            TASK_CHECK(sbc_merge_frame(mono_l, ml_sz, mono_r, mr_sz,
                merged, sizeof(merged), &merged_sz) == SBC_REPACK_OK);

            TASK_CHECK(merged_sz == dual_sz);
            TASK_CHECK(memcmp(merged, dual, dual_sz) == 0);

            struct sbc_frame gm;
            TASK_CHECK(sbc_probe(merged, &gm) == 0);
            TASK_CHECK(gm.mode == SBC_MODE_DUAL_CHANNEL);
            TASK_CHECK(sbc_decode(&dec_merged, merged, merged_sz, &gm,
                mdl, 1, mdr, 1) == 0);

            for (unsigned i = 0; i < ns; i++) {
                TASK_CHECK(mdl[i] == dl[i]);
                TASK_CHECK(mdr[i] == dr[i]);
            }

            offset += ns;
        }
    }

    /* The matrix must actually exercise zero-width sub-bands, and the
     * parser must have carried them through. */
    TASK_CHECK(zero_widths > 0);
    return 0;
}

/**
 * On 8 sub-bands with a low bitpool the high sub-bands get a zero
 * allocation width. Their absence of sample bits must survive splitting and
 * merging without disturbing the stream layout. The right track is the
 * negation of the left so both channels share the same allocation widths
 * (including the zero-width bands) while carrying different codes.
 */
static int case_repack_zero_width_bands(void)
{
    struct sbc_frame cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_LOUDNESS, 4, 8, 20
    };

    sbc_t enc, dec_dual, dec_ml, dec_mr;
    sbc_reset(&enc);
    sbc_reset(&dec_dual);
    sbc_reset(&dec_ml);
    sbc_reset(&dec_mr);

    int16_t pl[SBC_MAX_SAMPLES], pr[SBC_MAX_SAMPLES];
    unsigned ns = (unsigned)cfg.nblocks * cfg.nsubbands;

    for (unsigned i = 0; i < ns; i++) {
        pl[i] = gen_left(i);
        pr[i] = (int16_t)-gen_left(i);
    }

    uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
    uint8_t mono_r[TEST_BUF_SIZE], merged[TEST_BUF_SIZE];
    unsigned dual_sz = 0, ml_sz = 0, mr_sz = 0, merged_sz = 0;

    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1, &cfg,
        dual, sizeof(dual)) == 0);
    dual_sz = sbc_get_frame_size(&cfg);

    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_OK);

    struct parsed_frame pdual, pml, pmr;
    TASK_CHECK(parse_coded(dual, dual_sz, &pdual) == 0);
    TASK_CHECK(parse_coded(mono_l, ml_sz, &pml) == 0);
    TASK_CHECK(parse_coded(mono_r, mr_sz, &pmr) == 0);

    unsigned zero_l = 0, zero_r = 0;
    for (int iblk = 0; iblk < cfg.nblocks; iblk++)
        for (int isb = 0; isb < cfg.nsubbands; isb++) {
            TASK_CHECK(pdual.nbits[0][iblk][isb] ==
                       pml.nbits[0][iblk][isb]);
            TASK_CHECK(pdual.nbits[1][iblk][isb] ==
                       pmr.nbits[0][iblk][isb]);
            if (pdual.nbits[0][iblk][isb] == 0)
                zero_l++;
            if (pdual.nbits[1][iblk][isb] == 0)
                zero_r++;
        }

    /* Both channels must exercise zero-width bands, across every block. */
    TASK_CHECK(zero_l >= (unsigned)cfg.nblocks);
    TASK_CHECK(zero_r >= (unsigned)cfg.nblocks);
    TASK_CHECK(same_channel_coded(&pdual, 0, &pml, 0));
    TASK_CHECK(same_channel_coded(&pdual, 1, &pmr, 0));

    TASK_CHECK(sbc_merge_frame(mono_l, ml_sz, mono_r, mr_sz,
        merged, sizeof(merged), &merged_sz) == SBC_REPACK_OK);
    TASK_CHECK(merged_sz == dual_sz);
    TASK_CHECK(memcmp(merged, dual, dual_sz) == 0);

    int16_t dl[SBC_MAX_SAMPLES], dr[SBC_MAX_SAMPLES];
    int16_t sll[SBC_MAX_SAMPLES], srr[SBC_MAX_SAMPLES];
    struct sbc_frame gd, gl, gr;

    TASK_CHECK(sbc_decode(&dec_dual, dual, dual_sz, &gd,
        dl, 1, dr, 1) == 0);
    TASK_CHECK(sbc_decode(&dec_ml, mono_l, ml_sz, &gl,
        sll, 1, NULL, 0) == 0);
    TASK_CHECK(sbc_decode(&dec_mr, mono_r, mr_sz, &gr,
        srr, 1, NULL, 0) == 0);

    for (unsigned i = 0; i < ns; i++) {
        TASK_CHECK(sll[i] == dl[i]);
        TASK_CHECK(srr[i] == dr[i]);
    }
    return 0;
}


/* ----------------------------------------------------------------------------
 *  boundaries group
 * ------------------------------------------------------------------------- */

/**
 * A legal 4 blocks / 4 subbands / bitpool 56 dual-channel frame (the exact
 * dual-channel maximum) cannot be repacked as mono : mono maxes at 52.
 * The split must report a recognizable parameter error and must not touch
 * either output buffer or length. No bitpool lowering, no reallocation.
 */
static int case_boundary_bitpool_over_mono_limit(void)
{
    struct sbc_frame cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_LOUDNESS, 4, 4, 56
    };

    sbc_t enc;
    sbc_reset(&enc);

    uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
    uint8_t mono_r[TEST_BUF_SIZE];
    unsigned dual_sz = 0, ml_sz = GUARD_LEN, mr_sz = GUARD_LEN;

    TASK_CHECK(make_dual_frame(&enc, &cfg, 0, dual, &dual_sz) == 0);

    /* First prove the source frame itself is fully valid. */
    struct sbc_frame got;
    int16_t dl[SBC_MAX_SAMPLES], dr[SBC_MAX_SAMPLES];
    TASK_CHECK(sbc_probe(dual, &got) == 0);
    TASK_CHECK(got.bitpool == 56);
    TASK_CHECK(sbc_get_frame_size(&got) == dual_sz);

    sbc_t dec;
    sbc_reset(&dec);
    TASK_CHECK(sbc_decode(&dec, dual, dual_sz, &got,
        dl, 1, dr, 1) == 0);

    /* The mono framing of the same parameters must be rejected. */
    struct sbc_frame mono_cfg = cfg;
    mono_cfg.mode = SBC_MODE_MONO;
    TASK_CHECK(sbc_get_frame_size(&mono_cfg) == 0);

    paint_guard(mono_l, sizeof(mono_l));
    paint_guard(mono_r, sizeof(mono_r));

    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_ERR_PARAM);

    TASK_CHECK(ml_sz == GUARD_LEN && mr_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));
    return 0;
}

/**
 * Same 4/4 layout with a bitpool mono can hold (52, the mono maximum) :
 * split and merge both succeed and stay bit-exact. Also exercises NULL
 * output-length pointers.
 */
static int case_boundary_mono_fit_bitpool(void)
{
    struct sbc_frame cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_LOUDNESS, 4, 4, 52
    };

    sbc_t enc;
    sbc_reset(&enc);

    uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
    uint8_t mono_r[TEST_BUF_SIZE], merged[TEST_BUF_SIZE];
    unsigned dual_sz = 0, ml_sz = 0, mr_sz = 0, merged_sz = 0;

    TASK_CHECK(make_dual_frame(&enc, &cfg, 7, dual, &dual_sz) == 0);

    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_OK);

    struct sbc_frame gl;
    TASK_CHECK(sbc_probe(mono_l, &gl) == 0);
    TASK_CHECK(gl.mode == SBC_MODE_MONO && gl.bitpool == 52);

    TASK_CHECK(sbc_merge_frame(mono_l, ml_sz, mono_r, mr_sz,
        merged, sizeof(merged), &merged_sz) == SBC_REPACK_OK);
    TASK_CHECK(merged_sz == dual_sz);
    TASK_CHECK(memcmp(merged, dual, dual_sz) == 0);

    /* Optional length outputs may be NULL. */
    paint_guard(mono_l, sizeof(mono_l));
    paint_guard(mono_r, sizeof(mono_r));
    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), NULL,
        mono_r, sizeof(mono_r), NULL) == SBC_REPACK_OK);

    struct parsed_frame pml;
    TASK_CHECK(parse_coded(mono_l, sbc_get_frame_size(&gl), &pml) == 0);
    return 0;
}

/**
 * Insufficient output capacity : recognizable error, outputs untouched.
 */
static int case_boundary_capacity(void)
{
    struct sbc_frame cfg = {
        false, SBC_FREQ_32K, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_SNR, 8, 8, 64
    };

    sbc_t enc;
    sbc_reset(&enc);

    uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
    uint8_t mono_r[TEST_BUF_SIZE], merged[TEST_BUF_SIZE];
    unsigned dual_sz = 0, ml_sz = 0, mr_sz = 0, merged_sz = GUARD_LEN;

    TASK_CHECK(make_dual_frame(&enc, &cfg, 3, dual, &dual_sz) == 0);
    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_OK);

    struct sbc_frame mono_cfg = cfg;
    mono_cfg.mode = SBC_MODE_MONO;
    unsigned mono_sz = sbc_get_frame_size(&mono_cfg);
    TASK_CHECK(mono_sz > 0);

    /* Left output one byte short. */
    paint_guard(mono_l, sizeof(mono_l));
    paint_guard(mono_r, sizeof(mono_r));
    unsigned bad_ml = GUARD_LEN, bad_mr = GUARD_LEN;

    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, mono_sz - 1, &bad_ml,
        mono_r, sizeof(mono_r), &bad_mr) == SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(bad_ml == GUARD_LEN && bad_mr == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));

    /* Right output one byte short. */
    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        mono_l, sizeof(mono_l), &bad_ml,
        mono_r, mono_sz - 1, &bad_mr) == SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(bad_ml == GUARD_LEN && bad_mr == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));

    /* Merge output one byte short. First regenerate valid mono frames,
     * since the split capacity probes above overwrote those buffers with
     * guard bytes and wrote nothing back. */
    uint8_t ml2[TEST_BUF_SIZE], mr2[TEST_BUF_SIZE];
    unsigned ml2_sz = 0, mr2_sz = 0;
    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        ml2, sizeof(ml2), &ml2_sz,
        mr2, sizeof(mr2), &mr2_sz) == SBC_REPACK_OK);

    paint_guard(merged, sizeof(merged));
    TASK_CHECK(sbc_merge_frame(ml2, ml2_sz, mr2, mr2_sz,
        merged, dual_sz - 1, &merged_sz) == SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(merged_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(merged, sizeof(merged)));
    return 0;
}

/**
 * Invalid inputs : truncated frame, corrupted CRC, garbage header and NULL.
 * Outputs must remain untouched in every case.
 */
static int case_boundary_invalid_input(void)
{
    struct sbc_frame cfg = {
        false, SBC_FREQ_48K, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_LOUDNESS, 8, 4, 40
    };

    sbc_t enc;
    sbc_reset(&enc);

    uint8_t dual[TEST_BUF_SIZE], mono_l[TEST_BUF_SIZE];
    uint8_t mono_r[TEST_BUF_SIZE];
    unsigned dual_sz = 0, ml_sz = GUARD_LEN, mr_sz = GUARD_LEN;

    TASK_CHECK(make_dual_frame(&enc, &cfg, 11, dual, &dual_sz) == 0);

    /* Truncated frame. */
    paint_guard(mono_l, sizeof(mono_l));
    paint_guard(mono_r, sizeof(mono_r));
    TASK_CHECK(sbc_split_frame(dual, dual_sz - 1,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_ERR_FRAME);
    TASK_CHECK(ml_sz == GUARD_LEN && mr_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));

    /* Corrupted scale-factor byte : CRC no longer matches. */
    uint8_t broken[TEST_BUF_SIZE];
    memcpy(broken, dual, dual_sz);
    broken[SBC_HEADER_SIZE] ^= 0xFFu;

    TASK_CHECK(sbc_split_frame(broken, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_ERR_FRAME);
    TASK_CHECK(ml_sz == GUARD_LEN && mr_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));

    /* Garbage header. */
    uint8_t garbage[4] = { 0x00, 0x00, 0x00, 0x00 };
    TASK_CHECK(sbc_split_frame(garbage, sizeof(garbage),
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_ERR_FRAME);
    TASK_CHECK(ml_sz == GUARD_LEN && mr_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(mono_l, sizeof(mono_l)));
    TASK_CHECK(guard_untouched(mono_r, sizeof(mono_r)));

    /* NULL input. */
    TASK_CHECK(sbc_split_frame(NULL, dual_sz,
        mono_l, sizeof(mono_l), &ml_sz,
        mono_r, sizeof(mono_r), &mr_sz) == SBC_REPACK_ERR_FRAME);
    TASK_CHECK(ml_sz == GUARD_LEN && mr_sz == GUARD_LEN);

    /* Invalid mono inputs on merge. */
    uint8_t merged[TEST_BUF_SIZE];
    unsigned merged_sz = GUARD_LEN;
    paint_guard(merged, sizeof(merged));
    TASK_CHECK(sbc_merge_frame(NULL, 0, mono_r, sizeof(mono_r),
        merged, sizeof(merged), &merged_sz) == SBC_REPACK_ERR_FRAME);
    TASK_CHECK(merged_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(merged, sizeof(merged)));
    return 0;
}


/* ----------------------------------------------------------------------------
 *  compatibility group
 * ------------------------------------------------------------------------- */

/**
 * mSBC, stereo and joint-stereo frames must produce a recognizable mode
 * error, both when splitting and when fed to merge. Outputs stay untouched.
 */
static int case_compat_unsupported_modes(void)
{
    int16_t pcm[SBC_MAX_SAMPLES];
    for (unsigned i = 0; i < SBC_MAX_SAMPLES; i++)
        pcm[i] = gen_left(i);

    /* mSBC frame. */
    struct sbc_frame msbc_cfg = {
        true, SBC_FREQ_16K, SBC_MODE_MONO, SBC_BAM_LOUDNESS, 15, 8, 26
    };
    uint8_t msbc[TEST_BUF_SIZE];
    sbc_t enc;
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pcm, 1, NULL, 0, &msbc_cfg,
        msbc, sizeof(msbc)) == 0);

    /* Plain stereo and joint-stereo frames. */
    struct sbc_frame stereo_cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_STEREO,
        SBC_BAM_LOUDNESS, 16, 8, 32
    };
    struct sbc_frame joint_cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_JOINT_STEREO,
        SBC_BAM_LOUDNESS, 16, 8, 32
    };

    uint8_t stereo[TEST_BUF_SIZE], joint[TEST_BUF_SIZE];
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pcm, 1, pcm, 1, &stereo_cfg,
        stereo, sizeof(stereo)) == 0);
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pcm, 1, pcm, 1, &joint_cfg,
        joint, sizeof(joint)) == 0);

    uint8_t out_l[TEST_BUF_SIZE], out_r[TEST_BUF_SIZE];
    unsigned ol = GUARD_LEN, or_ = GUARD_LEN;

    paint_guard(out_l, sizeof(out_l));
    paint_guard(out_r, sizeof(out_r));

    TASK_CHECK(sbc_split_frame(msbc, SBC_MSBC_SIZE,
        out_l, sizeof(out_l), &ol,
        out_r, sizeof(out_r), &or_) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(ol == GUARD_LEN && or_ == GUARD_LEN);
    TASK_CHECK(guard_untouched(out_l, sizeof(out_l)));
    TASK_CHECK(guard_untouched(out_r, sizeof(out_r)));

    TASK_CHECK(sbc_split_frame(stereo, sbc_get_frame_size(&stereo_cfg),
        out_l, sizeof(out_l), &ol,
        out_r, sizeof(out_r), &or_) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(ol == GUARD_LEN && or_ == GUARD_LEN);
    TASK_CHECK(guard_untouched(out_l, sizeof(out_l)));
    TASK_CHECK(guard_untouched(out_r, sizeof(out_r)));

    TASK_CHECK(sbc_split_frame(joint, sbc_get_frame_size(&joint_cfg),
        out_l, sizeof(out_l), &ol,
        out_r, sizeof(out_r), &or_) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(ol == GUARD_LEN && or_ == GUARD_LEN);
    TASK_CHECK(guard_untouched(out_l, sizeof(out_l)));
    TASK_CHECK(guard_untouched(out_r, sizeof(out_r)));

    /* A valid mono frame as the other merge input. */
    struct sbc_frame mono_cfg = {
        false, SBC_FREQ_44K1, SBC_MODE_MONO,
        SBC_BAM_LOUDNESS, 8, 4, 35
    };
    uint8_t mono[TEST_BUF_SIZE], dual_out[TEST_BUF_SIZE];
    unsigned mono_sz = 0, dual_out_sz = GUARD_LEN;
    sbc_reset(&enc);
    TASK_CHECK(make_mono_frame(&enc, &mono_cfg, 0, 0, mono, &mono_sz) == 0);

    paint_guard(dual_out, sizeof(dual_out));
    TASK_CHECK(sbc_merge_frame(stereo, sbc_get_frame_size(&stereo_cfg),
        mono, mono_sz, dual_out, sizeof(dual_out),
        &dual_out_sz) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(dual_out_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(dual_out, sizeof(dual_out)));

    TASK_CHECK(sbc_merge_frame(msbc, SBC_MSBC_SIZE,
        mono, mono_sz, dual_out, sizeof(dual_out),
        &dual_out_sz) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(dual_out_sz == GUARD_LEN);
    TASK_CHECK(guard_untouched(dual_out, sizeof(dual_out)));
    return 0;
}

/**
 * Merge requires identical sampling frequency, block count, sub-band count,
 * allocation method and bitpool. Every mismatch gives a recognizable error
 * and leaves the output untouched.
 */
static int case_compat_merge_mismatch(void)
{
    struct sbc_frame base = {
        false, SBC_FREQ_44K1, SBC_MODE_MONO,
        SBC_BAM_LOUDNESS, 8, 4, 35
    };

    struct sbc_frame variants[5];
    variants[0] = base; variants[0].freq = SBC_FREQ_48K;
    variants[1] = base; variants[1].nblocks = 12;
    variants[2] = base; variants[2].nsubbands = 8;
    variants[3] = base; variants[3].bam = SBC_BAM_SNR;
    variants[4] = base; variants[4].bitpool = 33;

    sbc_t enc;
    uint8_t ref[TEST_BUF_SIZE];
    unsigned ref_sz = 0;
    sbc_reset(&enc);
    TASK_CHECK(make_mono_frame(&enc, &base, 0, 0, ref, &ref_sz) == 0);

    for (int v = 0; v < 5; v++) {
        uint8_t other[TEST_BUF_SIZE], out[TEST_BUF_SIZE];
        unsigned other_sz = 0, out_sz = GUARD_LEN;

        sbc_reset(&enc);
        TASK_CHECK(make_mono_frame(&enc, &variants[v], 0, 1,
            other, &other_sz) == 0);

        paint_guard(out, sizeof(out));
        TASK_CHECK(sbc_merge_frame(ref, ref_sz, other, other_sz,
            out, sizeof(out), &out_sz) == SBC_REPACK_ERR_MISMATCH);
        TASK_CHECK(out_sz == GUARD_LEN);
        TASK_CHECK(guard_untouched(out, sizeof(out)));
    }
    return 0;
}

/**
 * The regular encode/decode/probe/frame-size interfaces keep working, and
 * repacked frames are fully readable through the public API.
 */
static int case_compat_public_api(void)
{
    struct sbc_frame mono_cfg = {
        false, SBC_FREQ_32K, SBC_MODE_MONO,
        SBC_BAM_SNR, 12, 8, 55
    };
    struct sbc_frame dual_cfg = {
        false, SBC_FREQ_32K, SBC_MODE_DUAL_CHANNEL,
        SBC_BAM_SNR, 12, 8, 55
    };

    TASK_CHECK(sbc_get_frame_size(&mono_cfg) > SBC_HEADER_SIZE);
    TASK_CHECK(sbc_get_frame_size(&dual_cfg) > sbc_get_frame_size(&mono_cfg));
    TASK_CHECK(sbc_get_frame_bitrate(&dual_cfg) > 0);
    TASK_CHECK(sbc_get_freq_hz(SBC_FREQ_32K) == 32000);

    sbc_t enc, dec;
    sbc_reset(&enc);
    sbc_reset(&dec);

    int16_t pcm[SBC_MAX_SAMPLES], got[SBC_MAX_SAMPLES];
    for (unsigned i = 0; i < SBC_MAX_SAMPLES; i++)
        pcm[i] = gen_left(i + 40);

    uint8_t mono[TEST_BUF_SIZE];
    unsigned mono_sz = sbc_get_frame_size(&mono_cfg);
    TASK_CHECK(sbc_encode(&enc, pcm, 1, NULL, 0, &mono_cfg,
        mono, mono_sz) == 0);

    struct sbc_frame probed;
    TASK_CHECK(sbc_probe(mono, &probed) == 0);
    TASK_CHECK(probed.mode == SBC_MODE_MONO);
    TASK_CHECK(sbc_decode(&dec, mono, mono_sz, &probed,
        got, 1, NULL, 0) == 0);

    long long energy = 0;
    for (unsigned i = 0; i < SBC_MAX_SAMPLES; i++)
        energy += (long long)got[i] * got[i];
    TASK_CHECK(energy > 0);

    /* Two public-API mono frames merge into a public-API dual frame. */
    struct sbc_frame mono_src = dual_cfg;
    mono_src.mode = SBC_MODE_MONO;

    uint8_t mono2[TEST_BUF_SIZE], dual[TEST_BUF_SIZE];
    unsigned mono2_sz = 0, dual_sz = 0;
    sbc_reset(&enc);
    TASK_CHECK(make_mono_frame(&enc, &mono_src, 0, 0, mono, &mono_sz) == 0);
    TASK_CHECK(make_mono_frame(&enc, &mono_src, 0, 1, mono2, &mono2_sz) == 0);

    TASK_CHECK(sbc_merge_frame(mono, mono_sz, mono2, mono2_sz,
        dual, sizeof(dual), &dual_sz) == SBC_REPACK_OK);

    TASK_CHECK(sbc_probe(dual, &probed) == 0);
    TASK_CHECK(probed.mode == SBC_MODE_DUAL_CHANNEL);
    TASK_CHECK(dual_sz == sbc_get_frame_size(&probed));

    int16_t dl[SBC_MAX_SAMPLES], dr[SBC_MAX_SAMPLES];
    sbc_reset(&dec);
    TASK_CHECK(sbc_decode(&dec, dual, dual_sz, &probed,
        dl, 1, dr, 1) == 0);

    /* And it splits back through the public probe/decode as well. */
    uint8_t back_l[TEST_BUF_SIZE], back_r[TEST_BUF_SIZE];
    unsigned bl_sz = 0, br_sz = 0;
    TASK_CHECK(sbc_split_frame(dual, dual_sz,
        back_l, sizeof(back_l), &bl_sz,
        back_r, sizeof(back_r), &br_sz) == SBC_REPACK_OK);

    struct sbc_frame fl, fr;
    TASK_CHECK(sbc_probe(back_l, &fl) == 0);
    TASK_CHECK(sbc_probe(back_r, &fr) == 0);
    TASK_CHECK(fl.mode == SBC_MODE_MONO && fr.mode == SBC_MODE_MONO);

    int16_t sl[SBC_MAX_SAMPLES], sr[SBC_MAX_SAMPLES];
    /* Independent contexts : mono decoding always drives dstates[0], so
     * sharing one context would leak the left track's synthesis state into
     * the right track. */
    sbc_t dec_l, dec_r;
    sbc_reset(&dec_l);
    sbc_reset(&dec_r);
    TASK_CHECK(sbc_decode(&dec_l, back_l, bl_sz, &fl,
        sl, 1, NULL, 0) == 0);
    TASK_CHECK(sbc_decode(&dec_r, back_r, br_sz, &fr,
        sr, 1, NULL, 0) == 0);

    unsigned ns = (unsigned)dual_cfg.nblocks * dual_cfg.nsubbands;
    for (unsigned i = 0; i < ns; i++) {
        TASK_CHECK(sl[i] == dl[i]);
        TASK_CHECK(sr[i] == dr[i]);
    }
    return 0;
}


/* ----------------------------------------------------------------------------
 *  Registration
 * ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "repack",        "roundtrip_matrix",      case_repack_roundtrip },
    { "repack",        "zero_width_bands",      case_repack_zero_width_bands },
    { "boundaries",    "bitpool_over_limit",    case_boundary_bitpool_over_mono_limit },
    { "boundaries",    "mono_fit_bitpool",      case_boundary_mono_fit_bitpool },
    { "boundaries",    "capacity",              case_boundary_capacity },
    { "boundaries",    "invalid_input",         case_boundary_invalid_input },
    { "compatibility", "unsupported_modes",     case_compat_unsupported_modes },
    { "compatibility", "merge_mismatch",        case_compat_merge_mismatch },
    { "compatibility", "public_api",            case_compat_public_api },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
