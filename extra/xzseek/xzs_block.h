// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.h
/// \brief      Reading and decoding single Blocks for xzseek
//
///////////////////////////////////////////////////////////////////////////////

#ifndef XZS_BLOCK_H
#define XZS_BLOCK_H

#include <stdint.h>
#include <stddef.h>
#include <lzma.h>

/// Convert a liblzma return value to an XZS_* code.
extern int xzs_map_lzma_ret(lzma_ret ret);

/// Read exactly size bytes at pos. A short file gives XZS_ERR_CORRUPT.
extern int xzs_read_at(int fd, uint8_t *buf, size_t size, uint64_t pos);

/// Read up to size bytes at pos with a single pread (EINTR is retried).
/// On success *n is the number of bytes read; *n == 0 means EOF.
extern int xzs_read_some(int fd, uint8_t *buf, size_t size, uint64_t pos,
		size_t *n);

/// Decode the Block described by iter with bounded, fixed-size buffers and
/// extract the byte range [skip, skip + want) of its uncompressed data.
/// The first skip uncompressed bytes of the Block are decoded and
/// discarded. The Block is always decoded all the way to its end so that
/// the Block Check is verified and the sizes from the Index Record are
/// checked against the actually decoded Block.
///
/// The caller-provided out buffer receives at most want bytes; *got is set
/// to the number of bytes stored. *got may be smaller than want when the
/// Block ends before skip + want (the caller then continues with the next
/// Block).
///
/// All decoder and format failures are reported as XZS_ERR_CORRUPT: this
/// helper serves the random-access path where the contract is that a
/// corrupt file yields either XZS_OK or XZS_ERR_CORRUPT. Only actual
/// low-level file I/O failures are reported as XZS_ERR_IO.
extern int xzs_block_extract(int fd, const lzma_index_iter *iter,
		uint64_t skip, uint8_t *out, size_t want, size_t *got);

#endif
