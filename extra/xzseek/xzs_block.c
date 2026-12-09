// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.c
/// \brief      Reading and decoding single Blocks for xzseek
///
/// The Block is never copied into a buffer sized by the Index: the Index
/// values are untrusted and may claim enormous sizes. Instead the Block
/// Header is read in its (at most 1024 bytes) and the compressed data is
/// fed to liblzma in fixed-size chunks while the uncompressed output is
/// produced into a fixed-size staging buffer. Only the requested slice is
/// copied to the caller.
//
///////////////////////////////////////////////////////////////////////////////

#include "xzs_block.h"
#include "xzseek.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


/// Size of the chunk used for reading compressed Block data.
#define XZS_IN_CHUNK  (64u << 10)

/// Size of the staging buffer for decoded data.
#define XZS_OUT_CHUNK (64u << 10)

/// Largest single allocation liblzma may make while decoding a Block.
/// This bounds forged dictionary sizes and similar Index/Header claims.
/// Legitimate .xz files in the supported test set need at most tens of MiB
/// (the largest common preset dictionary is 64 MiB).
#define XZS_ALLOC_LIMIT (512ull << 20)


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
xzs_read_some(int fd, uint8_t *buf, size_t size, uint64_t pos, size_t *n)
{
	while (true) {
		const ssize_t r = pread(fd, buf, size, (off_t)pos);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return XZS_ERR_IO;
		}

		*n = (size_t)r;
		return XZS_OK;
	}
}


/// Allocator that refuses allocations larger than XZS_ALLOC_LIMIT. This
/// keeps a forged Block Header (e.g. a multi-GiB LZMA2 dictionary) from
/// causing an enormous allocation or an AddressSanitizer abort.
struct xzs_cap_alloc {
	lzma_allocator alloc;
};


static void *
xzs_cap_alloc(void *opaque, size_t nmemb, size_t size)
{
	(void)opaque;

	/* liblzma uses nmemb == 1, but honor the calloc-style signature. */
	if (nmemb == 0 || size == 0 || nmemb > XZS_ALLOC_LIMIT / size)
		return NULL;

	const size_t total = nmemb * size;
	if (total > XZS_ALLOC_LIMIT)
		return NULL;

	return malloc(total);
}


static void
xzs_cap_free(void *opaque, void *ptr)
{
	(void)opaque;
	free(ptr);
}


extern int
xzs_block_extract(int fd, const lzma_index_iter *iter,
		uint64_t skip, uint8_t *out, size_t want, size_t *got)
{
	*got = 0;

	const uint64_t comp_off = iter->block.compressed_file_offset;
	const lzma_check check = iter->stream.flags->check;

	// Read just the first byte to learn the Block Header size, then the
	// header itself. The header is at most LZMA_BLOCK_HEADER_SIZE_MAX.
	uint8_t first;
	int err = xzs_read_at(fd, &first, 1, comp_off);
	if (err != XZS_OK)
		return err;

	const uint32_t header_size = lzma_block_header_size_decode(first);
	if (header_size < LZMA_BLOCK_HEADER_SIZE_MIN
			|| header_size > LZMA_BLOCK_HEADER_SIZE_MAX
			|| (header_size & 3) != 0)
		return XZS_ERR_CORRUPT;

	uint8_t header[LZMA_BLOCK_HEADER_SIZE_MAX];
	err = xzs_read_at(fd, header, header_size, comp_off);
	if (err != XZS_OK)
		return err;

	lzma_filter filters[LZMA_FILTERS_MAX + 1];
	lzma_block block;
	memset(&block, 0, sizeof(block));
	block.version = 1;
	block.check = check;
	block.filters = filters;
	block.header_size = header_size;

	lzma_ret ret = lzma_block_header_decode(&block, NULL, header);
	if (ret != LZMA_OK)
		return XZS_ERR_CORRUPT;

	// Give the Block decoder the sizes recorded in the Index Record.
	// It then verifies the actual decoded sizes against them (and the
	// Block decoder also validates the Block Check to completion).
	block.uncompressed_size = iter->block.uncompressed_size;
	if (lzma_block_compressed_size(&block,
			iter->block.unpadded_size) != LZMA_OK) {
		lzma_filters_free(filters, NULL);
		return XZS_ERR_CORRUPT;
	}

	struct xzs_cap_alloc cap;
	cap.alloc.alloc = &xzs_cap_alloc;
	cap.alloc.free = &xzs_cap_free;
	cap.alloc.opaque = &cap;

	lzma_stream strm = LZMA_STREAM_INIT;
	strm.allocator = &cap.alloc;

	ret = lzma_block_decoder(&strm, &block);
	// The decoder has copied the filter chain; free the decoded options.
	lzma_filters_free(filters, NULL);
	if (ret != LZMA_OK)
		return XZS_ERR_CORRUPT;

	uint8_t inbuf[XZS_IN_CHUNK];
	uint8_t outbuf[XZS_OUT_CHUNK];

	uint64_t file_pos = comp_off + header_size;
	bool input_eof = false;
	unsigned stall = 0;
	int result = XZS_OK;

	strm.next_in = inbuf;
	strm.avail_in = 0;
	strm.next_out = outbuf;
	strm.avail_out = sizeof(outbuf);

	uint64_t skipped = 0;
	size_t produced_total = 0;

	while (true) {
		if (strm.avail_in == 0 && !input_eof) {
			size_t n = 0;
			err = xzs_read_some(fd, inbuf, sizeof(inbuf),
					file_pos, &n);
			if (err != XZS_OK) {
				result = err;
				break;
			}

			file_pos += n;
			if (n == 0)
				input_eof = true;

			strm.next_in = inbuf;
			strm.avail_in = n;
		}

		const size_t in_before = strm.avail_in;
		strm.next_out = outbuf;
		strm.avail_out = sizeof(outbuf);

		ret = lzma_code(&strm, LZMA_RUN);

		const size_t produced = sizeof(outbuf) - strm.avail_out;
		produced_total += produced;

		// Discard the prefix requested by skip, then copy the part
		// that belongs to the caller's range.
		const uint8_t *p = outbuf;
		size_t left = produced;

		if (skipped < skip) {
			const uint64_t drop64 = skip - skipped;
			const size_t drop = drop64 < left
					? (size_t)drop64 : left;
			p += drop;
			left -= drop;
			skipped += drop;
		}

		if (left > 0 && *got < want) {
			size_t copy = want - *got;
			if (copy > left)
				copy = left;
			memcpy(out + *got, p, copy);
			*got += copy;
		}

		if (ret == LZMA_STREAM_END) {
			// The Block finished and its Check and Index sizes
			// were verified by liblzma.
			result = XZS_OK;
			break;
		}

		if (ret != LZMA_OK) {
			result = XZS_ERR_CORRUPT;
			break;
		}

		// Guard against a decoder that keeps returning LZMA_OK
		// without consuming input or producing output (a truncated
		// Block waiting for bytes that will never arrive).
		const bool progress = produced > 0
				|| strm.avail_in < in_before;
		if (progress) {
			stall = 0;
		} else if (++stall >= 4 || input_eof) {
			result = XZS_ERR_CORRUPT;
			break;
		}
	}

	lzma_end(&strm);

	// A Block that produced fewer bytes than the Index claims (or the
	// caller asked for more than the Block contains) is handled by the
	// caller walking to the next Block; liblzma has already rejected
	// Index size mismatches above. The produced_total variable is only
	// here to keep the accounting explicit for future debugging.
	(void)produced_total;

	return result;
}
