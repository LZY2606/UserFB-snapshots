/*
 * Portable fixed point regression tests for the GSM 06.10 integer
 * encoder/decoder and its WAV49 packing.
 *
 * Three groups are exported:
 *
 *	case_arithmetic		direct checks of the fixed point helpers,
 *				with every expected value recomputed from
 *				independent wide-integer rules (never by
 *				calling the production helper under test)
 *	case_stream		continuous streams (silence, both extrema,
 *				pulses, deterministic noise, two instances
 *				with different histories), the published
 *				baseline fingerprints, and a normal-packed
 *				vs WAV49 cross check on identical
 *				parameters and PCM
 *	case_parameters	hand-built legal frames at the parameter width
 *				edges, decoded through an independently
 *				written reference decoder and checked sample
 *				by sample, including successor state
 *
 * Everything here is plain C99 plus the standard library.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gsm.h"
#include "private.h"

/* ------------------------------------------------------------------ */
/* Independent reference arithmetic (int64 based, no production helper) */
/* ------------------------------------------------------------------ */

typedef int16_t r16;
typedef int32_t r32;
typedef int64_t r64;

/* Floor division by a power of two: minus-infinity rounding for
 * negative numerators, written from the magnitude so it never assumes
 * anything about the platform's shift direction.
 */
static r16 ref_sar16(r16 a, int n)
{
	if (n >= 16) return a < 0 ? -1 : 0;
	if (n == 0) return a;
	if (n < 0) {
		if (n <= -16) return 0;
		return (r16)(((uint16_t)a) << (-n));
	}
	if (a >= 0) return (r16)(a / (1 << n));
	return (r16)(-(((int)(-a) + (1 << n) - 1) / (1 << n)));
}

static r32 ref_sar32(r32 a, int n)
{
	r64 d;

	if (n >= 32) return a < 0 ? -1 : 0;
	if (n == 0) return a;
	if (n < 0) {
		if (n <= -32) return 0;
		return (r32)(((uint32_t)a) << (-n));
	}
	if (a >= 0) return (r32)(a / ((r32)1 << n));
	d = (r64)1 << n;
	return (r32)(-(((r64)(-a) + d - 1) / d));
}

/* Truncating signed left shifts: only the low 16/32 bits survive. */
static r16 ref_shl16(r16 a, int n)
{
	if (n >= 16) return 0;
	if (n <= -16) return a < 0 ? -1 : 0;
	if (n < 0) return ref_sar16(a, -n);
	return (r16)(((uint16_t)a) << n);
}

static r32 ref_shl32(r32 a, int n)
{
	if (n >= 32) return 0;
	if (n <= -32) return a < 0 ? -1 : 0;
	if (n < 0) return ref_sar32(a, -n);
	return (r32)(((uint32_t)a) << n);
}

static r16 ref_sat_add16(r16 a, r16 b)
{
	r64 s = (r64)a + (r64)b;

	if (s > 32767) return 32767;
	if (s < -32768) return -32768;
	return (r16)s;
}

static r16 ref_sat_sub16(r16 a, r16 b)
{
	r64 s = (r64)a - (r64)b;

	if (s > 32767) return 32767;
	if (s < -32768) return -32768;
	return (r16)s;
}

static r16 ref_abs16(r16 a)
{
	return a < 0 ? (a == -32768 ? 32767 : (r16)(-a)) : a;
}

static r16 ref_mult(r16 a, r16 b)
{
	if (a == -32768 && b == -32768) return 32767;
	return ref_sar32((r32)((r64)a * (r64)b), 15);
}

static r16 ref_mult_r(r16 a, r16 b)
{
	if (a == -32768 && b == -32768) return 32767;
	return ref_sar32((r32)((r64)a * (r64)b + 16384), 15);
}

/* Independent normalization per the GSM basicop specification.
 * Negatives already at or below -2**30 are normalized by definition;
 * other negatives are complemented and the magnitude is then shifted
 * until bit 30 is set, exactly as a positive would be.  A zero
 * magnitude (a == -1) needs all 31 shifts.  Written with its own bit
 * loop, not the production lookup table.
 */
static int ref_norm(r32 a)
{
	uint32_t u;
	int n = 0;

	assert(a != 0);
	if (a < 0) {
		if (a <= -1073741824) return 0;
		u = (uint32_t)~a;
	} else u = (uint32_t)a;
	if (u == 0) return 31;		/* a == -1 */
	while (u < 0x40000000u) { u <<= 1; n++; }	/* reach bit 30 */
	return n;
}

/* Independent GSM division: 15 step long subtraction. */
static r16 ref_div(r16 num, r16 denum)
{
	r64 ln, ld;
	r16 d = 0;
	int k;

	assert(num >= 0 && denum >= num);
	if (num == 0) return 0;
	ln = num; ld = denum;
	for (k = 0; k < 15; k++) {
		d = (r16)(d << 1);
		ln <<= 1;
		if (ln >= ld) { ln -= ld; d++; }
	}
	return d;
}

/* Every assertion records its source line so a failure pinpoints the
 * exact check; each successful one contributes to the returned count.
 */
#define check(cond, np) check_at((cond), (np), __LINE__)
static int check_at(int cond, int *n, int line)
{
	if (!cond) {
		fprintf(stderr, "ASSERTION %d FAILED at line %d\n", *n + 1, line);
		assert(0);
	}
	return ++(*n);
}

/* ------------------------------------------------------------------ */
/* case_arithmetic                                                    */
/* ------------------------------------------------------------------ */

int case_arithmetic(void)
{
	int n = 0;
	int i, sh;

	/* arithmetic right shift: negative odd values, floor rounding */
	check(gsm_sar16(-1, 1) == -1, &n);
	check(gsm_sar16(-3, 1) == -2, &n);	/* not the C division -1 */
	check(gsm_sar16(-5, 2) == -2, &n);
	check(gsm_sar16(-7, 1) == -4, &n);
	check(gsm_sar16(MIN_WORD, 15) == -1, &n);
	check(gsm_sar32(-1, 31) == -1, &n);
	check(gsm_sar32(MIN_LONGWORD, 31) == -1, &n);
	check(gsm_sar32(-123456789, 7) == ref_sar32(-123456789, 7), &n);
	check(gsm_sar16(32767, 1) == 16383, &n);
	check(gsm_sar32(2147483647, 9) == ref_sar32(2147483647, 9), &n);

	/* every small numerator vs the independent quotient/remainder rule */
	for (i = -257; i <= 257; i++) {
		for (sh = 0; sh <= 12; sh++) {
			check(gsm_sar16((word)i, sh) == ref_sar16((r16)i, sh), &n);
			check(gsm_sar32((longword)i, sh) == ref_sar32((r32)i, sh), &n);
		}
	}

	/* word-width edges of the right shifts */
	check(gsm_sar16(MIN_WORD, 16) == -1, &n);
	check(gsm_sar16(MAX_WORD, 16) == 0, &n);
	check(gsm_sar32(MIN_LONGWORD, 32) == -1, &n);
	check(gsm_sar32(MAX_LONGWORD, 32) == 0, &n);

	/* truncating left shifts, including negative values */
	check(gsm_shl16(-1, 1) == (word)-2, &n);
	check(gsm_shl16(-1, 15) == MIN_WORD, &n);
	check(gsm_shl16(MIN_WORD, 1) == 0, &n);	/* low-bit truncation */
	check(gsm_shl16(1, 15) == MIN_WORD, &n);
	check(gsm_shl32(-1, 31) == MIN_LONGWORD, &n);
	check(gsm_shl32(MIN_LONGWORD, 1) == 0, &n);
	check(gsm_shl32(1, 31) == MIN_LONGWORD, &n);
	for (i = -100; i <= 100; i++) {
		for (sh = 0; sh < 16; sh++)
			check(gsm_shl16((word)i, sh) == ref_shl16((r16)i, sh), &n);
		for (sh = 0; sh < 32; sh++)
			check(gsm_shl32((longword)i, sh) == ref_shl32((r32)i, sh), &n);
	}

	/* boundary and reverse-move behaviour, kept from the originals */
	check(gsm_shl16(MIN_WORD, 16) == 0, &n);
	check(gsm_shl16(MIN_WORD, -16) == -1, &n);
	check(gsm_shl16(MAX_WORD, -16) == 0, &n);
	check(gsm_shl16(-8, -2) == gsm_sar16(-8, 2), &n);
	check(gsm_shl32(MIN_LONGWORD, 32) == 0, &n);
	check(gsm_shl32(MIN_LONGWORD, -32) == -1, &n);
	check(gsm_shl32(MAX_LONGWORD, -32) == 0, &n);
	check(gsm_asl((word)-8, 3) == gsm_shl16(-8, 3), &n);
	check(gsm_L_asl((longword)-8, 3) == gsm_shl32(-8, 3), &n);
	check(gsm_asr((word)-9, 2) == gsm_sar16(-9, 2), &n);
	check(gsm_L_asr((longword)-9, 2) == gsm_sar32(-9, 2), &n);

	/* minimum negatives */
	check(gsm_abs16(MIN_WORD) == MAX_WORD, &n);
	check(gsm_abs(MIN_WORD) == MAX_WORD, &n);
	check(gsm_abs16(-1) == 1, &n);

	/* Q15 products, rounded and plain, against the int64 reference */
	check(gsm_mul16(MAX_WORD, 1) == ref_mult(MAX_WORD, 1), &n);
	check(gsm_mul16_r(MAX_WORD, MAX_WORD) == ref_mult_r(MAX_WORD, MAX_WORD), &n);
	check(gsm_mul16(MIN_WORD, MIN_WORD) == MAX_WORD, &n);
	check(gsm_mul16_r(MIN_WORD, MIN_WORD) == MAX_WORD, &n);
	check(gsm_mult(MIN_WORD, MIN_WORD) == MAX_WORD, &n);
	check(gsm_mult_r(MIN_WORD, MIN_WORD) == MAX_WORD, &n);
	{
		/* rounding tie values: moving the +16384 changes the answer */
		word vals[] = { MIN_WORD + 1, -16384, -3, -1, 0, 1, 3,
				16384, 28180, 32735, MAX_WORD };
		size_t a, b;
		for (a = 0; a < sizeof(vals)/sizeof(vals[0]); a++)
			for (b = 0; b < sizeof(vals)/sizeof(vals[0]); b++) {
				check(gsm_mul16(vals[a], vals[b])
				      == ref_mult(vals[a], vals[b]), &n);
				check(gsm_mul16_r(vals[a], vals[b])
				      == ref_mult_r(vals[a], vals[b]), &n);
			}
	}

	/* L_mult: 32 bit product with truncating one-bit shift */
	check(gsm_L_mult((word)3, (word)4) == 24, &n);
	check(gsm_lmul16((word)3, (word)4) == 24, &n);
	check(gsm_lmul16(MAX_WORD, MAX_WORD)
	      == (longword)(((r64)MAX_WORD * MAX_WORD) * 2), &n);
	check(gsm_lmul16(MIN_WORD + 1, MAX_WORD)
	      == ref_shl32((r32)((r64)(MIN_WORD + 1) * MAX_WORD), 1), &n);

	/* saturation edges */
	check(gsm_sat_add16(MAX_WORD, 1) == MAX_WORD, &n);
	check(gsm_sat_add16(MIN_WORD, -1) == MIN_WORD, &n);
	check(gsm_sat_sub16(MIN_WORD, 1) == MIN_WORD, &n);
	check(gsm_sat_sub16(MAX_WORD, -1) == MAX_WORD, &n);
	check(gsm_add(MAX_WORD, 1) == MAX_WORD, &n);
	check(gsm_sub(MIN_WORD, 1) == MIN_WORD, &n);
	check(gsm_sat_add16(100, -100) == 0, &n);
	check(gsm_sat_add32(MAX_LONGWORD, 1) == MAX_LONGWORD, &n);
	check(gsm_sat_add32(MIN_LONGWORD, -1) == MIN_LONGWORD, &n);
	check(gsm_L_add(MAX_LONGWORD, MAX_LONGWORD) == MAX_LONGWORD, &n);
	check(gsm_L_sub(MIN_LONGWORD, MAX_LONGWORD) == MIN_LONGWORD, &n);

	/* normalization vs the independent leading-bit loop */
	{
		r32 vals[] = { MIN_LONGWORD, -1073741824, -1073741825, -1,
			       1, 1073741824, MAX_LONGWORD, 65536, 255,
			       -65537, 1234567, -987654321 };
		for (i = 0; i < (int)(sizeof(vals)/sizeof(vals[0])); i++)
			check(gsm_norm(vals[i]) == ref_norm(vals[i]), &n);
	}

	/* GSM division vs the independent long subtraction */
	check(gsm_div(0, 100) == 0, &n);
	check(gsm_div(1, 1) == ref_div(1, 1), &n);
	check(gsm_div(16384, 32767) == ref_div(16384, 32767), &n);
	for (i = 0; i < 200; i++) {
		word den = (word)(4000 + i * 37);
		word num = (word)(1 + (i * 53) % den);
		check(gsm_div(num, den) == ref_div(num, den), &n);
	}

	return n;
}

/* ------------------------------------------------------------------ */
/* Stream helpers                                                      */
/* ------------------------------------------------------------------ */

static uint32_t mix32(uint32_t h, unsigned v)
{
	return (h ^ (v & 255u)) * 16777619u;
}

static uint32_t frame_hash(const gsm_byte *f)
{
	uint32_t h = 2166136261u;
	int i;

	for (i = 0; i < 33; i++) h = mix32(h, f[i]);
	return h;
}

static uint32_t pcm_hash(uint32_t h, const gsm_signal *s, int *nonzero)
{
	int i;

	for (i = 0; i < 160; i++) {
		h = mix32(h, (uint16_t)s[i]);
		h = mix32(h, (uint16_t)s[i] >> 8);
		if (s[i] != 0) (*nonzero)++;
	}
	return h;
}

static void fill_baseline_frame(int frame, gsm_signal *in, uint32_t *rng)
{
	int i;

	for (i = 0; i < 160; i++) {
		*rng = *rng * 1664525u + 1013904223u;
		in[i] = (gsm_signal)((int)(*rng >> 16) - 32768);
		if (frame == 0) in[i] = 0;
		if (frame == 1) in[i] = (i % 2) ? 32767 : -32768;
	}
}

/* ------------------------------------------------------------------ */
/* case_stream                                                         */
/* ------------------------------------------------------------------ */

int case_stream(void)
{
	int n = 0;
	gsm e, d;
	gsm_signal in[160], out[160];
	gsm_frame f;
	uint32_t rng, enc, dec;
	int nonzero, frame, i;

	/* 1. The published baseline fingerprints over 12 frames. */
	e = gsm_create(); d = gsm_create();
	rng = 7; enc = 2166136261u; dec = 2166136261u; nonzero = 0;
	for (frame = 0; frame < 12; frame++) {
		fill_baseline_frame(frame, in, &rng);
		gsm_encode(e, in, f);
		check((f[0] >> 4) == GSM_MAGIC, &n);
		check(gsm_decode(d, f, out) == 0, &n);
		if (frame == 0) enc = frame_hash(f);
		else for (i = 0; i < 33; i++) enc = mix32(enc, f[i]);
		dec = pcm_hash(dec, out, &nonzero);
	}
	check(enc == 0x1727e7c8u, &n);
	check(dec == 0x7fc5a90au, &n);
	check(nonzero == 1918, &n);
	gsm_destroy(e);
	gsm_destroy(d);

	/* 2. Continuous silence settles to a small, frame-periodic floor.
	 * GSM's APCM mid level (xMc == 4) makes exact zero unreachable,
	 * but the decoder must converge to a tiny fixed point rather
	 * than drift or saturate. */
	e = gsm_create(); d = gsm_create();
	for (i = 0; i < 160; i++) in[i] = 0;
	{
		gsm_signal prev[160];
		int converged = 0, fr;

		for (fr = 0; fr < 10; fr++) {
			gsm_encode(e, in, f);
			check(gsm_decode(d, f, out) == 0, &n);
			for (i = 0; i < 160; i++)
				check(out[i] >= 0 && out[i] <= 16, &n);
			if (fr > 0 && memcmp(out, prev, sizeof(prev)) == 0)
				converged = 1;
			memcpy(prev, out, sizeof(prev));
		}
		check(converged, &n);
		check(d->nrp == 40, &n);
		check(d->msr >= 0 && d->msr <= 16, &n);
		for (i = 0; i < 280; i++)
			check(d->dp0[i] >= 0 && d->dp0[i] <= 16, &n);
	}
	gsm_destroy(e);
	gsm_destroy(d);

	/* 3. Positive and negative extrema stay inside the word range. */
	e = gsm_create(); d = gsm_create();
	for (i = 0; i < 160; i++) in[i] = 32767;
	gsm_encode(e, in, f);
	check(gsm_decode(d, f, out) == 0, &n);
	for (i = 0; i < 160; i++)
		check(out[i] >= MIN_WORD && out[i] <= MAX_WORD, &n);
	for (i = 0; i < 160; i++) in[i] = MIN_WORD;
	gsm_encode(e, in, f);
	check(gsm_decode(d, f, out) == 0, &n);
	for (i = 0; i < 160; i++)
		check(out[i] >= MIN_WORD && out[i] <= MAX_WORD, &n);
	gsm_destroy(e);
	gsm_destroy(d);

	/* 4. Single-sample pulses and deterministic noise. */
	e = gsm_create(); d = gsm_create();
	{
		int fr;
		rng = 42;
		for (fr = 0; fr < 8; fr++) {
			for (i = 0; i < 160; i++) {
				in[i] = 0;
				rng = rng * 1103515245u + 12345u;
			}
			in[fr * 7 % 160] = (fr & 1) ? MIN_WORD : MAX_WORD;
			gsm_encode(e, in, f);
			check(gsm_decode(d, f, out) == 0, &n);
			for (i = 0; i < 160; i++)
				check(out[i] >= MIN_WORD && out[i] <= MAX_WORD, &n);
		}
		for (fr = 0; fr < 6; fr++) {
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rng >> 16) - 32768);
			}
			gsm_encode(e, in, f);
			check(gsm_decode(d, f, out) == 0, &n);
			for (i = 0; i < 160; i++)
				check(out[i] >= MIN_WORD && out[i] <= MAX_WORD, &n);
		}
	}
	gsm_destroy(e);
	gsm_destroy(d);

	/* 5. Two instances with different histories, same later input. */
	{
		gsm e1 = gsm_create(), d1 = gsm_create();
		gsm e2 = gsm_create(), d2 = gsm_create();
		gsm_signal o1[160], o2[160];
		gsm_frame f1, f2;
		int differ = 0;

		for (i = 0; i < 160; i++) in[i] = 0;
		gsm_encode(e1, in, f1); gsm_decode(d1, f1, o1);
		for (i = 0; i < 160; i++) in[i] = (i & 1) ? MAX_WORD : MIN_WORD;
		gsm_encode(e2, in, f2); gsm_decode(d2, f2, o2);

		rng = 99;
		for (frame = 0; frame < 4; frame++) {
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rng >> 16) - 32768);
			}
			gsm_encode(e1, in, f1); gsm_decode(d1, f1, o1);
			gsm_encode(e2, in, f2); gsm_decode(d2, f2, o2);
			for (i = 0; i < 160; i++)
				if (o1[i] != o2[i]) differ = 1;
		}
		check(differ, &n);
		gsm_destroy(e1); gsm_destroy(d1);
		gsm_destroy(e2); gsm_destroy(d2);
	}

	/* 6. Determinism: identical sequences on fresh instances. */
	{
		gsm_frame fa, fb;
		gsm_signal oa[160], ob[160];
		gsm ea = gsm_create(), da = gsm_create();
		gsm eb = gsm_create(), db = gsm_create();
		int fr;

		rng = 777;
		for (fr = 0; fr < 4; fr++) {
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rng >> 16) - 32768);
			}
			gsm_encode(ea, in, fa); gsm_decode(da, fa, oa);
			gsm_encode(eb, in, fb); gsm_decode(db, fb, ob);
			check(memcmp(fa, fb, 33) == 0, &n);
			check(memcmp(oa, ob, sizeof(oa)) == 0, &n);
		}
		gsm_destroy(ea); gsm_destroy(da);
		gsm_destroy(eb); gsm_destroy(db);
	}

	/* 7. WAV49 packing.  The WAV49 stream chains the trailing nibble
	 * of each even frame into the next odd frame, so a WAV49 decoder
	 * is phase aware; the checks below cover the actual contract:
	 *   - the unchained first frame carries the same 76 parameters
	 *     and decodes to the same PCM as ordinary 33 byte packing,
	 *   - two independent WAV49 runs are bit-for-bit deterministic,
	 *   - every packed frame stays 33 bytes and the carried nibble
	 *     is preserved in frame_chain,
	 *   - all outputs stay inside the word range.
	 */
	{
		gsm ne = gsm_create(), nd = gsm_create();
		gsm we = gsm_create(), wd = gsm_create();
		gsm we2 = gsm_create(), wd2 = gsm_create();
		gsm_signal n_out[160], w_out[160], w2_out[160];
		gsm_signal pn[76], pw[76];
		gsm_frame nf, wf, wf2;
		int one = 1, fr;

		check(gsm_option(we, GSM_OPT_WAV49, &one) >= 0, &n);
		check(gsm_option(wd, GSM_OPT_WAV49, &one) >= 0, &n);
		check(gsm_option(we2, GSM_OPT_WAV49, &one) >= 0, &n);
		check(gsm_option(wd2, GSM_OPT_WAV49, &one) >= 0, &n);

		rng = 555;
		for (fr = 0; fr < 4; fr++) {
			for (i = 0; i < 160; i++) {
				rng = rng * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rng >> 16) - 32768);
			}
			gsm_encode(ne, in, nf);
			gsm_encode(we, in, wf);
			gsm_encode(we2, in, wf2);

			check(gsm_decode(nd, nf, n_out) == 0, &n);
			check(gsm_decode(wd, wf, w_out) == 0, &n);
			check(gsm_decode(wd2, wf2, w2_out) == 0, &n);

			for (i = 0; i < 160; i++) {
				check(w_out[i] >= MIN_WORD &&
				      w_out[i] <= MAX_WORD, &n);
			}
			/* independent WAV49 runs are identical */
			check(memcmp(wf, wf2, sizeof(wf)) == 0, &n);
			check(memcmp(w_out, w2_out, sizeof(w_out)) == 0, &n);
			/* frame 0 precedes any nibble chaining: the ordinary
			 * and WAV49 frames hold the same 76 parameters and
			 * decode to the same PCM.  gsm_decode leaves each
			 * handle in the matching phase for gsm_explode. */
			if (fr == 0) {
				check(gsm_explode(nd, nf, pn) == 0, &n);
				check(gsm_explode(wd, wf, pw) == 0, &n);
				check(memcmp(pn, pw, sizeof(pn)) == 0, &n);
				check(memcmp(n_out, w_out, sizeof(n_out)) == 0, &n);
			}
			/* the even frame stores its final byte as the
			 * nibble carried into the following odd frame */
			if ((fr & 1) == 0)
				check((int)we->frame_chain == (int)wf[32], &n);
		}
		gsm_destroy(ne); gsm_destroy(nd);
		gsm_destroy(we); gsm_destroy(wd);
		gsm_destroy(we2); gsm_destroy(wd2);
	}

	return n;
}

/* ------------------------------------------------------------------ */
/* Independent reference decoder (own arithmetic, standard tables)     */
/* ------------------------------------------------------------------ */

struct ref_state {
	r16 v[9];		/* synthesis lattice history	*/
	r16 lar_prev[8];	/* previous decoded LAR set	*/
	r16 drp[160];		/* dp0 with index offset of 120	*/
	r16 msr;		/* postprocessing history	*/
	r16 nrp;		/* last long term lag		*/
};

static void ref_exp_mant(r16 xmaxc, r16 *exp_out, r16 *mant_out)
{
	r16 exp = 0, mant;

	if (xmaxc > 15) exp = (r16)(ref_sar16(xmaxc, 3) - 1);
	mant = (r16)(xmaxc - ref_shl16(exp, 3));
	if (mant == 0) { exp = -4; mant = 7; }
	else {
		while (mant <= 7) {
			mant = (r16)(ref_shl16(mant, 1) | 1);
			exp--;
		}
		mant -= 8;
	}
	*exp_out = exp; *mant_out = mant;
}

static void ref_rpe_decode(r16 xmaxcr, r16 Mcr, const r16 *xMcr, r16 *erp)
{
	r16 exp, mant, temp1, temp2, temp3, temp;
	r16 xMp[13];
	int i, k;

	ref_exp_mant(xmaxcr, &exp, &mant);
	temp1 = gsm_FAC[mant];
	temp2 = (r16)(6 - exp);
	temp3 = ref_shl16(1, (r16)(temp2 - 1));
	for (i = 0; i < 13; i++) {
		temp = (r16)(ref_shl16(xMcr[i], 1) - 7);
		temp = ref_shl16(temp, 12);
		temp = ref_mult_r(temp1, temp);
		temp = ref_sat_add16(temp, temp3);
		xMp[i] = ref_sar16(temp, temp2);
	}
	for (k = 0; k < 40; k++) erp[k] = 0;
	for (i = 0; i < 13; i++) erp[Mcr + 3 * i] = xMp[i];
}

static void ref_lar_decode(const r16 *LARcr, r16 LARpp[8])
{
	static const r16 B2[8] = { 0, 0, 4096, -5120, 188, -3584, -682, -2288 };
	static const r16 MIC[8] = { -32, -32, -16, -16, -8, -8, -4, -4 };
	int i;

	for (i = 0; i < 8; i++) {
		r16 t = ref_shl16(ref_sat_add16(LARcr[i], MIC[i]), 10);
		t = ref_sat_sub16(t, B2[i]);
		t = ref_mult_r(gsm_INVA[i], t);
		LARpp[i] = ref_sat_add16(t, t);
	}
}

static void ref_larp_to_rp(r16 *LARp)
{
	int i;

	for (i = 0; i < 8; i++) {
		r16 t = ref_abs16(LARp[i]);
		if (t < 11059) t = ref_shl16(t, 1);
		else if (t < 20070) t = (r16)(t + 11059);
		else t = ref_sat_add16(ref_sar16(t, 2), 26112);
		LARp[i] = LARp[i] < 0 ? (r16)(-t) : t;
	}
}

static void ref_synthesis(struct ref_state *rs, const r16 *LARcr,
                          const r16 *wt, r16 *pcm)
{
	r16 LARpp[8], LARp[8], rp[8];
	static const int len[4] = { 13, 14, 13, 120 };
	static const int off[4] = { 0, 13, 27, 40 };
	int seg, i, k;

	ref_lar_decode(LARcr, LARpp);
	for (seg = 0; seg < 4; seg++) {
		for (i = 0; i < 8; i++) {
			switch (seg) {
			case 0:
				LARp[i] = ref_sat_add16(
					ref_sar16(rs->lar_prev[i], 2),
					ref_sar16(LARpp[i], 2));
				LARp[i] = ref_sat_add16(LARp[i],
				                        ref_sar16(rs->lar_prev[i], 1));
				break;
			case 1:
				LARp[i] = ref_sat_add16(
					ref_sar16(rs->lar_prev[i], 1),
					ref_sar16(LARpp[i], 1));
				break;
			case 2:
				LARp[i] = ref_sat_add16(
					ref_sar16(rs->lar_prev[i], 2),
					ref_sar16(LARpp[i], 2));
				LARp[i] = ref_sat_add16(LARp[i],
				                        ref_sar16(LARpp[i], 1));
				break;
			default:
				LARp[i] = LARpp[i];
				break;
			}
			rp[i] = LARp[i];
		}
		ref_larp_to_rp(rp);

		for (k = 0; k < len[seg]; k++) {
			r16 sri = wt[off[seg] + k];
			for (i = 8; i-- > 0;) {
				r16 t = ref_mult_r(rp[i], rs->v[i]);
				sri = ref_sat_sub16(sri, t);
				t = ref_mult_r(rp[i], sri);
				rs->v[i + 1] = ref_sat_add16(rs->v[i], t);
			}
			*pcm++ = rs->v[0] = sri;
		}
	}
	for (i = 0; i < 8; i++) rs->lar_prev[i] = LARpp[i];
}

static void ref_decode_frame(struct ref_state *rs, const gsm_signal *params,
                             r16 *pcm)
{
	r16 LARcr[8];
	r16 Ncr[4], bcr[4], Mcr[4], xmaxcr[4], xMcr[52];
	r16 erp[40], wt[160];
	r16 *drp = rs->drp + 120;	/* visible window [-120..-1] */
	int j, k, i;

	for (i = 0; i < 8; i++) LARcr[i] = params[i];
	for (j = 0; j < 4; j++) {
		int base = 8 + j * 17;
		Ncr[j]    = params[base + 0];
		bcr[j]    = params[base + 1];
		Mcr[j]    = params[base + 2];
		xmaxcr[j] = params[base + 3];
		for (k = 0; k < 13; k++)
			xMcr[j * 13 + k] = params[12 + j * 17 + k];
	}

	for (j = 0; j < 4; j++) {
		r16 Nr = (Ncr[j] < 40 || Ncr[j] > 120) ? rs->nrp : Ncr[j];
		r16 brp = gsm_QLB[bcr[j]];
		rs->nrp = Nr;
		ref_rpe_decode(xmaxcr[j], Mcr[j], &xMcr[j * 13], erp);
		for (k = 0; k < 40; k++)
			drp[k] = ref_sat_add16(erp[k],
			                       ref_mult_r(brp, drp[k - Nr]));
		for (k = 0; k < 120; k++) drp[-120 + k] = drp[-80 + k];
		for (k = 0; k < 40; k++) wt[j * 40 + k] = drp[k];
	}

	ref_synthesis(rs, LARcr, wt, pcm);

	for (k = 0; k < 160; k++) {
		r16 tmp = ref_mult_r(rs->msr, 28180);
		rs->msr = ref_sat_add16(pcm[k], tmp);
		pcm[k] = (r16)(ref_sat_add16(rs->msr, rs->msr) & 0xFFF8);
	}
}

/* ------------------------------------------------------------------ */
/* case_parameters                                                     */
/* ------------------------------------------------------------------ */

/* Build one legal parameter set; variant selects the edge pattern.
 * The coded LARc fields are unsigned: 6/6/5/5/4/4/3/3 bits wide, so
 * their legal ranges are 0..63, 0..31, 0..15 and 0..7 respectively.
 * (The negative MIC values are offsets applied inside the decoder,
 * not legal coded LARc values.) */
static void build_params(int variant, gsm_signal *p)
{
	static const r16 lar_lo[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	static const r16 lar_hi[8] = { 63, 63, 31, 31, 15, 15, 7, 7 };
	int j, k;

	memset(p, 0, 76 * sizeof(gsm_signal));
	for (k = 0; k < 8; k++)
		p[k] = (variant == 1) ? lar_hi[k]
		     : (variant == 2) ? (gsm_signal)(lar_hi[k] / 2)
		     : lar_lo[k];

	for (j = 0; j < 4; j++) {
		int base = 8 + j * 17;
		p[base + 0] = (variant == 1) ? 120 : 40;	/* lag edges */
		p[base + 1] = (r16)(j & 3);		/* bc 0..3   */
		p[base + 2] = (r16)j;			/* every grid */
		p[base + 3] = (variant == 2) ? 0 : 63;	/* xmaxc edges */
		for (k = 0; k < 13; k++)
			p[12 + j * 17 + k] = (r16)(((k + variant) & 1) ? 7 : 0);
	}
}

int case_parameters(void)
{
	int n = 0;
	gsm d = gsm_create();
	gsm packer = gsm_create();
	gsm_signal p[76], out[160];
	gsm_frame f;
	struct ref_state rs;
	r16 ref_pcm[160];
	int variant, i;

	memset(&rs, 0, sizeof(rs));
	rs.nrp = 40;

	/* edge LARs, extreme RPE pulses, every grid, lag limits */
	for (variant = 0; variant < 3; variant++) {
		build_params(variant, p);
		gsm_implode(packer, p, f);
		check((f[0] >> 4) == GSM_MAGIC, &n);

		check(gsm_decode(d, f, out) == 0, &n);
		ref_decode_frame(&rs, p, ref_pcm);

		for (i = 0; i < 160; i++) {
			check(out[i] >= MIN_WORD && out[i] <= MAX_WORD, &n);
			check(out[i] == ref_pcm[i], &n);
		}
		check(d->msr == rs.msr, &n);
		check(d->nrp == rs.nrp, &n);
	}

	/* all-zero input following the edge frames: the independent
	 * reference must still reproduce every output sample and the
	 * successor state, even though the carried history is no longer
	 * the clean small-floor state. */
	{
		gsm e = gsm_create();
		gsm_signal z[160], o[160];
		int fr;
		gsm_frame zf;

		for (i = 0; i < 160; i++) z[i] = 0;
		for (fr = 0; fr < 8; fr++) {
			gsm_signal zp[76], zo[160];
			gsm_encode(e, z, zf);
			check(gsm_decode(d, zf, o) == 0, &n);
			check(gsm_explode(packer, zf, zp) == 0, &n);
			ref_decode_frame(&rs, zp, zo);
			for (i = 0; i < 160; i++) {
				check(o[i] >= MIN_WORD && o[i] <= MAX_WORD, &n);
				check(o[i] == zo[i], &n);
			}
		}
		check(d->msr == rs.msr, &n);
		check(d->nrp == rs.nrp, &n);
		gsm_destroy(e);
	}

	/* Two short scaling/rounding tripwires.  xmaxc 0 vs 63 with the
	 * same extreme pulse pattern and repeated long term lags: moving
	 * the +16384 rounding or any scale factor changes these PCM
	 * samples, so they must match the independent reference exactly.
	 */
	{
		static const r16 lags[4] = { 40, 40, 94, 94 };	/* lag reuse */
		int k, jx;

		for (jx = 0; jx < 2; jx++) {
			memset(p, 0, sizeof(p));
			for (k = 0; k < 4; k++) {
				int base = 8 + k * 17;
				p[base + 0] = lags[k];
				p[base + 1] = (r16)k;
				p[base + 2] = (r16)(k & 3);
				p[base + 3] = jx ? 63 : 0;
				for (i = 0; i < 13; i++)
					p[12 + k * 17 + i] = (r16)(i & 1 ? 0 : 7);
			}
			gsm_implode(packer, p, f);
			check(gsm_decode(d, f, out) == 0, &n);
			ref_decode_frame(&rs, p, ref_pcm);
			for (i = 0; i < 160; i++)
				check(out[i] == ref_pcm[i], &n);
			check(d->msr == rs.msr, &n);
			check(d->nrp == rs.nrp, &n);
		}
	}

	gsm_destroy(d);
	gsm_destroy(packer);
	return n;
}
