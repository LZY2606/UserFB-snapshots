/*
 * tests/vad_reference.c
 *
 * Independent integer reference model of the AMR-WB transmit-side
 * VAD (wb_vad.c), the DTX hangover handler (tx_dtx_handler in dtx.c)
 * and the SID scheduler (PackBits in bits.c).
 *
 * The model owns its complete history. Every arithmetic step is
 * re-implemented here with the same integer semantics as the
 * production code (16-bit wrap on Word16 assignment, saturating
 * 16/32-bit operations where production uses the saturating
 * operators, 32-bit wrap where production shifts overflow), but no
 * production function, macro or state is used to compute the
 * expected values. Compile-time constants are taken from wb_vad_c.h,
 * dtx.h and cnst.h.
 *
 * The twelve-band analysis tree is expressed as a table of branch
 * nodes. Each node carries its time coordinates: the stride is the
 * decimation distance between the two taps it combines, the offsets
 * select which of the interleaved time positions (phase) of the
 * current stage it reads. Nodes are applied stage by stage, in the
 * same order as production; taps of one stage are disjoint, so a
 * whole stage is decimated before the next stage reads it.
 */

#include <stdlib.h>
#include <string.h>

#include "typedef.h"
#include "basic_op.h"           /* MAX_16 constant only: no production op is used */
#include "cnst.h"               /* MRDTX */
#include "dtx.h"                /* DTX_HANG_CONST, DTX_ELAPSED_FRAMES_THRESH, TX_* */
#include "wb_vad_c.h"           /* VAD constants */

#include "tests/vad_reference.h"

/*------------------------------------------------------------------*
 * Integer primitives mirroring production semantics, locally.      *
 *------------------------------------------------------------------*/

/* Wrap an integer to the 16-bit two's complement range, matching the
 * (implementation-defined but deterministic) Word16 assignments of
 * the production code. */
static Word16 ref_w16(int32_t x)
{
	uint32_t u = (uint32_t) x & 0xffffu;
	return (Word16) (u >= 0x8000u ? (int32_t) u - 0x10000 : (int32_t) u);
}

/* Reinterpret the low 32 bits as a signed Word32 (wrap). */
static Word32 ref_w32(uint32_t u)
{
	return u >= 0x80000000u ? (Word32) ((int64_t) u - 0x100000000LL) : (Word32) u;
}

static Word16 ref_abs_s(Word16 x)
{
	return x == (Word16) -32768 ? (Word16) 32767 : (Word16) (x >= 0 ? x : -x);
}

/* vo_mult: Q15 multiply, plain 32-bit shift, no saturation. */
static int32_t ref_mult(int32_t a, int32_t b)
{
	return (int32_t) (((int64_t) a * b) >> 15);
}

/* vo_mult_r: Q15 multiply with rounding, no saturation. */
static int32_t ref_mult_r(int32_t a, int32_t b)
{
	return (int32_t) ((((int64_t) a * b) + 0x4000) >> 15);
}

/* add: saturating 16-bit addition. */
static Word16 ref_add(Word16 a, Word16 b)
{
	int32_t s = (int32_t) a + b;
	if (s > 32767)
		return 32767;
	if (s < -32768)
		return (Word16) -32768;
	return (Word16) s;
}

/* sub: saturating 16-bit subtraction. */
static Word16 ref_sub(Word16 a, Word16 b)
{
	int32_t s = (int32_t) a - b;
	if (s > 32767)
		return 32767;
	if (s < -32768)
		return (Word16) -32768;
	return (Word16) s;
}

/* L_add / L_sub: saturating 32-bit addition/subtraction. */
static Word32 ref_ladd(Word32 a, Word32 b)
{
	int64_t s = (int64_t) a + b;
	if (s > 2147483647LL)
		return (Word32) 2147483647;
	if (s < -2147483648LL)
		return (Word32) (-2147483647LL - 1);
	return (Word32) s;
}

/* L_mac: saturating accumulation of (var1*var2)<<1; the product shift
 * wraps to 32 bits exactly like the production int expression. */
static Word32 ref_lmac(Word32 a, Word16 x, Word16 y)
{
	uint32_t prod = ((uint32_t) (int32_t) ((int32_t) x * y)) << 1;
	return ref_ladd(a, ref_w32(prod));
}

/* extract_h: high 16 bits of a 32-bit word. */
static Word16 ref_extract_h(Word32 x)
{
	return ref_w16(x >> 16);
}

/* L_shl / L_shl2: saturating 32-bit left shift; non-positive shift
 * counts arithmetic-shift right. */
static Word32 ref_lshl(Word32 x, int n)
{
	if (n <= 0)
	{
		if (n < -32)
			n = -32;
		return x >> -n;
	}
	while (n-- > 0)
	{
		if (x > (Word32) 0x3fffffff)
			return (Word32) 2147483647;
		if (x < (Word32) 0xc0000000)
			return (Word32) (-2147483647LL - 1);
		x = ref_w32((uint32_t) x << 1);
	}
	return x;
}

/* shl: saturating 16-bit left shift. */
static Word16 ref_shl(Word16 v, int n)
{
	Word32 r;
	if (n < 0)
	{
		if (n < -16)
			n = -16;
		return (Word16) (v >> -n);
	}
	if (n > 15)
	{
		if (v != 0)
			return v > 0 ? (Word16) 32767 : (Word16) -32768;
		return 0;
	}
	r = (Word32) v << n;
	if (r != (Word32) (Word16) r)
		return v > 0 ? (Word16) 32767 : (Word16) -32768;
	return (Word16) r;
}

/* shr: 16-bit arithmetic right shift (left shift for negative counts). */
static Word16 ref_shr(Word16 v, int n)
{
	if (n < 0)
	{
		if (n < -16)
			n = -16;
		return ref_shl(v, -n);
	}
	if (n >= 15)
		return v < 0 ? (Word16) -1 : (Word16) 0;
	return (Word16) (v >> n);
}

static Word16 ref_norm_s(Word16 v)
{
	Word16 n = 0;
	if (v == 0)
		return 0;
	if (v == -1)
		return 15;
	if (v < 0)
		v = (Word16) ~v;
	for (n = 0; v < 0x4000; n++)
		v = (Word16) (v << 1);
	return n;
}

static Word16 ref_norm_l(Word32 v)
{
	Word16 n = 0;
	if (v != 0)
	{
		n = 31;
		if (v != (Word32) 0xffffffff)
		{
			v ^= (v >> 31);
			for (n = 0; v < (Word32) 0x40000000; n++)
				v = ref_w32((uint32_t) v << 1);
		}
	}
	return n;
}

static Word16 ref_div_s(Word16 v1, Word16 v2)
{
	Word16 out = 0;
	int it;
	Word32 num, den;
	if (v1 < 0 || v2 < 0)
		return 32767;
	if (v2 == 0)
		return 32767;
	if (v1 == 0)
		return 0;
	if (v1 == v2)
		return 32767;
	num = v1;
	den = v2;
	for (it = 0; it < 15; it++)
	{
		out = (Word16) (out << 1);
		num <<= 1;
		if (num >= den)
		{
			num -= den;
			out = (Word16) (out + 1);
		}
	}
	return out;
}

/* ilog2: -1024*log2(in * 2^-15) style index used for thresholds. */
static Word16 ref_ilog2(Word16 mant)
{
	Word16 ex, ex2, res;
	int i;
	Word32 l_temp;

	if (mant <= 0)
		mant = 1;
	ex = ref_norm_s(mant);
	mant = (Word16) (mant << ex);

	for (i = 0; i < 3; i++)
		mant = ref_w16(ref_mult(mant, mant));
	l_temp = ref_w32(((uint32_t) (int32_t) ((int32_t) mant * mant)) << 1);

	ex2 = ref_norm_l(l_temp);
	mant = ref_extract_h(ref_w32((uint32_t) l_temp << ex2));

	res = (Word16) ((ex + 16) << 10);
	res = ref_w16(res + (ex2 << 6));
	res = ref_w16(ref_w16(res + 127) - (mant >> 8));
	return res;
}

/*------------------------------------------------------------------*
 * Twelve-band analysis tree.                                       *
 *                                                                  *
 * Each branch node combines two taps of the previous stage that are *
 * `stride` samples apart in the stage's own time base; `off0`/`off1`*
 * are the time coordinates (phases) of the taps inside one stride.  *
 * `count` is the number of decimated output positions of the node.  *
 *------------------------------------------------------------------*/

struct ref_branch {
	Word16 order;                          /* 5th or 3rd order allpass pair */
	Word16 mem;                            /* filter memory index           */
	Word16 stride;                         /* decimation distance in time   */
	Word16 off0, off1;                     /* tap phases within one stride  */
	Word16 count;                          /* decimated positions per frame */
};

static const struct ref_branch ref_tree[] = {
	{5, 0, 2, 0, 1, 128},                 /* stage 1: full band split     */
	{5, 1, 4, 0, 2, 64},                  /* stage 2: low half, even phase */
	{5, 2, 4, 1, 3, 64},                  /* stage 2: low half, odd phase  */
	{5, 3, 8, 0, 4, 32},                  /* stage 3: quarter band        */
	{5, 4, 8, 2, 6, 32},                  /* stage 3: quarter band        */
	{3, 0, 8, 3, 7, 32},                  /* stage 3: quarter band        */
	{3, 1, 16, 0, 8, 16},                 /* stage 4: eighth bands        */
	{3, 2, 16, 4, 12, 16},
	{3, 3, 16, 6, 14, 16},
	{3, 4, 32, 0, 16, 8},                 /* stage 5: sixteenth bands     */
	{3, 5, 32, 8, 24, 8},
};

#define REF_BRANCHES (sizeof(ref_tree) / sizeof(ref_tree[0]))

/* Fifth-order half-band pair with decimation, Q15 coefficients. */
static void ref_filter5(Word16 * in0, Word16 * in1, Word16 data[2])
{
	Word16 temp0, temp1, temp2;

	temp0 = ref_w16(*in0 - ref_mult(COEFF5_1, data[0]));
	temp1 = ref_w16(data[0] + ref_mult(COEFF5_1, temp0));
	data[0] = temp0;

	temp0 = ref_w16(*in1 - ref_mult(COEFF5_2, data[1]));
	temp2 = ref_w16(data[1] + ref_mult(COEFF5_2, temp0));
	data[1] = temp0;

	*in0 = ref_extract_h(ref_w32((uint32_t) (int32_t) (temp1 + temp2) << 15));
	*in1 = ref_extract_h(ref_w32((uint32_t) (int32_t) (temp1 - temp2) << 15));
}

/* Third-order half-band pair with decimation, Q15 coefficient. */
static void ref_filter3(Word16 * in0, Word16 * in1, Word16 * data)
{
	Word16 temp1, temp2;

	temp1 = ref_w16(*in1 - ref_mult(COEFF3, *data));
	temp2 = ref_w16(*data + ref_mult(COEFF3, temp1));
	*data = temp1;

	*in1 = ref_extract_h(ref_w32((uint32_t) (int32_t) (*in0 - temp2) << 15));
	*in0 = ref_extract_h(ref_w32((uint32_t) (int32_t) (*in0 + temp2) << 15));
}

/*------------------------------------------------------------------*
 * Band energy bookkeeping.                                         *
 *                                                                  *
 * The energy of the samples in [count1, count2) belongs to the      *
 * current frame; the energy of the samples in [0, count1) closes    *
 * the frame but is reported with the next frame through sub_level,  *
 * so the tail of frame N is part of the level of frame N+1.         *
 *------------------------------------------------------------------*/

struct ref_band {
	Word16 count1, count2;                 /* split of the frame tail      */
	Word16 ind_m, ind_a;                   /* time stride and phase        */
	Word16 scale;                          /* level normalisation shift    */
};

static const struct ref_band ref_bands[COMPLEN] = {
	{2, 8, 32, 0, 17},                     /* 0 - 200 Hz     */
	{2, 8, 32, 16, 17},                    /* 200 - 400 Hz   */
	{2, 8, 32, 24, 17},                    /* 400 - 600 Hz   */
	{2, 8, 32, 8, 17},                     /* 600 - 800 Hz   */
	{4, 16, 16, 12, 16},                   /* 800 - 1200 Hz  */
	{4, 16, 16, 4, 16},                    /* 1200 - 1600 Hz */
	{4, 16, 16, 6, 16},                    /* 1600 - 2000 Hz */
	{4, 16, 16, 14, 16},                   /* 2000 - 2400 Hz */
	{8, 32, 8, 2, 15},                     /* 2400 - 3200 Hz */
	{8, 32, 8, 3, 15},                     /* 3200 - 4000 Hz */
	{8, 32, 8, 7, 15},                     /* 4000 - 4800 Hz */
	{16, 64, 4, 1, 14},                    /* 4800 - 6400 Hz */
};

static Word16 ref_level_calc(const Word16 data[], Word16 * sub_level,
		const struct ref_band * band)
{
	Word32 l_temp1, l_temp2;
	int i;

	l_temp1 = 0;
	for (i = band->count1; i < band->count2; i++)
		l_temp1 += (Word16) (ref_abs_s(data[band->ind_m * i + band->ind_a]) << 1);

	l_temp2 = l_temp1 + ref_lshl(*sub_level, 16 - band->scale);
	*sub_level = ref_extract_h(ref_lshl(l_temp1, band->scale));

	for (i = 0; i < band->count1; i++)
		l_temp2 += (Word16) (ref_abs_s(data[band->ind_m * i + band->ind_a]) << 1);

	return ref_extract_h(ref_lshl(l_temp2, band->scale));
}

static void ref_filter_bank(VadVars * st, const Word16 in[], Word16 level[])
{
	Word16 tmp_buf[FRAME_LEN];
	Word32 i, t;
	size_t b, band;

	/* shift input 1 bit down for safe scaling */
	for (i = 0; i < FRAME_LEN; i++)
		tmp_buf[i] = (Word16) (in[i] >> 1);

	/* run the filter bank stage by stage */
	for (b = 0; b < REF_BRANCHES; b++)
	{
		const struct ref_branch *br = &ref_tree[b];
		for (t = 0; t < br->count; t++)
		{
			Word16 *p0 = &tmp_buf[br->stride * t + br->off0];
			Word16 *p1 = &tmp_buf[br->stride * t + br->off1];
			if (br->order == 5)
				ref_filter5(p0, p1, st->a_data5[br->mem]);
			else
				ref_filter3(p0, p1, &st->a_data3[br->mem]);
		}
	}

	/* level of each band, with the previous frame's tail energy */
	for (band = 0; band < COMPLEN; band++)
		level[band] = ref_level_calc(tmp_buf, &st->sub_level[band], &ref_bands[band]);
}

/*------------------------------------------------------------------*
 * Background noise adaptation and stationarity.                    *
 *------------------------------------------------------------------*/

static void ref_update_cntrl(VadVars * st, const Word16 level[])
{
	int i;
	Word16 num, temp, stat_rat, exp, denom;
	Word16 alpha;

	/* if a tone has been detected for a while, hold stat_count */
	if ((st->tone_flag & 0x7c00) == 0x7c00)
	{
		st->stat_count = STAT_COUNT;
	} else
	{
		/* if 8 last vad decisions have been "0", reinitialise */
		if ((st->vadreg & 0x7f80) == 0)
		{
			st->stat_count = STAT_COUNT;
		} else
		{
			stat_rat = 0;
			for (i = 0; i < COMPLEN; i++)
			{
				if (level[i] > st->ave_level[i])
				{
					num = level[i];
					denom = st->ave_level[i];
				} else
				{
					num = st->ave_level[i];
					denom = level[i];
				}
				if (num < STAT_THR_LEVEL)
					num = STAT_THR_LEVEL;
				if (denom < STAT_THR_LEVEL)
					denom = STAT_THR_LEVEL;
				exp = ref_norm_s(denom);
				denom = (Word16) (denom << exp);

				/* stat_rat = num/denom * 64 */
				temp = ref_div_s((Word16) (num >> 1), denom);
				stat_rat = ref_w16(stat_rat + ref_shr(temp, 8 - exp));
			}
			if (stat_rat > STAT_THR)
			{
				st->stat_count = STAT_COUNT;
			} else
			{
				if ((st->vadreg & 0x4000) != 0 && st->stat_count != 0)
					st->stat_count = (Word16) (st->stat_count - 1);
			}
		}
	}

	/* average amplitude estimate for stationarity detection */
	alpha = ALPHA4;
	if (st->stat_count == STAT_COUNT)
		alpha = 32767;
	else if ((st->vadreg & 0x4000) == 0)
		alpha = ALPHA5;
	for (i = 0; i < COMPLEN; i++)
		st->ave_level[i] = ref_w16(st->ave_level[i] +
				ref_mult_r(alpha, ref_w16(level[i] - st->ave_level[i])));
}

static void ref_noise_update(VadVars * st, const Word16 level[])
{
	int i;
	Word16 alpha_up, alpha_down, bckr_add = 2;

	ref_update_cntrl(st, level);

	/* choose update speed */
	if ((0x7800 & st->vadreg) == 0)
	{
		alpha_up = ALPHA_UP1;
		alpha_down = ALPHA_DOWN1;
	} else
	{
		if (st->stat_count == 0)
		{
			alpha_up = ALPHA_UP2;
			alpha_down = ALPHA_DOWN2;
		} else
		{
			alpha_up = 0;
			alpha_down = ALPHA3;
			bckr_add = 0;
		}
	}

	/* update the noise estimate from the previous frame's level */
	for (i = 0; i < COMPLEN; i++)
	{
		Word16 temp;
		temp = ref_w16(st->old_level[i] - st->bckr_est[i]);
		if (temp < 0)
		{                                  /* update downwards */
			st->bckr_est[i] = ref_w16(-2 + ref_add(st->bckr_est[i],
						ref_mult_r(alpha_down, temp)));
			if (st->bckr_est[i] < NOISE_MIN)
				st->bckr_est[i] = NOISE_MIN;
		} else
		{                                  /* update upwards */
			st->bckr_est[i] = ref_w16(bckr_add + ref_w16(st->bckr_est[i] +
						ref_mult_r(alpha_up, temp)));
			if (st->bckr_est[i] > NOISE_MAX)
				st->bckr_est[i] = NOISE_MAX;
		}
	}

	/* the current level becomes the previous frame's level */
	for (i = 0; i < COMPLEN; i++)
		st->old_level[i] = level[i];
}

/*------------------------------------------------------------------*
 * VAD decision with burst and hangover counters.                   *
 *------------------------------------------------------------------*/

static Word16 ref_hangover(VadVars * st, Word16 low_power,
		Word16 hang_len, Word16 burst_len)
{
	if (low_power != 0)
	{
		st->burst_count = 0;
		st->hang_count = 0;
		return 0;
	}
	if ((st->vadreg & 0x4000) != 0)
	{
		st->burst_count = (Word16) (st->burst_count + 1);
		if (st->burst_count >= burst_len)
			st->hang_count = hang_len;
		return 1;
	} else
	{
		st->burst_count = 0;
		if (st->hang_count > 0)
		{
			st->hang_count = (Word16) (st->hang_count - 1);
			return 1;
		}
	}
	return 0;
}

static Word16 ref_vad_decision(VadVars * st, Word16 level[COMPLEN], Word32 pow_sum)
{
	int i;
	Word32 L_snr_sum;
	Word32 L_temp;
	Word16 vad_thr, temp, noise_level;
	Word16 low_power_flag;
	Word16 hang_len, burst_len;
	Word16 ilog2_speech_level, ilog2_noise_level;
	Word16 temp2;

	/* squared sum of level/bckr_est over the bands */
	L_snr_sum = 0;
	for (i = 0; i < COMPLEN; i++)
	{
		Word16 exp;

		exp = ref_norm_s(st->bckr_est[i]);
		temp = (Word16) (st->bckr_est[i] << exp);
		temp = ref_div_s((Word16) (level[i] >> 1), temp);
		temp = ref_shl(temp, exp - (UNIRSHFT - 1));
		L_snr_sum = ref_lmac(L_snr_sum, temp, temp);
	}

	/* average level of the background estimate, lowest band ignored */
	L_temp = 0;
	for (i = 1; i < COMPLEN; i++)
		L_temp = L_temp + st->bckr_est[i];

	noise_level = ref_extract_h(ref_w32((uint32_t) L_temp << 12));
	temp = ref_w16(ref_mult(noise_level, MIN_SPEECH_SNR) << 3);

	if (st->speech_level < temp)
		st->speech_level = temp;
	ilog2_noise_level = ref_ilog2(noise_level);
	ilog2_speech_level = ref_ilog2((Word16) (st->speech_level - temp));

	temp = ref_w16(ref_mult(NO_SLOPE, (Word16) (ilog2_noise_level - NO_P1)) + THR_HIGH);

	temp2 = ref_w16(SP_CH_MIN + ref_mult(SP_SLOPE, (Word16) (ilog2_speech_level - SP_P1)));
	if (temp2 < SP_CH_MIN)
		temp2 = SP_CH_MIN;
	if (temp2 > SP_CH_MAX)
		temp2 = SP_CH_MAX;
	vad_thr = ref_w16(temp + temp2);

	if (vad_thr < THR_MIN)
		vad_thr = THR_MIN;

	/* shift the decision register and make the intermediate decision */
	st->vadreg = (Word16) (st->vadreg >> 1);
	if (L_snr_sum > ref_w32(((uint32_t) (int32_t) (vad_thr * (512 * COMPLEN))) << 1))
		st->vadreg = (Word16) (st->vadreg | 0x4000);

	low_power_flag = pow_sum < VAD_POW_LOW ? 1 : 0;

	ref_noise_update(st, level);

	hang_len = ref_w16(ref_mult(HANG_SLOPE, (Word16) (vad_thr - HANG_P1)) + HANG_HIGH);
	if (hang_len < HANG_LOW)
		hang_len = HANG_LOW;
	burst_len = ref_w16(ref_mult(BURST_SLOPE, (Word16) (vad_thr - BURST_P1)) + BURST_HIGH);

	return ref_hangover(st, low_power_flag, hang_len, burst_len);
}

/*------------------------------------------------------------------*
 * Speech level estimation.                                         *
 *------------------------------------------------------------------*/

static void ref_estimate_speech(VadVars * st, Word16 in_level)
{
	Word16 alpha;

	if ((st->sp_est_cnt - st->sp_max_cnt) > (SP_EST_COUNT - SP_ACTIVITY_COUNT))
	{
		st->sp_est_cnt = 0;
		st->sp_max = 0;
		st->sp_max_cnt = 0;
	}
	st->sp_est_cnt = (Word16) (st->sp_est_cnt + 1);

	if (((st->vadreg & 0x4000) || (in_level > st->speech_level))
			&& (in_level > MIN_SPEECH_LEVEL1))
	{
		if (in_level > st->sp_max)
			st->sp_max = in_level;
		st->sp_max_cnt = (Word16) (st->sp_max_cnt + 1);

		if (st->sp_max_cnt >= SP_ACTIVITY_COUNT)
		{
			Word16 tmp;
			tmp = (Word16) (st->sp_max >> 1);

			if (tmp > st->speech_level)
				alpha = ALPHA_SP_UP;
			else
				alpha = ALPHA_SP_DOWN;
			if (tmp > MIN_SPEECH_LEVEL2)
				st->speech_level = ref_w16(st->speech_level +
						ref_mult_r(alpha, ref_w16(tmp - st->speech_level)));
			st->sp_max = 0;
			st->sp_max_cnt = 0;
			st->sp_est_cnt = 0;
		}
	}
}

/*------------------------------------------------------------------*
 * Model object.                                                    *
 *------------------------------------------------------------------*/

struct task_vad_model {
	VadVars v;                             /* VAD history, owned here      */
	Word16 vad_flag;                       /* decision of the last step    */
	Word16 dtx_hang;                       /* dtxHangoverCount             */
	Word16 dtx_elapsed;                    /* decAnaElapsedCount           */
	Word16 sid_counter;                    /* sid_update_counter           */
	Word16 sid_debt;                       /* sid_handover_debt            */
	Word16 prev_ft;                        /* previous frame type          */
};

task_vad_model *task_vad_model_create(void)
{
	task_vad_model *m = (task_vad_model *) calloc(1, sizeof(*m));
	if (m != NULL)
		task_vad_model_reset(m);
	return m;
}

void task_vad_model_destroy(task_vad_model * m)
{
	free(m);
}

void task_vad_model_reset(task_vad_model * m)
{
	int i, j;
	VadVars *s;

	if (m == NULL)
		return;
	s = &m->v;
	s->tone_flag = 0;
	s->vadreg = 0;
	s->hang_count = 0;
	s->burst_count = 0;
	/* wb_vad_reset leaves stat_count unassigned; the first decision
	 * writes STAT_COUNT before any use, so the value chosen here is
	 * never observed. */
	s->stat_count = 0;
	for (i = 0; i < F_5TH_CNT; i++)
		for (j = 0; j < 2; j++)
			s->a_data5[i][j] = 0;
	for (i = 0; i < F_3TH_CNT; i++)
		s->a_data3[i] = 0;
	for (i = 0; i < COMPLEN; i++)
	{
		s->bckr_est[i] = NOISE_INIT;
		s->old_level[i] = NOISE_INIT;
		s->ave_level[i] = NOISE_INIT;
		s->sub_level[i] = 0;
	}
	s->sp_est_cnt = 0;
	s->sp_max = 0;
	s->sp_max_cnt = 0;
	s->speech_level = SPEECH_LEVEL_INIT;
	s->prev_pow_sum = 0;

	m->vad_flag = 0;
	m->dtx_hang = DTX_HANG_CONST;
	m->dtx_elapsed = 32767;
	m->sid_counter = 3;
	m->sid_debt = 0;
	m->prev_ft = TX_SPEECH;
}

void task_vad_model_tone(task_vad_model * m, Word16 gain)
{
	m->v.tone_flag = (Word16) (m->v.tone_flag >> 1);
	if (gain > TONE_THR)
		m->v.tone_flag = (Word16) (m->v.tone_flag | 0x4000);
}

int task_vad_model_step(task_vad_model * m, const Word16 input[256],
		struct task_vad_result * r)
{
	VadVars *st = &m->v;
	Word16 level[COMPLEN];
	Word32 L_temp, pow_sum;
	Word16 VAD_flag, temp;
	int i;

	/* power of this frame and the previous one */
	L_temp = 0;
	for (i = 0; i < FRAME_LEN; i++)
		L_temp = ref_lmac(L_temp, input[i], input[i]);
	pow_sum = ref_ladd(L_temp, st->prev_pow_sum);
	st->prev_pow_sum = L_temp;

	/* very low power clears the recent tone flags */
	if (pow_sum < POW_TONE_THR)
		st->tone_flag = (Word16) (st->tone_flag & 0x1fff);

	ref_filter_bank(st, input, level);
	VAD_flag = ref_vad_decision(st, level, pow_sum);

	/* input level for the speech estimator, lowest band ignored */
	L_temp = 0;
	for (i = 1; i < COMPLEN; i++)
		L_temp = L_temp + level[i];
	temp = ref_extract_h(ref_w32((uint32_t) L_temp << 12));

	ref_estimate_speech(st, temp);
	m->vad_flag = VAD_flag;

	r->state = *st;
	memcpy(r->level, level, sizeof(r->level));
	r->power = pow_sum;
	r->decision = VAD_flag;
	return 0;
}

int task_vad_model_tx(task_vad_model * m, Word16 allow_dtx,
		Word16 requested_mode, struct task_tx_result * r)
{
	Word16 used = requested_mode;

	if (allow_dtx != 0)
	{
		m->dtx_elapsed = ref_add(m->dtx_elapsed, 1);
		if (m->vad_flag != 0)
		{
			m->dtx_hang = DTX_HANG_CONST;
		} else
		{                              /* non-speech */
			if (m->dtx_hang == 0)
			{                          /* out of decoder analysis hangover */
				m->dtx_elapsed = 0;
				used = MRDTX;
			} else
			{                          /* in possible analysis hangover */
				m->dtx_hang = ref_sub(m->dtx_hang, 1);
				if (ref_sub(ref_add(m->dtx_elapsed, m->dtx_hang),
						DTX_ELAPSED_FRAMES_THRESH) < 0)
					used = MRDTX;
			}
		}
	}
	r->used_mode = used;
	r->hang = m->dtx_hang;
	r->elapsed = m->dtx_elapsed;
	return 0;
}

int task_vad_model_pack(task_vad_model * m, Word16 used_mode,
		struct task_pack_result * r)
{
	Word16 frame_type;

	if (used_mode == MRDTX)
	{
		m->sid_counter = (Word16) (m->sid_counter - 1);
		if (m->prev_ft == TX_SPEECH)
		{
			frame_type = TX_SID_FIRST;
			m->sid_counter = 3;
		} else
		{
			if (m->sid_debt > 0 && m->sid_counter > 2)
			{
				frame_type = TX_SID_UPDATE;
				m->sid_debt = (Word16) (m->sid_debt - 1);
			} else
			{
				if (m->sid_counter == 0)
				{
					frame_type = TX_SID_UPDATE;
					m->sid_counter = 8;
				} else
				{
					frame_type = TX_NO_DATA;
				}
			}
		}
	} else
	{
		m->sid_counter = 8;
		frame_type = TX_SPEECH;
	}
	m->prev_ft = frame_type;

	r->frame_type = frame_type;
	r->counter = m->sid_counter;
	r->debt = m->sid_debt;
	return 0;
}
