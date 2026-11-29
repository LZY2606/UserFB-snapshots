/*
	Audio File Library

	Copyright (C) 2024, Audio File Library contributors

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 2 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License along
	with this program; if not, write to the Free Software Foundation, Inc.,
	51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

/*
	splice.c

	C example of in-place AIFF editing with afSpliceFrames().

	The file is opened with the "r+" edit mode.  Frames are supplied
	as the file's native big-endian interleaved PCM bytes; no virtual
	format conversion is performed on the splice input.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "audiofile.h"

static void put_be16(unsigned char *p, int16_t sample)
{
	uint16_t u = (uint16_t) sample;
	p[0] = (unsigned char) (u >> 8);
	p[1] = (unsigned char) u;
}

int main(void)
{
	const char *dir = getenv("TMPDIR");
	char name[256];
	if (dir && *dir)
		snprintf(name, sizeof (name), "%s/aiff-splice-c-XXXXXX",
			dir);
	else
		snprintf(name, sizeof (name), "/tmp/aiff-splice-c-XXXXXX");

	int fd = mkstemp(name);
	if (fd < 0)
	{
		perror("mkstemp");
		return EXIT_FAILURE;
	}
	close(fd);

	/* Create a small mono, 16-bit AIFF file. */
	AFfilesetup setup = afNewFileSetup();
	afInitFileFormat(setup, AF_FILE_AIFF);
	afInitChannels(setup, AF_DEFAULT_TRACK, 1);
	afInitSampleFormat(setup, AF_DEFAULT_TRACK, AF_SAMPFMT_TWOSCOMP, 16);
	afInitRate(setup, AF_DEFAULT_TRACK, 44100.0);

	AFfilehandle writer = afOpenFile(name, "w", setup);
	afFreeFileSetup(setup);
	if (!writer)
	{
		fprintf(stderr, "could not create '%s'\n", name);
		unlink(name);
		return EXIT_FAILURE;
	}

	int16_t original[8];
	for (int i = 0; i < 8; i++)
		original[i] = (int16_t) (10 * (i + 1));
	afWriteFrames(writer, AF_DEFAULT_TRACK, original, 8);
	afCloseFile(writer);

	/* Reopen the existing file for in-place editing. */
	AFfilehandle file = afOpenFile(name, "r+", NULL);
	if (!file)
	{
		fprintf(stderr, "edit open was rejected for '%s'\n", name);
		unlink(name);
		return EXIT_FAILURE;
	}

	printf("frames before splice: %lld\n",
		(long long) afGetFrameCount(file, AF_DEFAULT_TRACK));

	/*
		Build two frames of native big-endian interleaved PCM.
		For mono 16-bit data each frame is one two-byte sample.
	*/
	unsigned char insertPCM[2 * 2];
	put_be16(insertPCM, 777);
	put_be16(insertPCM + 2, 888);

	/* Insert the two frames at frame position 4. */
	if (afSpliceFrames(file, AF_DEFAULT_TRACK, 4, 0, insertPCM, 2) != 0)
	{
		fprintf(stderr, "insertion failed\n");
		afCloseFile(file);
		unlink(name);
		return EXIT_FAILURE;
	}

	/* Delete the three frames now spanning positions 1..3. */
	if (afSpliceFrames(file, AF_DEFAULT_TRACK, 1, 3, NULL, 0) != 0)
	{
		fprintf(stderr, "deletion failed\n");
		afCloseFile(file);
		unlink(name);
		return EXIT_FAILURE;
	}

	AFframecount remaining = afGetFrameCount(file, AF_DEFAULT_TRACK);
	printf("frames after splice:  %lld\n", (long long) remaining);

	/* The handle reflects the new file immediately. */
	int16_t *samples = calloc((size_t) remaining, sizeof (int16_t));
	afSeekFrame(file, AF_DEFAULT_TRACK, 0);
	afReadFrames(file, AF_DEFAULT_TRACK, samples, (int) remaining);
	for (AFframecount i = 0; i < remaining; i++)
		printf("%lld: %d\n", (long long) i, samples[i]);
	free(samples);

	afCloseFile(file);
	unlink(name);
	return EXIT_SUCCESS;
}
