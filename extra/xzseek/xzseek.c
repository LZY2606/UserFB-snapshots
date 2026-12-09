// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzseek.c
/// \brief      Random access reads from .xz files
//
///////////////////////////////////////////////////////////////////////////////

#include "xzseek.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <lzma.h>

#include "xzs_block.h"


struct xzseek {
	int fd;
	uint64_t file_size;

	lzma_index *idx;

	/// Integrity check type used by the Blocks
	lzma_check check;

	/// The most recently decoded Block is kept so that sequential
	/// reads don't need to decode the same Block again.
	uint8_t *cache;
	uint64_t cache_start;
	uint64_t cache_size;
};


static int
decode_index(xzseek *z)
{
	lzma_stream strm = LZMA_STREAM_INIT;
	lzma_ret ret = lzma_file_info_decoder(&strm, &z->idx, UINT64_MAX,
			z->file_size);
	if (ret != LZMA_OK)
		return xzs_map_lzma_ret(ret);

	uint8_t inbuf[8192];
	uint64_t pos = 0;
	int err = XZS_OK;

	while (true) {
		if (strm.avail_in == 0) {
			size_t n = sizeof(inbuf);
			if (z->file_size - pos < n)
				n = (size_t)(z->file_size - pos);

			err = xzs_read_at(z->fd, inbuf, n, pos);
			if (err != XZS_OK)
				break;

			strm.next_in = inbuf;
			strm.avail_in = n;
			pos += n;
		}

		ret = lzma_code(&strm, LZMA_RUN);
		if (ret == LZMA_SEEK_NEEDED) {
			if (strm.seek_pos > z->file_size) {
				err = XZS_ERR_CORRUPT;
				break;
			}

			pos = strm.seek_pos;
			strm.avail_in = 0;
			continue;
		}

		if (ret == LZMA_STREAM_END)
			break;

		if (ret != LZMA_OK) {
			err = xzs_map_lzma_ret(ret);
			break;
		}
	}

	lzma_end(&strm);
	return err;
}


extern int
xzseek_open(xzseek **out, const char *path)
{
	if (out == NULL || path == NULL)
		return XZS_ERR_ARG;

	*out = NULL;

	xzseek *z = calloc(1, sizeof(*z));
	if (z == NULL)
		return XZS_ERR_MEM;

	z->fd = open(path, O_RDONLY);
	if (z->fd == -1) {
		free(z);
		return XZS_ERR_IO;
	}

	struct stat st;
	if (fstat(z->fd, &st) != 0) {
		xzseek_close(z);
		return XZS_ERR_IO;
	}

	z->file_size = (uint64_t)st.st_size;

	const int err = decode_index(z);
	if (err != XZS_OK) {
		xzseek_close(z);
		return err;
	}

	lzma_index_iter iter;
	lzma_index_iter_init(&iter, z->idx);
	if (lzma_index_iter_next(&iter, LZMA_INDEX_ITER_STREAM)) {
		xzseek_close(z);
		return XZS_ERR_CORRUPT;
	}

	z->check = iter.stream.flags->check;

	*out = z;
	return XZS_OK;
}


extern uint64_t
xzseek_size(const xzseek *z)
{
	return lzma_index_uncompressed_size(z->idx);
}


/// Decode the whole Block described by iter into z->cache.
static int
decode_block(xzseek *z, const lzma_index_iter *iter)
{
	free(z->cache);
	z->cache = NULL;
	z->cache_size = 0;

	uint8_t *out;
	uint64_t out_size;
	const int err = xzs_block_decode(z->fd, iter, z->check,
			&out, &out_size);
	if (err != XZS_OK)
		return err;

	z->cache = out;
	z->cache_start = iter->block.uncompressed_file_offset;
	z->cache_size = out_size;
	return XZS_OK;
}


extern int
xzseek_read(xzseek *z, uint64_t offset, uint8_t *buf, size_t len,
		size_t *got)
{
	if (z == NULL || got == NULL || (buf == NULL && len > 0))
		return XZS_ERR_ARG;

	*got = 0;

	while (*got < len) {
		const uint64_t pos = offset + *got;

		if (z->cache == NULL || pos < z->cache_start
				|| pos - z->cache_start >= z->cache_size) {
			lzma_index_iter iter;
			lzma_index_iter_init(&iter, z->idx);
			if (lzma_index_iter_locate(&iter, pos))
				break; // End of the uncompressed data

			const int err = decode_block(z, &iter);
			if (err != XZS_OK)
				return err;

			if (z->cache_size == 0)
				return XZS_ERR_CORRUPT;
		}

		const uint64_t avail = z->cache_size - (pos - z->cache_start);
		size_t n = len - *got;
		if (n > avail)
			n = (size_t)avail;

		memcpy(buf + *got, z->cache + (pos - z->cache_start), n);
		*got += n;
	}

	return XZS_OK;
}


extern void
xzseek_close(xzseek *z)
{
	if (z == NULL)
		return;

	if (z->fd != -1)
		close(z->fd);

	lzma_index_end(z->idx, NULL);
	free(z->cache);
	free(z);
}


extern const char *
xzseek_strerror(int err)
{
	switch (err) {
	case XZS_OK:
		return "No error";
	case XZS_ERR_IO:
		return "Read error";
	case XZS_ERR_FORMAT:
		return "File format not recognized";
	case XZS_ERR_CORRUPT:
		return "Compressed data is corrupt";
	case XZS_ERR_UNSUPPORTED:
		return "Unsupported options";
	case XZS_ERR_MEM:
		return "Cannot allocate memory";
	case XZS_ERR_ARG:
		return "Invalid argument";
	}

	return "Unknown error";
}
