// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzs_block.h
/// \brief      Internal helpers of xzseek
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

/// Decode the Block that iter points to. On success *out_buf is a malloc()ed
/// buffer holding the uncompressed Block and *out_len is its size.
extern int xzs_block_decode(int fd, const lzma_index_iter *iter,
		lzma_check check, uint8_t **out_buf, uint64_t *out_len);

#endif
