/*
 * cng_contract.c -- task contract suite for the independent CNG reference
 * (tests/cng_reference.[ch]).
 *
 * Three registered groups, driven by task_support/driver.c:
 *   excitation : independent model vs the production
 *                computeComfortNoiseExcitationVector on self-constructed
 *                deterministic small aperiodic 154-point histories, covering
 *                the negative-discriminant fallback (including the
 *                not-reset cross-term re-accumulation start), both root
 *                choices, all fractional phases, the even delta scaling with
 *                its odd->even correction, signed root scaling and the
 *                cross-subframe feedback; every one of the 80 excitation
 *                samples and the final 16-bit seed is compared.
 *   timeline   : the real bcg729Decoder driven through speech / 2-byte SID /
 *                SID-hold (NULL,len0,SIDFlag=1) / CNG erasure (NULL,
 *                frameErasureFlag=1) / speech recovery / a second SID run,
 *                with the model advancing continuously from one allowed
 *                154-point boundary read taken from an independent replay
 *                decoder; two instances are interleaved and must stay
 *                mutually identical and continuous.
 *   isolation  : distinct input instances, destroy-and-recreate
 *                determinism, and a long SID-hold silence followed by speech
 *                re-entry checking history ownership.
 *
 * The reference model itself never calls production CNG/random/math code;
 * this file is the comparison harness and is allowed to call the production
 * decoder/encoder and the production excitation entry as the oracle.
 *
 * On the first content difference cm_check() emits one structured line
 * beginning with CONTENT_MISMATCH (instance/frame/subframe/sample-or-state
 * and expected/actual) and then routes the failure through TASK_CHECK, so the
 * task driver counts and reports it. This file defines no main().
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "task_support/check.h"
#include "bcg729/encoder.h"
#include "bcg729/decoder.h"
#include "typedef.h"
#include "cng.h"
#include "cng_reference.h"

/* ------------------------------------------------------------------ */
/* Structured content comparison                                      */
/* ------------------------------------------------------------------ */

/* Compare one integer content item. On mismatch print the machine- and
 * human-readable first-diff line to stderr (flushed before the TASK_CHECK
 * FAIL line) and let TASK_CHECK return 1 from this helper. On success the
 * check is counted by the task driver. */
static int cm_check(int ok, const char *instance, int frame, int subframe,
                    int sample, const char *name, long expected, long actual)
{
	if (!ok) {
		fprintf(stderr,
			"CONTENT_MISMATCH instance=%s frame=%d subframe=%d sample=%d name=%s expected=%ld actual=%ld\n",
			instance, frame, subframe, sample, name, expected, actual);
		fflush(stderr);
	}
	TASK_CHECK(ok);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Deterministic material generators                                   */
/* ------------------------------------------------------------------ */

/* Self-constructed deterministic aperiodic 154-point past excitation.
 * Small bounded integer mix (no floating point, no production state). The
 * cap lets the discriminant-scaling case deliberately use a wider but still
 * fully deterministic amplitude to reach the delta>=2^31 scaling path. */
static void cng_make_history(int16_t h[CNG_REF_L_PAST_EXCITATION],
                             unsigned profile, int cap)
{
	int i;
	for (i = 0; i < CNG_REF_L_PAST_EXCITATION; ++i) {
		uint32_t t = (uint32_t)i + profile * 131u;
		uint32_t x = t * 2654435761u + profile * 2246822519u + 0x9e3779b9u;
		int v;
		x ^= x >> 16;
		x *= 2246822519u;
		x ^= x >> 13;
		v = (int)(x % (uint32_t)(2 * cap + 1)) - cap;
		v += (int)((i * 29 + (int)profile * 7) % 53u) - 26;
		if (i == 40 + (int)(profile % 5) * 7) v += cap / 2;
		if (i == 101 - (int)(profile % 3) * 11) v -= cap / 2;
		if (v > cap) v = cap;
		if (v < -cap) v = -cap;
		h[i] = (int16_t)v;
	}
}

/* Integer-formula 80-sample speech frame fed to the existing encoder.
 * profile changes the deterministic waveform for distinct instances. */
static void cng_speech_frame(unsigned profile, int f, int16_t out[80])
{
	int i;
	for (i = 0; i < 80; ++i) {
		unsigned t = (unsigned)f * 80u + (unsigned)i + profile * 17u;
		unsigned period = 47u + profile * 3u;
		unsigned ph = t % period;
		int half = (int)(period / 2);
		int tri = (ph < half) ? (int)ph * 170 - 1955
		                      : (int)(period - ph) * 170 - 1955;
		int sq = ((t % (23u + profile)) < (11u + profile)) ? 2400 : -2400;
		int buzz = (int)((t * (37u + profile * 5u)) % 211u) - 105;
		int v = tri + sq / 3 + buzz;
		if (v > 3000) v = 3000;
		if (v < -3000) v = -3000;
		out[i] = (int16_t)v;
	}
}

/* Build `n` encoded 10-byte speech packets from the integer formula.
 * Returns 1 if the encoder or a frame length check failed. */
static int cng_build_speech_packets(unsigned profile, int n, uint8_t spkt[][10])
{
	bcg729EncoderChannelContextStruct *en = initBcg729EncoderChannel(0);
	int f;
	if (en == NULL) return 1;
	for (f = 0; f < n; ++f) {
		int16_t sp[80];
		uint8_t len = 0;
		cng_speech_frame(profile, f, sp);
		bcg729Encoder(en, sp, spkt[f], &len);
		if (len != 10) {
			closeBcg729EncoderChannel(en);
			return 1;
		}
	}
	closeBcg729EncoderChannel(en);
	return 0;
}

/* Pack a self-planned 2-byte G.729 SID field plan (spec B4.3 Table B2):
 * byte0 = L0(1) L1(5) L2hi(2); byte1 = L2lo(2) Gain(5). */
static void cng_pack_sid(uint8_t out[2], int L0, int L1, int L2, int gainIndex)
{
	out[0] = (uint8_t)(((L0 & 1) << 7) | ((L1 & 0x1f) << 2) | ((L2 >> 2) & 3));
	out[1] = (uint8_t)(((L2 & 3) << 6) | ((gainIndex & 0x1f) << 1));
}

/* ------------------------------------------------------------------ */
/* Shared production-vs-model state comparison                         */
/* ------------------------------------------------------------------ */

static int cng_compare_state(const char *label, int frame,
                             bcg729DecoderChannelContextStruct *d,
                             const cng_ref_state *m)
{
	int i;
	if (cm_check(d->CNGpseudoRandomSeed == m->seed, label, frame, -1, -1,
	             "CNGpseudoRandomSeed", (long)m->seed, (long)d->CNGpseudoRandomSeed))
		return 1;
	if (cm_check(d->CNGChannelContext->receivedSIDGain == m->receivedSIDGain,
	             label, frame, -1, -1, "receivedSIDGain",
	             (long)m->receivedSIDGain, (long)d->CNGChannelContext->receivedSIDGain))
		return 1;
	if (cm_check(d->CNGChannelContext->smoothedSIDGain == m->smoothedSIDGain,
	             label, frame, -1, -1, "smoothedSIDGain",
	             (long)m->smoothedSIDGain, (long)d->CNGChannelContext->smoothedSIDGain))
		return 1;
	if (cm_check((int)d->previousFrameIsActiveFlag == (int)m->activeFlag,
	             label, frame, -1, -1, "previousFrameIsActiveFlag",
	             (long)m->activeFlag, (long)d->previousFrameIsActiveFlag))
		return 1;
	for (i = 0; i < CNG_REF_L_PAST_EXCITATION; ++i) {
		if (cm_check(d->excitationVector[i] == cng_ref_history(m)[i],
		             label, frame, -1, i, "retainedHistory154",
		             (long)cng_ref_history(m)[i], (long)d->excitationVector[i]))
			return 1;
	}
	for (i = 0; i < CNG_REF_L_FRAME; ++i) {
		if (cm_check(d->excitationVector[CNG_REF_L_PAST_EXCITATION + i] ==
		             cng_ref_frame_excitation(m)[i],
		             label, frame, i / CNG_REF_L_SUBFRAME, i % CNG_REF_L_SUBFRAME,
		             "frameExcitation80",
		             (long)cng_ref_frame_excitation(m)[i],
		             (long)d->excitationVector[CNG_REF_L_PAST_EXCITATION + i]))
			return 1;
	}
	return 0;
}

static int cng_pcm_nonzero(const char *label, int frame, const int16_t pcm[80])
{
	int i, nz = 0;
	for (i = 0; i < 80; ++i) nz += (pcm[i] != 0);
	return cm_check(nz > 0, label, frame, -1, -1, "pcmNonzeroSamples", 1, nz);
}

/* ------------------------------------------------------------------ */
/* excitation group                                                    */
/* ------------------------------------------------------------------ */

#define COV_NEG     (1u << 0)
#define COV_X2      (1u << 1)
#define COV_GF      (1u << 2)
#define COV_FRAC0   (1u << 3)
#define COV_FRACM1  (1u << 4)
#define COV_FRACP1  (1u << 5)
#define COV_DSF     (1u << 6)
#define COV_FIX     (1u << 7)
static unsigned g_exc_cov;

static void cng_cov_note(const cng_ref_frame_info *fi)
{
	int s;
	for (s = 0; s < 2; ++s) {
		const cng_ref_subframe_info *q = &fi->sub[s];
		if (q->deltaNegative) g_exc_cov |= COV_NEG;
		if (q->rootChosen == 1) g_exc_cov |= COV_X2;
		else g_exc_cov |= COV_GF;
		if (q->fracUsed == 0) g_exc_cov |= COV_FRAC0;
		if (q->fracUsed == -1) g_exc_cov |= COV_FRACM1;
		if (q->fracUsed == 1) g_exc_cov |= COV_FRACP1;
		if (q->deltaScaleFactor >= 2) g_exc_cov |= COV_DSF;
		if (q->scaleParityFix) g_exc_cov |= COV_FIX;
	}
}

struct exc_case_desc {
	const char *inst;
	unsigned profile;
	int cap;
	uint16_t seed;
	int gain;
};

static int cng_run_exc_case(const struct exc_case_desc *c)
{
	int16_t prod[CNG_REF_L_PAST_EXCITATION + CNG_REF_L_FRAME];
	int16_t ref[CNG_REF_L_PAST_EXCITATION + CNG_REF_L_FRAME];
	uint16_t prodSeed = c->seed;
	uint16_t refSeed = c->seed;
	cng_ref_frame_info fi;
	int s, i;

	cng_make_history(prod, c->profile, c->cap);
	memcpy(ref, prod, sizeof(prod));
	memset(prod + CNG_REF_L_PAST_EXCITATION, 0, CNG_REF_L_FRAME * sizeof(int16_t));
	memset(ref + CNG_REF_L_PAST_EXCITATION, 0, CNG_REF_L_FRAME * sizeof(int16_t));

	/* Production oracle (the object under protection) and the independent
	 * model run on byte-identical controlled initial state. */
	computeComfortNoiseExcitationVector((word16_t)c->gain, &prodSeed,
	                                    &prod[CNG_REF_L_PAST_EXCITATION]);
	cng_ref_compute_excitation(ref + CNG_REF_L_PAST_EXCITATION, &refSeed,
	                           (int16_t)c->gain, &fi);
	cng_cov_note(&fi);

	for (s = 0; s < 2; ++s) {
		for (i = 0; i < CNG_REF_L_SUBFRAME; ++i) {
			int idx = s * CNG_REF_L_SUBFRAME + i;
			/* The independent model is the expected value; the production
			 * oracle (and any mutated copy under test) is the actual. */
			if (cm_check(ref[CNG_REF_L_PAST_EXCITATION + idx] ==
			             prod[CNG_REF_L_PAST_EXCITATION + idx],
			             c->inst, 0, s, i, "excitation",
			             (long)ref[CNG_REF_L_PAST_EXCITATION + idx],
			             (long)prod[CNG_REF_L_PAST_EXCITATION + idx]))
				return 1;
		}
		TASK_CHECK(fi.sub[s].randCalls == 3 + 40 * 12); /* 483 draws/subframe */
	}
	if (cm_check(prodSeed == refSeed, c->inst, 0, -1, -1, "finalSeed",
	             (long)refSeed, (long)prodSeed))
		return 1;
	TASK_CHECK(fi.seedAfterFrame == refSeed);
	return 0;
}

static int case_exc_e1(void)
{
	/* First registered case: normal discriminant, production selects the
	 * smaller-abs rootMinus (rootChosen=1), fractional phase +1, and the
	 * second subframe takes the negative-discriminant fallback. Its first
	 * pulse at sample 10 is the canary that the root-selection variant
	 * must move. */
	static const struct exc_case_desc c = {"exc-E1", 0, 300, 1, 160};
	return cng_run_exc_case(&c);
}

static int case_exc_e2(void)
{
	/* Minimum Q3 SID gain 2 with seed 11111: BOTH subframes go negative
	 * discriminant; the fallback re-accumulates Ei onto the old cross term
	 * without resetting it (the locked quirk), frac -1 in subframe 0. */
	static const struct exc_case_desc c = {"exc-E2", 0, 300, 11111, 2};
	return cng_run_exc_case(&c);
}

static int case_exc_e3(void)
{
	/* Codebook Q3 gain 3185: positive discriminant both subframes, the
	 * smaller-abs rule keeps rootPlus (rootChosen=0), arithmetic signed
	 * root shift right by 9 with negative-capable Ei scaling. */
	static const struct exc_case_desc c = {"exc-E3", 0, 300, 11111, 3185};
	return cng_run_exc_case(&c);
}

static int case_exc_e4(void)
{
	/* Different profile/seed/gain: subframe 0 fallback with rootMinus and
	 * frac +1, subframe 1 normal keeping rootPlus. */
	static const struct exc_case_desc c = {"exc-E4", 2, 300, 7777, 505};
	return cng_run_exc_case(&c);
}

static int case_exc_e5(void)
{
	/* Deliberately wider deterministic history + large controlled Q3 gain
	 * to reach delta>=2^31: raw scale count 1 is odd, the code adds one
	 * more shift (final deltaScaleFactor=2, parity fix), sqrt/Ei move to
	 * Q(6-... ) and the final signed root shift is 8. Verified bit-exact. */
	static const struct exc_case_desc c = {"exc-E5", 1, 10000, 29190, 20000};
	return cng_run_exc_case(&c);
}

static int case_exc_e6(void)
{
	/* Seed 65535 / Q3 gain 2530: subframe 1 selects rootMinus producing
	 * a negative signed Gf through the same arithmetic shift, plus frac -1
	 * in subframe 0. */
	static const struct exc_case_desc c = {"exc-E6", 4, 300, 65535, 2530};
	return cng_run_exc_case(&c);
}

static int case_exc_coverage(void)
{
	/* The curated cases must collectively have actually walked every
	 * required branch (not merely shared RMS energy). */
	printf("EXC_COVERAGE mask=0x%02x\n", g_exc_cov);
	TASK_CHECK((g_exc_cov & COV_NEG) != 0);
	TASK_CHECK((g_exc_cov & COV_X2) != 0);
	TASK_CHECK((g_exc_cov & COV_GF) != 0);
	TASK_CHECK((g_exc_cov & COV_FRAC0) != 0);
	TASK_CHECK((g_exc_cov & COV_FRACM1) != 0);
	TASK_CHECK((g_exc_cov & COV_FRACP1) != 0);
	TASK_CHECK((g_exc_cov & COV_DSF) != 0);
	TASK_CHECK((g_exc_cov & COV_FIX) != 0);
	return 0;
}

/* ------------------------------------------------------------------ */
/* timeline group                                                     */
/* ------------------------------------------------------------------ */

#define TL_NEV 31
#define TL_NS1 8
#define TL_NRS 6
#define TL_NSP (TL_NS1 + TL_NRS)

enum tl_kind { TL_SPEECH = 0, TL_SID = 1, TL_HOLD = 2, TL_ERASE = 3 };

struct tl_event {
	int kind;
	int gainIdx;   /* SID gain codebook index, -1 otherwise */
	int speechIdx; /* index into the encoded speech packet table */
	int sidId;     /* index into the planned SID byte table */
	int entry;     /* 1 for the first CNG frame of a segment (boundary read) */
};

struct tl_instance {
	bcg729DecoderChannelContextStruct *d;
	bcg729DecoderChannelContextStruct *rp; /* independent prefix replay */
	cng_ref_state m;
	int16_t pcm[TL_NEV][80];
	int16_t rpPcm[TL_NEV][80];
};

static int tl_build_events(struct tl_event ev[TL_NEV], uint8_t sidTab[4][2])
{
	int k = 0, sf = 0, f;
	for (f = 0; f < TL_NS1; ++f)
		ev[k++] = (struct tl_event){TL_SPEECH, -1, sf++, -1, 0};
	/* Segment 1: SID gain index 7 -> SIDGainCodebook[7] = 64 (Q3). */
	cng_pack_sid(sidTab[0], 0, 10, 3, 7);
	ev[k++] = (struct tl_event){TL_SID, 7, -1, 0, 1};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_ERASE, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_ERASE, -1, -1, -1, 0};
	/* Second SID update in segment 1: gain index 16 -> 505. */
	cng_pack_sid(sidTab[1], 0, 20, 11, 16);
	ev[k++] = (struct tl_event){TL_SID, 16, -1, 1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	/* Speech recovery: 6 more encoded integer-formula frames. */
	for (f = 0; f < TL_NRS; ++f)
		ev[k++] = (struct tl_event){TL_SPEECH, -1, sf++, -1, 0};
	/* Segment 2 entry: SID gain index 24 -> 3185, different LSP plan. */
	cng_pack_sid(sidTab[2], 1, 28, 15, 24);
	ev[k++] = (struct tl_event){TL_SID, 24, -1, 2, 1};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_ERASE, -1, -1, -1, 0};
	/* Second SID update in segment 2: gain index 3 -> 13 (smooth down). */
	cng_pack_sid(sidTab[3], 0, 5, 7, 3);
	ev[k++] = (struct tl_event){TL_SID, 3, -1, 3, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	ev[k++] = (struct tl_event){TL_HOLD, -1, -1, -1, 0};
	return k;
}

/* Drive one event on one timeline instance. Returns 1 on first mismatch. */
static int tl_run_event(const char *label, const struct tl_event *e, int k,
                        const uint8_t spkt[][10], const uint8_t sidTab[4][2],
                        struct tl_instance *in)
{
	int cmp;
	if (e->kind == TL_SPEECH) {
		bcg729Decoder(in->d, spkt[e->speechIdx], 10, 0, 0, 0, in->pcm[k]);
		bcg729Decoder(in->rp, spkt[e->speechIdx], 10, 0, 0, 0, in->rpPcm[k]);
		cng_ref_note_speech(&in->m);
		if (cm_check(in->d->CNGpseudoRandomSeed == CNG_REF_SEED_INIT,
		             label, k, -1, -1, "speechCngSeedReset",
		             (long)CNG_REF_SEED_INIT, (long)in->d->CNGpseudoRandomSeed))
			return 1;
		if (cm_check(in->d->previousFrameIsActiveFlag == 1, label, k, -1, -1,
		             "speechActiveFlag", 1, (long)in->d->previousFrameIsActiveFlag))
			return 1;
	} else {
		if (e->entry) {
			/* The ONE allowed boundary read per segment: 154 points from an
			 * independent decoder replaying the identical prefix. */
			cng_ref_inject_history(&in->m, in->rp->excitationVector);
		}
		if (e->kind == TL_SID) {
			const uint8_t *sb = sidTab[e->sidId];
			bcg729Decoder(in->d, sb, 2, 0, 1, 0, in->pcm[k]);
			bcg729Decoder(in->rp, sb, 2, 0, 1, 0, in->rpPcm[k]);
			cng_ref_cng_frame(&in->m, CNG_REF_EVENT_SID, e->gainIdx, NULL);
		} else if (e->kind == TL_HOLD) {
			/* Untransmitted/continuing SID: NULL buffer, length 0, SID flag. */
			bcg729Decoder(in->d, NULL, 0, 0, 1, 0, in->pcm[k]);
			bcg729Decoder(in->rp, NULL, 0, 0, 1, 0, in->rpPcm[k]);
			cng_ref_cng_frame(&in->m, CNG_REF_EVENT_HOLD, -1, NULL);
		} else {
			/* Erasure while inactive: NULL buffer + frameErasureFlag; the
			 * decoder's B.27 management routes it to the CNG path and the
			 * CNG seed continues (no reset). */
			bcg729Decoder(in->d, NULL, 0, 1, 0, 0, in->pcm[k]);
			bcg729Decoder(in->rp, NULL, 0, 1, 0, 0, in->rpPcm[k]);
			cng_ref_cng_frame(&in->m, CNG_REF_EVENT_ERASE, -1, NULL);
		}
		if (cng_compare_state(label, k, in->d, &in->m)) return 1;
		if (cng_pcm_nonzero(label, k, in->pcm[k])) return 1;
		cmp = memcmp(in->pcm[k], in->rpPcm[k], 80 * sizeof(int16_t));
		if (cm_check(cmp == 0, label, k, -1, -1, "prefixReplayPcm", 0, cmp))
			return 1;
	}
	return 0;
}

static int case_timeline(void)
{
	static uint8_t spkt[TL_NSP][10];
	static uint8_t sidTab[4][2];
	static struct tl_event ev[TL_NEV];
	static struct tl_instance A, B;
	int nev, k, i;

	memset(&A, 0, sizeof(A));
	memset(&B, 0, sizeof(B));
	A.d = initBcg729DecoderChannel();
	A.rp = initBcg729DecoderChannel();
	B.d = initBcg729DecoderChannel();
	B.rp = initBcg729DecoderChannel();
	TASK_CHECK(A.d && A.rp && B.d && B.rp);
	cng_ref_state_init(&A.m);
	cng_ref_state_init(&B.m);

	if (cng_build_speech_packets(0, TL_NSP, spkt)) return 1;
	nev = tl_build_events(ev, sidTab);
	TASK_CHECK(nev == TL_NEV);

	/* Interleave the two independent instances event by event; each keeps
	 * its own decoder, replay decoder, model, seed and history. */
	for (k = 0; k < nev; ++k) {
		if (tl_run_event("tl-A", &ev[k], k, spkt, sidTab, &A)) return 1;
		if (tl_run_event("tl-B", &ev[k], k, spkt, sidTab, &B)) return 1;
		for (i = 0; i < 80; ++i) {
			if (cm_check(A.pcm[k][i] == B.pcm[k][i], "tl-AB", k, -1, i,
			             "interleavedInstancePcm",
			             (long)B.pcm[k][i], (long)A.pcm[k][i]))
				return 1;
		}
	}

	/* Pin the self-planned gain updates and the exact two-integer smoothing
	 * trajectory (7/8 old + 1/8 received) across two different-gain SID
	 * updates in each segment. These duplicate the state comparison but
	 * name the planned arithmetic for the report. */
	TASK_CHECK(A.m.receivedSIDGain == 13);   /* last SID index 3 -> table[3] */
	TASK_CHECK(A.m.smoothedSIDGain == 1871); /* 3185 -> 2788 -> 2441 -> 2137 -> 1871 */
	/* The per-frame cng_compare_state() calls above already pinned
	 * receivedSIDGain/smoothedSIDGain/seed/flag at every event (including
	 * k=8 recv=64, k=14 recv=505 sm=119, k=23 recv=3185 direct adopt and
	 * k=27 recv=13 sm=2788). Independently re-derive the exact two-integer
	 * smoothing chain from the field plan to document the arithmetic. */
	{
		int16_t s = 64, r = 64, step;
		/* three holds + two erasures with received 64 leave s at 64 */
		for (i = 0; i < 5; ++i) {
			step = (int16_t)(s - (s >> 3));
			s = (int16_t)(step + (r >> 3));
		}
		TASK_CHECK(s == 64);
		r = 505; /* SID update at k=14, previous flag inactive */
		step = (int16_t)(s - (s >> 3));
		s = (int16_t)(step + (r >> 3));
		TASK_CHECK(s == 119);
		for (i = 0; i < 2; ++i) {
			step = (int16_t)(s - (s >> 3));
			s = (int16_t)(step + (r >> 3));
		}
		TASK_CHECK(s == 210); /* after k=16 */
		/* speech recovery resets the active branch; segment 2 entry adopts
		 * received 3185 directly. */
		s = 3185; r = 3185;
		for (i = 0; i < 3; ++i) { /* two holds + one erasure */
			step = (int16_t)(s - (s >> 3));
			s = (int16_t)(step + (r >> 3));
		}
		TASK_CHECK(s == 3185);
		r = 13; /* SID at k=27 */
		step = (int16_t)(s - (s >> 3));
		s = (int16_t)(step + (r >> 3));
		TASK_CHECK(s == 2788);
		for (i = 0; i < 3; ++i) { /* three final holds */
			step = (int16_t)(s - (s >> 3));
			s = (int16_t)(step + (r >> 3));
		}
		TASK_CHECK(s == 1871);
	}

	closeBcg729DecoderChannel(A.d);
	closeBcg729DecoderChannel(A.rp);
	closeBcg729DecoderChannel(B.d);
	closeBcg729DecoderChannel(B.rp);
	return 0;
}

/* ------------------------------------------------------------------ */
/* isolation group                                                    */
/* ------------------------------------------------------------------ */

#define ISO_MAX_EV 64
#define ISO_MAX_SP 32

struct iso_event {
	int kind;   /* 0 speech, 1 SID, 2 hold, 3 erase */
	int gainIdx;
	int speechIdx;
	int sidId;
	int entry;
};

struct iso_instance {
	bcg729DecoderChannelContextStruct *d;
	bcg729DecoderChannelContextStruct *rp;
	cng_ref_state m;
	int16_t pcm[ISO_MAX_EV][80];
	int16_t rpPcm[ISO_MAX_EV][80];
	int16_t injectHist[2][CNG_REF_L_PAST_EXCITATION];
	int injectCount;
	int16_t snapHist[CNG_REF_L_PAST_EXCITATION];
	int snapEvent;
};

static int iso_run(const char *label, const struct iso_event *ev, int nev,
                   const uint8_t spkt[][10], const uint8_t sidTab[][2],
                   struct iso_instance *in)
{
	int k;
	in->d = initBcg729DecoderChannel();
	in->rp = initBcg729DecoderChannel();
	cng_ref_state_init(&in->m);
	in->injectCount = 0;
	/* in->snapEvent is caller-controlled (struct is memset to 0 first;
	 * -1 would disable the snapshot, but callers set their own index). */
	TASK_CHECK(in->d && in->rp);
	for (k = 0; k < nev; ++k) {
		const struct iso_event *e = &ev[k];
		if (e->kind == 0) {
			bcg729Decoder(in->d, spkt[e->speechIdx], 10, 0, 0, 0, in->pcm[k]);
			bcg729Decoder(in->rp, spkt[e->speechIdx], 10, 0, 0, 0, in->rpPcm[k]);
			cng_ref_note_speech(&in->m);
			if (cm_check(in->d->CNGpseudoRandomSeed == CNG_REF_SEED_INIT,
			             label, k, -1, -1, "speechCngSeedReset",
			             (long)CNG_REF_SEED_INIT, (long)in->d->CNGpseudoRandomSeed))
				return 1;
		} else {
			if (e->entry && in->injectCount < 2) {
				memcpy(in->injectHist[in->injectCount],
				       in->rp->excitationVector,
				       CNG_REF_L_PAST_EXCITATION * sizeof(int16_t));
				++in->injectCount;
				cng_ref_inject_history(&in->m, in->rp->excitationVector);
			}
			if (e->kind == 1) {
				bcg729Decoder(in->d, sidTab[e->sidId], 2, 0, 1, 0, in->pcm[k]);
				bcg729Decoder(in->rp, sidTab[e->sidId], 2, 0, 1, 0, in->rpPcm[k]);
				cng_ref_cng_frame(&in->m, CNG_REF_EVENT_SID, e->gainIdx, NULL);
			} else if (e->kind == 2) {
				bcg729Decoder(in->d, NULL, 0, 0, 1, 0, in->pcm[k]);
				bcg729Decoder(in->rp, NULL, 0, 0, 1, 0, in->rpPcm[k]);
				cng_ref_cng_frame(&in->m, CNG_REF_EVENT_HOLD, -1, NULL);
			} else {
				bcg729Decoder(in->d, NULL, 0, 1, 0, 0, in->pcm[k]);
				bcg729Decoder(in->rp, NULL, 0, 1, 0, 0, in->rpPcm[k]);
				cng_ref_cng_frame(&in->m, CNG_REF_EVENT_ERASE, -1, NULL);
			}
			if (cng_compare_state(label, k, in->d, &in->m)) return 1;
			if (cng_pcm_nonzero(label, k, in->pcm[k])) return 1;
		}
		if (k == in->snapEvent)
			memcpy(in->snapHist, in->d->excitationVector,
			       CNG_REF_L_PAST_EXCITATION * sizeof(int16_t));
	}
	return 0;
}

static int iso_count_history_diff(const int16_t a[CNG_REF_L_PAST_EXCITATION],
                                  const int16_t b[CNG_REF_L_PAST_EXCITATION])
{
	int i, n = 0;
	for (i = 0; i < CNG_REF_L_PAST_EXCITATION; ++i) n += (a[i] != b[i]);
	return n;
}

static int case_iso_distinct(void)
{
	/* Two different input instances: different speech formula profile,
	 * different SID gain plans. Each must match its own model and keep
	 * ownership of a distinct 154-point history. */
	static uint8_t spkt1[6][10], spkt2[6][10];
	static uint8_t sid1[2][2], sid2[2][2];
	static struct iso_event ev1[13], ev2[13];
	static struct iso_instance i1, i2;
	int k, d;

	if (cng_build_speech_packets(0, 6, spkt1)) return 1;
	if (cng_build_speech_packets(1, 6, spkt2)) return 1;
	cng_pack_sid(sid1[0], 0, 10, 3, 7);   /* gain 64  */
	cng_pack_sid(sid1[1], 0, 20, 11, 16); /* gain 505 */
	cng_pack_sid(sid2[0], 1, 28, 15, 24); /* gain 3185 */
	cng_pack_sid(sid2[1], 0, 5, 7, 3);    /* gain 13  */

	k = 0;
	for (int f = 0; f < 6; ++f) ev1[k++] = (struct iso_event){0, -1, f, -1, 0};
	ev1[k++] = (struct iso_event){1, 7, -1, 0, 1};
	ev1[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev1[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev1[k++] = (struct iso_event){3, -1, -1, -1, 0};
	ev1[k++] = (struct iso_event){1, 16, -1, 1, 0};
	ev1[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev1[k++] = (struct iso_event){2, -1, -1, -1, 0};
	TASK_CHECK(k == 13);

	k = 0;
	for (int f = 0; f < 6; ++f) ev2[k++] = (struct iso_event){0, -1, f, -1, 0};
	ev2[k++] = (struct iso_event){1, 24, -1, 0, 1};
	ev2[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev2[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev2[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev2[k++] = (struct iso_event){3, -1, -1, -1, 0};
	ev2[k++] = (struct iso_event){1, 3, -1, 1, 0};
	ev2[k++] = (struct iso_event){2, -1, -1, -1, 0};
	TASK_CHECK(k == 13);

	memset(&i1, 0, sizeof(i1));
	memset(&i2, 0, sizeof(i2));
	if (iso_run("iso-D1", ev1, 13, spkt1, sid1, &i1)) return 1;
	if (iso_run("iso-D2", ev2, 13, spkt2, sid2, &i2)) return 1;

	d = iso_count_history_diff(i1.d->excitationVector, i2.d->excitationVector);
	if (cm_check(d > 20, "iso-distinct", -1, -1, -1, "distinctHistoryOwnership",
	             20, d))
		return 1;
	TASK_CHECK(i1.d != i2.d && i1.rp != i2.rp);

	closeBcg729DecoderChannel(i1.d);
	closeBcg729DecoderChannel(i1.rp);
	closeBcg729DecoderChannel(i2.d);
	closeBcg729DecoderChannel(i2.rp);
	return 0;
}

static int case_iso_recreate(void)
{
	/* Destroy a decoder and recreate it; replaying the identical prefix
	 * material must reproduce the retained history, seed, gains and PCM
	 * (no mutable global CNG state leaks across channels). */
	static uint8_t spkt[6][10];
	static uint8_t sid[2][2];
	static struct iso_event ev[13];
	static struct iso_instance r1, r2;
	int k, i;
	int16_t hist1[CNG_REF_L_PAST_EXCITATION];
	uint16_t seed1;
	int16_t recv1, sm1;

	if (cng_build_speech_packets(0, 6, spkt)) return 1;
	cng_pack_sid(sid[0], 0, 10, 3, 7);
	cng_pack_sid(sid[1], 0, 20, 11, 16);
	k = 0;
	for (int f = 0; f < 6; ++f) ev[k++] = (struct iso_event){0, -1, f, -1, 0};
	ev[k++] = (struct iso_event){1, 7, -1, 0, 1};
	ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev[k++] = (struct iso_event){3, -1, -1, -1, 0};
	ev[k++] = (struct iso_event){1, 16, -1, 1, 0};
	ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	TASK_CHECK(k == 13);

	memset(&r1, 0, sizeof(r1));
	if (iso_run("iso-r1", ev, 13, spkt, sid, &r1)) return 1;
	memcpy(hist1, r1.d->excitationVector, sizeof(hist1));
	seed1 = r1.d->CNGpseudoRandomSeed;
	recv1 = r1.d->CNGChannelContext->receivedSIDGain;
	sm1 = r1.d->CNGChannelContext->smoothedSIDGain;
	for (k = 0; k < 13; ++k)
		for (i = 0; i < 80; ++i)
			if (cm_check(r1.pcm[k][i] == r1.rpPcm[k][i], "iso-recreate-src", k,
			             -1, i, "sourceReplayPcm",
			             (long)r1.rpPcm[k][i], (long)r1.pcm[k][i]))
				return 1;
	closeBcg729DecoderChannel(r1.d);
	closeBcg729DecoderChannel(r1.rp);

	memset(&r2, 0, sizeof(r2));
	if (iso_run("iso-r2", ev, 13, spkt, sid, &r2)) return 1;
	for (i = 0; i < CNG_REF_L_PAST_EXCITATION; ++i) {
		if (cm_check(hist1[i] == r2.d->excitationVector[i], "iso-recreate", -1, -1, i,
		             "recreatedHistory154", (long)hist1[i],
		             (long)r2.d->excitationVector[i]))
			return 1;
	}
	if (cm_check(seed1 == r2.d->CNGpseudoRandomSeed, "iso-recreate", -1, -1, -1,
	             "recreatedSeed", (long)seed1, (long)r2.d->CNGpseudoRandomSeed))
		return 1;
	if (cm_check(recv1 == r2.d->CNGChannelContext->receivedSIDGain, "iso-recreate",
	             -1, -1, -1, "recreatedReceivedGain", (long)recv1,
	             (long)r2.d->CNGChannelContext->receivedSIDGain))
		return 1;
	if (cm_check(sm1 == r2.d->CNGChannelContext->smoothedSIDGain, "iso-recreate",
	             -1, -1, -1, "recreatedSmoothedGain", (long)sm1,
	             (long)r2.d->CNGChannelContext->smoothedSIDGain))
		return 1;
	for (k = 0; k < 13; ++k)
		for (i = 0; i < 80; ++i)
			if (cm_check(r1.pcm[k][i] == r2.pcm[k][i], "iso-recreate", k, -1, i,
			             "recreatedPcm", (long)r1.pcm[k][i], (long)r2.pcm[k][i]))
				return 1;

	closeBcg729DecoderChannel(r2.d);
	closeBcg729DecoderChannel(r2.rp);
	return 0;
}

static int case_iso_long_silence(void)
{
	/* Long run of SID-continuation hold frames (24) with the CNG seed
	 * advancing continuously, then 6 speech frames and a fresh SID segment.
	 * The second boundary injection must carry the post-speech prefix
	 * history, which must differ from the history retained at the end of
	 * the long silence (history attribution across re-entry). */
	static uint8_t spkt[12][10];
	static uint8_t sid[2][2];
	static struct iso_event ev[42];
	static struct iso_instance ls;
	int k = 0, d;

	if (cng_build_speech_packets(0, 12, spkt)) return 1;
	cng_pack_sid(sid[0], 0, 10, 3, 7);   /* gain 64  */
	cng_pack_sid(sid[1], 0, 20, 11, 16); /* gain 505 */

	for (int f = 0; f < 6; ++f) ev[k++] = (struct iso_event){0, -1, f, -1, 0};
	ev[k++] = (struct iso_event){1, 7, -1, 0, 1}; /* k=6 segment 1 entry */
	for (int h = 0; h < 24; ++h) ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	/* 24 holds occupy k=7..30; k=30 is the last long-silence frame. */
	for (int f = 6; f < 12; ++f) ev[k++] = (struct iso_event){0, -1, f, -1, 0};
	ev[k++] = (struct iso_event){1, 16, -1, 1, 1}; /* k=37 segment 2 entry */
	for (int h = 0; h < 4; ++h) ev[k++] = (struct iso_event){2, -1, -1, -1, 0};
	TASK_CHECK(k == 42);

	memset(&ls, 0, sizeof(ls));
	ls.snapEvent = 30; /* snapshot retained history right after the long silence */
	if (iso_run("iso-long", ev, 42, spkt, sid, &ls)) return 1;

	TASK_CHECK(ls.injectCount == 2);
	d = iso_count_history_diff(ls.snapHist, ls.injectHist[1]);
	if (cm_check(d > 40, "iso-long", 37, -1, -1, "reentryHistoryAttribution",
	             40, d))
		return 1;
	/* Segment 2 has 5 CNG frames (entry + 4 holds) starting from seed
	 * 11111 after the speech frames: 5*966 LCG steps -> seed 33729; the
	 * received gain 505 is adopted directly at entry and stays smoothed. */
	TASK_CHECK(ls.m.seed == 33729);
	TASK_CHECK(ls.m.receivedSIDGain == 505);
	TASK_CHECK(ls.m.smoothedSIDGain == 505);
	printf("ISO_LONG historyDiffAtReentry=%d finalSeed=%u smoothed=%d\n",
	       d, ls.m.seed, ls.m.smoothedSIDGain);

	closeBcg729DecoderChannel(ls.d);
	closeBcg729DecoderChannel(ls.rp);
	return 0;
}

/* ------------------------------------------------------------------ */
/* task driver registration (no main in this translation unit)         */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{"excitation", "exc_e1_root_x2_frac_plus",          case_exc_e1},
	{"excitation", "exc_e2_neg_fallback_reaccum",       case_exc_e2},
	{"excitation", "exc_e3_root_keep_signed_shift",     case_exc_e3},
	{"excitation", "exc_e4_mixed_seed_gain",            case_exc_e4},
	{"excitation", "exc_e5_discriminant_even_scale",    case_exc_e5},
	{"excitation", "exc_e6_alt_seed_signed_root",       case_exc_e6},
	{"excitation", "exc_branch_coverage",                case_exc_coverage},
	{"timeline",   "timeline_full_script_interleaved",  case_timeline},
	{"isolation",  "iso_distinct_instances_ownership", case_iso_distinct},
	{"isolation",  "iso_destroy_recreate_determinism",  case_iso_recreate},
	{"isolation",  "iso_long_silence_reentry_history",  case_iso_long_silence},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
