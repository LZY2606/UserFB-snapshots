/*
 * portable_fixed.c -- portable fixed-point coverage for the libgsm
 * integer (GSM 06.10) encode/decode chain and the WAV49 packing mode.
 *
 * This file is a devcheck test, not part of the shipped library.  It is
 * built together with the library and devcheck/target_main.c by
 * devcheck/target.sh under -O0/-O2, with and without -DSASR and with a
 * full, non-recovering UndefinedBehaviorSanitizer.
 *
 * The three entry points required by devcheck/target_main.c are:
 *
 *     int case_arithmetic(void)   -- shift / width / saturation / Q15 rules
 *     int case_stream(void)      -- signal streams, baseline fingerprints,
 *                                    ordinary-vs-WAV49 comparison
 *     int case_parameters(void)  -- hand-built legal frames and exact PCM
 *
 * Each returns the number of positive assertions it completed; a failed
 * check prints a diagnostic and terminates the process non-zero.  The
 * arithmetic expectations below are computed with independent wide
 * integer arithmetic and quotient/remainder (floor) rules; they never
 * call the production shift/multiply helpers to derive an expected value.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gsm.h"
#include "private.h"

/* ------------------------------------------------------------------ */
/* Minimal assertion accounting                                        */
/* ------------------------------------------------------------------ */

static int g_assert_count;

#define CHECK(cond) do {							\
	++g_assert_count;							\
	if (!(cond)) {								\
		fprintf(stderr, "PORTABLE_CHECK_FAILED %s:%d: %s\n",		\
			__FILE__, __LINE__, #cond);			\
		fflush(stderr);						\
		exit(1);							\
	}									\
} while (0)

/* FNV-style byte/word mix identical to devcheck/baseline.c's fingerprint */
static uint32_t mix32(uint32_t h, unsigned v)
{
	return (h ^ (v & 255u)) * 16777619u;
}

/* Baseline PCM fingerprint: mix the low byte and high byte of every sample */
static uint32_t pcm_fingerprint(const gsm_signal *o, int n)
{
	uint32_t h = 2166136261u;
	int i;
	for (i = 0; i < n; i++) {
		h = mix32(h, (uint16_t)o[i]);
		h = mix32(h, (uint16_t)o[i] >> 8);
	}
	return h;
}

/* ------------------------------------------------------------------ */
/* Independent reference arithmetic (wide integers + floor division)    */
/* ------------------------------------------------------------------ */

/* Floor division of x by 2^n using the C quotient/remainder rule:
 * C division truncates toward zero; a negative remainder means the exact
 * quotient lies one below the truncated one.  This deliberately uses
 * neither shifts nor the production helpers.
 */
static int64_t ref_floor_div_pow2(int64_t x, int n)
{
	int64_t d = INT64_C(1) << n;
	int64_t q = x / d;
	int64_t r = x % d;
	if (r < 0)
		--q;
	return q;
}

/* Reinterpret the low `bits` two's-complement bits of u as a signed value */
static int64_t ref_sign_extend(uint64_t u, int bits)
{
	uint64_t sign_bit = UINT64_C(1) << (bits - 1);
	uint64_t mask = (UINT64_C(1) << bits) - 1;
	u &= mask;
	if (u & sign_bit)
		return (int64_t)(u | ~mask);
	return (int64_t)u;
}

/* Independent model of the guarded gsm_asl/gsm_L_asl contract, including
 * the out-of-width and negative-count (reverse) behaviour.  `bits` is 16
 * or 32 and the in-range forward shift keeps the low `bits` bits.
 * The two models recurse into each other for negative counts.
 */
static int64_t ref_asr(int bits, int64_t a, int n);
static int64_t ref_asl(int bits, int64_t a, int n)
{
	uint64_t mask = (UINT64_C(1) << bits) - 1;

	if (n >= bits)
		return 0;
	if (n <= -bits)
		return a < 0 ? -1 : 0;
	if (n < 0)
		return ref_asr(bits, a, -n);

	return ref_sign_extend(((uint64_t)a & mask) << n, bits);
}

/* Independent model of the guarded gsm_asr/gsm_L_asr contract; the
 * in-range right shift is the floor (toward -infinity) arithmetic shift.
 */
static int64_t ref_asr(int bits, int64_t a, int n)
{
	uint64_t mask = (UINT64_C(1) << bits) - 1;
	int64_t w = ref_sign_extend((uint64_t)a & mask, bits);

	if (n >= bits)
		return a < 0 ? -1 : 0;
	if (n <= -bits)
		return 0;
	if (n < 0)
		return ref_asl(bits, a, -n);

	return ref_floor_div_pow2(w, n);
}

/* Independent saturating references for the 16/32-bit GSM add/sub rules */
static int16_t ref_sat16(int64_t x)
{
	if (x > 32767)
		return (int16_t)32767;
	if (x < -32768)
		return (int16_t)(-32768);
	return (int16_t)x;
}

static int32_t ref_sat32(int64_t x)
{
	if (x > 2147483647)
		return (int32_t)2147483647;
	if (x < -2147483648LL)
		return (int32_t)(-2147483648);
	return (int32_t)x;
}

/* Independent Q15 multiply (no rounding), with the GSM MIN*MIN special */
static int16_t ref_mult(int a, int b)
{
	if (a == -32768 && b == -32768)
		return 32767;
	return (int16_t)ref_floor_div_pow2((int64_t)a * b, 15);
}

/* Independent rounded Q15 multiply (GSM_MULT_R / gsm_mult_r rule):
 * add 16384, floor-divide by 2^15, then keep the low 16 bits.
 */
static int16_t ref_mult_r(int a, int b)
{
	int64_t q;
	if (a == -32768 && b == -32768)
		return 32767;
	q = ref_floor_div_pow2((int64_t)a * b + 16384, 15);
	return (int16_t)(uint16_t)q;
}

/* Independent leading-zero normalization reference for positive 32-bit
 * values: count left shifts until the word reaches [2^30, 2^31).
 */
static int ref_norm_pos(uint32_t u)
{
	int n = 0;
	while (u < 0x40000000u) {
		u <<= 1;
		++n;
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* case_arithmetic                                                     */
/* ------------------------------------------------------------------ */

int case_arithmetic(void)
{
	static const int vals16[] = {
		0, 1, -1, 2, -2, 3, -3, 5, -5, 7, -7, 8, -8, 15, -15,
		16, -16, 100, -100, 127, -128, 1024, -1024, 16383, -16384,
		32767, -32767
	};
	static const int32_t vals32[] = {
		0, 1, -1, 2, -2, 3, -3, 5, -5, 7, -7, 123456789,
		-123456789, 1073741824, -1073741824, 2147483647,
		(int32_t)(-2147483647 - 1), 2147483646, (int32_t)(-2147483647),
		0x08000000, (int32_t)0x7FFFFFFF
	};
	static const int mulvals[] = {
		0, 1, -1, 2, -2, 3, -3, 100, -100, 1024, -1024,
		16384, -16384, 32767, -32768
	};
	unsigned i, j;
	int n;

	g_assert_count = 0;

	/* ---- 16-bit shift matrix: negative odd values, word edges, ---- */
	/* ---- counts across +/-16 and the reverse-direction path       ---- */
	for (i = 0; i < sizeof(vals16) / sizeof(vals16[0]); i++) {
		for (n = -18; n <= 18; n++) {
			int a = vals16[i];
			CHECK((int64_t)gsm_asl((word)a, n) == ref_asl(16, a, n));
			CHECK((int64_t)gsm_asr((word)a, n) == ref_asr(16, a, n));
		}
	}

	/* ---- 32-bit shift matrix with minimum-negative and max edges ---- */
	for (i = 0; i < sizeof(vals32) / sizeof(vals32[0]); i++) {
		for (n = -34; n <= 34; n++) {
			int32_t a = vals32[i];
			CHECK((int64_t)gsm_L_asl(a, n) == ref_asl(32, (int64_t)a, n));
			CHECK((int64_t)gsm_L_asr(a, n) == ref_asr(32, (int64_t)a, n));
		}
	}

	/* ---- Hand-picked critical shift constants (independent rules) -- */
	CHECK(gsm_asr((word)-5, 1) == -3);	/* floor(-5/2)   */
	CHECK(gsm_asr((word)-5, 2) == -2);	/* floor(-5/4)   */
	CHECK(gsm_asr((word)-5, 10) == -1);	/* floor(-5/1024)*/
	CHECK(gsm_asr((word)-3, 2) == -1);
	CHECK(gsm_asr((word)-7, 12) == -1);
	CHECK(gsm_asr((word)-100, 3) == -13);	/* floor(-100/8) */
	CHECK(gsm_asr((word)-32768, 1) == -16384);
	CHECK(gsm_asr((word)-32768, 15) == -1);
	CHECK(gsm_asr((word)32767, 15) == 0);
	CHECK(gsm_asr((word)32767, 1) == 16383);
	CHECK(gsm_asl((word)-5, 10) == -5120);
	CHECK(gsm_asl((word)-5, 1) == -10);
	CHECK(gsm_asl((word)-1, 15) == -32768);
	/* Low-16-bit truncation rule, not a wide mathematical shift: */
	CHECK(gsm_asl((word)32767, 1) == (word)-2);
	CHECK(gsm_asl((word)-32768, 1) == 0);
	CHECK(gsm_asl((word)1, 15) == (word)-32768);
	/* Width guards and negative-count reversal: */
	CHECK(gsm_asl((word)1, 16) == 0);
	CHECK(gsm_asl((word)-5, 16) == 0);
	CHECK(gsm_asl((word)-5, -16) == -1);
	CHECK(gsm_asl((word)5, -16) == 0);
	CHECK(gsm_asr((word)-5, 16) == -1);
	CHECK(gsm_asr((word)5, 16) == 0);
	CHECK(gsm_asr((word)-5, -16) == 0);
	CHECK(gsm_asl((word)1, -1) == 0);	/* reverses to asr(1,1) */
	CHECK(gsm_asr((word)-1, -1) == (word)-2); /* reverses to asl(-1,1) */

	CHECK(gsm_L_asr((int32_t)(-2147483648), 1) == -1073741824);
	CHECK(gsm_L_asr((int32_t)(-2147483648), 31) == -1);
	CHECK(gsm_L_asr((int32_t)2147483647, 30) == 1);
	CHECK(gsm_L_asl((int32_t)1, 31) == (int32_t)(-2147483648));
	CHECK(gsm_L_asl((int32_t)(-2147483648), 1) == 0); /* low 32 truncation */
	CHECK(gsm_L_asl((int32_t)(-1), 31) == (int32_t)(-2147483648));
	CHECK(gsm_L_asl((int32_t)2147483647, 1) == -2);
	CHECK(gsm_L_asl((int32_t)1, 32) == 0);
	CHECK(gsm_L_asl((int32_t)(-1), 32) == 0);
	CHECK(gsm_L_asl((int32_t)(-1), -32) == -1);
	CHECK(gsm_L_asr((int32_t)(-1), 32) == -1);
	CHECK(gsm_L_asr((int32_t)(-1), -32) == 0);

	/* ---- Saturating 16-bit add/sub at the critical boundaries ------ */
	{
		static const int pairs[][2] = {
			{32767, 1}, {32767, 32767}, {-32768, -1}, {-32768, -32768},
			{32767, -32768}, {-32768, 32767}, {100, 200}, {-100, -200},
			{32767, -1}, {-32768, 1}, {16384, 16383}, {-16384, -16384},
			{5, -7}, {-5, 7}, {0, 0}, {32767, 0}, {-32768, 0}
		};
		uint32_t rng = 20261208u;
		for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
			int a = pairs[i][0], b = pairs[i][1];
			CHECK((int64_t)gsm_add((word)a, (word)b) == ref_sat16((int64_t)a + b));
			CHECK((int64_t)gsm_sub((word)a, (word)b) == ref_sat16((int64_t)a - b));
		}
		for (i = 0; i < 256; i++) {
			int a, b;
			rng = rng * 1664525u + 1013904223u;
			a = (int)(rng >> 16) - 32768;
			rng = rng * 1664525u + 1013904223u;
			b = (int)(rng >> 16) - 32768;
			CHECK((int64_t)gsm_add((word)a, (word)b) == ref_sat16((int64_t)a + b));
			CHECK((int64_t)gsm_sub((word)a, (word)b) == ref_sat16((int64_t)a - b));
		}
	}

	/* ---- Saturating 32-bit L_add/L_sub at the longword edges ------ */
	{
		static const int32_t e[] = {
			0, 1, -1, 2147483647, (int32_t)(-2147483648),
			1073741824, -1073741824, 100, -100
		};
		for (i = 0; i < sizeof(e) / sizeof(e[0]); i++) {
			for (j = 0; j < sizeof(e) / sizeof(e[0]); j++) {
				int32_t a = e[i], b = e[j];
				CHECK((int64_t)gsm_L_add(a, b) == ref_sat32((int64_t)a + b));
				CHECK((int64_t)gsm_L_sub(a, b) == ref_sat32((int64_t)a - b));
			}
		}
	}

	/* ---- Q15 multiplication and rounded Q15 multiplication ----------- */
	for (i = 0; i < sizeof(mulvals) / sizeof(mulvals[0]); i++) {
		for (j = 0; j < sizeof(mulvals) / sizeof(mulvals[0]); j++) {
			int a = mulvals[i], b = mulvals[j];
			CHECK((int64_t)gsm_mult((word)a, (word)b) == ref_mult(a, b));
			CHECK((int64_t)gsm_mult_r((word)a, (word)b) == ref_mult_r(a, b));
		}
	}
	/* Rounding tie and critical literals (independent expectations) */
	CHECK(gsm_mult_r((word)1, (word)16384) == 1);	/* 16384+16384 = 2^15 */
	CHECK(gsm_mult_r((word)1, (word)-16384) == 0);	/* -16384+16384 = 0 */
	CHECK(gsm_mult_r((word)1, (word)1) == 0);
	CHECK(gsm_mult_r((word)-1, (word)1) == 0);
	CHECK(gsm_mult_r((word)-32768, (word)-32768) == MAX_WORD);
	CHECK(gsm_mult((word)-32768, (word)-32768) == MAX_WORD);
	CHECK(gsm_mult_r((word)32767, (word)32767) == 32766);

	/* ---- Normalization on the values the pipeline actually feeds -- */
	CHECK(gsm_norm((longword)0x7FFF0000) == ref_norm_pos(0x7FFF0000u));
	CHECK(gsm_norm((longword)0x40000000) == 0);
	CHECK(gsm_norm((longword)0x08000000) == 3);
	CHECK(gsm_norm((longword)2) == 29);
	CHECK(gsm_norm((longword)1) == 30);
	CHECK(gsm_norm((longword)1073741824) == 0);	/* -2^30 boundary */
	CHECK(gsm_norm((longword)(-1073741824)) == 0);
	CHECK(gsm_norm((longword)(int32_t)(-2147483648)) == 0);
	{
		/* gsm_norm is only ever called on positive energy/magnitude
		 * words in the codec; sweep deterministic positive 32-bit values
		 * against the independent leading-shift normalization.
		 */
		uint32_t u = 1;
		for (n = 0; n < 64; n++) {
			CHECK(gsm_norm((longword)u) == ref_norm_pos(u));
			u = (u * 1103515245u + 12345u) & 0x7fffffffu;
			if (u == 0)
				u = 1;
		}
	}

	/* ---- gsm_div quotient/remainder rule on the valid domain ------- */
	{
		static const int dpairs[][2] = {
			{0, 1}, {1, 2}, {1, 3}, {2, 3}, {7, 8}, {1, 32767},
			{32766, 32767}, {100, 200}, {16384, 32767}, {5, 7},
			{3, 10}, {12345, 32767}, {32767, 32767}, {1, 1}, {2, 2}
		};
		for (i = 0; i < sizeof(dpairs) / sizeof(dpairs[0]); i++) {
			int num = dpairs[i][0], den = dpairs[i][1];
			word got = gsm_div((word)num, (word)den);
			if (num < den) {
				CHECK((int64_t)got == (int64_t)((int64_t)num * 32768 / den));
			} else {
				/* The 15-iteration binary divider yields the preserved
				 * 15-bit boundary value 32767 when num == den.
				 */
				CHECK(got == 32767);
			}
		}
	}

	return g_assert_count;
}

/* ------------------------------------------------------------------ */
/* Standard 33-byte GSM frame builder (independent test input builder) */
/* ------------------------------------------------------------------ */

static void build_standard_frame(gsm_byte *c,
				 const int LARc[8], const int Nc[4],
				 const int bc[4], const int Mc[4],
				 const int xmaxc[4], const int xmc[52])
{
	memset(c, 0, 33);
	c[0]  = (gsm_byte)(((GSM_MAGIC & 0xF) << 4) | ((LARc[0] >> 2) & 0xF));
	c[1]  = (gsm_byte)(((LARc[0] & 0x3) << 6) | (LARc[1] & 0x3F));
	c[2]  = (gsm_byte)(((LARc[2] & 0x1F) << 3) | ((LARc[3] >> 2) & 0x7));
	c[3]  = (gsm_byte)(((LARc[3] & 0x3) << 6) | ((LARc[4] & 0xF) << 2) |
			  ((LARc[5] >> 2) & 0x3));
	c[4]  = (gsm_byte)(((LARc[5] & 0x3) << 6) | ((LARc[6] & 0x7) << 3) |
			  (LARc[7] & 0x7));
	c[5]  = (gsm_byte)(((Nc[0] & 0x7F) << 1) | ((bc[0] >> 1) & 0x1));
	c[6]  = (gsm_byte)(((bc[0] & 0x1) << 7) | ((Mc[0] & 0x3) << 5) |
			  ((xmaxc[0] >> 1) & 0x1F));
	c[7]  = (gsm_byte)(((xmaxc[0] & 0x1) << 7) | ((xmc[0] & 0x7) << 4) |
			  ((xmc[1] & 0x7) << 1) | ((xmc[2] >> 2) & 0x1));
	c[8]  = (gsm_byte)(((xmc[2] & 0x3) << 6) | ((xmc[3] & 0x7) << 3) |
			  (xmc[4] & 0x7));
	c[9]  = (gsm_byte)(((xmc[5] & 0x7) << 5) | ((xmc[6] & 0x7) << 2) |
			  ((xmc[7] >> 1) & 0x3));
	c[10] = (gsm_byte)(((xmc[7] & 0x1) << 7) | ((xmc[8] & 0x7) << 4) |
			  ((xmc[9] & 0x7) << 1) | ((xmc[10] >> 2) & 0x1));
	c[11] = (gsm_byte)(((xmc[10] & 0x3) << 6) | ((xmc[11] & 0x7) << 3) |
			  (xmc[12] & 0x7));
	c[12] = (gsm_byte)(((Nc[1] & 0x7F) << 1) | ((bc[1] >> 1) & 0x1));
	c[13] = (gsm_byte)(((bc[1] & 0x1) << 7) | ((Mc[1] & 0x3) << 5) |
			  ((xmaxc[1] >> 1) & 0x1F));
	c[14] = (gsm_byte)(((xmaxc[1] & 0x1) << 7) | ((xmc[13] & 0x7) << 4) |
			  ((xmc[14] & 0x7) << 1) | ((xmc[15] >> 2) & 0x1));
	c[15] = (gsm_byte)(((xmc[15] & 0x3) << 6) | ((xmc[16] & 0x7) << 3) |
			  (xmc[17] & 0x7));
	c[16] = (gsm_byte)(((xmc[18] & 0x7) << 5) | ((xmc[19] & 0x7) << 2) |
			  ((xmc[20] >> 1) & 0x3));
	c[17] = (gsm_byte)(((xmc[20] & 0x1) << 7) | ((xmc[21] & 0x7) << 4) |
			  ((xmc[22] & 0x7) << 1) | ((xmc[23] >> 2) & 0x1));
	c[18] = (gsm_byte)(((xmc[23] & 0x3) << 6) | ((xmc[24] & 0x7) << 3) |
			  (xmc[25] & 0x7));
	c[19] = (gsm_byte)(((Nc[2] & 0x7F) << 1) | ((bc[2] >> 1) & 0x1));
	c[20] = (gsm_byte)(((bc[2] & 0x1) << 7) | ((Mc[2] & 0x3) << 5) |
			  ((xmaxc[2] >> 1) & 0x1F));
	c[21] = (gsm_byte)(((xmaxc[2] & 0x1) << 7) | ((xmc[26] & 0x7) << 4) |
			  ((xmc[27] & 0x7) << 1) | ((xmc[28] >> 2) & 0x1));
	c[22] = (gsm_byte)(((xmc[28] & 0x3) << 6) | ((xmc[29] & 0x7) << 3) |
			  (xmc[30] & 0x7));
	c[23] = (gsm_byte)(((xmc[31] & 0x7) << 5) | ((xmc[32] & 0x7) << 2) |
			  ((xmc[33] >> 1) & 0x3));
	c[24] = (gsm_byte)(((xmc[33] & 0x1) << 7) | ((xmc[34] & 0x7) << 4) |
			  ((xmc[35] & 0x7) << 1) | ((xmc[36] >> 2) & 0x1));
	c[25] = (gsm_byte)(((xmc[36] & 0x3) << 6) | ((xmc[37] & 0x7) << 3) |
			  (xmc[38] & 0x7));
	c[26] = (gsm_byte)(((Nc[3] & 0x7F) << 1) | ((bc[3] >> 1) & 0x1));
	c[27] = (gsm_byte)(((bc[3] & 0x1) << 7) | ((Mc[3] & 0x3) << 5) |
			  ((xmaxc[3] >> 1) & 0x1F));
	c[28] = (gsm_byte)(((xmaxc[3] & 0x1) << 7) | ((xmc[39] & 0x7) << 4) |
			  ((xmc[40] & 0x7) << 1) | ((xmc[41] >> 2) & 0x1));
	c[29] = (gsm_byte)(((xmc[41] & 0x3) << 6) | ((xmc[42] & 0x7) << 3) |
			  (xmc[43] & 0x7));
	c[30] = (gsm_byte)(((xmc[44] & 0x7) << 5) | ((xmc[45] & 0x7) << 2) |
			  ((xmc[46] >> 1) & 0x3));
	c[31] = (gsm_byte)(((xmc[46] & 0x1) << 7) | ((xmc[47] & 0x7) << 4) |
			  ((xmc[48] & 0x7) << 1) | ((xmc[49] >> 2) & 0x1));
	c[32] = (gsm_byte)(((xmc[49] & 0x3) << 6) | ((xmc[50] & 0x7) << 3) |
			  (xmc[51] & 0x7));
}

/* Run a whole PCM script through a fresh encode/decode pair and return
 * the baseline-style PCM fingerprint accumulated over every frame.
 * gsm_encode's historical API takes a non-const sample pointer even
 * though it only reads the samples.
 */
static uint32_t run_pcm_script(int wav49, gsm_signal *frames, int nframes)
{
	gsm e = gsm_create();
	gsm d = gsm_create();
	gsm_frame f;
	gsm_signal out[160];
	uint32_t h = 2166136261u;
	int one = 1, fr, i;

	CHECK(e != NULL && d != NULL);
	if (wav49) {
		/* gsm_option returns the previous setting (0 on a fresh handle);
		 * the pinned WAV49 fingerprint asserted by the caller proves the
		 * mode switch actually took effect.
		 */
		(void)gsm_option(e, GSM_OPT_WAV49, &one);
		(void)gsm_option(d, GSM_OPT_WAV49, &one);
	}
	for (fr = 0; fr < nframes; fr++) {
		gsm_encode(e, frames + fr * 160, f);
		CHECK(gsm_decode(d, f, out) == 0);
		for (i = 0; i < 160; i++) {
			h = mix32(h, (uint16_t)out[i]);
			h = mix32(h, (uint16_t)out[i] >> 8);
		}
	}
	gsm_destroy(e);
	gsm_destroy(d);
	return h;
}

/* ------------------------------------------------------------------ */
/* case_stream                                                         */
/* ------------------------------------------------------------------ */

int case_stream(void)
{
	gsm_signal buf[160 * 8];
	uint32_t rng;
	int fr, i, k;

	g_assert_count = 0;

	/* ---- The exact devcheck/baseline.c 12-frame script -------------- */
	/* It must keep producing the pinned compressed-byte and PCM       */
	/* fingerprints (captured from the reference build).              */
	{
		gsm e = gsm_create();
		gsm d = gsm_create();
		gsm_signal in[160], out[160];
		gsm_frame f;
		uint32_t enc = 2166136261u, dec = 2166136261u;
		int nonzero = 0, frame;

		CHECK(e && d);
		rng = 7;
		for (frame = 0; frame < 12; frame++) {
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rng >> 16) - 32768);
				if (frame == 0)
					in[i] = 0;
				if (frame == 1)
					in[i] = (gsm_signal)(i % 2 ? 32767 : -32768);
			}
			gsm_encode(e, in, f);
			CHECK((f[0] >> 4) == GSM_MAGIC);
			CHECK(gsm_decode(d, f, out) == 0);
			for (i = 0; i < 33; i++)
				enc = mix32(enc, f[i]);
			for (i = 0; i < 160; i++) {
				dec = mix32(mix32(dec, (uint16_t)out[i]),
					    (uint16_t)out[i] >> 8);
				nonzero += out[i] != 0;
			}
		}
		CHECK(enc == 0x1727e7c8u);
		CHECK(dec == 0x7fc5a90au);
		CHECK(nonzero == 1918);
		gsm_destroy(e);
		gsm_destroy(d);
	}

	/* ---- Continuous silence (6 frames) ----------------------------- */
	memset(buf, 0, sizeof(gsm_signal) * 160 * 6);
	CHECK(run_pcm_script(0, buf, 6) == 0xff4ec8ddu);

	/* ---- Positive / negative extremes and alternating rails -------- */
	for (fr = 0; fr < 6; fr++) {
		for (i = 0; i < 160; i++) {
			switch (fr) {
			case 0: buf[fr * 160 + i] = 32767; break;
			case 1: buf[fr * 160 + i] = (gsm_signal)-32768; break;
			case 2: buf[fr * 160 + i] = (gsm_signal)(i & 1 ? 32767 : -32768); break;
			case 3: buf[fr * 160 + i] = (gsm_signal)(i & 1 ? -32768 : 32767); break;
			case 4: buf[fr * 160 + i] = 1; break;
			default: buf[fr * 160 + i] = (gsm_signal)-1; break;
			}
		}
	}
	CHECK(run_pcm_script(0, buf, 6) == 0x9c0fe674u);

	/* ---- Sparse pulses at deterministic positions ------------------ */
	for (fr = 0; fr < 4; fr++) {
		int p1 = (fr * 40 + 7) % 160;
		int p2 = (fr * 40 + 90) % 160;
		for (i = 0; i < 160; i++)
			buf[fr * 160 + i] = (gsm_signal)(i == p1 ? 32767 :
						   i == p2 ? -32768 : 0);
	}
	CHECK(run_pcm_script(0, buf, 4) == 0xbf66a9b2u);

	/* ---- Deterministic full-range noise (seed 12345), ordinary ----- */
	rng = 12345u;
	for (fr = 0; fr < 8; fr++)
		for (i = 0; i < 160; i++) {
			rng = rng * 1664525u + 1013904223u;
			buf[fr * 160 + i] =
				(gsm_signal)((int)(rng >> 16) - 32768);
		}
	CHECK(run_pcm_script(0, buf, 8) == 0xfd6eba83u);

	/* ---- Same deterministic noise through the WAV49 packing mode --- */
	CHECK(run_pcm_script(1, buf, 8) == 0x4c7a0cd5u);

	/* ---- Two instances with deliberately different histories -------- */
	{
		gsm_signal scriptH[160 * 6];
		gsm_signal preA[2 * 160];
		gsm_signal preB[2 * 160];
		gsm eA = gsm_create(), dA = gsm_create();
		gsm eB = gsm_create(), dB = gsm_create();
		gsm_frame f;
		gsm_signal out[160];
		uint32_t hA = 2166136261u, hB = 2166136261u;
		rng = 999u;
		CHECK(eA && dA && eB && dB);
		for (fr = 0; fr < 6; fr++)
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				scriptH[fr * 160 + i] =
					(gsm_signal)((int)(rng >> 16) - 32768);
			}
		memset(preA, 0, sizeof(preA));
		for (k = 0; k < 320; k++)
			preB[k] = (gsm_signal)(k & 1 ? 32767 : -32768);
		for (k = 0; k < 2; k++) {
			gsm_encode(eA, preA + k * 160, f);
			CHECK(gsm_decode(dA, f, out) == 0);
			gsm_encode(eB, preB + k * 160, f);
			CHECK(gsm_decode(dB, f, out) == 0);
		}
		for (fr = 0; fr < 6; fr++) {
			gsm_encode(eA, scriptH + fr * 160, f);
			CHECK(gsm_decode(dA, f, out) == 0);
			for (i = 0; i < 160; i++) {
				hA = mix32(hA, (uint16_t)out[i]);
				hA = mix32(hA, (uint16_t)out[i] >> 8);
			}
			gsm_encode(eB, scriptH + fr * 160, f);
			CHECK(gsm_decode(dB, f, out) == 0);
			for (i = 0; i < 160; i++) {
				hB = mix32(hB, (uint16_t)out[i]);
				hB = mix32(hB, (uint16_t)out[i] >> 8);
			}
		}
		CHECK(hA == 0x70960a00u);
		CHECK(hB == 0x4e474ecbu);
		CHECK(hA != hB);	/* different history -> different state */
		gsm_destroy(eA); gsm_destroy(dA);
		gsm_destroy(eB); gsm_destroy(dB);
	}

	/* ---- Ordinary packing vs WAV49 for the SAME PCM/parameters ------ */
	/*
	 * A fresh WAV49 handle starts in the first alternating phase, whose
	 * sliding-bit packing is a complete self-contained serialization of
	 * the frame.  For each pattern below the two modes encode identical
	 * PCM on fresh, identically-initialized codecs (the packing branch
	 * does not touch codec state), so the decoded 160 samples must be
	 * bit-for-bit identical even though the packed bytes differ.  The
	 * later alternating WAV49 phases and their chain nibble are exercised
	 * by the multi-frame WAV49 fingerprint above.
	 */
	{
		gsm_signal pat[6][160];
		unsigned p, q;
		for (p = 0; p < 6; p++) {
			for (i = 0; i < 160; i++) {
				switch (p) {
				case 0: pat[p][i] = 0; break;
				case 1: pat[p][i] = 32767; break;
				case 2: pat[p][i] = (gsm_signal)-32768; break;
				case 3: pat[p][i] = (gsm_signal)(i & 1 ? 32767 : -32768); break;
				case 4: pat[p][i] = (i == 37 || i == 123) ? 32767 : 0; break;
				default:
					rng = 777u + (uint32_t)i * 2654435761u;
					pat[p][i] = (gsm_signal)((int)(rng >> 16) - 32768);
					break;
				}
			}
		}
		for (p = 0; p < 6; p++) {
			gsm enN = gsm_create(), dnN = gsm_create();
			gsm enW = gsm_create(), dnW = gsm_create();
			gsm_frame fN, fW;
			gsm_signal oN[160], oW[160];
			int one = 1, diffbytes = 0;
			CHECK(enN && dnN && enW && dnW);
			(void)gsm_option(enW, GSM_OPT_WAV49, &one);
			(void)gsm_option(dnW, GSM_OPT_WAV49, &one);
			CHECK(((struct gsm_state *)enW)->frame_index == 0);
			CHECK(((struct gsm_state *)dnW)->frame_index == 0);
			gsm_encode(enN, pat[p], fN);
			gsm_encode(enW, pat[p], fW);
			CHECK(gsm_decode(dnN, fN, oN) == 0);
			CHECK(gsm_decode(dnW, fW, oW) == 0);
			/* One call toggles the WAV alternating phase index 0 -> 1 */
			CHECK(((struct gsm_state *)enW)->frame_index == 1);
			CHECK(((struct gsm_state *)dnW)->frame_index == 1);
			for (i = 0; i < 160; i++)
				CHECK(oN[i] == oW[i]);
			for (q = 0; q < 33; q++)
				if (fN[q] != fW[q])
					++diffbytes;
			CHECK(diffbytes > 0);	/* the two wire formats really differ */
			gsm_destroy(enN); gsm_destroy(dnN);
			gsm_destroy(enW); gsm_destroy(dnW);
		}
	}

	return g_assert_count;
}

/* ------------------------------------------------------------------ */
/* Golden PCM for the two scaling/rounding-sensitive short examples    */
/* (captured from the reference integer implementation)                */
/* ------------------------------------------------------------------ */

/* E1: edge LAR fields (all widths at maximum), xmaxc=1 (forces the
 * xmaxc -> exponent/mantissa path exp=-4? actually exp=-3,mant=7 with
 * the while loop), grid Mc=0, lag Nc=40, gain bc=0 and four isolated
 * RPE pulses.  Every LAR <<10 / INVA Q15 step and the RPE dequant
 * <<12 + FAC Q15 + gsm_asr scaling is exercised; moving any scaling or
 * rounding position changes many of these 160 samples.
 */
static const int16_t gold_e1[160] = {
	  112,    8,  -16, -104,  -32,   16, -120,   -8,    8, -120,
	 -16,   -8, -136,   64,  -64, -168,  144, -104, -136,  144,
	-112, -104,  120, -104,  -80,  104, -104,  -56,  184, -296,
	 160,   32, -160,   56,   80, -136,  -40,  200, -248,  168,
	 -40, -200,  464, -792, 1160, -1544, 1584, -1224,  744, -688,
	1072, -1536, 1568, -1184,  680, -544,  816, -1136,  984, -328,
	-368,  520, -160,  -232,   64,  608, -1296, 1408, -1000,  536,
	-632, 1232, -1816, 1776, -1176,  576, -568, 1056, -1512, 1464,
	-936,  264,  152,  -360,  648, -1184, 1560, -1488, 1096, -976,
	1376, -2040, 2368, -2176, 1696, -1512, 1768, -2176, 2112, -1488,
	 704, -440,  720, -1088,  888, -112, -744, 1032, -760,  408,
	-624, 1360, -2104, 2208, -1752, 1240, -1328, 1912, -2464, 2488,
	-1992, 1336, -928,  704, -392, -200,  664, -696,  392, -384,
	 896, -1688, 2152, -2096, 1760, -1720, 2112, -2648, 2704, -2176,
	1480, -1296, 1664, -2096, 1936, -1184,  312,    8,  208, -496,
	 208,  616, -1456, 1672, -1328,  960, -1176, 1912, -2608, 2776
};

/* E2c: the third frame of a stateful lag-reuse sequence (E2a valid lags
 * {40,60,80,120}; E2b all out-of-range reusing 120; E2c starts with a
 * valid Nc=77 and three out-of-range lags reusing 77).  It combines
 * maximum-width edge LAR, xmaxc values {0,7,8,15}, grid Mc=1 and four
 * RPE pulses; the successor nrp/j state is checked alongside the exact
 * 160 samples.  The output includes saturated/post-masked values such as
 * 32760 and -32768, so a scaling or rounding move is immediately visible.
 */
static const int16_t gold_e2[160] = {
	32760, 32760, 32760, 32760, 32760, 32760, 32760, 32760, 32760, 32760,
	32760, 32760, 32760, 32760, 32760, 32760, 32760, 32760, 19592, 26904,
	17552, 28736, 32760, 32760, 28752, 32760, 32760, -20144, 32760, 12088,
	25816, 22400, -32768, 28128, 26784, -9144, -22032, 32760, -2792, -32768,
	32760, -32768, 32760, -10528, -32768, 32760, -7472, -32768, 32760, -5032,
	-32768, 32760, -3008, -32768, 32760, -1240, -32768, 27536, 9312, -32768,
	28304, -704, -32768, 29984, 2440, -32768, 19064, 17992, -32768, 22480,
	1176, -32768, 25512, 5352, -32768, 18152, 18528, -32768, 22872, -32768,
	26088, -32768, -27448, 32400, -32768, -6936, 328, 28184, -32768, 30016,
	-32768, 23208, 13408, -32768, 24520, -32768, 32760, -32768, 32760, -32768,
	25184, 21144, -32768, 25248, -18328, 32760, -22736, 32760, -25992, 32760,
	1976, -8280, -3944, 19184, 24104, -32768, 27000, 23832, -32768, 26800,
	1016, -32768, 28696, 4280, -32768, 29712, 6768, -32768, 30184, 5520,
	-32768, 30664, 7544, -32768, 30296, 9784, -32768, 30272, -5128, -32768,
	31928, -1888, -32768, 20744, 13992, -32768, 22800, -3080, -32768, 26224,
	1520, -32768, 17248, 17040, -32768, 21776, -32768, 25280, -32768, -27888
};

/* ------------------------------------------------------------------ */
/* case_parameters                                                     */
/* ------------------------------------------------------------------ */

int case_parameters(void)
{
	static const int LARe[8] = {63, 63, 31, 31, 15, 15, 7, 7};
	static const int LARz[8] = {0, 0, 0, 0, 0, 0, 0, 0};
	int xmcAll[52], xmcAlt[52], xmcEdge[52];
	gsm_byte f[33];
	gsm_signal out[160];
	gsm d;
	unsigned i;

	g_assert_count = 0;

	for (i = 0; i < 52; i++) {
		xmcAll[i] = 7;
		xmcAlt[i] = (i % 3 == 0) ? 0 : (i % 3 == 1) ? 7 : 3;
		xmcEdge[i] = (i % 13 == 5) ? 7 : 0;
	}

	/* ---- Short example E1: exact pinned PCM ----------------------- */
	{
		int Nc[4] = {40, 40, 40, 40};
		int bc[4] = {0, 0, 0, 0};
		int Mc[4] = {0, 0, 0, 0};
		int xmaxc[4] = {1, 1, 1, 1};
		int xmc[52];
		memset(xmc, 0, sizeof(xmc));
		xmc[0] = xmc[13] = xmc[26] = xmc[39] = 7;

		d = gsm_create();
		CHECK(d != NULL);
		build_standard_frame(f, LARe, Nc, bc, Mc, xmaxc, xmc);
		CHECK(gsm_decode(d, f, out) == 0);
		for (i = 0; i < 160; i++)
			CHECK((int)out[i] == gold_e1[i]);
		CHECK(pcm_fingerprint(out, 160) == 0xe436676fu);
		CHECK(((struct gsm_state *)d)->nrp == 40);
		CHECK(((struct gsm_state *)d)->j == 1);
		gsm_destroy(d);
	}

	/* ---- Stateful lag-reuse sequence E2a -> E2b -> E2c ------------- */
	{
		int Nc1[4] = {40, 60, 80, 120};
		int bc1[4] = {1, 2, 3, 0};
		int Mc1[4] = {0, 1, 2, 3};
		int xm1[4] = {63, 63, 63, 63};
		int Nc2[4] = {0, 39, 121, 127};	/* all outside 40..120 */
		int bc2[4] = {2, 2, 2, 2};
		int Mc2[4] = {3, 2, 1, 0};
		int xm2[4] = {16, 32, 48, 63};
		int Nc3[4] = {77, 0, 127, 39};	/* one valid, then reuse */
		int bc3[4] = {3, 3, 3, 3};
		int Mc3[4] = {1, 1, 1, 1};
		int xm3[4] = {0, 7, 8, 15};

		d = gsm_create();
		CHECK(d != NULL);

		build_standard_frame(f, LARz, Nc1, bc1, Mc1, xm1, xmcAlt);
		CHECK(gsm_decode(d, f, out) == 0);
		CHECK(pcm_fingerprint(out, 160) == 0x8eac912eu);
		CHECK(((struct gsm_state *)d)->nrp == 120);	/* last valid Nc[3] */
		CHECK(((struct gsm_state *)d)->j == 1);

		build_standard_frame(f, LARz, Nc2, bc2, Mc2, xm2, xmcAll);
		CHECK(gsm_decode(d, f, out) == 0);
		CHECK(pcm_fingerprint(out, 160) == 0x9be9db45u);
		CHECK(((struct gsm_state *)d)->nrp == 120);	/* reused, not 0/127 */
		CHECK(((struct gsm_state *)d)->j == 0);

		build_standard_frame(f, LARe, Nc3, bc3, Mc3, xm3, xmcEdge);
		CHECK(gsm_decode(d, f, out) == 0);
		for (i = 0; i < 160; i++)
			CHECK((int)out[i] == gold_e2[i]);
		CHECK(pcm_fingerprint(out, 160) == 0xfcf09e81u);
		CHECK(((struct gsm_state *)d)->nrp == 77);	/* Nc[0]=77 then reuse */
		CHECK(((struct gsm_state *)d)->j == 1);
		gsm_destroy(d);
	}

	/* ---- Exhaustive legal parameter matrix -------------------------- */
	/* Two edge LAR sets x four grids (Mc) x thirteen single RPE pulse  */
	/* positions x eleven xmaxc edges = 1144 stateful frames on one      */
	/* decoder.  Every frame must decode; the accumulated fingerprint,    */
	/* final reused lag and filter-bank index are pinned to the reference */
	/* run.  This covers every grid, every 3-bit RPE pulse position and  */
	/* the xmaxc exponent/mantissa boundaries {0,1,7,8,15,16,...,63}.    */
	{
		static const int xmaxes[] = {0, 1, 7, 8, 15, 16, 31, 32, 47, 48, 63};
		uint32_t agg = 2166136261u;
		int frames = 0;
		int lar, g, pos, xe, j;

		d = gsm_create();
		CHECK(d != NULL);
		for (lar = 0; lar < 2; lar++) {
			const int *L = lar ? LARe : LARz;
			for (g = 0; g < 4; g++) {
				for (pos = 0; pos < 13; pos++) {
					for (xe = 0;
					     xe < (int)(sizeof(xmaxes) / sizeof(xmaxes[0]));
					     xe++) {
						int Nc[4] = {40 + g * 20, 40 + g * 20,
							      40 + g * 20, 40 + g * 20};
						int bc[4] = {g & 3, g & 3, g & 3, g & 3};
						int Mc[4] = {g, g, g, g};
						int xm[4] = {xmaxes[xe], xmaxes[xe],
							      xmaxes[xe], xmaxes[xe]};
						int xmc[52];
						memset(xmc, 0, sizeof(xmc));
						for (j = 0; j < 4; j++)
							xmc[j * 13 + pos] = 7;

						build_standard_frame(f, L, Nc, bc, Mc, xm, xmc);
						CHECK(gsm_decode(d, f, out) == 0);

						/* Same accumulation as the reference golden run */
						agg = pcm_fingerprint(out, 160);
						for (i = 0; i < 160; i++)
							agg = mix32(agg,
								    (uint16_t)out[i] & 255u);
						++frames;
					}
				}
			}
		}
		CHECK(frames == 1144);
		CHECK(agg == 0xae62323du);
		CHECK(((struct gsm_state *)d)->nrp == 100); /* last grid g=3 -> Nc=100 */
		CHECK(((struct gsm_state *)d)->j == 0);     /* 1144 toggles -> even */
		gsm_destroy(d);
	}

	/* ---- Single edge-LAR frame: output plus filter-bank successor ---- */
	{
		int Nc[4] = {120, 120, 120, 120};
		int bc[4] = {3, 3, 3, 3};
		int Mc[4] = {3, 3, 3, 3};
		int xm[4] = {63, 63, 63, 63};
		int xmc[52];
		unsigned b;
		for (b = 0; b < 52; b++)
			xmc[b] = (b & 7) ? 7 : 0;
		d = gsm_create();
		CHECK(d != NULL);
		build_standard_frame(f, LARe, Nc, bc, Mc, xm, xmc);
		CHECK(gsm_decode(d, f, out) == 0);
		CHECK(pcm_fingerprint(out, 160) != 0);
		/* The synthesis filter alternates its two decoded-LAR banks and
		 * toggles S->j once per frame; the new LARpp bank is populated.
		 */
		CHECK(((struct gsm_state *)d)->j == 1);
		CHECK(((struct gsm_state *)d)->LARpp[0][0] != 0 ||
		      ((struct gsm_state *)d)->LARpp[1][0] != 0);
		CHECK(((struct gsm_state *)d)->nrp == 120);
		gsm_destroy(d);
	}

	return g_assert_count;
}
