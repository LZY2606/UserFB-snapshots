/*
** Copyright (c) 2026, libsamplerate contributors.
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Streaming half-band decimation example.
**
** Generates 4097 frames of stereo PCM, decimates by P = 16 through the
** SRC_HALFBAND_DECIMATE converter using small streaming buffers (the
** converter never needs the whole recording up front) and writes the
** resulting 257 frames as raw little-endian 32 bit float (f32le),
** interleaved stereo, to the path given as the first argument.
**
** Returns a non zero exit status on any error.
*/

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "samplerate.h"

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

#define	INPUT_FRAMES	4097
#define	CHANNELS		2
#define	FACTOR			16
#define	OUTPUT_FRAMES	((INPUT_FRAMES + FACTOR - 1) / FACTOR)	/* 257 */

#define	IN_CHUNK		37
#define	OUT_CHUNK		5

static void
put_f32le (FILE *file, float value)
{
	uint32_t bits ;
	unsigned char bytes [4] ;

	memcpy (&bits, &value, sizeof (bits)) ;

	bytes [0] = (unsigned char) (bits & 0xffu) ;
	bytes [1] = (unsigned char) ((bits >> 8) & 0xffu) ;
	bytes [2] = (unsigned char) ((bits >> 16) & 0xffu) ;
	bytes [3] = (unsigned char) ((bits >> 24) & 0xffu) ;

	if (fwrite (bytes, 1, sizeof (bytes), file) != sizeof (bytes))
	{
		fprintf (stderr, "decimate_example: write error\n") ;
		exit (2) ;
	} ;
} /* put_f32le */

int
main (int argc, char **argv)
{
	if (argc != 2)
	{
		fprintf (stderr, "usage: %s <output-f32le-path>\n", argv [0]) ;
		return 1 ;
	} ;

	float *input = (float *) calloc ((size_t) INPUT_FRAMES * CHANNELS, sizeof (float)) ;
	float *output = (float *) calloc ((size_t) OUTPUT_FRAMES * CHANNELS, sizeof (float)) ;

	if (input == NULL || output == NULL)
	{
		fprintf (stderr, "decimate_example: allocation failed\n") ;
		return 1 ;
	} ;

	/* A pair of in-band tones plus a quieter inter-channel difference. */
	for (long n = 0 ; n < INPUT_FRAMES ; n++)
	{
		float left = (float) (0.55 * sin (2.0 * M_PI * 0.015 * n)
					+ 0.25 * sin (2.0 * M_PI * 0.041 * n + 0.7)) ;
		float right = (float) (0.45 * sin (2.0 * M_PI * 0.015 * n + 0.4)
					- 0.20 * cos (2.0 * M_PI * 0.027 * n)) ;

		input [2 * n] = left ;
		input [2 * n + 1] = right ;
	} ;

	int error = 0 ;
	SRC_STATE *state = src_new (SRC_HALFBAND_DECIMATE, CHANNELS, &error) ;
	if (state == NULL)
	{
		fprintf (stderr, "decimate_example: src_new failed: %s\n", src_strerror (error)) ;
		return 1 ;
	} ;

	long in_pos = 0, out_pos = 0, guard = 0 ;

	while (in_pos < INPUT_FRAMES || out_pos < OUTPUT_FRAMES)
	{
		SRC_DATA data ;
		memset (&data, 0, sizeof (data)) ;

		long take = INPUT_FRAMES - in_pos ;
		if (take > IN_CHUNK)
			take = IN_CHUNK ;

		data.data_in = (in_pos < INPUT_FRAMES) ? input + in_pos * CHANNELS : NULL ;
		data.input_frames = (in_pos < INPUT_FRAMES) ? take : 0 ;
		data.data_out = output + out_pos * CHANNELS ;
		data.output_frames = OUT_CHUNK ;
		data.end_of_input = (in_pos >= INPUT_FRAMES) ;
		data.src_ratio = 1.0 / FACTOR ;

		if (src_process (state, &data) != 0)
		{
			fprintf (stderr, "decimate_example: src_process failed: %s\n",
				src_strerror (src_error (state))) ;
			src_delete (state) ;
			return 1 ;
		} ;

		in_pos += data.input_frames_used ;
		out_pos += data.output_frames_gen ;

		if (++guard > 1000000L)
		{
			fprintf (stderr, "decimate_example: no forward progress\n") ;
			src_delete (state) ;
			return 1 ;
		} ;
	} ;

	if (out_pos != OUTPUT_FRAMES)
	{
		fprintf (stderr, "decimate_example: expected %d frames, got %ld\n",
			OUTPUT_FRAMES, out_pos) ;
		src_delete (state) ;
		return 1 ;
	} ;

	unsigned factor = 0 ;
	uint64_t accepted = 0, generated = 0 ;
	if (src_decimate_get_position (state, &factor, &accepted, &generated) != 0
		|| factor != FACTOR || accepted != INPUT_FRAMES || generated != (uint64_t) OUTPUT_FRAMES)
	{
		fprintf (stderr, "decimate_example: position query mismatch\n") ;
		src_delete (state) ;
		return 1 ;
	} ;

	src_delete (state) ;

	FILE *file = fopen (argv [1], "wb") ;
	if (file == NULL)
	{
		fprintf (stderr, "decimate_example: cannot open %s\n", argv [1]) ;
		return 1 ;
	} ;

	for (long i = 0 ; i < (long) OUTPUT_FRAMES * CHANNELS ; i++)
		put_f32le (file, output [i]) ;

	if (fclose (file) != 0)
	{
		fprintf (stderr, "decimate_example: close failed\n") ;
		return 1 ;
	} ;

	free (input) ;
	free (output) ;

	return 0 ;
} /* main */
