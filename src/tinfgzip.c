/*
 * tinfgzip - tiny gzip decompressor
 *
 * Copyright (c) 2003-2019 Joergen Ibsen
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 *   1. The origin of this software must not be misrepresented; you must
 *      not claim that you wrote the original software. If you use this
 *      software in a product, an acknowledgment in the product
 *      documentation would be appreciated but is not required.
 *
 *   2. Altered source versions must be plainly marked as such, and must
 *      not be misrepresented as being the original software.
 *
 *   3. This notice may not be removed or altered from any source
 *      distribution.
 */

#include "tinf.h"

#include <stddef.h>

typedef enum {
	FTEXT    = 1,
	FHCRC    = 2,
	FEXTRA   = 4,
	FNAME    = 8,
	FCOMMENT = 16
} tinf_gzip_flag;

static unsigned int read_le16(const unsigned char *p)
{
	return ((unsigned int) p[0])
	     | ((unsigned int) p[1] << 8);
}

static unsigned int read_le32(const unsigned char *p)
{
	return ((unsigned int) p[0])
	     | ((unsigned int) p[1] << 8)
	     | ((unsigned int) p[2] << 16)
	     | ((unsigned int) p[3] << 24);
}

int tinf_gzip_uncompress(void *dest, unsigned int *destLen,
                         const void *source, unsigned int sourceLen)
{
	const unsigned char *src = (const unsigned char *) source;
	const unsigned char *src_end;
	const unsigned char *payload_end;
	const unsigned char *p;
	unsigned char *dst = (unsigned char *) dest;
	unsigned int dlen, crc32;
	unsigned int payload_len;
	int res;
	unsigned char flg;

	if (dest == NULL || destLen == NULL || source == NULL) {
		return TINF_DATA_ERROR;
	}

	/* -- Check header -- */

	/* Check room for at least 10 byte header and 8 byte trailer */
	if (sourceLen < 18) {
		return TINF_DATA_ERROR;
	}

	src_end = src + sourceLen;

	/* The last 8 bytes are the CRC32 and ISIZE trailer */
	payload_end = src_end - 8;

	/* Check id bytes */
	if (src[0] != 0x1F || src[1] != 0x8B) {
		return TINF_DATA_ERROR;
	}

	/* Check method is deflate */
	if (src[2] != 8) {
		return TINF_DATA_ERROR;
	}

	/* Get flag byte */
	flg = src[3];

	/* Check that reserved bits are zero */
	if (flg & 0xE0) {
		return TINF_DATA_ERROR;
	}

	/* -- Find start of compressed data -- */

	/* Skip base header of 10 bytes */
	p = src + 10;

	/* Skip extra data if present */
	if (flg & FEXTRA) {
		unsigned int xlen;

		if ((size_t) (payload_end - p) < 2) {
			return TINF_DATA_ERROR;
		}

		xlen = read_le16(p);
		p += 2;

		if ((size_t) (payload_end - p) < xlen) {
			return TINF_DATA_ERROR;
		}

		p += xlen;
	}

	/* Skip file name if present */
	if (flg & FNAME) {
		while (p < payload_end && *p != 0) {
			++p;
		}

		if (p >= payload_end) {
			return TINF_DATA_ERROR;
		}

		++p; /* Skip terminating NUL */
	}

	/* Skip file comment if present */
	if (flg & FCOMMENT) {
		while (p < payload_end && *p != 0) {
			++p;
		}

		if (p >= payload_end) {
			return TINF_DATA_ERROR;
		}

		++p; /* Skip terminating NUL */
	}

	/* Check header crc if present */
	if (flg & FHCRC) {
		unsigned int hcrc;

		if ((size_t) (payload_end - p) < 2) {
			return TINF_DATA_ERROR;
		}

		hcrc = read_le16(p);

		if (hcrc != (tinf_crc32(src, (unsigned int) (p - src)) & 0x0000FFFFU)) {
			return TINF_DATA_ERROR;
		}

		p += 2;
	}

	/* -- Get decompressed length and CRC32 from trailer -- */

	dlen = read_le32(src_end - 4);
	crc32 = read_le32(src_end - 8);

	if (dlen > *destLen) {
		return TINF_BUF_ERROR;
	}

	/* -- Decompress data -- */

	if (p > payload_end) {
		return TINF_DATA_ERROR;
	}

	payload_len = (unsigned int) (payload_end - p);

	if (payload_len == 0) {
		return TINF_DATA_ERROR;
	}

	res = tinf_uncompress(dst, destLen, p, payload_len);

	if (res != TINF_OK) {
		return TINF_DATA_ERROR;
	}

	if (*destLen != dlen) {
		return TINF_DATA_ERROR;
	}

	/* -- Check CRC32 checksum -- */

	if (crc32 != tinf_crc32(dst, dlen)) {
		return TINF_DATA_ERROR;
	}

	return TINF_OK;
}
