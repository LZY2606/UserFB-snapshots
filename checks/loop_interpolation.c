/*
 * checks/loop_interpolation.c
 *
 * Conformance tests for the optional four-point Catmull-Rom interpolation
 * added to micromod-c/micromod.c. This file contains no main(): the review
 * driver in task_review/driver.c supplies main() and task_check(), and the
 * cases are registered through task_cases / task_case_count in the three
 * groups "normal", "boundary" and "compatibility".
 *
 * Two small MODs are synthesised in memory:
 *   - a looping MOD whose loop starts at a non-zero sample offset, with one
 *     channel using a fractional step and another using a step that skips
 *     several loop periods in a single frame;
 *   - a non-looping MOD used to verify zero extension at both ends.
 *
 * Every interpolation result is checked against an independently written
 * per-frame reference (separate boundary mapper plus the literal Catmull-Rom
 * formula evaluated both in exact integer arithmetic and in double precision),
 * and the mode-0 output is checked against an independent nearest-sample
 * reference. Whole-block and chunked rendering, skip/resume synchronisation
 * (mute, NULL fast-forward, volume zero), retrigger/offset timeline resets
 * and mode switching are exercised as well.
 */
#include "task_review/check.h"
#include "micromod-c/micromod.h"

#include <stdio.h>
#include <string.h>

#define MI_FP_SHIFT 14
#define MI_FP_ONE   16384L
#define MI_FP_MASK  16383L
#define MI_MOD_CAP  8192

/* ------------------------------------------------------------------ */
/* Deterministic, index-sensitive sample waveforms (signed 8-bit).     */
/* ------------------------------------------------------------------ */

static signed char wave_loop(int i) {
	int x = (i * i * 17 + i * 53 + 7) % 190; /* 0..189 */
	return (signed char)(x - 95);            /* -95..94 */
}

static signed char wave_nonloop(int i) {
	int x = (i * 31 + (i * 3) / 2 + i * i / 6 + 11) % 160; /* 0..159 */
	return (signed char)(x - 80);                          /* -80..79 */
}

static signed char wave_bigloop(int i) {
	int x = (i * i * 5 + i * 29 + 3) % 220; /* 0..219 */
	return (signed char)(x - 110);          /* -110..109 */
}

/* ------------------------------------------------------------------ */
/* Tiny MOD builder (one pattern, 64 rows, 4 or 8 channels).          */
/* ------------------------------------------------------------------ */

static unsigned char g_mod_loop[MI_MOD_CAP];
static unsigned char g_mod_nonloop[MI_MOD_CAP];
static unsigned char g_mod_8ch[MI_MOD_CAP];
static unsigned char g_mod_big[MI_MOD_CAP];
static unsigned char g_mod_probe[2108 + 16];

static unsigned char *mod_pattern_offset(unsigned char *mod) {
	return mod + 1084; /* pattern data starts right after the 1084-byte header */
}

static int mod_sample_offset(int nch) {
	return 1084 + 64 * nch * 4; /* one pattern */
}

static void mod_put_note(unsigned char *pat, int nch, int row, int ch,
                         int period, int inst, int effect, int param) {
	unsigned char *p = pat + ((long) row * nch + ch) * 4;
	unsigned char effect_nib;
	unsigned char param_byte;
	if (effect >= 0x10) {
		/* Micromod encodes 0x10..0x1F via the 0xE escape: the high
		   nibble of the param byte selects the extended effect. */
		effect_nib = 0x0E;
		param_byte = (unsigned char)(((effect & 0x0F) << 4) | (param & 0x0F));
	} else {
		effect_nib = (unsigned char)(effect & 0x0F);
		param_byte = (unsigned char)(param & 0xFF);
	}
	p[0] = (unsigned char)(((period >> 8) & 0x0F) | ((inst & 0x10) ? 0x10 : 0));
	p[1] = (unsigned char)(period & 0xFF);
	p[2] = (unsigned char)(((inst & 0x0F) << 4) | effect_nib);
	p[3] = param_byte;
}

typedef struct {
	int nch;
	int sample_bytes;
	int length_words;
	int loop_start_words; /* 0 => no loop */
	int loop_length_words;
	int fine_nibble;
	int volume;
	signed char (*wave)(int i);
} mod_spec;

static unsigned char *mod_build(unsigned char *buf, const mod_spec *s) {
	int off = mod_sample_offset(s->nch);
	int i;
	memset(buf, 0, MI_MOD_CAP);
	buf[950] = 1; /* song length: one order */
	buf[951] = 0; /* restart */
	if (s->nch == 4) memcpy(buf + 1080, "M.K.", 4);
	else             memcpy(buf + 1080, "8CHN", 4);
	/* Instrument 1 header fields, absolute offsets used by micromod.c. */
	buf[42] = (unsigned char)((s->length_words >> 8) & 0xFF);
	buf[43] = (unsigned char)(s->length_words & 0xFF);
	buf[44] = (unsigned char)(s->fine_nibble & 0x0F);
	buf[45] = (unsigned char)(s->volume & 0x7F);
	buf[46] = (unsigned char)((s->loop_start_words >> 8) & 0xFF);
	buf[47] = (unsigned char)(s->loop_start_words & 0xFF);
	buf[48] = (unsigned char)((s->loop_length_words >> 8) & 0xFF);
	buf[49] = (unsigned char)(s->loop_length_words & 0xFF);
	for (i = 0; i < s->sample_bytes; ++i)
		buf[off + i] = (unsigned char)s->wave(i);
	return buf;
}

/* The exact tiny module from checks/source_probe.c. */
static void build_probe_mod(void) {
	int j;
	memset(g_mod_probe, 0, sizeof g_mod_probe);
	g_mod_probe[43] = 4;      /* sample length word = 4 -> 8 bytes */
	g_mod_probe[45] = 64;      /* instrument volume */
	g_mod_probe[49] = 4;       /* loop length word = 4 -> 8 samples */
	memcpy(g_mod_probe + 1080, "M.K.", 4);
	g_mod_probe[1084] = 1;
	g_mod_probe[1085] = (unsigned char)0xAC;
	g_mod_probe[1086] = 0x10;
	for (j = 0; j < 8; ++j)
		g_mod_probe[1084 + 1024 + j] = (unsigned char)((j & 1) ? 60 : -60);
}

/* ------------------------------------------------------------------ */
/* Independent reference model.                                        */
/* ------------------------------------------------------------------ */

static const unsigned short ref_fine_table[16] = {
	4340, 4308, 4277, 4247, 4216, 4186, 4156, 4126,
	4096, 4067, 4037, 4008, 3979, 3951, 3922, 3894
};
static const unsigned short ref_arp_table[16] = {
	4096, 3866, 3649, 3444, 3251, 3069, 2896, 2734,
	2580, 2435, 2299, 2170, 2048, 1933, 1825, 1722
};

/* Replicate the player's fixed-point pitch chain for arpeggio 0.
   c2_rate is 8287 for 4-channel modules and 8363 for 8-channel. */
static unsigned long ref_step(long rate, unsigned period_key, int fine_nibble,
                              long c2_rate) {
	int fine = (fine_nibble & 0x7) - (fine_nibble & 0x8) + 8;
	long period = ((long) period_key * ref_fine_table[fine & 0xF]) >> 11;
	long freq;
	period = (period >> 1) + (period & 1);
	period = period * ref_arp_table[0] >> 11;
	period = (period >> 1) + (period & 1);
	if (period < 14) period = 6848;
	freq = (c2_rate * 428) / period;
	return (unsigned long)((freq << MI_FP_SHIFT) / rate);
}

typedef struct {
	const signed char *samp;
	long sample_count;
	long loop0;   /* loop start in samples */
	long loop_len;/* loop length in samples; 0 = non-looping */
	unsigned long step;
	long long pos;/* monotonic fixed-point logical position */
	int crossed;  /* first-pass flag, mirrors channel.interp_crossed */
	int ampl;     /* channel amplitude (volume*gain>>5) */
	int pan;      /* 0..127 */
	long double_bad; /* integer vs double CR rounding disagreements */
} ref_chan;

static long ref_mod(long x, long m) {
	long r = x % m;
	if (r < 0) r += m;
	return r;
}

/* Independent implementation of the documented support-point mapping. */
static long ref_map_index(const ref_chan *c, long q) {
	if (c->loop_len <= 0) return q;
	if (c->crossed)
		return c->loop0 + ref_mod(q - c->loop0, c->loop_len);
	if (q >= c->loop0 + c->loop_len) {
		/* First pass: forward support past L1 continues at L0. */
		long q2 = c->loop0 + (q - (c->loop0 + c->loop_len));
		return c->loop0 + ref_mod(q2 - c->loop0, c->loop_len);
	}
	return q;
}

static long ref_sample_at(const ref_chan *c, long q) {
	long idx = ref_map_index(c, q);
	if (idx < 0 || idx >= c->sample_count) return 0; /* zero extension */
	return (long)c->samp[idx];
}

/* Exact integer evaluation of the specified Catmull-Rom polynomial. */
static long ref_cr_exact(long a, long b, long c, long d, unsigned frac) {
	long long f = (long long) frac;
	long long q = (long long) MI_FP_ONE;
	long long A = 2 * a - 5 * b + 4 * c - d;
	long long B = -a + 3 * b - 3 * c + d;
	long long den = 2 * q * q * q;
	long long num = (long long) b * den
	              + (c - a) * f * q * q
	              + A * f * f * q
	              + B * f * f * f;
	long long r = num / den;
	long long rem = num % den;
	if (rem > 0) {
		if (rem * 2 >= den) ++r;
	} else if (rem < 0) {
		if ((-rem) * 2 >= den) --r;
	}
	return (long) r;
}

/* Literal double-precision reading of the formula in the task spec. */
static long ref_cr_double(long a, long b, long c, long d, unsigned frac) {
	double t = (double) frac / (double) MI_FP_ONE;
	double va = (double) a, vb = (double) b, vc = (double) c, vd = (double) d;
	double v = vb + t / 2.0 * ((vc - va)
		+ t * ((2.0 * va - 5.0 * vb + 4.0 * vc - vd)
		+ t * (-va + 3.0 * vb - 3.0 * vc + vd)));
	if (v >= 0.0) return (long)(v + 0.5);
	return -(long)(-v + 0.5);
}

static void ref_advance(ref_chan *c) {
	c->pos += (long long) c->step;
	if (c->loop_len > 0 && !c->crossed &&
	    c->pos >= (long long)(c->loop0 + c->loop_len) << MI_FP_SHIFT)
		c->crossed = 1;
}

/* Render one cubic frame; add this channel's stereo contribution. */
static void ref_frame_cubic(ref_chan *c, long *out_l, long *out_r) {
	long p = (long)(c->pos >> MI_FP_SHIFT);
	unsigned frac = (unsigned)(c->pos & MI_FP_MASK);
	long a = ref_sample_at(c, p - 1);
	long b = ref_sample_at(c, p);
	long cc = ref_sample_at(c, p + 1);
	long d = ref_sample_at(c, p + 2);
	long v = ref_cr_exact(a, b, cc, d, frac);
	if (ref_cr_double(a, b, cc, d, frac) != v) ++c->double_bad;
	{
		long ampl = c->ampl;
		long lamp = ampl * (127 - c->pan) >> 5;
		long ramp = ampl * c->pan >> 5;
		if (lamp && ramp) {
			*out_l += v * lamp >> 2;
			*out_r += v * ramp >> 2;
		} else if (lamp) {
			*out_l += v * ampl;
		} else if (ramp) {
			*out_r += v * ampl;
		}
	}
	ref_advance(c);
}

/* Render one nearest-sample frame using the original wrap rules. */
static void ref_frame_nearest(ref_chan *c, long *out_l, long *out_r) {
	long v;
	long ampl = c->ampl;
	long lamp, ramp;
	if (c->loop_len > 0) {
		long long lfp = (long long) c->loop0 << MI_FP_SHIFT;
		long long ltf = (long long) c->loop_len << MI_FP_SHIFT;
		while (c->pos >= lfp + ltf) c->pos -= ltf;
	}
	v = (long) c->samp[(long)(c->pos >> MI_FP_SHIFT)];
	lamp = ampl * (127 - c->pan) >> 5;
	ramp = ampl * c->pan >> 5;
	if (lamp && ramp) {
		*out_l += v * lamp >> 2;
		*out_r += v * ramp >> 2;
	} else if (lamp) {
		*out_l += v * ampl;
	} else if (ramp) {
		*out_r += v * ampl;
	}
	c->pos += (long long) c->step;
}

static void ref_init(ref_chan *c, const signed char *samp, long n,
                     long loop0, long loop_len, unsigned long step,
                     long long start_samples, int start_crossed,
                     int ampl, int pan) {
	long long l0fp = (long long) loop0 << MI_FP_SHIFT;
	long long lfp = (long long) loop_len << MI_FP_SHIFT;
	memset(c, 0, sizeof *c);
	c->samp = samp;
	c->sample_count = n;
	c->loop0 = loop0;
	c->loop_len = loop_len;
	c->step = step;
	c->ampl = ampl;
	c->pan = pan;
	c->pos = start_samples << MI_FP_SHIFT;
	c->crossed = start_crossed;
	if (loop_len > 0 && c->pos >= l0fp + lfp) {
		/* Start beyond the loop end: fold back and mark crossed. */
		c->pos = l0fp + ref_mod((long)(c->pos - l0fp), (long) lfp);
		c->crossed = 1;
	}
}

/* ------------------------------------------------------------------ */
/* Comparison helpers.                                                 */
/* ------------------------------------------------------------------ */

static int count_nonzero_shorts(const short *buf, int frames) {
	int i, n = 0;
	for (i = 0; i < frames * 2; ++i) if (buf[i]) ++n;
	return n;
}

static int compare_stereo(const short *buf, int frames,
                          const long *exp_l, const long *exp_r,
                          const char *tag) {
	int i, bad = 0, first = -1;
	long max_dl = 0, max_dr = 0;
	for (i = 0; i < frames; ++i) {
		long gl = (long) buf[2 * i];
		long gr = (long) buf[2 * i + 1];
		long dl = gl - exp_l[i];
		long dr = gr - exp_r[i];
		if (dl < 0) dl = -dl;
		if (dr < 0) dr = -dr;
		if (dl > max_dl) max_dl = dl;
		if (dr > max_dr) max_dr = dr;
		if (gl != exp_l[i] || gr != exp_r[i]) {
			if (first < 0) first = i;
			++bad;
		}
	}
	if (bad) {
		fprintf(stderr, "  REF-MISMATCH %s: %d/%d frames differ, first=%d "
		                "maxdl=%ld maxdr=%ld\n",
		        tag, bad, frames, first, max_dl, max_dr);
		if (first >= 0)
			fprintf(stderr, "    frame %d got L=%d R=%d exp L=%ld R=%ld\n",
			        first, (int) buf[2 * first], (int) buf[2 * first + 1],
			        exp_l[first], exp_r[first]);
	}
	return bad;
}

static int buffers_all_zero(const short *buf, int frames) {
	return count_nonzero_shorts(buf, frames) == 0;
}

/* Main looping MOD parameters shared by several cases. */
#define LOOP_RATE      22050
#define LOOP_N         64
#define LOOP_L0        8
#define LOOP_L         6
#define NOTE_FRAC      428   /* 0x1AC: fractional step (0.376 samp/frame) */
#define NOTE_BIG       16    /* 0x010: 10.05 samp/frame at 22050 (> L) */

static const mod_spec loop_spec = {
	4, LOOP_N, LOOP_N / 2, LOOP_L0 / 2, LOOP_L / 2, 0, 64, wave_loop
};

static void write_main_loop_pattern(unsigned char *mod) {
	unsigned char *pat = mod_pattern_offset(mod);
	mod_put_note(pat, 4, 0, 0, NOTE_FRAC, 1, 0x00, 0x00); /* ch0 -> left  */
	mod_put_note(pat, 4, 0, 1, NOTE_BIG,  1, 0x00, 0x00); /* ch1 -> right */
}

/* Build expected stereo arrays for the two main loop channels over N
   frames, optionally advancing ch0/ch1 silently for `skip` frames first. */
static int oracle_main_pair(const short *buf, int rate, int n_frames,
                            int skip0, int skip1, int cubic,
                            long *exp_l, long *exp_r, long *dbl_bad_out) {
	const signed char *samp = (const signed char *)(g_mod_loop + mod_sample_offset(4));
	ref_chan c0, c1;
	unsigned long s0 = ref_step(rate, NOTE_FRAC, 0, 8287);
	unsigned long s1 = ref_step(rate, NOTE_BIG, 0, 8287);
	int i;
	long dbl_bad = 0;
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L, s0, 0, 0, 128, 0);
	ref_init(&c1, samp, LOOP_N, LOOP_L0, LOOP_L, s1, 0, 0, 128, 127);
	for (i = 0; i < n_frames; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < skip0; ++i) ref_advance(&c0);
	for (i = 0; i < skip1; ++i) ref_advance(&c1);
	for (i = 0; i < n_frames; ++i) {
		if (cubic) {
			ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
			ref_frame_cubic(&c1, &exp_l[i], &exp_r[i]);
		} else {
			ref_frame_nearest(&c0, &exp_l[i], &exp_r[i]);
			ref_frame_nearest(&c1, &exp_l[i], &exp_r[i]);
		}
		dbl_bad += c0.double_bad + c1.double_bad;
	}
	if (dbl_bad_out) *dbl_bad_out = dbl_bad;
	return compare_stereo(buf, n_frames, exp_l, exp_r, "main-loop");
}

/* ------------------------------------------------------------------ */
/* Case 1 (first executed in the process): built-in default is nearest.*/
/* ------------------------------------------------------------------ */

static int case_normal_default_nearest(void) {
	static short buf[700 * 2];
	static long exp_l[700], exp_r[700];
	int bad;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	TASK_CHECK(micromod_get_interpolation() == 0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	TASK_CHECK(micromod_get_interpolation() == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, 700);
	TASK_CHECK(count_nonzero_shorts(buf, 700) > 700);
	bad = oracle_main_pair(buf, LOOP_RATE, 700, 0, 0, 0, exp_l, exp_r, NULL);
	TASK_CHECK(bad == 0);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case 2: Catmull-Rom vs independent reference on the two-step track.  */
/* ------------------------------------------------------------------ */

static int case_normal_catmull_compare(void) {
	enum { N = 1400 };
	static short buf[N * 2];
	static short near_buf[N * 2];
	static long exp_l[N], exp_r[N];
	long dbl_bad = -1;
	int bad, diff_l = 0, i;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	TASK_CHECK(count_nonzero_shorts(buf, N) > N);
	bad = oracle_main_pair(buf, LOOP_RATE, N, 0, 0, 1, exp_l, exp_r, &dbl_bad);
	TASK_CHECK(bad == 0);
	TASK_CHECK(dbl_bad == 0); /* exact integer CR agrees with the literal formula */

	/* Option off must give the old nearest PCM, which must differ from
	   the cubic output on the fractional channel. */
	micromod_set_interpolation(0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(near_buf, 0, sizeof near_buf);
	micromod_get_audio(near_buf, N);
	for (i = 0; i < N; ++i) if (buf[2 * i] != near_buf[2 * i]) ++diff_l;
	TASK_CHECK(diff_l > 100);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case 3: whole block vs several chunkings, bit identical.            */
/* ------------------------------------------------------------------ */

static int case_normal_block_chunks(void) {
	enum { N = 1234 };
	static short whole[N * 2];
	static short chunk[N * 2];
	static const int plans[4][8] = {
		{ 1, 1, 1, 1, 1, 1, 1, 0 },             /* placeholder, handled below */
		{ 7, 13, 441, 441, 332, 0, 0, 0 },
		{ 100, 200, 300, 634, 0, 0, 0, 0 },
		{ 440, 441, 353, 0, 0, 0, 0, 0 }
	};
	int p, k;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(whole, 0, sizeof whole);
	micromod_get_audio(whole, N);
	TASK_CHECK(count_nonzero_shorts(whole, N) > N);

	/* One-frame chunks. */
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(chunk, 0, sizeof chunk);
	for (k = 0; k < N; ++k) micromod_get_audio(chunk + 2 * k, 1);
	TASK_CHECK(memcmp(whole, chunk, (size_t) N * 2 * sizeof(short)) == 0);

	for (p = 1; p < 4; ++p) {
		long written = 0;
		TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
		memset(chunk, 0, sizeof chunk);
		for (k = 0; plans[p][k] > 0; ++k) {
			int len = plans[p][k];
			TASK_CHECK(written + len <= N);
			micromod_get_audio(chunk + 2 * written, len);
			written += len;
		}
		TASK_CHECK(written == N);
		TASK_CHECK(memcmp(whole, chunk, (size_t) N * 2 * sizeof(short)) == 0);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case 4: non-looping sample, zero extension at both ends.            */
/* ------------------------------------------------------------------ */

static int case_normal_nonloop_zero(void) {
	enum { N = 520, RATE = 44100 };
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	mod_spec spec = { 4, 48, 24, 0, 0, 0, 64, wave_nonloop };
	const signed char *samp;
	ref_chan c0, c1;
	int i, bad = 0;
	mod_build(g_mod_nonloop, &spec);
	{
		unsigned char *pat = mod_pattern_offset(g_mod_nonloop);
		mod_put_note(pat, 4, 0, 0, 256, 1, 0x00, 0x00); /* fractional 0.314 */
		mod_put_note(pat, 4, 0, 1, NOTE_BIG, 1, 0x00, 0x00); /* 5.03/frame */
	}
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_nonloop, RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	samp = (const signed char *)(g_mod_nonloop + mod_sample_offset(4));
	ref_init(&c0, samp, 48, 0, 0, ref_step(RATE, 256, 0, 8287), 0, 0, 128, 0);
	ref_init(&c1, samp, 48, 0, 0, ref_step(RATE, NOTE_BIG, 0, 8287), 0, 0, 128, 127);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) {
		ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
		ref_frame_cubic(&c1, &exp_l[i], &exp_r[i]);
	}
	TASK_CHECK(c0.double_bad + c1.double_bad == 0);
	bad = compare_stereo(buf, N, exp_l, exp_r, "nonloop-zero");
	TASK_CHECK(bad == 0);
	/* The sample is only 48 samples; with these steps the tail must be
	   genuine zero extension silence on both sides. */
	{
		int tail_zero = 1;
		for (i = 360; i < N; ++i)
			if (buf[2 * i] || buf[2 * i + 1]) tail_zero = 0;
		TASK_CHECK(tail_zero);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case 5: 8-channel MOD, effect 0x08 panning through the dual-path mix.*/
/* ------------------------------------------------------------------ */

static int case_normal_pan_gain_path(void) {
	enum { N = 600, RATE = 44100 };
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	mod_spec spec = { 8, LOOP_N, LOOP_N / 2, LOOP_L0 / 2, LOOP_L / 2, 0, 64, wave_loop };
	const signed char *samp;
	ref_chan c0;
	int i, bad;
	mod_build(g_mod_8ch, &spec);
	mod_put_note(mod_pattern_offset(g_mod_8ch), 8, 0, 0,
	             NOTE_FRAC, 1, 0x08, 64); /* set panning 64 */
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_8ch, RATE) == 0);
	micromod_set_gain(32); /* init already selects 32 for an 8-channel module */
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	samp = (const signed char *)(g_mod_8ch + mod_sample_offset(8));
	/* 8-channel default gain is 32: ampl = 64*32>>5 = 64; pan 64. */
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L,
	         ref_step(RATE, NOTE_FRAC, 0, 8363), 0, 0, 64, 64);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
	TASK_CHECK(c0.double_bad == 0);
	bad = compare_stereo(buf, N, exp_l, exp_r, "pan-gain");
	TASK_CHECK(bad == 0);
	TASK_CHECK(buf[0] != 0 || buf[1] != 0); /* both stereo sides active */
	return 0;
}

/* ------------------------------------------------------------------ */
/* Boundary group                                                      */
/* ------------------------------------------------------------------ */

/* Case 6: explicit seam coverage stats plus full-reference match. */
static int case_boundary_seam_mapping(void) {
	enum { N = 1600 };
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	long dbl_bad = 0;
	int bad;
	/* Design sanity: the fractional channel really is sub-sample/frame and
	   the big channel's step crosses at least one loop length per frame. */
	TASK_CHECK(ref_step(LOOP_RATE, NOTE_FRAC, 0, 8287) < MI_FP_ONE);
	TASK_CHECK(ref_step(LOOP_RATE, NOTE_BIG, 0, 8287) > (unsigned long)(LOOP_L << MI_FP_SHIFT));
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	bad = oracle_main_pair(buf, LOOP_RATE, N, 0, 0, 1, exp_l, exp_r, &dbl_bad);
	TASK_CHECK(bad == 0);
	TASK_CHECK(dbl_bad == 0);
	return 0;
}

/* Case 7: one fixed step skips several whole loop periods (rate 8000). */
static int case_boundary_multi_period_skip(void) {
	enum { N = 500, RATE = 8000 };
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	const signed char *samp = (const signed char *)(g_mod_loop + mod_sample_offset(4));
	ref_chan c0, c1;
	unsigned long s0 = ref_step(RATE, NOTE_FRAC, 0, 8287);
	unsigned long s1 = ref_step(RATE, NOTE_BIG, 0, 8287);
	int i, bad = 0;
	TASK_CHECK(s1 >= 2UL * (LOOP_L << MI_FP_SHIFT)); /* >= 2 periods per step */
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L, s0, 0, 0, 128, 0);
	ref_init(&c1, samp, LOOP_N, LOOP_L0, LOOP_L, s1, 0, 0, 128, 127);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) {
		ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
		ref_frame_cubic(&c1, &exp_l[i], &exp_r[i]);
	}
	TASK_CHECK(c0.double_bad + c1.double_bad == 0);
	bad = compare_stereo(buf, N, exp_l, exp_r, "multi-period");
	TASK_CHECK(bad == 0);
	return 0;
}

/* Case 8: mute then resume; state must have advanced frame by frame. */
static int case_boundary_mute_resume(void) {
	enum { SKIP = 250, N = 400 };
	static short muted[SKIP * 2];
	static short resume[N * 2];
	static long exp_l[N], exp_r[N];
	int i, bad;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(muted, 0, sizeof muted);
	TASK_CHECK(micromod_mute_channel(0) == 4);
	micromod_get_audio(muted, SKIP);
	/* ch0 is hard left and muted: its left slots stay zero. */
	for (i = 0; i < SKIP; ++i) TASK_CHECK(muted[2 * i] == 0);
	TASK_CHECK(micromod_mute_channel(-1) == 4);
	memset(resume, 0, sizeof resume);
	micromod_get_audio(resume, N);
	bad = oracle_main_pair(resume, LOOP_RATE, N, SKIP, SKIP, 1, exp_l, exp_r, NULL);
	TASK_CHECK(bad == 0);
	return 0;
}

/* Case 9: NULL output fast-forward advances state, then audible render. */
static int case_boundary_null_skip(void) {
	enum { SKIP = 300, N = 400 };
	static short out[N * 2];
	static long exp_l[N], exp_r[N];
	int bad;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	micromod_get_audio(NULL, SKIP);
	memset(out, 0, sizeof out);
	micromod_get_audio(out, N);
	bad = oracle_main_pair(out, LOOP_RATE, N, SKIP, SKIP, 1, exp_l, exp_r, NULL);
	TASK_CHECK(bad == 0);
	TASK_CHECK(count_nonzero_shorts(out, N) > N);
	return 0;
}

/* Case 10: volume zero via pattern C00, restored by C64 on row 1.
   Row 0 carries F01 on ch1 so one row lasts exactly tick_len frames. */
static int case_boundary_volume_zero_schedule(void) {
	enum { N = 400 };
	static short silent[441 * 2];
	static short out[N * 2];
	static long exp_l[N], exp_r[N];
	const signed char *samp = (const signed char *)(g_mod_loop + mod_sample_offset(4));
	ref_chan c0;
	unsigned long step = ref_step(LOOP_RATE, NOTE_FRAC, 0, 8287);
	int i, bad;
	unsigned char *pat;
	mod_build(g_mod_loop, &loop_spec);
	pat = mod_pattern_offset(g_mod_loop);
	mod_put_note(pat, 4, 0, 0, NOTE_FRAC, 1, 0x0C, 0x00); /* C00 volume 0 */
	mod_put_note(pat, 4, 0, 1, 0, 0, 0x0F, 0x01);          /* F01 speed 1 */
	mod_put_note(pat, 4, 1, 0, 0, 0, 0x0C, 0x40);          /* C64 restore */
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(silent, 0, sizeof silent);
	micromod_get_audio(silent, 441); /* exactly one tick/row at F01 */
	TASK_CHECK(buffers_all_zero(silent, 441));
	memset(out, 0, sizeof out);
	micromod_get_audio(out, N);
	/* Reference: 441 silent frames advance the phase, then 400 audible. */
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L, step, 0, 0, 128, 0);
	for (i = 0; i < 441; ++i) ref_advance(&c0);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
	TASK_CHECK(c0.double_bad == 0);
	bad = compare_stereo(out, N, exp_l, exp_r, "volume-zero");
	TASK_CHECK(bad == 0);
	return 0;
}

/* Case 11: effect 0x19 retrig restarts the timeline at sample origin. */
static int case_boundary_retrig_restart(void) {
	enum { TICK = 441, LONGN = 3 * TICK + 100, FRESHN = 541 };
	static short long_buf[LONGN * 2];
	static short fresh_buf[FRESHN * 2];
	static long exp_l[LONGN], exp_r[LONGN];
	const signed char *samp = (const signed char *)(g_mod_loop + mod_sample_offset(4));
	ref_chan c0;
	unsigned long step = ref_step(LOOP_RATE, NOTE_FRAC, 0, 8287);
	int i, bad;
	unsigned char *pat;
	mod_build(g_mod_loop, &loop_spec);
	pat = mod_pattern_offset(g_mod_loop);
	mod_put_note(pat, 4, 0, 0, NOTE_FRAC, 1, 0x19, 2); /* retrig every 2 ticks */
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(long_buf, 0, sizeof long_buf);
	micromod_get_audio(long_buf, LONGN);
	/* Full scheduled oracle: 882 continuous frames, then restart. */
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L, step, 0, 0, 128, 0);
	for (i = 0; i < LONGN; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < 882; ++i) ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
	ref_init(&c0, samp, LOOP_N, LOOP_L0, LOOP_L, step, 0, 0, 128, 0);
	for (i = 0; i < FRESHN; ++i) ref_frame_cubic(&c0, &exp_l[882 + i], &exp_r[882 + i]);
	TASK_CHECK(c0.double_bad == 0);
	bad = compare_stereo(long_buf, LONGN, exp_l, exp_r, "retrig-schedule");
	TASK_CHECK(bad == 0);
	/* The retrig at the second tick boundary (frame 882) restarts: the
	   following 541 frames must equal a fresh player's first 541. */
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(fresh_buf, 0, sizeof fresh_buf);
	micromod_get_audio(fresh_buf, FRESHN);
	{
		int seg_bad = 0, first = -1;
		for (i = 0; i < FRESHN * 2; ++i) {
			if (long_buf[2 * 882 + i] != fresh_buf[i]) {
				if (first < 0) first = i;
				++seg_bad;
			}
		}
		if (seg_bad)
			fprintf(stderr, "  retrig segment differs: %d shorts, first short idx %d "
			        "(frame %d side %s) long=%d fresh=%d\n",
			        seg_bad, first, first / 2, (first & 1) ? "R" : "L",
			        (int) long_buf[2 * 882 + first], (int) fresh_buf[first]);
		TASK_CHECK(seg_bad == 0);
	}
	return 0;
}

/* Case 12: effect 0x09 sample offset; start inside loop vs beyond end. */
static int case_boundary_offset_fold(void) {
	enum { N = 300, RATE = LOOP_RATE };
	mod_spec spec = { 4, 512, 256, 100, 30, 0, 64, wave_bigloop }; /* L0=200,L=60,L1=260 */
	const signed char *samp;
	ref_chan c0;
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	unsigned long step = ref_step(RATE, NOTE_FRAC, 0, 8287);
	int i, bad;

	/* Sub-scenario A: offset page 2 -> start sample 512, beyond L1=260:
	   fold to 212 and treat as already crossed. */
	mod_build(g_mod_big, &spec);
	mod_put_note(mod_pattern_offset(g_mod_big), 4, 0, 0,
	             NOTE_FRAC, 1, 0x09, 0x02);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_big, RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	samp = (const signed char *)(g_mod_big + mod_sample_offset(4));
	ref_init(&c0, samp, 512, 200, 60, step, 512, 0, 128, 0);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
	TASK_CHECK(c0.double_bad == 0);
	bad = compare_stereo(buf, N, exp_l, exp_r, "offset-fold-beyond");
	TASK_CHECK(bad == 0);

	/* Sub-scenario B: offset page 1 -> start sample 256, inside the
	   loop [200,260): first pass until the real crossing. */
	mod_build(g_mod_big, &spec);
	mod_put_note(mod_pattern_offset(g_mod_big), 4, 0, 0,
	             NOTE_FRAC, 1, 0x09, 0x01);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_big, RATE) == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	ref_init(&c0, samp, 512, 200, 60, step, 256, 0, 128, 0);
	for (i = 0; i < N; ++i) { exp_l[i] = 0; exp_r[i] = 0; }
	for (i = 0; i < N; ++i) ref_frame_cubic(&c0, &exp_l[i], &exp_r[i]);
	TASK_CHECK(c0.double_bad == 0);
	bad = compare_stereo(buf, N, exp_l, exp_r, "offset-inside");
	TASK_CHECK(bad == 0);
	return 0;
}

/* Case 13: switching the interpolation option never resets the timeline. */
static int case_boundary_mode_switch(void) {
	enum { A = 600, B = 600, N = A + B };
	static short split[N * 2];
	static short full[N * 2];
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	micromod_set_interpolation(1);
	memset(split, 0, sizeof split);
	micromod_get_audio(split, A);
	/* Toggling the setter (even away and back) must not touch state. */
	TASK_CHECK(micromod_get_interpolation() == 1);
	micromod_set_interpolation(0);
	TASK_CHECK(micromod_get_interpolation() == 0);
	micromod_set_interpolation(1);
	TASK_CHECK(micromod_get_interpolation() == 1);
	micromod_get_audio(split + 2 * A, B);
	/* Continuous reference render from a fresh timeline. */
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	memset(full, 0, sizeof full);
	micromod_get_audio(full, N);
	TASK_CHECK(memcmp(split, full, (size_t) N * 2 * sizeof(short)) == 0);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Compatibility group                                                 */
/* ------------------------------------------------------------------ */

/* Case 14: explicit mode 0 is exactly the independent old PCM. */
static int case_compat_mode0_old_pcm(void) {
	enum { N = 1400 };
	static short buf[N * 2];
	static long exp_l[N], exp_r[N];
	int bad;
	mod_build(g_mod_loop, &loop_spec);
	write_main_loop_pattern(g_mod_loop);
	micromod_set_interpolation(0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_loop, LOOP_RATE) == 0);
	TASK_CHECK(micromod_get_interpolation() == 0);
	memset(buf, 0, sizeof buf);
	micromod_get_audio(buf, N);
	TASK_CHECK(count_nonzero_shorts(buf, N) > N);
	bad = oracle_main_pair(buf, LOOP_RATE, N, 0, 0, 0, exp_l, exp_r, NULL);
	TASK_CHECK(bad == 0);
	return 0;
}

/* Case 15: the original source_probe module keeps block/chunk parity and
   still produces audio with the default integer sampler. */
static int case_compat_probe_module(void) {
	static short whole[800 * 2];
	static short chunk[800 * 2];
	int i;
	build_probe_mod();
	micromod_set_interpolation(0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_probe, 44100) == 0);
	memset(whole, 0, sizeof whole);
	micromod_get_audio(whole, 800);
	TASK_CHECK(count_nonzero_shorts(whole, 800) > 0);
	TASK_CHECK(micromod_initialise((signed char *) g_mod_probe, 44100) == 0);
	memset(chunk, 0, sizeof chunk);
	micromod_get_audio(chunk, 131);
	micromod_get_audio(chunk + 262, 269); /* 131 + 269 = 400 frames ... */
	/* The probe split covers 400 frames; compare that prefix. */
	TASK_CHECK(memcmp(chunk, whole, 400 * 2 * sizeof(short)) == 0);
	/* And a fine-grained split of all 800 frames. */
	TASK_CHECK(micromod_initialise((signed char *) g_mod_probe, 44100) == 0);
	memset(chunk, 0, sizeof chunk);
	for (i = 0; i < 800; ++i) micromod_get_audio(chunk + 2 * i, 1);
	TASK_CHECK(memcmp(chunk, whole, (size_t) 800 * 2 * sizeof(short)) == 0);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry (no main; task_review/driver.c provides it).           */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "normal",       "default_mode_is_nearest",        case_normal_default_nearest },
	{ "normal",       "catmull_rom_matches_reference",  case_normal_catmull_compare },
	{ "normal",       "whole_block_matches_chunks",     case_normal_block_chunks },
	{ "normal",       "nonloop_zero_extension",         case_normal_nonloop_zero },
	{ "normal",       "pan_gain_mix_path",              case_normal_pan_gain_path },
	{ "boundary",     "loop_seam_support_mapping",     case_boundary_seam_mapping },
	{ "boundary",     "multi_period_step_skip",         case_boundary_multi_period_skip },
	{ "boundary",     "mute_then_resume_sync",          case_boundary_mute_resume },
	{ "boundary",     "null_fast_forward_sync",         case_boundary_null_skip },
	{ "boundary",     "volume_zero_row_schedule",       case_boundary_volume_zero_schedule },
	{ "boundary",     "retrig_restarts_timeline",       case_boundary_retrig_restart },
	{ "boundary",     "sample_offset_fold",             case_boundary_offset_fold },
	{ "boundary",     "mode_switch_does_not_reset",     case_boundary_mode_switch },
	{ "compatibility","mode0_matches_old_pcm",          case_compat_mode0_old_pcm },
	{ "compatibility","probe_module_chunk_parity",     case_compat_probe_module }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
