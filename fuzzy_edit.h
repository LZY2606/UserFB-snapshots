/*
 * Incremental editable buffer for ssdeep-compatible fuzzy hashes.
 *
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * This module is an optional, incremental companion to fuzzy.h.  It keeps
 * an editable copy of the input bytes together with a composable summary
 * tree so that splice operations only reprocess the edited seam and the
 * affected summary nodes.  fuzzy_edit_digest() emits exactly the same
 * ssdeep string that a fresh fuzzy_new()/fuzzy_update()/fuzzy_digest()
 * run over the current bytes would produce.
 */

#ifndef FUZZY_EDIT_H
#define FUZZY_EDIT_H

#include "fuzzy.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of bytes a fuzzy_edit buffer may hold.
 *
 * The limit is 8 MiB (8 * 1024 * 1024 bytes).
 */
#define FUZZY_EDIT_MAX_LENGTH ((size_t)8u * 1024u * 1024u)

/**
 * @brief Opaque editable fuzzy-hash buffer.
 *
 * Instances are created with fuzzy_edit_new(), modified with
 * fuzzy_edit_splice(), queried with fuzzy_edit_digest() and released with
 * fuzzy_edit_free().  The structure is not thread-safe and does not
 * provide undo history or persistence.
 */
struct fuzzy_edit;

/**
 * @brief Create an editable buffer holding a copy of @p data.
 *
 * The input is copied immediately; the caller may release @p data after
 * the call.  @p data may be NULL only when @p length is zero.
 *
 * @param data   Initial bytes (may be NULL for an empty buffer).
 * @param length Number of bytes in @p data; must not exceed
 *               FUZZY_EDIT_MAX_LENGTH.
 * @return The new buffer, or NULL on invalid arguments or allocation
 *         failure.
 */
extern struct fuzzy_edit *fuzzy_edit_new(const unsigned char *data,
					 size_t length);

/**
 * @brief Dispose an editable buffer.
 *
 * Accepts NULL (no operation).
 * @param self The buffer to release, or NULL.
 */
extern void fuzzy_edit_free(struct fuzzy_edit *self);

/**
 * @brief Return the current number of bytes in the buffer.
 * @param self The buffer (must be valid).
 * @return Current length in bytes.
 */
extern size_t fuzzy_edit_size(const struct fuzzy_edit *self);

/**
 * @brief Replace the half-open interval [@p offset, @p offset + @p removed).
 *
 * The positions are interpreted against the buffer state before the
 * edit.  @p removed may be zero (pure insertion) and @p offset may equal
 * the current length (append).  Deleting everything is allowed and leaves
 * an empty buffer.
 *
 * @param self      The buffer (must be valid).
 * @param offset    Start of the replaced interval.
 * @param removed   Number of bytes removed from @p offset.
 * @param insert    Replacement bytes; may be NULL only when @p inserted
 *                  is zero.
 * @param inserted  Number of replacement bytes.
 * @return 0 on success, -1 on invalid arguments, an out-of-range interval,
 *         a resulting length above FUZZY_EDIT_MAX_LENGTH or allocation
 *         failure.  On failure the buffer contents and any previously
 *         readable digest are left unchanged.
 */
extern int fuzzy_edit_splice(struct fuzzy_edit *self,
			     size_t offset, size_t removed,
			     const unsigned char *insert,
			     size_t inserted);

/**
 * @brief Compute the ssdeep digest of the current buffer.
 *
 * The produced string is byte-for-byte identical to the result of
 * feeding the complete current buffer to a fresh streaming
 * fuzzy_state and calling fuzzy_digest() with the same @p flags.
 *
 * Repeated calls with the same or different flags do not read the raw
 * bytes and do not traverse the summary tree.
 *
 * @param self   The buffer (must be valid).
 * @param result Output buffer of at least FUZZY_MAX_RESULT bytes.
 * @param flags  Bitwise OR of FUZZY_FLAG_ELIMSEQ and FUZZY_FLAG_NOTRUNC,
 *               or zero.  Any other bit is rejected.
 * @return 0 on success, -1 on invalid arguments or internal failure;
 *         on failure @p result is not modified.
 */
extern int fuzzy_edit_digest(struct fuzzy_edit *self,
			     char *result,
			     unsigned int flags);

/**
 * @brief Retrieve cumulative work counters since fuzzy_edit_new().
 *
 * @param self        The buffer (must be valid).
 * @param raw_bytes   Number of raw byte reads that were used to compute
 *                    summary state (a byte scanned several times counts
 *                    several times; one load updating several summary
 *                    states counts once).
 * @param node_visits Number of summary-tree structure nodes visited for
 *                    location, digest computation, splitting, joining,
 *                    balancing or recycling (repeated visits count
 *                    repeatedly).
 *
 * Either output pointer may be NULL to skip that counter.
 */
extern void fuzzy_edit_stats(const struct fuzzy_edit *self,
			      uint64_t *raw_bytes,
			      uint64_t *node_visits);

#ifdef __cplusplus
}
#endif

#endif /* FUZZY_EDIT_H */
