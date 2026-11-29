/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Persistent checkpoint example: pause a long resampling job, write the
** converter state to a file, then finish the job in a separate process that
** starts from the checkpoint without re-reading the already consumed audio.
**
** The example uses raw interleaved IEEE float32 files so it needs no audio
** libraries beyond libsamplerate itself. Three subcommands are provided:
**
**   checkpoint-resume full   <in.f32> <out.f32> <conv> <ch> <ratio>
**   checkpoint-resume split  <in.f32> <out.f32> <ckpt> <conv> <ch> <ratio>
**   checkpoint-resume resume <in.f32> <out.f32> <ckpt> <conv> <ch> <ratio>
**
** "full" performs the uninterrupted conversion and is the reference.
** "split" converts roughly the first half of the input, then writes a
** checkpoint plus a one line sidecar recording how many input frames were
** consumed (the caller, not the checkpoint, owns the stream cursor).
** "resume" runs in a fresh process, reads the checkpoint, seeks the input to
** the consumed offset and appends the remaining output. Concatenating the
** split output and the resume output yields exactly the "full" output.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <samplerate.h>

#define	CHUNK_FRAMES	64
#define	OUT_CAP_FRAMES	128

static long
read_f32 (FILE *f, float *buffer, long frames, int channels)
{
	size_t wanted = (size_t) frames * (size_t) channels ;
	size_t got = fread (buffer, sizeof (float), wanted, f) ;

	return (long) (got / (size_t) channels) ;
} /* read_f32 */

static long
write_f32 (FILE *f, const float *buffer, long frames, int channels)
{
	size_t count = (size_t) frames * (size_t) channels ;

	if (frames > 0 && fwrite (buffer, sizeof (float), count, f) != count)
		return -1 ;

	return frames ;
} /* write_f32 */

static int
run_full (const char *in_path, const char *out_path, int converter,
			int channels, double ratio)
{
	FILE *in = fopen (in_path, "rb"), *out = fopen (out_path, "wb") ;
	float input [CHUNK_FRAMES * 8], output [OUT_CAP_FRAMES * 8] ;
	SRC_STATE *state ;
	SRC_DATA data ;
	int error ;
	long total_in = 0, total_out = 0 ;

	if (in == NULL || out == NULL)
	{	fprintf (stderr, "cannot open input or output file\n") ;
		return 1 ;
		}

	state = src_new (converter, channels, &error) ;
	if (state == NULL)
	{	fprintf (stderr, "src_new failed: %s\n", src_strerror (error)) ;
		return 1 ;
		}

	while (1)
	{	long offered = read_f32 (in, input, CHUNK_FRAMES, channels) ;
		int eof = (offered < CHUNK_FRAMES) ;

		memset (&data, 0, sizeof (data)) ;
		data.data_in = input ;
		data.input_frames = offered ;
		data.data_out = output ;
		data.output_frames = OUT_CAP_FRAMES ;
		data.src_ratio = ratio ;
		data.end_of_input = eof ;

		if (src_process (state, &data) != 0)
		{	fprintf (stderr, "src_process failed\n") ;
			return 1 ;
			}

		write_f32 (out, output, data.output_frames_gen, channels) ;
		total_in += data.input_frames_used ;
		total_out += data.output_frames_gen ;

		if (eof && data.output_frames_gen == 0)
			break ;
		}

	fprintf (stderr, "full: consumed=%ld produced=%ld\n", total_in, total_out) ;
	src_delete (state) ;
	fclose (in) ;
	fclose (out) ;
	return 0 ;
} /* run_full */

static int
run_split (const char *in_path, const char *out_path, const char *ckpt_path,
			int converter, int channels, double ratio)
{
	FILE *in = fopen (in_path, "rb"), *out = fopen (out_path, "wb") ;
	FILE *ckpt = fopen (ckpt_path, "wb") ;
	FILE *sidecar ;
	char sidecar_path [1024] ;
	float input [CHUNK_FRAMES * 8], output [OUT_CAP_FRAMES * 8] ;
	SRC_STATE *state ;
	SRC_DATA data ;
	int error, chunks = 0 ;
	long total_in = 0, total_out = 0 ;
	size_t ckpt_size ;
	void *blob ;

	if (in == NULL || out == NULL || ckpt == NULL)
	{	fprintf (stderr, "cannot open an output file\n") ;
		return 1 ;
		}

	state = src_new (converter, channels, &error) ;
	if (state == NULL)
	{	fprintf (stderr, "src_new failed: %s\n", src_strerror (error)) ;
		return 1 ;
		}

	/* Pause after the fourth chunk so the ring and fractional phase are live. */
	while (chunks < 4)
	{	long offered = read_f32 (in, input, CHUNK_FRAMES, channels) ;

		memset (&data, 0, sizeof (data)) ;
		data.data_in = input ;
		data.input_frames = offered ;
		data.data_out = output ;
		data.output_frames = OUT_CAP_FRAMES ;
		data.src_ratio = ratio ;
		data.end_of_input = 0 ;

		if (src_process (state, &data) != 0)
		{	fprintf (stderr, "src_process failed\n") ;
			return 1 ;
			}

		write_f32 (out, output, data.output_frames_gen, channels) ;
		total_in += data.input_frames_used ;
		total_out += data.output_frames_gen ;
		chunks++ ;
		}

	ckpt_size = src_checkpoint_size (state) ;
	if (ckpt_size == 0)
	{	fprintf (stderr, "checkpoint unsupported for this converter\n") ;
		return 1 ;
		}

	blob = malloc (ckpt_size) ;
	if (blob == NULL)
	{	fprintf (stderr, "out of memory\n") ;
		return 1 ;
		}

	/* Serialising never changes the live state. */
	if (src_checkpoint_write (state, blob, ckpt_size) != 0)
	{	fprintf (stderr, "src_checkpoint_write failed\n") ;
		return 1 ;
		}

	if (fwrite (blob, 1, ckpt_size, ckpt) != ckpt_size)
	{	fprintf (stderr, "failed to write checkpoint\n") ;
		return 1 ;
		}

	/* The caller's stream cursor is recorded outside the checkpoint. */
	snprintf (sidecar_path, sizeof (sidecar_path), "%s.cursor", ckpt_path) ;
	sidecar = fopen (sidecar_path, "w") ;
	if (sidecar == NULL)
	{	fprintf (stderr, "cannot write sidecar\n") ;
		return 1 ;
		}
	fprintf (sidecar, "%ld\n", total_in) ;

	fprintf (stderr, "split: consumed=%ld produced=%ld checkpoint_bytes=%zu\n",
			total_in, total_out, ckpt_size) ;

	free (blob) ;
	fclose (sidecar) ;
	fclose (ckpt) ;
	fclose (out) ;
	fclose (in) ;
	src_delete (state) ;
	return 0 ;
} /* run_split */

static int
run_resume (const char *in_path, const char *out_path, const char *ckpt_path,
			int converter, int channels, double ratio)
{
	FILE *in = fopen (in_path, "rb"), *out = fopen (out_path, "ab") ;
	FILE *ckpt = fopen (ckpt_path, "rb") ;
	FILE *sidecar ;
	char sidecar_path [1024] ;
	float input [CHUNK_FRAMES * 8], output [OUT_CAP_FRAMES * 8] ;
	SRC_STATE *state ;
	SRC_DATA data ;
	int error ;
	long consumed, total_out = 0 ;
	size_t ckpt_size ;
	void *blob ;

	if (in == NULL || out == NULL || ckpt == NULL)
	{	fprintf (stderr, "cannot open an input file\n") ;
		return 1 ;
		}

	if (fseek (ckpt, 0, SEEK_END) != 0)
		return 1 ;
	ckpt_size = (size_t) ftell (ckpt) ;
	rewind (ckpt) ;

	blob = malloc (ckpt_size) ;
	if (blob == NULL || fread (blob, 1, ckpt_size, ckpt) != ckpt_size)
	{	fprintf (stderr, "failed to read checkpoint\n") ;
		return 1 ;
		}

	/* Process mode checkpoints restore with a NULL callback. */
	state = src_checkpoint_read (blob, ckpt_size, NULL, NULL, &error) ;
	free (blob) ;
	fclose (ckpt) ;
	if (state == NULL)
	{	fprintf (stderr, "src_checkpoint_read failed: %s\n", src_strerror (error)) ;
		return 1 ;
		}

	/* Position the input at the first frame not consumed before the split. */
	snprintf (sidecar_path, sizeof (sidecar_path), "%s.cursor", ckpt_path) ;
	sidecar = fopen (sidecar_path, "r") ;
	if (sidecar == NULL || fscanf (sidecar, "%ld", &consumed) != 1)
	{	fprintf (stderr, "cannot read sidecar cursor\n") ;
		return 1 ;
		}
	fclose (sidecar) ;

	if (fseek (in, (long) ((size_t) consumed * (size_t) channels * sizeof (float)),
			SEEK_SET) != 0)
	{	fprintf (stderr, "cannot seek input\n") ;
		return 1 ;
		}

	(void) converter ;

	while (1)
	{	long offered = read_f32 (in, input, CHUNK_FRAMES, channels) ;
		int eof = (offered < CHUNK_FRAMES) ;

		memset (&data, 0, sizeof (data)) ;
		data.data_in = offered > 0 ? input : NULL ;
		data.input_frames = offered ;
		data.data_out = output ;
		data.output_frames = OUT_CAP_FRAMES ;
		data.src_ratio = ratio ;
		data.end_of_input = eof ;

		if (src_process (state, &data) != 0)
		{	fprintf (stderr, "src_process failed\n") ;
			return 1 ;
			}

		write_f32 (out, output, data.output_frames_gen, channels) ;
		total_out += data.output_frames_gen ;

		if (eof && data.output_frames_gen == 0)
			break ;
		}

	fprintf (stderr, "resume: produced=%ld\n", total_out) ;
	src_delete (state) ;
	fclose (out) ;
	fclose (in) ;
	return 0 ;
} /* run_resume */

int
main (int argc, char **argv)
{
	const char *mode ;

	if (argc != 7 && argc != 8)
	{	fprintf (stderr,
			"usage:\n"
			"  %s full   <in.f32> <out.f32> <conv> <channels> <ratio>\n"
			"  %s split  <in.f32> <out.f32> <ckpt>   <conv> <channels> <ratio>\n"
			"  %s resume <in.f32> <out.f32> <ckpt>   <conv> <channels> <ratio>\n",
			argv [0], argv [0], argv [0]) ;
		return 1 ;
		}

	mode = argv [1] ;

	if (strcmp (mode, "full") == 0)
	{
		if (argc != 7)
			return 1 ;
		return run_full (argv [2], argv [3], atoi (argv [4]),
						atoi (argv [5]), atof (argv [6])) ;
		}
	if (strcmp (mode, "split") == 0)
	{
		if (argc != 8)
			return 1 ;
		return run_split (argv [2], argv [3], argv [4], atoi (argv [5]),
						atoi (argv [6]), atof (argv [7])) ;
		}
	if (strcmp (mode, "resume") == 0)
	{
		if (argc != 8)
			return 1 ;
		return run_resume (argv [2], argv [3], argv [4], atoi (argv [5]),
						atoi (argv [6]), atof (argv [7])) ;
		}

	fprintf (stderr, "unknown mode '%s'\n", mode) ;
	return 1 ;
} /* main */
