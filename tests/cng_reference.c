/*
 * cng_reference.c : independent numerical model of the bcg729 Annex B CNG
 * excitation and gain/seed state machine.  See cng_reference.h for scope and
 * CNG_REFERENCE.md for the formulas, the branch map and a hand-worked
 * four-impulse example.
 *
 * Everything below is a fresh transcription of the published arithmetic
 * recipe (spec B.4.4 / B.4.5 plus the ITU reference-code semantics the
 * production file follows), using explicit wide integers.  It never calls
 * into the library and never uses the library's fixed point macros.
 */
#include "cng_reference.h"

#include <string.h>

/* ---------------------------------------------------------------------- */
/* Format tables and numeric constants, copied verbatim from the format    */
/* tables (src/codebooks.c / src/codecParameters.h).  Reading them is       */
/* allowed; they carry no arithmetic.                                      */
/* ---------------------------------------------------------------------- */

/* 1/2 * sqrt(40) in Q1.13  (GAUSSIAN_EXCITATION_COEFF_FACTOR) */
#define REF_GAUSSIAN_FACTOR   25905
/* 0.75 in Q15              (COEFF_K) */
#define REF_COEFF_K           24576

/* b30 interpolation filter, Q0.15 (codebooks.c) */
static const int16_t ref_b30[31] = {
    29443, 25207, 14701, 3143, -4402, -5850, -2783, 1211, 3130, 2259, 0,
    -1652, -1666, -464, 756, 1099, 550, -245, -634, -451, 0,
    308, 296, 78, -120, -165, -79, 34, 91, 70, 0
};
/* SID gain codebook, Q3 (codebooks.c) */
static const int16_t ref_sid_gain_codebook[32] = {
    2, 5, 8, 13, 20, 32, 50, 64,
    80, 101, 127, 160, 201, 253, 318, 401,
    505, 635, 800, 1007, 1268, 1596, 2010, 2530,
    3185, 4009, 5048, 6355, 8000, 10071, 12679, 15962
};

/* ---------------------------------------------------------------------- */
/* Explicit integer rules.  Names mirror the production operations so the  */
/* documentation can cite them one by one.                                 */
/* ---------------------------------------------------------------------- */

/* assignment to word16_t: modular truncation */
static int16_t wrap16(int64_t v)
{
    return (int16_t)(uint16_t)(uint64_t)v;
}

/* assignment to word32_t: modular truncation */
static int32_t wrap32(int64_t v)
{
    return (int32_t)(uint32_t)(uint64_t)v;
}

/* word32 add/sub with modular wrap (ADD32/SUB32) */
static int32_t add32(int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)a + (uint32_t)b);
}
static int32_t sub32(int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

/* arithmetic shift right (SHR on signed values; floors on all targets) */
static int32_t asr32(int32_t a, int shift)
{
    return a >> shift;
}

/* signed shift with possibly negative amount (VSHR32 / SVSHR32) */
static int32_t vshr32(int32_t a, int shift)
{
    if (shift > 0) return a >> shift;
    return (int32_t)((uint32_t)a << (-shift));
}

/* PSHR(a,shift) = SHR(a + (1<<(shift-1)), shift), modular add */
static int32_t pshr32(int32_t a, int shift)
{
    return asr32(add32(a, (int32_t)(1u << (shift - 1))), shift);
}

/* SATURATE(x, MAXINT16) */
static int32_t sat16(int32_t x)
{
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return x;
}

/* ADD16(a,b) = (word16)((word16)a + (word16)b) */
static int16_t add16(int32_t a, int32_t b)
{
    return (int16_t)(uint16_t)((uint16_t)a + (uint16_t)b);
}

/* MULT16_16(a,b) as a 32 bit wrapped product */
static int32_t mult16_16(int32_t a, int32_t b)
{
    return wrap32((int64_t)a * b);
}

/* MULT16_16_Q14 = SHR(MULT16_16(a,b),14) */
static int32_t mult16_16_q14(int32_t a, int32_t b)
{
    return asr32(mult16_16(a, b), 14);
}

/* MULT16_32_Q15(a,b): a in Q0 16 bit, b in Q15, modular add of halves */
static int32_t mult16_32_q15(int32_t a, int32_t b)
{
    int16_t a16 = (int16_t)a;
    int32_t hi = wrap32((int64_t)a16 * asr32(b, 15));
    int32_t lo = asr32(wrap32((int64_t)a16 * (b & 0x7fff)), 15);
    return add32(hi, lo);
}

/* MULT16_32_P15(a,b): as above, low half rounded with PSHR */
static int32_t mult16_32_p15(int32_t a, int32_t b)
{
    int16_t a16 = (int16_t)a;
    int32_t hi = wrap32((int64_t)a16 * asr32(b, 15));
    int32_t lo = pshr32(wrap32((int64_t)a16 * (b & 0x7fff)), 15);
    return add32(hi, lo);
}

/* unsignedCountLeadingZeros on 32 bits */
static int clz32(uint32_t x)
{
    int n = 0;
    if (x == 0) return 32;
    while ((x & 0x80000000u) == 0) { ++n; x <<= 1; }
    return n;
}

/* g729Sqrt_Q0Q7 : sqrt(x) in Q7 through the rational approximation */
static int32_t ref_sqrt_q0q7(uint32_t x)
{
    static const int16_t C0 = 3634, C1 = 21173, C2 = -12627, C3 = 4204;
    int k;
    int32_t rt;
    if (x == 0) return 0;
    k = (19 - clz32(x)) >> 1;                 /* note: k may be negative  */
    /* x is unsigned, so this is a logical shift (VSHR32 on uword32) */
    if (k * 2 > 0) x = x >> (k * 2);
    else           x = x << (-(k * 2));       /* x in Q14, in [0.25,1)    */
    /* nested ADD16 truncates at every step, so wrap each level */
    rt = add16(C2, mult16_16_q14((int32_t)x, C3));
    rt = add16(C1, mult16_16_q14((int32_t)x, rt));
    rt = add16(C0, mult16_16_q14((int32_t)x, rt));
    rt = vshr32(rt, -k);                      /* sqrt(x).2^7              */
    return rt;
}

/* g729InvSqrt_Q0Q31 : 1/sqrt(x) in Q31 */
static int32_t ref_inv_sqrt_q0q31(int32_t x)
{
    if (x <= 1) return (x == 1) ? 0x7fffffff : 0;
    return wrap32(((int64_t)ref_sqrt_q0q7((uint32_t)x) << 24) / x);
}

/* ---------------------------------------------------------------------- */
/* Public model                                                           */
/* ---------------------------------------------------------------------- */

uint16_t cng_ref_pseudo_random(uint16_t *seed)
{
    *seed = (uint16_t)(13849u + (uint32_t)(*seed) * 31821u);
    return *seed;
}

int16_t cng_ref_sid_gain(int index)
{
    if (index < 0) index = 0;
    if (index > 31) index = 31;
    return ref_sid_gain_codebook[index];
}

void cng_ref_init(cng_ref_engine *e)
{
    memset(e, 0, sizeof(*e));
    e->seed = CNG_REF_SEED_INIT;
    e->previousActive = 1;
}

void cng_ref_note_active(cng_ref_engine *e)
{
    e->seed = CNG_REF_SEED_INIT;
    e->previousActive = 1;
}

void cng_ref_shift_history(cng_ref_engine *e)
{
    memmove(e->excitation, &e->excitation[CNG_REF_L_FRAME],
            CNG_REF_PAST_LEN * sizeof(int16_t));
}

void cng_ref_smooth_gain(cng_ref_engine *e, int16_t receivedGain)
{
    if (e->previousActive) {
        e->smoothedSIDGain = receivedGain;
    } else {
        /* Two 16-bit steps exactly as the production SUB16 / ADD16 pair:
         *   smoothed = (word16)( smoothed - (smoothed >> 3) )
         *   smoothed = (word16)( smoothed + (received >> 3) )
         * The >> 3 is an arithmetic shift and truncates toward -inf. */
        int16_t s = e->smoothedSIDGain;
        int16_t first = (int16_t)((int32_t)s - ((int32_t)s >> 3));
        e->smoothedSIDGain =
            (int16_t)((int32_t)first + ((int32_t)receivedGain >> 3));
    }
    e->previousActive = 0;
}

/* Adaptive codebook vector v(n), written in place at the subframe origin.
 *   fracPitchDelay in {-1,0,1} is mapped to t in {0,1,2} as the production
 *   code does; the read origin is u(n-k) (t=0,1) or u(n-k+1) (t=2).
 *   v(n) = sum_{i=0..9} u(n-k-i)*b30(t+3i) + u(n-k+1+i)*b30(3-t+3i)
 */
void cng_ref_adaptive_vector(cng_ref_engine *e, int subframeIndex,
                             int fracPitchDelay, int intPitchDelay)
{
    int16_t *base = &e->excitation[CNG_REF_PAST_LEN + subframeIndex];
    int16_t *origin;
    int t;
    int n, i, j;

    if (fracPitchDelay == 1) {
        origin = base - (intPitchDelay + 1);
        t = 2;
    } else {
        t = -fracPitchDelay;              /* 0 -> 0, -1 -> 1 */
        origin = base - intPitchDelay;
    }

    for (n = 0; n < CNG_REF_L_SUBFRAME; ++n) {
        int32_t acc = 0;
        for (i = 0, j = 0; i < 10; ++i, j += 3) {
            acc = add32(acc, mult16_16(origin[n - i], ref_b30[t + j]));
            acc = add32(acc, mult16_16(origin[n + 1 + i], ref_b30[3 - t + j]));
        }
        base[n] = wrap16(sat16(pshr32(acc, 15)));
    }
}

/* Gaussian term for one subframe.  Consumes 480 seeds and reproduces the
 * fixed point scaling used to bring the term to target mean energy. */
static void gaussian_term(uint16_t *seed, int16_t targetGain,
                          int16_t g[CNG_REF_L_SUBFRAME],
                          int32_t *EgOut)
{
    int32_t Eg = 0;
    int32_t Gg;
    int i, j;

    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        int32_t tmp = 0;
        for (j = 0; j < 12; ++j) {
            tmp = add32(tmp, (int16_t)cng_ref_pseudo_random(seed));
        }
        g[i] = wrap16(asr32(tmp, 7));                /* SHR(tmp,7) */
        Eg = add32(Eg, mult16_16(g[i], g[i]));       /* MAC16_16   */
    }
    Gg = mult16_32_q15(REF_GAUSSIAN_FACTOR, ref_inv_sqrt_q0q31(Eg));
    Gg = mult16_32_q15(targetGain, Gg);

    for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
        if (g[i] < 0) {
            int32_t s = sat16(pshr32(mult16_32_q15(-(int32_t)g[i], Gg), 2));
            g[i] = wrap16(-s);
        } else {
            g[i] = wrap16(pshr32(mult16_32_q15((int32_t)g[i], Gg), 2));
        }
    }
    *EgOut = Eg;
}

/* Impulses 0,1 from the tail of the first random word of a subframe.
 * r points at the 8-bit remainder left after the pitch fields. */
static void first_two_pulses(uint16_t r, int position[4], int sign[4])
{
    position[0] = (int)(r & 0x0007) * 5;
    r >>= 3;
    sign[0] = (int)(r & 0x0001);
    r >>= 1;
    position[1] = (int)(r & 0x0007) * 5 + 1;
    r >>= 3;
    sign[1] = (int)(r & 0x0001);
}

/* Impulses 2,3 from a fresh random word. */
static void last_two_pulses(uint16_t r, int position[4], int sign[4])
{
    position[2] = (int)(r & 0x0007) * 5 + 2;
    r >>= 3;
    sign[2] = (int)(r & 0x0001);
    r >>= 1;
    position[3] = (int)(r & 0x0001) + 3;
    r >>= 1;
    position[3] += (int)(r & 0x0007) * 5;
    r >>= 3;
    sign[3] = (int)(r & 0x0001);
}

void cng_ref_four_pulses(uint16_t word0, uint16_t word1,
                         int position[4], int sign[4])
{
    /* skip the fractional pitch field (2 bits) and the integer field
     * (6 bits) that share word0 with impulses 0 and 1 */
    first_two_pulses((uint16_t)(word0 >> 8), position, sign);
    last_two_pulses(word1, position, sign);
}

int cng_ref_generate_frame(cng_ref_engine *e, int16_t targetGain)
{
    int subframeIndex;
    e->stats.frames++;

    for (subframeIndex = 0; subframeIndex < CNG_REF_L_FRAME;
         subframeIndex += CNG_REF_L_SUBFRAME) {
        int16_t g[CNG_REF_L_SUBFRAME];
        int position[4], sign[4];
        uint16_t r;
        int fracPitchDelay, intPitchDelay;
        int32_t Eg;
        int32_t Ga;
        int32_t Ea, Ei, K;
        int64_t delta;
        int deltaScaleFactor;
        int32_t Gf, x2;
        int i;
        int16_t *sf = &e->excitation[CNG_REF_PAST_LEN + subframeIndex];

        /* random pitch delay in [40,103], fraction in {-1,0,1} */
        r = cng_ref_pseudo_random(&e->seed);
        fracPitchDelay = (int)(r & 0x0003) - 1;
        if (fracPitchDelay == 2) fracPitchDelay = 0;
        r >>= 2;
        intPitchDelay = (int)(r & 0x003f) + 40;
        r >>= 6;

        if (fracPitchDelay == -1) e->stats.fracNeg1++;
        else if (fracPitchDelay == 0) e->stats.fracZero++;
        else e->stats.fracPos1++;
        if (subframeIndex > 0 && intPitchDelay <= 40 + CNG_REF_L_SUBFRAME - 1) {
            e->stats.subframeFeedback++;
        }
        e->stats.subframes++;

        first_two_pulses(r, position, sign);
        r = cng_ref_pseudo_random(&e->seed);         /* fresh word */
        last_two_pulses(r, position, sign);

        Ga = (int32_t)((cng_ref_pseudo_random(&e->seed) & 0x1fff) << 1);

        gaussian_term(&e->seed, targetGain, g, &Eg);
        (void)Eg;

        /* adaptive codebook vector, then Ga scaling with saturation */
        cng_ref_adaptive_vector(e, subframeIndex, fracPitchDelay, intPitchDelay);
        for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
            int32_t v = pshr32(mult16_16(sf[i], Ga), 15); /* MULT16_16_P15 */
            sf[i] = wrap16(sat16(v));
        }

        /* add gaussian term with saturation */
        for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
            sf[i] = wrap16(sat16(add32(sf[i], g[i])));
        }

        /* Ea = sum of squared excitation so far */
        Ea = 0;
        for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
            Ea = add32(Ea, mult16_16(sf[i], sf[i]));
        }

        /* Ei = sum of signed unit-height impulses over the excitation */
        Ei = 0;
        for (i = 0; i < 4; ++i) {
            int32_t p = sf[position[i]];
            Ei = (sign[i] == 0) ? sub32(Ei, p) : add32(Ei, p);
        }

        /* K = targetGain * ((40*targetGain) >> 3), in Q3 */
        K = wrap32((int64_t)targetGain *
                   asr32(wrap32((int64_t)40 * targetGain), 3));

        /* delta = Ei^2 + (K - 8*Ea)/2 ; SUB64 truncates 8*Ea to 32 bits */
        {
            int32_t ea8 = wrap32((int64_t)Ea << 3);
            delta = (int64_t)Ei * Ei +
                    (((int64_t)K - (int64_t)ea8) >> 1);
        }

        if (delta < 0) {
            e->stats.deltaNegative++;
            /* cancel adaptive excitation, keep the gaussian term only */
            for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
                sf[i] = g[i];
            }
            /* Re-accumulate Ei over the gaussian-only excitation.  The
             * production code does NOT reset Ei to zero here: it keeps the
             * value computed on the adaptive+gaussian excitation and adds the
             * signed gaussian terms on top.  This starting point is part of
             * the arithmetic being pinned. */
            for (i = 0; i < 4; ++i) {
                int32_t p = sf[position[i]];
                Ei = (sign[i] == 0) ? sub32(Ei, p) : add32(Ei, p);
            }
            /* delta = Ei^2 + 3/4 * K */
            delta = (int64_t)Ei * Ei + (int64_t)mult16_32_p15(REF_COEFF_K, K);
        } else {
            e->stats.deltaPositive++;
        }

        /* scale delta below 2^31, forcing an even scale factor */
        deltaScaleFactor = 0;
        while (delta >= (int64_t)0x80000000ll) {
            delta >>= 1;
            ++deltaScaleFactor;
        }
        if ((deltaScaleFactor & 1) != 0) {
            delta >>= 1;
            ++deltaScaleFactor;
        }

        delta = ref_sqrt_q0q7((uint32_t)delta);  /* now in Q(7 - SF/2) */

        Ei = vshr32(Ei, deltaScaleFactor / 2 - 7);

        /* two roots, pick the one of smaller magnitude */
        {
            int32_t d = (int32_t)delta;
            Gf = sub32(d, Ei);
            x2 = sub32(0, add32(d, Ei));
            if ((x2 < 0 ? -x2 : x2) < (Gf < 0 ? -Gf : Gf)) {
                Gf = x2;
                e->stats.rootHigh++;
            } else {
                e->stats.rootLow++;
            }
            Gf = vshr32(Gf, 2 + 7 - deltaScaleFactor / 2);
        }

        /* add the four fixed impulses, truncating store to word16 */
        for (i = 0; i < 4; ++i) {
            if (sign[i] == 0) {
                sf[position[i]] = wrap16(sub32(sf[position[i]], Gf));
            } else {
                sf[position[i]] = wrap16(add32(sf[position[i]], Gf));
            }
        }
    }
    return 0;
}

void cng_ref_decode_sid_frame(cng_ref_engine *e, int16_t receivedGain, int hasSID)
{
    if (hasSID) {
        e->receivedSIDGain = receivedGain;
    }
    /* e->previousActive is the authoritative first-SID-after-speech flag; it
     * is set by cng_ref_note_active()/cng_ref_init() and cleared here. */
    cng_ref_smooth_gain(e, e->receivedSIDGain);
    cng_ref_generate_frame(e, e->smoothedSIDGain);
    cng_ref_shift_history(e);
}
