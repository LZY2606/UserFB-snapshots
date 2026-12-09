// SPDX-License-Identifier: 0BSD

///////////////////////////////////////////////////////////////////////////////
//
/// \file       xzseek.h
/// \brief      Random access reads from .xz files
///
/// The Index of the .xz file is used to map an uncompressed offset to
/// the Block that contains it. Only that Block is read and decoded.
//
///////////////////////////////////////////////////////////////////////////////

#ifndef XZSEEK_H
#define XZSEEK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Return values of the xzseek functions
enum {
	XZS_OK = 0,
	XZS_ERR_IO = 1,          ///< Reading the file failed
	XZS_ERR_FORMAT = 2,      ///< Not a .xz file
	XZS_ERR_CORRUPT = 3,     ///< The file is corrupt or truncated
	XZS_ERR_UNSUPPORTED = 4, ///< Unsupported filter or check
	XZS_ERR_MEM = 5,         ///< Cannot allocate memory
	XZS_ERR_ARG = 6,         ///< Invalid argument
};

typedef struct xzseek xzseek;

/// Open a .xz file and read its Index. On success *out is set.
extern int xzseek_open(xzseek **out, const char *path);

/// Total uncompressed size of the file according to the Index.
extern uint64_t xzseek_size(const xzseek *z);

/// Read up to len bytes of uncompressed data starting at offset.
/// *got is set to the number of bytes stored in buf. Reading at or
/// past the end of the uncompressed data gives *got == 0 and XZS_OK.
/// After an error, the handle may only be passed to xzseek_close().
extern int xzseek_read(xzseek *z, uint64_t offset,
		uint8_t *buf, size_t len, size_t *got);

extern void xzseek_close(xzseek *z);

extern const char *xzseek_strerror(int err);

#ifdef __cplusplus
}
#endif

#endif
