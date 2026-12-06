/*
 * Portable fixed point arithmetic for the GSM 06.10 integer path.
 *
 * The original code relied on three things that are not guaranteed by
 * ISO C, even though they happened to work on the historical targets:
 *
 *	1. "long" is exactly 32 bits wide,
 *	2. left shifts of negative values keep the two's complement
 *	   bit pattern,
 *	3. right shifts of negative values are arithmetic.
 *
 * This header makes every bit width and every shift direction explicit.
 * It assumes only an 8 bit byte, a 16 bit two's complement short, a
 * 32 bit two's complement int, and a long that is at least 32 bits
 * (32 or 64 in practice).  No signed left shift and no signed right
 * shift on a negative value is ever emitted by the helpers below; the
 * few raw shifts that remain in the library operate on non-negative
 * values or on unsigned types only.
 *
 * Four different kinds of operations must not be confused with each
 * other:
 *
 *	- 16/32 bit signed quantities (word / longword),
 *	- wide intermediate products, computed in int64_t so the full
 *	  product is visible before any truncation,
 *	- saturating arithmetic, which clamps to the word range,
 *	- deliberate low-bit truncation, which keeps the low bits of
 *	  a two's complement value without saturation.
 *
 * Arithmetic right shifts round negative values towards minus
 * infinity (i.e. they are true floor divisions by a power of two);
 * ordinary C integer division, which rounds towards zero, is never
 * used as a substitute.
 */

#ifndef PORTABLE_H
#define PORTABLE_H

#include <stdint.h>

#include "private.h"

/*
 * Exact-width two's complement views of the GSM word sizes.
 * int16_t/int32_t are guaranteed to be two's complement since C23 and
 * are the natural fixed width types on every supported target.
 */
typedef int16_t		gsm_int16_t;
typedef int32_t		gsm_int32_t;
typedef int64_t		gsm_int64_t;
typedef uint16_t	gsm_uint16_t;
typedef uint32_t	gsm_uint32_t;
typedef uint64_t	gsm_uint64_t;

/*
 * Reinterpret the bit pattern of a signed 16/32 bit word as its
 * unsigned counterpart, and back.  Conversions to the unsigned type
 * reduce modulo 2**N, conversions back are implementation defined in
 * C99/C11 but specified as the two's complement value in C23; on the
 * supported machines they compile to a no-op move.
 */
static inline gsm_uint16_t gsm_u16(word a)
{
	return (gsm_uint16_t)a;
}

static inline gsm_uint32_t gsm_u32(longword a)
{
	return (gsm_uint32_t)a;
}

static inline word gsm_w16(gsm_uint16_t a)
{
	return (word)a;
}

static inline longword gsm_w32(gsm_uint32_t a)
{
	return (longword)a;
}

/*
 * Arithmetic right shift, rounding towards minus infinity.
 *
 * Only the branch for 0 <= n < width is expected on the hot path; the
 * remaining cases mirror the historical gsm_asr/gsm_L_asr boundary
 * behaviour (including the negative-count reverse moves, which are
 * left shifts) so existing callers keep their exact return values.
 */
static inline word gsm_sar16(word a, int n)
{
	gsm_uint16_t u;

	if (n >= 16) return a < 0 ? (word)-1 : 0;
	if (n <= 0) {
		if (n <= -16) return 0;
		return gsm_w16((gsm_uint16_t)(gsm_u16(a) << -n));
	}
	u = gsm_u16(a);
	if (a >= 0) return (word)(u >> n);
	/*
	 * Floor division by 2**n.  An unsigned shift alone would zero
	 * the sign position instead of sign extending it, so OR in the
	 * high (16-n) sign bits: this yields -1 for -1 >> 1, i.e. the
	 * minus-infinity rounding that C's towards-zero division does
	 * not provide.
	 */
	return gsm_w16((gsm_uint16_t)((u >> n) |
	                              ((gsm_uint16_t)0xFFFFu << (16 - n))));
}

static inline longword gsm_sar32(longword a, int n)
{
	gsm_uint32_t u;

	if (n >= 32) return a < 0 ? (longword)-1 : 0;
	if (n <= 0) {
		if (n <= -32) return 0;
		return gsm_w32((gsm_uint32_t)(gsm_u32(a) << -n));
	}
	u = gsm_u32(a);
	if (a >= 0) return (longword)(u >> n);
	return gsm_w32((gsm_uint32_t)((u >> n) |
	                              ((gsm_uint32_t)0xFFFFFFFFu << (32 - n))));
}

/*
 * Signed left shift with low 16/32 bit truncation, i.e. the exact
 * two's complement result of (a * 2**n) modulo 2**16 / 2**32.
 * This is a truncating operation, never a saturating one.
 *
 * Shift counts outside the word width and negative counts (which
 * reverse into arithmetic right shifts) preserve the historical
 * gsm_asl/gsm_L_asl return values.
 */
static inline word gsm_shl16(word a, int n)
{
	if (n >= 16) return 0;
	if (n <= -16) return a < 0 ? (word)-1 : 0;
	if (n < 0) return gsm_sar16(a, -n);
	return gsm_w16((gsm_uint16_t)(gsm_u16(a) << n));
}

static inline longword gsm_shl32(longword a, int n)
{
	if (n >= 32) return 0;
	if (n <= -32) return a < 0 ? (longword)-1 : 0;
	if (n < 0) return gsm_sar32(a, -n);
	return gsm_w32((gsm_uint32_t)(gsm_u32(a) << n));
}

/*
 * Q15 fractional products.  The multiplication is carried out in the
 * full 64 bit signed product even though the 16x16->32 bit result can
 * never exceed 2**30, so every widening step is visible.  The special
 * MIN_WORD * MIN_WORD case keeps the GSM convention (saturate to
 * MAX_WORD for the rounded variant, use the raw product for the plain
 * one); the arithmetic shift happens in 32 bits, before narrowing.
 */
static inline word gsm_mul16(word a, word b)
{
	gsm_int64_t prod;

	if (a == MIN_WORD && b == MIN_WORD) return MAX_WORD;
	prod = (gsm_int64_t)a * (gsm_int64_t)b;
	return (word)gsm_sar32((longword)prod, 15);
}

/* Rounded Q15 multiplication: add 2**14 before the arithmetic shift. */
static inline word gsm_mul16_r(word a, word b)
{
	gsm_int64_t prod;

	if (a == MIN_WORD && b == MIN_WORD) return MAX_WORD;
	prod = (gsm_int64_t)a * (gsm_int64_t)b + 16384;
	return (word)gsm_sar32((longword)prod, 15);
}

/*
 * 32 bit L_mult: the 31 bit product is shifted left by one and
 * truncated to 32 bits.  The MIN_WORD/MIN_WORD combination is excluded
 * by the standard; callers continue to assert that.
 */
static inline longword gsm_lmul16(word a, word b)
{
	gsm_int64_t prod = (gsm_int64_t)a * (gsm_int64_t)b;
	return gsm_w32((gsm_uint32_t)(gsm_u32((longword)prod) << 1));
}

/* Saturating 16 bit addition/subtraction. */
static inline word gsm_sat_add16(word a, word b)
{
	gsm_int32_t sum = (gsm_int32_t)a + (gsm_int32_t)b;

	if (sum > MAX_WORD) return MAX_WORD;
	if (sum < MIN_WORD) return MIN_WORD;
	return (word)sum;
}

static inline word gsm_sat_sub16(word a, word b)
{
	gsm_int32_t diff = (gsm_int32_t)a - (gsm_int32_t)b;

	if (diff > MAX_WORD) return MAX_WORD;
	if (diff < MIN_WORD) return MIN_WORD;
	return (word)diff;
}

/* Saturating 32 bit addition/subtraction. */
static inline longword gsm_sat_add32(longword a, longword b)
{
	gsm_int64_t sum = (gsm_int64_t)a + (gsm_int64_t)b;

	if (sum > MAX_LONGWORD) return MAX_LONGWORD;
	if (sum < MIN_LONGWORD) return MIN_LONGWORD;
	return (longword)sum;
}

static inline longword gsm_sat_sub32(longword a, longword b)
{
	gsm_int64_t diff = (gsm_int64_t)a - (gsm_int64_t)b;

	if (diff > MAX_LONGWORD) return MAX_LONGWORD;
	if (diff < MIN_LONGWORD) return MIN_LONGWORD;
	return (longword)diff;
}

/*
 * GSM absolute value: the magnitude of MIN_WORD cannot be represented
 * in a signed 16 bit word, so the standard maps it to MAX_WORD.
 */
static inline word gsm_abs16(word a)
{
	return a < 0 ? (a == MIN_WORD ? MAX_WORD : (word)(-a)) : a;
}

#endif /* PORTABLE_H */
