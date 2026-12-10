/*
 * framepack.c - Batched bitshuffle/LZ4 frame pack worker routines.
 *
 * The frame pack format stores every frame as an independent bitshuffle/LZ4
 * chunk (see bitshuffle/framepack.py).  Processing frames one at a time from
 * Python pays one interpreter iteration and several malloc/free pairs per
 * frame and per block.  This file processes a whole stack of equally shaped
 * frames in one call, reusing the same shuffle and LZ4 scratch buffers for
 * every block.
 *
 * The byte stream produced here is identical to calling
 * bshuf_compress_lz4() on each frame in turn: the same transpose routines and
 * the same LZ4 encoder are used, and each block keeps its 4 byte big endian
 * size header.
 */

#include "framepack.h"

#include <string.h>

#include "bitshuffle.h"
#include "bitshuffle_core.h"
#include "bitshuffle_internals.h"
#include "lz4.h"

/* Error codes.  Negative, distinct from the bitshuffle/LZ4 codes where
 * practical so the Cython layer can map them onto Python exceptions. */
#define FP_ERR_ALLOC -1
#define FP_ERR_BLOCK_SIZE -81
#define FP_ERR_LZ4 -91
#define FP_ERR_TRUNCATED -92
#define FP_ERR_HEADER -93
#define FP_ERR_TOOLARGE -94

static void fp_write_uint64_BE(void *buf, uint64_t num) {
    uint8_t *b = (uint8_t *)buf;
    for (int ii = 7; ii >= 0; ii--) {
        b[ii] = (uint8_t)(num & 0xFFu);
        num >>= 8;
    }
}

static uint64_t fp_read_uint64_BE(const void *buf) {
    const uint8_t *b = (const uint8_t *)buf;
    uint64_t num = 0;
    for (int ii = 0; ii < 8; ii++) {
        num = (num << 8) | b[ii];
    }
    return num;
}

static uint32_t fp_read_uint32_BE(const void *buf) {
    const uint8_t *b = (const uint8_t *)buf;
    uint32_t num = 0;
    for (int ii = 0; ii < 4; ii++) {
        num = (num << 8) | b[ii];
    }
    return num;
}

/* Number of elements in the trailing partial block, mirroring
 * bshuf_blocked_wrap_fun(). */
static size_t fp_partial_block(size_t frame_size, size_t block_size) {
    size_t rem = frame_size % block_size;
    return rem - rem % BSHUF_BLOCKED_MULT;
}

size_t fp_compress_frames_bound(size_t nframes, size_t frame_size,
                                size_t elem_size, size_t block_size) {
    if (block_size == 0) {
        block_size = bshuf_default_block_size(elem_size);
    }
    if (block_size % BSHUF_BLOCKED_MULT) {
        return (size_t)-1;
    }
    /* 12 bytes per chunk for the uncompressed-size and block-size headers. */
    size_t per = 12 + bshuf_compress_lz4_bound(frame_size, elem_size,
                                               block_size);
    return nframes * per;
}

/* Bitshuffle and LZ4 compress one frame into one chunk.  Returns the chunk
 * length in *out_len, or a negative error code. */
static int64_t fp_compress_one(const char *in, char *out, size_t *out_len,
                               size_t frame_size, size_t elem_size,
                               size_t block_size, char *work, char *lz4_buf,
                               size_t lz4_cap) {
    size_t frame_bytes = frame_size * elem_size;
    size_t n_full = frame_size / block_size;
    size_t partial = fp_partial_block(frame_size, block_size);
    size_t n_blocks = n_full + (partial ? 1 : 0);
    size_t leftover = (frame_size % BSHUF_BLOCKED_MULT) * elem_size;

    char *op = out;

    /* Chunk header: 8 byte uncompressed size, 4 byte block size in bytes. */
    fp_write_uint64_BE(op, (uint64_t)frame_bytes);
    op += 8;
    bshuf_write_uint32_BE(op, (uint32_t)(block_size * elem_size));
    op += 4;

    const char *ip = in;
    for (size_t blk = 0; blk < n_blocks; blk++) {
        size_t this_block = (blk < n_full) ? block_size : partial;
        size_t block_bytes = this_block * elem_size;

        /* The LZ4 output buffer is idle during the transpose, so reuse it as
         * the pipeline scratch buffer; it is overwritten by LZ4 afterwards.
         * For non power of two element sizes the scratch variant falls back
         * to the self-allocating routine. */
        int64_t count = bshuf_trans_bit_elem_scratch(ip, work, this_block,
                                                     elem_size, lz4_buf);
        if (count < 0) {
            return count;
        }
        ip += block_bytes;

        int nbytes = LZ4_compress_default(work, lz4_buf, (int)block_bytes,
                                          (int)lz4_cap);
        if (nbytes <= 0) {
            return FP_ERR_LZ4;
        }
        bshuf_write_uint32_BE(op, (uint32_t)nbytes);
        op += 4;
        memcpy(op, lz4_buf, (size_t)nbytes);
        op += (size_t)nbytes;
    }

    /* Elements that do not fill a group of eight are stored verbatim, as in
     * bshuf_blocked_wrap_fun(). */
    if (leftover) {
        memcpy(op, ip, leftover);
        op += leftover;
    }

    *out_len = (size_t)(op - out);
    return 0;
}

int64_t fp_compress_frames(const void *in, void *out, size_t nframes,
                           size_t frame_size, size_t elem_size,
                           size_t block_size, uint64_t *offsets) {
    if (block_size == 0) {
        block_size = bshuf_default_block_size(elem_size);
    }
    if (block_size % BSHUF_BLOCKED_MULT) {
        return FP_ERR_BLOCK_SIZE;
    }
    size_t block_bytes = block_size * elem_size;
    if (block_bytes > (size_t)LZ4_MAX_INPUT_SIZE) {
        return FP_ERR_TOOLARGE;
    }

    char *work = (char *)malloc(block_bytes ? block_bytes : 1);
    int lz4_cap_i = LZ4_compressBound((int)block_bytes);
    size_t lz4_cap = (lz4_cap_i > 0) ? (size_t)lz4_cap_i : 1;
    char *lz4_buf = (char *)malloc(lz4_cap);
    if (work == NULL || lz4_buf == NULL) {
        free(work);
        free(lz4_buf);
        return FP_ERR_ALLOC;
    }

    const char *ip = (const char *)in;
    char *op = (char *)out;
    if (offsets != NULL) {
        offsets[0] = 0;
    }

    for (size_t frame = 0; frame < nframes; frame++) {
        size_t chunk_len = 0;
        int64_t err = fp_compress_one(ip, op, &chunk_len, frame_size,
                                      elem_size, block_size, work, lz4_buf,
                                      lz4_cap);
        if (err < 0) {
            free(work);
            free(lz4_buf);
            return err;
        }
        ip += frame_size * elem_size;
        op += chunk_len;
        if (offsets != NULL) {
            offsets[frame + 1] = (uint64_t)(op - (char *)out);
        }
    }

    free(work);
    free(lz4_buf);
    return (int64_t)(op - (char *)out);
}

/* Decode one chunk.  *ipp / *remaining walk the input buffer and are updated
 * in place; decoded bytes go to out, which must hold frame_size * elem_size
 * bytes.  The chunk header's block size must match the pack's block_size.
 * lz4_buf holds one decompressed (still shuffled) block and is reused across
 * blocks; unshuffled data is written straight into out. */
static int64_t fp_decompress_one(const char **ipp, size_t *remaining, char *out,
                                 size_t frame_size, size_t elem_size,
                                 size_t block_size, char *lz4_buf,
                                 size_t lz4_cap, char *scratch) {
    const char *ip = *ipp;
    size_t rem = *remaining;
    char *op = out;

    if (rem < 12) {
        return FP_ERR_TRUNCATED;
    }
    uint64_t nbytes_header = fp_read_uint64_BE(ip);
    uint32_t block_bytes_header = fp_read_uint32_BE(ip + 8);
    ip += 12;
    rem -= 12;

    size_t frame_bytes = frame_size * elem_size;
    if (nbytes_header != frame_bytes) {
        return FP_ERR_HEADER;
    }
    if (block_bytes_header != block_size * elem_size) {
        return FP_ERR_HEADER;
    }

    size_t n_full = frame_size / block_size;
    size_t partial = fp_partial_block(frame_size, block_size);
    size_t n_blocks = n_full + (partial ? 1 : 0);
    size_t leftover = (frame_size % BSHUF_BLOCKED_MULT) * elem_size;

    for (size_t blk = 0; blk < n_blocks; blk++) {
        size_t this_block = (blk < n_full) ? block_size : partial;
        size_t this_block_bytes = this_block * elem_size;

        if (rem < 4) {
            return FP_ERR_TRUNCATED;
        }
        uint32_t csize = bshuf_read_uint32_BE(ip);
        ip += 4;
        rem -= 4;
        if (csize > rem) {
            return FP_ERR_TRUNCATED;
        }

        int dn = LZ4_decompress_safe(ip, lz4_buf, (int)csize,
                                     (int)this_block_bytes);
        if (dn != (int)this_block_bytes) {
            return FP_ERR_LZ4;
        }
        ip += csize;
        rem -= csize;

        int64_t count = bshuf_untrans_bit_elem_scratch(lz4_buf, op, this_block,
                                                       elem_size, scratch);
        if (count < 0) {
            return count;
        }
        op += this_block_bytes;
    }

    if (leftover) {
        if (rem < leftover) {
            return FP_ERR_TRUNCATED;
        }
        memcpy(op, ip, leftover);
        ip += leftover;
        rem -= leftover;
        op += leftover;
    }

    *ipp = ip;
    *remaining = rem;
    return 0;
}

static int64_t fp_prepare_buffers(size_t block_size, size_t elem_size,
                                  char **work, char **lz4_buf,
                                  size_t *lz4_cap) {
    if (block_size == 0 || block_size % BSHUF_BLOCKED_MULT) {
        return FP_ERR_BLOCK_SIZE;
    }
    size_t block_bytes = block_size * elem_size;
    if (block_bytes > (size_t)LZ4_MAX_INPUT_SIZE) {
        return FP_ERR_TOOLARGE;
    }
    *work = (char *)malloc(block_bytes ? block_bytes : 1);
    int cap_i = LZ4_compressBound((int)block_bytes);
    *lz4_cap = (cap_i > 0) ? (size_t)cap_i : 1;
    *lz4_buf = (char *)malloc(*lz4_cap);
    if (*work == NULL || *lz4_buf == NULL) {
        free(*work);
        free(*lz4_buf);
        return FP_ERR_ALLOC;
    }
    return 0;
}

/* Decompression needs an LZ4 scratch block plus one pipeline scratch buffer;
 * the unshuffle result itself is written directly into the caller's output. */
static int64_t fp_prepare_lz4(size_t block_size, size_t elem_size,
                              char **lz4_buf, size_t *lz4_cap,
                              char **scratch) {
    if (block_size == 0 || block_size % BSHUF_BLOCKED_MULT) {
        return FP_ERR_BLOCK_SIZE;
    }
    size_t block_bytes = block_size * elem_size;
    if (block_bytes > (size_t)LZ4_MAX_INPUT_SIZE) {
        return FP_ERR_TOOLARGE;
    }
    int cap_i = LZ4_compressBound((int)block_bytes);
    *lz4_cap = (cap_i > 0) ? (size_t)cap_i : 1;
    *lz4_buf = (char *)malloc(*lz4_cap);
    *scratch = (char *)malloc(block_bytes ? block_bytes : 1);
    if (*lz4_buf == NULL || *scratch == NULL) {
        free(*lz4_buf);
        free(*scratch);
        return FP_ERR_ALLOC;
    }
    return 0;
}

int64_t fp_decompress_frames(const void *in, size_t total_in, void *out,
                             size_t nframes, size_t frame_size,
                             size_t elem_size, size_t block_size) {
    char *lz4_buf = NULL;
    char *scratch = NULL;
    size_t lz4_cap = 0;
    int64_t err = fp_prepare_lz4(block_size, elem_size, &lz4_buf, &lz4_cap,
                                 &scratch);
    if (err < 0) {
        return err;
    }

    const char *ip = (const char *)in;
    size_t rem = total_in;
    char *op = (char *)out;

    for (size_t frame = 0; frame < nframes; frame++) {
        err = fp_decompress_one(&ip, &rem, op, frame_size, elem_size,
                                block_size, lz4_buf, lz4_cap, scratch);
        if (err < 0) {
            free(lz4_buf);
            free(scratch);
            return err;
        }
        op += frame_size * elem_size;
    }

    free(lz4_buf);
    free(scratch);

    /* Every input byte must belong to a chunk. */
    if (rem != 0) {
        return FP_ERR_TRUNCATED;
    }
    return (int64_t)total_in;
}

int64_t fp_decompress_one_api(const void *in, size_t in_len, void *out,
                              size_t frame_size, size_t elem_size,
                              size_t block_size) {
    char *lz4_buf = NULL;
    char *scratch = NULL;
    size_t lz4_cap = 0;
    int64_t err = fp_prepare_lz4(block_size, elem_size, &lz4_buf, &lz4_cap,
                                 &scratch);
    if (err < 0) {
        return err;
    }

    const char *ip = (const char *)in;
    size_t rem = in_len;
    err = fp_decompress_one(&ip, &rem, (char *)out, frame_size, elem_size,
                            block_size, lz4_buf, lz4_cap, scratch);
    free(lz4_buf);
    free(scratch);
    if (err < 0) {
        return err;
    }
    return (int64_t)(in_len - rem);
}
