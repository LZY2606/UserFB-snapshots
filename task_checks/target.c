/*
 * task_checks/target.c -- verification target for the fixed public-width
 * constant-schedule modular exponentiation entry added to LibTomMath.
 *
 * This file is linked (by task_review/bin/cc wrapper + task_review/driver.c,
 * or by an explicit driver link) with the LibTomMath static library built
 * with either -DMP_32BIT or -DMP_64BIT.  It deliberately defines no main():
 * task_review/driver.c provides main() and walks task_cases/task_case_count
 * over the normal/boundary/compatibility groups.
 *
 * Coverage:
 *   normal        hand-computable results + cross-check against mp_exptmod
 *                 on small integers and deterministic multi-limb vectors.
 *   boundary      modulus 1, exponent 0, base range edges, width/range
 *                 rejection, init/call failure contracts, aliasing, clear.
 *   compatibility the prepared compute phase is exercised through the real
 *                 traced core: per-kind loop counts and the full limb
 *                 read/write index trajectory (product MACs, Montgomery
 *                 reduction MACs, fixed carry propagation, conditional
 *                 subtraction and both masked selections, including the
 *                 final reduction) are compared across different exponents
 *                 sharing one public (N, W).  Exact counts and the expected
 *                 index patterns are asserted independently of mere call
 *                 counts.
 *
 * All numbers are local small integers or deterministic hex literals; no
 * randomness or network input is used.
 */
#include "task_review/check.h"
#include "tommath.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int t_hex(mp_int *a, const char *hex)
{
   return mp_read_radix(a, hex, 16);
}

static int t_eq_hex(const mp_int *a, const char *hex)
{
   mp_int t;
   int eq = 0;
   if (mp_init(&t) != MP_OKAY) {
      return 0;
   }
   if (mp_read_radix(&t, hex, 16) == MP_OKAY) {
      eq = (mp_cmp(a, &t) == MP_EQ);
   }
   mp_clear(&t);
   return eq;
}

/* Public limb width that fits the modulus plus `pad` extra zero limbs. */
static int t_width_for_bits(const mp_int *m, int pad)
{
   int bits = mp_count_bits(m);
   int limbs = (bits + MP_DIGIT_BIT - 1) / MP_DIGIT_BIT;
   return limbs + pad;
}

/*
 * Run the new fixed entry and the legacy mp_exptmod on one vector and
 * compare.  Returns 0 on full success, otherwise a distinct error code
 * (diagnostics are printed).  expect_hex may be NULL.
 */
static int t_cross_row(const char *mhex, const char *bhex, const char *ehex,
                       int N, int W, const char *expect_hex)
{
   mp_int m, b, e, rf, ro;
   mp_fixed_expt_ctx *ctx = NULL;
   int rc = 0;

   if (mp_init_multi(&m, &b, &e, &rf, &ro, NULL) != MP_OKAY) {
      return 2;
   }
   if (t_hex(&m, mhex) != MP_OKAY || t_hex(&b, bhex) != MP_OKAY ||
       t_hex(&e, ehex) != MP_OKAY) {
      printf("  [cross] bad hex vector m=%s b=%s e=%s\n", mhex, bhex, ehex);
      rc = 3;
      goto done;
   }
   if (mp_fixed_expt_init(&ctx, &m, N, W) != MP_OKAY) {
      printf("  [cross] init failed m=%s N=%d W=%d\n", mhex, N, W);
      rc = 4;
      goto done;
   }
   if (mp_fixed_exptmod(ctx, &b, &e, &rf) != MP_OKAY) {
      printf("  [cross] fixed exptmod failed m=%s e=%s N=%d W=%d\n", mhex, ehex, N, W);
      rc = 5;
      goto done;
   }
   if (mp_exptmod(&b, &e, &m, &ro) != MP_OKAY) {
      printf("  [cross] legacy mp_exptmod failed m=%s e=%s\n", mhex, ehex);
      rc = 6;
      goto done;
   }
   if (mp_cmp(&rf, &ro) != MP_EQ) {
      printf("  [cross] mismatch m=%s b=%s e=%s N=%d W=%d\n", mhex, bhex, ehex, N, W);
      rc = 7;
      goto done;
   }
   if (expect_hex != NULL && !t_eq_hex(&rf, expect_hex)) {
      printf("  [cross] hand expectation failed m=%s b=%s e=%s want=%s\n",
             mhex, bhex, ehex, expect_hex);
      rc = 8;
      goto done;
   }
done:
   mp_fixed_expt_clear(ctx);
   mp_clear_multi(&m, &b, &e, &rf, &ro, NULL);
   return rc;
}

/* ------------------------------------------------------------------ */
/* group: normal -- hand results + legacy cross-check                 */
/* ------------------------------------------------------------------ */

static int case_normal_hand(void)
{
   printf("TARGET BUILD MP_DIGIT_BIT=%d sizeof(mp_digit)=%zu\n",
          MP_DIGIT_BIT, (size_t)sizeof(mp_digit));

   /* 5^13 mod 97 = 29 (the same vector used by task_checks/baseline.c). */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 97);
      mp_set_u32(&b, 5);
      mp_set_u32(&e, 13);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 8) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 29) == MP_EQ);
      TASK_CHECK(t_eq_hex(&r, "1D"));
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   /* 3^7 = 2187; 2187 mod 101 = 66. */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 101);
      mp_set_u32(&b, 3);
      mp_set_u32(&e, 7);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 8) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 66) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   /* 2^8 mod 257 = 256 (=-1 mod 257). */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 257);
      mp_set_u32(&b, 2);
      mp_set_u32(&e, 8);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 16) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 256) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   /* 7^5 = 16807; 16807 mod 13 = 11.  N=1/W=4 exercise exact widths. */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 13);
      mp_set_u32(&b, 7);
      mp_set_u32(&e, 5);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 1, 4) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 11) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   /* 4^3 mod 7 = 64 mod 7 = 1 (base already reduced into [0,m)). */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 7);
      mp_set_u32(&b, 4);
      mp_set_u32(&e, 3);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 1, 4) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 1) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   return 0;
}

static int case_normal_crosscheck(void)
{
   /* Deterministic vectors: local small integers plus fixed multi-limb
    * hex numbers.  N is chosen portably from the modulus bit length and
    * the compiled MP_DIGIT_BIT, with extra padding limbs in some rows. */
   struct row {
      const char *m; const char *b; const char *e; int W; const char *want;
   };
   static const struct row rows[] = {
      /* small, hand-checked expectations */
      {"61", "5", "D", 8, "1D"},                 /* 5^13 mod 97 = 29 */
      {"65", "3", "7", 8, "42"},                 /* 3^7 mod 101 = 66 */
      {"101", "2", "8", 16, "100"},              /* 2^8 mod 257 = 256 */
      {"61", "60", "2", 8, "1"},                 /* 96^2 mod 97 = 1 */
      {"61", "60", "3", 8, "60"},                /* 96^3 mod 97 = 96 */
      {"61", "5", "0", 16, "1"},                 /* exponent zero -> 1 */
      {"61", "0", "FFFF", 16, "0"},              /* base zero -> 0 */
      /* 129-bit odd multi-limb modulus, 64-bit exponent patterns */
      {"123456789ABCDEF123456789ABCDEF1", "123456789ABCDEF",
       "0123456789ABCDEF", 64, NULL},
      {"123456789ABCDEF123456789ABCDEF1", "DEADBEEFCAFEBABE",
       "FFFFFFFFFFFFFFFF", 64, NULL},
      /* 128-bit odd modulus, 128-bit exponent patterns */
      {"A0000000000000000000000000000001", "2",
       "0123456789ABCDEF0123456789ABCDEF", 128, NULL},
      {"A0000000000000000000000000000001",
       "123456789ABCDEF0123456789ABCDEF",
       "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", 128, NULL},
      /* ~196-bit odd modulus with a matching 192-bit exponent (48 hex F) */
      {"FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF",
       "123456789ABCDEF",
       "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF",
       192, NULL},
      /* same small vector but with a heavily padded public N=6 */
      {"61", "5", "D", 32, "1D"}
   };
   size_t i;
   mp_int mtmp;

   TASK_CHECK(mp_init(&mtmp) == MP_OKAY);
   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      int N;
      TASK_CHECK(t_hex(&mtmp, rows[i].m) == MP_OKAY);
      if (i == sizeof(rows) / sizeof(rows[0]) - 1) {
         N = 6; /* explicit padded width for the last row */
      } else {
         N = t_width_for_bits(&mtmp, 1);
      }
      TASK_CHECK(N > 0);
      TASK_CHECK(t_cross_row(rows[i].m, rows[i].b, rows[i].e,
                            N, rows[i].W, rows[i].want) == 0);
      printf("  cross row %u ok N=%d W=%d m=%s e=%s\n",
             (unsigned)i, N, rows[i].W, rows[i].m, rows[i].e);
   }
   mp_clear(&mtmp);
   return 0;
}

/* ------------------------------------------------------------------ */
/* group: boundary -- required edge semantics                         */
/* ------------------------------------------------------------------ */

static int case_boundary_edges(void)
{
   /* Modulus 1: every legal input (base in [0,1) => base 0) returns 0,
    * including exponent zero (where the legacy generic entry has a
    * degenerate quirk and may return 1).  Test both exact N=1 and padded
    * N=3 public widths. */
   {
      static const char *exps[] = {"0", "1", "2", "5", "FFFFFFFF"};
      size_t i;
      for (i = 0; i < sizeof(exps) / sizeof(exps[0]); ++i) {
         mp_int m, b, e, r;
         mp_fixed_expt_ctx *ctx = NULL;
         TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
         mp_set_u32(&m, 1);
         mp_set_u32(&b, 0);
         TASK_CHECK(t_hex(&e, exps[i]) == MP_OKAY);
         TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 1, 32) == MP_OKAY);
         TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
         TASK_CHECK(mp_cmp_d(&r, 0) == MP_EQ);
         mp_fixed_expt_clear(ctx);
         mp_clear_multi(&m, &b, &e, &r, NULL);
      }
      for (i = 0; i < sizeof(exps) / sizeof(exps[0]); ++i) {
         mp_int m, b, e, r;
         mp_fixed_expt_ctx *ctx = NULL;
         TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
         mp_set_u32(&m, 1);
         mp_set_u32(&b, 0);
         TASK_CHECK(t_hex(&e, exps[i]) == MP_OKAY);
         TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 3, 32) == MP_OKAY);
         TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
         TASK_CHECK(mp_cmp_d(&r, 0) == MP_EQ);
         mp_fixed_expt_clear(ctx);
         mp_clear_multi(&m, &b, &e, &r, NULL);
      }
   }

   /* Exponent zero with a normal odd modulus returns 1 mod m. */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 97);
      mp_set_u32(&b, 12);
      mp_set_u32(&e, 0);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 16) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 1) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }
   /* ...and with a deterministic multi-limb modulus. */
   {
      const char *mh = "123456789ABCDEF123456789ABCDEF1";
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      int N;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      TASK_CHECK(t_hex(&m, mh) == MP_OKAY);
      mp_set_u32(&b, 7);
      mp_set_u32(&e, 0);
      N = t_width_for_bits(&m, 1);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, N, 128) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 1) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   /* Base 0 and base 1 for a non-trivial modulus. */
   {
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 97);
      mp_set_u32(&e, 12345);
      mp_set_u32(&b, 0);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 24) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 0) == MP_EQ);
      mp_set_u32(&b, 1);
      TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &r) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r, 1) == MP_EQ);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
   }

   return 0;
}

static int case_boundary_contracts(void)
{
   mp_int m, b, e, sentinel, ro;
   mp_fixed_expt_ctx *ctx = NULL;
   mp_fixed_expt_ctx *bad = NULL;

   TASK_CHECK(mp_init_multi(&m, &b, &e, &sentinel, &ro, NULL) == MP_OKAY);

   /* ---- context creation validation ---- */
   mp_set_u32(&m, 97);
   TASK_CHECK(mp_fixed_expt_init(NULL, &m, 2, 8) == MP_VAL);
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 0, 8) == MP_VAL);
   TASK_CHECK(bad == NULL);
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 2, 0) == MP_VAL);
   TASK_CHECK(bad == NULL);
   mp_set_u32(&m, 98); /* even modulus is rejected */
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 2, 8) == MP_VAL);
   TASK_CHECK(bad == NULL);
   mp_set_u32(&m, 0); /* zero modulus is not positive odd */
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 2, 8) == MP_VAL);
   TASK_CHECK(bad == NULL);
   /* modulus that does not fit the advertised limb width */
   TASK_CHECK(t_hex(&m, "123456789ABCDEF123456789ABCDEF1") == MP_OKAY);
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 2, 64) == MP_VAL);
   TASK_CHECK(bad == NULL);
   /* non-odd multi-limb modulus rejected */
   TASK_CHECK(t_hex(&m, "123456789ABCDEF123456789ABCDEF0") == MP_OKAY);
   TASK_CHECK(mp_fixed_expt_init(&bad, &m, 8, 64) == MP_VAL);
   TASK_CHECK(bad == NULL);

   /* ---- a good context ---- */
   mp_set_u32(&m, 97);
   TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 8) == MP_OKAY);
   TASK_CHECK(ctx != NULL);

   /* ---- failed per-call preparation: context survives, out untouched ---- */
   mp_set_u32(&sentinel, 42);
   mp_set_u32(&b, 100); /* base >= modulus (97) */
   mp_set_u32(&e, 5);
   TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &sentinel) == MP_VAL);
   TASK_CHECK(mp_cmp_d(&sentinel, 42) == MP_EQ);

   mp_set_u32(&b, 5);
   {
      /* an exponent whose bit length exceeds the narrow public W=4 */
      mp_fixed_expt_ctx *narrow = NULL;
      mp_int en;
      TASK_CHECK(mp_init(&en) == MP_OKAY);
      mp_set_u32(&m, 97);
      TASK_CHECK(mp_fixed_expt_init(&narrow, &m, 2, 4) == MP_OKAY);
      mp_set_u32(&en, 16); /* 16 = 2^4 needs 5 bits > W=4 */
      mp_set_u32(&sentinel, 7);
      TASK_CHECK(mp_fixed_exptmod(narrow, &b, &en, &sentinel) == MP_VAL);
      TASK_CHECK(mp_cmp_d(&sentinel, 7) == MP_EQ);
      /* negative exponent rejected */
      en.sign = MP_NEG;
      TASK_CHECK(mp_fixed_exptmod(narrow, &b, &en, &sentinel) == MP_VAL);
      TASK_CHECK(mp_cmp_d(&sentinel, 7) == MP_EQ);
      /* narrow context still works after failed preparation */
      mp_set_u32(&en, 13); /* 13 needs exactly 4 bits == W */
      TASK_CHECK(mp_fixed_exptmod(narrow, &b, &en, &sentinel) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&sentinel, 29) == MP_EQ);
      mp_fixed_expt_clear(narrow);
      mp_clear(&en);
   }

   /* the original W=8 context is still usable after the failed call */
   mp_set_u32(&e, 13);
   TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, &sentinel) == MP_OKAY);
   TASK_CHECK(mp_cmp_d(&sentinel, 29) == MP_EQ);

   /* ---- NULL argument handling ---- */
   TASK_CHECK(mp_fixed_exptmod(NULL, &b, &e, &sentinel) == MP_VAL);
   TASK_CHECK(mp_fixed_exptmod(ctx, NULL, &e, &sentinel) == MP_VAL);
   TASK_CHECK(mp_fixed_exptmod(ctx, &b, NULL, &sentinel) == MP_VAL);
   TASK_CHECK(mp_fixed_exptmod(ctx, &b, &e, NULL) == MP_VAL);
   mp_fixed_expt_clear(NULL); /* must be a safe no-op */
   TASK_CHECK(1);

   /* ---- input/output aliasing: out may be base or exponent ---- */
   {
      mp_int ab, ae, want;
      mp_fixed_expt_ctx *actx = NULL;
      TASK_CHECK(mp_init_multi(&ab, &ae, &want, NULL) == MP_OKAY);
      mp_set_u32(&m, 97);
      mp_set_u32(&ab, 5);
      mp_set_u32(&ae, 13);
      TASK_CHECK(mp_fixed_expt_init(&actx, &m, 2, 8) == MP_OKAY);
      TASK_CHECK(mp_exptmod(&ab, &ae, &m, &want) == MP_OKAY);
      /* out aliases base */
      TASK_CHECK(mp_fixed_exptmod(actx, &ab, &ae, &ab) == MP_OKAY);
      TASK_CHECK(mp_cmp(&ab, &want) == MP_EQ);
      /* out aliases exponent */
      mp_set_u32(&ab, 5);
      mp_set_u32(&ae, 13);
      TASK_CHECK(mp_exptmod(&ab, &ae, &m, &want) == MP_OKAY);
      TASK_CHECK(mp_fixed_exptmod(actx, &ab, &ae, &ae) == MP_OKAY);
      TASK_CHECK(mp_cmp(&ae, &want) == MP_EQ);
      mp_fixed_expt_clear(actx);
      mp_clear_multi(&ab, &ae, &want, NULL);
   }

   /* ---- repeated init/clear cycles exercise workspace erase/free paths ---- */
   {
      int cycle;
      for (cycle = 0; cycle < 16; ++cycle) {
         mp_fixed_expt_ctx *c2 = NULL;
         mp_int mm, bb, ee, rr;
         TASK_CHECK(mp_init_multi(&mm, &bb, &ee, &rr, NULL) == MP_OKAY);
         mp_set_u32(&mm, 1000003); /* odd prime-ish small modulus */
         mp_set_u32(&bb, 12345);
         mp_set_u32(&ee, cycle + 1);
         TASK_CHECK(mp_fixed_expt_init(&c2, &mm, 4, 32) == MP_OKAY);
         TASK_CHECK(mp_fixed_exptmod(c2, &bb, &ee, &rr) == MP_OKAY);
         TASK_CHECK(mp_exptmod(&bb, &ee, &mm, &ro) == MP_OKAY);
         TASK_CHECK(mp_cmp(&rr, &ro) == MP_EQ);
         mp_fixed_expt_clear(c2); /* zeroes m/rho/scratch before free */
         mp_clear_multi(&mm, &bb, &ee, &rr, NULL);
      }
   }

   mp_fixed_expt_clear(ctx);
   mp_clear_multi(&m, &b, &e, &sentinel, &ro, NULL);
   return 0;
}

/* ------------------------------------------------------------------ */
/* group: compatibility -- real limb trace, counts and trajectories   */
/* ------------------------------------------------------------------ */

typedef struct {
   size_t kind[8];
   size_t phase_kind[5][8];
} t_stats;

static void t_collect_stats(const mp_fexpt_trace *tr, t_stats *s)
{
   size_t k;
   memset(s, 0, sizeof(*s));
   for (k = 0; k < tr->len; ++k) {
      const mp_fexpt_event *ev = &tr->ev[k];
      if (ev->kind >= 0 && ev->kind < 8) {
         s->kind[ev->kind]++;
         if (ev->phase >= 0 && ev->phase <= 4) {
            s->phase_kind[ev->phase][ev->kind]++;
         }
      }
   }
}

/* Independent model of the exact per-call event counts for (N, W). */
static void t_expected_counts(int N, int W, size_t kc[8])
{
   size_t mul_blocks = (size_t)1 + (size_t)2 * (size_t)W; /* baseconv + sqr + cmul */
   size_t red_blocks = mul_blocks + 1;                    /* + final reduction */
   size_t carry_per_red = (size_t)N * (size_t)(N + 3) / 2u;
   kc[MP_FEXPT_EV_BIT]        = (size_t)W;
   kc[MP_FEXPT_EV_MUL_MAC]    = mul_blocks * (size_t)N * (size_t)N;
   kc[MP_FEXPT_EV_MUL_CARRY]  = mul_blocks * (size_t)N;
   kc[MP_FEXPT_EV_RED_MAC]   = red_blocks * (size_t)N * (size_t)N;
   kc[MP_FEXPT_EV_RED_CARRY]  = red_blocks * carry_per_red;
   kc[MP_FEXPT_EV_CONDSUB]    = red_blocks * (size_t)N;
   kc[MP_FEXPT_EV_CSEL_RES]   = red_blocks * (size_t)N;
   kc[MP_FEXPT_EV_CSEL_EXP]   = (size_t)W * (size_t)N;
}

static int t_traces_equal(const mp_fexpt_trace *a, const mp_fexpt_trace *b)
{
   size_t k;
   if (a->len != b->len) {
      printf("  [trace] length differs %zu vs %zu\n", a->len, b->len);
      return 1;
   }
   for (k = 0; k < a->len; ++k) {
      if (memcmp(&a->ev[k], &b->ev[k], sizeof(mp_fexpt_event)) != 0) {
         const mp_fexpt_event *x = &a->ev[k];
         const mp_fexpt_event *y = &b->ev[k];
         printf("  [trace] first index-trajectory diff at %zu: "
                "A{kind=%d ph=%d i=%d j=%d k=%d} B{kind=%d ph=%d i=%d j=%d k=%d}\n",
                k, x->kind, x->phase, x->i, x->j, x->k,
                y->kind, y->phase, y->i, y->j, y->k);
         return 1;
      }
   }
   return 0;
}

/* Validate every recorded index against the fixed loop geometry and check
 * the canonical sub-sequence order of each loop family.  Returns 0 ok. */
static int t_check_geometry(const mp_fexpt_trace *tr, int N, int W)
{
   size_t k;
   size_t q_bit = 0, q_mulmac = 0, q_redmac = 0, q_cselres = 0;
   size_t q_cselexp = 0, q_redcarry = 0;

   for (k = 0; k < tr->len; ++k) {
      const mp_fexpt_event *e = &tr->ev[k];
      int q;
      if (e->kind < 0 || e->kind > MP_FEXPT_EV_CSEL_EXP ||
          e->phase < MP_FEXPT_PH_NONE || e->phase > MP_FEXPT_PH_FINAL) {
         printf("  [geom] bad kind/phase at %zu\n", k);
         return 1;
      }
      switch (e->kind) {
      case MP_FEXPT_EV_BIT:
         if (e->i < 0 || e->i >= W) { printf("  [geom] BIT index %d out of W=%d\n", e->i, W); return 1; }
         q = (int)q_bit++;
         if (e->i != W - 1 - q) {
            printf("  [geom] BIT trajectory not MSB-first full width at q=%d i=%d\n", q, e->i);
            return 1;
         }
         break;
      case MP_FEXPT_EV_MUL_MAC:
         if (e->i < 0 || e->i >= N || e->j < 0 || e->j >= N ||
             e->k != e->i + e->j || e->k >= 2 * N) {
            printf("  [geom] MUL_MAC bad indices at %zu\n", k); return 1;
         }
         q = (int)(q_mulmac % (size_t)(N * N)); q_mulmac++;
         if (e->i != q / N || e->j != q % N || e->k != (q / N) + (q % N)) {
            printf("  [geom] MUL_MAC order wrong at global %zu q=%d\n", k, q); return 1;
         }
         break;
      case MP_FEXPT_EV_MUL_CARRY:
         if (e->i < 0 || e->i >= N || e->j != N || e->k != e->i + N) {
            printf("  [geom] MUL_CARRY bad indices at %zu\n", k); return 1;
         }
         break;
      case MP_FEXPT_EV_RED_MAC:
         if (e->i < 0 || e->i >= N || e->j < 0 || e->j >= N ||
             e->k != e->i + e->j || e->k >= 2 * N) {
            printf("  [geom] RED_MAC bad indices at %zu\n", k); return 1;
         }
         q = (int)(q_redmac % (size_t)(N * N)); q_redmac++;
         if (e->i != q / N || e->j != q % N) {
            printf("  [geom] RED_MAC order wrong at global %zu q=%d\n", k, q); return 1;
         }
         break;
      case MP_FEXPT_EV_RED_CARRY: {
         size_t cper = (size_t)N * (size_t)(N + 3) / 2u;
         size_t r = q_redcarry % cper;
         int ix = 0, kk = 0, acc = 0, found = 0;
         /* rebuild the expected within-block carry slot (ix, kk, pos) */
         for (ix = 0; ix < N && !found; ++ix) {
            int slots = N - ix + 1;
            for (kk = 0; kk < slots; ++kk) {
               if ((size_t)acc == r) {
                  int pos = ix + N + kk;
                  if (e->i != ix || e->j != kk || e->k != pos) {
                     printf("  [geom] RED_CARRY trajectory wrong at %zu r=%zu "
                            "got(%d,%d,%d) want(%d,%d,%d)\n",
                            k, r, e->i, e->j, e->k, ix, kk, pos);
                     return 1;
                  }
                  found = 1;
                  break;
               }
               ++acc;
            }
         }
         if (!found) { printf("  [geom] RED_CARRY model failed\n"); return 1; }
         q_redcarry++;
         if (e->i < 0 || e->i >= N || e->k < 0 || e->k > 2 * N) {
            printf("  [geom] RED_CARRY position out of range at %zu\n", k); return 1;
         }
         break;
      }
      case MP_FEXPT_EV_CONDSUB:
      case MP_FEXPT_EV_CSEL_RES:
         if (e->i < 0 || e->i >= N) { printf("  [geom] select/sub limb index bad at %zu\n", k); return 1; }
         if (e->kind == MP_FEXPT_EV_CSEL_RES) {
            q = (int)(q_cselres % (size_t)N); q_cselres++;
            if (e->i != q) { printf("  [geom] CSEL_RES order wrong\n"); return 1; }
         }
         break;
      case MP_FEXPT_EV_CSEL_EXP:
         if (e->i < 0 || e->i >= N || e->phase != MP_FEXPT_PH_CMUL) {
            printf("  [geom] CSEL_EXP bad at %zu\n", k); return 1;
         }
         q = (int)(q_cselexp % (size_t)N); q_cselexp++;
         if (e->i != q) { printf("  [geom] CSEL_EXP order wrong\n"); return 1; }
         break;
      default:
         printf("  [geom] unhandled kind at %zu\n", k);
         return 1;
      }
   }
   return 0;
}

static int case_compat_trace_invariance(void)
{
   /* Matrix A: deterministic multi-limb modulus, public (N,W) fixed while
    * the exponent bit pattern varies from 1 bit (e=1) to all-W-ones and
    * includes zero and alternating/sparse patterns. */
   {
      const char *mh = "123456789ABCDEF123456789ABCDEF1";
      const char *bh = "123456789ABCDEF";
      static const char *exps[] = {
         "0", "1", "8000000000000000", "A5A5A5A5A5A5A5A5",
         "5AA5AA5AA5AA5AA5", "FFFFFFFFFFFFFFFF"
      };
      enum { NEXP = (int)(sizeof(exps) / sizeof(exps[0])) };
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      mp_fexpt_trace tr[NEXP];
      int N, W = 64, i;

      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      TASK_CHECK(t_hex(&m, mh) == MP_OKAY);
      TASK_CHECK(t_hex(&b, bh) == MP_OKAY);
      N = t_width_for_bits(&m, 2);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, N, W) == MP_OKAY);
      for (i = 0; i < NEXP; ++i) {
         TASK_CHECK(mp_fixed_expt_trace_init(&tr[i], ctx) == MP_OKAY);
      }
      for (i = 0; i < NEXP; ++i) {
         mp_int ro;
         TASK_CHECK(mp_init(&ro) == MP_OKAY);
         TASK_CHECK(t_hex(&e, exps[i]) == MP_OKAY);
         TASK_CHECK(mp_fixed_exptmod_traced(ctx, &b, &e, &r, &tr[i]) == MP_OKAY);
         TASK_CHECK(tr[i].overflow == 0);
         TASK_CHECK(mp_exptmod(&b, &e, &m, &ro) == MP_OKAY);
         TASK_CHECK(mp_cmp(&r, &ro) == MP_EQ);
         mp_clear(&ro);
         printf("  [traceA] exp=%-18s events=%zu\n", exps[i], tr[i].len);
      }
      for (i = 1; i < NEXP; ++i) {
         TASK_CHECK(t_traces_equal(&tr[0], &tr[i]) == 0);
      }
      TASK_CHECK(t_check_geometry(&tr[0], N, W) == 0);
      for (i = 0; i < NEXP; ++i) {
         mp_fixed_expt_trace_clear(&tr[i]);
      }
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
      printf("  [traceA] %d different exponents share one identical "
             "(N=%d,W=%d) limb index trajectory\n", NEXP, N, W);
   }

   /* Matrix B: small modulus with N=2, W=16 (W not a multiple of the
    * digit width in either supported config the same way) and exponents
    * spanning actual bit lengths 0..16. */
   {
      static const char *exps[] = {"0", "1", "10", "8000", "A5A5", "FFFF"};
      enum { NEXP = (int)(sizeof(exps) / sizeof(exps[0])) };
      mp_int m, b, e, r;
      mp_fixed_expt_ctx *ctx = NULL;
      mp_fexpt_trace tr[NEXP];
      int i;

      TASK_CHECK(mp_init_multi(&m, &b, &e, &r, NULL) == MP_OKAY);
      mp_set_u32(&m, 97);
      mp_set_u32(&b, 5);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 2, 16) == MP_OKAY);
      for (i = 0; i < NEXP; ++i) {
         TASK_CHECK(mp_fixed_expt_trace_init(&tr[i], ctx) == MP_OKAY);
      }
      for (i = 0; i < NEXP; ++i) {
         TASK_CHECK(t_hex(&e, exps[i]) == MP_OKAY);
         TASK_CHECK(mp_fixed_exptmod_traced(ctx, &b, &e, &r, &tr[i]) == MP_OKAY);
         TASK_CHECK(tr[i].overflow == 0);
      }
      for (i = 1; i < NEXP; ++i) {
         TASK_CHECK(t_traces_equal(&tr[0], &tr[i]) == 0);
      }
      TASK_CHECK(t_check_geometry(&tr[5], 2, 16) == 0);
      for (i = 0; i < NEXP; ++i) {
         mp_fixed_expt_trace_clear(&tr[i]);
      }
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, NULL);
      printf("  [traceB] %d exponents at (N=2,W=16) have identical trajectories\n", NEXP);
   }

   /* Matrix C: N=1,W=4 against modulus 13, exponents 0 and 15 (the
    * tightest fixed geometry; every 4-bit pattern uses the same trace). */
   {
      mp_int m, b, e, r0, r15, ro;
      mp_fixed_expt_ctx *ctx = NULL;
      mp_fexpt_trace tr0, tr15;
      TASK_CHECK(mp_init_multi(&m, &b, &e, &r0, &r15, &ro, NULL) == MP_OKAY);
      mp_set_u32(&m, 13);
      mp_set_u32(&b, 7);
      TASK_CHECK(mp_fixed_expt_init(&ctx, &m, 1, 4) == MP_OKAY);
      TASK_CHECK(mp_fixed_expt_trace_init(&tr0, ctx) == MP_OKAY);
      TASK_CHECK(mp_fixed_expt_trace_init(&tr15, ctx) == MP_OKAY);
      mp_set_u32(&e, 0);
      TASK_CHECK(mp_fixed_exptmod_traced(ctx, &b, &e, &r0, &tr0) == MP_OKAY);
      TASK_CHECK(mp_cmp_d(&r0, 1) == MP_EQ); /* 7^0 mod 13 */
      mp_set_u32(&e, 15);
      TASK_CHECK(mp_fixed_exptmod_traced(ctx, &b, &e, &r15, &tr15) == MP_OKAY);
      TASK_CHECK(mp_exptmod(&b, &e, &m, &ro) == MP_OKAY);
      /* hand check: 7^15 mod 13 == 5 (7^3=5, 7^6=-1, 7^12=1 -> 7^15=5) */
      TASK_CHECK(mp_cmp(&r15, &ro) == MP_EQ);
      TASK_CHECK(mp_cmp_d(&r15, 5) == MP_EQ);
      TASK_CHECK(t_traces_equal(&tr0, &tr15) == 0);
      TASK_CHECK(t_check_geometry(&tr15, 1, 4) == 0);
      mp_fixed_expt_trace_clear(&tr0);
      mp_fixed_expt_trace_clear(&tr15);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r0, &r15, &ro, NULL);
      printf("  [traceC] e=0 vs e=15 at (N=1,W=4) identical trajectory\n");
   }

   return 0;
}

static int case_compat_trace_structure(void)
{
   /* Exact loop-count / index-trajectory audit on one prepared call with
    * (N=2, W=16), modulus 97, base 5, exponent 0xA5 (actual bit length 8,
    * i.e. the schedule still walks all 16 public bits). */
   enum { N = 2, W = 16 };
   mp_int m, b, e, r, ro;
   mp_fixed_expt_ctx *ctx = NULL;
   mp_fexpt_trace tr;
   t_stats st;
   size_t want[8];
   int k;

   TASK_CHECK(mp_init_multi(&m, &b, &e, &r, &ro, NULL) == MP_OKAY);
   mp_set_u32(&m, 97);
   mp_set_u32(&b, 5);
   TASK_CHECK(t_hex(&e, "A5") == MP_OKAY);
   TASK_CHECK(mp_fixed_expt_init(&ctx, &m, N, W) == MP_OKAY);
   TASK_CHECK(mp_fixed_expt_trace_init(&tr, ctx) == MP_OKAY);
   TASK_CHECK(mp_fixed_exptmod_traced(ctx, &b, &e, &r, &tr) == MP_OKAY);
   TASK_CHECK(tr.overflow == 0);
   TASK_CHECK(mp_exptmod(&b, &e, &m, &ro) == MP_OKAY);
   TASK_CHECK(mp_cmp(&r, &ro) == MP_EQ); /* traced phase still computes correctly */

   t_collect_stats(&tr, &st);
   t_expected_counts(N, W, want);
   for (k = 0; k < 8; ++k) {
      TASK_CHECK(st.kind[k] == want[k]);
      printf("  [count] kind=%d got=%zu expected=%zu\n", k, st.kind[k], want[k]);
   }
   TASK_CHECK(tr.len == want[MP_FEXPT_EV_BIT] + want[MP_FEXPT_EV_MUL_MAC] +
              want[MP_FEXPT_EV_MUL_CARRY] + want[MP_FEXPT_EV_RED_MAC] +
              want[MP_FEXPT_EV_RED_CARRY] + want[MP_FEXPT_EV_CONDSUB] +
              want[MP_FEXPT_EV_CSEL_RES] + want[MP_FEXPT_EV_CSEL_EXP]);

   /* Phase-resolved counts prove the final reduction and every conditional
    * selection are actually in the traced prepared phase. */
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_NONE][MP_FEXPT_EV_BIT] == (size_t)W);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_BASECONV][MP_FEXPT_EV_MUL_MAC] ==
              (size_t)N * (size_t)N);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_SQR][MP_FEXPT_EV_MUL_MAC] ==
              (size_t)W * (size_t)N * (size_t)N);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_CMUL][MP_FEXPT_EV_MUL_MAC] ==
              (size_t)W * (size_t)N * (size_t)N);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_CMUL][MP_FEXPT_EV_CSEL_EXP] ==
              (size_t)W * (size_t)N);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_FINAL][MP_FEXPT_EV_RED_MAC] ==
              (size_t)N * (size_t)N);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_FINAL][MP_FEXPT_EV_RED_CARRY] ==
              (size_t)N * (size_t)(N + 3) / 2u);
   TASK_CHECK(st.phase_kind[MP_FEXPT_PH_FINAL][MP_FEXPT_EV_CSEL_RES] == (size_t)N);
   /* Every reduction block (baseconv + 2W loop blocks + final) carries a
    * conditional subtraction and a masked selection of exactly N limbs. */
   TASK_CHECK(st.kind[MP_FEXPT_EV_CONDSUB] ==
              ((size_t)1 + (size_t)2 * W + 1) * N);
   TASK_CHECK(st.kind[MP_FEXPT_EV_CSEL_RES] ==
              ((size_t)1 + (size_t)2 * W + 1) * N);

   /* Exact index-order geometry for the whole stream. */
   TASK_CHECK(t_check_geometry(&tr, N, W) == 0);

   /* The trace capacity helper must be an upper bound and the event log
    * must fit exactly within what one call can emit. */
   TASK_CHECK(mp_fixed_expt_trace_capacity(ctx) >= tr.len);
   {
      size_t total_records = tr.len;
      mp_fixed_expt_trace_clear(&tr);
      mp_fixed_expt_clear(ctx);
      mp_clear_multi(&m, &b, &e, &r, &ro, NULL);
      printf("  [structure] (N=%d,W=%d) total real limb-site records=%zu; "
             "counts and index trajectories match the fixed schedule\n",
             N, W, total_records);
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* registration consumed by task_review/driver.c                      */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
   {"normal",       "hand_computable_results",      case_normal_hand},
   {"normal",       "legacy_crosscheck_vectors",   case_normal_crosscheck},
   {"boundary",     "required_edge_semantics",      case_boundary_edges},
   {"boundary",     "validation_aliasing_contract", case_boundary_contracts},
   {"compatibility","trace_trajectory_invariance",  case_compat_trace_invariance},
   {"compatibility","trace_counts_and_indices",    case_compat_trace_structure}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
