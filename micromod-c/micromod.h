
/*
	Returns a string containing version information.
*/
const char *micromod_get_version( void );

/*
	Calculate the length in bytes of a module file given the 1084-byte header.
	Returns -1 if the data is not recognised as a module.
*/
long micromod_calculate_mod_file_len( signed char *module_header );

/*
	Set the player to play the specified module data.
	The data array must not be less than the length given by micromod_calculate_mod_file_len().
	Returns -1 if the data is not recognised as a module.
	Returns -2 if the sampling rate is less than 8000hz.
*/
long micromod_initialise( signed char *data, long sampling_rate );

/*
	Obtains song and instrument names from the module.
	The song name is returned as instrument 0.
	The name is copied into the location pointed to by string,
	and is at most 23 characters long, including the trailing null.
*/
void micromod_get_string( long instrument, char *string );

/*
	Returns the total song duration in samples at the current sampling rate.
*/
long micromod_calculate_song_duration( void );

/*
	Jump directly to a specific pattern in the sequence.
*/
void micromod_set_position( long pos );

/*
	Mute the specified channel.
	If channel is negative, un-mute all channels.
	Returns the number of channels.
*/
long micromod_mute_channel( long channel );

/*
	Set the playback gain.
	For 4-channel modules, a value of 64 can be used without distortion.
	For 8-channel modules, a value of 32 or less is recommended.
*/
void micromod_set_gain( long value );

/*
	Select the sample interpolation mode.

	Mode 0 (the default) uses the original replay behaviour: the sample at
	the current integer playback position is taken directly, with no
	fractional interpolation.

	Mode 1 enables optional four-point Catmull-Rom cubic interpolation.
	For a playback position with integer part p and fractional part t,
	the four points a = s[p-1], b = s[p], c = s[p+1], d = s[p+2] are
	combined as:
	  b + t/2 * ((c-a) + t * ((2a-5b+4c-d) + t * (-a+3b-3c+d)))
	The result is then mixed through the same panning and gain path as
	mode 0, so tempo, panning and pitch rules are unchanged.

	Switching the mode never resets channel state; a channel that has
	already entered its sample loop keeps that timeline across switches.

	Sample boundary rules for mode 1:
	* Looping sample, first pass (the phase has not yet wrapped): any
	  point looked back at is read from the original sample prefix, and
	  points before the start of the sample read as zero. A forward
	  support point that crosses the active loop end continues from the
	  loop start immediately, even while the current phase is still on
	  its first pass.
	* Looping sample, after the phase has actually wrapped: both forward
	  and look-back points are taken periodically within the loop
	  segment. A fixed-point step may skip one or more whole cycles; the
	  phase is reduced modulo the loop length, so every value matches the
	  logical playback position.
	* Non-looping samples use zero extension beyond both ends.
	* Re-triggering a note, or resetting the sample start position
	  (including the sample-offset effect), begins a new timeline. If the
	  new start position is already past the loop end, it is folded back
	  into the loop first and the channel is treated as having already
	  crossed the loop boundary.
	* Rendering with a zero output buffer, a muted channel or zero volume
	  still advances the internal phase exactly as audible rendering
	  would, so a later audible render never mistakes itself for a first
	  loop entry.
*/
void micromod_set_interpolation( long enabled );

/*
	Calculate the specified number of stereo samples of audio.
	Output buffer must be zeroed.
*/
void micromod_get_audio( short *output_buffer, long count );
