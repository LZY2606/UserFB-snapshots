/*
 * framepack.h - Batched bitshuffle/LZ4 frame pack worker routines.
 *
 * See framepack.c for details.  These routines process a stack of equally
 * shaped frames in a single call, producing the exact same chunk byte stream
 * as per-frame bshuf_compress_lz4() calls.
 */

#ifndef FRAMEPACK_H
#define FRAMEPACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Upper bound on the bytes fp_compress_frames() may write, excluding the
 * pack header and offset table.  Returns (size_t)-1 if block_size is not a
 * multiple of BSHUF_BLOCKED_MULT. */
size_t fp_compress_frames_bound(size_t nframes, size_t frame_size,
                                size_t elem_size, size_t block_size);

/* Compress nframes contiguous frames of frame_size elements each.
 *
 * in must hold nframes * frame_size * elem_size bytes.  out must be large
 * enough (see fp_compress_frames_bound()).  If offsets is non-NULL it is
 * filled with nframes + 1 chunk end offsets relative to out, in native byte
 * order.
 *
 * Returns the number of bytes written, or a negative error code. */
int64_t fp_compress_frames(const void *in, void *out, size_t nframes,
                           size_t frame_size, size_t elem_size,
                           size_t block_size, uint64_t *offsets);

/* Decompress nframes chunks back to back from in (total_in bytes) into out,
 * which must hold nframes * frame_size * elem_size bytes.
 *
 * Returns total_in on success, or a negative error code (truncated input,
 * chunk header that does not match the frame shape or block size, LZ4
 * failure). */
int64_t fp_decompress_frames(const void *in, size_t total_in, void *out,
                             size_t nframes, size_t frame_size,
                             size_t elem_size, size_t block_size);

/* Decompress a single chunk of in_len bytes into out (frame_size * elem_size
 * bytes).  Returns the number of input bytes consumed, or a negative error
 * code. */
int64_t fp_decompress_one_api(const void *in, size_t in_len, void *out,
                              size_t frame_size, size_t elem_size,
                              size_t block_size);

#ifdef __cplusplus
}
#endif

#endif /* FRAMEPACK_H */
