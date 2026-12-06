/*
 * Independent numerical reference for the bcg729 Annex B comfort-noise
 * generation (CNG) fixed-point path.
 *
 * This header is part of the task contract suite (tests/cng_contract.c).
 * The implementation in cng_reference.c is a from-scratch reconstruction of
 * the integer execution order of src/cng.c (computeComfortNoiseExcitationVector
 * and the gain smoothing performed by decodeSIDframe). It deliberately does
 * NOT include or call any production CNG, pseudo-random, adaptive-codebook,
 * fixed-point-math macro/function: every shift, multiply, rounding,
 * saturation and root selection below is rebuilt with explicit wide integer
 * rules. The only production artefacts the contract compares against are the
 * compiled libbcg729 functions invoked from cng_contract.c itself.
 *
 * Numeric constants and format tables (b30 interpolation filter,
 * SIDGainCodebook, Q factors) are copied from src/codebooks.c and
 * src/codecParameters.h because the task permits reading format tables and
 * constants; they are not linked against.
 */
#ifndef CNG_REFERENCE_H
#define CNG_REFERENCE_H

#include <stdint.h>

#define CNG_REF_L_PAST_EXCITATION 154   /* MaxPitchDelay 143 + interpolation window 10 */
#define CNG_REF_L_FRAME 80              /* 2 subframes */
#define CNG_REF_L_SUBFRAME 40
#define CNG_REF_SID_GAIN_COUNT 32
#define CNG_REF_SEED_INIT 11111u        /* CNG_DTX_RANDOM_SEED_INIT */

/* Branch diagnostics for one 40-sample subframe. Every field is the exact
 * integer value the reconstructed pipeline produces at the corresponding
 * step of src/cng.c, so CNG_REFERENCE.md can cite them. */
typedef struct {
    uint16_t seedBefore;        /* seed entering the subframe */
    uint16_t seedAfter;         /* seed after the 483 random draws */
    unsigned randCalls;         /* pseudoRandom calls: 3 parameter draws + 40*12 gaussian */

    int16_t randWordDelay;      /* first random word (pitch/position/sign bits) */
    int16_t randWordPulses;     /* second random word (position[2..3], sign[2..3]) */
    int16_t randWordGa;         /* third random word (adaptive gain bits) */

    int16_t fracRaw;            /* (word & 0x0003) - 1, range -1..2 */
    int16_t fracUsed;           /* after the frac==2 -> 0 fix: -1, 0 or 1 */
    int16_t intPitchDelay;      /* 40..103 */

    int16_t position[4];       /* four fixed-codebook pulse positions, 0..39 */
    int16_t sign[4];            /* 1 = positive pulse, 0 = negative pulse */
    int16_t ga;                 /* random adaptive gain in Q15, 0..16382 */

    int32_t eg;                 /* gaussian subframe energy sum g^2 (Q0, int32 accumulator) */
    int32_t ggLs;               /* Gg after GAUSSIAN_EXCITATION_COEFF_FACTOR * invSqrt(Eg), Q-ish */
    int32_t gg;                 /* Gg after * targetGain */

    int32_t ea;                 /* energy of scaled adaptive+gaussian mix (int32 wrap accumulator) */
    int32_t eiFirst;            /* cross term accumulated BEFORE the discriminant test */
    int32_t k;                  /* K = targetGain * ((40 * targetGain) >> 3) */
    int64_t deltaRaw;           /* delta as computed at the discriminant (64-bit expression) */
    int     deltaNegative;       /* 1 iff the negative-discriminant fallback was taken */
    int32_t eiFinal;            /* cross term after the fallback re-accumulation (same Ei variable!) */
    int32_t deltaFallback;      /* delta after fallback: Ei^2 + MULT16_32_P15(0.75, K) */

    uint8_t deltaScaleFactor;    /* even scaling factor actually applied (after parity fix) */
    uint8_t deltaScaleRaw;       /* while-loop count before the odd -> even correction */
    int     scaleParityFix;      /* 1 iff the odd-factor extra shift was taken */
    int32_t deltaScaled;         /* delta after the scaling shifts, cast to int32 for sqrt */
    int32_t sqrtDelta;           /* g729Sqrt_Q0Q7 reconstruction (Q7 approximation) */
    int32_t eiScaled;           /* Ei shifted to the sqrt scale */
    int32_t rootPlus;           /* Gf candidate = sqrtDelta - EiScaled (-b + sqrt) */
    int32_t rootMinus;          /* x2 candidate = -(sqrtDelta + EiScaled) (-b - sqrt) */
    int     rootChosen;         /* 0 = rootPlus kept, 1 = rootMinus (x2) selected */
    int     rootShift;          /* final VSHR32 shift = 2 + 7 - deltaScaleFactor/2 */
    int32_t gf;                 /* final signed root in Q0 applied to the four pulses */
} cng_ref_subframe_info;

typedef struct {
    cng_ref_subframe_info sub[2];
    uint16_t seedAfterFrame;    /* seed after both subframes (966 draws) */
} cng_ref_frame_info;

/* Direct analogue of computeComfortNoiseExcitationVector(targetGain, seed, ev).
 * ev points at the 80-sample current-frame slot: ev[0..79] are overwritten
 * (two subframes), ev[-154..-1] are the caller-provided 154 past excitation
 * samples and are read by the causal fractional-delay interpolation. The
 * seed is updated in place. info may be NULL. */
void cng_ref_compute_excitation(int16_t *ev, uint16_t *seed, int16_t targetGain,
                                cng_ref_frame_info *info);

/* ---- Continuous timeline model ------------------------------------------- */

typedef enum {
    CNG_REF_EVENT_SID = 0,      /* a real 2-byte G.729 SID arrives (gain index 0..31) */
    CNG_REF_EVENT_HOLD = 1,     /* NULL/0 with SIDFrameFlag=1: continue last SID */
    CNG_REF_EVENT_ERASE = 2     /* NULL with frameErasureFlag=1 while inactive */
} cng_ref_event_kind;

typedef struct {
    /* Exact mirror of bcg729DecoderChannelContextStruct.excitationVector:
     * [0..153] retained past history, [154..233] current 80-sample frame. */
    int16_t buf[CNG_REF_L_PAST_EXCITATION + CNG_REF_L_FRAME];
    uint16_t seed;
    int16_t receivedSIDGain;    /* Q3, mirror of CNGChannelContext.receivedSIDGain */
    int16_t smoothedSIDGain;    /* Q3, mirror of CNGChannelContext.smoothedSIDGain */
    uint8_t activeFlag;         /* mirror of decoder previousFrameIsActiveFlag */
    cng_ref_frame_info last;
} cng_ref_state;

/* Match decoder/CNG context reset state: zeroed gain history, seed 11111,
 * previousFrameIsActiveFlag = 1. buf is zeroed (the 154 history is injected
 * at each segment boundary with cng_ref_inject_history). */
void cng_ref_state_init(cng_ref_state *s);

/* One allowed boundary read: replace the model's 154-point past excitation
 * with the values read once from an independent replay decoder at the end of
 * the identical input prefix. Scratch/current slots are cleared; the seed is
 * NOT touched here (active-speech bookkeeping is done with
 * cng_ref_note_speech). */
void cng_ref_inject_history(cng_ref_state *s, const int16_t past154[CNG_REF_L_PAST_EXCITATION]);

/* An active speech frame was processed by the real decoder: the production
 * path sets previousFrameIsActiveFlag=1 and re-initialises the CNG seed to
 * CNG_DTX_RANDOM_SEED_INIT. The model records the same state transition. */
void cng_ref_note_speech(cng_ref_state *s);

/* Advance one continuous CNG frame (both subframes).
 *  - CNG_REF_EVENT_SID with gainIndex>=0 first adopts SIDGainCodebook[gainIndex]
 *    as receivedSIDGain;
 *  - when the model's previous activeFlag is 1 (first SID after speech) the
 *    smoothed gain is directly set to the received gain (eq B.19 first-SID
 *    rule); otherwise the two integer smoothing ops run:
 *      smoothed = (int16)(smoothed - (smoothed >> 3));
 *      smoothed = (int16)(smoothed + (received >> 3));
 *  - the excitation pipeline then runs with the smoothed Q3 gain and the
 *    model's own seed/buffer; afterwards the buffer is shifted by 80 exactly
 *    like the decoder memmove and activeFlag becomes 0.
 * The returned info (also stored in s->last) describes both subframes. */
void cng_ref_cng_frame(cng_ref_state *s, cng_ref_event_kind kind, int gainIndex,
                       cng_ref_frame_info *info);

/* Retained 154-point history after the latest frame shift (= buf[0..153]). */
const int16_t *cng_ref_history(const cng_ref_state *s);

/* The 80 excitation samples produced by the latest CNG frame
 * (= buf[154..233], unchanged by the post-frame memmove). */
const int16_t *cng_ref_frame_excitation(const cng_ref_state *s);

/* Independent copies of the read-only format tables (values copied from the
 * production tables; no symbol is linked). */
extern const int16_t cng_ref_b30[31];
extern const int16_t cng_ref_SIDGainCodebook[CNG_REF_SID_GAIN_COUNT];

#endif /* CNG_REFERENCE_H */
