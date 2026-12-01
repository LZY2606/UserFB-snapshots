/**
 * Aften: A/52 audio encoder - AC-3 high-frequency coupling
 *
 * Implements the coupling channel syntax of ATSC A/52:2018
 * (sections 5.3.3 coupling strategy, 5.4.3 coupling coordinates and
 * exponents, 7.4 bit allocation, 7.5 coupling reconstruction).
 *
 * When coupling is enabled for an ordinary stereo stream, the left and
 * right MDCT spectra of the configured high-frequency range are replaced
 * by one shared common spectrum.  Per coupling band each channel gets a
 * quantized coupling coordinate (mstrcplco/cplcoexp/cplcomant) and the
 * right channel may be phase-inverted (phsflg) to avoid cancellation.
 * The common spectrum goes through the same exponent extraction,
 * masking/BAP and mantissa quantization pipeline as a normal channel
 * and its mantissas share the ternary/quinary grouping state with the low
 * frequency channel mantissas in AC-3 read order.
 */

#ifndef COUPLING_H
#define COUPLING_H

#include "a52enc.h"

/* Validate the coupling-related parameters of an AftenContext.
 * Returns 0 when the combination is supported, non-zero otherwise.
 * When use_coupling is 0 the range parameters are ignored. */
int coupling_validate_params(const AftenContext *s);

/* Compute the coupling geometry for a frame from the context parameters.
 * Called from frame_init(); only fills fields when coupling is enabled. */
void coupling_setup_frame(A52Context *ctx, A52Frame *frame);

/* Analyze all six blocks of a frame: build the common spectrum, derive
 * and quantize the per-band coordinates/phase, and encode the coupling
 * exponents.  Must run after MDCT/rematrixing and before channel
 * exponent processing. */
void coupling_analyze_frame(A52ThreadContext *tctx);

/* Prepare PSD and masking curves for the coupling spectrum of one block
 * (uses the frame bit-allocation parameters and the coupling fast gain). */
void coupling_prepare_block(A52ThreadContext *tctx, int blk);

/* Derive the coupling BAP classes exactly as the bundled A/52 decoder does
 * for the transmitted SNR/BA fields at raw quality Q, and store them as
 * encoder spec BAP values (0..15) in block->cpl_bap.  This guarantees the
 * encoder's mantissa packing consumes exactly the bits the decoder reads. */
void coupling_decoder_bap(A52ThreadContext *tctx, int blk, int q_raw);

/* Compute the coupling BAP arrays for one block at the given converted SNR
 * offset (legacy encoder-math path, kept for the preparation/counting hooks). */
void coupling_calc_bap_block(A52ThreadContext *tctx, int blk, int snr_offset);

/* Fixed syntax bits contributed by coupling for ONE block (strategy,
 * band structure, coordinates, phase flags and the cplleake field;
 * excludes the cplexpstr/exponent payload and the cpl SNR word). */
int coupling_count_block_bits(const A52Frame *frame);

/* Total coupling exponent syntax bits for the frame (cplexpstr +
 * cplabsexp + grouped exponent codes across all blocks). */
int coupling_count_exp_bits(const A52Frame *frame);

/* Write the per-block coupling strategy, chincpl, phase-in-use, frequency
 * codes, band structure, coordinates and phsflg in AC-3 bitstream order. */
void coupling_write_strategy(A52ThreadContext *tctx, BitWriter *bw, int blk);

/* Write the cplleake field (placed after the SNR offset section). */
void coupling_write_cplleake(A52ThreadContext *tctx, BitWriter *bw, int blk);

/* Write the 2-bit cplexpstr for a block (before channel exp strategies). */
void coupling_write_expstr(A52ThreadContext *tctx, BitWriter *bw, int blk);

/* Write cplabsexp and the grouped coupling exponent codes. */
void coupling_write_exponents(A52ThreadContext *tctx, BitWriter *bw, int blk);

/* Write the 7-bit coupling SNR/BA word (cplba.bai). */
void coupling_write_snr_word(A52ThreadContext *tctx, BitWriter *bw, int blk);

/* Count the mantissa bits of one range while sharing the grouped-mantissa
 * counters (bap 1/2/4 ternary/quinary packing). */
void coupling_count_segment(const uint8_t *bap, int start, int end,
                            int mant_cnt[5], int *bits);

/* Write the quantized mantissas of one range using the AC-3 packing. */
void coupling_write_mant_range(BitWriter *bw, const uint16_t *qmant,
                               const uint8_t *bap, int start, int end);

#endif /* COUPLING_H */
