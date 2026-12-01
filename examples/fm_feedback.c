/*
 * examples/fm_feedback.c
 *
 * FluidLite FM feedback routing example.
 *
 * It builds a small RAM SoundFont (a C-generated looping waveform), opens
 * no audio device, configures a BIDIRECTIONAL FM route between MIDI
 * channels 0 and 1, plays one note on each channel and renders several
 * hundred frames of stereo float32 PCM to the path given on the command
 * line. The output file is raw, interleaved, little-endian float32
 * (L,R,L,R,...).
 *
 * Signal tap and one-frame delay (see include/fluidsynth/synth.h):
 *   For every output frame the router first derives the target semitone
 *   offsets from the PREVIOUS frame's merged channel source values. A
 *   voice's source value is the mono sample AFTER sample interpolation,
 *   the amplitude envelope and the low-pass filter, but BEFORE panning and
 *   before the reverb/chorus sends. All active voices of one source
 *   channel are summed and the sum is clamped to [-1,1]. The target
 *   voice's per-frame phase step is its normal phase increment multiplied
 *   by 2^(offset/12); the current phase is sampled first and the phase is
 *   advanced afterwards (frequency integration, not a table-position
 *   jump). The freshly merged source values become the previous frame for
 *   the next frame, so every edge - including self loops and the two
 *   directions of this example - is delayed by exactly one output frame.
 *   The wet reverb/chorus signal never enters the FM source.
 *
 * Usage: fm_feedback <output-f32-path>
 * Exit status: 0 on success, non-zero on failure.
 */

#include "fluidlite.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXAMPLE_SAMPLE_FRAMES 256
#define EXAMPLE_RENDER_FRAMES 2048

/* Serialize a float as four little-endian bytes. */
static void
put_le_f32 (unsigned char *out, float x)
{
  uint32_t u;
  memcpy (&u, &x, sizeof (u));
  out[0] = (unsigned char) (u & 0xffu);
  out[1] = (unsigned char) ((u >> 8) & 0xffu);
  out[2] = (unsigned char) ((u >> 16) & 0xffu);
  out[3] = (unsigned char) ((u >> 24) & 0xffu);
}

int
main (int argc, char **argv)
{
  const char *path;
  fluid_settings_t *settings = NULL;
  fluid_synth_t *synth = NULL;
  fluid_sfont_t *sfont = NULL;
  fluid_sample_t *sample = NULL;
  fluid_ramsfont_t *ramsfont = NULL;
  short *wave = NULL;
  float *left = NULL;
  float *right = NULL;
  unsigned char *blob = NULL;
  FILE *fp = NULL;
  int sfont_id;
  int i;
  double energy = 0.0;
  int rc = 1;

  if (argc != 2) {
    fprintf (stderr, "usage: %s <output-f32-path>\n", argv[0]);
    return 2;
  }
  path = argv[1];

  settings = new_fluid_settings ();
  if (settings == NULL) {
    fprintf (stderr, "fm_feedback: cannot create settings\n");
    goto done;
  }
  fluid_settings_setnum (settings, "synth.sample-rate", 44100.0);
  fluid_settings_setnum (settings, "synth.gain", 0.5);
  fluid_settings_setint (settings, "synth.polyphony", 32);

  synth = new_fluid_synth (settings);
  if (synth == NULL) {
    fprintf (stderr, "fm_feedback: cannot create synth\n");
    goto done;
  }
  /* Keep the example output dry and deterministic; the FM tap is taken
   * before the effect sends regardless. */
  fluid_synth_set_reverb_on (synth, 0);
  fluid_synth_set_chorus_on (synth, 0);

  /* C-generated RAM waveform: a warm two-tone periodic wave, exactly four
   * periods over EXAMPLE_SAMPLE_FRAMES so the loop seam is clean. */
  wave = (short *) malloc (EXAMPLE_SAMPLE_FRAMES * sizeof (short));
  if (wave == NULL) {
    fprintf (stderr, "fm_feedback: out of memory\n");
    goto done;
  }
  for (i = 0; i < EXAMPLE_SAMPLE_FRAMES; i++) {
    double t = 2.0 * M_PI * (double) i / 64.0;
    double v = 9000.0 * sin (t) + 2500.0 * sin (2.0 * t);
    if (v > 32767.0) v = 32767.0;
    if (v < -32768.0) v = -32768.0;
    wave[i] = (short) v;
  }

  sfont = fluid_ramsfont_create_sfont ();
  if (sfont == NULL) {
    fprintf (stderr, "fm_feedback: cannot create RAM soundfont\n");
    goto done;
  }
  ramsfont = (fluid_ramsfont_t *) sfont->data;

  sample = new_fluid_ramsample ();
  if (sample == NULL) {
    fprintf (stderr, "fm_feedback: cannot create RAM sample\n");
    goto done;
  }
  /* copy_data=1: the library keeps its own copy with loop margins. */
  if (fluid_sample_set_sound_data (sample, wave, EXAMPLE_SAMPLE_FRAMES, 1, 60)
      != 0) {
    fprintf (stderr, "fm_feedback: set_sound_data failed\n");
    goto done;
  }
  if (fluid_ramsfont_add_izone (ramsfont, 0, 0, sample, 0, 127) != 0) {
    fprintf (stderr, "fm_feedback: add_izone failed\n");
    goto done;
  }
  /* Loop the whole sample: offsets 0/0 place the loop on the copied
   * waveform boundaries. */
  if (fluid_ramsfont_izone_set_loop (ramsfont, 0, 0, sample, 1, 0.0f, 0.0f)
      != 0) {
    fprintf (stderr, "fm_feedback: set_loop failed\n");
    goto done;
  }

  sfont_id = fluid_synth_add_sfont (synth, sfont);
  if (sfont_id < 0) {
    fprintf (stderr, "fm_feedback: add_sfont failed\n");
    goto done;
  }
  sfont = NULL; /* owned by the synth now */

  if (fluid_synth_program_select (synth, 0, sfont_id, 0, 0) != 0
      || fluid_synth_program_select (synth, 1, sfont_id, 0, 0) != 0) {
    fprintf (stderr, "fm_feedback: program_select failed\n");
    goto done;
  }

  /* Bidirectional FM feedback: channel 0 modulates channel 1's rate by
   * +5 semitones and channel 1 modulates channel 0's rate by -4. Both
   * edges carry the mandatory one-frame delay. */
  if (fluid_synth_set_fm_route (synth, 0, 1, 5.0) != 0
      || fluid_synth_set_fm_route (synth, 1, 0, -4.0) != 0) {
    fprintf (stderr, "fm_feedback: set_fm_route failed\n");
    goto done;
  }
  {
    double d01 = 0.0, d10 = 0.0;
    if (fluid_synth_get_fm_route (synth, 0, 1, &d01) != 0
	|| fluid_synth_get_fm_route (synth, 1, 0, &d10) != 0
	|| fabs (d01 - 5.0) > 1e-12 || fabs (d10 + 4.0) > 1e-12) {
      fprintf (stderr, "fm_feedback: get_fm_route round-trip failed\n");
      goto done;
    }
  }

  if (fluid_synth_noteon (synth, 0, 60, 110) != 0
      || fluid_synth_noteon (synth, 1, 67, 100) != 0) {
    fprintf (stderr, "fm_feedback: noteon failed\n");
    goto done;
  }

  left = (float *) malloc (EXAMPLE_RENDER_FRAMES * sizeof (float));
  right = (float *) malloc (EXAMPLE_RENDER_FRAMES * sizeof (float));
  blob = (unsigned char *) malloc ((size_t) EXAMPLE_RENDER_FRAMES * 2
				   * 4 * sizeof (unsigned char));
  if (left == NULL || right == NULL || blob == NULL) {
    fprintf (stderr, "fm_feedback: output buffers out of memory\n");
    goto done;
  }

  if (fluid_synth_write_float (synth, EXAMPLE_RENDER_FRAMES,
			       left, 0, 1, right, 0, 1) != 0) {
    fprintf (stderr, "fm_feedback: write_float failed\n");
    goto done;
  }

  for (i = 0; i < EXAMPLE_RENDER_FRAMES; i++) {
    float l = left[i];
    float r = right[i];
    if (!isfinite (l) || !isfinite (r)) {
      fprintf (stderr, "fm_feedback: non-finite PCM at frame %d\n", i);
      goto done;
    }
    energy += (double) l * l + (double) r * r;
    put_le_f32 (blob + (size_t) (2 * i) * 4, l);
    put_le_f32 (blob + (size_t) (2 * i + 1) * 4, r);
  }
  if (energy <= 1e-8) {
    fprintf (stderr, "fm_feedback: output is silent (energy=%.9g)\n", energy);
    goto done;
  }

  fp = fopen (path, "wb");
  if (fp == NULL) {
    fprintf (stderr, "fm_feedback: cannot open %s for writing\n", path);
    goto done;
  }
  if (fwrite (blob, 1, (size_t) EXAMPLE_RENDER_FRAMES * 2 * 4, fp)
      != (size_t) EXAMPLE_RENDER_FRAMES * 2 * 4) {
    fprintf (stderr, "fm_feedback: short write to %s\n", path);
    goto done;
  }
  if (fclose (fp) != 0) {
    fp = NULL;
    fprintf (stderr, "fm_feedback: close failed for %s\n", path);
    goto done;
  }
  fp = NULL;

  printf ("FM_FEEDBACK_OK frames=%d stereo_f32=%s energy=%.9g routes=0->1:+5 "
	  "1->0:-4\n", EXAMPLE_RENDER_FRAMES, path, energy);
  rc = 0;

done:
  if (fp != NULL) fclose (fp);
  free (blob);
  free (left);
  free (right);
  free (wave);
  /* On success the RAM sfont (and its sample) is owned by the synth and is
   * released by delete_fluid_synth(). On the early failure paths the
   * process exits with a non-zero status and the OS reclaims the rest. */
  if (synth != NULL) delete_fluid_synth (synth);
  if (settings != NULL) delete_fluid_settings (settings);
  return rc;
}
