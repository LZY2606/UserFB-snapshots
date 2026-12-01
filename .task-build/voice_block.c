/*
 * fluid_voice_prepare_block
 *
 * Runs the once-per-block (FLUID_BUFSIZE frames) control updates that
 * fluid_voice_write() used to perform before the DSP loop: note-off
 * handling, sample sanity / initial phase, volume and modulation envelopes,
 * LFO advancement, the target amplitude and per-sample amplitude increment,
 * the base phase increment and the resonant filter coefficients.
 *
 * The return value tells the caller whether the 64-sample DSP chain has to
 * run (FLUID_VOICE_PREP_DSP), whether the block only reaches the old
 * post_process label (FLUID_VOICE_PREP_POST: the block tick count is
 * advanced) or whether the function returned early (FLUID_VOICE_PREP_RETURN:
 * no tick advance), matching the control flow of the original
 * fluid_voice_write().
 */
int
fluid_voice_prepare_block(fluid_voice_t* voice)
{
  fluid_real_t fres;
  fluid_real_t target_amp;	/* target amplitude */
  fluid_env_data_t* env_data;
  fluid_real_t x;

  /* make sure we're playing and that we have sample data */
  if (!_PLAYING(voice)) return FLUID_VOICE_PREP_RETURN;

  if (voice->sample == NULL)
  {
    fluid_voice_off(voice);
    return FLUID_VOICE_PREP_RETURN;
  }

  if (voice->noteoff_ticks != 0 && voice->ticks >= voice->noteoff_ticks)
  {
    fluid_voice_noteoff(voice);
  }

  /* Range checking for sample- and loop-related parameters
   * Initial phase is calculated here*/
  fluid_voice_check_sample_sanity (voice);

  /******************* vol env **********************/

  env_data = &voice->volenv_data[voice->volenv_section];

  /* skip to the next section of the envelope if necessary */
  while (voice->volenv_count >= env_data->count)
  {
    // If we're switching envelope stages from decay to sustain, force the value to be the end value of the previous stage
    if (env_data && voice->volenv_section == FLUID_VOICE_ENVDECAY)
      voice->volenv_val = env_data->min * env_data->coeff;

    env_data = &voice->volenv_data[++voice->volenv_section];
    voice->volenv_count = 0;
  }

  /* calculate the envelope value and check for valid range */
  x = env_data->coeff * voice->volenv_val + env_data->incr;
  if (x < env_data->min)
  {
    x = env_data->min;
    voice->volenv_section++;
    voice->volenv_count = 0;
  }
  else if (x > env_data->max)
  {
    x = env_data->max;
    voice->volenv_section++;
    voice->volenv_count = 0;
  }

  voice->volenv_val = x;
  voice->volenv_count++;

  if (voice->volenv_section == FLUID_VOICE_ENVFINISHED)
  {
    fluid_voice_off (voice);
    return FLUID_VOICE_PREP_RETURN;
  }

  /******************* mod env **********************/

  env_data = &voice->modenv_data[voice->modenv_section];

  /* skip to the next section of the envelope if necessary */
  while (voice->modenv_count >= env_data->count)
  {
    env_data = &voice->modenv_data[++voice->modenv_section];
    voice->modenv_count = 0;
  }

  /* calculate the envelope value and check for valid range */
  x = env_data->coeff * voice->modenv_val + env_data->incr;

  if (x < env_data->min)
  {
    x = env_data->min;
    voice->modenv_section++;
    voice->modenv_count = 0;
  }
  else if (x > env_data->max)
  {
    x = env_data->max;
    voice->modenv_section++;
    voice->modenv_count = 0;
  }

  voice->modenv_val = x;
  voice->modenv_count++;

  /******************* mod lfo **********************/

  if (voice->ticks >= voice->modlfo_delay)
  {
    voice->modlfo_val += voice->modlfo_incr;

    if (voice->modlfo_val > 1.0)
    {
      voice->modlfo_incr = -voice->modlfo_incr;
      voice->modlfo_val = (fluid_real_t) 2.0 - voice->modlfo_val;
    }
    else if (voice->modlfo_val < -1.0)
    {
      voice->modlfo_incr = -voice->modlfo_incr;
      voice->modlfo_val = (fluid_real_t) -2.0 - voice->modlfo_val;
    }
  }

  /******************* vib lfo **********************/

  if (voice->ticks >= voice->viblfo_delay)
  {
    voice->viblfo_val += voice->viblfo_incr;

    if (voice->viblfo_val > (fluid_real_t) 1.0)
    {
      voice->viblfo_incr = -voice->viblfo_incr;
      voice->viblfo_val = (fluid_real_t) 2.0 - voice->viblfo_val;
    }
    else if (voice->viblfo_val < -1.0)
    {
      voice->viblfo_incr = -voice->viblfo_incr;
      voice->viblfo_val = (fluid_real_t) -2.0 - voice->viblfo_val;
    }
  }

  /******************* amplitude **********************/

  /* calculate final amplitude
   * - initial gain
   * - amplitude envelope
   */

  if (voice->volenv_section == FLUID_VOICE_ENVDELAY)
    return FLUID_VOICE_PREP_POST;	/* The volume amplitude is in hold phase. No sound is produced. */

  if (voice->volenv_section == FLUID_VOICE_ENVATTACK)
  {
    /* the envelope is in the attack section: ramp linearly to max value.
     * A positive modlfo_to_vol should increase volume (negative attenuation).
     */
    target_amp = fluid_atten2amp (voice->attenuation)
      * fluid_cb2amp (voice->modlfo_val * -voice->modlfo_to_vol)
      * voice->volenv_val;
  }
  else
  {
    fluid_real_t amplitude_that_reaches_noise_floor;
    fluid_real_t amp_max;

    target_amp = fluid_atten2amp (voice->attenuation)
      * fluid_cb2amp (960.0f * (1.0f - voice->volenv_val)
		      + voice->modlfo_val * -voice->modlfo_to_vol);

    /* We turn off a voice, if the volume has dropped low enough. */

    /* A voice can be turned off, when an estimate for the volume
     * (upper bound) falls below that volume, that will drop the
     * sample below the noise floor.
     */

    /* If the loop amplitude is known, we can use it if the voice loop is within
     * the sample loop
     */

    /* Is the playing pointer already in the loop? */
    if (voice->has_looped)
      amplitude_that_reaches_noise_floor = voice->amplitude_that_reaches_noise_floor_loop;
    else
      amplitude_that_reaches_noise_floor = voice->amplitude_that_reaches_noise_floor_nonloop;

    /* voice->attenuation_min is a lower boundary for the attenuation
     * now and in the future (possibly 0 in the worst case).  Now the
     * amplitude of sample and volenv cannot exceed amp_max (since
     * volenv_val can only drop):
     */

    amp_max = fluid_atten2amp (voice->min_attenuation_cB) * voice->volenv_val;

    /* And if amp_max is already smaller than the known amplitude,
     * which will attenuate the sample below the noise floor, then we
     * can safely turn off the voice. Duh. */
    if (amp_max < amplitude_that_reaches_noise_floor)
    {
      fluid_voice_off (voice);
      return FLUID_VOICE_PREP_POST;
    }
  }

  /* Volume increment to go from voice->amp to target_amp in FLUID_BUFSIZE steps */
  voice->amp_incr = (target_amp - voice->amp) / FLUID_BUFSIZE;

  /* no volume and not changing? - No need to process */
  if ((voice->amp == 0.0f) && (voice->amp_incr == 0.0f))
    return FLUID_VOICE_PREP_POST;

  /* Calculate the number of samples, that the DSP loop advances
   * through the original waveform with each step in the output
   * buffer. It is the ratio between the frequencies of original
   * waveform and output waveform.*/
  voice->phase_incr = fluid_ct2hz_real
    (voice->pitch + voice->modlfo_val * voice->modlfo_to_pitch
     + voice->viblfo_val * voice->viblfo_to_pitch
     + voice->modenv_val * voice->modenv_to_pitch) / voice->root_pitch;

  /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
  if (voice->phase_incr == 0) voice->phase_incr = 1;

  /*************** resonant filter ******************/

  /* calculate the frequency of the resonant filter in Hz */
  fres = fluid_ct2hz(voice->fres
		     + voice->modlfo_val * voice->modlfo_to_fc
		     + voice->modenv_val * voice->modenv_to_fc);

  /* FIXME - Still potential for a click during turn on, can we interpolate
     between 20khz cutoff and 0 Q? */

  /* I removed the optimization of turning the filter off when the
   * resonance frequence is above the maximum frequency. Instead, the
   * filter frequency is set to a maximum of 0.45 times the sampling
   * rate. For a 44100 kHz sampling rate, this amounts to 19845
   * Hz. The reason is that there were problems with anti-aliasing when
   * the synthesizer was run at lower sampling rates. Thanks to Stephan
   * Tassart for pointing me to this bug. By turning the filter on and
   * clipping the maximum filter frequency at 0.45*srate, the filter
   * is used as an anti-aliasing filter. */

  if (fres > 0.45f * voice->output_rate)
    fres = 0.45f * voice->output_rate;
  else if (fres < 5)
    fres = 5;

  /* if filter enabled and there is a significant frequency change.. */
  if ((fabs(fres - voice->last_fres) > 0.01))
  {
    /* The filter coefficients have to be recalculated (filter
    * parameters have changed). Recalculation for various reasons is
    * forced by setting last_fres to -1.  The flag filter_startup
    * indicates, that the DSP loop runs for the first time, in this
    * case, the filter is set directly, instead of smoothly fading
    * between old and new settings.
    *
    * Those equations from Robert Bristow-Johnson's `Cookbook
    * formulae for audio EQ biquad filter coefficients', obtained
    * from Harmony-central.com / Computer / Programming. They are the
    * result of the bilinear transform on an analogue filter
    * prototype. To quote, `BLT frequency warping has been taken
    * into account for both significant frequency relocation and for
    * bandwidth readjustment'. */

   fluid_real_t omega = (fluid_real_t) (2.0 * M_PI * (fres / ((float) voice->output_rate)));
   fluid_real_t sin_coeff = (fluid_real_t) sin(omega);
   fluid_real_t cos_coeff = (fluid_real_t) cos(omega);
   fluid_real_t alpha_coeff = sin_coeff / (2.0f * voice->q_lin);
   fluid_real_t a0_inv = 1.0f / (1.0f + alpha_coeff);

   /* Calculate the filter coefficients. All coefficients are
    * normalized by a0. Think of `a1' as `a1/a0'.
    *
    * Here a couple of multiplications are saved by reusing common expressions.
    * The original equations should be:
    *  voice->b0=(1.-cos_coeff)*a0_inv*0.5*voice->filter_gain;
    *  voice->b1=(1.-cos_coeff)*a0_inv*voice->filter_gain;
    *  voice->b2=(1.-cos_coeff)*a0_inv*0.5*voice->filter_gain; */

   fluid_real_t a1_temp = -2.0f * cos_coeff * a0_inv;
   fluid_real_t a2_temp = (1.0f - alpha_coeff) * a0_inv;
   fluid_real_t b1_temp = (1.0f - cos_coeff) * a0_inv * voice->filter_gain;
   /* both b0 -and- b2 */
   fluid_real_t b02_temp = b1_temp * 0.5f;

   if (voice->filter_startup)
   {
     /* The filter is calculated, because the voice was started up.
      * In this case set the filter coefficients without delay.
      */
     voice->a1 = a1_temp;
     voice->a2 = a2_temp;
     voice->b02 = b02_temp;
     voice->b1 = b1_temp;
     voice->filter_coeff_incr_count = 0;
     voice->filter_startup = 0;
//       printf("Setting initial filter coefficients.\n");
   }
   else
   {

      /* The filter frequency is changed.  Calculate an increment
       * factor, so that the new setting is reached after one buffer
       * length. x_incr is added to the current value FLUID_BUFSIZE
       * times. The length is arbitrarily chosen. Longer than one
       * buffer will sacrifice some performance, though.  Note: If
       * the filter is still too 'grainy', then increase this number
       * at will.
       */

#define FILTER_TRANSITION_SAMPLES (FLUID_BUFSIZE)

      voice->a1_incr = (a1_temp - voice->a1) / FILTER_TRANSITION_SAMPLES;
      voice->a2_incr = (a2_temp - voice->a2) / FILTER_TRANSITION_SAMPLES;
      voice->b02_incr = (b02_temp - voice->b02) / FILTER_TRANSITION_SAMPLES;
      voice->b1_incr = (b1_temp - voice->b1) / FILTER_TRANSITION_SAMPLES;
      /* Have to add the increments filter_coeff_incr_count times. */
      voice->filter_coeff_incr_count = FILTER_TRANSITION_SAMPLES;
    }
    voice->last_fres = fres;
  }

  return FLUID_VOICE_PREP_DSP;
}


/*
 * fluid_voice_write
 *
 * This is where it all happens. This function is called by the
 * synthesizer to generate the sound samples. The synthesizer passes
 * four audio buffers: left, right, reverb out, and chorus out.
 *
 * The biggest part of this function sets the correct values for all
 * the dsp parameters (all the control data boil down to only a few
 * dsp parameters). The dsp routine is #included in several places (fluid_dsp_core.c).
 */
int
fluid_voice_write(fluid_voice_t* voice,
		 fluid_real_t* dsp_left_buf, fluid_real_t* dsp_right_buf,
		 fluid_real_t* dsp_reverb_buf, fluid_real_t* dsp_chorus_buf)
{
  int count;

  fluid_real_t dsp_buf[FLUID_BUFSIZE];

  int prep = fluid_voice_prepare_block(voice);

  if (prep == FLUID_VOICE_PREP_RETURN) return FLUID_OK;

  if (prep == FLUID_VOICE_PREP_POST)
  {
    voice->ticks += FLUID_BUFSIZE;
    return FLUID_OK;
  }

  /*********************** run the dsp chain ************************
   * The sample is mixed with the output buffer.
   * The buffer has to be filled from 0 to FLUID_BUFSIZE-1.
   * Depending on the position in the loop and the loop size, this
   * may require several runs. */

  voice->dsp_buf = dsp_buf;

  switch (voice->interp_method)
  {
    case FLUID_INTERP_NONE:
      count = fluid_dsp_float_interpolate_none (voice);
      break;
    case FLUID_INTERP_LINEAR:
      count = fluid_dsp_float_interpolate_linear (voice);
      break;
    case FLUID_INTERP_4THORDER:
    default:
      count = fluid_dsp_float_interpolate_4th_order (voice);
      break;
    case FLUID_INTERP_7THORDER:
      count = fluid_dsp_float_interpolate_7th_order (voice);
      break;
  }

  if (count > 0)
    fluid_voice_effects (voice, count, dsp_left_buf, dsp_right_buf,
			 dsp_reverb_buf, dsp_chorus_buf);

  /* turn off voice if short count (sample ended and not looping) */
  if (count < FLUID_BUFSIZE)
  {
      fluid_voice_off(voice);
  }

  voice->ticks += FLUID_BUFSIZE;
  return FLUID_OK;
}


/*
 * fluid_voice_write_fm_frame
 *
 * FM-routed counterpart of fluid_voice_write(): the block-level control
 * updates have already been run once by fluid_voice_prepare_block() and
 * this function renders exactly one output frame (index 'frame' of the
 * 64-frame block). The phase step for this frame is the voice's block
 * base phase increment multiplied by the per-frame FM factor step_scale.
 *
 * The returned value is the mono signal after interpolation, amplitude
 * envelope and low-pass filter, but before panning and before the reverb /
 * chorus sends: exactly the tap that the FM router sums per source
 * channel. The dry stereo signal and the effect sends are accumulated
 * into the block buffers at position 'frame', using the voice's normal
 * pan / send coefficients, so the audible output keeps the real per-frame
 * voice signal and the global effects still run once per block.
 */
fluid_real_t
fluid_voice_write_fm_frame(fluid_voice_t* voice, int frame,
			 double step_scale,
			 fluid_real_t* dsp_left_buf, fluid_real_t* dsp_right_buf,
			 fluid_real_t* dsp_reverb_buf, fluid_real_t* dsp_chorus_buf)
{
  fluid_real_t dsp_sample;
  fluid_real_t tap;
  fluid_real_t dsp_hist1 = voice->hist1;
  fluid_real_t dsp_hist2 = voice->hist2;
  fluid_real_t dsp_a1 = voice->a1;
  fluid_real_t dsp_a2 = voice->a2;
  fluid_real_t dsp_b02 = voice->b02;
  fluid_real_t dsp_b1 = voice->b1;
  fluid_real_t dsp_a1_incr = voice->a1_incr;
  fluid_real_t dsp_a2_incr = voice->a2_incr;
  fluid_real_t dsp_b02_incr = voice->b02_incr;
  fluid_real_t dsp_b1_incr = voice->b1_incr;
  int dsp_filter_coeff_incr_count = voice->filter_coeff_incr_count;
  fluid_real_t dsp_centernode;
  float v;
  int active = 1;

  dsp_sample = fluid_dsp_float_frame(voice, step_scale, &active);

  if (!active)
  {
    /* Non-looping sample ended before this frame: nothing is mixed and the
     * source tap is zero. The block renderer turns the voice off once its
     * produced-frame count is short. */
    return 0.0f;
  }

  voice->fm_block_frames++;

  /* Check for denormal number (too close to zero). */
  if (fabs (dsp_hist1) < 1e-20) dsp_hist1 = 0.0f;

  /* The filter is implemented in Direct-II form, one sample per call.
   * Coefficient smoothing advances exactly as in fluid_voice_effects(). */
  dsp_centernode = dsp_sample - dsp_a1 * dsp_hist1 - dsp_a2 * dsp_hist2;
  tap = dsp_b02 * (dsp_centernode + dsp_hist2) + dsp_b1 * dsp_hist1;
  dsp_hist2 = dsp_hist1;
  dsp_hist1 = dsp_centernode;

  if (dsp_filter_coeff_incr_count > 0)
  {
    dsp_a1 += dsp_a1_incr;
    dsp_a2 += dsp_a2_incr;
    dsp_b02 += dsp_b02_incr;
    dsp_b1 += dsp_b1_incr;
    dsp_filter_coeff_incr_count--;
  }

  voice->hist1 = dsp_hist1;
  voice->hist2 = dsp_hist2;
  voice->a1 = dsp_a1;
  voice->a2 = dsp_a2;
  voice->b02 = dsp_b02;
  voice->b1 = dsp_b1;
  voice->filter_coeff_incr_count = dsp_filter_coeff_incr_count;

  /* pan (copy the filtered mono signal to the left and right output) */
  if ((-0.5 < voice->pan) && (voice->pan < 0.5))
  {
    /* The voice is centered. Use voice->amp_left twice. */
    v = voice->amp_left * tap;
    dsp_left_buf[frame] += v;
    dsp_right_buf[frame] += v;
  }
  else
  {
    if (voice->amp_left != 0.0)
      dsp_left_buf[frame] += voice->amp_left * tap;
    if (voice->amp_right != 0.0)
      dsp_right_buf[frame] += voice->amp_right * tap;
  }

  /* reverb send. Buffer may be NULL. */
  if ((dsp_reverb_buf != NULL) && (voice->amp_reverb != 0.0))
    dsp_reverb_buf[frame] += voice->amp_reverb * tap;

  /* chorus send. Buffer may be NULL. */
  if ((dsp_chorus_buf != NULL) && (voice->amp_chorus != 0))
    dsp_chorus_buf[frame] += voice->amp_chorus * tap;

  return tap;
}
