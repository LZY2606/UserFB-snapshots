/*
 * tests/vad_contract.c
 *
 * Contract tests binding the independent integer reference model
 * (tests/vad_reference.c) to the production AMR-WB transmit path.
 *
 * Groups:
 *   Bands      - filter-bank branch memories, band levels and the
 *                cross-frame tail energy, driven with controlled
 *                256-sample internal frames through wb_vad.
 *   Adaptation - background noise update, stationarity, tone hold,
 *                speech level, burst/hangover, through wb_vad.
 *   Dtx        - MRDTX decisions and SID scheduling through
 *                E_IF_encode with real 320-sample frames, checked
 *                against the RFC3267 output.
 *
 * Production observations arrive through the task_support/vad_trace.h
 * callbacks (compiled under TASK_VAD_TEST). Every observation is
 * compared item by item with the model; the first difference is
 * reported with instance, frame, stage and band.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "task_support/check.h"
#include "task_support/model_api.h"
#include "task_support/vad_trace.h"
#include "tests/vad_reference.h"
#include "enc_if.h"
#include "cnst.h"                        /* MRDTX, M */
#include "dtx.h"                         /* TX_*, DTX_HANG_CONST */

/*------------------------------------------------------------------*
 * Observation routing: one model instance per production VadVars.  *
 *------------------------------------------------------------------*/

#define MAX_SLOTS 16

struct slot {
	const VadVars *id;
	task_vad_model *model;
	unsigned frame;                        /* VAD steps observed   */
	Word16 prev_bckr[COMPLEN];
	int have_prev;
};

static struct slot slots[MAX_SLOTS];
static unsigned slots_used;

/* first-difference report, sticky per test case */
static int mismatch;
static void report(int inst, unsigned frame, const char *stage,
		const char *field, int band, long model, long prod)
{
	if (!mismatch)
		fprintf(stderr, "CONTENT_MISMATCH inst=%d frame=%u stage=%s field=%s band=%d model=%ld prod=%ld\n",
				inst, frame, stage, field, band, model, prod);
	mismatch = 1;
}

/* observation and coverage counters, reset per test case */
static unsigned obs_step, obs_tone, obs_tx, obs_pack;
static unsigned cov_tone_hold, cov_noise_up, cov_noise_down;
static unsigned cov_hang, cov_dtx_partial;
static unsigned cov_stat_zero, cov_stat_full, cov_sp_level;
static unsigned cov_mrdtx, cov_sid_first, cov_sid_update, cov_no_data, cov_tx_speech;
static unsigned cov_band[COMPLEN], cov_sub[COMPLEN];
static unsigned cov_f5[F_5TH_CNT], cov_f3[F_3TH_CNT];

/* last production observation of the current encode call */
static Word16 g_last_requested, g_last_used, g_last_ft;

static void case_begin(void)
{
	mismatch = 0;
	obs_step = obs_tone = obs_tx = obs_pack = 0;
	cov_tone_hold = cov_noise_up = cov_noise_down = 0;
	cov_hang = cov_dtx_partial = 0;
	cov_stat_zero = cov_stat_full = cov_sp_level = 0;
	cov_mrdtx = cov_sid_first = cov_sid_update = cov_no_data = cov_tx_speech = 0;
	memset(cov_band, 0, sizeof(cov_band));
	memset(cov_sub, 0, sizeof(cov_sub));
	memset(cov_f5, 0, sizeof(cov_f5));
	memset(cov_f3, 0, sizeof(cov_f3));
	g_last_requested = g_last_used = g_last_ft = -1;
}

static struct slot *slot_of(const VadVars *id, int *inst)
{
	int i;
	for (i = 0; i < MAX_SLOTS; i++)
		if (slots[i].id == id)
		{
			*inst = i;
			return &slots[i];
		}
	return NULL;
}

/*------------------------------------------------------------------*
 * Production observation points (task_support/vad_trace.h).        *
 *------------------------------------------------------------------*/

void task_vad_trace_reset(const VadVars *identity)
{
	int i, inst = -1;
	struct slot *s = slot_of(identity, &inst);
	if (s == NULL)
	{
		for (i = 0; i < MAX_SLOTS; i++)
			if (slots[i].id == NULL)
			{
				inst = i;
				s = &slots[i];
				s->id = identity;
				s->model = NULL;
				slots_used++;
				break;
			}
	}
	if (s == NULL)
	{
		report(-1, 0, "reset", "slot", -1, 0, 1);
		return;
	}
	if (s->model == NULL)
		s->model = task_vad_model_create();
	if (s->model == NULL)
	{
		report(inst, 0, "reset", "model", -1, 0, 1);
		return;
	}
	task_vad_model_reset(s->model);
	s->frame = 0;
	s->have_prev = 0;
}

void task_vad_trace_tone(const VadVars *identity, Word16 gain)
{
	int inst;
	struct slot *s = slot_of(identity, &inst);
	if (s == NULL || s->model == NULL)
	{
		report(-1, 0, "tone", "identity", -1, 0, 1);
		return;
	}
	task_vad_model_tone(s->model, gain);
	obs_tone++;
}

void task_vad_trace_step(const VadVars *identity, const Word16 input[256],
		const Word16 level[COMPLEN], Word32 power, Word16 decision)
{
	int inst, i, j;
	struct slot *s = slot_of(identity, &inst);
	struct task_vad_result r;
	unsigned up = 0, down = 0;
	if (s == NULL || s->model == NULL)
	{
		report(-1, 0, "step", "identity", -1, 0, 1);
		return;
	}
	if (task_vad_model_step(s->model, input, &r) != 0)
	{
		report(inst, s->frame, "step", "return", -1, 1, 0);
		return;
	}
	if (r.power != power)
		report(inst, s->frame, "step", "power", -1, (long) r.power, (long) power);
	if (r.decision != decision)
		report(inst, s->frame, "step", "decision", -1, r.decision, decision);
	for (i = 0; i < COMPLEN; i++)
	{
		if (r.level[i] != level[i])
			report(inst, s->frame, "step", "level", i, r.level[i], level[i]);
		if (r.state.bckr_est[i] != identity->bckr_est[i])
			report(inst, s->frame, "step", "bckr_est", i,
					r.state.bckr_est[i], identity->bckr_est[i]);
		if (r.state.ave_level[i] != identity->ave_level[i])
			report(inst, s->frame, "step", "ave_level", i,
					r.state.ave_level[i], identity->ave_level[i]);
		if (r.state.old_level[i] != identity->old_level[i])
			report(inst, s->frame, "step", "old_level", i,
					r.state.old_level[i], identity->old_level[i]);
		if (r.state.sub_level[i] != identity->sub_level[i])
			report(inst, s->frame, "step", "sub_level", i,
					r.state.sub_level[i], identity->sub_level[i]);
	}
	for (i = 0; i < F_5TH_CNT; i++)
		for (j = 0; j < 2; j++)
			if (r.state.a_data5[i][j] != identity->a_data5[i][j])
				report(inst, s->frame, "step", "a_data5", i * 2 + j,
						r.state.a_data5[i][j], identity->a_data5[i][j]);
	for (i = 0; i < F_3TH_CNT; i++)
		if (r.state.a_data3[i] != identity->a_data3[i])
			report(inst, s->frame, "step", "a_data3", i,
					r.state.a_data3[i], identity->a_data3[i]);
	if (r.state.burst_count != identity->burst_count)
		report(inst, s->frame, "step", "burst_count", -1,
				r.state.burst_count, identity->burst_count);
	if (r.state.hang_count != identity->hang_count)
		report(inst, s->frame, "step", "hang_count", -1,
				r.state.hang_count, identity->hang_count);
	if (r.state.stat_count != identity->stat_count)
		report(inst, s->frame, "step", "stat_count", -1,
				r.state.stat_count, identity->stat_count);
	if (r.state.vadreg != identity->vadreg)
		report(inst, s->frame, "step", "vadreg", -1,
				r.state.vadreg, identity->vadreg);
	if (r.state.tone_flag != identity->tone_flag)
		report(inst, s->frame, "step", "tone_flag", -1,
				r.state.tone_flag, identity->tone_flag);
	if (r.state.sp_est_cnt != identity->sp_est_cnt)
		report(inst, s->frame, "step", "sp_est_cnt", -1,
				r.state.sp_est_cnt, identity->sp_est_cnt);
	if (r.state.sp_max != identity->sp_max)
		report(inst, s->frame, "step", "sp_max", -1,
				r.state.sp_max, identity->sp_max);
	if (r.state.sp_max_cnt != identity->sp_max_cnt)
		report(inst, s->frame, "step", "sp_max_cnt", -1,
				r.state.sp_max_cnt, identity->sp_max_cnt);
	if (r.state.speech_level != identity->speech_level)
		report(inst, s->frame, "step", "speech_level", -1,
				r.state.speech_level, identity->speech_level);
	if (r.state.prev_pow_sum != identity->prev_pow_sum)
		report(inst, s->frame, "step", "prev_pow_sum", -1,
				(long) r.state.prev_pow_sum, (long) identity->prev_pow_sum);

	/* coverage: the compared branches must really have been taken */
	if ((identity->tone_flag & 0x7c00) == 0x7c00)
		cov_tone_hold++;
	if (decision == 1 && !(identity->vadreg & 0x4000) && identity->hang_count > 0)
		cov_hang++;
	if (identity->stat_count == 0)
		cov_stat_zero++;
	if (identity->stat_count == STAT_COUNT)
		cov_stat_full++;
	if (identity->speech_level != SPEECH_LEVEL_INIT)
		cov_sp_level++;
	for (i = 0; i < COMPLEN; i++)
	{
		if (level[i] != 0)
			cov_band[i]++;
		if (identity->sub_level[i] != 0)
			cov_sub[i]++;
		if (s->have_prev)
		{
			if (identity->bckr_est[i] > s->prev_bckr[i])
				up = 1;
			if (identity->bckr_est[i] < s->prev_bckr[i])
				down = 1;
		}
		s->prev_bckr[i] = identity->bckr_est[i];
	}
	s->have_prev = 1;
	cov_noise_up += up;
	cov_noise_down += down;
	for (i = 0; i < F_5TH_CNT; i++)
		if (identity->a_data5[i][0] != 0 || identity->a_data5[i][1] != 0)
			cov_f5[i]++;
	for (i = 0; i < F_3TH_CNT; i++)
		if (identity->a_data3[i] != 0)
			cov_f3[i]++;

	s->frame++;
	obs_step++;
}

void task_vad_trace_tx(const VadVars *identity, Word16 allow_dtx,
		Word16 requested, Word16 used, Word16 hang, Word16 elapsed)
{
	int inst;
	struct slot *s = slot_of(identity, &inst);
	struct task_tx_result r;
	if (s == NULL || s->model == NULL)
	{
		report(-1, 0, "tx", "identity", -1, 0, 1);
		return;
	}
	if (task_vad_model_tx(s->model, allow_dtx, requested, &r) != 0)
	{
		report(inst, s->frame, "tx", "return", -1, 1, 0);
		return;
	}
	if (r.used_mode != used)
		report(inst, s->frame, "tx", "MRDTX", -1, r.used_mode, used);
	if (r.hang != hang)
		report(inst, s->frame, "tx", "hangover", -1, r.hang, hang);
	if (r.elapsed != elapsed)
		report(inst, s->frame, "tx", "elapsed", -1, r.elapsed, elapsed);
	if (used == MRDTX)
		cov_mrdtx++;
	if (hang > 0 && hang < DTX_HANG_CONST)
		cov_dtx_partial++;
	g_last_requested = requested;
	g_last_used = used;
	obs_tx++;
}

void task_vad_trace_pack(const VadVars *identity, Word16 requested,
		Word16 used, Word16 frame_type, Word16 counter, Word16 debt)
{
	int inst;
	struct slot *s = slot_of(identity, &inst);
	struct task_pack_result r;
	if (s == NULL || s->model == NULL)
	{
		report(-1, 0, "pack", "identity", -1, 0, 1);
		return;
	}
	if (task_vad_model_pack(s->model, used, &r) != 0)
	{
		report(inst, s->frame, "pack", "return", -1, 1, 0);
		return;
	}
	if (r.frame_type != frame_type)
		report(inst, s->frame, "pack", "SID schedule", -1, r.frame_type, frame_type);
	if (r.counter != counter)
		report(inst, s->frame, "pack", "SID counter", -1, r.counter, counter);
	if (r.debt != debt)
		report(inst, s->frame, "pack", "SID debt", -1, r.debt, debt);
	if (requested != g_last_requested || used != g_last_used)
		report(inst, s->frame, "pack", "coding mode", -1,
				g_last_requested * 16 + g_last_used, requested * 16 + used);
	if (frame_type == TX_SPEECH)
		cov_tx_speech++;
	if (frame_type == TX_SID_FIRST)
		cov_sid_first++;
	if (frame_type == TX_SID_UPDATE)
		cov_sid_update++;
	if (frame_type == TX_NO_DATA)
		cov_no_data++;
	g_last_ft = frame_type;
	obs_pack++;
}

/*------------------------------------------------------------------*
 * Deterministic integer input generators.                          *
 *------------------------------------------------------------------*/

static uint32_t lcg(uint32_t *s)
{
	*s = *s * 1664525u + 1013904223u;
	return *s >> 8;
}

/* sparse positive/negative impulses, some near the frame tail */
static void gen256_impulse(Word16 *b, int frame)
{
	uint32_t s = 0x01234567u + (uint32_t) frame * 7919u;
	int i, k;
	for (i = 0; i < 256; i++)
		b[i] = 0;
	for (k = 0; k < 6; k++)
	{
		unsigned pos = lcg(&s) & 255;
		int amp = 6000 + (int) (lcg(&s) % 24000u);
		b[pos] = (Word16) ((k & 1) ? -amp : amp);
	}
	if ((frame & 3) == 0)
		b[255] = (Word16) ((frame & 4) ? -30000 : 30000);
}

/* low-amplitude aperiodic noise */
static void gen256_noise(Word16 *b, int frame, int amp)
{
	uint32_t s = 0x0abcdef1u + (uint32_t) frame * 104729u + (uint32_t) amp;
	int i;
	for (i = 0; i < 256; i++)
		b[i] = (Word16) ((int) (lcg(&s) % (uint32_t) (2 * amp + 1)) - amp);
}

/* periodic square wave */
static void gen256_tone(Word16 *b, int frame, int period, int amp)
{
	long ph0 = (long) frame * 256;
	int i;
	for (i = 0; i < 256; i++)
		b[i] = (Word16) (((ph0 + i) % period) < period / 2 ? amp : -amp);
}

/* speech-like burst: periodic component plus noise */
static void gen256_burst(Word16 *b, int frame, int amp)
{
	uint32_t s = 0x55aa33ccu + (uint32_t) frame * 31337u;
	int i;
	for (i = 0; i < 256; i++)
	{
		int n = (int) (lcg(&s) % (uint32_t) (2 * amp / 3 + 1)) - amp / 3;
		long ph = ((long) frame * 256 + i) % 32;
		b[i] = (Word16) (n + (ph < 16 ? amp / 2 : -amp / 2));
	}
}

static void gen320_silence(Word16 *b)
{
	int i;
	for (i = 0; i < 320; i++)
		b[i] = 0;
}

static void gen320_noise(Word16 *b, int frame, int amp)
{
	uint32_t s = 0x71ac35b9u + (uint32_t) frame * 5023u + (uint32_t) amp;
	int i;
	for (i = 0; i < 320; i++)
		b[i] = (Word16) ((int) (lcg(&s) % (uint32_t) (2 * amp + 1)) - amp);
}

static void gen320_burst(Word16 *b, int frame, int amp)
{
	uint32_t s = 0x2c1155eeu + (uint32_t) frame * 17129u;
	int i;
	for (i = 0; i < 320; i++)
	{
		int n = (int) (lcg(&s) % (uint32_t) (2 * amp / 3 + 1)) - amp / 3;
		long ph = ((long) frame * 320 + i) % 40;
		b[i] = (Word16) (n + (ph < 20 ? amp / 2 : -amp / 2));
	}
}

/*------------------------------------------------------------------*
 * RFC3267 output check against the model-derived frame class.      *
 *------------------------------------------------------------------*/

static int check_packed(int mode, int n, const unsigned char *data)
{
	int ft = (data[0] >> 3) & 15;
	if (g_last_ft == TX_SPEECH)
	{
		TASK_CHECK(g_last_used == mode);
		TASK_CHECK(ft == mode);
	} else if (g_last_ft == TX_NO_DATA)
	{
		TASK_CHECK(ft == 15);
		TASK_CHECK(n == 1);
	} else
	{
		TASK_CHECK(g_last_ft == TX_SID_FIRST || g_last_ft == TX_SID_UPDATE);
		TASK_CHECK(ft == 9);
		TASK_CHECK(n == 6);
		TASK_CHECK(((data[5] >> 4) & 1) == (g_last_ft == TX_SID_UPDATE));
		TASK_CHECK((data[5] & 15) == mode);
	}
	return 0;
}

/*------------------------------------------------------------------*
 * Group Bands: filter branch memories, band levels, tail energy.   *
 *------------------------------------------------------------------*/

static int case_bands_impulse_memory(void)
{
	VadVars v;
	Word16 buf[256];
	int f, i;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	for (f = 0; f < 48; f++)
	{
		gen256_impulse(buf, f);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, (f & 1) ? (Word16) 30000 : (Word16) 1000);
	}
	TASK_CHECK(obs_step == 48);
	TASK_CHECK(obs_tone == 48);
	for (i = 0; i < F_5TH_CNT; i++)
		TASK_CHECK(cov_f5[i] > 0);
	for (i = 0; i < F_3TH_CNT; i++)
		TASK_CHECK(cov_f3[i] > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_bands_tone_sweep(void)
{
	static const int periods[] = {4, 8, 16, 32, 64};
	VadVars v;
	Word16 buf[256];
	int f, i;
	unsigned p;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	/* broadband start: every band carries energy */
	for (f = 0; f < 8; f++)
	{
		gen256_impulse(buf, 100 + f);
		wb_vad(&v, buf);
	}
	for (p = 0; p < sizeof(periods) / sizeof(periods[0]); p++)
		for (f = 0; f < 24; f++)
		{
			gen256_tone(buf, f, periods[p], 6000);
			wb_vad(&v, buf);
		}
	for (f = 0; f < 16; f++)
	{
		memset(buf, 0, sizeof(buf));
		wb_vad(&v, buf);
	}
	TASK_CHECK(obs_step == 8 + 5 * 24 + 16);
	for (i = 0; i < COMPLEN; i++)
		TASK_CHECK(cov_band[i] > 0);
	for (i = 0; i < COMPLEN; i++)
		TASK_CHECK(cov_sub[i] > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_bands_frame_tail(void)
{
	VadVars v;
	Word16 buf[256];
	int f;
	unsigned sub_any = 0;
	int i;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	for (f = 0; f < 40; f++)
	{
		memset(buf, 0, sizeof(buf));
		if ((f % 4) == 0)
		{
			/* energy concentrated at the frame tail: it must be
			 * attributed to the next frame through sub_level */
			buf[250 + (f % 6)] = (Word16) ((f & 8) ? -20000 : 20000);
			buf[255] = (Word16) ((f & 8) ? 15000 : -15000);
		}
		wb_vad(&v, buf);
	}
	for (i = 0; i < COMPLEN; i++)
		sub_any += cov_sub[i];
	TASK_CHECK(obs_step == 40);
	TASK_CHECK(sub_any > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

/*------------------------------------------------------------------*
 * Group Adaptation: noise estimate, stationarity, tone, speech.    *
 *------------------------------------------------------------------*/

static int case_adapt_noise_up_down(void)
{
	VadVars v;
	Word16 buf[256];
	int f;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	for (f = 0; f < 24; f++)                 /* silence: downward */
	{
		memset(buf, 0, sizeof(buf));
		wb_vad(&v, buf);
	}
	for (f = 0; f < 48; f++)                 /* low noise */
	{
		gen256_noise(buf, f, 60);
		wb_vad(&v, buf);
	}
	for (f = 0; f < 48; f++)                 /* louder noise: upward */
	{
		gen256_noise(buf, 200 + f, 900);
		wb_vad(&v, buf);
	}
	for (f = 0; f < 48; f++)                 /* quieter again: downward */
	{
		gen256_noise(buf, 400 + f, 120);
		wb_vad(&v, buf);
	}
	for (f = 0; f < 24; f++)
	{
		memset(buf, 0, sizeof(buf));
		wb_vad(&v, buf);
	}
	TASK_CHECK(obs_step == 192);
	TASK_CHECK(cov_noise_up > 0);
	TASK_CHECK(cov_noise_down > 0);
	TASK_CHECK(cov_stat_full > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_adapt_tone_stationarity(void)
{
	VadVars v;
	Word16 buf[256];
	int f;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	/* periodic tone with high pitch-gain feedback: tone hold */
	for (f = 0; f < 60; f++)
	{
		gen256_tone(buf, f, 16, 5000);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, 25000);
		wb_vad_tone_detection(&v, 25000);
	}
	TASK_CHECK(cov_tone_hold > 0);
	/* stationary noise: stat_count runs down to zero */
	for (f = 0; f < 80; f++)
	{
		gen256_noise(buf, 600 + f, 3000);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, 200);
	}
	TASK_CHECK(cov_stat_zero > 0);
	TASK_CHECK(cov_stat_full > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_adapt_speech_hangover(void)
{
	VadVars v;
	Word16 buf[256];
	int f;

	case_begin();
	memset(&v, 0, sizeof(v));   /* production instances are zeroed by mem_malloc */
	wb_vad_reset(&v);
	for (f = 0; f < 45; f++)                 /* speech-like burst */
	{
		gen256_burst(buf, f, 6000);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, 500);
	}
	for (f = 0; f < 40; f++)                 /* low noise: hangover, then noise */
	{
		gen256_noise(buf, 800 + f, 150);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, 500);
	}
	for (f = 0; f < 30; f++)                 /* burst again */
	{
		gen256_burst(buf, 100 + f, 6000);
		wb_vad(&v, buf);
		wb_vad_tone_detection(&v, 500);
	}
	TASK_CHECK(obs_step == 115);
	TASK_CHECK(cov_hang > 0);
	TASK_CHECK(cov_sp_level > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

/*------------------------------------------------------------------*
 * Group Dtx: MRDTX decisions and SID scheduling on real frames.    *
 *------------------------------------------------------------------*/

static int case_dtx_speech_sid_cycle(void)
{
	Word16 pcm[320];
	unsigned char data[128];
	void *enc;
	int f, n;

	case_begin();
	enc = E_IF_init();
	TASK_CHECK(enc != NULL);
	for (f = 0; f < 360; f++)
	{
		int mode = f % 3;                /* mode rotation */
		if (f < 50 || (f >= 200 && f < 250))
			gen320_burst(pcm, f, 5000);  /* speech */
		else
			gen320_silence(pcm);         /* silence */
		n = E_IF_encode(enc, mode, pcm, data, 1);
		TASK_CHECK(n > 0 && n <= 128);
		TASK_CHECK(obs_step == (unsigned) f + 1);
		TASK_CHECK(obs_tx == (unsigned) f + 1);
		TASK_CHECK(obs_pack == (unsigned) f + 1);
		if (check_packed(mode, n, data))
			return 1;
	}
	E_IF_exit(enc);
	TASK_CHECK(cov_tx_speech > 0);
	TASK_CHECK(cov_mrdtx > 0);
	TASK_CHECK(cov_dtx_partial > 0);
	TASK_CHECK(cov_sid_first > 0);
	TASK_CHECK(cov_sid_update > 1);
	TASK_CHECK(cov_no_data > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_dtx_disabled_modes(void)
{
	Word16 pcm[320];
	unsigned char data[128];
	void *enc;
	int f, n, ft;

	case_begin();
	enc = E_IF_init();
	TASK_CHECK(enc != NULL);
	for (f = 0; f < 135; f++)
	{
		int mode = f % 9;                /* rotate all speech modes */
		if ((f / 15) % 2 == 0)
			gen320_burst(pcm, 300 + f, 4500);
		else
			gen320_noise(pcm, f, 120);
		n = E_IF_encode(enc, mode, pcm, data, 0);
		TASK_CHECK(n > 0 && n <= 128);
		/* DTX off: VAD still observed, output stays the requested mode */
		TASK_CHECK(g_last_ft == TX_SPEECH);
		TASK_CHECK(g_last_used == mode);
		ft = (data[0] >> 3) & 15;
		TASK_CHECK(ft == mode);
	}
	E_IF_exit(enc);
	TASK_CHECK(obs_step == 135);
	TASK_CHECK(cov_mrdtx == 0);
	TASK_CHECK(cov_sid_first == 0 && cov_sid_update == 0 && cov_no_data == 0);
	TASK_CHECK(!mismatch);
	return 0;
}

static int case_dtx_interleaved_reinit(void)
{
	Word16 pcm[320];
	unsigned char data[128];
	void *a, *b;
	int f, n;

	case_begin();
	a = E_IF_init();
	b = E_IF_init();
	TASK_CHECK(a != NULL && b != NULL);
	for (f = 0; f < 160; f++)
	{
		/* two interleaved instances with independent histories */
		if ((f / 20) % 2 == 0)
			gen320_burst(pcm, f, 5000);
		else
			gen320_silence(pcm);
		n = E_IF_encode(a, f % 3, pcm, data, 1);
		TASK_CHECK(n > 0 && n <= 128);
		if (check_packed(f % 3, n, data))
			return 1;

		if (((f + 10) / 25) % 2 == 0)
			gen320_burst(pcm, 900 + f, 4000);
		else
			gen320_noise(pcm, 500 + f, 80);
		n = E_IF_encode(b, (f + 1) % 3, pcm, data, 1);
		TASK_CHECK(n > 0 && n <= 128);
		if (check_packed((f + 1) % 3, n, data))
			return 1;
	}
	E_IF_exit(a);
	/* reinitialised instance must not borrow any earlier history */
	a = E_IF_init();
	TASK_CHECK(a != NULL);
	for (f = 0; f < 80; f++)
	{
		gen320_silence(pcm);
		n = E_IF_encode(a, 2, pcm, data, 1);
		TASK_CHECK(n > 0 && n <= 128);
		if (check_packed(2, n, data))
			return 1;
	}
	E_IF_exit(a);
	E_IF_exit(b);
	TASK_CHECK(obs_step == 160 * 2 + 80);
	TASK_CHECK(slots_used >= 2);
	TASK_CHECK(cov_sid_first > 0);
	TASK_CHECK(cov_sid_update > 0);
	TASK_CHECK(!mismatch);
	return 0;
}

/*------------------------------------------------------------------*/

const struct task_case task_cases[] = {
	{"Bands", "impulse_memory", case_bands_impulse_memory},
	{"Bands", "tone_sweep", case_bands_tone_sweep},
	{"Bands", "frame_tail", case_bands_frame_tail},
	{"Adaptation", "noise_up_down", case_adapt_noise_up_down},
	{"Adaptation", "tone_stationarity", case_adapt_tone_stationarity},
	{"Adaptation", "speech_hangover", case_adapt_speech_hangover},
	{"Dtx", "speech_sid_cycle", case_dtx_speech_sid_cycle},
	{"Dtx", "disabled_modes", case_dtx_disabled_modes},
	{"Dtx", "interleaved_reinit", case_dtx_interleaved_reinit},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
