// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.c
/// \brief      Reading and decoding single Blocks for xzseek
//
///////////////////////////////////////////////////////////////////////////////

#include "xzs_block.h"
#include "xzseek.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>


extern int
xzs_map_lzma_ret(lzma_ret ret)
{
	switch (ret) {
	case LZMA_OK:
	case LZMA_STREAM_END:
		return XZS_OK;
	case LZMA_MEM_ERROR:
	case LZMA_MEMLIMIT_ERROR:
		return XZS_ERR_MEM;
	case LZMA_FORMAT_ERROR:
		return XZS_ERR_FORMAT;
	case LZMA_OPTIONS_ERROR:
	case LZMA_UNSUPPORTED_CHECK:
		return XZS_ERR_UNSUPPORTED;
	default:
		return XZS_ERR_CORRUPT;
	}
}


extern int
xzs_read_at(int fd, uint8_t *buf, size_t size, uint64_t pos)
{
	size_t done = 0;
	while (done < size) {
		const ssize_t n = pread(fd, buf + done, size - done,
				(off_t)(pos + done));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return XZS_ERR_IO;
		}

		if (n == 0)
			return XZS_ERR_CORRUPT;

		done += (size_t)n;
	}

	return XZS_OK;
}


extern int
xzs_block_decode(int fd, const lzma_index_iter *iter, lzma_check check,
		uint8_t **out_buf, uint64_t *out_len)
{
	const uint64_t in_size = iter->block.total_size;
	const uint64_t out_size = iter->block.uncompressed_size;

	uint8_t *in = malloc(in_size);
	uint8_t *out = malloc(out_size);
	if (in == NULL || out == NULL) {
		free(in);
		free(out);
		return XZS_ERR_MEM;
	}

	int err = xzs_read_at(fd, in, in_size,
			iter->block.compressed_file_offset);
	if (err != XZS_OK)
		goto error;

	lzma_filter filters[LZMA_FILTERS_MAX + 1];
	lzma_block block = {
		.version = 1,
		.check = check,
		.filters = filters,
	};
	block.header_size = lzma_block_header_size_decode(in[0]);

	lzma_ret ret = lzma_block_header_decode(&block, NULL, in);
	if (ret != LZMA_OK) {
		err = xzs_map_lzma_ret(ret);
		goto error;
	}

	lzma_stream strm = LZMA_STREAM_INIT;
	ret = lzma_block_decoder(&strm, &block);
	lzma_filters_free(filters, NULL);
	if (ret != LZMA_OK) {
		err = xzs_map_lzma_ret(ret);
		goto error;
	}

	strm.next_in = in + block.header_size;
	strm.avail_in = in_size - block.header_size;
	strm.next_out = out;
	strm.avail_out = out_size;

	do {
		ret = lzma_code(&strm, LZMA_FINISH);
	} while (ret == LZMA_OK && strm.avail_out > 0 && strm.avail_in > 0);

	lzma_end(&strm);

	if (ret != LZMA_STREAM_END && strm.avail_out > 0) {
		err = ret == LZMA_OK ? XZS_ERR_CORRUPT : xzs_map_lzma_ret(ret);
		goto error;
	}

	free(in);
	*out_buf = out;
	*out_len = out_size;
	return XZS_OK;

error:
	free(in);
	free(out);
	return err;
}
