/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Auxiliary entry point for the checkpoint tests. It runs in a freshly
** spawned process, reads a checkpoint blob written by the parent, and
** continues a process mode (src_process) conversion from exactly the point
** the parent saved at. The call schedule is shared with the parent through
** tests/checkpoint_util.h so the post-resume arrangement is identical.
**
** argv:
**   1 checkpoint blob path
**   2 remaining input frames path (interleaved float32)
**   3 output frames path        (interleaved float32, written here)
**   4 per step counts path      (text "used gen" lines, written here)
**   5 converter type
**   6 channel count
**   7 src ratio
**   8 remaining input frame count
**   9 step index at resume (drives the output capacity cycle)
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "samplerate.h"
#include "checkpoint_util.h"

static int
read_all (const char *path, void *buffer, size_t bytes)
{
	FILE *f = fopen (path, "rb") ;
	size_t got ;

	if (f == NULL)
		return 1 ;

	got = fread (buffer, 1, bytes, f) ;
	fclose (f) ;

	return got == bytes ? 0 : 1 ;
} /* read_all */

int
main (int argc, char **argv)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	int converter, channels, error, step_index ;
	double ratio ;
	long remaining_frames, in_cursor, out_total, step_n ;
	long max_out_frames ;
	float *input, *output ;
	size_t ckpt_bytes ;
	char *ckpt ;
	FILE *ckpt_file, *out_file, *count_file ;

	if (argc != 10)
		return 2 ;

	converter = atoi (argv [5]) ;
	channels = atoi (argv [6]) ;
	ratio = atof (argv [7]) ;
	remaining_frames = atol (argv [8]) ;
	step_index = atoi (argv [9]) ;

	if (converter < SRC_SINC_BEST_QUALITY || converter > SRC_SINC_FASTEST ||
			channels < 1 || remaining_frames < 0)
		return 15 ;

	ckpt_file = fopen (argv [1], "rb") ;
	if (ckpt_file == NULL)
		return 3 ;
	if (fseek (ckpt_file, 0, SEEK_END) != 0)
		return 4 ;
	ckpt_bytes = (size_t) ftell (ckpt_file) ;
	if (ckpt_bytes == 0)
		return 5 ;
	rewind (ckpt_file) ;
	ckpt = (char *) malloc (ckpt_bytes) ;
	if (ckpt == NULL || fread (ckpt, 1, ckpt_bytes, ckpt_file) != ckpt_bytes)
		return 6 ;
	fclose (ckpt_file) ;

	/* Process mode blobs restore with a NULL callback. */
	state = src_checkpoint_read (ckpt, ckpt_bytes, NULL, NULL, &error) ;
	free (ckpt) ;
	if (state == NULL || error != 0)
		return 7 ;

	input = (float *) malloc ((size_t) remaining_frames * (size_t) channels * sizeof (float)) ;
	if (input == NULL)
		return 8 ;
	if (read_all (argv [2], input,
			(size_t) remaining_frames * (size_t) channels * sizeof (float)) != 0)
		return 9 ;

	max_out_frames = remaining_frames * 4 + 64 ;
	output = (float *) malloc ((size_t) max_out_frames * (size_t) channels * sizeof (float)) ;
	if (output == NULL)
		return 10 ;

	out_file = fopen (argv [3], "wb") ;
	count_file = fopen (argv [4], "w") ;
	if (out_file == NULL || count_file == NULL)
		return 11 ;

	in_cursor = 0 ;
	out_total = 0 ;
	step_n = 0 ;
	memset (&data, 0, sizeof (data)) ;

	while (1)
	{
		long chunk, cap ;
		int eof ;

		chunk = CKPT_INPUT_CHUNKS [step_index % CKPT_CHUNK_COUNT] ;
		if (chunk > remaining_frames - in_cursor)
			chunk = remaining_frames - in_cursor ;
		cap = CKPT_OUTPUT_CAPS [step_index % CKPT_CAP_COUNT] ;
		eof = (in_cursor >= remaining_frames) ;

		data.data_in = input + (chunk > 0 ? in_cursor : 0) * channels ;
		data.input_frames = chunk ;
		data.data_out = output ;
		data.output_frames = cap ;
		data.src_ratio = ratio ;
		data.end_of_input = eof ;

		if (src_process (state, &data) != 0)
			return 12 ;

		if (out_total + data.output_frames_gen > max_out_frames)
			return 13 ;

		if (data.output_frames_gen > 0)
			fwrite (output, sizeof (float),
					(size_t) data.output_frames_gen * (size_t) channels, out_file) ;

		fprintf (count_file, "%ld %ld\n", data.input_frames_used, data.output_frames_gen) ;

		in_cursor += data.input_frames_used ;
		out_total += data.output_frames_gen ;
		step_index++ ;
		step_n++ ;

		if (eof && data.output_frames_gen == 0)
			break ;
		if (step_n > 1000000)
			return 14 ;
	}

	fclose (out_file) ;
	fclose (count_file) ;
	src_delete (state) ;
	free (input) ;
	free (output) ;

	fprintf (stderr, "checkpoint-child: frames_out=%ld steps=%ld\n", out_total, step_n) ;

	return 0 ;
} /* main */
