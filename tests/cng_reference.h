/*
 * cng_reference.h : independent numerical model of the bcg729 Annex B CNG
 * excitation generator (computeComfortNoiseExcitationVector), of the comfort
 * noise gain/seed state machine driven by decodeSIDframe, and of the history
 * shift performed after every decoded frame.
 *
 * The model is written from the published arithmetic recipe, NOT by calling
 * the library.  It re-implements, with explicit wide-integer / rounding /
 * saturation rules:
 *
 *   - the 16 bit LCG pseudo random generator (spec 4.4.4 eq 96),
 *   - the 2 x 40 point excitation generation: fractional pitch interpolation
 *     of the adaptive codebook vector, gaussian term scaling, four signed
 *     fixed-codebook impulses, and the quadratic root selection,
 *   - the 7/8 + 1/8 integer SID gain smoothing (eq B.19),
 *   - the CNG seed re-initialisation rule on active frames (spec B.4),
 *   - the 154 sample history shift that closes every frame.
 *
 * No production CNG / random / adaptive-codebook / fixed-point-math function
 * or operation macro is referenced here.  Only bare format tables
 * (SIDGainCodebook, b30) and plain numeric constants are read.
 */
#ifndef CNG_REFERENCE_H
#define CNG_REFERENCE_H

#include <stdint.h>

#define CNG_REF_L_FRAME      80   /* samples per frame                        */
#define CNG_REF_L_SUBFRAME   40   /* samples per subframe                     */
#define CNG_REF_PAST_LEN     154  /* 0..153 : past excitation, as in decoder  */
#define CNG_REF_BUF_LEN      (CNG_REF_PAST_LEN + CNG_REF_L_FRAME) /* 234       */

#define CNG_REF_SEED_INIT    11111u /* CNG_DTX_RANDOM_SEED_INIT, spec B.4     */

/*
 * Path-coverage counters accumulated by the model.  They let the contract
 * prove that the controlled excitation cases really exercised both signs of
 * the discriminant, both root choices, all three fractional pitch phases and
 * the subframe-2 feedback into subframe-1 output.
 */
typedef struct cng_ref_stats {
    unsigned frames;          /* frames generated                             */
    unsigned subframes;       /* subframes generated                          */
    unsigned deltaPositive;   /* first discriminant >= 0 (no gaussian reset)   */
    unsigned deltaNegative;   /* first discriminant < 0 (gaussian fallback)    */
    unsigned rootLow;         /* chosen root was delta - Ei                    */
    unsigned rootHigh;        /* chosen root was -(delta + Ei)                 */
    unsigned fracNeg1;        /* fractional pitch delay -1                     */
    unsigned fracZero;        /* fractional pitch delay  0                     */
    unsigned fracPos1;        /* fractional pitch delay +1                     */
    unsigned subframeFeedback;/* subframe 2 integer delay <= 40 + 39, i.e. it
                                 reads at least one sample produced by
                                 subframe 1 of the same frame                */
} cng_ref_stats;

/*
 * One CNG "engine" owns exactly the state the production path keeps inside
 * bcg729DecoderChannelContextStruct + bcg729CNGChannelContextStruct:
 *
 *   excitation[0..153]   past excitation, shifted in at the frame boundary
 *   excitation[154..233] two subframes of CNG excitation produced here
 *   seed                 CNGpseudoRandomSeed (16 bit LCG state)
 *   receivedSIDGain      last SID gain decoded from the bitstream, Q3
 *   smoothedSIDGain      target gain actually fed to the excitation model, Q3
 *   previousActive       1 = previous decoded frame was active speech
 *   stats                path coverage counters (never used for control)
 */
typedef struct cng_ref_engine {
    int16_t  excitation[CNG_REF_BUF_LEN];
    uint16_t seed;
    int16_t  receivedSIDGain;
    int16_t  smoothedSIDGain;
    uint8_t  previousActive;
    cng_ref_stats stats;
} cng_ref_engine;

/* Initialise an engine to the state of a freshly created decoder:
 * zero excitation history, seed 11111, zero gains, previousActive = 1. */
void cng_ref_init(cng_ref_engine *e);

/* The single 16 bit LCG step:  seed <- (13849 + seed * 31821) mod 2^16.
 * Returns the new seed value. */
uint16_t cng_ref_pseudo_random(uint16_t *seed);

/* Read-only accessor for the 32-entry SID gain codebook (Q3). */
int16_t cng_ref_sid_gain(int index);

/* Generate one frame (two subframes, 80 samples) of comfort noise excitation
 * into e->excitation[154..233].  targetGain is the smoothed SID gain in Q3.
 * e->excitation[0..153] is read as the past excitation and the first subframe
 * output aliases into the same buffer exactly like the production code, which
 * matters when the random integer pitch delay is 40.  e->seed is advanced.
 * Does NOT shift the history; call cng_ref_shift_history() to close a frame
 * the way bcg729Decoder does.  Returns 0 on success. */
int cng_ref_generate_frame(cng_ref_engine *e, int16_t targetGain);

/* Close a frame: e->excitation[0..153] <- previous [80..233].
 * Mirrors the memmove done by bcg729Decoder after both frame types. */
void cng_ref_shift_history(cng_ref_engine *e);

/* Apply the target gain smoothing rule of eq B.19:
 *   previousActive -> smoothed = received
 *   otherwise      -> smoothed = (smoothed - smoothed/8) + (received/8)
 * Uses truncated integer division, matching the >>3 arithmetic shift of the
 * production code for the non-negative gains used here. */
void cng_ref_smooth_gain(cng_ref_engine *e, int16_t receivedGain);

/* Consume one SID / untransmitted / erased CNG frame.
 * hasSID != 0 means a real SID payload with the given gain; hasSID == 0 means
 * an untransmitted (NULL, length 0) or CNG-erased frame that reuses the last
 * received gain.  The first SID after active speech is identified by the
 * engine's own previousActive flag, which cng_ref_note_active() sets.
 * Generates two subframes and closes the frame. */
void cng_ref_decode_sid_frame(cng_ref_engine *e, int16_t receivedGain, int hasSID);

/* Account for a decoded active speech frame: the production decoder re-seeds
 * the CNG generator to 11111 and marks the previous frame active. */
void cng_ref_note_active(cng_ref_engine *e);

/* ---- exposed internal, so tests can pin intermediate values ------------- */

/* Adaptive codebook vector v[n], n in [0,40), for fractional delay
 * fracPitchDelay in {-1,0,1} and integer delay intPitchDelay in [40,103].
 * Written IN PLACE into e->excitation[154 + subframeIndex + n], reading the
 * live buffer, so the same-subframe aliasing of the production code is
 * reproduced when the delay is 40. */
void cng_ref_adaptive_vector(cng_ref_engine *e, int subframeIndex,
                             int fracPitchDelay, int intPitchDelay);

/* Four fixed-codebook impulses of one subframe.  word0 is the raw first
 * pseudo-random word of the subframe (its two low bits are the fractional
 * pitch delay and the next six the integer delay, both skipped here); word1
 * is the fresh second word.  Mirrors the exact field walk and is what the
 * hand-worked example in CNG_REFERENCE.md tabulates. */
void cng_ref_four_pulses(uint16_t word0, uint16_t word1,
                         int position[4], int sign[4]);

#endif /* CNG_REFERENCE_H */
