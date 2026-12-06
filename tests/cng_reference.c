/*
 * cng_reference.c -- independent fixed-point reconstruction of the bcg729
 * Annex B CNG excitation pipeline (src/cng.c).
 *
 * This file is a *reference model*, not a wrapper: it never includes the
 * production CNG, random, adaptive-codebook or fixed-point-math headers and
 * never calls their functions or operation macros. The execution order,
 * including the quirks called out in CNG_REFERENCE.md, is rebuilt with the
 * explicit integer rules below:
 *
 *   - all 32-bit macro arithmetic is emulated with int64 intermediates and
 *     explicit modulo-2^32 / modulo-2^16 truncation (the production macros
 *     rely on clang/arm64 wrapping 32-bit operations at -O0);
 *   - signed right shifts are arithmetic (floor division by 2^s), matching
 *     the compiler behaviour used to build libbcg729;
 *   - PSHR(a,s) = asr32(wrap32(a + (1 << (s-1))), s);
 *   - SATURATE(x, 0x7fff) clamps to [-32768, 32767];
 *   - assignments of a 32-bit result to int16 storage truncate the bit
 *     pattern (the production code relies on the same implementation-defined
 *     conversion on the target toolchain).
 */
#include "cng_reference.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Read-only format tables copied from src/codebooks.c (values only).  */
/* ------------------------------------------------------------------ */

/* b30 fractional-delay interpolation filter, Q0.15 (31 coefficients). */
const int16_t cng_ref_b30[31] = {
    29443, 25207, 14701,  3143, -4402, -5850, -2783,  1211,  3130,  2259,
        0, -1652, -1666,  -464,   756,  1099,   550,  -245,  -634,  -451,
        0,   308,   296,    78,  -120,  -165,   -79,    34,    91,    70,
        0
};

/* Quantised SID gains in Q3, src/codebooks.c SIDGainCodebook[32]. */
const int16_t cng_ref_SIDGainCodebook[CNG_REF_SID_GAIN_COUNT] = {
      2,    5,    8,   13,   20,   32,   50,   64,
     80,  101,  127,  160,  201,  253,  318,  401,
    505,  635,  800, 1007, 1268, 1596, 2010, 2530,
   3185, 4009, 5048, 6355, 8000,10071,12679,15962
};

#define REF_GAUSSIAN_FACTOR 25905  /* GAUSSIAN_EXCITATION_COEFF_FACTOR, Q1.13 */
#define REF_COEFF_K         24576  /* 0.75 in Q15 (COEFF_K) */
#define REF_RNG_MULT        31821u
#define REF_RNG_ADD         13849u

/* ------------------------------------------------------------------ */
/* Explicit fixed-point primitives                                    */
/* ------------------------------------------------------------------ */

static int32_t ref_wrap_i32(int64_t x)
{
    uint32_t u = (uint32_t)x; /* well-defined truncation modulo 2^32 */
    int32_t r;
    memcpy(&r, &u, sizeof(r)); /* preserve the two's-complement bit pattern */
    return r;
}

static int16_t ref_wrap_i16(int32_t x)
{
    uint16_t u = (uint16_t)x; /* truncation modulo 2^16 */
    int16_t r;
    memcpy(&r, &u, sizeof(r));
    return r;
}

/* Arithmetic right shift of a signed 32-bit value: floor(a / 2^s). */
static int32_t ref_asr32(int32_t a, int s)
{
    int64_t step;
    int64_t q, rem;
    if (s <= 0) return a;
    if (s >= 32) return (a < 0) ? -1 : 0;
    step = (int64_t)1 << s;
    q = (int64_t)a / step;          /* C division truncates toward zero */
    rem = (int64_t)a % step;
    if (rem != 0 && a < 0) q--;      /* arithmetic shift floors */
    return ref_wrap_i32(q);
}

/* Logical/arithmetic left shift with 32-bit wrap (production SHL32). */
static int32_t ref_shl32(int32_t a, int s)
{
    if (s <= 0) return a;
    if (s >= 32) return 0;
    return ref_wrap_i32((int64_t)(uint32_t)a << s);
}

/* Arithmetic right shift of a signed 64-bit value. */
static int64_t ref_asr64(int64_t a, int s)
{
    int64_t step, q, rem;
    if (s <= 0) return a;
    if (s >= 64) return (a < 0) ? -1 : 0;
    step = (int64_t)1 << s;
    q = a / step;
    rem = a % step;
    if (rem != 0 && a < 0) q--;
    return q;
}

/* PSHR(a, s): shift right with the production rounding add. */
static int32_t ref_pshr32(int32_t a, int s)
{
    int32_t rounded;
    if (s <= 0) return a;
    rounded = ref_wrap_i32((int64_t)a + ((int32_t)1 << (s - 1)));
    return ref_asr32(rounded, s);
}

static int16_t ref_saturate16(int32_t x)
{
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return (int16_t)x;
}

static int32_t ref_abs32(int32_t a)
{
    return (a > 0) ? a : -a; /* callers guarantee a != INT32_MIN */
}

/* MULT16_16(a,b): despite its name the production macro casts BOTH operands
 * to word32_t (int32) and multiplies as 32-bit, keeping the wrapped result;
 * it does NOT truncate operands to 16 bits (see fixedPointMacros.h). */
static int32_t ref_mul16_16(int32_t a, int32_t b)
{
    return ref_wrap_i32((int64_t)a * (int64_t)b);
}

/* MULT16_32(a,b): only the first operand is cast to word16_t; the second is
 * a full 32-bit accumulator. Used by the K expression. */
static int32_t ref_mul16_32_plain(int16_t a, int32_t b)
{
    return ref_wrap_i32((int64_t)a * (int64_t)b);
}

/* MAC16_16(c,a,b) = ADD32(c, MULT16_16(a,b)). */
static int32_t ref_mac16_16(int32_t c, int32_t a, int32_t b)
{
    return ref_wrap_i32((int64_t)c + (int64_t)ref_mul16_16(a, b));
}

/* MULT16_32_Q15(a,b): a is a 16-bit Q factor, b a 32-bit accumulator.
 * Exact expansion of the production macro (two split products, plain
 * right shifts, ADD32 wrap). */
static int32_t ref_mul16_32_q15(int16_t a, int32_t b)
{
    int32_t hi = ref_mul16_16((int32_t)a, ref_asr32(b, 15));
    int32_t lowPart = (int32_t)((uint32_t)b & 0x00007fffu);
    int32_t lo = ref_asr32(ref_mul16_16((int32_t)a, lowPart), 15);
    return ref_wrap_i32((int64_t)hi + (int64_t)lo);
}

/* MULT16_32_P15(a,b): same split but the low product uses PSHR rounding. */
static int32_t ref_mul16_32_p15(int16_t a, int32_t b)
{
    int32_t hi = ref_mul16_16((int32_t)a, ref_asr32(b, 15));
    int32_t lowPart = (int32_t)((uint32_t)b & 0x00007fffu);
    int32_t lo = ref_pshr32(ref_mul16_16((int32_t)a, lowPart), 15);
    return ref_wrap_i32((int64_t)hi + (int64_t)lo);
}

/* MULT16_16_P15(a,b): rounded Q15 product. */
static int32_t ref_mul16_16_p15(int32_t a, int32_t b)
{
    int32_t p = ref_mul16_16(a, b);
    return ref_asr32(ref_wrap_i32((int64_t)p + 16384), 15);
}

/* VSHR32(a, shift): signed shift with sign-dependent direction. */
static int32_t ref_vshr32(int32_t a, int shift)
{
    if (shift > 0) return ref_asr32(a, shift);
    if (shift < 0) return ref_shl32(a, -shift);
    return a;
}

/* SVSHR32(a, shift): same direction rule but the negative-shift left
 * shift goes through the SSHL helper (equivalent wrapped result here). */
static int32_t ref_svshr32(int32_t a, int shift)
{
    return ref_vshr32(a, shift);
}

/* ------------------------------------------------------------------ */
/* Pseudo random generator, spec 4.4.4 eq96 / src/utils.c             */
/* ------------------------------------------------------------------ */

static uint16_t ref_random(uint16_t *seed)
{
    uint32_t v = (uint32_t)(*seed) * REF_RNG_MULT + REF_RNG_ADD;
    *seed = (uint16_t)v; /* truncation of the uint32 LCG state */
    return *seed;
}

/* The production CNG code casts the returned uint16 to word16_t before
 * accumulating it; reproduce that signed reinterpretation. */
static int16_t ref_random_s16(uint16_t *seed)
{
    return ref_wrap_i16((int32_t)ref_random(seed));
}

/* ------------------------------------------------------------------ */
/* Reconstruction of g729Sqrt_Q0Q7 / g729InvSqrt_Q0Q31                */
/* (src/g729FixedPointMath.h static inlines), same polynomial and the  */
/* same quirky leading-zero normalization, rebuilt with the helpers.   */
/* ------------------------------------------------------------------ */

static uint16_t ref_unsigned_leading_zeros(uint32_t x)
{
    uint16_t n = 0;
    if (x == 0) return 32;
    while ((x & 0x80000000u) == 0) {
        ++n;
        x <<= 1;
    }
    return n;
}

/* ADD16 with the production word16 truncation at every nested step. */
static int16_t ref_add16(int32_t a, int32_t b)
{
    return ref_wrap_i16((int32_t)ref_wrap_i16(a) + (int32_t)ref_wrap_i16(b));
}

/* MULT16_16_Q14: plain (non-rounded) Q14 product shift. */
static int32_t ref_mul16_16_q14(int32_t a, int16_t b)
{
    return ref_asr32(ref_mul16_16(a, (int32_t)b), 14);
}

static int32_t ref_sqrt_q0q7(uint32_t x)
{
    int k;
    int32_t xv;
    int32_t rt;

    if (x == 0) return 0;

    /* k = (19 - unsignedCountLeadingZeros(x)) >> 1, signed arithmetic shift */
    k = ref_asr32(19 - (int32_t)ref_unsigned_leading_zeros(x), 1);

    /* x = VSHR32(x, k*2): positive shift -> unsigned right; negative -> left */
    {
        int sh = k * 2;
        if (sh > 0) {
            xv = (int32_t)(x >> sh);
        } else if (sh < 0) {
            xv = ref_wrap_i32((int64_t)x << (-sh));
        } else {
            xv = (int32_t)x;
        }
    }

    /* rt = C0 + Q14(x, C1 + Q14(x, C2 + Q14(x, C3)))
     * C0=3634 C1=21173 C2=-12627 C3=4204; every ADD16 truncates to 16 bits. */
    {
        int16_t inner3 = (int16_t)ref_mul16_16_q14(xv, 4204);
        int16_t inner2 = ref_add16(-12627, (int32_t)inner3);
        int32_t q2 = ref_mul16_16_q14(xv, inner2);
        int16_t inner1 = ref_add16(21173, q2);
        int32_t q1 = ref_mul16_16_q14(xv, inner1);
        rt = (int32_t)ref_add16(3634, q1); /* assigned to word32: sign extend */
    }

    /* rt = VSHR32(rt, -k) */
    rt = ref_vshr32(rt, -k);
    return rt;
}

static int32_t ref_invsqrt_q0q31(int32_t x)
{
    int32_t sq;
    int64_t num;
    if (x == 1) return 0x7fffffff; /* special case in the production inline */
    sq = ref_sqrt_q0q7((uint32_t)x);
    /* DIV32_32_Q24: ((word64_t)sqrtQ7(x) << 24) / (word32_t)x */
    num = (int64_t)sq << 24;
    return ref_wrap_i32(num / (int64_t)x);
}

/* ------------------------------------------------------------------ */
/* Causal fractional-delay adaptive codebook vector                   */
/* (reconstruction of computeAdaptativeCodebookVector).                */
/*                                                                    */
/* ev points at the 40-sample output slot; ev[-k..] is the shared      */
/* 234-word buffer, so the interpolation's late-n reads of ev[0..9]   */
/* observe the samples already written by this same loop -- the exact  */
/* in-place causal behaviour of the production function.              */
/* ------------------------------------------------------------------ */

static void ref_adaptive_codebook_vector(int16_t *ev, int16_t fracPitchDelay,
                                         int16_t intPitchDelay)
{
    int16_t *base;
    int t;
    const int16_t *b301;
    const int16_t *b302;
    int n, i, j;

    if (fracPitchDelay == 1) {
        base = &ev[-(intPitchDelay + 1)]; /* -(k+1/3) -> -(k+1)+2/3 */
        t = 2;
    } else {
        t = (int)(-fracPitchDelay); /* 0 -> 0, -1 -> +1 */
        base = &ev[-intPitchDelay];
    }
    b301 = &cng_ref_b30[t];
    b302 = &cng_ref_b30[3 - t];

    for (n = 0; n < CNG_REF_L_SUBFRAME; ++n) {
        int32_t acc = 0;
        for (i = 0, j = 0; i < 10; ++i, j += 3) {
            /* First sum uses u(n-k-i) with the ITU sign convention. */
            acc = ref_mac16_16(acc, base[n - i], b301[j]);
            /* Second sum uses u(n-k+1+i). */
            acc = ref_mac16_16(acc, base[n + 1 + i], b302[j]);
        }
        ev[n] = ref_saturate16(ref_pshr32(acc, 15));
    }
}

/* ------------------------------------------------------------------ */
/* One CNG subframe -- exact execution order of the loop body in       */
/* computeComfortNoiseExcitationVector (src/cng.c lines 65-219).      */
/* ------------------------------------------------------------------ */

static void ref_cng_subframe(int16_t *ev, uint16_t *seed, int16_t targetGain,
                             uint8_t subframeIndex, cng_ref_subframe_info *info)
{
    int16_t gaussian[CNG_REF_L_SUBFRAME];
    int32_t Eg = 0;
    int32_t Gg = 0;
    int16_t Ga = 0;
    int32_t Ea = 0;
    int32_t Ei = 0;
    int32_t K = 0;
    int32_t Gf = 0;
    int16_t sign[4];
    int16_t position[4];
    uint8_t deltaScaleFactor = 0;
    int64_t delta;
    int i;

    info->seedBefore = *seed;
    info->randCalls = 0;

    /* --- random word 1: fractional + integer pitch delay ---------- */
    {
        uint16_t rnb = ref_random(seed);
        ++info->randCalls;
        info->randWordDelay = ref_wrap_i16((int32_t)rnb);
        info->fracRaw = (int16_t)((int)(rnb & 0x0003u) - 1); /* -1..2 signed */
        if (info->fracRaw == 2) info->fracRaw = 0; /* production fix-up */
        info->fracUsed = info->fracRaw;
        rnb = (uint16_t)(rnb >> 2);
        info->intPitchDelay = (int16_t)((rnb & 0x003Fu) + 40u);
        rnb = (uint16_t)(rnb >> 6);
        position[0] = (int16_t)((rnb & 0x0007u) * 5u);
        rnb = (uint16_t)(rnb >> 3);
        sign[0] = (int16_t)(rnb & 0x0001u);
        rnb = (uint16_t)(rnb >> 1);
        position[1] = (int16_t)((rnb & 0x0007u) * 5u + 1u);
        rnb = (uint16_t)(rnb >> 3);
        sign[1] = (int16_t)(rnb & 0x0001u);
    }

    /* --- random word 2: pulses 2 and 3 ----------------------------- */
    {
        uint16_t rnb = ref_random(seed);
        ++info->randCalls;
        info->randWordPulses = ref_wrap_i16((int32_t)rnb);
        position[2] = (int16_t)((rnb & 0x0007u) * 5u + 2u);
        rnb = (uint16_t)(rnb >> 3);
        sign[2] = (int16_t)(rnb & 0x0001u);
        rnb = (uint16_t)(rnb >> 1);
        position[3] = (int16_t)((rnb & 0x0001u) + 3u);
        rnb = (uint16_t)(rnb >> 1);
        position[3] = (int16_t)(position[3] + (rnb & 0x0007u) * 5u);
        rnb = (uint16_t)(rnb >> 3);
        sign[3] = (int16_t)(rnb & 0x0001u);
        rnb = (uint16_t)(rnb >> 1);
    }

    /* --- random word 3: random adaptive gain Ga in [0, 0.5) Q15 ---- */
    {
        uint16_t r = ref_random(seed);
        ++info->randCalls;
        info->randWordGa = ref_wrap_i16((int32_t)r);
        Ga = (int16_t)((r & 0x1fffu) << 1);
    }
    info->ga = Ga;
    memcpy(info->position, position, sizeof(position));
    memcpy(info->sign, sign, sizeof(sign));

    /* --- gaussian excitation: 12 signed randoms per sample --------- */
    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        int32_t tmpBuffer = 0;
        int j;
        for (j = 0; j < 12; ++j) {
            int16_t rv = ref_random_s16(seed); /* uint16 -> word16 reinterpret */
            tmpBuffer = ref_wrap_i32((int64_t)tmpBuffer + (int32_t)rv); /* ADD32 */
            ++info->randCalls;
        }
        gaussian[i] = ref_wrap_i16(ref_asr32(tmpBuffer, 7));
        Eg = ref_mac16_16(Eg, (int32_t)gaussian[i], (int32_t)gaussian[i]);
    }
    info->eg = Eg;

    /* --- gaussian energy scaling coefficient (two Q15 stages) ------- */
    Gg = ref_mul16_32_q15((int16_t)REF_GAUSSIAN_FACTOR, ref_invsqrt_q0q31(Eg));
    info->ggLs = Gg;
    Gg = ref_mul16_32_q15(targetGain, Gg);
    info->gg = Gg;

    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        int32_t scaled;
        if (gaussian[i] < 0) {
            /* Scale the positive magnitude, round/shift by 2, saturate to
             * int16, then negate AFTER saturation (production order). */
            int16_t magnitude = ref_wrap_i16(-(int32_t)gaussian[i]);
            scaled = ref_pshr32(ref_mul16_32_q15(magnitude, Gg), 2);
            gaussian[i] = ref_wrap_i16(-(int32_t)ref_saturate16(scaled));
        } else {
            scaled = ref_pshr32(ref_mul16_32_q15(gaussian[i], Gg), 2);
            gaussian[i] = ref_wrap_i16(scaled); /* no saturation on this branch */
        }
    }

    /* --- random adaptative codebook vector + random Ga -------------- */
    ref_adaptive_codebook_vector(ev + subframeIndex, info->fracUsed,
                                 info->intPitchDelay);

    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        int32_t scaled = ref_mul16_16_p15((int32_t)ev[subframeIndex + i], (int32_t)Ga);
        ev[subframeIndex + i] = ref_saturate16(scaled);
    }

    /* --- add the scaled gaussian term ------------------------------- */
    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        int32_t mixed = ref_wrap_i32((int32_t)ev[subframeIndex + i] +
                                     (int32_t)gaussian[i]);
        ev[subframeIndex + i] = ref_saturate16(mixed);
    }

    /* --- Ea: energy of the already Ga-scaled adaptive+gaussian mix -- */
    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        Ea = ref_mac16_16(Ea, (int32_t)ev[subframeIndex + i],
                          (int32_t)ev[subframeIndex + i]);
    }
    info->ea = Ea;

    /* --- Ei = signed sum of the four UNscaled unit pulses ------------ */
    Ei = 0;
    for (i = 0; i < 4; ++i) {
        int32_t v = (int32_t)ev[subframeIndex + position[i]];
        if (sign[i] == 0) {
            Ei = ref_wrap_i32(Ei - v); /* negative impulse */
        } else {
            Ei = ref_wrap_i32(Ei + v); /* positive impulse */
        }
    }
    info->eiFirst = Ei;

    /* --- K = MULT16_32(targetGain, SHR(MULT16_16(40, targetGain), 3)) -- */
    K = ref_mul16_32_plain(targetGain,
                          ref_asr32(ref_mul16_16((int32_t)CNG_REF_L_SUBFRAME,
                                                 (int32_t)targetGain), 3));
    info->k = K;

    /* --- delta = Ei^2 + ((K - (int32_t)(Ea*8 truncated)) >> 1) ----- */
    {
        int32_t eaShiftedTrunc = ref_wrap_i32((int64_t)Ea * 8); /* SHL64 then SUB64 cast */
        int64_t sub64 = (int64_t)K - (int64_t)eaShiftedTrunc;
        delta = (int64_t)Ei * (int64_t)Ei + ref_asr64(sub64, 1);
    }
    info->deltaRaw = delta;
    info->deltaNegative = 0;

    if (delta < 0) {
        /* Negative discriminant: drop the adaptive mix and keep the
         * gaussian-only vector. */
        info->deltaNegative = 1;
        for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
            ev[subframeIndex + i] = gaussian[i];
        }

        /* Re-accumulate Ei ONTO THE SAME VARIABLE: the old Ei (sum over
         * the mixed vector at the four pulse positions) is not reset.
         * This is the exact ITU/bcg729 quirk the contract locks. */
        for (i = 0; i < 4; ++i) {
            int32_t v = (int32_t)ev[subframeIndex + position[i]];
            if (sign[i] == 0) {
                Ei = ref_wrap_i32(Ei - v);
            } else {
                Ei = ref_wrap_i32(Ei + v);
            }
        }
        info->eiFinal = Ei;
        delta = (int64_t)Ei * (int64_t)Ei +
                (int64_t)ref_mul16_32_p15((int16_t)REF_COEFF_K, K);
        info->deltaFallback = (int32_t)delta; /* value fits int64; store low */
    } else {
        info->eiFinal = Ei;
        info->deltaFallback = 0;
    }

    /* --- scale delta down to 32 bits; the factor must be even -------- */
    deltaScaleFactor = 0;
    while (delta >= 0x0000000080000000LL) {
        delta = ref_asr64(delta, 1); /* delta is non-negative here */
        ++deltaScaleFactor;
    }
    info->deltaScaleRaw = deltaScaleFactor;
    info->scaleParityFix = 0;
    if ((deltaScaleFactor & 1u) != 0) {
        delta = ref_asr64(delta, 1);
        ++deltaScaleFactor;
        info->scaleParityFix = 1;
    }
    info->deltaScaleFactor = deltaScaleFactor;
    info->deltaScaled = (int32_t)delta;

    /* --- sqrt and scale Ei to the same Q(7 - dsf/2) domain ---------- */
    {
        int32_t sqrtDelta = ref_sqrt_q0q7((uint32_t)info->deltaScaled);
        int32_t eiScaled = ref_svshr32(Ei, (int)deltaScaleFactor / 2 - 7);
        int32_t rootPlus;
        int32_t rootMinus;
        int rootShift;

        info->sqrtDelta = sqrtDelta;
        info->eiScaled = eiScaled;

        /* Gf = SUB32(delta, Ei)  -> -b + sqrt */
        rootPlus = ref_wrap_i32((int64_t)sqrtDelta - (int64_t)eiScaled);
        /* x2 = -ADD32(delta, Ei) -> -b - sqrt */
        rootMinus = ref_wrap_i32(-(int64_t)ref_wrap_i32(
            (int64_t)sqrtDelta + (int64_t)eiScaled));
        info->rootPlus = rootPlus;
        info->rootMinus = rootMinus;

        /* Pick the root with the SMALLER absolute value (production rule). */
        Gf = rootPlus;
        info->rootChosen = 0;
        if (ref_abs32(rootMinus) < ref_abs32(Gf)) {
            Gf = rootMinus;
            info->rootChosen = 1;
        }

        /* Scale back to Q0 and divide by the leading coefficient a=4. */
        rootShift = 2 + 7 - (int)deltaScaleFactor / 2;
        info->rootShift = rootShift;
        Gf = ref_vshr32(Gf, rootShift);
        info->gf = Gf;

        /* Add the four unit pulses (plain 32-bit add stored to int16;
         * no saturation at this stage, matching src/cng.c). */
        for (i = 0; i < 4; ++i) {
            int idx = (int)subframeIndex + position[i];
            int32_t cur = (int32_t)ev[idx];
            int32_t nv;
            if (sign[i] == 0) {
                nv = ref_wrap_i32((int64_t)cur - (int64_t)Gf);
            } else {
                nv = ref_wrap_i32((int64_t)cur + (int64_t)Gf);
            }
            ev[idx] = ref_wrap_i16(nv);
        }
    }

    info->seedAfter = *seed;
}

/* ------------------------------------------------------------------ */
/* Public direct entry: analogue of computeComfortNoiseExcitationVector */
/* ------------------------------------------------------------------ */

void cng_ref_compute_excitation(int16_t *ev, uint16_t *seed, int16_t targetGain,
                                cng_ref_frame_info *info)
{
    cng_ref_frame_info local;
    cng_ref_frame_info *out = info ? info : &local;
    uint8_t subframeIndex;

    memset(out, 0, sizeof(*out));
    for (subframeIndex = 0; subframeIndex < CNG_REF_L_FRAME;
         subframeIndex += CNG_REF_L_SUBFRAME) {
        cng_ref_subframe_info *si =
            &out->sub[subframeIndex / CNG_REF_L_SUBFRAME];
        ref_cng_subframe(ev, seed, targetGain, subframeIndex, si);
    }
    out->seedAfterFrame = *seed;
}

/* ------------------------------------------------------------------ */
/* Continuous timeline state machine                                  */
/* ------------------------------------------------------------------ */

void cng_ref_state_init(cng_ref_state *s)
{
    memset(s, 0, sizeof(*s));
    s->seed = CNG_REF_SEED_INIT;
    s->activeFlag = 1; /* decoder initialises previousFrameIsActiveFlag = 1 */
}

void cng_ref_inject_history(cng_ref_state *s, const int16_t past154[CNG_REF_L_PAST_EXCITATION])
{
    memcpy(s->buf, past154, CNG_REF_L_PAST_EXCITATION * sizeof(int16_t));
    memset(s->buf + CNG_REF_L_PAST_EXCITATION, 0,
           CNG_REF_L_FRAME * sizeof(int16_t));
}

void cng_ref_note_speech(cng_ref_state *s)
{
    s->activeFlag = 1;
    s->seed = CNG_REF_SEED_INIT; /* active frames reset CNG seed per spec B.4 */
}

void cng_ref_cng_frame(cng_ref_state *s, cng_ref_event_kind kind, int gainIndex,
                       cng_ref_frame_info *info)
{
    uint8_t previousActive = s->activeFlag;

    if (kind == CNG_REF_EVENT_SID && gainIndex >= 0 &&
        gainIndex < CNG_REF_SID_GAIN_COUNT) {
        s->receivedSIDGain = cng_ref_SIDGainCodebook[gainIndex];
    }

    /* eq B.19 gain smoothing with the exact two integer operations. */
    if (previousActive) {
        /* First SID after active speech: adopt the received gain directly. */
        s->smoothedSIDGain = s->receivedSIDGain;
    } else {
        int16_t sevenEighths =
            ref_wrap_i16((int32_t)s->smoothedSIDGain -
                          (int32_t)(s->smoothedSIDGain >> 3));
        int16_t oneEighthReceived =
            ref_wrap_i16((int32_t)s->receivedSIDGain >> 3);
        s->smoothedSIDGain =
            ref_wrap_i16((int32_t)sevenEighths + (int32_t)oneEighthReceived);
    }

    cng_ref_compute_excitation(s->buf + CNG_REF_L_PAST_EXCITATION, &s->seed,
                               s->smoothedSIDGain, &s->last);

    /* Decoder post-frame shift: memmove(excitationVector,
     * &excitationVector[L_FRAME], L_PAST_EXCITATION*sizeof(word16_t)). */
    memmove(s->buf, s->buf + CNG_REF_L_FRAME,
            CNG_REF_L_PAST_EXCITATION * sizeof(int16_t));

    s->activeFlag = 0;

    if (info) *info = s->last;
}

const int16_t *cng_ref_history(const cng_ref_state *s)
{
    return s->buf;
}

const int16_t *cng_ref_frame_excitation(const cng_ref_state *s)
{
    return s->buf + CNG_REF_L_PAST_EXCITATION;
}
