#include "tommath_private.h"
#ifdef S_MP_MUL_SMALL_C
/* LibTomMath, multiple-precision integer library -- Tom St Denis */
/* SPDX-License-Identifier: Unlicense */

/* Multiply a very large mp_int by a much smaller one.
 *
 * This is the shape driven by Horner evaluation of integer polynomials at a
 * small-ish point (and by Kronecker substitution / mixed-radix conversion):
 * the accumulator grows to tens of thousands of digits while the point x has
 * only a few dozen to a couple of hundred digits.  For that shape the generic
 * dispatch is a bad fit:
 *
 *  - the plain schoolbook loop carries one dependency chain through every
 *    product cell (the carry `u` of one iteration feeds the next), which keeps
 *    the tight inner loop latency-bound;
 *  - once the smaller operand reaches MP_MUL_KARATSUBA_CUTOFF, the balance
 *    multiplier slices the large operand into blocks the size of the small
 *    one and runs a full recursive mp_mul per block, followed by a digit
 *    shift and an accumulator add per block.  That is O(n/m) allocations,
 *    recursive dispatches and O(n^2/m) shift/add traffic for what is really
 *    a single O(n*m) product.
 *
 * The routine below is a column (Comba-style) sweep over the whole product:
 * each output column's products are summed in a double-width mp_word and the
 * base-MP_DIGIT carry is normalized only once per column.  The inner loops
 * are simple fixed-trip-count multiply-accumulate chains that the compiler
 * unrolls into several independent accumulators, so the multiply throughput
 * is not serialized by a per-cell carry.
 *
 * The smaller operand is limited to MP_MAX_COMBA digits.  That is the same
 * bound s_mp_mul_comba relies on: a column holds at most that many products
 * of MP_DIGIT-bit digits and, together with the incoming carry, the whole
 * column total stays below 2^(2*MP_DIGIT_BIT * ... ) i.e. inside mp_word.
 *
 * The magnitude product is written into a fresh temporary mp_int and exchanged
 * into c, so c may alias either input (c == a or c == b), exactly like
 * s_mp_mul does.  Signs are handled by the caller mp_mul.
 */
mp_err s_mp_mul_small(const mp_int *a, const mp_int *b, mp_int *c)
{
   const mp_int *lo = a;   /* operand with the most digits */
   const mp_int *sh = b;   /* operand with the fewest digits */
   mp_int t;
   mp_err err;
   int n, m, k, j;
   mp_word carry;

   if (a->used < b->used) {
      MP_EXCH(const mp_int *, lo, sh);
   }
   n = lo->used;
   m = sh->used;

   /* Defensive fallbacks for shapes the dispatcher does not route here. */
   if ((n <= 0) || (m <= 0) || (m > MP_MAX_COMBA)) {
      return s_mp_mul(a, b, c, a->used + b->used + 1);
   }

   if ((err = mp_init_size(&t, n + m)) != MP_OKAY) {
      return err;
   }
   t.used = n + m;

   carry = 0;

   /* Left edge columns 0 .. m-2: column k has k+1 product terms. */
   for (k = 0; k < (m - 1); k++) {
      mp_word w = carry;
      for (j = 0; j <= k; j++) {
         w += (mp_word)lo->dp[k - j] * (mp_word)sh->dp[j];
      }
      t.dp[k] = (mp_digit)(w & (mp_word)MP_MASK);
      carry = w >> (mp_word)MP_DIGIT_BIT;
   }

   /* Middle columns m-1 .. n-1: every digit of sh participates.  This is
    * the bulk of the work (n-m columns times m products). */
   for (k = m - 1; k < n; k++) {
      mp_word w = carry;
      for (j = 0; j < m; j++) {
         w += (mp_word)lo->dp[k - j] * (mp_word)sh->dp[j];
      }
      t.dp[k] = (mp_digit)(w & (mp_word)MP_MASK);
      carry = w >> (mp_word)MP_DIGIT_BIT;
   }

   /* Right edge columns n .. n+m-2: column k has m - (k-n+1) terms. */
   for (k = n; k <= (n + m - 2); k++) {
      mp_word w = carry;
      int j0 = k - n + 1;
      for (j = j0; j < m; j++) {
         w += (mp_word)lo->dp[k - j] * (mp_word)sh->dp[j];
      }
      t.dp[k] = (mp_digit)(w & (mp_word)MP_MASK);
      carry = w >> (mp_word)MP_DIGIT_BIT;
   }

   /* The carry out of the last product column is the topmost result digit;
    * the convolution identity for an n*m digit product keeps it below the
    * digit base. */
   t.dp[n + m - 1] = (mp_digit)carry;

   mp_clamp(&t);
   mp_exch(&t, c);
   mp_clear(&t);
   return MP_OKAY;
}
#endif
