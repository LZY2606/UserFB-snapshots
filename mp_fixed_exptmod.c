#include "tommath_private.h"
#ifdef MP_FIXED_EXPTMOD_C
/* LibTomMath, multiple-precision integer library -- Tom St Denis */
/* SPDX-License-Identifier: Unlicense */

/*
 * Fixed public-width, schedule-independent modular exponentiation.
 *
 * The public API and the scheduling/aliasing/clear contracts are
 * documented in tommath.h next to mp_fixed_expt_init().  This file is the
 * implementation of the fixed schedule:
 *
 *   - all limb arrays have the public width N = mod_limbs;
 *   - the exponent loop walks exactly W = exp_bits public bit positions;
 *   - the product kernel always runs N*N MAC iterations (the square uses
 *     the very same kernel, there is no trimmed sqr path);
 *   - the Montgomery reduction always runs N outer steps, N inner MACs
 *     each and a fixed carry-propagation range whose length is a fixed
 *     function of (N, ix);
 *   - the reduced residue is canonicalised with a fixed N-limb
 *     subtraction and a branchless masked selection;
 *   - the per-bit conditional multiply is always computed and selected
 *     with a branchless masked limb move.
 *
 * Consequently every loop count and every recorded index trajectory is a
 * function of (N, W) only and is identical for every exponent value.  The
 * only data-dependent quantities are the bit masks applied by the
 * selections; no secret value is used as a loop bound, a branch condition
 * or a table index.
 *
 * Arithmetic safety: every multiply-accumulate is evaluated in mp_word
 * (2*MP_DIGIT_BIT container bits) with mp_digit operands masked to
 * MP_DIGIT_BIT bits, so the same carry bounds as the library's baseline
 * schoolbook/Montgomery loops hold for any N.  The Montgomery radix is
 * R = B**N with B = 2**MP_DIGIT_BIT; rho is the usual
 * -m[0]**(-1) mod B from mp_montgomery_setup().
 */

struct mp_fixed_expt_ctx {
   int n;          /* public modulus limb width N */
   int wbits;      /* public exponent bit width W */
   int elimbs;     /* number of limbs needed for W bits: ceil(W/D) */
   mp_digit rho;   /* Montgomery rho = -m[0]^-1 mod B */
   mp_digit *m;    /* modulus padded to N limbs */
   mp_digit *rmod; /* R mod m, i.e. the Montgomery form of 1 */
   mp_digit *r2;   /* R^2 mod m, for converting a base to Montgomery form */
   mp_digit *bin;  /* prepared base, N limbs */
   mp_digit *e;    /* prepared exponent, elimbs limbs */
   mp_digit *r;    /* accumulator, N limbs (Montgomery domain) */
   mp_digit *bas;  /* base in Montgomery form, N limbs */
   mp_digit *t;    /* scratch for the always-computed conditional product */
   mp_digit *d;    /* scratch for the conditional subtraction result */
   mp_digit *u;    /* product/reduction work area, 2*N+2 limbs */
};

/* Append one real loop-site record.  With tr == NULL the whole audit path
 * compiles to a NULL test and nothing is allocated or recorded. */
static void fexpt_emit(mp_fexpt_trace *tr, int kind, int phase,
                        int i, int j, int k)
{
   if (tr != NULL) {
      if (tr->len < tr->cap) {
         mp_fexpt_event *ev = &tr->ev[tr->len++];
         ev->kind  = kind;
         ev->phase = phase;
         ev->i     = i;
         ev->j     = j;
         ev->k     = k;
      } else {
         tr->overflow = 1;
      }
   }
}

size_t mp_fixed_expt_trace_capacity(const mp_fixed_expt_ctx *c)
{
   size_t n = (size_t)c->n;
   size_t w = (size_t)c->wbits;
   /*
    * Events per fixed multiply+reduce block:
    *   product MAC N^2 + row carry stores N
    *   reduction MAC N^2 + fixed carry slots N(N+3)/2
    *   conditional subtraction N + masked select N
    * => E_MUL = (5N^2 + 9N)/2
    * Events for a reduction-only block:
    *   E_RED = (3N^2 + 7N)/2
    * One call emits one base-conversion multiply, W bit events plus two
    * multiply blocks and N select events per bit, and one final
    * reduction.  The extra 64 is a margin.
    */
   size_t emul = ((size_t)5 * n * n + (size_t)9 * n) / 2u;
   size_t ered = ((size_t)3 * n * n + (size_t)7 * n) / 2u;
   return emul + w * (1u + (size_t)2 * emul + n) + ered + 64u;
}

mp_err mp_fixed_expt_trace_init(mp_fexpt_trace *tr, const mp_fixed_expt_ctx *c)
{
   size_t cap;

   if (tr == NULL || c == NULL) {
      return MP_VAL;
   }
   tr->cap      = 0;
   tr->len      = 0;
   tr->ev       = NULL;
   tr->overflow = 0;

   cap = mp_fixed_expt_trace_capacity(c);
   if (cap > (size_t)-1 / sizeof(mp_fexpt_event)) {
      return MP_VAL;
   }
   tr->ev = (mp_fexpt_event *)MP_MALLOC(cap * sizeof(mp_fexpt_event));
   if (tr->ev == NULL) {
      return MP_MEM;
   }
   tr->cap = cap;
   return MP_OKAY;
}

void mp_fixed_expt_trace_clear(mp_fexpt_trace *tr)
{
   if (tr == NULL) {
      return;
   }
   if (tr->ev != NULL) {
      s_mp_zero_buf(tr->ev, tr->cap * sizeof(mp_fexpt_event));
      MP_FREE(tr->ev, tr->cap * sizeof(mp_fexpt_event));
   }
   tr->ev       = NULL;
   tr->cap      = 0;
   tr->len      = 0;
   tr->overflow = 0;
}

/* Compare a non-negative ordinary mp_int a against the fixed N-limb b.
 * Returns MP_LT/MP_EQ/MP_GT.  Preparation only; never part of the schedule. */
static int fexpt_cmp_mp_fixed(const mp_int *a, const mp_digit *b, int n)
{
   int i;

   if (a->used > n) {
      return MP_GT;
   }
   for (i = n - 1; i >= 0; --i) {
      mp_digit av = (i < a->used) ? a->dp[i] : (mp_digit)0;
      if (av != b[i]) {
         return (av > b[i]) ? MP_GT : MP_LT;
      }
   }
   return MP_EQ;
}

/* Fixed-width schoolbook product u = a*b into c->u (2N limbs + guard).
 * All N*N MAC iterations and the N row-carry stores execute regardless
 * of the operand values. */
static void fexpt_mul_fixed(mp_fixed_expt_ctx *c, const mp_digit *a,
                            const mp_digit *b, mp_fexpt_trace *tr, int phase)
{
   const int n = c->n;
   mp_digit *u = c->u;
   int i, j;

   s_mp_zero_digs(u, 2 * n + 2);

   for (i = 0; i < n; ++i) {
      mp_digit carry = 0;
      for (j = 0; j < n; ++j) {
         mp_word r = (mp_word)u[i + j] +
                     ((mp_word)a[i] * (mp_word)b[j]) +
                     (mp_word)carry;
         u[i + j] = (mp_digit)(r & (mp_word)MP_MASK);
         carry    = (mp_digit)(r >> (mp_word)MP_DIGIT_BIT);
         fexpt_emit(tr, MP_FEXPT_EV_MUL_MAC, phase, i, j, i + j);
      }
      /* The row carry lands at u[i+N], which is still zero at this point
       * (earlier rows only reach u[i+N-1]). */
      u[i + n] = carry;
      fexpt_emit(tr, MP_FEXPT_EV_MUL_CARRY, phase, i, n, i + n);
   }
}

/* Fixed-width Montgomery reduction of the 2N-limb product in u with radix
 * R = B^N.  On entry u[0..2N-1] holds the product and u[2N] is a guard
 * zero.  On exit out[0..N-1] holds the canonical residue in [0, m).
 *
 * The carry propagation after each outer step runs a fixed number of
 * slots (N-ix+1, covering positions ix+N .. 2N) instead of the data
 * dependent while-loop of the generic reducer; with the mp_word carry
 * bounds above the carry is fully absorbed by position 2N. */
static void fexpt_red_core(mp_fixed_expt_ctx *c, mp_digit *u, mp_digit *out,
                           mp_fexpt_trace *tr, int phase)
{
   const int n = c->n;
   const mp_digit *m = c->m;
   const mp_digit rho = c->rho;
   mp_digit *d = c->d;
   int ix, iy, k;
   mp_digit borrow;
   mp_digit keep_mask;
   mp_digit mask;

   for (ix = 0; ix < n; ++ix) {
      mp_digit mu = (mp_digit)(((mp_word)u[ix] * (mp_word)rho) &
                               (mp_word)MP_MASK);
      mp_digit carry = 0;

      for (iy = 0; iy < n; ++iy) {
         mp_word r = (mp_word)u[ix + iy] +
                     ((mp_word)mu * (mp_word)m[iy]) +
                     (mp_word)carry;
         u[ix + iy] = (mp_digit)(r & (mp_word)MP_MASK);
         carry      = (mp_digit)(r >> (mp_word)MP_DIGIT_BIT);
         fexpt_emit(tr, MP_FEXPT_EV_RED_MAC, phase, ix, iy, ix + iy);
      }

      for (k = 0; k < n - ix + 1; ++k) {
         int pos = ix + n + k;
         mp_word r = (mp_word)u[pos] + (mp_word)carry;
         u[pos]  = (mp_digit)(r & (mp_word)MP_MASK);
         carry   = (mp_digit)(r >> (mp_word)MP_DIGIT_BIT);
         fexpt_emit(tr, MP_FEXPT_EV_RED_CARRY, phase, ix, k, pos);
      }
   }

   /* Shift by N digits is implicit: the pre-conditional residue is
    * u[N..2N] (N+1 limbs; u[2N] is the 0/1 top limb).  Compute
    * d = u[N..2N-1] - m with the same fixed borrow idiom as s_mp_sub. */
   borrow = 0;
   for (ix = 0; ix < n; ++ix) {
      d[ix]   = (mp_digit)((u[n + ix] - m[ix]) - borrow);
      borrow  = d[ix] >> (MP_SIZEOF_BITS(mp_digit) - 1u);
      d[ix]  &= MP_MASK;
      fexpt_emit(tr, MP_FEXPT_EV_CONDSUB, phase, ix, 0, 0);
   }

   /* keep the residue when u[2N] == 0 and the low subtraction borrowed
    * (residue < m); otherwise select d.  mask is all-ones (keep u) or
    * all-zero (use d); no branch and no secret-dependent index. */
   mask       = (mp_digit)(borrow & (mp_digit)(1u - (unsigned)u[2 * n]));
   keep_mask  = (mp_digit)0 - mask;
   for (ix = 0; ix < n; ++ix) {
      out[ix] = (mp_digit)((u[n + ix] & keep_mask) |
                            (d[ix] & (mp_digit)(~keep_mask)));
      fexpt_emit(tr, MP_FEXPT_EV_CSEL_RES, phase, ix, 0, 0);
   }
}

/* One fixed modular multiply: product followed by Montgomery reduction
 * and the canonical conditional subtraction.  a/b/out may alias: the
 * product is fully formed in c->u before out is written. */
static void fexpt_mont_mul(mp_fixed_expt_ctx *c, const mp_digit *a,
                           const mp_digit *b, mp_digit *out,
                           mp_fexpt_trace *tr, int phase)
{
   fexpt_mul_fixed(c, a, b, tr, phase);
   fexpt_red_core(c, c->u, out, tr, phase);
}

mp_err mp_fixed_expt_init(mp_fixed_expt_ctx **ctxp, const mp_int *modulus,
                          int mod_limbs, int exp_bits)
{
   mp_fixed_expt_ctx *c;
   mp_int R, Rmod, R2, R2mod;
   mp_err err;
   int elimbs, i;
   size_t ebits_limbs;

   if (ctxp == NULL) {
      return MP_VAL;
   }
   *ctxp = NULL;

   if ((modulus == NULL) || (mod_limbs <= 0) || (exp_bits <= 0)) {
      return MP_VAL;
   }
   /* The public modulus is positive and odd (mp_isodd also rejects zero). */
   if (!mp_isodd(modulus)) {
      return MP_VAL;
   }
   /* The modulus value must fit the public limb width. */
   if (modulus->used > mod_limbs) {
      return MP_VAL;
   }
   /* Keep every int loop bound / shift count overflow-safe. */
   if (mod_limbs > (INT_MAX - 4) / 2) {
      return MP_VAL;
   }
   if ((size_t)mod_limbs * (size_t)MP_DIGIT_BIT > (size_t)INT_MAX) {
      return MP_VAL;
   }
   ebits_limbs = ((size_t)exp_bits + (size_t)MP_DIGIT_BIT - 1u) /
                 (size_t)MP_DIGIT_BIT;
   if (ebits_limbs > (size_t)INT_MAX) {
      return MP_VAL;
   }
   elimbs = (int)ebits_limbs;

   c = (mp_fixed_expt_ctx *)MP_CALLOC(1, sizeof(*c));
   if (c == NULL) {
      return MP_MEM;
   }
   c->n      = mod_limbs;
   c->wbits  = exp_bits;
   c->elimbs = elimbs;

   c->m    = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->rmod = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->r2   = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->bin  = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->r    = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->bas  = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->t    = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->d    = (mp_digit *)MP_CALLOC((size_t)mod_limbs, sizeof(mp_digit));
   c->e    = (mp_digit *)MP_CALLOC((size_t)elimbs, sizeof(mp_digit));
   c->u    = (mp_digit *)MP_CALLOC((size_t)(2 * mod_limbs + 2),
                                   sizeof(mp_digit));
   if ((c->m == NULL) || (c->rmod == NULL) || (c->r2 == NULL) ||
       (c->bin == NULL) || (c->r == NULL) || (c->bas == NULL) ||
       (c->t == NULL) || (c->d == NULL) || (c->e == NULL) ||
       (c->u == NULL)) {
      mp_fixed_expt_clear(c);
      return MP_MEM;
   }

   /* Zero-pad the public modulus into its fixed N-limb buffer. */
   for (i = 0; i < modulus->used; ++i) {
      c->m[i] = modulus->dp[i] & MP_MASK;
   }

   /* Montgomery rho for this odd modulus (depends only on m[0]). */
   err = mp_montgomery_setup(modulus, &c->rho);
   if (err != MP_OKAY) {
      mp_fixed_expt_clear(c);
      return err;
   }

   /* Precompute R mod m and R^2 mod m with ordinary mp_int arithmetic;
    * this is context initialization, where allocation is allowed. */
   err = mp_init(&R);
   if (err != MP_OKAY) {
      mp_fixed_expt_clear(c);
      return err;
   }
   err = mp_init(&Rmod);
   if (err != MP_OKAY) {
      mp_clear(&R);
      mp_fixed_expt_clear(c);
      return err;
   }
   err = mp_init(&R2);
   if (err != MP_OKAY) {
      mp_clear_multi(&Rmod, &R, NULL);
      mp_fixed_expt_clear(c);
      return err;
   }
   err = mp_init(&R2mod);
   if (err != MP_OKAY) {
      mp_clear_multi(&R2, &Rmod, &R, NULL);
      mp_fixed_expt_clear(c);
      return err;
   }

   err = mp_2expt(&R, (int)((size_t)mod_limbs * (size_t)MP_DIGIT_BIT));
   if (err == MP_OKAY) {
      err = mp_mod(&R, modulus, &Rmod);
   }
   if (err == MP_OKAY) {
      err = mp_mul(&Rmod, &Rmod, &R2);
   }
   if (err == MP_OKAY) {
      err = mp_mod(&R2, modulus, &R2mod);
   }
   if (err != MP_OKAY) {
      mp_clear_multi(&R2mod, &R2, &Rmod, &R, NULL);
      mp_fixed_expt_clear(c);
      return err;
   }

   for (i = 0; i < mod_limbs; ++i) {
      c->rmod[i] = (i < Rmod.used) ? (Rmod.dp[i] & MP_MASK) : (mp_digit)0;
      c->r2[i]   = (i < R2mod.used) ? (R2mod.dp[i] & MP_MASK) : (mp_digit)0;
   }

   mp_clear_multi(&R2mod, &R2, &Rmod, &R, NULL);

   *ctxp = c;
   return MP_OKAY;
}

void mp_fixed_expt_clear(mp_fixed_expt_ctx *c)
{
   if (c == NULL) {
      return;
   }

   /* Erase every modulus, exponent, precomputed and scratch limb buffer
    * before returning its memory to the allocator. */
   if (c->m != NULL)   MP_FREE_DIGS(c->m, c->n);
   if (c->rmod != NULL) MP_FREE_DIGS(c->rmod, c->n);
   if (c->r2 != NULL)  MP_FREE_DIGS(c->r2, c->n);
   if (c->bin != NULL)  MP_FREE_DIGS(c->bin, c->n);
   if (c->r != NULL)    MP_FREE_DIGS(c->r, c->n);
   if (c->bas != NULL)  MP_FREE_DIGS(c->bas, c->n);
   if (c->t != NULL)    MP_FREE_DIGS(c->t, c->n);
   if (c->d != NULL)    MP_FREE_DIGS(c->d, c->n);
   if (c->e != NULL)    MP_FREE_DIGS(c->e, c->elimbs);
   if (c->u != NULL)    MP_FREE_DIGS(c->u, 2 * c->n + 2);

   /* Erase the context struct itself (rho and all pointers) then free. */
   s_mp_zero_buf(c, sizeof(*c));
   MP_FREE(c, sizeof(*c));
}

mp_err mp_fixed_exptmod_traced(mp_fixed_expt_ctx *c, const mp_int *base,
                               const mp_int *exp, mp_int *out,
                               mp_fexpt_trace *tr)
{
   int n, w, i, bp;
   mp_err err;

   if ((c == NULL) || (base == NULL) || (exp == NULL) || (out == NULL)) {
      return MP_VAL;
   }
   if ((tr != NULL) && ((tr->ev == NULL) || (tr->cap == 0u))) {
      return MP_VAL;
   }

   n = c->n;
   w = c->wbits;

   /* ---------------- per-call preparation (inspection/copy only) ---- */
   if (mp_isneg(base) || mp_isneg(exp)) {
      return MP_VAL;
   }
   /* Base must be in the public range [0, modulus). */
   if (fexpt_cmp_mp_fixed(base, c->m, n) >= MP_EQ) {
      return MP_VAL;
   }
   /* Exponent must fit the public bit width. */
   if ((exp->used > c->elimbs) || (mp_count_bits(exp) > w)) {
      return MP_VAL;
   }

   s_mp_zero_digs(c->bin, n);
   for (i = 0; i < base->used && i < n; ++i) {
      c->bin[i] = base->dp[i] & MP_MASK;
   }

   s_mp_zero_digs(c->e, c->elimbs);
   for (i = 0; i < exp->used && i < c->elimbs; ++i) {
      c->e[i] = exp->dp[i] & MP_MASK;
   }

   /* Accumulator starts at R mod m (Montgomery representation of 1). */
   for (i = 0; i < n; ++i) {
      c->r[i] = c->rmod[i];
   }

   /* Convert the public base into Montgomery form: bas = base*R mod m. */
   fexpt_mont_mul(c, c->bin, c->r2, c->bas, tr, MP_FEXPT_PH_BASECONV);

   /* ---------------- fixed schedule over all W public bits ---------- */
   for (bp = w - 1; bp >= 0; --bp) {
      int bitpos_limb = bp / MP_DIGIT_BIT;
      int bitpos_bit  = bp % MP_DIGIT_BIT;
      int bit = (int)((c->e[bitpos_limb] >> bitpos_bit) & (mp_digit)1u);
      mp_digit sel_mask;

      fexpt_emit(tr, MP_FEXPT_EV_BIT, MP_FEXPT_PH_NONE, bp, 0, 0);

      /* Every bit performs the identical fixed square.  r aliases the
       * output of the multiply, which is safe because the product is
       * fully built in c->u before r is overwritten. */
      fexpt_mont_mul(c, c->r, c->r, c->r, tr, MP_FEXPT_PH_SQR);

      /* Every bit also computes the conditional product; the exponent bit
       * only drives the branchless masked selection below. */
      fexpt_mont_mul(c, c->r, c->bas, c->t, tr, MP_FEXPT_PH_CMUL);

      sel_mask = (mp_digit)0 - (mp_digit)(unsigned)bit;
      for (i = 0; i < n; ++i) {
         c->r[i] = (mp_digit)((c->r[i] & (mp_digit)(~sel_mask)) |
                              (c->t[i] & sel_mask));
         fexpt_emit(tr, MP_FEXPT_EV_CSEL_EXP, MP_FEXPT_PH_CMUL, i, 0, 0);
      }
   }

   /* Final Montgomery reduction cancels the single R factor, yielding
    * base**exp mod m in canonical fixed-width limbs. */
   s_mp_zero_digs(c->u, 2 * n + 2);
   for (i = 0; i < n; ++i) {
      c->u[i] = c->r[i];
   }
   fexpt_red_core(c, c->u, c->r, tr, MP_FEXPT_PH_FINAL);

   if ((tr != NULL) && (tr->overflow != 0)) {
      return MP_BUF;
   }

   /* ---------------- finalization: canonical mp_int (measured apart) -- */
   err = mp_grow(out, n);
   if (err != MP_OKAY) {
      return err;
   }
   for (i = 0; i < n; ++i) {
      out->dp[i] = c->r[i];
   }
   out->used = n;
   out->sign = MP_ZPOS;
   mp_clamp(out);

   return MP_OKAY;
}

mp_err mp_fixed_exptmod(mp_fixed_expt_ctx *c, const mp_int *base,
                         const mp_int *exp, mp_int *out)
{
   return mp_fixed_exptmod_traced(c, base, exp, out, NULL);
}

#endif
