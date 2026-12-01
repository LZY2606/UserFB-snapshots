/* example_c_cue_split_file - Split a FLAC file into one file per track
 * Copyright (C) 2025  Xiph.Org Foundation
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

/*
 * This example shows how to use FLAC__stream_cuesplit() to split a single
 * native FLAC file with an embedded CUESHEET into one FLAC file per track,
 * reading the source exactly once.
 *
 * The FILE-based callbacks below are a complete implementation of
 * FLAC__CueSplitIO: read() streams the source forwards, begin() opens a new
 * output, write() writes at an absolute offset (the splitter rewrites the
 * STREAMINFO block after encoding), and end() closes it.
 *
 * Complete API documentation can be found at:
 *   http://xiph.org/flac/api/
 */

#ifdef HAVE_CONFIG_H
#  include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "share/compat.h"
#include "FLAC/stream_cuesplit.h"

typedef struct {
	FILE *input;
	const char *output_prefix;
	FILE *current_output;   /* NULL between outputs */
	uint32_t current_track;
	uint32_t opened_outputs;
	FLAC__bool failed;
} Client;

static FLAC__StreamDecoderReadStatus read_cb(void *client_data, FLAC__byte buffer[], size_t *bytes)
{
	Client *client = (Client *)client_data;

	if(*bytes > 0) {
		*bytes = fread(buffer, sizeof(FLAC__byte), *bytes, client->input);
		if(ferror(client->input)) {
			client->failed = true;
			return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
		}
		else if(*bytes == 0)
			return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
		else
			return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
	}
	else
		return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
}

static FLAC__bool begin_cb(void *client_data, uint32_t track, FLAC__uint64 samples)
{
	Client *client = (Client *)client_data;
	char name[4096];

	(void)samples;
	if(snprintf(name, sizeof(name), "%s.%02u.flac", client->output_prefix, (unsigned)track) >= (int)sizeof(name)) {
		client->failed = true;
		return false;
	}
	client->current_output = fopen(name, "wb");
	if(client->current_output == NULL) {
		fprintf(stderr, "ERROR: cannot open %s\n", name);
		client->failed = true;
		return false;
	}
	client->current_track = track;
	client->opened_outputs++;
	return true;
}

static FLAC__bool write_cb(void *client_data, uint32_t track, FLAC__uint64 byte_offset, const FLAC__byte buffer[], size_t bytes)
{
	Client *client = (Client *)client_data;

	(void)track;
	if(client->current_output == NULL)
		return false;
	/* The splitter may rewrite the STREAMINFO block after the audio has been
	 * encoded, so the write offset is authoritative, not the file position. */
	if(fseeko(client->current_output, (FLAC__off_t)byte_offset, SEEK_SET) < 0)
		return false;
	if(bytes > 0 && fwrite(buffer, sizeof(FLAC__byte), bytes, client->current_output) != bytes)
		return false;
	return true;
}

static void end_cb(void *client_data, uint32_t track, FLAC__bool complete)
{
	Client *client = (Client *)client_data;

	(void)track;
	if(client->current_output != NULL) {
		if(fclose(client->current_output) != 0)
			client->failed = true;
		client->current_output = NULL;
	}
	if(!complete)
		fprintf(stderr, "WARNING: track %u was not completed\n", (unsigned)track);
}

int main(int argc, char *argv[])
{
	FLAC__CueSplitIO io;
	FLAC__CueSplitStatus status;
	FLAC__CueSplitPregapPolicy policy = FLAC__CUESPLIT_PREGAP_NEXT;
	Client client;
	int argi;

	if(argc < 2) {
		fprintf(stderr, "usage: %s [--pregap-previous] infile.flac outprefix\n", argv[0]);
		return 1;
	}
	argi = 1;
	if(strcmp(argv[argi], "--pregap-previous") == 0) {
		policy = FLAC__CUESPLIT_PREGAP_PREVIOUS;
		argi++;
	}
	if(argc - argi != 2) {
		fprintf(stderr, "usage: %s [--pregap-previous] infile.flac outprefix\n", argv[0]);
		return 1;
	}

	memset(&client, 0, sizeof(client));
	client.output_prefix = argv[argi + 1];
	client.input = fopen(argv[argi], "rb");
	if(client.input == NULL) {
		fprintf(stderr, "ERROR: cannot open %s\n", argv[argi]);
		return 1;
	}

	io.client_data = &client;
	io.read = read_cb;
	io.begin = begin_cb;
	io.write = write_cb;
	io.end = end_cb;

	status = FLAC__stream_cuesplit(&io, policy);

	if(client.current_output != NULL) {
		fclose(client.current_output);
		client.current_output = NULL;
	}
	fclose(client.input);

	if(status != FLAC__CUESPLIT_OK) {
		fprintf(stderr, "ERROR: cue split failed: status %d\n", (int)status);
		return 1;
	}
	printf("Wrote %u track file(s)\n", (unsigned)client.opened_outputs);
	return client.failed ? 1 : 0;
}
