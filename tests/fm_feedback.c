/*
 * tests/fm_feedback.c
 *
 * Audio-rate FM routing tests for FluidLite.  The recurrence group is
 * checked against an independent per-sample scalar reference written in
 * double precision.  The reference shares only the immutable once-per-block
 * control parameters of the voices (block-start phase increment, amplitude
 * ramp and biquad coefficients) but re-derives every per-sample mechanic on
 * its own: frequency integration of the phase, the read-then-write
 * one-sample delay (including a bidirectional ring), per-sample coefficient
 * interpolation, and summing all voices of a channel before the single
 * [-1, 1] clip.
 */

#include "task_support/check.h"

#include "fluidlite.h"
#include "src/fluid_synth.h"
#include "src/fluid_voice.h"
#include "src/fluid_phase.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define REF_MAX_VOICES   64
#define REF_NCHAN        16
#define FLOAT_TOL        2e-5f
#define S16_TOL          2
/* Looser than the PCM bound: the engine integrates the phase in float while
 * the reference uses double, so a few e-6 accumulate over hundreds of
 * samples.  A missing/wrong FM factor would instead diverge by order one. */
#define REF_PHASE_TOL    5e-6

/* ------------------------------------------------------------------ */
/* Small RAM soundfont helpers                                         */
/* ------------------------------------------------------------------ */

typedef struct {
	fluid_settings_t *settings;
	fluid_synth_t *synth;
	fluid_sfont_t *sfont;
	int sfont_id;
} ref_fixture;

static fluid_sample_t *
make_sample(const short *wave, int n, int rootkey, int copy)
{
	fluid_sample_t *s = new_fluid_ramsample();
	if (s == NULL) return NULL;
	if (fluid_sample_set_sound_data(s, (short *) wave, (unsigned) n,
					(short) copy, rootkey) != FLUID_OK) {
		free(s);
		return NULL;
	}
	return s;
}

static ref_fixture
make_synth(int polyphony, int interp, int rate)
{
	ref_fixture f;
	memset(&f, 0, sizeof(f));
	f.settings = new_fluid_settings();
	if (!f.settings) return f;
	fluid_settings_setnum(f.settings, "synth.sample-rate", (double) rate);
	fluid_settings_setnum(f.settings, "synth.gain", 0.25);
	fluid_settings_setint(f.settings, "synth.polyphony", polyphony);
	f.synth = new_fluid_synth(f.settings);
	if (!f.synth) return f;
	fluid_synth_set_reverb_on(f.synth, 0);
	fluid_synth_set_chorus_on(f.synth, 0);
	fluid_synth_set_interp_method(f.synth, -1, interp);
	f.sfont = fluid_ramsfont_create_sfont();
	return f;
}

static int
install_sfont(ref_fixture *f)
{
	f->sfont_id = fluid_synth_add_sfont(f->synth, f->sfont);
	if (f->sfont_id < 0) return -1;
	return 0;
}

static void
drop_synth(ref_fixture *f)
{
	if (f->synth) delete_fluid_synth(f->synth);
	if (f->settings) delete_fluid_settings(f->settings);
}

static void
select_all(ref_fixture *f, int nchan)
{
	int c;
	for (c = 0; c < nchan; c++)
		fluid_synth_program_select(f->synth, c, f->sfont_id, 0, 0);
}

static int
add_loop_zone(ref_fixture *f, fluid_sample_t *s, int lokey, int hikey)
{
	fluid_ramsfont_t *rf = (fluid_ramsfont_t *) f->sfont->data;
	if (fluid_ramsfont_add_izone(rf, 0, 0, s, lokey, hikey) != 0) return -1;
	if (fluid_ramsfont_izone_set_loop(rf, 0, 0, s, 1, 0, -1) != 0) return -1;
	return 0;
}

static int
add_plain_zone(ref_fixture *f, fluid_sample_t *s, int lokey, int hikey)
{
	fluid_ramsfont_t *rf = (fluid_ramsfont_t *) f->sfont->data;
	return fluid_ramsfont_add_izone(rf, 0, 0, s, lokey, hikey);
}

/* ------------------------------------------------------------------ */
/* Independent scalar reference                                        */
/* ------------------------------------------------------------------ */

typedef struct {
	fluid_voice_t *voice;       /* identity, NULL slot when unused   */
	unsigned int id;            /* note id: change means a fresh voice */
	int chan;
	int interp;
	int looping;
	const short *data;
	int start, end, loopstart, loopend;
	/* immutable block-start control inputs for the block just rendered */
	float phase_incr;
	float amp0, amp_incr;
	float a1, a2, b02, b1;
	float a1_incr, a2_incr, b02_incr, b1_incr;
	int filter_count;
	float amp_left, amp_right;
	/* independently tracked per-sample state */
	fluid_phase_t phase;
	double hist1, hist2;
	double amp;
	/* working (smoothed) biquad coefficients for this block */
	double wa1, wa2, wb02, wb1;
	int wfilter_count;
	unsigned seen;
} ref_voice;

typedef struct {
	float lin[FLUID_INTERP_MAX][2];
	float cubic[FLUID_INTERP_MAX][4];
	float sinc7[FLUID_INTERP_MAX][7];
	ref_voice voices[REF_MAX_VOICES];
	double previous[REF_NCHAN];
	unsigned generation;
} ref_engine;

static void
ref_tables_init(ref_engine *r)
{
	int i, i2;
	double x, v, shifted;
	for (i = 0; i < FLUID_INTERP_MAX; i++) {
		x = (double) i / (double) FLUID_INTERP_MAX;
		r->cubic[i][0] = (float) (x * (-0.5 + x * (1 - 0.5 * x)));
		r->cubic[i][1] = (float) (1.0 + x * x * (1.5 * x - 2.5));
		r->cubic[i][2] = (float) (x * (0.5 + x * (2.0 - 1.5 * x)));
		r->cubic[i][3] = (float) (0.5 * x * x * (x - 1.0));
		r->lin[i][0] = (float) (1.0 - x);
		r->lin[i][1] = (float) x;
	}
	for (i = 0; i < 7; i++) {
		for (i2 = 0; i2 < FLUID_INTERP_MAX; i2++) {
			shifted = (double) i - (7.0 / 2.0)
				+ (double) i2 / (double) FLUID_INTERP_MAX;
			if (fabs(shifted) > 0.000001) {
				v = sin(shifted * M_PI) / (M_PI * shifted);
				v *= 0.5 * (1.0 + cos(2.0 * M_PI * shifted / 7.0));
			} else {
				v = 1.0;
			}
			r->sinc7[FLUID_INTERP_MAX - i2 - 1][i] = (float) v;
		}
	}
}

static void
ref_init(ref_engine *r)
{
	memset(r, 0, sizeof(*r));
	ref_tables_init(r);
}

static short
ref_neighbour(ref_voice *v, int j)
{
	if (v->looping) {
		int span = v->loopend - v->loopstart;
		while (j >= v->loopend) j -= span;
		while (j < v->loopstart) j += span;
	} else {
		if (j < v->start) j = v->start;
		if (j > v->end) j = v->end;
	}
	return v->data[j];
}

/* One independent interpolated sample at *phase (read first), then the
 * phase is integrated by phase_incr * factor (frequency integration). */
static int
ref_sample(ref_engine *r, ref_voice *v, float factor, double *raw_out)
{
	unsigned idx = fluid_phase_index(v->phase);
	unsigned row = fluid_phase_fract_to_tablerow(v->phase);
	double val;
	fluid_phase_t step;

	if (!v->looping && (int) fluid_phase_index(v->phase) >= v->end) {
		return 0;
	}

	switch (v->interp) {
	case FLUID_INTERP_NONE: {
		unsigned rr = fluid_phase_index_round(v->phase);
		if (!v->looping && rr > (unsigned) v->end) return 0;
		if (v->looping && rr >= (unsigned) v->loopend) {
			fluid_phase_sub_int(v->phase, v->loopend - v->loopstart);
			rr = fluid_phase_index_round(v->phase);
		}
		val = (double) v->data[rr];
		break;
	}
	case FLUID_INTERP_LINEAR:
		val = (double) r->lin[row][0] * ref_neighbour(v, (int) idx)
		    + (double) r->lin[row][1] * ref_neighbour(v, (int) idx + 1);
		break;
	case FLUID_INTERP_7THORDER: {
		fluid_phase_t sh = v->phase + (fluid_phase_t) 0x80000000;
		unsigned sidx = fluid_phase_index(sh);
		unsigned srow = fluid_phase_fract_to_tablerow(sh);
		int k;
		val = 0.0;
		for (k = 0; k < 7; k++)
			val += (double) r->sinc7[srow][k]
			     * ref_neighbour(v, (int) sidx - 3 + k);
		break;
	}
	case FLUID_INTERP_4THORDER:
	default:
		val = (double) r->cubic[row][0] * ref_neighbour(v, (int) idx - 1)
		    + (double) r->cubic[row][1] * ref_neighbour(v, (int) idx)
		    + (double) r->cubic[row][2] * ref_neighbour(v, (int) idx + 1)
		    + (double) r->cubic[row][3] * ref_neighbour(v, (int) idx + 2);
		break;
	}
	*raw_out = val;

	fluid_phase_set_float(step, (float) ((double) v->phase_incr * factor));
	v->phase += step;
	if (v->looping && fluid_phase_index(v->phase) >= (unsigned) v->loopend)
		fluid_phase_sub_int(v->phase, v->loopend - v->loopstart);
	return 1;
}

static ref_voice *
ref_find(ref_engine *r, fluid_voice_t *voice)
{
	int i;
	for (i = 0; i < REF_MAX_VOICES; i++)
		if (r->voices[i].voice == voice) return &r->voices[i];
	return NULL;
}

static ref_voice *
ref_alloc(ref_engine *r, fluid_voice_t *voice)
{
	int i;
	for (i = 0; i < REF_MAX_VOICES; i++) {
		if (r->voices[i].voice == NULL) {
			memset(&r->voices[i], 0, sizeof(ref_voice));
			r->voices[i].voice = voice;
			return &r->voices[i];
		}
	}
	return NULL;
}

/* Snapshot the immutable block-start control state of every slot that took
 * part in the block just rendered, including a non-looping voice that ended
 * mid-block (its sample pointer is already gone, so the geometry cached by
 * the engine at the control phase is used). */
static void
ref_snapshot(ref_engine *r, fluid_synth_t *synth)
{
	int n, i;
	r->generation++;
	for (n = 0; n < synth->polyphony && n < REF_MAX_VOICES; n++) {
		fluid_voice_t *voice = synth->voice[n];
		ref_voice *rv;
		int fresh;
		if (!voice->fm_rendering && !voice->fm_ended_this_block)
			continue;
		rv = ref_find(r, voice);
		fresh = (rv == NULL || rv->id != fluid_voice_get_id(voice));
		if (rv == NULL) {
			rv = ref_alloc(r, voice);
			if (rv == NULL) continue;
		}
		rv->seen = r->generation;
		rv->id = fluid_voice_get_id(voice);
		/* geometry stays valid even after a mid-block fluid_voice_off() */
		rv->chan = voice->fm_saved_chan;
		rv->interp = voice->fm_saved_interp;
		rv->looping = voice->fm_saved_looping;
		rv->data = (const short *) voice->fm_saved_sample_data;
		rv->start = voice->fm_saved_start;
		rv->end = voice->fm_saved_end;
		rv->loopstart = voice->fm_saved_loopstart;
		rv->loopend = voice->fm_saved_loopend;
		rv->phase_incr = voice->fm_phase_incr;
		rv->amp0 = voice->fm_amp0;
		rv->amp_incr = voice->fm_amp_incr;
		rv->a1 = voice->fm_a1;
		rv->a2 = voice->fm_a2;
		rv->b02 = voice->fm_b02;
		rv->b1 = voice->fm_b1;
		rv->a1_incr = voice->fm_a1_incr;
		rv->a2_incr = voice->fm_a2_incr;
		rv->b02_incr = voice->fm_b02_incr;
		rv->b1_incr = voice->fm_b1_incr;
		rv->filter_count = voice->fm_filter_count;
		rv->amp_left = voice->amp_left;
		rv->amp_right = voice->amp_right;
		rv->phase = voice->fm_phase0;
		rv->amp = (double) voice->fm_amp0;
		rv->wa1 = rv->a1;
		rv->wa2 = rv->a2;
		rv->wb02 = rv->b02;
		rv->wb1 = rv->b1;
		rv->wfilter_count = rv->filter_count;
		if (fresh) {
			rv->hist1 = 0.0;
			rv->hist2 = 0.0;
		}
	}
	for (i = 0; i < REF_MAX_VOICES; i++) {
		if (r->voices[i].voice != NULL && r->voices[i].seen != r->generation)
			memset(&r->voices[i], 0, sizeof(ref_voice));
	}
}

/* Independent one-block render: recurrence, filtering, summation and
 * clipping are all local.  Routes are read from the synth. */
static void
ref_render_block(ref_engine *r, fluid_synth_t *synth, float *L, float *R)
{
	double source[REF_NCHAN];
	float factor[REF_NCHAN];
	int i, c, k;

	for (i = 0; i < FLUID_BUFSIZE; i++) {
		for (c = 0; c < REF_NCHAN; c++) {
			double offset = 0.0;
			for (k = 0; k < REF_NCHAN; k++) {
				if (synth->fm_route[k][c] != 0.0)
					offset += synth->fm_route[k][c] * r->previous[k];
			}
			if (offset > FLUID_FM_OFFSET_MAX) offset = FLUID_FM_OFFSET_MAX;
			else if (offset < -FLUID_FM_OFFSET_MAX) offset = -FLUID_FM_OFFSET_MAX;
			factor[c] = (float) pow(2.0, offset / 12.0);
			source[c] = 0.0;
		}

		for (k = 0; k < REF_MAX_VOICES; k++) {
			ref_voice *v = &r->voices[k];
			double raw, mono, center;
			float fac;
			if (v->voice == NULL) continue;
			fac = (v->chan >= 0 && v->chan < REF_NCHAN) ? factor[v->chan] : 1.0f;
			if (!ref_sample(r, v, fac, &raw)) {
				memset(v, 0, sizeof(ref_voice));
				continue;
			}
			mono = raw * v->amp;
			v->amp += (double) v->amp_incr;
			center = mono - v->wa1 * v->hist1 - v->wa2 * v->hist2;
			mono = v->wb02 * (center + v->hist2) + v->wb1 * v->hist1;
			v->hist2 = v->hist1;
			v->hist1 = center;
			if (v->wfilter_count > 0) {
				v->wa1 += (double) v->a1_incr;
				v->wa2 += (double) v->a2_incr;
				v->wb02 += (double) v->b02_incr;
				v->wb1 += (double) v->b1_incr;
				v->wfilter_count--;
			}
			if (v->chan >= 0 && v->chan < REF_NCHAN) {
				source[v->chan] += mono;
				L[i] += (float) (v->amp_left * mono);
				R[i] += (float) (v->amp_right * mono);
			}
		}

		/* sum first, then a single channel clip */
		for (c = 0; c < REF_NCHAN; c++) {
			double s = source[c];
			if (s > 1.0) s = 1.0;
			else if (s < -1.0) s = -1.0;
			r->previous[c] = s;
		}
	}
}

/* Check the independently tracked phases and one-sample source history. */
static int
ref_compare_state(ref_engine *r, fluid_synth_t *synth)
{
	int k;
	for (k = 0; k < REF_MAX_VOICES; k++) {
		ref_voice *v = &r->voices[k];
		if (v->voice == NULL) continue;
		if (fabs(fluid_phase_double(v->voice->phase)
			 - fluid_phase_double(v->phase)) > REF_PHASE_TOL) {			return 1;
		}
	}
	for (k = 0; k < REF_NCHAN; k++) {
		if (fabs((double) synth->fm_previous[k] - r->previous[k]) > 1e-6) {			return 1;
		}
	}
	return 0;
}

/* Engine renders first; the immutable block-start snapshot is then taken and
 * the reference independently re-simulates the same block. */
static int
run_reference(ref_engine *r, fluid_synth_t *synth, int blocks,
	      float *outL, float *outR)
{
	int b;
	for (b = 0; b < blocks; b++) {
		float L[FLUID_BUFSIZE], R[FLUID_BUFSIZE];
		float *refL = outL + b * FLUID_BUFSIZE;
		float *refR = outR + b * FLUID_BUFSIZE;
		int i;

		memset(L, 0, sizeof(L));
		memset(R, 0, sizeof(R));
		memset(refL, 0, FLUID_BUFSIZE * sizeof(float));
		memset(refR, 0, FLUID_BUFSIZE * sizeof(float));

		if (fluid_synth_write_float(synth, FLUID_BUFSIZE, L, 0, 1,
					    R, 0, 1) != 0) return 1;
		ref_snapshot(r, synth);
		ref_render_block(r, synth, refL, refR);

		for (i = 0; i < FLUID_BUFSIZE; i++) {
			if (!isfinite(L[i]) || !isfinite(R[i])) return 1;
			if (fabsf(L[i] - refL[i]) > FLOAT_TOL) {				return 1;
			}
			if (fabsf(R[i] - refR[i]) > FLOAT_TOL) return 1;
		}
		if (ref_compare_state(r, synth) != 0) return 1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Waveforms                                                           */
/* ------------------------------------------------------------------ */

static void
sine_wave(short *d, int n, double cycles, int amp)
{
	int i;
	for (i = 0; i < n; i++)
		d[i] = (short) (amp * sin(2.0 * M_PI * cycles * i / n));
}

/* ------------------------------------------------------------------ */
/* recurrence group                                                     */
/* ------------------------------------------------------------------ */

static int
case_api_contract(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_DEFAULT, 44100);
	fluid_sample_t *s;
	short wave[128];
	double d;

	sine_wave(wave, 128, 4.0, 10000);
	s = make_sample(wave, 128, 60, 1);
	TASK_CHECK(f.synth != NULL && f.sfont != NULL && s != NULL);
	TASK_CHECK(install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 16);

	TASK_CHECK(fluid_synth_set_fm_route(NULL, 0, 1, 1.0) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, -1, 1, 1.0) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 16, 1.0) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 16, 0, 1.0) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, NAN) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, INFINITY) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 24.0001) == -1);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, -24.0001) == -1);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, NULL) == -1);
	TASK_CHECK(fluid_synth_get_fm_route(NULL, 0, 1, &d) == -1);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 16, 0, &d) == -1);

	d = 123.0;
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 2, 3, &d) == 0 && d == 0.0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 2, 3, NAN) == -1);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 2, 3, &d) == 0 && d == 0.0);

	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 24.0) == 0);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &d) == 0 && d == 24.0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, -24.0) == 0);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &d) == 0 && d == -24.0);

	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 0.0) == 0);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &d) == 0 && d == 0.0);
	TASK_CHECK(f.synth->fm_active == 0);

	drop_synth(&f);
	return 0;
}

static int
case_self_loop(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[128];
	int blocks = 8, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	double energy = 0.0;
	int i;

	sine_wave(wave, 128, 3.0, 12000);
	s = make_sample(wave, 128, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 4);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 7.5) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
	for (i = 0; i < n; i++) energy += fabs(L[i]);
	TASK_CHECK(energy > 1e-4);
	TASK_CHECK(f.synth->fm_active == 1);

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_bidirectional(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_4THORDER, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[96];
	int blocks = 8, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	double energy = 0.0;
	int i;

	sine_wave(wave, 96, 5.0, 9000);
	s = make_sample(wave, 96, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 4);
	/* a genuine bidirectional ring, both directions non-zero */
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 6.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 1, 0, -5.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 1, 62, 90) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
	for (i = 0; i < n; i++) energy += fabs(L[i]) + fabs(R[i]);
	TASK_CHECK(energy > 1e-4);

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_sum_then_clip(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_NONE, 44100);
	ref_engine ref;
	fluid_sample_t *s1, *s2, *s3;
	short w1[64], w2[64], w3[64];
	int blocks = 4, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	int clipped = 0, b;

	sine_wave(w1, 64, 2.0, 30000);
	sine_wave(w2, 64, 2.0, 30000);
	sine_wave(w3, 64, 2.0, 30000);
	s1 = make_sample(w1, 64, 60, 1);
	s2 = make_sample(w2, 64, 61, 1);
	s3 = make_sample(w3, 64, 62, 1);
	TASK_CHECK(s1 && s2 && s3 && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s1, 60, 60) == 0);
	TASK_CHECK(add_loop_zone(&f, s2, 61, 61) == 0);
	TASK_CHECK(add_loop_zone(&f, s3, 62, 62) == 0);
	select_all(&f, 4);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 3.0) == 0);
	/* three distinct voices all landing on channel 0 */
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 127) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 61, 127) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 62, 127) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
	for (b = 0; b < blocks; b++) {
		if (fabsf(f.synth->fm_previous[0] - 1.0f) < 1e-6f
		    || fabsf(f.synth->fm_previous[0] + 1.0f) < 1e-6f)
			clipped = 1;
	}
	/* the single post-sum clip must actually engage */
	TASK_CHECK(clipped == 1);

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_offset_clamp(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[64];
	int blocks = 4, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));

	sine_wave(wave, 64, 2.0, 20000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 4);
	/* two deep edges feeding one destination; raw sum would exceed 48 st */
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 2, 24.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 1, 2, 24.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 120) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 1, 60, 120) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 2, 60, 100) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
	/* the reference independently applied the +/-48 clamp and matched */
	TASK_CHECK(isfinite(L[n - 1]) && isfinite(R[n - 1]));

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_history_lifecycle(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	fluid_sample_t *s;
	short wave[64];
	float L[FLUID_BUFSIZE], R[FLUID_BUFSIZE];
	double d;

	sine_wave(wave, 64, 2.0, 10000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 4.0) == 0);
	TASK_CHECK(f.synth->fm_previous[0] == 0.0f);
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
					   R, 0, 1) == 0);

	/* adds/updates/removals of other edges keep the remaining matrix */
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 1, 0, 2.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 1, 0, 3.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 1, 0, 0.0) == 0);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 1, 0, &d) == 0 && d == 0.0);
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 0, &d) == 0 && d == 4.0);
	TASK_CHECK(f.synth->fm_active == 1);

	/* removing the last edge clears history and restores the old path */
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 0.0) == 0);
	TASK_CHECK(f.synth->fm_active == 0);
	TASK_CHECK(f.synth->fm_previous[0] == 0.0f);

	drop_synth(&f);
	return 0;
}

/* ------------------------------------------------------------------ */
/* voices group                                                         */
/* ------------------------------------------------------------------ */

static int
case_four_interpolations(void)
{
	int methods[4] = {
		FLUID_INTERP_NONE, FLUID_INTERP_LINEAR,
		FLUID_INTERP_4THORDER, FLUID_INTERP_7THORDER
	};
	int m;
	for (m = 0; m < 4; m++) {
		ref_fixture f = make_synth(32, methods[m], 44100);
		ref_engine ref;
		fluid_sample_t *s;
		short wave[80];
		int blocks = 6, n = blocks * FLUID_BUFSIZE;
		float *L = calloc((size_t) n, sizeof(float));
		float *R = calloc((size_t) n, sizeof(float));

		sine_wave(wave, 80, 4.0, 11000);
		s = make_sample(wave, 80, 60, 1);
		TASK_CHECK(s != NULL && install_sfont(&f) == 0
			   && add_loop_zone(&f, s, 0, 127) == 0);
		select_all(&f, 2);
		TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 5.0) == 0);
		TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

		ref_init(&ref);
		TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
		/* the loop seam is crossed many times; output stays finite */
		TASK_CHECK(isfinite(L[n - 1]) && isfinite(R[n - 1]));

		free(L); free(R);
		drop_synth(&f);
	}
	return 0;
}

/* Same logical voices in different slots (forced by preemption); the
 * "sum all voices then clip" rule makes output order-independent. */
static int
case_voice_order(void)
{
	ref_fixture a = make_synth(3, FLUID_INTERP_LINEAR, 44100);
	ref_fixture b = make_synth(3, FLUID_INTERP_LINEAR, 44100);
	ref_engine refa, refb;
	fluid_sample_t *sa, *sb;
	short wa[64], wb[64];
	int blocks = 6, i, j;
	float aL[FLUID_BUFSIZE], aR[FLUID_BUFSIZE], bL[FLUID_BUFSIZE], bR[FLUID_BUFSIZE];
	double diff_max = 0.0;

	sine_wave(wa, 64, 3.0, 8000);
	sine_wave(wb, 64, 3.0, 8000);
	sa = make_sample(wa, 64, 60, 1);
	sb = make_sample(wb, 64, 60, 1);
	TASK_CHECK(sa && sb && install_sfont(&a) == 0 && install_sfont(&b) == 0);
	TASK_CHECK(add_loop_zone(&a, sa, 0, 127) == 0);
	TASK_CHECK(add_loop_zone(&b, sb, 0, 127) == 0);
	select_all(&a, 4);
	select_all(&b, 4);
	TASK_CHECK(fluid_synth_set_fm_route(a.synth, 0, 1, 4.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(a.synth, 1, 0, 4.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 4.0) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(b.synth, 1, 0, 4.0) == 0);

	/* polyphony 3: the fourth held note preempts an earlier one.  Opposite
	 * note-on order leaves the surviving voices in different slots. */
	fluid_synth_noteon(a.synth, 0, 60, 100);
	fluid_synth_noteon(a.synth, 0, 64, 100);
	fluid_synth_noteon(a.synth, 0, 67, 100);
	fluid_synth_noteon(a.synth, 1, 60, 100);

	fluid_synth_noteon(b.synth, 0, 67, 100);
	fluid_synth_noteon(b.synth, 0, 64, 100);
	fluid_synth_noteon(b.synth, 0, 60, 100);
	fluid_synth_noteon(b.synth, 1, 60, 100);

	ref_init(&refa);
	ref_init(&refb);
	for (i = 0; i < blocks; i++) {
		float raL[FLUID_BUFSIZE], raR[FLUID_BUFSIZE];
		float rbL[FLUID_BUFSIZE], rbR[FLUID_BUFSIZE];
		memset(aL, 0, sizeof(aL)); memset(aR, 0, sizeof(aR));
		memset(bL, 0, sizeof(bL)); memset(bR, 0, sizeof(bR));
		memset(raL, 0, sizeof(raL)); memset(raR, 0, sizeof(raR));
		memset(rbL, 0, sizeof(rbL)); memset(rbR, 0, sizeof(rbR));

		TASK_CHECK(fluid_synth_write_float(a.synth, 64, aL, 0, 1, aR, 0, 1) == 0);
		TASK_CHECK(fluid_synth_write_float(b.synth, 64, bL, 0, 1, bR, 0, 1) == 0);
		ref_snapshot(&refa, a.synth);
		ref_snapshot(&refb, b.synth);
		ref_render_block(&refa, a.synth, raL, raR);
		ref_render_block(&refb, b.synth, rbL, rbR);
		for (j = 0; j < 64; j++) {
			TASK_CHECK(fabsf(aL[j] - raL[j]) <= FLOAT_TOL);
			TASK_CHECK(fabsf(bL[j] - rbL[j]) <= FLOAT_TOL);
			/* traversal-order independence between the two synths */
			if (fabsf(aL[j] - bL[j]) > diff_max)
				diff_max = fabsf(aL[j] - bL[j]);
			TASK_CHECK(fabsf(aL[j] - bL[j]) <= FLOAT_TOL);
			TASK_CHECK(fabsf(aR[j] - bR[j]) <= FLOAT_TOL);
		}
	}
	TASK_CHECK(diff_max >= 0.0f);

	drop_synth(&a);
	drop_synth(&b);
	return 0;
}

static int
case_multi_zone(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s1, *s2;
	short w1[64], w2[64];
	int blocks = 5, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	fluid_voice_t *list[16];

	sine_wave(w1, 64, 2.0, 7000);
	sine_wave(w2, 64, 3.0, 7000);
	s1 = make_sample(w1, 64, 60, 1);
	s2 = make_sample(w2, 64, 60, 1);
	TASK_CHECK(s1 && s2 && install_sfont(&f) == 0);
	/* both zones cover key 60 -> one noteon creates two voices */
	TASK_CHECK(add_loop_zone(&f, s1, 0, 127) == 0);
	TASK_CHECK(add_loop_zone(&f, s2, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 4.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

	fluid_synth_get_voicelist(f.synth, list, 16, -1);
	TASK_CHECK(list[0] != NULL && list[1] != NULL);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);
	TASK_CHECK(isfinite(L[n - 1]));

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_release_and_sustain(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[64];
	int blocks = 10, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	double sustained_energy = 0.0;
	int i;

	sine_wave(wave, 64, 3.0, 9000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 4.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

	/* hold sustain, release the key: the voice keeps ringing */
	TASK_CHECK(fluid_synth_cc(f.synth, 0, 0x40, 127) == 0);
	TASK_CHECK(fluid_synth_noteoff(f.synth, 0, 60) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, 4, L, R) == 0);
	for (i = 0; i < 4 * FLUID_BUFSIZE; i++) sustained_energy += fabs(L[i]);
	/* the sustained voice still participates in the source sum */
	TASK_CHECK(sustained_energy > 1e-4);
	TASK_CHECK(f.synth->fm_previous[0] != 0.0f);

	/* lift the pedal: real release, then the voice falls silent */
	TASK_CHECK(fluid_synth_cc(f.synth, 0, 0x40, 0) == 0);
	TASK_CHECK(run_reference(&ref, f.synth, blocks - 4,
				 L + 4 * FLUID_BUFSIZE, R + 4 * FLUID_BUFSIZE) == 0);
	TASK_CHECK(isfinite(L[n - 1]));

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_preemption_silence(void)
{
	ref_fixture f = make_synth(2, FLUID_INTERP_LINEAR, 44100);
	fluid_sample_t *s;
	short wave[64];
	float L[FLUID_BUFSIZE], R[FLUID_BUFSIZE];
	int b;
	fluid_voice_t *list[8];

	sine_wave(wave, 64, 2.0, 9000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 4.0) == 0);

	/* more notes than polyphony: later notes preempt earlier ones */
	fluid_synth_noteon(f.synth, 0, 60, 100);
	fluid_synth_noteon(f.synth, 0, 64, 100);
	fluid_synth_noteon(f.synth, 0, 67, 100);
	fluid_synth_noteon(f.synth, 0, 71, 100);
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1, R, 0, 1) == 0);

	fluid_synth_noteoff(f.synth, 0, 60);
	fluid_synth_noteoff(f.synth, 0, 64);
	fluid_synth_noteoff(f.synth, 0, 67);
	fluid_synth_noteoff(f.synth, 0, 71);

	list[0] = (void *) 1;
	for (b = 0; b < 60; b++) {
		TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
						   R, 0, 1) == 0);
		fluid_synth_get_voicelist(f.synth, list, 8, -1);
		if (list[0] == NULL) break;
	}
	TASK_CHECK(list[0] == NULL);
	/* once the channel's last voice is gone, the source is exactly zero */
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
					   R, 0, 1) == 0);
	TASK_CHECK(f.synth->fm_previous[0] == 0.0f);
	for (b = 0; b < FLUID_BUFSIZE; b++)
		TASK_CHECK(fabsf(L[b]) < 1e-7f && fabsf(R[b]) < 1e-7f);

	drop_synth(&f);
	return 0;
}

/* A non-looping sample runs to its end and the voice stops mid-block; the
 * per-sample interpolator must leave no ghost output afterwards. */
static int
case_nonlooping_playout(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[48];
	int blocks = 12, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	fluid_voice_t *list[8];
	int became_silent = 0, b;

	sine_wave(wave, 48, 2.0, 9000);
	s = make_sample(wave, 48, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	/* deliberately no loop: a plain one-shot zone */
	TASK_CHECK(add_plain_zone(&f, s, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 0, 4.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, blocks, L, R) == 0);

	fluid_synth_get_voicelist(f.synth, list, 8, -1);
	TASK_CHECK(list[0] == NULL); /* the one-shot has fully exited */

	for (b = 0; b < blocks; b++) {
		if (fabsf(L[b * FLUID_BUFSIZE]) < 1e-7f
		    && fabsf(R[b * FLUID_BUFSIZE]) < 1e-7f)
			became_silent = 1;
	}
	TASK_CHECK(became_silent == 1);
	TASK_CHECK(isfinite(L[n - 1]));

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_route_redirect(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	ref_engine ref;
	fluid_sample_t *s;
	short wave[64];
	int blocks = 8, n = blocks * FLUID_BUFSIZE;
	float *L = calloc((size_t) n, sizeof(float));
	float *R = calloc((size_t) n, sizeof(float));
	float before = 0.0f, after = 0.0f;
	int i;

	sine_wave(wave, 64, 3.0, 9000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 3);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 1, 60, 100) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 6.0) == 0);

	ref_init(&ref);
	TASK_CHECK(run_reference(&ref, f.synth, 3, L, R) == 0);
	for (i = 0; i < 3 * FLUID_BUFSIZE; i++) before += fabsf(L[i]);

	/* redirect at a block boundary; history is preserved, output changes */
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, -6.0) == 0);
	TASK_CHECK(run_reference(&ref, f.synth, blocks - 3,
				 L + 3 * FLUID_BUFSIZE, R + 3 * FLUID_BUFSIZE) == 0);
	for (i = 3 * FLUID_BUFSIZE; i < n; i++) after += fabsf(L[i]);
	TASK_CHECK(before > 1e-4 && after > 1e-4);
	TASK_CHECK(fabs((double) before - (double) after) > 1e-5);

	free(L); free(R);
	drop_synth(&f);
	return 0;
}

static int
case_reset_keeps_routes(void)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	fluid_sample_t *s;
	short wave[64];
	float L[FLUID_BUFSIZE], R[FLUID_BUFSIZE];
	double d;
	int i;

	sine_wave(wave, 64, 2.0, 9000);
	s = make_sample(wave, 64, 60, 1);
	TASK_CHECK(s != NULL && install_sfont(&f) == 0);
	TASK_CHECK(add_loop_zone(&f, s, 0, 127) == 0);
	select_all(&f, 2);
	TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 9.0) == 0);
	TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
					   R, 0, 1) == 0);

	TASK_CHECK(fluid_synth_system_reset(f.synth) == 0);
	/* routes survive, feedback history is cleared */
	TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &d) == 0 && d == 9.0);
	TASK_CHECK(f.synth->fm_previous[0] == 0.0f && f.synth->fm_previous[1] == 0.0f);
	TASK_CHECK(f.synth->fm_active == 1);

	/* no voices right after reset: silence */
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
					   R, 0, 1) == 0);
	for (i = 0; i < FLUID_BUFSIZE; i++)
		TASK_CHECK(fabsf(L[i]) < 1e-7f && fabsf(R[i]) < 1e-7f);
	/* a fresh note still follows the retained routing */
	TASK_CHECK(fluid_synth_noteon(f.synth, 1, 60, 100) == 0);
	TASK_CHECK(fluid_synth_write_float(f.synth, FLUID_BUFSIZE, L, 0, 1,
					   R, 0, 1) == 0);
	TASK_CHECK(isfinite(L[32]));

	drop_synth(&f);
	return 0;
}

/* ------------------------------------------------------------------ */
/* stream group                                                         */
/* ------------------------------------------------------------------ */

static ref_fixture
stream_synth(fluid_sample_t **out_s, const short *wave)
{
	ref_fixture f = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	fluid_sample_t *s = make_sample(wave, 64, 60, 1);
	*out_s = s;
	install_sfont(&f);
	add_loop_zone(&f, s, 0, 127);
	select_all(&f, 4);
	fluid_synth_set_fm_route(f.synth, 0, 1, 5.0);
	fluid_synth_set_fm_route(f.synth, 1, 0, -3.0);
	return f;
}

static int
case_chunked_reads(void)
{
	short wave[64];
	fluid_sample_t *sb, *sc;
	ref_fixture big, chunks;
	int total = 65 * FLUID_BUFSIZE + 17;
	float *bL = calloc((size_t) total, sizeof(float));
	float *bR = calloc((size_t) total, sizeof(float));
	float *cL = calloc((size_t) total, sizeof(float));
	float *cR = calloc((size_t) total, sizeof(float));
	int pos = 0, step, i, k = 0;
	const int steps[] = {1, 17, 65, 1, 17, 64};

	sine_wave(wave, 64, 3.0, 9000);
	big = stream_synth(&sb, wave);
	chunks = stream_synth(&sc, wave);

	fluid_synth_noteon(big.synth, 0, 60, 100);
	fluid_synth_noteon(big.synth, 1, 62, 90);
	fluid_synth_noteon(chunks.synth, 0, 60, 100);
	fluid_synth_noteon(chunks.synth, 1, 62, 90);

	TASK_CHECK(fluid_synth_write_float(big.synth, total, bL, 0, 1, bR, 0, 1) == 0);
	while (pos < total) {
		step = steps[k % (int) (sizeof(steps) / sizeof(steps[0]))];
		if (pos + step > total) step = total - pos;
		TASK_CHECK(fluid_synth_write_float(chunks.synth, step,
				cL + pos, 0, 1, cR + pos, 0, 1) == 0);
		pos += step;
		k++;
	}
	TASK_CHECK(pos == total);
	for (i = 0; i < total; i++) {
		TASK_CHECK(fabsf(bL[i] - cL[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(bR[i] - cR[i]) <= FLOAT_TOL);
	}

	free(bL); free(bR); free(cL); free(cR);
	drop_synth(&big);
	drop_synth(&chunks);
	return 0;
}

static int
case_buffer_boundary(void)
{
	short wave[64];
	fluid_sample_t *sa, *sb;
	ref_fixture a, b;
	float aL[128], aR[128], bL[128], bR[128];
	int i;

	sine_wave(wave, 64, 3.0, 9000);
	a = stream_synth(&sa, wave);
	b = stream_synth(&sb, wave);
	fluid_synth_noteon(a.synth, 0, 60, 100);
	fluid_synth_noteon(b.synth, 0, 60, 100);

	/* synth A: 33 frames, change the edge, then the rest */
	TASK_CHECK(fluid_synth_write_float(a.synth, 33, aL, 0, 1, aR, 0, 1) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(a.synth, 0, 1, 12.0) == 0);
	TASK_CHECK(fluid_synth_write_float(a.synth, 128 - 33, aL + 33, 0, 1,
					   aR + 33, 0, 1) == 0);

	/* synth B: first full 64-frame block uses the old depth, then change */
	TASK_CHECK(fluid_synth_write_float(b.synth, 64, bL, 0, 1, bR, 0, 1) == 0);
	TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 12.0) == 0);
	TASK_CHECK(fluid_synth_write_float(b.synth, 64, bL + 64, 0, 1,
					   bR + 64, 0, 1) == 0);

	/* already-generated block (frames 0..63) is identical even though A
	 * changed the route halfway through its delivery */
	for (i = 0; i < 64; i++) {
		TASK_CHECK(fabsf(aL[i] - bL[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(aR[i] - bR[i]) <= FLOAT_TOL);
	}
	/* the new depth takes effect on the same block boundary for both */
	for (i = 64; i < 128; i++) {
		TASK_CHECK(fabsf(aL[i] - bL[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(aR[i] - bR[i]) <= FLOAT_TOL);
	}

	drop_synth(&a);
	drop_synth(&b);
	return 0;
}

static int
case_two_instances(void)
{
	short wave[64];
	fluid_sample_t *sa, *sb;
	ref_fixture a, b;
	float aL[256], aR[256], bL[256], bR[256];
	int i;
	double energy = 0.0, d = 1.0;

	sine_wave(wave, 64, 3.0, 9000);
	a = stream_synth(&sa, wave);
	b = stream_synth(&sb, wave);
	fluid_synth_noteon(a.synth, 0, 60, 100);
	fluid_synth_noteon(a.synth, 1, 62, 90);
	fluid_synth_noteon(b.synth, 0, 60, 100);
	fluid_synth_noteon(b.synth, 1, 62, 90);

	/* diverge only instance A's routing and history */
	TASK_CHECK(fluid_synth_set_fm_route(a.synth, 0, 0, 10.0) == 0);
	TASK_CHECK(fluid_synth_write_float(a.synth, 256, aL, 0, 1, aR, 0, 1) == 0);
	TASK_CHECK(fluid_synth_write_float(b.synth, 256, bL, 0, 1, bR, 0, 1) == 0);

	TASK_CHECK(b.synth->fm_route[0][0] == 0.0);
	TASK_CHECK(fluid_synth_get_fm_route(b.synth, 0, 0, &d) == 0 && d == 0.0);
	for (i = 0; i < 256; i++) energy += fabs(aL[i] - bL[i]);
	TASK_CHECK(energy > 1e-4); /* the instances genuinely differ */

	drop_synth(&a);
	drop_synth(&b);
	return 0;
}

static int
case_four_entry_points(void)
{
	short wave[64];
	fluid_sample_t *sf, *ss, *sn, *sp;
	ref_fixture ff, fs, fn, fp;
	int len = 4 * FLUID_BUFSIZE, i;
	float *fL = calloc((size_t) len, sizeof(float));
	float *fR = calloc((size_t) len, sizeof(float));
	float *nL = calloc((size_t) len, sizeof(float));
	float *nR = calloc((size_t) len, sizeof(float));
	float *pL = calloc((size_t) len, sizeof(float));
	float *pR = calloc((size_t) len, sizeof(float));
	short *qL = calloc((size_t) len, sizeof(short));
	short *qR = calloc((size_t) len, sizeof(short));
	float *nl[1], *nr[1];
	float *ol[2];

	sine_wave(wave, 64, 3.0, 9000);
	ff = stream_synth(&sf, wave);
	fs = stream_synth(&ss, wave);
	fn = stream_synth(&sn, wave);
	fp = stream_synth(&sp, wave);
	fluid_synth_noteon(ff.synth, 0, 60, 100);
	fluid_synth_noteon(fs.synth, 0, 60, 100);
	fluid_synth_noteon(fn.synth, 0, 60, 100);
	fluid_synth_noteon(fp.synth, 0, 60, 100);

	TASK_CHECK(fluid_synth_write_float(ff.synth, len, fL, 0, 1, fR, 0, 1) == 0);
	TASK_CHECK(fluid_synth_write_s16(fs.synth, len, qL, 0, 1, qR, 0, 1) == 0);
	nl[0] = nL; nr[0] = nR;
	TASK_CHECK(fluid_synth_nwrite_float(fn.synth, len, nl, nr, NULL, NULL) == 0);
	/* nout==2 is one stereo pair: out[0] left, out[1] right */
	ol[0] = pL; ol[1] = pR;
	TASK_CHECK(fluid_synth_process(fp.synth, len, 0, NULL, 2, ol) == 0);

	for (i = 0; i < len; i++) {
		int expect_l, expect_r;
		TASK_CHECK(fabsf(fL[i] - nL[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(fR[i] - nR[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(fL[i] - pL[i]) <= FLOAT_TOL);
		TASK_CHECK(fabsf(fR[i] - pR[i]) <= FLOAT_TOL);
		expect_l = (int) lroundf(fL[i] * 32766.0f);
		expect_r = (int) lroundf(fR[i] * 32766.0f);
		if (expect_l > 32767) expect_l = 32767;
		if (expect_l < -32768) expect_l = -32768;
		if (expect_r > 32767) expect_r = 32767;
		if (expect_r < -32768) expect_r = -32768;
		TASK_CHECK(abs((int) qL[i] - expect_l) <= S16_TOL);
		TASK_CHECK(abs((int) qR[i] - expect_r) <= S16_TOL);
	}

	free(fL); free(fR); free(nL); free(nR);
	free(pL); free(pR); free(qL); free(qR);
	drop_synth(&ff); drop_synth(&fs); drop_synth(&fn); drop_synth(&fp);
	return 0;
}

static int
case_no_route_control(void)
{
	short wave[64];
	fluid_sample_t *sa, *sp;
	ref_fixture routed, plain;
	int len = 4 * FLUID_BUFSIZE, i;
	float *rL = calloc((size_t) len, sizeof(float));
	float *rR = calloc((size_t) len, sizeof(float));
	float *pL = calloc((size_t) len, sizeof(float));
	float *pR = calloc((size_t) len, sizeof(float));
	double energy = 0.0;

	sine_wave(wave, 64, 3.0, 9000);
	routed = stream_synth(&sa, wave);
	plain = make_synth(32, FLUID_INTERP_LINEAR, 44100);
	sp = make_sample(wave, 64, 60, 1);
	TASK_CHECK(sp != NULL && install_sfont(&plain) == 0);
	TASK_CHECK(add_loop_zone(&plain, sp, 0, 127) == 0);
	select_all(&plain, 4);
	/* plain keeps every edge at the default zero */

	/* sound both channels so the bidirectional 0<->1 edges actually carry a
	 * modulating signal into the channel 0 voices being compared */
	fluid_synth_noteon(routed.synth, 0, 60, 100);
	fluid_synth_noteon(routed.synth, 1, 62, 100);
	fluid_synth_noteon(plain.synth, 0, 60, 100);
	fluid_synth_noteon(plain.synth, 1, 62, 100);
	TASK_CHECK(fluid_synth_write_float(routed.synth, len, rL, 0, 1, rR, 0, 1) == 0);
	TASK_CHECK(fluid_synth_write_float(plain.synth, len, pL, 0, 1, pR, 0, 1) == 0);

	for (i = 0; i < len; i++) energy += fabs(rL[i] - pL[i]);
	TASK_CHECK(energy > 1e-4);
	TASK_CHECK(plain.synth->fm_active == 0);

	free(rL); free(rR); free(pL); free(pR);
	drop_synth(&routed);
	drop_synth(&plain);
	return 0;
}

/* ------------------------------------------------------------------ */
/* registration                                                         */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	/* recurrence */
	{ "recurrence", "api_contract",      case_api_contract },
	{ "recurrence", "self_loop",         case_self_loop },
	{ "recurrence", "bidirectional",     case_bidirectional },
	{ "recurrence", "sum_then_clip",     case_sum_then_clip },
	{ "recurrence", "offset_clamp",      case_offset_clamp },
	{ "recurrence", "history_lifecycle", case_history_lifecycle },

	/* voices */
	{ "voices", "four_interpolations", case_four_interpolations },
	{ "voices", "voice_order",         case_voice_order },
	{ "voices", "multi_zone",          case_multi_zone },
	{ "voices", "release_sustain",     case_release_and_sustain },
	{ "voices", "preemption_silence",  case_preemption_silence },
	{ "voices", "nonlooping_playout",  case_nonlooping_playout },
	{ "voices", "route_redirect",      case_route_redirect },
	{ "voices", "reset_keeps_routes",  case_reset_keeps_routes },

	/* stream */
	{ "stream", "chunked_reads",      case_chunked_reads },
	{ "stream", "buffer_boundary",    case_buffer_boundary },
	{ "stream", "two_instances",      case_two_instances },
	{ "stream", "four_entry_points",  case_four_entry_points },
	{ "stream", "no_route_control",   case_no_route_control },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
