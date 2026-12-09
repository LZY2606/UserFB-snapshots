// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzseek-cli.c
/// \brief      Command line front end for xzseek
///
/// Usage:
///   xzseek-cli FILE OFFSET LENGTH   Write LENGTH bytes from OFFSET to stdout
///   xzseek-cli -t FILE [WINDOW]     Read the whole file WINDOW bytes at
///                                   a time (default 1 MiB) and print the
///                                   size and CRC32 of the data
///   xzseek-cli -l FILE              Print the uncompressed size
//
///////////////////////////////////////////////////////////////////////////////

#include "xzseek.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lzma.h>


static int
fail(const char *path, int err)
{
	fprintf(stderr, "xzseek-cli: %s: %s\n", path, xzseek_strerror(err));
	return 10 + err;
}


int
main(int argc, char **argv)
{
	if (argc >= 3 && strcmp(argv[1], "-t") == 0) {
		const char *path = argv[2];
		size_t window = argc >= 4 ? strtoull(argv[3], NULL, 0)
				: (size_t)1 << 20;
		if (window == 0)
			window = 1;

		xzseek *z;
		int err = xzseek_open(&z, path);
		if (err != XZS_OK)
			return fail(path, err);

		uint8_t *buf = malloc(window);
		if (buf == NULL)
			return fail(path, XZS_ERR_MEM);

		uint64_t pos = 0;
		uint32_t crc = 0;
		while (true) {
			size_t got;
			err = xzseek_read(z, pos, buf, window, &got);
			if (err != XZS_OK) {
				free(buf);
				xzseek_close(z);
				return fail(path, err);
			}

			if (got == 0)
				break;

			crc = lzma_crc32(buf, got, crc);
			pos += got;
		}

		printf("%" PRIu64 " %08" PRIx32 "\n", pos, crc);
		free(buf);
		xzseek_close(z);
		return 0;
	}

	if (argc == 3 && strcmp(argv[1], "-l") == 0) {
		xzseek *z;
		const int err = xzseek_open(&z, argv[2]);
		if (err != XZS_OK)
			return fail(argv[2], err);

		printf("%" PRIu64 "\n", xzseek_size(z));
		xzseek_close(z);
		return 0;
	}

	if (argc != 4) {
		fprintf(stderr, "Usage: %s FILE OFFSET LENGTH\n"
				"       %s -t FILE [WINDOW]\n"
				"       %s -l FILE\n",
				argv[0], argv[0], argv[0]);
		return 2;
	}

	const char *path = argv[1];
	const uint64_t offset = strtoull(argv[2], NULL, 0);
	const size_t length = strtoull(argv[3], NULL, 0);

	xzseek *z;
	int err = xzseek_open(&z, path);
	if (err != XZS_OK)
		return fail(path, err);

	uint8_t *buf = malloc(length > 0 ? length : 1);
	if (buf == NULL)
		return fail(path, XZS_ERR_MEM);

	size_t got;
	err = xzseek_read(z, offset, buf, length, &got);
	if (err != XZS_OK) {
		free(buf);
		xzseek_close(z);
		return fail(path, err);
	}

	fwrite(buf, 1, got, stdout);
	free(buf);
	xzseek_close(z);
	return 0;
}
