// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.c
/// \brief      Streaming single-Block decoding for xzseek
//
/// A Block is decoded incrementally instead of buffering its whole
/// uncompressed contents. Only liblzma's dictionary, one input chunk, and
/// one scratch chunk for discarding unrequested output are allocated, so
/// memory usage depends on the dictionary size, not on the Block size.
//
/// Both the sizes recorded in the Index and the sizes recorded in the Block
/// Header are validated against each other and against what the decoder
/// actually produced. The integrity check is always verified.
//
///////////////////////////////////////////////////////////////////////////////

#include "xzs_block.h"
#include "xzseek.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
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
xzs_block_reader_init(xzs_block_reader *b)
{
	memset(b, 0, sizeof(*b));
	b->fd = -1;

	b->in_buf = malloc(XZS_IO_CHUNK);
	b->skip_buf = malloc(XZS_IO_CHUNK);
	if (b->in_buf == NULL || b->skip_buf == NULL) {
		free(b->in_buf);
		free(b->skip_buf);
		b->in_buf = NULL;
		b->skip_buf = NULL;
		return XZS_ERR_MEM;
	}

	return XZS_OK;
}


static void
block_reader_reset(xzs_block_reader *b)
{
	if (b->strm_initialized) {
		lzma_end(&b->strm);
		b->strm_initialized = false;
	}

	b->active = false;
	b->finished = false;
	b->in_size = 0;
	b->in_pos = 0;
	b->in_base = 0;
	b->stalls = 0;
}


extern void
xzs_block_reader_end(xzs_block_reader *b)
{
	if (b == NULL)
		return;

	block_reader_reset(b);
	free(b->in_buf);
	free(b->skip_buf);
	b->in_buf = NULL;
	b->skip_buf = NULL;
}


/// Fill the input buffer with bytes that belong to this Block.
/// Returns XZS_OK if data is available, XZS_ERR_CORRUPT if the Block's
/// declared compressed size has been exhausted, or an I/O error.
static int
fill_input(xzs_block_reader *b)
{
	if (b->in_pos < b->in_size)
		return XZS_OK;

	const uint64_t consumed = b->in_base + b->in_size - b->comp_offset;
	if (consumed >= b->total_size)
		return XZS_ERR_CORRUPT;

	uint64_t remaining = b->total_size - consumed;
	size_t n = XZS_IO_CHUNK;
	if (remaining < n)
		n = (size_t)remaining;

	b->in_base += b->in_size;
	b->in_pos = 0;
	b->in_size = 0;

	const int err = xzs_read_at(b->fd, b->in_buf, n,
			b->comp_offset + consumed);
	if (err != XZS_OK)
		return err;

	b->in_size = n;
	return XZS_OK;
}


extern int
xzs_block_open(xzs_block_reader *b, int fd, uint64_t file_size,
		const lzma_index_iter *iter, lzma_check fallback_check)
{
	block_reader_reset(b);
	b->fd = fd;

	const uint64_t comp_offset = iter->block.compressed_file_offset;
	const uint64_t total_size = iter->block.total_size;
	const uint64_t unpadded_size = iter->block.unpadded_size;
	const uint64_t uncomp_size = iter->block.uncompressed_size;
	const uint64_t uncomp_start = iter->block.uncompressed_file_offset;

	b->comp_offset = comp_offset;
	b->total_size = total_size;
	b->uncomp_size = uncomp_size;
	b->uncomp_end = uncomp_start + uncomp_size;

	if (b->uncomp_end < uncomp_start)
		return XZS_ERR_CORRUPT;

	// Basic sanity of the Index values before trusting them.
	// Note: Unpadded Size doesn't have to be a multiple of four;
	// Total Size (which includes padding) does.
	if (total_size == 0 || unpadded_size == 0
			|| unpadded_size > total_size
			|| (total_size & 3) != 0
			|| total_size != ((unpadded_size + 3) & ~UINT64_C(3))
			|| unpadded_size > file_size
			|| comp_offset > file_size
			|| total_size > file_size - comp_offset)
		return XZS_ERR_CORRUPT;

	const lzma_check check = iter->stream.flags != NULL
			? iter->stream.flags->check : fallback_check;

	// This build supports all Check types that the .xz format defines.
	// Any other ID is reserved by the format, so a file using one is
	// invalid rather than merely unsupported.
	if ((unsigned int)check > LZMA_CHECK_ID_MAX
			|| !lzma_check_is_supported(check))
		return XZS_ERR_CORRUPT;

	b->check = check;

	// Read the Block Header and decode it. The header cannot be larger
	// than 1024 bytes and it is part of the unpadded size.
	if (unpadded_size < LZMA_BLOCK_HEADER_SIZE_MIN)
		return XZS_ERR_CORRUPT;

	// Read the first byte to learn the header size.
	uint8_t header[LZMA_BLOCK_HEADER_SIZE_MAX];
	uint8_t first;
	const int rerr = xzs_read_at(fd, &first, 1, comp_offset);
	if (rerr != XZS_OK)
		return rerr;

	b->header_size = lzma_block_header_size_decode(first);
	if (b->header_size < LZMA_BLOCK_HEADER_SIZE_MIN
			|| b->header_size > LZMA_BLOCK_HEADER_SIZE_MAX
			|| b->header_size > unpadded_size)
		return XZS_ERR_CORRUPT;

	if (xzs_read_at(fd, header, b->header_size, comp_offset) != XZS_OK)
		return XZS_ERR_CORRUPT;

	lzma_filter filters[LZMA_FILTERS_MAX + 1];
	lzma_block *block = &b->block;
	memset(block, 0, sizeof(*block));
	block->version = 1;
	block->header_size = b->header_size;
	block->check = check;
	block->filters = filters;

	const lzma_ret hret = lzma_block_header_decode(block, NULL, header);
	if (hret != LZMA_OK) {
		lzma_filters_free(filters, NULL);
		return xzs_map_lzma_ret(hret);
	}

	// Compressed Size in the Block Header (if present) must match the
	// Index. Unpadded Size includes the header and the Check field.
	if (block->compressed_size != LZMA_VLI_UNKNOWN
			&& lzma_block_unpadded_size(block) != unpadded_size) {
		lzma_filters_free(filters, NULL);
		return XZS_ERR_CORRUPT;
	}

	if (block->uncompressed_size != LZMA_VLI_UNKNOWN
			&& block->uncompressed_size != uncomp_size) {
		lzma_filters_free(filters, NULL);
		return XZS_ERR_CORRUPT;
	}

	// Give the decoder the values from the Index so that liblzma checks
	// them even when they were absent from the Block Header.
	const uint64_t check_size = lzma_check_size(check);
	if (unpadded_size < b->header_size + check_size) {
		lzma_filters_free(filters, NULL);
		return XZS_ERR_CORRUPT;
	}

	block->compressed_size = unpadded_size - b->header_size - check_size;

	// Leave Uncompressed Size unknown to the decoder. If it were set,
	// the decoder would stop producing output once that many bytes
	// were emitted, which makes it unable to proceed to Block Padding
	// and the Check field when the caller's output buffer happens
	// to fill exactly at the last byte. The actual output size is
	// verified against uncomp_size by our own byte counter, and the
	// Block Header's own Uncompressed Size (if present) was already
	// compared above.
	block->uncompressed_size = LZMA_VLI_UNKNOWN;

	// Calculate the dictionary memory usage before initializing the
	// decoder so that a corrupt header cannot trigger an excessive
	// allocation. The decoder itself uses the same calculation.
	const uint64_t memusage = lzma_raw_decoder_memusage(filters);
	if (memusage == UINT64_MAX) {
		lzma_filters_free(filters, NULL);
		return XZS_ERR_UNSUPPORTED;
	}

	lzma_stream strm = LZMA_STREAM_INIT;
	const lzma_ret iret = lzma_block_decoder(&strm, block);
	lzma_filters_free(filters, NULL);
	if (iret != LZMA_OK)
		return xzs_map_lzma_ret(iret);

	b->strm = strm;
	b->strm.avail_in = 0;
	b->strm.next_in = NULL;
	b->strm.avail_out = 0;
	b->strm.next_out = NULL;
	b->strm_initialized = true;
	b->active = true;
	b->in_size = 0;
	b->in_pos = 0;
	b->in_base = comp_offset + b->header_size;
	b->next_uncomp = uncomp_start;
	b->stalls = 0;

	return XZS_OK;
}


/// Run the decoder until it produces output, needs more input, or ends.
///
/// Every byte written to out[] is a real Block byte. Once the caller's
/// buffer is full the decode returns and the caller decides what to do;
/// xzs_block_finish() then drives the decoder with a discard buffer so
/// that Block Padding, the Check field, and the declared sizes get
/// verified even when the last requested byte filled the buffer exactly.
static int
drive(xzs_block_reader *b, uint8_t *out, size_t out_size, size_t *out_pos)
{
	bool no_progress = false;

	while (true) {
		if (b->strm.avail_in == 0) {
			const int ferr = fill_input(b);
			if (ferr != XZS_OK) {
				// Either the Block's declared compressed
				// size was reached but the decoder still
				// wants data, or reading the file failed.
				return ferr;
			}

			b->strm.next_in = b->in_buf + b->in_pos;
			b->strm.avail_in = b->in_size - b->in_pos;
		}

		b->strm.next_out = out + *out_pos;
		b->strm.avail_out = out_size - *out_pos;

		// LZMA_RUN keeps the decoder usable across refills; the
		// Block's end is detected by it returning LZMA_STREAM_END.
		const lzma_ret ret = lzma_code(&b->strm, LZMA_RUN);
		const size_t prev_out = *out_pos;
		const size_t prev_in = b->in_pos;
		*out_pos = out_size - b->strm.avail_out;
		b->in_pos = b->in_size - b->strm.avail_in;

		// Any progress resets the stall counter.
		if (*out_pos != prev_out || b->in_pos != prev_in) {
			b->stalls = 0;
			no_progress = false;
		}

		if (ret == LZMA_STREAM_END) {
			b->finished = true;
			b->active = false;

			// The decoder verified the sizes from the Block
			// Header and the integrity check.
			return XZS_OK;
		}

		if (ret == LZMA_OK) {
			// Return as soon as some output was produced or
			// the caller's buffer is full. Otherwise the
			// decoder needs more input.
			if (*out_pos > 0 || *out_pos == out_size)
				return XZS_OK;

			if (b->in_pos < b->in_size)
				return XZS_ERR_CORRUPT;

			continue;
		}

		if (ret == LZMA_BUF_ERROR) {
			// No progress. This is normal when the output
			// buffer filled exactly at the last Block byte;
			// the caller will call again with discard space
			// to let the decoder finish the Block. If it keeps
			// happening without any output, the Block is
			// genuinely stalled and thus corrupt.
			if (*out_pos > 0)
				return XZS_OK;

			if (b->in_pos < b->in_size)
				return XZS_ERR_CORRUPT;

			if (++b->stalls > 4 || no_progress)
				return XZS_ERR_CORRUPT;

			no_progress = true;
			continue;
		}

		return xzs_map_lzma_ret(ret);
	}
}


/// Decode and throw away exactly count bytes.
static int
discard(xzs_block_reader *b, uint64_t count)
{
	while (count > 0) {
		size_t chunk = XZS_IO_CHUNK;
		if (count < chunk)
			chunk = (size_t)count;

		size_t produced = 0;
		const int err = drive(b, b->skip_buf, chunk, &produced);
		if (err != XZS_OK)
			return err;

		if (produced == 0 && !b->finished)
			return XZS_ERR_CORRUPT;

		b->next_uncomp += produced;
		count -= produced;

		if (b->finished) {
			if (count != 0)
				return XZS_ERR_CORRUPT;

			break;
		}
	}

	return XZS_OK;
}


extern int
xzs_block_read(xzs_block_reader *b, uint64_t target, uint8_t *buf,
		size_t len, size_t *got)
{
	*got = 0;

	if (!b->active)
		return b->finished ? XZS_OK : XZS_ERR_CORRUPT;

	if (target < b->next_uncomp || target >= b->uncomp_end)
		return XZS_ERR_CORRUPT;

	while (*got < len) {
		const uint64_t pos = target + *got;
		uint64_t skip = 0;
		if (pos > b->next_uncomp)
			skip = pos - b->next_uncomp;

		if (skip > 0) {
			// Decode and discard data that precedes the target.
			const int err = discard(b, skip);
			if (err != XZS_OK)
				return err;

			continue;
		}

		// Now pos == b->next_uncomp.
		size_t produced = 0;
		const int err = drive(b, buf + *got, len - *got, &produced);
		if (err != XZS_OK)
			return err;

		*got += produced;
		b->next_uncomp += produced;

		if (b->finished) {
			// The decoder must have produced exactly the
			// uncompressed size from the Index.
			if (b->next_uncomp != b->uncomp_end)
				return XZS_ERR_CORRUPT;

			break;
		}

		// When the end of the Block is reached, drive the decoder
		// to the end so that the integrity check and the declared
		// sizes are verified even if no more bytes were requested.
		if (b->next_uncomp == b->uncomp_end)
			return xzs_block_finish(b);

		if (produced == 0)
			return XZS_ERR_CORRUPT;
	}

	return XZS_OK;
}


extern int
xzs_block_finish(xzs_block_reader *b)
{
	if (!b->active)
		return b->finished ? XZS_OK : XZS_ERR_CORRUPT;

	while (!b->finished) {
		size_t produced = 0;
		const int err = drive(b, b->skip_buf, XZS_IO_CHUNK, &produced);
		if (err != XZS_OK)
			return err;

		b->next_uncomp += produced;

		if (!b->finished && produced == 0)
			return XZS_ERR_CORRUPT;
	}

	// The decoder must have produced exactly the size from the Index.
	if (b->next_uncomp != b->uncomp_end)
		return XZS_ERR_CORRUPT;

	return XZS_OK;
}
