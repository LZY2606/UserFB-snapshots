/*
 * Independent adaptive-stage contract for libfreeaptx (aptX and aptX HD).
 *
 * This file is built together with task_support/main.c by task_support/build.sh.
 * It includes freeaptx.c as source so the static codec stages are observable in
 * the test translation unit, but it does not define main() and it does not alter
 * the library sources at all: the normal build keeps exactly the same callbacks,
 * state and allocations.  The reference model shares only the numeric format
 * constant tables (quantization intervals, dither factors, factor-select offsets
 * and the quantization-factor table).
 *
 * Every expected value is produced by the reference model below from state it
 * maintains itself.  It never calls a production rounding, clipping, dither,
 * inverse-quantization or prediction helper to obtain an expectation; the
 * production helpers are only the sink whose values are compared field by
 * field.  The reference state is advanced solely from inputs (quantized
 * samples, dither values and codec bytes), never copied out of the production
 * structures.
 *
 * Arithmetic vocabulary of the reference:
 *   - floor division by 2^n, written as a quotient plus a non-negative
 *     remainder (C's / truncates toward zero, so the quotient is corrected by
 *     one when the remainder is non-zero and the dividend is negative);
 *   - a plain floor right shift where the codec uses one;
 *   - a rounded shift (the rshiftN behaviour) rebuilt from the floor
 *     quotient/remainder and the two's-complement low bits of the operand: a
 *     carry-in when the dropped remainder reaches one half, and minus one when
 *     the remainder is exactly one half and the low bit is zero;
 *   - explicit two's-complement truncation to 32 bits, and 24-bit saturation
 *     applied separately after each shift.
 *
 * Groups:
 *   dither     independent prior codeword sequence -> 32-bit history, the four
 *              subband perturbations, parity, and an explicit packing/unpacking
 *              field plan including the highest-subband low bit that is
 *              recovered through parity.
 *   predictor  an independently maintained reconstructed-difference history in
 *              ordinary order -> inverse-quantized value, factor_select, the
 *              quantization factor handed to the next beat, both pole weights,
 *              the zero weights, the reconstructed sample and the prediction.
 *   stream     public aptx_encode/aptx_decode over sustained stereo 24-bit
 *              audio, compared beat by beat with a model driven only by the
 *              literally produced codewords.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "freeaptx.c"

#define RB      24      /* slots in each reference reconstructed-difference ring */
#define NBSUB   4
#define NBCHAN  2

/* ------------------------------------------------------------------------- */
/* Independent integer arithmetic and small helpers                          */
/* ------------------------------------------------------------------------- */

static int64_t ref_floor_div_pow2(int64_t value, unsigned shift)
{
    int64_t divisor = (int64_t)1 << shift;
    int64_t quotient = value / divisor;
    int64_t remainder = value % divisor;

    if (remainder != 0 && value < 0)
        quotient--;                 /* C division truncated toward zero */
    return quotient;
}

static int64_t ref_rshift64(int64_t value, unsigned shift)
{
    int64_t divisor = (int64_t)1 << shift;
    int64_t quotient = ref_floor_div_pow2(value, shift);
    int64_t remainder = value - quotient * divisor;      /* 0 <= r < 2^shift */
    int64_t half = divisor >> 1;
    int64_t rounded = quotient + (remainder >= half ? 1 : 0);
    unsigned low_bit = (unsigned)(((uint64_t)value >> shift) & 1u);

    if (low_bit == 0 && remainder == half)
        rounded--;
    return rounded;
}

static int32_t ref_trunc32(int64_t value)
{
    uint64_t low = (uint64_t)value & 0xffffffffu;

    if (low >= 0x80000000u)
        return (int32_t)((int64_t)low - 0x100000000LL);
    return (int32_t)low;
}

static int32_t ref_clip24(int32_t value)
{
    if (value > 8388607)
        return 8388607;
    if (value < -8388608)
        return -8388608;
    return value;
}

static int32_t ref_rshift32(int32_t value, unsigned shift)
{
    return ref_trunc32(ref_rshift64((int64_t)value, shift));
}

static int32_t ref_rshift64_clip24(int64_t value, unsigned shift)
{
    return ref_clip24(ref_trunc32(ref_rshift64(value, shift)));
}

static int32_t ref_clip(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : (value > high ? high : value);
}

static int32_t ref_sign(int32_t value, int32_t reference)
{
    return (value > reference) - (value < reference);
}

static int32_t ref_sign_extend(int32_t value, unsigned bits)
{
    uint32_t shifted = (uint32_t)value << (32 - bits);

    return (int32_t)shifted >> (32 - bits);
}

/* Report the first differing field, naming the group, role, beat and subband.
 * A passing comparison still counts as an assertion so every group leaves a
 * non-zero check count. */
static void expect_i64(const char *group, const char *role, const char *field,
                       unsigned beat, int subband, int64_t actual, int64_t expected)
{
    char message[224];

    if (actual != expected) {
        snprintf(message, sizeof(message),
                 "%s first difference: %s %s beat=%u subband=%d actual=%lld expected=%lld",
                 group, role, field, beat, subband,
                 (long long)actual, (long long)expected);
        task_check(0, message, __FILE__, __LINE__);
    } else {
        task_check(1, "", __FILE__, __LINE__);
    }
}

/* ------------------------------------------------------------------------- */
/* Reference adaptive model                                                   */
/* ------------------------------------------------------------------------- */

struct ref_invert {
    int32_t quantization_factor;         /* used to reconstruct this beat */
    int32_t factor_select;
    int32_t reconstructed_difference;
    int32_t next_quantization_factor;    /* handed to the following beat */
};

struct ref_predictor {
    int32_t prev_sign[2];
    int32_t s_weight[2];
    int32_t d_weight[RB];
    int32_t history[RB];                 /* ordinary order; beat t in history[t % RB] */
    int64_t beats;
    int32_t previous_reconstructed_sample;
    int32_t predicted_difference;
    int32_t predicted_sample;
};

struct ref_channel {
    uint32_t codeword_history;
    int32_t dither[NBSUB];
    int32_t dither_parity;
    int32_t quantized_sample[NBSUB];
    struct ref_invert invert[NBSUB];
    struct ref_predictor prediction[NBSUB];
};

static const struct aptx_tables *ref_table(int hd, int subband)
{
    return &all_tables[hd][subband];
}

static void ref_channel_init(struct ref_channel *channel)
{
    int subband;

    memset(channel, 0, sizeof(*channel));
    for (subband = 0; subband < NBSUB; subband++)
        channel->prediction[subband].prev_sign[0] =
        channel->prediction[subband].prev_sign[1] = 1;
}

/* Explicit field plan, one entry per format and subband.
 *   aptX:    LF 7, MLF 4, MHF 2, HF 3 bits, HF[0] carries parity;
 *   aptX HD: LF 9, MLF 6, MHF 4, HF 5 bits, HF[0] carries parity.
 * The HF field keeps only its even part in the bytes; its low bit is the
 * parity feedback, so it is recovered from the quantized parity instead of
 * being read from the stream. */
static const int ref_width[2][NBSUB] = {
    { 7, 4, 2, 3 },
    { 9, 6, 4, 5 },
};
static const int ref_bitpos[2][NBSUB] = {
    { 0, 7, 11, 13 },
    { 0, 9, 15, 19 },
};

static int ref_channel_parity(const struct ref_channel *channel)
{
    int32_t parity = channel->dither_parity;
    int subband;

    for (subband = 0; subband < NBSUB; subband++)
        parity ^= channel->quantized_sample[subband];
    return parity & 1;
}

/* 32-bit codeword history and dither generation.  The fold is identical for
 * both formats: it takes the low bits of the first three subbands. */
static void ref_generate_dither(struct ref_channel *channel)
{
    uint32_t codeword = (uint32_t)((channel->quantized_sample[0] & 3)
                       | ((channel->quantized_sample[1] & 2) << 1)
                       | ((channel->quantized_sample[2] & 1) << 3));
    int32_t history;
    int32_t scaled;
    int64_t product;
    int32_t d;
    int subband;

    /* fold the current codeword into the history, then derive the dither from
     * the freshly folded 32-bit word */
    channel->codeword_history = (uint32_t)((codeword << 8) + (channel->codeword_history << 4));
    history = (int32_t)channel->codeword_history;
    scaled = (int32_t)ref_floor_div_pow2((int64_t)history, 7);
    product = (int64_t)5184443 * (int64_t)scaled;

    d = ref_trunc32(product * 4 + (int64_t)ref_floor_div_pow2(product, 22));
    for (subband = 0; subband < NBSUB; subband++)
        channel->dither[subband] = (int32_t)((uint32_t)d << (23 - 5 * subband));
    channel->dither_parity = (d >> 25) & 1;
}

static void ref_unpack_into(struct ref_channel *channel, uint32_t codeword, int hd)
{
    int subband;

    for (subband = 0; subband < NBSUB; subband++)
        channel->quantized_sample[subband] =
            ref_sign_extend((int32_t)(codeword >> ref_bitpos[hd][subband]),
                            (unsigned)ref_width[hd][subband]);
    channel->quantized_sample[3] =
        (channel->quantized_sample[3] & ~1) | ref_channel_parity(channel);
}

/* Pack with the same explicit plan, for the check-time direction only. */
static uint32_t ref_pack(const struct ref_channel *channel, int hd)
{
    int32_t parity = ref_channel_parity(channel);
    uint32_t packed = 0;
    int subband;

    for (subband = 0; subband < NBSUB; subband++) {
        uint32_t mask = (uint32_t)((1u << ref_width[hd][subband]) - 1);
        uint32_t field = (uint32_t)channel->quantized_sample[subband] & mask;

        if (subband == 3)
            field = ((field & (mask & ~1u)) | (uint32_t)parity) & mask;
        packed |= field << ref_bitpos[hd][subband];
    }
    return packed;
}

/* One inverse-quantization beat: the current quantization factor reconstructs
 * this difference; the factor-select and factor updates are the state left for
 * the next beat. */
static void ref_invert_quantize(struct ref_invert *invert, int32_t quantized_sample,
                                int32_t dither, int hd, int subband)
{
    const struct aptx_tables *table = ref_table(hd, subband);
    int32_t abs_index = (quantized_sample < 0 ? -quantized_sample : quantized_sample + 1);
    int64_t half_interval = table->quantize_intervals[abs_index] / 2;
    int64_t half;
    int32_t factor_select;
    int32_t updated_select;
    int shift;

    if (quantized_sample < 0)
        half_interval = -half_interval;
    half = ref_rshift64_clip24(half_interval * ((int64_t)1 << 32)
                               + (int64_t)dither
                                 * (int64_t)table->invert_quantize_dither_factors[abs_index],
                               32);
    invert->reconstructed_difference = ref_trunc32(
        ref_floor_div_pow2((int64_t)invert->quantization_factor * half, 19));

    factor_select = 32620 * invert->factor_select
                  + (int32_t)table->quantize_factor_select_offset[abs_index] * (1 << 15);
    updated_select = ref_clip(ref_rshift32(factor_select, 15), 0, table->factor_max);
    invert->factor_select = updated_select;

    factor_select = (updated_select & 0xFF) >> 3;
    shift = (table->factor_max - updated_select) >> 8;
    invert->next_quantization_factor = (quantization_factors[factor_select] << 11) >> shift;
}

/* One prediction beat.  The reconstructed difference produced by the current
 * inverse-quantization beat drives the update; the quantization-factor update
 * is only visible to the next beat (the caller advances it after this call),
 * mirroring the encoder ordering. */
static void ref_predict(struct ref_predictor *prediction, int32_t reconstructed_difference,
                        int order)
{
    int32_t reconstructed_sample, predictor, srd0, srd;
    int32_t sign;
    int32_t same_sign[2], weight[2], sw1, range;
    int64_t predicted_difference = 0;
    int i;

    sign = ref_sign(reconstructed_difference, -prediction->predicted_difference);
    same_sign[0] = sign * prediction->prev_sign[0];
    same_sign[1] = sign * prediction->prev_sign[1];
    prediction->prev_sign[0] = prediction->prev_sign[1];
    prediction->prev_sign[1] = sign | 1;

    range = 0x100000;
    sw1 = ref_rshift32(-same_sign[1] * prediction->s_weight[1], 1);
    sw1 = (ref_clip(sw1, -range, range) & ~0xF) * 16;

    range = 0x300000;
    weight[0] = 254 * prediction->s_weight[0] + 0x800000 * same_sign[0] + sw1;
    prediction->s_weight[0] = ref_clip(ref_rshift32(weight[0], 8), -range, range);

    range = 0x3C0000 - prediction->s_weight[0];
    weight[1] = 255 * prediction->s_weight[1] + 0xC00000 * same_sign[1];
    prediction->s_weight[1] = ref_clip(ref_rshift32(weight[1], 8), -range, range);

    reconstructed_sample = ref_clip24(reconstructed_difference + prediction->predicted_sample);
    predictor = ref_clip24((int32_t)ref_floor_div_pow2(
        (int64_t)prediction->s_weight[0] * (int64_t)prediction->previous_reconstructed_sample
        + (int64_t)prediction->s_weight[1] * (int64_t)reconstructed_sample, 22));
    prediction->previous_reconstructed_sample = reconstructed_sample;

    /* Reads happen before the new difference is stored.  The slot this beat
     * overwrites still holds the value from one ring period ago while the
     * current value is supplied directly; the formula is written out per tap so
     * no circular position is copied from the library. */
    srd0 = ref_sign(reconstructed_difference, 0) * ((int32_t)1 << 23);
    for (i = 0; i < order; i++) {
        int64_t prior_slot = prediction->beats - (i + 1);
        int64_t carry_slot = prediction->beats - i;
        int32_t previous_difference =
            prior_slot >= 0 ? prediction->history[(size_t)(prior_slot % RB)] : 0;
        int32_t current_difference =
            carry_slot == prediction->beats ? reconstructed_difference
            : (carry_slot >= 0 ? prediction->history[(size_t)(carry_slot % RB)] : 0);

        srd = (previous_difference >> 31) | 1;
        prediction->d_weight[i] -= ref_rshift32(prediction->d_weight[i] - srd * srd0, 8);
        predicted_difference += (int64_t)current_difference * (int64_t)prediction->d_weight[i];
    }
    prediction->history[(size_t)(prediction->beats % RB)] = reconstructed_difference;
    prediction->beats++;

    prediction->predicted_difference = ref_clip24(
        (int32_t)ref_floor_div_pow2(predicted_difference, 22));
    prediction->predicted_sample = ref_clip24(predictor + prediction->predicted_difference);
}

/* One full adaptive beat of a channel driven by a parsed codeword. */
static void ref_channel_beat(struct ref_channel *channel, uint32_t codeword, int hd)
{
    int subband;

    ref_generate_dither(channel);
    ref_unpack_into(channel, codeword, hd);
    for (subband = 0; subband < NBSUB; subband++) {
        ref_invert_quantize(&channel->invert[subband],
                            channel->quantized_sample[subband],
                            channel->dither[subband], hd, subband);
        channel->invert[subband].quantization_factor =
            channel->invert[subband].next_quantization_factor;
        ref_predict(&channel->prediction[subband],
                    channel->invert[subband].reconstructed_difference,
                    ref_table(hd, subband)->prediction_order);
    }
}

static uint32_t ref_raw_codeword(const unsigned char *bytes, int hd)
{
    if (hd)
        return ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | (uint32_t)bytes[2];
    return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/* ------------------------------------------------------------------------- */
/* Dither group                                                              */
/* ------------------------------------------------------------------------- */

/* Choose a prior-code sequence that is legal for the format: each subband
 * field fits its signed width, and the HF field's low bit is the parity
 * feedback, so it is set from the independently computed parity.  Negative,
 * zero and positive fields all occur. */
static void dither_sequence_field(struct ref_channel *reference, uint64_t *state, int hd,
                                  int subband, unsigned beat)
{
    int width = ref_width[hd][subband];
    int32_t span = (int32_t)(1u << (width - 1));

    *state = *state * 6364136223846793005ULL + 1442695040888963407ULL;
    reference->quantized_sample[subband] =
        (int32_t)((*state >> 40) % (uint64_t)(2 * span)) - span;
    if (beat % 5 == 0)
        reference->quantized_sample[subband] = 0;
    else if ((beat & 1) && (subband & 1))
        reference->quantized_sample[subband] = -reference->quantized_sample[subband] / 2;
}

/* One long prior sequence feeding both the independent history/perturbation
 * model and the production dither stage. */
static void dither_histories(int hd, uint32_t seed, unsigned beats)
{
    struct aptx_channel channel;
    struct ref_channel reference;
    uint64_t state = seed;
    unsigned beat;
    int subband;

    memset(&channel, 0, sizeof(channel));
    ref_channel_init(&reference);

    for (beat = 0; beat < beats; beat++) {
        for (subband = 0; subband < NBSUB; subband++)
            dither_sequence_field(&reference, &state, hd, subband, beat);

        /* Seed the production channel with exactly the independent prior
         * state (samples and the history carried into this beat), then let
         * both sides fold this beat's code and compare the unfolded results. */
        for (subband = 0; subband < NBSUB; subband++)
            channel.quantize[subband].quantized_sample = reference.quantized_sample[subband];
        channel.codeword_history = (int32_t)reference.codeword_history;
        channel.dither_parity = reference.dither_parity;

        ref_generate_dither(&reference);
        aptx_generate_dither(&channel);

        expect_i64("dither", "history", "codeword history", beat, -1,
                   channel.codeword_history, (int32_t)reference.codeword_history);
        expect_i64("dither", "history", "dither parity", beat, -1,
                   channel.dither_parity, reference.dither_parity);
        for (subband = 0; subband < NBSUB; subband++)
            expect_i64("dither", "subband", "perturbation", beat, subband,
                       channel.dither[subband], reference.dither[subband]);
    }
}

/* Packing and unpacking follow one explicit field plan: the reference packs an
 * independently built code, production unpacks the same bytes, and both must
 * agree on every subband field, including the HF low bit that travels through
 * the parity feedback rather than through the stream. */
static void dither_codeword_plan(int hd, uint32_t seed, unsigned beats)
{
    struct ref_channel reference;
    struct aptx_channel channel;
    uint64_t state = seed;
    unsigned beat;
    int subband;

    ref_channel_init(&reference);
    for (beat = 0; beat < beats; beat++) {
        int32_t low_bit_carrier;

        for (subband = 0; subband < NBSUB; subband++)
            dither_sequence_field(&reference, &state, hd, subband, beat);
        ref_generate_dither(&reference);

        /* make the code legal: the HF low bit equals the parity feedback */
        low_bit_carrier = reference.dither_parity
                        ^ (reference.quantized_sample[0] & 1)
                        ^ (reference.quantized_sample[1] & 1)
                        ^ (reference.quantized_sample[2] & 1);
        reference.quantized_sample[3] =
            (reference.quantized_sample[3] & ~1) | (low_bit_carrier & 1);

        {
            uint32_t codeword = ref_pack(&reference, hd);

            memset(&channel, 0, sizeof(channel));
            channel.dither_parity = reference.dither_parity;
            if (hd)
                aptxhd_unpack_codeword(&channel, codeword);
            else
                aptx_unpack_codeword(&channel, (uint16_t)codeword);

            for (subband = 0; subband < NBSUB; subband++) {
                expect_i64("dither", "plan", "production unpack field", beat, subband,
                           channel.quantize[subband].quantized_sample,
                           reference.quantized_sample[subband]);
                /* the HF field keeps its low bit only through parity, which is
                 * a property of a legal code and not of the byte layout */
                if (subband == 3)
                    expect_i64("dither", "plan", "HF field even part carried in bytes", beat, subband,
                               (channel.quantize[subband].quantized_sample & ~1),
                               (reference.quantized_sample[subband] & ~1));
            }
            /* the plan is total: repacking the unpacked code reproduces it */
            if (hd)
                expect_i64("dither", "plan", "HD repack", beat, -1,
                           aptxhd_pack_codeword(&channel), codeword);
            else
                expect_i64("dither", "plan", "aptX repack", beat, -1,
                           aptx_pack_codeword(&channel), codeword);
        }
    }
}

static void dither_wrap_and_sync(void)
{
    struct aptx_channel channel;
    struct ref_channel reference;
    int subband;
    unsigned beat;

    /* 32-bit history wrap: seed both at a value with the top bits set so the
     * next fold carries past bit 31 in both representations. */
    memset(&channel, 0, sizeof(channel));
    ref_channel_init(&reference);
    channel.codeword_history = (int32_t)0xf0000000u;
    reference.codeword_history = 0xf0000000u;
    for (subband = 0; subband < NBSUB; subband++) {
        channel.quantize[subband].quantized_sample = (int32_t)(0x9000000u + (uint32_t)subband);
        reference.quantized_sample[subband] = channel.quantize[subband].quantized_sample;
    }
    aptx_generate_dither(&channel);
    ref_generate_dither(&reference);
    expect_i64("dither", "wrap", "wrapped codeword history", 0, -1,
               channel.codeword_history, (int32_t)reference.codeword_history);
    expect_i64("dither", "wrap", "wrapped parity", 0, -1,
               channel.dither_parity, reference.dither_parity);

    /* Eight-beat sync: with an even quantized parity and dither parity 0 the
     * check forces a 1 exactly on the eighth beat, and sync_idx wraps at 8. */
    {
        struct aptx_channel channels[NBCHAN];
        uint8_t sync = 0;

        memset(channels, 0, sizeof(channels));
        for (beat = 0; beat < 24; beat++) {
            int32_t parity;
            int expect_one = ((beat % 8) == 7);

            for (subband = 0; subband < NBSUB; subband++)
                channels[0].quantize[subband].quantized_sample = 0;
            expect_i64("dither", "sync", "forced parity cadence", beat, -1,
                       aptx_check_parity(channels, &sync) & 1, expect_one);
            expect_i64("dither", "sync", "sync index wraps", beat, -1,
                       sync, (int32_t)((beat + 1) & 7));
            (void)parity;
        }
    }

    /* Independent left and right histories with different codewords. */
    {
        struct aptx_channel channels[NBCHAN];
        struct ref_channel reference[NBCHAN];

        memset(channels, 0, sizeof(channels));
        ref_channel_init(&reference[0]);
        ref_channel_init(&reference[1]);
        for (subband = 0; subband < NBSUB; subband++) {
            /* distinct low bits so the folded histories cannot coincide */
            channels[0].quantize[subband].quantized_sample = subband & 1;
            channels[1].quantize[subband].quantized_sample = (subband & 1) ? 0 : 2;
            reference[0].quantized_sample[subband] = channels[0].quantize[subband].quantized_sample;
            reference[1].quantized_sample[subband] = channels[1].quantize[subband].quantized_sample;
        }
        aptx_generate_dither(&channels[0]);
        aptx_generate_dither(&channels[1]);
        ref_generate_dither(&reference[0]);
        ref_generate_dither(&reference[1]);
        expect_i64("dither", "split", "left and right histories stay separate", 0, -1,
                   channels[0].codeword_history != channels[1].codeword_history, 1);
        for (subband = 0; subband < NBSUB; subband++) {
            expect_i64("dither", "split", "left perturbation", 0, subband,
                       channels[0].dither[subband], reference[0].dither[subband]);
            expect_i64("dither", "split", "right perturbation", 0, subband,
                       channels[1].dither[subband], reference[1].dither[subband]);
        }
    }
}

static void dither_group(void)
{
    static const uint32_t seeds[] = { 0x00000001u, 0x7fffffffu, 0xdeadbeefu, 0x12345678u };
    unsigned i;

    for (i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++) {
        dither_histories(0, seeds[i], 96);
        dither_histories(1, seeds[i], 96);
        dither_codeword_plan(0, seeds[i], 96);
        dither_codeword_plan(1, seeds[i], 96);
    }
    dither_wrap_and_sync();
}

/* ------------------------------------------------------------------------- */
/* Predictor group                                                           */
/* ------------------------------------------------------------------------- */

static void predictor_run(int hd, int subband, uint32_t seed, int mode, unsigned beats)
{
    struct aptx_channel channel;
    struct ref_channel reference;
    struct ref_invert *invert;
    struct ref_predictor *prediction;
    struct aptx_quantize *quantize;
    struct aptx_invert_quantize *projected_invert;
    struct aptx_prediction *projected_prediction;
    const struct aptx_tables *table = ref_table(hd, subband);
    uint64_t state = seed;
    int max_quantized = table->tables_size - 2;
    unsigned beat;
    int tap;

    memset(&channel, 0, sizeof(channel));
    ref_channel_init(&reference);
    invert = &reference.invert[subband];
    prediction = &reference.prediction[subband];
    quantize = &channel.quantize[subband];
    projected_invert = &channel.invert_quantize[subband];
    projected_prediction = &channel.prediction[subband];
    /* the documented reset state of every subband predictor */
    projected_prediction->prev_sign[0] = projected_prediction->prev_sign[1] = 1;

    for (beat = 0; beat < beats; beat++) {
        int32_t sample;
        int32_t dither;

        state = state * 6364136223846793005ULL + 1442695040888963407ULL;

        switch (mode) {
        case 0:                                  /* positive/negative alternation */
            sample = (int32_t)((state >> 36) % (uint64_t)(max_quantized + 1));
            sample = (beat & 1) ? -(sample + 1) : (sample + 1);
            break;
        case 1:                                  /* steady small, then a jump */
            if (beat < beats / 2)
                sample = (int32_t)((state >> 44) % 3) - 1;
            else
                sample = (int32_t)((state >> 36) % (uint64_t)max_quantized) - max_quantized / 2;
            break;
        case 2:                                  /* near the quantization limits */
            sample = (beat & 1) ? max_quantized : -max_quantized;
            break;
        case 3:                                  /* include exact zeros */
            sample = (beat % 9 == 0) ? 0
                   : (int32_t)((state >> 36) % (uint64_t)(max_quantized + 1)) - max_quantized / 2;
            break;
        default:                                 /* long full-range sequence */
            sample = (int32_t)((state >> 36) % (uint64_t)(2 * max_quantized + 1)) - max_quantized;
            break;
        }

        dither = (int32_t)((state >> 18) % 16777217u) - 8388608;
        if (mode == 2)
            dither = (beat & 1) ? 8388608 : -8388608;

        quantize->quantized_sample = sample;
        aptx_process_subband(projected_invert, projected_prediction, sample, dither, table);

        ref_invert_quantize(invert, sample, dither, hd, subband);
        ref_predict(prediction, invert->reconstructed_difference, table->prediction_order);

        /* Every stage is checked separately so a wrong shift, clamp or dot
         * product cannot cancel another error. */
        expect_i64("predictor", "inverse", "reconstructed difference", beat, subband,
                   projected_invert->reconstructed_difference, invert->reconstructed_difference);
        expect_i64("predictor", "inverse", "factor_select", beat, subband,
                   projected_invert->factor_select, invert->factor_select);
        expect_i64("predictor", "inverse", "next quantization factor", beat, subband,
                   projected_invert->quantization_factor, invert->next_quantization_factor);
        expect_i64("predictor", "prediction", "first pole weight", beat, subband,
                   projected_prediction->s_weight[0], prediction->s_weight[0]);
        expect_i64("predictor", "prediction", "second pole weight", beat, subband,
                   projected_prediction->s_weight[1], prediction->s_weight[1]);
        for (tap = 0; tap < table->prediction_order; tap++)
            expect_i64("predictor", "prediction", "zero weight per tap", beat, tap,
                       projected_prediction->d_weight[tap], prediction->d_weight[tap]);
        expect_i64("predictor", "prediction", "reconstructed sample", beat, subband,
                   projected_prediction->previous_reconstructed_sample,
                   prediction->previous_reconstructed_sample);
        expect_i64("predictor", "prediction", "predicted difference", beat, subband,
                   projected_prediction->predicted_difference, prediction->predicted_difference);
        expect_i64("predictor", "prediction", "predicted sample", beat, subband,
                   projected_prediction->predicted_sample, prediction->predicted_sample);

        /* The factor handed to the next beat becomes the current factor only
         * after the prediction beat, exactly as the model states. */
        invert->quantization_factor = invert->next_quantization_factor;
    }
}

static void predictor_group(void)
{
    static const uint32_t seeds[] = { 0x00000001u, 0x7fff0000u, 0x0000c0deu, 0x55aa55aau };
    unsigned i;

    for (i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++) {
        int hd, subband, mode;

        for (hd = 0; hd < 2; hd++)
            for (subband = 0; subband < NBSUB; subband++)
                for (mode = 0; mode < 5; mode++)
                    predictor_run(hd, subband,
                                  seeds[i] ^ (uint32_t)(hd * 0x10203u + subband * 0x405u
                                                        + mode * 0x11u),
                                  mode, 160);
    }
}

/* ------------------------------------------------------------------------- */
/* Stream group                                                              */
/* ------------------------------------------------------------------------- */

static void stream_fill_group(unsigned char *pcm, uint64_t *state, unsigned group)
{
    int sample, channel;

    for (sample = 0; sample < 4; sample++) {
        for (channel = 0; channel < NBCHAN; channel++) {
            int32_t value;
            size_t offset = (size_t)((sample * 2 + channel) * 3);

            *state = *state * 6364136223846793005ULL + 1442695040888963407ULL;
            value = (int32_t)((*state >> 34) % 3000001u) - 1500000;
            if ((group % 17) == 5 && sample == 1)
                value = 8300000;                 /* near positive saturation */
            else if ((group % 23) == 11 && sample == 2)
                value = -8380000;                /* near negative saturation */
            else if ((group % 13) == 2)
                value = -value / 2;              /* alternate direction */
            pcm[offset + 0] = (unsigned char)((uint32_t)value & 0xFF);
            pcm[offset + 1] = (unsigned char)(((uint32_t)value >> 8) & 0xFF);
            pcm[offset + 2] = (unsigned char)(((uint32_t)value >> 16) & 0xFF);
        }
    }
}

/* Compare one production channel to the reference model.  role is "decode" or
 * "encode"; the reference is not touched here. */
static void stream_compare(const char *role, unsigned beat, const struct aptx_channel *actual,
                           const struct ref_channel *reference, int hd)
{
    int subband, order, tap;

    expect_i64("stream", role, "codeword history", beat, -1,
               actual->codeword_history, (int32_t)reference->codeword_history);
    expect_i64("stream", role, "dither parity", beat, -1,
               actual->dither_parity, reference->dither_parity);
    for (subband = 0; subband < NBSUB; subband++) {
        expect_i64("stream", role, "dither", beat, subband,
                   actual->dither[subband], reference->dither[subband]);
        expect_i64("stream", role, "quantized sample", beat, subband,
                   actual->quantize[subband].quantized_sample,
                   reference->quantized_sample[subband]);
        expect_i64("stream", role, "reconstructed difference", beat, subband,
                   actual->invert_quantize[subband].reconstructed_difference,
                   reference->invert[subband].reconstructed_difference);
        expect_i64("stream", role, "factor_select", beat, subband,
                   actual->invert_quantize[subband].factor_select,
                   reference->invert[subband].factor_select);
        expect_i64("stream", role, "quantization factor", beat, subband,
                   actual->invert_quantize[subband].quantization_factor,
                   reference->invert[subband].quantization_factor);

        order = ref_table(hd, subband)->prediction_order;
        expect_i64("stream", role, "predicted difference", beat, subband,
                   actual->prediction[subband].predicted_difference,
                   reference->prediction[subband].predicted_difference);
        expect_i64("stream", role, "predicted sample", beat, subband,
                   actual->prediction[subband].predicted_sample,
                   reference->prediction[subband].predicted_sample);
        expect_i64("stream", role, "reconstructed sample", beat, subband,
                   actual->prediction[subband].previous_reconstructed_sample,
                   reference->prediction[subband].previous_reconstructed_sample);
        for (tap = 0; tap < order; tap++)
            expect_i64("stream", role, "zero weight", beat, subband,
                       actual->prediction[subband].d_weight[tap],
                       reference->prediction[subband].d_weight[tap]);
    }
}

static void stream_run(int hd, uint32_t seed, unsigned groups, const char *label)
{
    struct aptx_context *encoder = aptx_init(hd);
    struct aptx_context *decoder = aptx_init(hd);
    struct ref_channel model[NBCHAN];
    const size_t sample_size = hd ? 6 : 4;
    const size_t channel_bytes = hd ? 3 : 2;   /* bytes per channel codeword */
    unsigned char pcm[24];
    unsigned char bits[8];
    unsigned char output[32];
    uint64_t state = seed;
    unsigned beat;
    int channel;

    expect_i64("stream", label, "contexts initialize", 0, -1,
               encoder != NULL && decoder != NULL, 1);
    if (!encoder || !decoder) {
        aptx_finish(encoder);
        aptx_finish(decoder);
        return;
    }
    for (channel = 0; channel < NBCHAN; channel++)
        ref_channel_init(&model[channel]);

    for (beat = 0; beat < groups; beat++) {
        size_t consumed, written = 0, decoded, decoded_written = 0;

        stream_fill_group(pcm, &state, beat);
        consumed = aptx_encode(encoder, pcm, sizeof(pcm), bits, sizeof(bits), &written);
        expect_i64("stream", label, "encode consumed one group", beat, -1,
                   consumed, (int64_t)sizeof(pcm));
        expect_i64("stream", label, "encode wrote one codeword", beat, -1,
                   written, (int64_t)sample_size);

        /* The reference is parsed from the bytes that were actually produced;
         * nothing is re-encoded to obtain an expectation. */
        for (channel = 0; channel < NBCHAN; channel++)
            ref_channel_beat(&model[channel],
                             ref_raw_codeword(bits + (size_t)channel * channel_bytes, hd), hd);

        decoded = aptx_decode(decoder, bits, sample_size, output, sizeof(output),
                              &decoded_written);
        expect_i64("stream", label, "decode consumed one codeword", beat, -1,
                   decoded, (int64_t)sample_size);

        for (channel = 0; channel < NBCHAN; channel++) {
            stream_compare("decoder", beat, &decoder->channels[channel],
                           &model[channel], hd);
            stream_compare("encoder", beat, &encoder->channels[channel],
                           &model[channel], hd);

            /* The encoder and decoder adaptive states must agree: the decoder
             * rebuilds exactly the differences the encoder fed to its own
             * prediction filter.  Check every subband and every tracked field
             * so the equality is a contract, not a sampled spot check. */
            {
                const struct aptx_channel *enc = &encoder->channels[channel];
                const struct aptx_channel *dec = &decoder->channels[channel];
                int subband;

                for (subband = 0; subband < NBSUB; subband++) {
                    int tap;

                    expect_i64("stream", label, "encoder/decoder quantized sample", beat, subband,
                               enc->quantize[subband].quantized_sample,
                               dec->quantize[subband].quantized_sample);
                    expect_i64("stream", label, "encoder/decoder reconstructed difference", beat, subband,
                               enc->invert_quantize[subband].reconstructed_difference,
                               dec->invert_quantize[subband].reconstructed_difference);
                    expect_i64("stream", label, "encoder/decoder factor_select", beat, subband,
                               enc->invert_quantize[subband].factor_select,
                               dec->invert_quantize[subband].factor_select);
                    expect_i64("stream", label, "encoder/decoder quantization factor", beat, subband,
                               enc->invert_quantize[subband].quantization_factor,
                               dec->invert_quantize[subband].quantization_factor);
                    expect_i64("stream", label, "encoder/decoder predicted sample", beat, subband,
                               enc->prediction[subband].predicted_sample,
                               dec->prediction[subband].predicted_sample);
                    expect_i64("stream", label, "encoder/decoder predicted difference", beat, subband,
                               enc->prediction[subband].predicted_difference,
                               dec->prediction[subband].predicted_difference);
                    expect_i64("stream", label, "encoder/decoder reconstructed sample", beat, subband,
                               enc->prediction[subband].previous_reconstructed_sample,
                               dec->prediction[subband].previous_reconstructed_sample);
                    expect_i64("stream", label, "encoder/decoder pole weight one", beat, subband,
                               enc->prediction[subband].s_weight[0],
                               dec->prediction[subband].s_weight[0]);
                    expect_i64("stream", label, "encoder/decoder pole weight two", beat, subband,
                               enc->prediction[subband].s_weight[1],
                               dec->prediction[subband].s_weight[1]);
                    for (tap = 0; tap < ref_table(hd, subband)->prediction_order; tap++)
                        expect_i64("stream", label, "encoder/decoder zero weight", beat, subband,
                                   enc->prediction[subband].d_weight[tap],
                                   dec->prediction[subband].d_weight[tap]);
                }
            }
        }
    }

    expect_i64("stream", label, "leading latency drained", groups, -1,
               decoder->decode_skip_leading, 0);
    aptx_finish(encoder);
    aptx_finish(decoder);
}

/* Public API consumption, written counts, latency, finish continuation and
 * reuse after reset. */
static void stream_public_case(int hd)
{
    enum { GROUPS = 1000, TOTAL_BITS = 8192 };
    struct aptx_context *encoder = aptx_init(hd);
    struct aptx_context *decoder = aptx_init(hd);
    const size_t sample_size = hd ? 6 : 4;
    static unsigned char pcm[24 * GROUPS];
    static unsigned char bits[TOTAL_BITS];
    static unsigned char output[1 << 16];
    size_t i, state = 0x2545f491u;
    size_t encoded, finish_written, total_bits, decoded_written;
    int finished;

    expect_i64("stream", "public", "contexts initialize", hd, -1,
               encoder != NULL && decoder != NULL, 1);
    if (!encoder || !decoder)
        return;

    for (i = 0; i < sizeof(pcm); i++) {
        state = state * 1103515245u + 12345u;
        pcm[i] = (unsigned char)((state >> 16) & 0xFF);
    }
    /* keep the 24-bit samples inside the signed range */
    for (i = 2; i < sizeof(pcm); i += 3)
        pcm[i] = (unsigned char)(pcm[i] & 0x7f);

    {
        size_t consumed, written = 0;

        consumed = aptx_encode(encoder, pcm, sizeof(pcm), bits, TOTAL_BITS, &written);
        expect_i64("stream", "public", "encode consumed all groups", 0, -1,
                   consumed, (int64_t)sizeof(pcm));
        expect_i64("stream", "public", "encode written count", 0, -1,
                   written, (int64_t)GROUPS * (int64_t)sample_size);
        encoded = written;
    }

    finished = aptx_encode_finish(encoder, bits + encoded, TOTAL_BITS - encoded,
                                  &finish_written);
    expect_i64("stream", "public", "finish completes", 0, -1, finished, 1);
    /* latency 90 rounded to 92 samples = 23 four-sample groups */
    expect_i64("stream", "public", "finish writes the trailing groups", 0, -1,
               finish_written, (int64_t)23 * (int64_t)sample_size);
    expect_i64("stream", "public", "finish resets the remainder", 0, -1,
               encoder->encode_remaining, 23);
    total_bits = encoded + finish_written;

    {
        size_t consumed;

        consumed = aptx_decode(decoder, bits, total_bits, output, sizeof(output),
                               &decoded_written);
        expect_i64("stream", "public", "decode consumed all codewords", 0, -1,
                   consumed, (int64_t)total_bits);
        /* 1000 + 23 groups of four samples, minus 90 samples of latency, six
         * decoded bytes each. */
        expect_i64("stream", "public", "decoded sample count reflects latency", 0, -1,
                   decoded_written,
                   (int64_t)((GROUPS + 23) * 4 - 90) * 6);
        expect_i64("stream", "public", "decode drained the skip", 0, -1,
                   decoder->decode_skip_leading, 0);
    }

    /* A drained decoder consumes nothing more. */
    {
        size_t consumed, written = 1;

        consumed = aptx_decode(decoder, bits + total_bits, 0, output, sizeof(output),
                               &written);
        expect_i64("stream", "public", "drained decoder consumes nothing", 0, -1,
                   consumed, 0);
        expect_i64("stream", "public", "drained decoder writes nothing", 0, -1,
                   written, 0);
    }

    /* Short finish buffers: each call returns 0, writes a partial amount, and
     * a later call continues; the total equals the trailing groups. */
    {
        struct aptx_context *chunked = aptx_init(hd);
        unsigned char small[10];
        size_t written, total = 0;
        int returned, calls = 0;

        do {
            written = 0;
            returned = aptx_encode_finish(chunked, small, sizeof(small), &written);
            expect_i64("stream", "public", "partial finish never overflows", calls, -1,
                       written <= sizeof(small), 1);
            total += written;
            calls++;
        } while (returned == 0 && calls < 64);

        expect_i64("stream", "public", "continued finish completes", 0, -1, returned, 1);
        expect_i64("stream", "public", "continued finish totals", 0, -1,
                   total, (int64_t)23 * (int64_t)sample_size);
        expect_i64("stream", "public", "continued finish took more than one call", 0, -1,
                   calls > 1, 1);
        aptx_finish(chunked);
    }

    /* Reuse after reset: a reset context reproduces a fresh context's first
     * codeword for the same input. */
    {
        struct aptx_context *reused = aptx_init(hd);
        struct aptx_context *fresh = aptx_init(hd);
        unsigned char reset_output[8], fresh_output[8];
        size_t written_reset = 0, written_fresh = 0;

        aptx_encode(reused, pcm, 24, reset_output, sizeof(reset_output), &written_reset);
        aptx_reset(reused);
        aptx_encode(reused, pcm, 24, reset_output, sizeof(reset_output), &written_reset);
        aptx_encode(fresh, pcm, 24, fresh_output, sizeof(fresh_output), &written_fresh);

        expect_i64("stream", "public", "reset reproduces the first codeword", 0, -1,
                   written_reset == sample_size && written_fresh == sample_size
                   && memcmp(reset_output, fresh_output, sample_size) == 0, 1);
        aptx_finish(reused);
        aptx_finish(fresh);
    }

    aptx_finish(encoder);
    aptx_finish(decoder);
}

/* Two interleaved instances each keep their own model history. */
static void stream_interleaved_case(void)
{
    struct aptx_context *first = aptx_init(0);
    struct aptx_context *second = aptx_init(0);
    struct ref_channel model_first, model_second;
    unsigned char pcm[24];
    unsigned char bits_first[4], bits_second[4];
    uint64_t state_a = 11, state_b = 22;
    size_t written = 0;
    unsigned beat;
    int ever_diverged = 0;

    expect_i64("stream", "interleaved", "contexts initialize", 0, -1,
               first != NULL && second != NULL, 1);
    if (!first || !second)
        return;
    ref_channel_init(&model_first);
    ref_channel_init(&model_second);

    for (beat = 0; beat < 64; beat++) {
        stream_fill_group(pcm, &state_a, beat + 100);
        aptx_encode(first, pcm, sizeof(pcm), bits_first, sizeof(bits_first), &written);
        stream_fill_group(pcm, &state_b, beat + 200);
        aptx_encode(second, pcm, sizeof(pcm), bits_second, sizeof(bits_second), &written);

        ref_channel_beat(&model_first, ref_raw_codeword(bits_first, 0), 0);
        ref_channel_beat(&model_second, ref_raw_codeword(bits_second, 0), 0);

        expect_i64("stream", "interleaved", "first history follows its codewords", beat, -1,
                   first->channels[0].codeword_history, (int32_t)model_first.codeword_history);
        expect_i64("stream", "interleaved", "second history follows its codewords", beat, -1,
                   second->channels[0].codeword_history, (int32_t)model_second.codeword_history);
        if (first->channels[0].codeword_history != second->channels[0].codeword_history)
            ever_diverged = 1;
        expect_i64("stream", "interleaved", "first predicted sample", beat, -1,
                   first->channels[0].prediction[0].predicted_sample,
                   model_first.prediction[0].predicted_sample);
        expect_i64("stream", "interleaved", "second predicted sample", beat, -1,
                   second->channels[0].prediction[0].predicted_sample,
                   model_second.prediction[0].predicted_sample);
    }
    expect_i64("stream", "interleaved", "histories do not cross-contaminate", beat, -1,
               ever_diverged, 1);
    aptx_finish(first);
    aptx_finish(second);
}

/* ------------------------------------------------------------------------- */
/* Group entry points                                                        */
/* ------------------------------------------------------------------------- */

int task_group(const char *group)
{
    if (strcmp(group, "dither") == 0) {
        dither_group();
        return 1;
    }
    if (strcmp(group, "predictor") == 0) {
        predictor_group();
        return 1;
    }
    if (strcmp(group, "stream") == 0) {
        stream_run(0, 0x12345678u, 260, "aptx");
        stream_run(1, 0x9abcdef0u, 260, "aptxhd");
        stream_run(0, 0x5566aau, 200, "aptx-short");
        stream_run(1, 0x0f0f0fu, 200, "aptxhd-short");
        stream_public_case(0);
        stream_public_case(1);
        stream_interleaved_case();
        return 1;
    }
    return 0;
}
