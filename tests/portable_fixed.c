/*
 * portable_fixed.c -- UBSan-oriented portability tests for the
 * width-explicit GSM 06.10 integer chain.
 *
 * Three entry points (called by devcheck/target_main.c):
 *
 *   case_arithmetic()  - independent wide-integer reference rules for
 *                        the 16/32-bit shift contracts, floor rounding,
 *                        Q15 multiply rounding, saturation and the
 *                        restoring divider.  Expected values are
 *                        computed here with int64 quotient/remainder
 *                        and modular wrap rules -- never by calling the
 *                        production helpers under test.
 *   case_stream()      - the bundled 12-frame baseline fingerprint,
 *                        continuous silence, +/- extremes, pulses,
 *                        deterministic noise with two histories, and
 *                        a native-vs-WAV49 packing/PCM comparison.
 *   case_parameters()  - independently bit-packed legal frames with
 *                        edge LARs, RPE pulses, every grid position,
 *                        and long-term lag reuse; checks real output
 *                        samples, grid placement and decoder state
 *                        evolution (not just exit status).
 *
 * Each function returns the number of assertions it actually
 * evaluated (always positive here).  Any failed check prints the
 * location and aborts the process, so the no-recover UBSan build in
 * devcheck/target.sh fails loudly.
 *
 * The stream/parameter golden hashes and sentinel samples were
 * captured from the untouched reference implementation (the same
 * code that prints the devcheck baseline fingerprints
 * encoded=1727e7c8 pcm=7fc5a90a nonzero=1918) and are re-checked by
 * this file against the repaired library in every build combination.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "gsm.h"
#include "private.h"

/* ------------------------------------------------------------------ */
/* Assertion plumbing                                                  */
/* ------------------------------------------------------------------ */

#define PF_CHECK(cond) do {						      \
	++pf_n;								      \
	if (!(cond)) {							      \
		++pf_bad;						      \
		fprintf(stderr, "PF CHECK FAILED %s:%d: %s\n",		      \
			__FILE__, __LINE__, #cond);			      \
	}								      \
} while (0)

static uint32_t pf_mix32(uint32_t h, unsigned v)
{
	return (h ^ (v & 255u)) * 16777619u;
}

static uint32_t pf_pcm_hash(uint32_t h, const gsm_signal *o)
{
	int i;
	for (i = 0; i < 160; i++) {
		h = pf_mix32(h, (uint16_t)o[i]);
		h = pf_mix32(h, (unsigned)((uint16_t)o[i] >> 8));
	}
	return h;
}

/* ------------------------------------------------------------------ */
/* Independent wide-integer reference rules for case_arithmetic       */
/* ------------------------------------------------------------------ */

/* Mathematical floor division (negative values round to -infinity). */
static int64_t pf_floor_div(int64_t a, int64_t d)
{
	int64_t q = a / d;	/* C division truncates toward zero */
	int64_t r = a % d;
	if (r != 0 && ((a < 0) != (d < 0))) --q;
	return q;
}

/* Reduce a signed integer to its W-bit two's-complement value. */
static int64_t pf_wrap_w(int64_t v, int w)
{
	uint64_t mask = (1ULL << w) - 1;
	uint64_t bits = (uint64_t)v & mask;
	int64_t sign_bit = 1LL << (w - 1);
	if (bits & (uint64_t)sign_bit)
		return (int64_t)bits - (1LL << w);
	return (int64_t)bits;
}

/* Independent expectation of the gsm_asr/gsm_L_asr contract. */
static int pf_ref_asr(int w, int64_t a, int n);

/* Independent expectation of the gsm_asl/gsm_L_asl contract. */
static int pf_ref_asl(int w, int64_t a, int n)
{
	int64_t aw = pf_wrap_w(a, w);
	if (n >= w)  return 0;
	if (n <= -w) return aw < 0 ? -1 : 0;
	if (n < 0)   return pf_ref_asr(w, aw, -n);
	return (int)pf_wrap_w(aw * (1LL << n), w);
}

/* Independent expectation of the gsm_asr/gsm_L_asr contract. */
static int pf_ref_asr(int w, int64_t a, int n)
{
	int64_t aw = pf_wrap_w(a, w);
	if (n >= w)  return aw < 0 ? -1 : 0;
	if (n <= -w) return 0;
	if (n < 0)   return (int)pf_wrap_w(aw * (1LL << (-n)), w);
	return (int)pf_floor_div(aw, 1LL << n);
}

/* Independent Q15 multiply with the GSM +16384 rounding. */
static int pf_ref_mult_r(int a, int b)
{
	int64_t q;
	if (a == -32768 && b == -32768) return 32767;
	q = pf_floor_div((int64_t)a * b + 16384, 32768);
	return (int)(int16_t)(q & 0xFFFF);
}

/* Independent Q15 multiply without rounding. */
static int pf_ref_mult(int a, int b)
{
	if (a == -32768 && b == -32768) return 32767;
	return (int)(int16_t)pf_floor_div((int64_t)a * b, 32768);
}

static int16_t pf_sat16(int64_t v)
{
	if (v > 32767)  return 32767;
	if (v < -32768) return -32768;
	return (int16_t)v;
}

static int32_t pf_sat32(int64_t v)
{
	if (v > 2147483647LL)  return 2147483647;
	if (v < -2147483648LL) return (int32_t)(-2147483648LL);
	return (int32_t)v;
}

/* Independent 15-step restoring divider used by gsm_div. */
static int pf_ref_div15(int num, int den)
{
	int64_t rem = num, q = 0;
	int k;
	for (k = 14; k >= 0; k--) {
		rem <<= 1;
		if (rem >= den) {
			rem -= den;
			q |= (1LL << k);
		}
	}
	return (int)q;
}

/* Independent normalization count for a positive 32-bit value. */
static int pf_ref_norm_pos(int32_t a)
{
	int64_t v = a;
	int n = 0;
	while (v < 0x40000000LL) {
		v <<= 1;
		++n;
	}
	return n;
}

int case_arithmetic(void)
{
	int pf_n = 0, pf_bad = 0;
	static const int av16[] = {
		0, 1, -1, 2, -2, 3, -3, 5, -5, 7, -7, 8, -8, 15, -15,
		16, -16, 100, -100, 1000, -1000, 32767, -32768
	};
	static const int64_t av32[] = {
		0, 1, -1, 2, -2, 3, -5, 7, -7, 100, -100, 1000, -1000,
		100000, -100000, 1073741823LL, -1073741824LL,
		2147483647LL, -2147483648LL
	};
	static const int ns[] = {
		-40, -33, -32, -31, -17, -16, -15, -2, -1, 0, 1, 2, 3, 4,
		7, 10, 15, 16, 17, 31, 32, 33, 40
	};
	static const int corners[] = {
		-32768, -32767, -16384, -5, -3, -1, 0, 1, 3, 5,
		16383, 16384, 32767
	};
	unsigned i, j;

	/* --- 16-bit shift contract: negative odd shifts, word edges,
	 *     minimum negative, out-of-width counts, reverse direction. */
	for (i = 0; i < sizeof(av16)/sizeof(av16[0]); i++) {
		for (j = 0; j < sizeof(ns)/sizeof(ns[0]); j++) {
			int a = av16[i], n = ns[j];
			PF_CHECK((int)gsm_asl((word)a, n) == pf_ref_asl(16, a, n));
			PF_CHECK((int)gsm_asr((word)a, n) == pf_ref_asr(16, a, n));
		}
	}

	/* --- 32-bit shift contract with the same edge matrix. */
	for (i = 0; i < sizeof(av32)/sizeof(av32[0]); i++) {
		for (j = 0; j < sizeof(ns)/sizeof(ns[0]); j++) {
			int64_t a = av32[i];
			int n = ns[j];
			PF_CHECK((int)gsm_L_asl((longword)a, n) == pf_ref_asl(32, a, n));
			PF_CHECK((int)gsm_L_asr((longword)a, n) == pf_ref_asr(32, a, n));
		}
	}

	/* Named sign/rounding edge cases called out in the task. */
	PF_CHECK(gsm_asr((word)-5, 1) == -3);	/* negative odd, floor */
	PF_CHECK(gsm_asr((word)-5, 2) == -2);
	PF_CHECK(gsm_asr((word)-1, 15) == -1);
	PF_CHECK(gsm_asr((word)-32768, 3) == -4096);
	PF_CHECK(gsm_asl((word)-5, 10) == (word)-5120); /* low-16 truncation */
	PF_CHECK(gsm_asl((word)32767, 1) == (word)-2);	/* 0x7FFF<<1 wraps to 0xFFFE */
	PF_CHECK(gsm_asl((word)-32768, 1) == 0);	/* 0x8000 << 1 truncates */
	PF_CHECK(gsm_asl((word)1, 16) == 0);		/* beyond word width */
	PF_CHECK(gsm_asr((word)-1, 16) == -1);
	PF_CHECK(gsm_asr((word)1, 16) == 0);
	PF_CHECK(gsm_asl((word)1, -1) == 0);		/* reverse: asr(1,1) */
	PF_CHECK(gsm_asr((word)1, -1) == (word)2);	/* reverse: asl(1,1) */
	PF_CHECK(gsm_L_asr((longword)-2147483648LL, 1) == -1073741824);
	PF_CHECK(gsm_L_asr((longword)-2147483648LL, 31) == -1);
	PF_CHECK(gsm_L_asl((longword)2147483647, 1) == (longword)-2); /* low 32 */
	PF_CHECK(gsm_L_asl((longword)-2147483648LL, 1) == 0);

	/* --- Q15 multiply and rounded multiply over corner matrices. */
	for (i = 0; i < sizeof(corners)/sizeof(corners[0]); i++) {
		for (j = 0; j < sizeof(corners)/sizeof(corners[0]); j++) {
			int a = corners[i], b = corners[j];
			PF_CHECK((int)gsm_mult_r((word)a, (word)b) == pf_ref_mult_r(a, b));
			PF_CHECK((int)gsm_mult((word)a, (word)b) == pf_ref_mult(a, b));
		}
	}

	/* The MIN*MIN Q15 special case is defined as MAX_WORD. */
	PF_CHECK(gsm_mult_r(MIN_WORD, MIN_WORD) == MAX_WORD);
	PF_CHECK(gsm_mult(MIN_WORD, MIN_WORD) == MAX_WORD);

	/* --- Saturating 16-bit add/subtract at the critical limits. */
	{
		static const int ab[] = { -32768, -32767, -1, 0, 1, 32766, 32767 };
		for (i = 0; i < sizeof(ab)/sizeof(ab[0]); i++) {
			for (j = 0; j < sizeof(ab)/sizeof(ab[0]); j++) {
				int a = ab[i], b = ab[j];
				PF_CHECK((int)gsm_add((word)a, (word)b)
					 == (int)pf_sat16((int64_t)a + b));
				PF_CHECK((int)gsm_sub((word)a, (word)b)
					 == (int)pf_sat16((int64_t)a - b));
			}
		}
	}
	PF_CHECK(gsm_add(MAX_WORD, 1) == MAX_WORD);
	PF_CHECK(gsm_add(MIN_WORD, -1) == MIN_WORD);
	PF_CHECK(gsm_sub(MIN_WORD, 1) == MIN_WORD);
	PF_CHECK(gsm_sub(MAX_WORD, -1) == MAX_WORD);
	PF_CHECK(gsm_abs(MIN_WORD) == MAX_WORD);
	PF_CHECK(gsm_abs((word)-1) == 1);

	/* --- Saturating 32-bit longword add/subtract. */
	{
		static const int64_t lab[] = {
			-2147483648LL, -1073741824LL, -32768, -1, 0, 1,
			32767, 1073741823LL, 2147483647LL
		};
		for (i = 0; i < sizeof(lab)/sizeof(lab[0]); i++) {
			for (j = 0; j < sizeof(lab)/sizeof(lab[0]); j++) {
				int64_t a = lab[i], b = lab[j];
				PF_CHECK((int)gsm_L_add((longword)a, (longword)b)
					 == (int)pf_sat32(a + b));
				PF_CHECK((int)gsm_L_sub((longword)a, (longword)b)
					 == (int)pf_sat32(a - b));
			}
		}
	}

	/* --- Normalization counts on the values the chain feeds it. */
	{
		static const int32_t normvals[] = {
			1, 2, 255, 256, 65535, 65536, 0x3FFFFFFF,
			0x40000000, 0x7FFFFFFF, (int32_t)0x7FFF0000
		};
		for (i = 0; i < sizeof(normvals)/sizeof(normvals[0]); i++)
			PF_CHECK((int)gsm_norm((longword)normvals[i])
				 == pf_ref_norm_pos(normvals[i]));
		PF_CHECK(gsm_norm((longword)-2147483648LL) == 0);
		PF_CHECK(gsm_norm((longword)-1073741824LL) == 0);
		PF_CHECK(gsm_norm((longword)(32767 << 16)) == 0);
	}

	/* --- Restoring divider against the independent wide rule. */
	{
		static const int nums[] = { 0, 1, 2, 3, 5, 100, 1000, 32767 };
		static const int dens[] = { 1, 2, 3, 7, 100, 1000, 32767 };
		for (i = 0; i < sizeof(nums)/sizeof(nums[0]); i++) {
			int num = nums[i];
			for (j = 0; j < sizeof(dens)/sizeof(dens[0]); j++) {
				int den = dens[j];
				if (den < num) continue;	/* gsm_div precondition */
				PF_CHECK((int)gsm_div((word)num, (word)den)
					 == pf_ref_div15(num, den));
			}
		}
		PF_CHECK(gsm_div((word)1, (word)2) == 16384);
		PF_CHECK(gsm_div((word)1, (word)1) == 32767);
		PF_CHECK(gsm_div((word)0, (word)100) == 0);
	}

	/*
	 * --- RPE dequant scaling composition, mirroring rpe.c
	 * APCM_inverse_quantization for xmaxc=63 (exp=6, mant=7,
	 * FAC[7]=32767, temp2 = 6-exp = 0, temp3 = asl(1,-1) = 0).
	 * These exact values move if a shift/rounding position is moved.
	 */
	{
		word t;
		longword ltmp;	/* required by the GSM_ADD macro */
		t = gsm_shl16( (word)((7 << 1) - 7), 12 );	/* xMc=7 -> +7 */
		t = GSM_MULT_R( 32767, t );
		t = GSM_ADD( t, gsm_asl( 1, gsm_sub( 6 - 6, 1 ) ) );
		PF_CHECK(gsm_asr( t, 0 ) == 28671);
		t = gsm_shl16( (word)((0 << 1) - 7), 12 );	/* xMc=0 -> -7 */
		t = GSM_MULT_R( 32767, t );
		t = GSM_ADD( t, gsm_asl( 1, gsm_sub( 6 - 6, 1 ) ) );
		PF_CHECK(gsm_asr( t, 0 ) == (word)-28671);
		/* xmaxc=0 path: exp=-4 -> mant=7 (FAC[7]=32767),
		 * temp2=10, temp3=512, final gsm_asr(...,10). */
		t = gsm_shl16( (word)((4 << 1) - 7), 12 );	/* xMc=4 -> +1 */
		t = GSM_MULT_R( 32767, t );
		t = GSM_ADD( t, gsm_asl( 1, gsm_sub( 6 - (-4), 1 ) ) );
		PF_CHECK(gsm_asr( t, 10 ) == 4);
	}

	if (pf_bad) {
		fprintf(stderr, "case_arithmetic: %d failures among %d checks\n",
			pf_bad, pf_n);
		abort();
	}
	printf("case_arithmetic: %d independent arithmetic checks passed\n", pf_n);
	return pf_n;
}

/* ------------------------------------------------------------------ */
/* Stream helpers                                                      */
/* ------------------------------------------------------------------ */

/* Run one encode/decode frame and fold all fingerprints.
 * Returns the gsm_decode status (0 on success). */
static int pf_step(gsm e, gsm d, gsm_signal *in, gsm_byte frame[33],
		   uint32_t *enc_h, uint32_t *pcm_h, int *nonzero)
{
	gsm_signal out[160];
	int i, rc;
	gsm_encode(e, in, frame);
	for (i = 0; i < 33; i++) *enc_h = pf_mix32(*enc_h, frame[i]);
	rc = gsm_decode(d, frame, out);
	*pcm_h = pf_pcm_hash(*pcm_h, out);
	for (i = 0; i < 160; i++) *nonzero += (out[i] != 0);
	return rc;
}

/* The exact devcheck/baseline.c 12-frame signal. */
static void pf_fill_baseline(int frame, gsm_signal in[160], uint32_t *rng)
{
	int i;
	for (i = 0; i < 160; i++) {
		*rng = *rng * 1664525u + 1013904223u;
		in[i] = (gsm_signal)((int)(*rng >> 16) - 32768);
		if (frame == 0) in[i] = 0;
		if (frame == 1) in[i] = (gsm_signal)(i % 2 ? 32767 : -32768);
	}
}

int case_stream(void)
{
	int pf_n = 0, pf_bad = 0;
	gsm e, d;
	gsm_signal in[160];
	gsm_byte frame[33];
	uint32_t enc, pcm, rng;
	int nonzero, fr, i;

	/* ---- S1: bundled baseline fingerprint (the compatibility anchor) */
	e = gsm_create(); d = gsm_create();
	PF_CHECK(e && d);
	enc = 2166136261u; pcm = enc; nonzero = 0; rng = 7;
	for (fr = 0; fr < 12; fr++) {
		pf_fill_baseline(fr, in, &rng);
		PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
		PF_CHECK((frame[0] >> 4) == (unsigned)GSM_MAGIC);
	}
	PF_CHECK(enc == 0x1727e7c8u);
	PF_CHECK(pcm == 0x7fc5a90au);
	PF_CHECK(nonzero == 1918);
	gsm_destroy(e); gsm_destroy(d);

	/* ---- S2: continuous silence, 8 frames */
	e = gsm_create(); d = gsm_create();
	PF_CHECK(e && d);
	memset(in, 0, sizeof(in));
	enc = 2166136261u; pcm = enc; nonzero = 0;
	for (fr = 0; fr < 8; fr++)
		PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
	PF_CHECK(enc == 0x47a5e3ddu);
	PF_CHECK(pcm == 0x8f3742ddu);
	PF_CHECK(nonzero == 1278);
	gsm_destroy(e); gsm_destroy(d);

	/* ---- S3: positive/negative extremes and edge patterns, 6 frames */
	e = gsm_create(); d = gsm_create();
	PF_CHECK(e && d);
	enc = 2166136261u; pcm = enc; nonzero = 0;
	for (fr = 0; fr < 6; fr++) {
		for (i = 0; i < 160; i++) {
			switch (fr) {
			case 0: in[i] = (gsm_signal)(i % 2 ? 32767 : -32768); break;
			case 1: in[i] = 32767; break;
			case 2: in[i] = -32768; break;
			case 3: in[i] = (gsm_signal)(i % 2 ? -32768 : 32767); break;
			case 4: in[i] = (gsm_signal)((i % 4 == 0) ? 32767
						: (i % 4 == 2 ? -32768 : 0)); break;
			default: in[i] = (gsm_signal)((i - 80) * 400); break;
			}
		}
		PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
	}
	PF_CHECK(enc == 0x953d99edu);
	PF_CHECK(pcm == 0xa466444bu);
	PF_CHECK(nonzero == 960);
	gsm_destroy(e); gsm_destroy(d);

	/* ---- S4: pulses / impulses, 4 frames */
	e = gsm_create(); d = gsm_create();
	PF_CHECK(e && d);
	enc = 2166136261u; pcm = enc; nonzero = 0;
	for (fr = 0; fr < 4; fr++) {
		memset(in, 0, sizeof(in));
		if (fr == 0) in[0] = 32767;
		if (fr == 1) in[80] = -32768;
		if (fr == 2) {
			static const int pos[5] = { 0, 40, 80, 120, 159 };
			for (i = 0; i < 5; i++)
				in[pos[i]] = (gsm_signal)(i % 2 ? -32768 : 32767);
		}
		if (fr == 3)
			for (i = 0; i < 160; i += 3) in[i] = 20000;
		PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
	}
	PF_CHECK(enc == 0xe7e0f4d7u);
	PF_CHECK(pcm == 0x8e4bcf5cu);
	PF_CHECK(nonzero == 572);
	gsm_destroy(e); gsm_destroy(d);

	/* ---- S5a: deterministic noise on a fresh instance, 8 frames */
	{
		uint32_t rs = 0xABCDEF01u;
		e = gsm_create(); d = gsm_create();
		PF_CHECK(e && d);
		enc = 2166136261u; pcm = enc; nonzero = 0;
		for (fr = 0; fr < 8; fr++) {
			for (i = 0; i < 160; i++) {
				rs = rs * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rs >> 16) - 32768);
			}
			PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
		}
		PF_CHECK(enc == 0x13207273u);
		PF_CHECK(pcm == 0x7995e49cu);
		PF_CHECK(nonzero == 1278);
		gsm_destroy(e); gsm_destroy(d);
	}

	/* ---- S5b: same noise after 4 warmup extreme frames (history) */
	{
		uint32_t rs;
		uint32_t pcm_a = 0x7995e49cu;
		e = gsm_create(); d = gsm_create();
		PF_CHECK(e && d);
		enc = 2166136261u; pcm = enc; nonzero = 0;
		for (fr = 0; fr < 4; fr++) {
			for (i = 0; i < 160; i++)
				in[i] = (gsm_signal)(i % 2 ? 32767 : -32768);
			PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
		}
		/* Hash only the eight target noise frames below. */
		enc = 2166136261u; pcm = enc; nonzero = 0;
		rs = 0xABCDEF01u;
		for (fr = 0; fr < 8; fr++) {
			for (i = 0; i < 160; i++) {
				rs = rs * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rs >> 16) - 32768);
			}
			PF_CHECK(pf_step(e, d, in, frame, &enc, &pcm, &nonzero) == 0);
		}
		PF_CHECK(enc == 0x571105eau);
		PF_CHECK(pcm == 0xaf783cabu);
		PF_CHECK(nonzero == 1280);
		PF_CHECK(pcm != pcm_a);	/* different history -> different state */
		gsm_destroy(e); gsm_destroy(d);
	}

	/* ---- S6: native packing vs WAV49 packing on the same PCM.
	 * The 12-frame rng=12345 sequence is the one captured by the
	 * oracle; the first (index-1) WAV branch is a self-contained
	 * frame and must decode sample-identically to native packing.
	 * The whole WAV stream hash is pinned as a regression anchor. */
	{
		gsm_signal po[160], pw[160], pw2[160];
		gsm_frame fo, fw, fw2;
		gsm eo = gsm_create(), do_ = gsm_create();
		gsm ew = gsm_create(), dw = gsm_create();
		gsm ew2 = gsm_create(), dw2 = gsm_create();
		int one = 1, diff0 = 0, eqw = 1;
		uint32_t ho = 2166136261u, hw = ho, hw2 = ho, rs = 12345u;
		PF_CHECK(eo && do_ && ew && dw && ew2 && dw2);
		PF_CHECK(gsm_option(ew, GSM_OPT_WAV49, &one) >= 0);
		PF_CHECK(gsm_option(dw, GSM_OPT_WAV49, &one) >= 0);
		PF_CHECK(gsm_option(ew2, GSM_OPT_WAV49, &one) >= 0);
		PF_CHECK(gsm_option(dw2, GSM_OPT_WAV49, &one) >= 0);
		for (fr = 0; fr < 12; fr++) {
			for (i = 0; i < 160; i++) {
				rs = rs * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rs >> 16) - 32768);
				if (fr == 0) in[i] = 0;
			}
			gsm_encode(eo, in, fo);
			PF_CHECK(gsm_decode(do_, fo, po) == 0);
			gsm_encode(ew, in, fw);
			PF_CHECK(gsm_decode(dw, fw, pw) == 0);
			gsm_encode(ew2, in, fw2);
			PF_CHECK(gsm_decode(dw2, fw2, pw2) == 0);
			ho = pf_pcm_hash(ho, po);
			hw = pf_pcm_hash(hw, pw);
			hw2 = pf_pcm_hash(hw2, pw2);
			if (fr == 0) {
				static const int s0[16] = {
					8, 0, 0, 8, 8, 8, 16, 8, 8, 16, 16, 8,
					16, 16, 16, 16
				};
				for (i = 0; i < 16; i++) {
					PF_CHECK((int)po[i] == s0[i]);
					PF_CHECK((int)pw[i] == s0[i]);
				}
				for (i = 0; i < 160; i++)
					if (po[i] != pw[i]) diff0++;
			}
			for (i = 0; i < 160; i++)
				if (pw[i] != pw2[i]) eqw = 0;
		}
		PF_CHECK(diff0 == 0);			/* branch-A frame identical */
		PF_CHECK(eqw);				/* WAV path deterministic */
		PF_CHECK(ho == 0x40450fc6u);		/* native anchor for sequence */
		PF_CHECK(hw == 0x4f70844fu);		/* WAV49 anchor */
		PF_CHECK(hw == hw2);
		gsm_destroy(eo); gsm_destroy(do_);
		gsm_destroy(ew); gsm_destroy(dw);
		gsm_destroy(ew2); gsm_destroy(dw2);
	}

	/* ---- S7: the same 76 parameters through native and WAV49
	 * packing.  The WAV #49 format pairs two 260-bit frames into
	 * a 65-byte stream with a chained nibble between the alternating
	 * index-0/index-1 halves (exercised end-to-end by S6).  The
	 * index-1 WAV packing branch is self-contained for one frame, so
	 * here we announce FRAME_INDEX=1 on dedicated implode/explode
	 * states and round-trip the parameters recovered from the native
	 * frame through the WAV49 packer/unpacker, comparing all 76. */
	{
		gsm po = gsm_create(), px = gsm_create();
		gsm pw = gsm_create(), pe = gsm_create();
		gsm_signal o76[76], w76[76];
		gsm_byte fo[33], fw[33];
		uint32_t rs = 0xABCDEF01u;
		int one = 1, idx1 = 1, f, i, mism;
		PF_CHECK(po && px && pw && pe);
		PF_CHECK(gsm_option(pw, GSM_OPT_WAV49, &one) >= 0);
		PF_CHECK(gsm_option(pe, GSM_OPT_WAV49, &one) >= 0);
		for (f = 0; f < 8; f++) {
			for (i = 0; i < 160; i++) {
				rs = rs * 1664525u + 1013904223u;
				in[i] = (gsm_signal)((int)(rs >> 16) - 32768);
			}
			/* Native frame for this PCM, then its 76 parameters. */
			gsm_encode(po, in, fo);
			PF_CHECK(gsm_explode(px, fo, o76) == 0);
			/* WAV49 self-contained index-1 pack of the SAME params. */
			PF_CHECK(gsm_option(pw, GSM_OPT_FRAME_INDEX, &idx1) >= 0);
			gsm_implode(pw, o76, fw);
			PF_CHECK(gsm_option(pe, GSM_OPT_FRAME_INDEX, &idx1) >= 0);
			PF_CHECK(gsm_explode(pe, fw, w76) == 0);
			mism = 0;
			for (i = 0; i < 76; i++) {
				PF_CHECK((int)w76[i] == (int)o76[i]);
				if (w76[i] != o76[i]) mism++;
			}
			PF_CHECK(mism == 0);
		}
		gsm_destroy(po); gsm_destroy(px);
		gsm_destroy(pw); gsm_destroy(pe);
	}

	if (pf_bad) {
		fprintf(stderr, "case_stream: %d failures among %d checks\n",
			pf_bad, pf_n);
		abort();
	}
	printf("case_stream: %d stream checks passed\n", pf_n);
	return pf_n;
}

/* ------------------------------------------------------------------ */
/* Parameter-frame construction and decoding (case_parameters)        */
/* ------------------------------------------------------------------ */

typedef struct {
	int L[8];
	int N[4];
	int b[4];
	int M[4];
	int X[4];
	int x[52];
} pf_params_t;

typedef struct {
	uint8_t b[33];
	int pos;
} pf_bits_t;

static void pf_bits_put(pf_bits_t *p, unsigned v, int w)
{
	int i;
	for (i = w - 1; i >= 0; i--) {
		int bit = (v >> i) & 1u;
		int byte = p->pos >> 3;
		int off = 7 - (p->pos & 7);
		if (bit) p->b[byte] |= (uint8_t)(1u << off);
		p->pos++;
	}
}

/* Independent MSB-first packer for the native 33-byte GSM frame:
 * 4 magic bits 0xD then LAR widths 6,6,5,5,4,4,3,3 and four
 * subframes of Nc(7), bc(2), Mc(2), xmaxc(6), 13x xMc(3). */
static void pf_pack(gsm_byte f[33], const pf_params_t *P)
{
	static const int lw[8] = { 6, 6, 5, 5, 4, 4, 3, 3 };
	pf_bits_t p;
	int i, j;
	memset(&p, 0, sizeof(p));
	pf_bits_put(&p, 0xD, 4);
	for (i = 0; i < 8; i++) pf_bits_put(&p, (unsigned)P->L[i], lw[i]);
	for (j = 0; j < 4; j++) {
		pf_bits_put(&p, (unsigned)P->N[j], 7);
		pf_bits_put(&p, (unsigned)P->b[j], 2);
		pf_bits_put(&p, (unsigned)P->M[j], 2);
		pf_bits_put(&p, (unsigned)P->X[j], 6);
		for (i = 0; i < 13; i++)
			pf_bits_put(&p, (unsigned)P->x[j * 13 + i], 3);
	}
	/* 4 + 36 + 4*(7+2+2+6+39) == 264 bits == 33 bytes. */
	if (p.pos != 264) { fprintf(stderr, "packed %d bits\n", p.pos); abort(); }
	memcpy(f, p.b, 33);
}

static int pf_decode_golden(const pf_params_t *P, gsm_signal out[160],
			    uint32_t *h, int *nz)
{
	gsm_byte f[33];
	gsm d;
	int rc, i;
	pf_pack(f, P);
	d = gsm_create();
	if (!d) abort();
	rc = gsm_decode(d, f, out);
	gsm_destroy(d);
	*h = pf_pcm_hash(2166136261u, out);
	*nz = 0;
	for (i = 0; i < 160; i++) *nz += (out[i] != 0);
	return rc;
}

int case_parameters(void)
{
	int pf_n = 0, pf_bad = 0;
	static const int Lsil[8] = { 32, 32, 20, 11, 12, 12, 4, 4 };
	static const int Lmax[8] = { 63, 63, 31, 31, 15, 15, 7, 7 };
	static const int N40[4] = { 40, 40, 40, 40 };
	static const int b0[4] = { 0, 0, 0, 0 };
	static const int X0[4] = { 0, 0, 0, 0 };
	pf_params_t K1, K2, K3, G[4], K8, K9, K10, K11;
	gsm_signal out[160];
	gsm_signal gout[4][160];
	uint32_t h;
	int nz, rc, m, k, i, diff;

	memset(&K1, 0, sizeof(K1));
	memcpy(K1.L, Lmax, sizeof(Lmax));
	memcpy(K1.N, N40, sizeof(N40));
	memcpy(K1.b, b0, sizeof(b0));
	memcpy(K1.X, X0, sizeof(X0));

	memset(&K2, 0, sizeof(K2));	/* all LARc/fields zero */
	memcpy(K2.N, N40, sizeof(N40));
	memcpy(K2.b, b0, sizeof(b0));
	memcpy(K2.X, X0, sizeof(X0));

	memset(&K3, 0, sizeof(K3));
	memcpy(K3.L, Lsil, sizeof(Lsil));
	memcpy(K3.N, N40, sizeof(N40));
	memcpy(K3.b, b0, sizeof(b0));
	K3.X[0] = 63;
	K3.x[0] = 7;		/* one positive RPE pulse, grid Mc=0 */

	for (m = 0; m < 4; m++) {
		memset(&G[m], 0, sizeof(G[m]));
		memcpy(G[m].L, Lsil, sizeof(Lsil));
		memcpy(G[m].N, N40, sizeof(N40));
		memcpy(G[m].b, b0, sizeof(b0));
		G[m].M[0] = G[m].M[1] = G[m].M[2] = G[m].M[3] = m;
		G[m].X[0] = G[m].X[1] = G[m].X[2] = G[m].X[3] = 63;
		for (i = 0; i < 4; i++) G[m].x[i * 13] = 7;
	}

	memset(&K8, 0, sizeof(K8));
	memcpy(K8.L, Lsil, sizeof(Lsil));
	memcpy(K8.N, N40, sizeof(N40));
	K8.b[0] = K8.b[1] = K8.b[2] = K8.b[3] = 3;
	K8.X[0] = K8.X[1] = K8.X[2] = K8.X[3] = 63;
	for (i = 0; i < 52; i++) K8.x[i] = 4;

	memset(&K9, 0, sizeof(K9));
	memcpy(K9.L, Lsil, sizeof(Lsil));
	K9.N[0] = K9.N[1] = K9.N[2] = K9.N[3] = 120;
	K9.b[0] = K9.b[1] = K9.b[2] = K9.b[3] = 3;
	K9.M[0] = K9.M[1] = K9.M[2] = K9.M[3] = 1;
	K9.X[0] = K9.X[1] = K9.X[2] = K9.X[3] = 63;
	for (i = 0; i < 52; i++) K9.x[i] = (i % 13 == 0) ? 7 : 0;

	memset(&K10, 0, sizeof(K10));
	memcpy(K10.L, Lsil, sizeof(Lsil));
	K10.N[0] = 39; K10.N[1] = 121; K10.N[2] = 40; K10.N[3] = 120;
	K10.b[0] = K10.b[1] = K10.b[2] = K10.b[3] = 3;
	K10.M[0] = K10.M[1] = K10.M[2] = K10.M[3] = 1;
	K10.X[0] = K10.X[1] = K10.X[2] = K10.X[3] = 63;
	for (i = 0; i < 52; i++) K10.x[i] = (i % 13 == 0) ? 7 : 0;

	memset(&K11, 0, sizeof(K11));
	memcpy(K11.L, Lmax, sizeof(Lmax));
	K11.N[0] = K11.N[1] = K11.N[2] = K11.N[3] = 120;
	K11.b[0] = K11.b[1] = K11.b[2] = K11.b[3] = 3;
	K11.M[0] = K11.M[1] = K11.M[2] = K11.M[3] = 3;
	K11.X[0] = K11.X[1] = K11.X[2] = K11.X[3] = 63;
	for (i = 0; i < 52; i++) K11.x[i] = 7;

	/* ---- Edge LAR vectors at both ends of their bit widths. */
	rc = pf_decode_golden(&K1, out, &h, &nz);
	PF_CHECK(rc == 0);
	PF_CHECK(h == 0x1032ba4eu);
	PF_CHECK(nz == 158);

	rc = pf_decode_golden(&K2, out, &h, &nz);
	PF_CHECK(rc == 0);
	PF_CHECK(h == 0xb17cac07u);
	PF_CHECK(nz == 160);

	/* ---- Short example 1: edge LAR + single RPE pulse (K3).
	 * The exact leading samples exercise the LAR rebuild, Q15
	 * rounding in GSM_MULT_R, the FAC mantissa scale and the final
	 * gsm_asr scaling; moving any of those shifts changes PCM. */
	{
		static const int sK3[16] = {
			32760, 32760, 32760, -22096, -18280, -19200,
			-32768, -32768, -32768, -32768, -32768, -32768,
			-32768, -32768, -30184, -32768
		};
		rc = pf_decode_golden(&K3, out, &h, &nz);
		PF_CHECK(rc == 0);
		PF_CHECK(h == 0x6a31924du);
		PF_CHECK(nz == 160);
		for (i = 0; i < 16; i++) PF_CHECK((int)out[i] == sK3[i]);
	}

	/* ---- All four RPE grids: pinned samples + the exact grid-shift
	 * relation in the first coefficient segment (Gm[m+k] == G0[k]). */
	{
		static const int sent[4][16] = {
			{ 32760, 32760, 32760, -22096, -18280, -19200,
			  -32768, -32768, -32768, -32768, -32768, -32768,
			  -32768, -32768, -30184, -32768 },
			{ 0, 32760, 32760, 32760, -22096, -18280, -19200,
			  -32768, -32768, -32768, -32768, -32768, -32768,
			  -32768, -32768, -29504 },
			{ 0, 0, 32760, 32760, 32760, -22096, -18280, -19200,
			  -32768, -32768, -32768, -32768, -32768, -28776,
			  -32768, -32768 },
			{ 0, 0, 0, 32760, 32760, 32760, -22096, -18280, -19200,
			  -32768, -32768, -32768, -32768, -32768, -27200,
			  -32768 }
		};
		static const uint32_t gh[4] = {
			0x8abc5256u, 0xeda6e3e1u, 0xc53e891eu, 0xd56070fau
		};
		static const int gnz[4] = { 160, 159, 158, 157 };
		for (m = 0; m < 4; m++) {
			rc = pf_decode_golden(&G[m], gout[m], &h, &nz);
			PF_CHECK(rc == 0);
			PF_CHECK(h == gh[m]);
			PF_CHECK(nz == gnz[m]);
			for (i = 0; i < 16; i++)
				PF_CHECK((int)gout[m][i] == sent[m][i]);
			PF_CHECK(h != gh[(m + 1) & 3] || m == 3);
		}
		for (m = 1; m < 4; m++)
			for (k = 0; k <= 12 - m; k++)
				PF_CHECK((int)gout[m][m + k] == (int)gout[0][k]);
	}

	/* ---- Long-term lag reuse and successor state (K8).
	 * Same legal frame decoded twice on one decoder: the second
	 * output differs from a fresh decoder's first output in 139
	 * samples; its pinned hash/sentinels prove the dp0/nrp/LAR
	 * state propagated through the LTP synthesis and filters. */
	{
		gsm_byte f[33];
		gsm d = gsm_create(), d2 = gsm_create();
		gsm_signal o1[160], o2[160], o2f[160];
		uint32_t h1, h2, h2f;
		int n1, n2, n2f;
		static const int sK8o2[16] = {
			32760, 31120, 12568, 32760, 32760, 25432, 32760,
			32760, 19416, 32760, 32760, 18120, 32760, 32760,
			25400, 32760
		};
		PF_CHECK(d && d2);
		pf_pack(f, &K8);
		PF_CHECK(gsm_decode(d, f, o1) == 0);
		PF_CHECK(gsm_decode(d, f, o2) == 0);
		PF_CHECK(gsm_decode(d2, f, o2f) == 0);
		h1 = pf_pcm_hash(2166136261u, o1);
		h2 = pf_pcm_hash(2166136261u, o2);
		h2f = pf_pcm_hash(2166136261u, o2f);
		n1 = n2 = n2f = diff = 0;
		for (i = 0; i < 160; i++) {
			n1 += o1[i] != 0;
			n2 += o2[i] != 0;
			n2f += o2f[i] != 0;
			if (o2[i] != o2f[i]) diff++;
		}
		PF_CHECK(h1 == 0xc2cfaa17u);
		PF_CHECK(n1 == 160);
		PF_CHECK(h2 == 0x97a9109au);	/* second frame, evolved state */
		PF_CHECK(n2 == 160);
		PF_CHECK(h2f == 0xc2cfaa17u);	/* fresh state repeats first */
		PF_CHECK(n2f == 160);
		PF_CHECK(diff == 139);
		for (i = 0; i < 16; i++) PF_CHECK((int)o2[i] == sK8o2[i]);
		gsm_destroy(d); gsm_destroy(d2);
	}

	/* ---- Legal 120-sample lag edge and the out-of-range fallback
	 * (Nc=39/121 must reuse S->nrp without rejecting the frame). */
	rc = pf_decode_golden(&K9, out, &h, &nz);
	PF_CHECK(rc == 0);
	PF_CHECK(h == 0x1c2e61c4u);
	PF_CHECK(nz == 159);

	rc = pf_decode_golden(&K10, out, &h, &nz);
	PF_CHECK(rc == 0);
	PF_CHECK(h == 0xd46b5d71u);
	PF_CHECK(nz == 159);

	/* ---- Kitchen-sink legal frame: every field at its width max.
	 * Only structural/determinism checks here; it must run clean
	 * under full UBSan and decode identically on a second instance. */
	{
		gsm_signal a[160], b[160];
		uint32_t ha, hb;
		rc = pf_decode_golden(&K11, a, &ha, &nz);
		PF_CHECK(rc == 0);
		PF_CHECK(nz > 0);
		rc = pf_decode_golden(&K11, b, &hb, &nz);
		PF_CHECK(rc == 0);
		PF_CHECK(ha == hb);
		for (i = 0; i < 160; i++) {
			PF_CHECK(a[i] >= -32768 && a[i] <= 32767);
			PF_CHECK((int)a[i] == (int)b[i]);
		}
	}

	if (pf_bad) {
		fprintf(stderr, "case_parameters: %d failures among %d checks\n",
			pf_bad, pf_n);
		abort();
	}
	printf("case_parameters: %d parameter/state checks passed\n", pf_n);
	return pf_n;
}
