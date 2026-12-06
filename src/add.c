/*
 * Copyright 1992 by Jutta Degener and Carsten Bormann, Technische
 * Universitaet Berlin.  See the accompanying file "COPYRIGHT" for
 * details.  THERE IS ABSOLUTELY NO WARRANTY FOR THIS SOFTWARE.
 */

/* $Header: /tmp_amd/presto/export/kbs/jutta/src/gsm/RCS/add.c,v 1.6 1996/07/02 09:57:33 jutta Exp $ */

/*
 *  See private.h / portable.h for the inlined versions of the same
 *  fixed point rules.  Every operation here spells out its width and
 *  whether it saturates or truncates; no signed shift is left to the
 *  compiler's discretion.
 */

#include	<stdio.h>
#include	<assert.h>

#include	"private.h"
#include	"gsm.h"
#include	"proto.h"

word gsm_add P2((a,b), word a, word b)
{
	return gsm_sat_add16(a, b);
}

word gsm_sub P2((a,b), word a, word b)
{
	return gsm_sat_sub16(a, b);
}

word gsm_mult P2((a,b), word a, word b)
{
	if (a == MIN_WORD && b == MIN_WORD) return MAX_WORD;
	return (word)gsm_sar32((longword)((gsm_int64_t)a * (gsm_int64_t)b), 15);
}

word gsm_mult_r P2((a,b), word a, word b)
{
	gsm_int64_t prod;

	if (b == MIN_WORD && a == MIN_WORD) return MAX_WORD;

	/*
	 * Rounded Q15 product.  The historical code returned
	 * (prod >> 15) & 0xFFFF, i.e. the low 16 bits of the shifted
	 * two's complement value; the signed narrowing below is the
	 * same value without relying on signed shift behaviour.
	 */
	prod = (gsm_int64_t)a * (gsm_int64_t)b + 16384;
	return (word)gsm_sar32((longword)prod, 15);
}

word gsm_abs P1((a), word a)
{
	return gsm_abs16(a);
}

longword gsm_L_mult P2((a,b),word a, word b)
{
	assert( a != MIN_WORD || b != MIN_WORD );
	return gsm_lmul16(a, b);
}

longword gsm_L_add P2((a,b), longword a, longword b)
{
	return gsm_sat_add32(a, b);
}

longword gsm_L_sub P2((a,b), longword a, longword b)
{
	return gsm_sat_sub32(a, b);
}

static unsigned char const bitoff[ 256 ] = {
	 8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4,
	 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
	 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
	 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
	 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

word gsm_norm P1((a), longword a )
/*
 * the number of left shifts needed to normalize the 32 bit
 * variable L_var1 for positive values on the interval
 *
 * with minimum of
 * minimum of 1073741824  (01000000000000000000000000000000) and
 * maximum of 2147483647  (01111111111111111111111111111111)
 *
 *
 * and for negative values on the interval with
 * minimum of -2147483648 (-10000000000000000000000000000000) and
 * maximum of -1073741824 ( -1000000000000000000000000000000).
 *
 * in order to normalize the result, the following
 * operation must be done: L_norm_var1 = L_var1 << norm( L_var1 );
 *
 * (That's 'ffs', only from the left, not the right..)
 */
{
	gsm_uint32_t u;

	assert(a != 0);

	if (a < 0) {
		if (a <= -1073741824) return 0;
		u = (gsm_uint32_t)~a;
	}
	else u = (gsm_uint32_t)a;

	/*
	 * All bit operations work on the unsigned magnitude view, so
	 * every shift is well defined regardless of signedness rules.
	 */
	return    u & 0xffff0000u
		? ( u & 0xff000000u
		  ?  -1 + bitoff[ 0xFF & (u >> 24) ]
		  :   7 + bitoff[ 0xFF & (u >> 16) ] )
		: ( u & 0xff00u
		  ?  15 + bitoff[ 0xFF & (u >> 8) ]
		  :  23 + bitoff[ 0xFF & u ] );
}

longword gsm_L_asl P2((a,n), longword a, int n)
{
	/*
	 * Truncating 32 bit left shift.  Boundary and negative-count
	 * behaviour is part of the function's contract and lives in
	 * gsm_shl32, which uses unsigned word operations only.
	 */
	return gsm_shl32(a, n);
}

word gsm_asl P2((a,n), word a, int n)
{
	return gsm_shl16(a, n);
}

longword gsm_L_asr P2((a,n), longword a, int n)
{
	/*
	 * Floor-rounding arithmetic right shift, including the old
	 * boundary rules (n >= 32 -> sign extension, n <= -32 -> 0,
	 * negative n -> reverse into a left shift).
	 */
	return gsm_sar32(a, n);
}

word gsm_asr P2((a,n), word a, int n)
{
	return gsm_sar16(a, n);
}

/*
 *  (From p. 46, end of section 4.2.5)
 *
 *  NOTE: The following lines gives [sic] one correct implementation
 *  	  of the div(num, denum) arithmetic operation.  Compute div
 *        which is the integer division of num by denum: with denum
 *	  >= num > 0
 */

word gsm_div P2((num,denum), word num, word denum)
{
	gsm_int32_t	L_num   = num;
	gsm_int32_t	L_denum = denum;
	word		div 	= 0;
	int		k 	= 15;

	/* The parameter num sometimes becomes zero.
	 * Although this is explicitly guarded against in 4.2.5,
	 * we assume that the result should then be zero as well.
	 */

	/* assert(num != 0); */

	assert(num >= 0 && denum >= num);
	if (num == 0)
	    return 0;

	/*
	 * Both accumulators stay non-negative and within 16 bits of
	 * magnitude here, so the left shifts cannot overflow a 32 bit
	 * word and are well defined.
	 */
	while (k--) {
		div   <<= 1;
		L_num <<= 1;

		if (L_num >= L_denum) {
			L_num -= L_denum;
			div++;
		}
	}

	return div;
}
