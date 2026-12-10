/*
  Copyright (C) 2005-2009 Matthew Davies and Paul Brossier <piem@aubio.org>

  This file is part of aubio.

  aubio is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  aubio is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with aubio.  If not, see <http://www.gnu.org/licenses/>.

*/

#include "aubio_priv.h"
#include "fvec.h"
#include "cvec.h"
#include "mathutils.h"
#include "spectral/fft.h"
#include "tempo/beattracking.h"

/** define to 1 to print out tracking difficulties */
#define AUBIO_BEAT_WARNINGS 0

/** number of recent period observations kept for the median filter */
#define AUBIO_BEAT_HIST 6
/** tempo search range, in beats per minute */
#define AUBIO_BEAT_TEMPO_MIN 55.
#define AUBIO_BEAT_TEMPO_MAX 200.
/** raw observation at double the tracked period is accepted as an octave
 * correction only when its autocorrelation energy exceeds this fraction of
 * the energy at the tracked period, for AUBIO_BEAT_SUB_CONFIRM frames */
#define AUBIO_BEAT_SUB_RATIO 1.35
#define AUBIO_BEAT_SUB_CONFIRM 3
/** continuity thresholds, as fractions of the tracked period */
#define AUBIO_BEAT_OCT_UP 1.78
#define AUBIO_BEAT_OCT_DOWN 0.56
/** number of harmonics summed to score a candidate period */
#define AUBIO_BEAT_NHARM 4

struct _aubio_beattracking_t
{
  uint_t hop_size;       /** length of one tempo detection function sample, in audio samples */
  uint_t samplerate;     /** samplerate of the original signal */
  uint_t winlen;         /** length of the detection function frame */
  uint_t step;           /** hop between two beat tracking frames */
  uint_t tau_lo;         /** shortest searched beat period, in df samples */
  uint_t tau_hi;         /** longest searched beat period, in df samples */
  fvec_t *dfwv;          /** exponential weighting for beat alignment */
  fvec_t *dfrev;         /** reversed, weighted detection function */
  fvec_t *acf;           /** biased autocorrelation of the current frame */
  fvec_t *phout;         /** comb filter output used to locate the phase */
  aubio_fft_t * fft;     /** FFT used for the fast autocorrelation */
  uint_t fft_size;       /** FFT length, at least twice winlen */
  fvec_t *fft_in;        /** zero-padded detection function */
  fvec_t *fft_out;       /** inverse FFT output */
  cvec_t *spectrum;      /** power spectrum */
  smpl_t rayparam;       /** Rayleigh parameter, kept for the df weighting */
  smpl_t lastbeat;       /** last emitted beat, in df samples */
  smpl_t bp;             /** current beat period, in df samples */
  smpl_t hist[AUBIO_BEAT_HIST]; /** recent raw period observations */
  uint_t hist_n;         /** number of observations stored so far */
  uint_t upcnt;          /** consecutive octave-up evidence counter */
};

/** linear interpolation of a vector at a fractional position */
static smpl_t
aubio_beattracking_interp (const fvec_t * v, smpl_t pos)
{
  if (pos <= 0.) return v->data[0];
  if (pos >= (smpl_t)(v->length - 1)) return v->data[v->length - 1];
  uint_t i = (uint_t) FLOOR (pos);
  smpl_t frac = pos - (smpl_t) i;
  return v->data[i] * (1. - frac) + v->data[i + 1] * frac;
}

/** biased autocorrelation through the FFT:

  \f$ acf(\tau) = \frac{1}{N-\tau}\sum_{j=0}^{N-\tau-1} x_j x_{j+\tau} \f$

  i.e. the same normalization as aubio_autocorr, but in O(N log N). */
static void
aubio_beattracking_autocorr (aubio_beattracking_t * bt, const fvec_t * df)
{
  uint_t i;
  const uint_t n = bt->winlen;
  fvec_zeros (bt->fft_in);
  for (i = 0; i < n; i++) bt->fft_in->data[i] = df->data[i];
  aubio_fft_do (bt->fft, bt->fft_in, bt->spectrum);
  for (i = 0; i < bt->spectrum->length; i++) {
    bt->spectrum->norm[i] = SQR (bt->spectrum->norm[i]);
    bt->spectrum->phas[i] = 0.;
  }
  aubio_fft_rdo (bt->fft, bt->spectrum, bt->fft_out);
  for (i = 0; i < n; i++) {
    bt->acf->data[i] = bt->fft_out->data[i] / (smpl_t)(n - i);
  }
}

/** score a candidate period by summing its positive harmonic lags */
static smpl_t
aubio_beattracking_score (const aubio_beattracking_t * bt, smpl_t period)
{
  smpl_t score = 0.;
  uint_t h;
  for (h = 1; h <= AUBIO_BEAT_NHARM; h++) {
    smpl_t t = period * (smpl_t) h;
    if (t >= (smpl_t)(bt->winlen - 1)) break;
    smpl_t v = aubio_beattracking_interp (bt->acf, t);
    if (v > 0.) score += v / (smpl_t) h;
  }
  return score;
}

/** estimate the raw beat period of the current frame from the autocorrelation */
static smpl_t
aubio_beattracking_period (aubio_beattracking_t * bt)
{
  uint_t i;
  smpl_t best = 0., best_score = 0.;
  /* local maxima of the autocorrelation inside the tempo range are the
   * candidate periods; the biased acf is symmetric and positive at lag 0,
   * so restricting the search also removes the zero-lag and octave-out-of-
   * range peaks */
  for (i = bt->tau_lo; i <= bt->tau_hi; i++) {
    if (bt->acf->data[i] <= 0.) continue;
    if (bt->acf->data[i] < bt->acf->data[i - 1]) continue;
    if (i < bt->tau_hi && bt->acf->data[i] < bt->acf->data[i + 1]) continue;
    smpl_t period = fvec_quadratic_peak_pos (bt->acf, i);
    smpl_t score = aubio_beattracking_score (bt, period);
    if (score > best_score) {
      best_score = score;
      best = period;
    }
  }
  return best;
}

/** fold a raw observation onto the current octave and run the one-directional
 * octave-up escape hatch, then smooth it with a median plus an EMA */
static smpl_t
aubio_beattracking_track (aubio_beattracking_t * bt, smpl_t rp)
{
  uint_t i, j, k;
  smpl_t bp = bt->bp;
  smpl_t orig_rp = rp;
  uint_t folded_down = 0;

  if (bp > 0.) {
    while (rp > AUBIO_BEAT_OCT_UP * bp && rp / 2. >= (smpl_t) bt->tau_lo) {
      rp /= 2.;
      folded_down = 1;
    }
    while (rp < AUBIO_BEAT_OCT_DOWN * bp
        && rp * 2. <= (smpl_t) bt->tau_hi) {
      rp *= 2.;
    }
  }

  /* a constant double-period observation (e.g. strong half-beat
   * subdivisions) is allowed to double the tracked period, but only after
   * several consecutive frames of clearly dominant lag energy */
  if (folded_down && orig_rp <= (smpl_t) bt->tau_hi) {
    smpl_t v1 = aubio_beattracking_interp (bt->acf, bp);
    smpl_t v2 = aubio_beattracking_interp (bt->acf, orig_rp);
    if (v1 > 0. && v2 > AUBIO_BEAT_SUB_RATIO * v1) {
      bt->upcnt++;
    } else {
      bt->upcnt = 0;
    }
    if (bt->upcnt >= AUBIO_BEAT_SUB_CONFIRM) {
      bp *= 2.;
      rp *= 2.;
      bt->upcnt = 0;
      bt->hist_n = 0;
    }
  } else {
    bt->upcnt = 0;
  }

  bt->hist[bt->hist_n % AUBIO_BEAT_HIST] = rp;
  bt->hist_n++;
  k = bt->hist_n < AUBIO_BEAT_HIST ? bt->hist_n : AUBIO_BEAT_HIST;

  smpl_t tmp[AUBIO_BEAT_HIST];
  for (i = 0; i < k; i++) tmp[i] = bt->hist[i];
  for (i = 0; i < k; i++) {
    for (j = i + 1; j < k; j++) {
      if (tmp[j] < tmp[i]) {
        smpl_t t = tmp[i];
        tmp[i] = tmp[j];
        tmp[j] = t;
      }
    }
  }
  smpl_t med = tmp[k / 2];

  if (bp == 0.) return med;
  return 0.6 * bp + 0.4 * med;
}

/** locate the beat phase with a fractional comb over the reversed,
 * weighted detection function */
static smpl_t
aubio_beattracking_phase (aubio_beattracking_t * bt, smpl_t bp)
{
  uint_t i, k;
  const uint_t winlen = bt->winlen;
  uint_t imax = (uint_t) FLOOR (bp);
  uint_t kmax = (uint_t) FLOOR (winlen / bp);
  uint_t maxindex = 0;

  fvec_zeros (bt->phout);
  for (i = 0; i <= imax; i++) {
    smpl_t s = 0.;
    for (k = 0; k < kmax; k++) {
      smpl_t t = (smpl_t) i + bp * (smpl_t) k;
      if (t < winlen) s += aubio_beattracking_interp (bt->dfrev, t);
    }
    bt->phout->data[i] = s;
  }
  for (i = 1; i <= imax; i++) {
    if (bt->phout->data[i] > bt->phout->data[maxindex]) maxindex = i;
  }
  if (maxindex >= imax) {
#if AUBIO_BEAT_WARNINGS
    AUBIO_WRN ("no idea what this groove's phase is\n");
#endif
    return (smpl_t) bt->step - bt->lastbeat;
  }
  return fvec_quadratic_peak_pos (bt->phout, maxindex);
}

aubio_beattracking_t *
new_aubio_beattracking (uint_t winlen, uint_t hop_size, uint_t samplerate)
{
  aubio_beattracking_t *p = AUBIO_NEW (aubio_beattracking_t);
  uint_t i = 0;
  /* default value for rayleigh weighting - sets preferred tempo to 120bpm */
  smpl_t rayparam = 60. * samplerate / 120. / hop_size;
  smpl_t dfwvnorm = EXP ((LOG (2.0) / rayparam) * (winlen + 2));

  p->hop_size = hop_size;
  p->samplerate = samplerate;
  p->winlen = winlen;
  p->step = winlen / 4;
  if (p->step < 1) p->step = 1;
  p->rayparam = rayparam;
  p->lastbeat = 0;
  p->bp = 0;
  p->hist_n = 0;
  p->upcnt = 0;

  p->tau_lo = (uint_t) FLOOR (60. * samplerate / hop_size
      / AUBIO_BEAT_TEMPO_MAX);
  if (p->tau_lo < 2) p->tau_lo = 2;
  p->tau_hi = (uint_t) FLOOR (60. * samplerate / hop_size
      / AUBIO_BEAT_TEMPO_MIN);
  if (p->tau_hi > winlen / 2 - 1) p->tau_hi = winlen / 2 - 1;
  /* degenerate (very short) windows: keep the search range valid */
  if (p->tau_hi < p->tau_lo) p->tau_hi = p->tau_lo;

  p->dfwv = new_fvec (winlen);
  p->dfrev = new_fvec (winlen);
  p->acf = new_fvec (winlen);
  p->phout = new_fvec (winlen);

  /* FFT length large enough for a linear (non-circular) autocorrelation */
  p->fft_size = aubio_next_power_of_two (2 * winlen);
  if (p->fft_size < 4) p->fft_size = 4;
  p->fft = new_aubio_fft (p->fft_size);
  p->fft_in = new_fvec (p->fft_size);
  p->fft_out = new_fvec (p->fft_size);
  p->spectrum = new_cvec (p->fft_size);

  /* exponential weighting, dfwv = 0.5 when i = rayparam */
  for (i = 0; i < winlen; i++) {
    p->dfwv->data[i] = (EXP ((LOG (2.0) / rayparam) * (i + 1))) / dfwvnorm;
  }

  return p;
}

void
del_aubio_beattracking (aubio_beattracking_t * p)
{
  if (p->fft) del_aubio_fft (p->fft);
  if (p->spectrum) del_cvec (p->spectrum);
  if (p->fft_in) del_fvec (p->fft_in);
  if (p->fft_out) del_fvec (p->fft_out);
  del_fvec (p->dfwv);
  del_fvec (p->dfrev);
  del_fvec (p->acf);
  del_fvec (p->phout);
  AUBIO_FREE (p);
}

void
aubio_beattracking_do (aubio_beattracking_t * bt, const fvec_t * dfframe,
    fvec_t * output)
{
  uint_t i;
  const uint_t step = bt->step;
  smpl_t phase;                 // beat alignment (step - lastbeat)
  smpl_t beat;                  // beat position
  smpl_t bp;                    // beat period

  /* compute the autocorrelation and the raw period estimate */
  aubio_beattracking_autocorr (bt, dfframe);
  smpl_t rp = aubio_beattracking_period (bt);
  if (rp <= 0.) {
    /* no periodicity found (e.g. silence): fall back to the 120 bpm
     * Rayleigh prior, like the previous implementation did */
    rp = bt->rayparam;
    if (rp < (smpl_t) bt->tau_lo) rp = (smpl_t) bt->tau_lo;
    if (rp > (smpl_t) bt->tau_hi) rp = (smpl_t) bt->tau_hi;
  }
  bt->bp = aubio_beattracking_track (bt, rp);
  bp = bt->bp;

  if (bp == 0) {
    fvec_zeros (output);
    return;
  }

  /* copy dfframe, apply detection function weighting, and revert */
  fvec_copy (dfframe, bt->dfrev);
  fvec_weight (bt->dfrev, bt->dfwv);
  fvec_rev (bt->dfrev);

  /* find the phase of the beat period */
  phase = aubio_beattracking_phase (bt, bp);
  /* take back one frame delay */
  phase += 1.;

  /* reset output */
  fvec_zeros (output);

  i = 1;
  beat = bp - phase;

  /* the next beat will be earlier than 60% of the tempo period
    skip this one */
  if ( ( step - bt->lastbeat - phase ) < -0.40 * bp ) {
#if AUBIO_BEAT_WARNINGS
    AUBIO_WRN ("back off-beat error, skipping this beat\n");
#endif
    beat += bp;
  }

  /* start counting the beats */
  while (beat + bp < 0) {
    beat += bp;
  }

  if (beat >= 0 && i < output->length) {
    output->data[i] = beat;
    i++;
  }

  while (beat + bp <= step && i < output->length) {
    beat += bp;
    output->data[i] = beat;
    i++;
  }

  bt->lastbeat = beat;
  /* store the number of beats in this frame as the first element */
  output->data[0] = i;
}

smpl_t
aubio_beattracking_get_period (const aubio_beattracking_t * bt)
{
  return bt->hop_size * bt->bp;
}

smpl_t
aubio_beattracking_get_period_s (const aubio_beattracking_t * bt)
{
  return aubio_beattracking_get_period(bt) / (smpl_t) bt->samplerate;
}

smpl_t
aubio_beattracking_get_bpm (const aubio_beattracking_t * bt)
{
  if (bt->bp != 0) {
    return 60. / aubio_beattracking_get_period_s(bt);
  } else {
    return 0.;
  }
}

smpl_t
aubio_beattracking_get_confidence (const aubio_beattracking_t * bt)
{
  if (bt->bp > 0.) {
    smpl_t peak = aubio_beattracking_interp (bt->acf, bt->bp);
    smpl_t sum = 0.;
    uint_t i;
    for (i = bt->tau_lo; i <= bt->tau_hi; i++) {
      if (bt->acf->data[i] > 0.) sum += bt->acf->data[i];
    }
    if (sum > 0.) return peak / sum;
  }
  return 0.;
}
