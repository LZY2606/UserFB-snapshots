/*
** Copyright (C) 2026 libsndfile contributors
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU Lesser General Public License as published
** by the Free Software Foundation; either version 2.1 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
** Lesser General Public License for more details.
**
** You should have received a copy of the GNU Lesser General Public License
** along with this program; if not, write to the Free Software
** Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
*/

/*
** caf_alac_cut.c -- command line example for sf_caf_alac_cut().
**
** Usage:
**
**     caf_alac_cut <input.caf> <output.caf> <start_frame> <frame_count>
**
** Cuts the half-open interval [start_frame, start_frame + frame_count)
** from the input CAF/ALAC file's audible (valid) timeline. The ALAC
** packets intersecting the interval are copied without re-encoding;
** the output pakt table describes the in-packet trimming.
**
** Example:
**
**     caf_alac_cut input.caf cut.caf 4096 8192
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sndfile.h>

static void
print_usage (const char *prog)
{	printf ("Usage: %s <input.caf> <output.caf> <start_frame> <frame_count>\n", prog) ;
	printf ("  Cut the half-open interval [start_frame, start_frame + frame_count)\n") ;
	printf ("  from a seekable CAF/ALAC16/24 file without re-encoding.\n") ;
} /* print_usage */

static int
parse_frame_arg (const char *text, sf_count_t *value)
{	char *end = NULL ;
	long long v ;

	if (text == NULL || *text == '\0')
		return -1 ;

	v = strtoll (text, &end, 10) ;
	if (end == text || *end != '\0' || v < 0)
		return -1 ;

	*value = (sf_count_t) v ;
	return 0 ;
} /* parse_frame_arg */

int
main (int argc, char **argv)
{	const char *input, *output ;
	sf_count_t start, frames ;
	int rc ;

	if (argc != 5)
	{	print_usage (argc > 0 ? argv [0] : "caf_alac_cut") ;
		return 2 ;
	} ;

	input = argv [1] ;
	output = argv [2] ;

	if (parse_frame_arg (argv [3], &start) != 0)
	{	fprintf (stderr, "%s: invalid start frame '%s'\n", argv [0], argv [3]) ;
		return 2 ;
	} ;

	/* frame_count must be strictly positive; parse then check. */
	if (parse_frame_arg (argv [4], &frames) != 0 || frames <= 0)
	{	fprintf (stderr, "%s: frame count must be a positive integer, got '%s'\n",
				argv [0], argv [4]) ;
		return 2 ;
	} ;

	rc = sf_caf_alac_cut (input, output, start, frames) ;
	if (rc != 0)
	{	fprintf (stderr, "%s: sf_caf_alac_cut ('%s' -> '%s', start=%lld frames=%lld) failed "
				"with code %d\n",
				argv [0], input, output, (long long) start, (long long) frames, rc) ;
		return 1 ;
	} ;

	printf ("caf_alac_cut: %s [%lld, %lld) -> %s (ok)\n",
			input, (long long) start, (long long) (start + frames), output) ;

	/* Report the result through the ordinary libsndfile reader path. */
	{	SF_INFO info ;
		SNDFILE *f ;

		memset (&info, 0, sizeof (info)) ;
		f = sf_open (output, SFM_READ, &info) ;
		if (f == NULL)
		{	fprintf (stderr, "%s: warning: cut output could not be reopened: %s\n",
					argv [0], sf_strerror (NULL)) ;
			return 0 ;
		} ;

		printf ("caf_alac_cut: output frames=%lld channels=%d samplerate=%d format=0x%x\n",
				(long long) info.frames, info.channels, info.samplerate, info.format) ;
		sf_close (f) ;
	} ;

	return 0 ;
} /* main */
