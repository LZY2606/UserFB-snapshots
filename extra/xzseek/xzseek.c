// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzseek.c
/// \brief      Random access reads from .xz files
///
/// Two read paths share the same parsed Index:
///
///  - A monotonic sequential sweep (offset starting at 0 and advancing by
///    the returned byte count) is served by a liblzma stream decoder with
///    LZMA_CONCATENATED. This performs exactly the validation that
///    "xz -t" performs, including Block Check verification, the
///    Index-vs-Blocks size hash, Stream Footer checks and Stream Padding
///    rules. Each byte is decoded once, so sequential throughput is close
///    to plain liblzma streaming.
///
///  - Any other offset is served by Index-guided Block extraction
///    (xzs_block_extract): the Block containing the offset is decoded with
///    fixed-size buffers from its start, the prefix up to the offset is
///    discarded, and only the requested slice is copied out. No buffer is
///    ever sized from an Index value, so a forged Index cannot trigger a
///    huge allocation.
//
///////////////////////////////////////////////////////////////////////////////

#include "xzseek.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <lzma.h>

#include "xzs_block.h"


/// Chunk size for the sequential decoder's compressed input and for its
/// decoded-output staging buffer. Kept small so that a large single Block
/// only needs liblzma's dictionary plus these fixed buffers in RSS.
#define XZS_SEQ_BUF (64u << 10)

/// Memory limit passed to the sequential stream decoder. It is far above
/// every dictionary used by normal .xz files (xz -9 uses 64 MiB) but keeps
/// a forged multi-GiB dictionary from causing a giant allocation.
#define XZS_SEQ_MEMLIMIT (512ull << 20)


/// State of the monotonic sequential decode path.
struct xzseek_seq {
	lzma_stream strm;

	bool inited;   ///< lzma_stream_decoder() succeeded
	bool ended;    ///< LZMA_STREAM_END was reached
	int err;       ///< Sticky XZS_ERR_* code (0 while running)

	uint8_t in[XZS_SEQ_BUF];
	uint64_t fd_pos;       ///< Next file offset to read into in[]

	uint8_t out[XZS_SEQ_BUF];
	size_t out_head;       ///< First staged byte not yet handed out
	size_t out_len;        ///< Number of valid staged bytes

	uint64_t served;      ///< Uncompressed bytes handed out via this path
};


struct xzseek {
	int fd;
	uint64_t file_size;

	lzma_index *idx;

	/// Sticky error: after any failed xzseek_read() the handle may only
	/// be passed to xzseek_close(), as documented in xzseek.h.
	int fatal;

	struct xzseek_seq seq;
};


/// Parse the whole file structure into z->idx using liblzma's file info
/// decoder. This validates Stream Headers/Footers, Index CRCs and the
/// structure of concatenated Streams and Stream Padding. Block payloads
/// are not decoded here.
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
	unsigned stall = 0;

	while (true) {
		if (strm.avail_in == 0) {
			size_t n = sizeof(inbuf);
			const uint64_t remain = z->file_size - pos;
			if ((uint64_t)n > remain)
				n = (size_t)remain;

			if (n > 0) {
				err = xzs_read_at(z->fd, inbuf, n, pos);
				if (err != XZS_OK)
					break;

				pos += n;
				strm.next_in = inbuf;
				strm.avail_in = n;
				stall = 0;
			}
		}

		const bool at_eof = pos >= z->file_size && strm.avail_in == 0;
		const size_t in_before = strm.avail_in;

		ret = lzma_code(&strm, at_eof ? LZMA_FINISH : LZMA_RUN);

		if (ret == LZMA_SEEK_NEEDED) {
			if (strm.seek_pos > z->file_size) {
				err = XZS_ERR_CORRUPT;
				break;
			}

			pos = strm.seek_pos;
			strm.avail_in = 0;
			stall = 0;
			continue;
		}

		if (ret == LZMA_STREAM_END)
			break;

		if (ret != LZMA_OK) {
			err = xzs_map_lzma_ret(ret);
			break;
		}

		// The file info decoder ignores the action and keeps
		// returning LZMA_OK while it wants more input. A malformed
		// or truncated file can leave it waiting at EOF; never spin.
		if (strm.avail_in < in_before) {
			stall = 0;
		} else if (++stall >= 8) {
			err = XZS_ERR_CORRUPT;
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

	if (!S_ISREG(st.st_mode)) {
		xzseek_close(z);
		return XZS_ERR_FORMAT;
	}

	z->file_size = (uint64_t)st.st_size;

	const int err = decode_index(z);
	if (err != XZS_OK) {
		xzseek_close(z);
		// The Index/structure parse is the first validation stage of
		// "xz -t". Any failure to obtain a valid xz Index here (bad
		// magic, corrupt Stream/Index structures or CRCs, unsupported
		// flags, or a decoder allocation limit hit while parsing)
		// means the file is corrupt for this reader: report
		// XZS_ERR_CORRUPT so that every file rejected by the
		// standard xz tools is reported with the same code at open
		// or read time. Actual filesystem read failures keep
		// XZS_ERR_IO; allocation failure of the handle itself is
		// returned earlier as XZS_ERR_MEM.
		return err == XZS_ERR_IO ? XZS_ERR_IO : XZS_ERR_CORRUPT;
	}

	*out = z;
	return XZS_OK;
}


extern uint64_t
xzseek_size(const xzseek *z)
{
	if (z == NULL || z->idx == NULL)
		return 0;

	return lzma_index_uncompressed_size(z->idx);
}


/// Initialize the monotonic sequential stream decoder.
static int
seq_init(struct xzseek_seq *s)
{
	if (s->inited)
		return s->err;

	lzma_stream strm_init = LZMA_STREAM_INIT;
	s->strm = strm_init;

	lzma_ret ret = lzma_stream_decoder(&s->strm, XZS_SEQ_MEMLIMIT,
			LZMA_CONCATENATED);
	if (ret != LZMA_OK) {
		s->err = xzs_map_lzma_ret(ret);
		return s->err;
	}

	s->inited = true;
	s->fd_pos = 0;
	s->out_head = 0;
	s->out_len = 0;
	s->served = 0;
	s->strm.next_in = NULL;
	s->strm.avail_in = 0;
	return XZS_OK;
}


/// Serve a monotonic sequential read from the full-stream decoder.
/// Fills up to len bytes into buf; *got is the number stored. Returns
/// XZS_OK at EOF with *got == 0 on the call that reaches the end.
static int
seq_read(xzseek *z, uint8_t *buf, size_t len, size_t *got)
{
	struct xzseek_seq *s = &z->seq;

	int err = seq_init(s);
	if (err != XZS_OK) {
		z->fatal = err;
		return err;
	}

	if (s->err != XZS_OK) {
		z->fatal = s->err;
		return s->err;
	}

	size_t copied = 0;
	unsigned stall = 0;

	while (copied < len) {
		// Hand out bytes already decoded into the staging buffer.
		if (s->out_head < s->out_len) {
			size_t n = s->out_len - s->out_head;
			if (n > len - copied)
				n = len - copied;

			memcpy(buf + copied, s->out + s->out_head, n);
			s->out_head += n;
			copied += n;
			s->served += n;
			stall = 0;
			continue;
		}

		// Staging is drained: the whole stream is done if the
		// decoder reported STREAM_END on the previous refill.
		if (s->ended)
			break;

		// Refill the compressed input chunk.
		if (s->strm.avail_in == 0) {
			const uint64_t remain = z->file_size - s->fd_pos;
			size_t n = sizeof(s->in);
			if ((uint64_t)n > remain)
				n = (size_t)remain;

			if (n > 0) {
				err = xzs_read_at(z->fd, s->in, n, s->fd_pos);
				if (err != XZS_OK) {
					s->err = err;
					z->fatal = err;
					return err;
				}

				s->fd_pos += n;
				s->strm.next_in = s->in;
				s->strm.avail_in = n;
			}
		}

		const size_t in_before = s->strm.avail_in;
		s->strm.next_out = s->out;
		s->strm.avail_out = sizeof(s->out);

		const bool at_eof = s->fd_pos >= z->file_size
				&& s->strm.avail_in == 0;

		lzma_ret ret = lzma_code(&s->strm,
				at_eof ? LZMA_FINISH : LZMA_RUN);

		const size_t produced = sizeof(s->out) - s->strm.avail_out;
		s->out_len = produced;
		s->out_head = 0;

		if (ret == LZMA_STREAM_END) {
			s->ended = true;
			if (produced == 0)
				break;
			continue;
		}

		if (ret != LZMA_OK) {
			// The handle was opened on a file that parsed as an xz
			// container, but streaming validation failed. The
			// sequential sweep is the integrity-check path (same
			// validation as "xz -t"): report the file as corrupt,
			// including malformed filters, unsupported check IDs
			// and enforced memory-limit failures from forged
			// headers/Index values. Genuine file-I/O failures are
			// reported separately above.
			s->err = XZS_ERR_CORRUPT;
			z->fatal = XZS_ERR_CORRUPT;
			return XZS_ERR_CORRUPT;
		}

		const bool progress = produced > 0
				|| s->strm.avail_in < in_before;
		if (progress) {
			stall = 0;
		} else if (++stall >= 8 || at_eof) {
			// No progress at EOF: truncated or otherwise broken.
			s->err = XZS_ERR_CORRUPT;
			z->fatal = s->err;
			return s->err;
		}
	}

	*got = copied;
	return XZS_OK;
}


/// Index-guided random access: walk the Blocks intersecting
/// [offset, offset + len) and decode each one with bounded memory.
static int
random_read(xzseek *z, uint64_t offset, uint8_t *buf, size_t len,
		size_t *got)
{
	size_t done = 0;
	lzma_index_iter iter;
	lzma_index_iter_init(&iter, z->idx);
	bool first = true;

	while (done < len) {
		uint64_t pos;
		if (__builtin_add_overflow(offset, (uint64_t)done, &pos))
			return XZS_ERR_ARG;

		if (first) {
			if (lzma_index_iter_locate(&iter, pos))
				break; // At or past the Index's end.
			first = false;
		} else {
			if (lzma_index_iter_next(&iter,
					LZMA_INDEX_ITER_BLOCK))
				break;
		}

		const uint64_t block_start =
				iter.block.uncompressed_file_offset;
		if (pos < block_start)
			break;

		const uint64_t skip = pos - block_start;
		const size_t want = len - done;
		size_t here = 0;

		const int err = xzs_block_extract(z->fd, &iter, skip,
				buf + done, want, &here);
		if (err != XZS_OK) {
			z->fatal = err;
			return err;
		}

		done += here;

		// here < want means this Block ended before the request was
		// satisfied; continue with the next Block (this also handles
		// zero-size Blocks).
		if (here < want)
			continue;

		break;
	}

	*got = done;
	return XZS_OK;
}


extern int
xzseek_read(xzseek *z, uint64_t offset, uint8_t *buf, size_t len,
		size_t *got)
{
	if (z == NULL || got == NULL || (buf == NULL && len > 0))
		return XZS_ERR_ARG;

	*got = 0;

	if (len == 0)
		return XZS_OK;

	if (z->fatal != XZS_OK)
		return z->fatal;

	// A call that continues the monotonic sweep from the beginning is
	// served by the fully validating stream decoder. All other offsets
	// use the Index-guided single-Block path.
	if (offset == z->seq.served)
		return seq_read(z, buf, len, got);

	return random_read(z, offset, buf, len, got);
}


extern void
xzseek_close(xzseek *z)
{
	if (z == NULL)
		return;

	if (z->seq.inited)
		lzma_end(&z->seq.strm);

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
