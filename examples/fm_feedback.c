/*
 * examples/fm_feedback.c
 *
 * Audio-rate FM feedback example for FluidLite.
 *
 * It builds a small in-memory (RAM) soundfont entirely from generated
 * sample data, configures a bidirectional FM ring between MIDI channels 0
 * and 1, and renders the result to a raw stereo little-endian float32
 * file given on the command line (no audio device is opened).
 *
 * Signal model used by fluid_synth_set_fm_route():
 *
 *   - The FM source of a voice is its mono signal taken AFTER sample
 *     interpolation, the amplitude envelope and the low-pass filter, but
 *     BEFORE the stereo pan and the reverb/chorus sends.  All voices of a
 *     channel are summed and the sum is clipped to [-1, 1].
 *
 *   - Each destination channel d receives, for every output sample, the
 *     pitch offset  offset_d = clamp(sum_s depth[s][d] * prev[s], -48, 48)
 *     in semitones, where prev[s] is the source value of the PREVIOUS
 *     output sample.  The voice phase increment is then multiplied by
 *     2^(offset_d/12), so the frequency (not the table position) is
 *     integrated sample by sample.
 *
 *   - Because prev[] is the previous sample, every edge - including the
 *     self loop and this bidirectional 0 <-> 1 ring - delays by exactly one
 *     output sample.  A zero depth removes an edge; removing the last edge
 *     restores the ordinary non-FM synthesis path.
 *
 * Build (see task_support/run.sh):
 *   cc -std=c99 -Iinclude -I. examples/fm_feedback.c -lfluidlite -lm
 */

#include "fluidlite.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE   44100
#define N_FRAMES      512          /* >= 256, two internal 64-frame blocks */
#define WAVE_FRAMES   128
#define POLYPHONY     16

/* Little-endian float32 writer (the build targets are little-endian). */
static int
write_float_le(FILE *fp, float v)
{
	unsigned char b[4];
	unsigned u;
	memcpy(&u, &v, sizeof(u));
	b[0] = (unsigned char) (u & 0xff);
	b[1] = (unsigned char) ((u >> 8) & 0xff);
	b[2] = (unsigned char) ((u >> 16) & 0xff);
	b[3] = (unsigned char) ((u >> 24) & 0xff);
	return fwrite(b, 1, 4, fp) == 4 ? 0 : -1;
}

int
main(int argc, char **argv)
{
	short wave[WAVE_FRAMES];
	fluid_settings_t *settings = NULL;
	fluid_synth_t *synth = NULL;
	fluid_sfont_t *sfont = NULL;
	fluid_sample_t *sample = NULL;
	fluid_ramsfont_t *ram = NULL;
	float *left = NULL, *right = NULL;
	FILE *fp = NULL;
	int i, sfont_id, nonzero;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <output-f32-raw>\n", argv[0]);
		return 1;
	}

	for (i = 0; i < WAVE_FRAMES; i++)
		wave[i] = (short) (10000.0 * sin(2.0 * M_PI * 4.0 * i / WAVE_FRAMES));

	settings = new_fluid_settings();
	if (settings == NULL) return 1;
	fluid_settings_setnum(settings, "synth.sample-rate", SAMPLE_RATE);
	fluid_settings_setnum(settings, "synth.gain", 0.25);
	fluid_settings_setint(settings, "synth.polyphony", POLYPHONY);

	synth = new_fluid_synth(settings);
	if (synth == NULL) goto fail;
	fluid_synth_set_reverb_on(synth, 0);
	fluid_synth_set_chorus_on(synth, 0);
	fluid_synth_set_interp_method(synth, -1, FLUID_INTERP_4THORDER);

	sfont = fluid_ramsfont_create_sfont();
	if (sfont == NULL) goto fail;
	sample = new_fluid_ramsample();
	if (sample == NULL) goto fail;
	/* copy_data=1: the RAM font copies and owns the waveform */
	if (fluid_sample_set_sound_data(sample, wave, WAVE_FRAMES, 1, 60) != 0)
		goto fail;

	ram = (fluid_ramsfont_t *) sfont->data;
	if (fluid_ramsfont_add_izone(ram, 0, 0, sample, 0, 127) != 0) goto fail;
	if (fluid_ramsfont_izone_set_loop(ram, 0, 0, sample, 1, 0, -1) != 0)
		goto fail;

	sfont_id = fluid_synth_add_sfont(synth, sfont);
	if (sfont_id < 0) goto fail;
	if (fluid_synth_program_select(synth, 0, sfont_id, 0, 0) != 0) goto fail;
	if (fluid_synth_program_select(synth, 1, sfont_id, 0, 0) != 0) goto fail;

	/* Bidirectional audio-rate ring, one-sample delay on both edges. */
	if (fluid_synth_set_fm_route(synth, 0, 1, 7.0) != 0) goto fail;
	if (fluid_synth_set_fm_route(synth, 1, 0, -5.0) != 0) goto fail;

	if (fluid_synth_noteon(synth, 0, 60, 110) != 0) goto fail;
	if (fluid_synth_noteon(synth, 1, 64, 100) != 0) goto fail;

	left = (float *) calloc(N_FRAMES, sizeof(float));
	right = (float *) calloc(N_FRAMES, sizeof(float));
	if (left == NULL || right == NULL) goto fail;

	if (fluid_synth_write_float(synth, N_FRAMES, left, 0, 1,
				    right, 0, 1) != 0) goto fail;

	nonzero = 0;
	for (i = 0; i < N_FRAMES; i++) {
		if (left[i] != 0.0f || right[i] != 0.0f) nonzero = 1;
		if (!isfinite(left[i]) || !isfinite(right[i])) goto fail;
	}
	if (!nonzero) {
		fprintf(stderr, "rendered silence\n");
		goto fail;
	}

	fp = fopen(argv[1], "wb");
	if (fp == NULL) {
		fprintf(stderr, "cannot open %s\n", argv[1]);
		goto fail;
	}
	for (i = 0; i < N_FRAMES; i++) {
		if (write_float_le(fp, left[i]) != 0) goto fail;
		if (write_float_le(fp, right[i]) != 0) goto fail;
	}
	if (fclose(fp) != 0) goto fail;

	free(left);
	free(right);
	delete_fluid_synth(synth);
	delete_fluid_settings(settings);
	printf("wrote %d stereo float32 frames to %s\n", N_FRAMES, argv[1]);
	return 0;

fail:
	if (fp != NULL) fclose(fp);
	free(left);
	free(right);
	if (synth != NULL) delete_fluid_synth(synth);
	if (settings != NULL) delete_fluid_settings(settings);
	return 1;
}
