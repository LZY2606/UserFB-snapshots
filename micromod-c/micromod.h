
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
	Select the sample interpolation mode used by micromod_get_audio().

	mode = 0: nearest/integer sample lookup. This is the original
	           Micromod replay behaviour and the built-in default.
	mode = 1: optional four-point Catmull-Rom cubic interpolation.

	For mode 1 the channel phase is kept in the same fixed-point format
	as the rest of the player (FP_SHIFT = 14). For a phase position S,
	let p = S >> 14 and t = (S & 16383) / 16384. The four support
	samples are a = sample[p-1], b = sample[p], c = sample[p+1] and
	d = sample[p+2]; the interpolated value is exactly

	  b + t/2 * ( (c-a) + t * ( (2a-5b+4c-d)
	                          + t * (-a+3b-3c+d) ) )

	After interpolation the value is fed through the unchanged volume,
	gain and stereo panning mix path, so the MOD rhythm, panning and
	pitch rules are unaffected.

	Loop and edge boundary rules for mode 1:

	* A looping instrument has an active loop segment [L0, L1) where
	  L1 = L0 + loop_length (L0 may be non-zero, i.e. the loop can
	  start inside the sample rather than at sample 0).
	* First pass: while the play head has not actually reached L1 yet,
	  the look-back point on the way into the loop still comes from the
	  original sample prefix. In particular, when p == L0 the point a
	  is the genuine prefix sample at L0-1. A forward support point
	  (c or d) that reaches or passes L1 is taken continuing from L0,
	  even though the phase has not wrapped yet.
	* After the phase has actually crossed L1 - including a single
	  fixed-point step that jumps over one or more whole loop periods -
	  all four support points are fetched periodically from the loop
	  segment [L0, L1) (index modulo loop length). Each output frame is
	  evaluated at its own logical play position, so a step spanning
	  several periods is handled by the same periodic mapping.
	* A new timeline starts whenever the original player re-triggers a
	  note or resets the sample start (normal note trigger, effect 0x09
	  sample offset and effect 0x19 retrig all reset the phase). If the
	  requested start position already lies at or beyond L1, it is
	  folded back into [L0, L1) and the channel is treated as already
	  past the first crossing.
	* Switching the interpolation mode with this function does not reset
	  any channel phase or loop state.
	* A non-looping sample is zero-extended at both ends (support points
	  outside the sample return zero).
	* The phase advances by the channel step once per output frame even
	  when the channel contributes no sound: volume zero, mute, or a
	  NULL output buffer (fast skip). The loop crossing state is updated
	  on those frames too, so the next audible render is synchronised
	  with frame-by-frame playback and never mistakes the position for
	  the first entry into the loop.
*/
void micromod_set_interpolation( long mode );

/*
	Return the current interpolation mode: 0 for nearest lookup (the
	default), 1 for four-point Catmull-Rom interpolation.
*/
long micromod_get_interpolation( void );

/*
	Calculate the specified number of stereo samples of audio.
	Output buffer must be zeroed.
*/
void micromod_get_audio( short *output_buffer, long count );
