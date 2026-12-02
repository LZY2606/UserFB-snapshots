/*
 * Portable, width-explicit fixed-point primitives for the GSM 06.10
 * integer codec chain.
 *
 * The original implementation spelled the 16-bit GSM word as ``short''
 * and the 32-bit GSM longword as ``long''.  On the supported target
 * (8-bit bytes, 16-bit short, 32-bit int, long of 32 or 64 bits, all
 * two's complement) ``short'' is exactly 16 bits and ``int'' exactly
 * 32 bits, while ``long'' is not a reliable 32-bit type.  The GSM
 * algorithm is defined in terms of 16/32-bit two's-complement words,
 * so the internal types are bound here to short/int and every shift
 * is expressed as an operation on the corresponding unsigned bit
 * pattern:
 *
 *   - left shifts keep only the low bits of the word width (the
 *     ``low-bit truncation'' rule used by gsm_asl/gsm_L_asl);
 *   - right shifts are arithmetic shifts that round negative values
 *     toward -infinity, implemented as a logical shift of the unsigned
 *     bit pattern (never as a C signed right shift and never as the
 *     truncating division toward zero).
 *
 * These helpers are the single place where width and shift meaning
 * are decided.  Saturation and Q15 rounding still live in add.c /
 * private.h and follow the original GSM rules.
 */

#ifndef	PORTABLE_FIXED_H
#define	PORTABLE_FIXED_H

typedef short			gsm_word16;	/* exactly 16 signed bits  */
typedef int			gsm_long32;	/* exactly 32 signed bits  */
typedef unsigned short		gsm_uword16;	/* unsigned 16-bit word    */
typedef unsigned int		gsm_ulong32;	/* unsigned 32-bit longword */

/* Compile-time width guards: a negative array size fails the build if
 * the platform does not provide the widths the GSM integer chain needs. */
typedef char gsm_pf_check_word16  [ (sizeof(gsm_word16)  == 2) ? 1 : -1 ];
typedef char gsm_pf_check_uword16[ (sizeof(gsm_uword16)  == 2) ? 1 : -1 ];
typedef char gsm_pf_check_long32  [ (sizeof(gsm_long32)  == 4) ? 1 : -1 ];
typedef char gsm_pf_check_ulong32 [ (sizeof(gsm_ulong32) == 4) ? 1 : -1 ];

/* C99 has ``static inline``; fall back to plain static for strict C89
 * builds (the development gate compiles with -std=c99). */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
#  define GSM_PF_INLINE static inline
#else
#  define GSM_PF_INLINE static
#endif

/*
 * Left shift of a 16/32-bit word by n (0 <= n < width).  The result
 * is the shifted value truncated to the low width bits, exactly as
 * the original ``(word)(a << n)'' / ``(longword)(a << n)'' assignments
 * behaved on a two's-complement machine, but without invoking undefined
 * behavior for negative operands.
 */
GSM_PF_INLINE gsm_word16 gsm_shl16(gsm_word16 a, int n)
{
	return (gsm_word16)( (gsm_uword16)((gsm_uword16)a << n) );
}

GSM_PF_INLINE gsm_long32 gsm_shl32(gsm_long32 a, int n)
{
	return (gsm_long32)( (gsm_ulong32)((gsm_ulong32)a << n) );
}

/*
 * Arithmetic (floor) right shift of a 16/32-bit word by n
 * (0 <= n < width).  The result is floor(a / 2^n): negative odd
 * values round toward -infinity (e.g. -5 >> 1 == -3, -5 >> 2 == -2).
 *
 * It is deliberately NOT a C signed right shift (whose arithmetic
 * behavior is implementation-defined) and NOT the C truncating
 * division toward zero.  For non-negative a the unsigned bit shift is
 * exact; for negative a the magnitude is shifted with the
 * ``ceil(-a / 2^n) = ((-a - 1) >> n) + 1`` quotient/remainder rule
 * using a wide signed intermediate, so no width overflow is possible
 * even for the minimum word value.
 */
GSM_PF_INLINE gsm_word16 gsm_sar16(gsm_word16 a, int n)
{
	if (a >= 0) return (gsm_word16)( (gsm_uword16)a >> n );
	return (gsm_word16)( -( (int)(((int)(-a) - 1) >> n) + 1 ) );
}

GSM_PF_INLINE gsm_long32 gsm_sar32(gsm_long32 a, int n)
{
	if (a >= 0) return (gsm_long32)( (gsm_ulong32)a >> n );
	{
		long long magnitude = -(long long)a;	/* up to 2^31	*/
		long long ceiled    = ((magnitude - 1) >> n) + 1;
		return (gsm_long32)( -ceiled );
	}
}

#endif	/* PORTABLE_FIXED_H */
