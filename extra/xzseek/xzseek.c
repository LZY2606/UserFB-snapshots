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

	/// Integrity check type of the first Stream, used as a fallback if
	/// a Block doesn't carry its own Stream Flags.
	lzma_check first_check;

	/// Streaming decoder for the Block that contains the most recently
	/// accessed offset. Sequential reads continue from here, so the
	/// same Block doesn't need to be decoded again.
	xzs_block_reader reader;
	bool reader_open;

	/// Block number (in the file) of the reader's Block.
	uint64_t reader_block_number;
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
			if (pos > z->file_size) {
				err = XZS_ERR_CORRUPT;
				break;
			}

			uint64_t left = z->file_size - pos;
			if (left == 0) {
				// The decoder still wants input but there
				// is nothing left in the file.
				err = XZS_ERR_CORRUPT;
				break;
			}

			size_t n = sizeof(inbuf);
			if (left < n)
				n = (size_t)left;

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

	z->fd = -1;

	const int ierr = xzs_block_reader_init(&z->reader);
	if (ierr != XZS_OK) {
		xzseek_close(z);
		return ierr;
	}

	z->fd = open(path, O_RDONLY);
	if (z->fd == -1) {
		xzseek_close(z);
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

		// A file whose Magic Bytes don't match isn't a .xz file
		// at all. Anything else that makes the Index decoder fail
		// means that the standard .xz tools would reject the file
		// as corrupt, so report it as such rather than inventing
		// a separate category.
		if (err == XZS_ERR_FORMAT)
			return XZS_ERR_CORRUPT;

		return err;
	}

	lzma_index_iter iter;
	lzma_index_iter_init(&iter, z->idx);
	if (lzma_index_iter_next(&iter, LZMA_INDEX_ITER_STREAM)) {
		xzseek_close(z);
		return XZS_ERR_CORRUPT;
	}

	// Every Stream's Flags are stored in the Index. A missing check type
	// cannot be handled.
	if (iter.stream.flags == NULL) {
		xzseek_close(z);
		return XZS_ERR_CORRUPT;
	}

	z->first_check = iter.stream.flags->check;

	// As in xzs_block_open(): this build supports every Check type
	// defined by the .xz format, so an unsupported ID is invalid.
	if (!lzma_check_is_supported(z->first_check)
			|| (unsigned int)z->first_check > LZMA_CHECK_ID_MAX) {
		xzseek_close(z);
		return XZS_ERR_CORRUPT;
	}

	*out = z;
	return XZS_OK;
}


extern uint64_t
xzseek_size(const xzseek *z)
{
	return lzma_index_uncompressed_size(z->idx);
}


extern int
xzseek_read(xzseek *z, uint64_t offset, uint8_t *buf, size_t len,
		size_t *got)
{
	if (z == NULL || got == NULL || (buf == NULL && len > 0))
		return XZS_ERR_ARG;

	*got = 0;

	while (*got < len) {
		if (offset > UINT64_MAX - *got)
			return XZS_ERR_ARG;

		const uint64_t pos = offset + *got;

		lzma_index_iter iter;
		lzma_index_iter_init(&iter, z->idx);
		if (lzma_index_iter_locate(&iter, pos))
			break; // End of the uncompressed data

		const uint64_t block_end = iter.block.uncompressed_file_offset
				+ iter.block.uncompressed_size;

		// Locate() never returns an empty Block for a valid offset,
		// but guard against a broken Index anyway.
		if (iter.block.uncompressed_size == 0 || pos >= block_end)
			return XZS_ERR_CORRUPT;

		// Reuse the current Block decoder only when reading continues
		// forward from where it stopped. A read that starts earlier
		// in the same Block needs a fresh decode from its beginning.
		if (!z->reader_open
				|| z->reader_block_number
					!= iter.block.number_in_file
				|| pos < z->reader.next_uncomp) {
			const int err = xzs_block_open(&z->reader, z->fd,
					z->file_size, &iter, z->first_check);
			if (err != XZS_OK)
				return err;

			z->reader_open = true;
			z->reader_block_number = iter.block.number_in_file;
		}

		size_t n = len - *got;
		if (block_end - pos < n)
			n = (size_t)(block_end - pos);

		size_t produced = 0;
		const int err = xzs_block_read(&z->reader, pos,
				buf + *got, n, &produced);
		if (err != XZS_OK)
			return err;

		*got += produced;

		if (produced < n) {
			// The Block ended before all requested bytes were
			// produced. xzs_block_read() has already verified
			// the Block's size, so stop here.
			break;
		}
	}

	return XZS_OK;
}


extern void
xzseek_close(xzseek *z)
{
	if (z == NULL)
		return;

	xzs_block_reader_end(&z->reader);

	if (z->fd != -1)
		close(z->fd);

	lzma_index_end(z->idx, NULL);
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
