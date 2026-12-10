// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.h
/// \brief      Internal helpers of xzseek
//
///////////////////////////////////////////////////////////////////////////////

#ifndef XZS_BLOCK_H
#define XZS_BLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <lzma.h>

/// Chunk size used when reading compressed input and when discarding
/// decoded bytes that are not part of the requested range. Keeping this
/// small bounds the memory usage regardless of the Block size.
#define XZS_IO_CHUNK (64 * 1024)

/// State of a streaming single-Block decoder.
///
/// The decoder is driven incrementally so that a Block is never fully
/// buffered. The only memory used besides this structure is the LZMA
/// dictionary that liblzma allocates internally plus the fixed input and
/// discard buffers.
typedef struct {
	int fd;

	/// True when a Block has been initialized and not ended yet.
	bool active;

	/// True once the Block was decoded successfully to LZMA_STREAM_END
	/// and all its sizes and the integrity check were verified.
	bool finished;

	lzma_stream strm;
	bool strm_initialized;

	/// Block options must stay alive while the decoder is active:
	/// liblzma keeps a pointer to this structure.
	lzma_block block;

	/// Uncompressed size of the Block, from the Index.
	uint64_t uncomp_size;

	/// uncomp_start + uncomp_size (exclusive end).
	uint64_t uncomp_end;

	/// Total compressed size of the Block including padding, from Index.
	uint64_t total_size;

	/// File offset of the Block Header.
	uint64_t comp_offset;

	/// Size of the Block Header field in bytes.
	uint32_t header_size;

	/// Integrity check type of the Stream containing this Block.
	lzma_check check;

	/// Absolute uncompressed file offset of the next byte the decoder
	/// will produce.
	uint64_t next_uncomp;

	/// Buffered compressed input.
	uint8_t *in_buf;
	size_t in_size;
	size_t in_pos;

	/// Absolute file offset of in_buf[0].
	uint64_t in_base;

	/// Scratch buffer for discarding decoded data.
	uint8_t *skip_buf;

	/// Number of consecutive no-progress decoder calls, used to
	/// detect a stalled decoder without looping forever.
	unsigned int stalls;
} xzs_block_reader;

/// Initialize the reader structure. Allocates the fixed-size buffers.
extern int xzs_block_reader_init(xzs_block_reader *b);

/// Release the decoder and the buffers.
extern void xzs_block_reader_end(xzs_block_reader *b);

/// Start decoding the Block described by iter. The caller must have
/// validated that the Block lies within the file. On success the reader
/// is positioned at the beginning of the Block; no Block data has been
/// decoded yet.
extern int xzs_block_open(xzs_block_reader *b, int fd, uint64_t file_size,
		const lzma_index_iter *iter, lzma_check fallback_check);

/// Decode forward and store up to len bytes starting at target into buf.
/// target must be in [uncomp_start, uncomp_end) and must not be before
/// the current decoder position. *got receives the number of bytes stored;
/// it can be less than len only when the end of the Block is reached.
extern int xzs_block_read(xzs_block_reader *b, uint64_t target,
		uint8_t *buf, size_t len, size_t *got);

/// Decode the rest of the Block (discarding the output) and verify it.
extern int xzs_block_finish(xzs_block_reader *b);

/// Read exactly size bytes at pos. A short file gives XZS_ERR_CORRUPT.
extern int xzs_read_at(int fd, uint8_t *buf, size_t size, uint64_t pos);

/// Convert a liblzma return value to an XZS_* code.
extern int xzs_map_lzma_ret(lzma_ret ret);

#endif
