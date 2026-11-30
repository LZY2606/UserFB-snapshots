/*
	Loop interpolation review cases.

	Two small synthetic ProTracker modules are built in memory:
	  - a looping module whose instrument has a non-zero loop start, driven
	    on one track by a fractional step, a step that spans several loop
	    cycles per output frame, and a sample-offset note past the loop end;
	  - a one-shot (non-looping) module exercising zero extension.

	The player output is checked against an independently written
	four-point Catmull-Rom reference (double precision, same support-point
	rules) and against the legacy integer sample lookup.
*/
#include <string.h>
#include <stdio.h>
#include "task_review/check.h"
#include "micromod-c/micromod.h"

#define FP_SHIFT 14
#define FP_ONE   16384
#define FP_MASK  (FP_ONE - 1)
#define RATE     44100L
#define C2_RATE  8287L
#define HDR      1084
#define PAT_SIZE 1024
#define SAMPLE_OFF (HDR + PAT_SIZE)
#define TICK_LEN 882
#define ROW_FRAMES (6 * TICK_LEN)
#define N_FRAMES 90000
#define NOTE2_AT  (8 * ROW_FRAMES)
#define NOTE3_AT  (16 * ROW_FRAMES)
#define AMPL      128

/* Loop module instrument geometry, in sample bytes. */
#define I1_LEN 16
#define I1_L0  4
#define I1_LL  8
#define I1_LE  (I1_L0 + I1_LL)
#define I2_LEN 8
#define I2_L0  0
#define I2_LL  4
#define I2_LE  (I2_L0 + I2_LL)
#define I3_OFFSET 512

#define OS_LEN 40

static signed char loop_mod[2400];
static signed char shot_mod[2300];
static short block_out[N_FRAMES * 2];
static short chunk_out[N_FRAMES * 2];
static short other_out[N_FRAMES * 2];

static void put16be(signed char *m, int off, int v) {
	m[off] = (signed char)((v >> 8) & 0xFF);
	m[off + 1] = (signed char)(v & 0xFF);
}

static void fill_sample(signed char *dst, int len, int seed) {
	int i;
	for (i = 0; i < len; ++i) {
		seed = seed * 1103515245 + 12345;
		dst[i] = (signed char)((seed >> 16) & 0xFF);
	}
}

static void write_note(signed char *mod, int row, int chan, int period,
		int instr, int effect, int param) {
	int cell = HDR + (row * 4 + chan) * 4;
	mod[cell] = (signed char)(((instr >> 1) & 0x10) | ((period >> 8) & 0x0F));
	mod[cell + 1] = (signed char)(period & 0xFF);
	mod[cell + 2] = (signed char)(((instr & 0x0F) << 4) | (effect & 0x0F));
	mod[cell + 3] = (signed char)param;
}

static void setup_instrument(signed char *mod, int instr, int len,
		int loop_start, int loop_len) {
	int base = instr * 30;
	put16be(mod, base + 12, len / 2);
	mod[base + 14] = 0;
	mod[base + 15] = 64;
	put16be(mod, base + 16, loop_len ? loop_start / 2 : 0);
	put16be(mod, base + 18, loop_len / 2);
}

/* Module with a non-zero-start loop; three notes on channel 0. */
static void build_loop_mod(void) {
	memset(loop_mod, 0, sizeof loop_mod);
	loop_mod[950] = 1;
	loop_mod[951] = 0;
	loop_mod[952] = 0;
	memcpy(loop_mod + 1080, "M.K.", 4);
	setup_instrument(loop_mod, 1, I1_LEN, I1_L0, I1_LL);
	setup_instrument(loop_mod, 2, I2_LEN, I2_L0, I2_LL);
	fill_sample(loop_mod + SAMPLE_OFF, I1_LEN, 17);
	fill_sample(loop_mod + SAMPLE_OFF + I1_LEN, I2_LEN, 91);
	/* Row 0: fractional step below one sample per frame. */
	write_note(loop_mod, 0, 0, 428, 1, 0, 0);
	/* Row 8: step spanning several short loop cycles per frame. */
	write_note(loop_mod, 8, 0, 14, 2, 0, 0);
	/* Row 16: sample offset past the loop end: folded, already crossed. */
	write_note(loop_mod, 16, 0, 428, 1, 0x09, 0x02);
}

/* One-shot module without a loop: zero extension at both ends. */
static void build_shot_mod(void) {
	memset(shot_mod, 0, sizeof shot_mod);
	shot_mod[950] = 1;
	shot_mod[951] = 0;
	shot_mod[952] = 0;
	memcpy(shot_mod + 1080, "M.K.", 4);
	setup_instrument(shot_mod, 1, OS_LEN, 0, 0);
	fill_sample(shot_mod + SAMPLE_OFF, OS_LEN, 43);
	write_note(shot_mod, 0, 0, 428, 1, 0, 0);
}

/* Independently written reference resampler. */
struct sim {
	const signed char *s;
	long l0, ll, le;              /* byte units; ll == 0 means one-shot */
	unsigned long sidx, step;
	int looped;
	long fwd_wrap, prefix_zero, prefix_byte, periodic_back, double_wrap;
};

static long sim_support(struct sim *S, long idx) {
	long r;
	if (S->ll > 0) {
		if (S->looped) {
			/* After the first wrap both directions are periodic. */
			r = (idx - S->l0) % S->ll;
			if (r < 0) r += S->ll;
			if (idx < S->l0) S->periodic_back++;
			return S->s[S->l0 + r];
		}
		if (idx < 0) {
			/* First pass: look-back stays in the original prefix. */
			S->prefix_zero++;
			return 0;
		}
		if (idx < S->l0) {
			/* First pass: a valid look-back reads the original prefix,
			   not a point wrapped back from inside the loop. */
			S->prefix_byte++;
			return S->s[idx];
		}
		if (idx >= S->le) {
			/* First pass: forward support continues at loop start. */
			S->fwd_wrap++;
			r = (idx - S->l0) % S->ll;
			return S->s[S->l0 + r];
		}
		return S->s[idx];
	}
	/* One-shot: zero extension beyond both ends. */
	if (idx < 0 || idx >= S->le) return 0;
	return S->s[idx];
}

static double sim_cubic(struct sim *S) {
	long p = (long)(S->sidx >> FP_SHIFT);
	double t = (double)(S->sidx & FP_MASK) / FP_ONE;
	double a = sim_support(S, p - 1);
	double b = sim_support(S, p);
	double c = sim_support(S, p + 1);
	double d = sim_support(S, p + 2);
	return b + t / 2.0 * ((c - a) + t * ((2.0 * a - 5.0 * b + 4.0 * c - d)
		+ t * (-a + 3.0 * b - 3.0 * c + d)));
}

static long sim_nearest(struct sim *S) {
	long p = (long)(S->sidx >> FP_SHIFT);
	if (S->ll > 0) {
		if (S->looped) {
			long r = (p - S->l0) % S->ll;
			if (r < 0) r += S->ll;
			return S->s[S->l0 + r];
		}
		if (p >= S->le) {
			S->fwd_wrap++;
			return S->s[S->l0 + (p - S->l0) % S->ll];
		}
		return S->s[p];
	}
	if (p < 0 || p >= S->le) return 0;
	return S->s[p];
}

static void sim_advance(struct sim *S) {
	unsigned long lep1 = (unsigned long)S->le << FP_SHIFT;
	S->sidx += S->step;
	if (S->ll > 0) {
		unsigned long llen = (unsigned long)S->ll << FP_SHIFT;
		int wraps = 0;
		while (S->sidx >= lep1) {
			S->sidx -= llen;
			S->looped = 1;
			++wraps;
		}
		if (wraps >= 2) S->double_wrap++;
	} else if (S->sidx >= lep1) {
		S->sidx = lep1;
	}
}

static unsigned long calc_step(long key) {
	long period = key;
	long freq = C2_RATE * 428 / period;
	return (unsigned long)((freq * FP_ONE) / RATE);
}

static long round_amp(double v) {
	return (long)(v >= 0.0 ? v * AMPL + 0.5 : v * AMPL - 0.5);
}

static void sim_init_loop(struct sim *S, int region) {
	const signed char *base = loop_mod + SAMPLE_OFF;
	memset(S, 0, sizeof *S);
	if (region == 2) {
		/* Instrument 2: short loop, huge step. */
		S->s = base + I1_LEN;
		S->l0 = I2_L0; S->ll = I2_LL; S->le = I2_LE;
		S->step = calc_step(14);
		S->sidx = 0;
	} else {
		S->s = base;
		S->l0 = I1_L0; S->ll = I1_LL; S->le = I1_LE;
		S->step = calc_step(428);
		if (region == 3) {
			/* Offset 512 folded by trigger(): l0 + (off-l0) % ll. */
			long folded = I1_L0 + (I3_OFFSET - I1_L0) % I1_LL;
			S->sidx = (unsigned long)folded << FP_SHIFT;
			S->looped = 1;
		} else {
			S->sidx = 0;
		}
	}
}

static long first_mismatch;

/* Compare the player's left channel against the cubic reference. */
static int compare_cubic(short *out, long n) {
	struct sim S;
	long i;
	first_mismatch = -1;
	for (i = 0; i < n; ++i) {
		if (i == 0) sim_init_loop(&S, 1);
		if (i == NOTE2_AT) sim_init_loop(&S, 2);
		if (i == NOTE3_AT) sim_init_loop(&S, 3);
		long expect = round_amp(sim_cubic(&S));
		long got = out[2 * i];
		if (out[2 * i + 1] != 0) { first_mismatch = i; return 1; }
		if (got < expect - 2 || got > expect + 2) {
			first_mismatch = i;
			return 1;
		}
		sim_advance(&S);
	}
	return 0;
}

/* Exact comparison against the legacy integer lookup. */
static int compare_nearest(short *out, long n) {
	struct sim S;
	long i;
	first_mismatch = -1;
	for (i = 0; i < n; ++i) {
		if (i == 0) sim_init_loop(&S, 1);
		if (i == NOTE2_AT) sim_init_loop(&S, 2);
		if (i == NOTE3_AT) sim_init_loop(&S, 3);
		long expect = sim_nearest(&S) * AMPL;
		if (out[2 * i] != expect || out[2 * i + 1] != 0) {
			first_mismatch = i;
			return 1;
		}
		sim_advance(&S);
	}
	return 0;
}

static void render_block(signed char *mod, short *out, long n, int interp) {
	memset(out, 0, sizeof(short) * 2 * n);
	if (micromod_initialise(mod, RATE) != 0) return;
	micromod_set_interpolation(interp);
	micromod_get_audio(out, n);
}

static void render_chunks(signed char *mod, short *out, long n, int interp) {
	static const long sizes[] = {1, 13, 64, 257, 1000};
	long off = 0, k = 0;
	memset(out, 0, sizeof(short) * 2 * n);
	if (micromod_initialise(mod, RATE) != 0) return;
	micromod_set_interpolation(interp);
	while (off < n) {
		long c = sizes[k++ % (sizeof sizes / sizeof sizes[0])];
		if (c > n - off) c = n - off;
		micromod_get_audio(out + 2 * off, c);
		off += c;
	}
}

/* ---------------- normal group ---------------- */

static int normal_loop_reference(void) {
	struct sim S;
	long i, differing = 0;
	build_loop_mod();
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	TASK_CHECK(calc_step(428) < FP_ONE);       /* genuinely fractional */
	TASK_CHECK(calc_step(14) > (unsigned long)I2_LL * FP_ONE);
	render_block(loop_mod, block_out, N_FRAMES, 1);
	TASK_CHECK(compare_cubic(block_out, N_FRAMES) == 0);
	/* Interpolation must actually move values away from integer lookup. */
	sim_init_loop(&S, 1);
	for (i = 0; i < NOTE2_AT; ++i) {
		if (round_amp(sim_cubic(&S)) != sim_nearest(&S) * AMPL) differing++;
		sim_advance(&S);
	}
	TASK_CHECK(differing > 0);
	return 0;
}

static int normal_oneshot_reference(void) {
	struct sim S;
	long i;
	int saw_start_zero = 0, saw_end_silence = 0;
	build_shot_mod();
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(shot_mod, RATE) == 0);
	micromod_set_interpolation(1);
	micromod_get_audio(chunk_out, 4000);
	memset(&S, 0, sizeof S);
	S.s = shot_mod + SAMPLE_OFF;
	S.le = OS_LEN;
	S.step = calc_step(428);
	for (i = 0; i < 4000; ++i) {
		long expect = round_amp(sim_cubic(&S));
		long got = chunk_out[2 * i];
		if (chunk_out[2 * i + 1] != 0) { first_mismatch = i; TASK_CHECK(0); }
		if (got < expect - 2 || got > expect + 2) {
			fprintf(stderr, "oneshot mismatch at %ld got=%ld expect=%ld\n",
				i, got, expect);
			TASK_CHECK(0);
		}
		if (i == 0) {
			/* Look-back point before the sample start reads zero. */
			struct sim T = S;
			TASK_CHECK(sim_support(&T, -1) == 0);
			saw_start_zero = 1;
		}
		if (S.sidx == (unsigned long)OS_LEN << FP_SHIFT) saw_end_silence = 1;
		sim_advance(&S);
	}
	TASK_CHECK(saw_start_zero);
	TASK_CHECK(saw_end_silence);            /* pinned past the one-shot end */
	TASK_CHECK(chunk_out[2 * 3999] == 0);
	return 0;
}

static int normal_chunked_equals_block(void) {
	build_loop_mod();
	render_block(loop_mod, block_out, N_FRAMES, 1);
	render_chunks(loop_mod, chunk_out, N_FRAMES, 1);
	TASK_CHECK(memcmp(block_out, chunk_out, sizeof block_out) == 0);
	render_block(loop_mod, block_out, N_FRAMES, 0);
	render_chunks(loop_mod, chunk_out, N_FRAMES, 0);
	TASK_CHECK(memcmp(block_out, chunk_out, sizeof block_out) == 0);
	return 0;
}

/* ---------------- boundary group ---------------- */

static int boundary_first_pass_supports(void) {
	struct sim S;
	long i;
	build_loop_mod();
	sim_init_loop(&S, 1);
	for (i = 0; i < NOTE2_AT; ++i) {
		(void)sim_cubic(&S);
		sim_advance(&S);
	}
	/* First pass: prefix look-back zero and forward wrap at loop end. */
	TASK_CHECK(S.prefix_zero > 0);
	TASK_CHECK(S.prefix_byte > 0);
	TASK_CHECK(S.fwd_wrap > 0);
	/* After the phase wrapped: periodic look-back before the loop start. */
	TASK_CHECK(S.looped);
	TASK_CHECK(S.periodic_back > 0);
	/* The player agrees sample-by-sample across the same boundary. */
	render_block(loop_mod, block_out, NOTE2_AT, 1);
	TASK_CHECK(compare_cubic(block_out, NOTE2_AT) == 0);
	return 0;
}

static int boundary_multicycle_skip(void) {
	struct sim S;
	long i;
	build_loop_mod();
	sim_init_loop(&S, 2);
	TASK_CHECK(S.step > (unsigned long)I2_LL * FP_ONE);
	for (i = NOTE2_AT; i < NOTE3_AT; ++i) {
		(void)sim_cubic(&S);
		sim_advance(&S);
	}
	/* Some single steps jumped two or more whole loop cycles. */
	TASK_CHECK(S.double_wrap > 0);
	/* Player phase reduction must match the logical position every frame. */
	render_block(loop_mod, block_out, N_FRAMES, 1);
	TASK_CHECK(compare_cubic(block_out, N_FRAMES) == 0);
	return 0;
}

static int boundary_silent_advance(void) {
	long k = 12000;
	build_loop_mod();
	/* Reference: fully audible continuous render. */
	render_block(loop_mod, other_out, N_FRAMES, 1);
	/* (a) NULL output fast-forward. */
	memset(block_out, 0, sizeof block_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(1);
	micromod_get_audio(NULL, k);
	micromod_get_audio(block_out + 2 * k, N_FRAMES - k);
	TASK_CHECK(memcmp(block_out + 2 * k, other_out + 2 * k,
		sizeof(short) * 2 * (N_FRAMES - k)) == 0);
	/* (b) Muted channel. */
	memset(block_out, 0, sizeof block_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(1);
	micromod_mute_channel(0);
	micromod_get_audio(block_out, k);
	micromod_mute_channel(-1);
	micromod_get_audio(block_out + 2 * k, N_FRAMES - k);
	TASK_CHECK(memcmp(block_out + 2 * k, other_out + 2 * k,
		sizeof(short) * 2 * (N_FRAMES - k)) == 0);
	/* (c) Zero gain. Per-channel amplitude is cached until the next row
	   boundary, so compare the tail from the row edge after restoring
	   gain; the phase timeline itself advanced exactly as in (a)/(b). */
	{
		long edge = (k / ROW_FRAMES + 1) * ROW_FRAMES;
		memset(block_out, 0, sizeof block_out);
		TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
		micromod_set_interpolation(1);
		micromod_set_gain(0);
		micromod_get_audio(block_out, k);
		micromod_set_gain(64);
		micromod_get_audio(block_out + 2 * k, N_FRAMES - k);
		TASK_CHECK(memcmp(block_out + 2 * edge, other_out + 2 * edge,
			sizeof(short) * 2 * (N_FRAMES - edge)) == 0);
	}
	return 0;
}

static int boundary_offset_fold_and_switch(void) {
	struct sim S;
	build_loop_mod();
	/* Offset note starts folded inside the loop and already crossed. */
	sim_init_loop(&S, 3);
	TASK_CHECK(S.looped);
	TASK_CHECK((long)(S.sidx >> FP_SHIFT) ==
		I1_L0 + (I3_OFFSET - I1_L0) % I1_LL);
	render_block(loop_mod, block_out, N_FRAMES, 1);
	TASK_CHECK(compare_cubic(block_out, N_FRAMES) == 0);
	/* Switching interpolation mode must not reset the timeline. */
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(0);
	micromod_get_audio(chunk_out, 3000);
	micromod_set_interpolation(1);
	micromod_get_audio(chunk_out + 6000, N_FRAMES - 3000);
	TASK_CHECK(memcmp(chunk_out + 6000, block_out + 6000,
		sizeof(short) * 2 * (N_FRAMES - 3000)) == 0);
	return 0;
}

/* ---------------- compatibility group ---------------- */

static int compat_default_integer_pcm(void) {
	build_loop_mod();
	/* No set_interpolation call: the default must remain legacy PCM. */
	memset(block_out, 0, sizeof block_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_get_audio(block_out, N_FRAMES);
	TASK_CHECK(compare_nearest(block_out, N_FRAMES) == 0);
	build_shot_mod();
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(shot_mod, RATE) == 0);
	micromod_get_audio(chunk_out, 4000);
	{
		struct sim S;
		long i;
		memset(&S, 0, sizeof S);
		S.s = shot_mod + SAMPLE_OFF;
		S.le = OS_LEN;
		S.step = calc_step(428);
		for (i = 0; i < 4000; ++i) {
			if (chunk_out[2 * i] != sim_nearest(&S) * AMPL) {
				first_mismatch = i;
				TASK_CHECK(0);
			}
			sim_advance(&S);
		}
	}
	return 0;
}

static int compat_toggle_off_identical(void) {
	build_loop_mod();
	memset(block_out, 0, sizeof block_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_get_audio(block_out, N_FRAMES);
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(1);
	micromod_set_interpolation(0);
	micromod_get_audio(chunk_out, N_FRAMES);
	TASK_CHECK(memcmp(block_out, chunk_out, sizeof block_out) == 0);
	/* Chunked legacy rendering is identical too. */
	render_chunks(loop_mod, chunk_out, N_FRAMES, 0);
	TASK_CHECK(memcmp(block_out, chunk_out, sizeof block_out) == 0);
	return 0;
}

static int compat_switch_preserves_state(void) {
	build_loop_mod();
	/* Continuous references in each mode. */
	render_block(loop_mod, other_out, N_FRAMES, 0);
	render_block(loop_mod, block_out, N_FRAMES, 1);
	/* Integer first, then cubic: cubic tail matches the continuous run. */
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(0);
	micromod_get_audio(chunk_out, 3000);
	TASK_CHECK(memcmp(chunk_out, other_out, sizeof(short) * 6000) == 0);
	micromod_set_interpolation(1);
	micromod_get_audio(chunk_out + 6000, N_FRAMES - 3000);
	TASK_CHECK(memcmp(chunk_out + 6000, block_out + 6000,
		sizeof(short) * 2 * (N_FRAMES - 3000)) == 0);
	/* Cubic first, then integer: integer tail matches the continuous run. */
	memset(chunk_out, 0, sizeof chunk_out);
	TASK_CHECK(micromod_initialise(loop_mod, RATE) == 0);
	micromod_set_interpolation(1);
	micromod_get_audio(chunk_out, 3000);
	TASK_CHECK(memcmp(chunk_out, block_out, sizeof(short) * 6000) == 0);
	micromod_set_interpolation(0);
	micromod_get_audio(chunk_out + 6000, N_FRAMES - 3000);
	TASK_CHECK(memcmp(chunk_out + 6000, other_out + 6000,
		sizeof(short) * 2 * (N_FRAMES - 3000)) == 0);
	return 0;
}

const struct task_case task_cases[] = {
	{ "normal", "loop_cubic_reference", normal_loop_reference },
	{ "normal", "oneshot_zero_extension", normal_oneshot_reference },
	{ "normal", "chunked_matches_block", normal_chunked_equals_block },
	{ "boundary", "first_pass_support_points", boundary_first_pass_supports },
	{ "boundary", "multicycle_phase_skip", boundary_multicycle_skip },
	{ "boundary", "silent_advance_keeps_state", boundary_silent_advance },
	{ "boundary", "offset_fold_mode_switch", boundary_offset_fold_and_switch },
	{ "compatibility", "default_legacy_pcm", compat_default_integer_pcm },
	{ "compatibility", "toggle_off_bit_identical", compat_toggle_off_identical },
	{ "compatibility", "mode_switch_preserves_phase", compat_switch_preserves_state },
};
const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
