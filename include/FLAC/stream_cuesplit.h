/* libFLAC - Free Lossless Audio Codec library
 * Copyright (C) 2025  Xiph.Org Foundation
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * - Neither the name of the Xiph.org Foundation nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef FLAC__STREAM_CUESPLIT_H
#define FLAC__STREAM_CUESPLIT_H

#include <stddef.h>
#include "export.h"
#include "format.h"
#include "stream_decoder.h"

#ifdef __cplusplus
extern "C" {
#endif

/** \file include/FLAC/stream_cuesplit.h
 *
 *  \brief
 *  Split one native FLAC stream into per-track FLAC streams using its
 *  CUESHEET metadata block.
 *
 *  The splitter reads the source exactly once, from beginning to end, and
 *  never seeks on the input.  It never keeps the complete audio of the
 *  source or of a track in memory: decoded frames are forwarded to one
 *  active encoder at a time and a decoded frame may be sliced at several
 *  output boundaries.
 *
 *  See \link flac_cuesplit FLAC/stream_cuesplit.h: cue splitter \endlink.
 */

/** \defgroup flac_cuesplit FLAC/stream_cuesplit.h: cue splitter interface
 *  \ingroup flac
 *
 *  \brief
 *  This module describes the single-pass CUESHEET splitter.
 */

/** Return values for FLAC__stream_cuesplit(). */
typedef enum {

	FLAC__CUESPLIT_OK = 0,
	/**< All requested outputs were written and, if the source carried a
	 *   non-zero MD5 signature, the whole source was verified. */

	FLAC__CUESPLIT_INVALID_METADATA,
	/**< The source structure, STREAMINFO or CUESHEET is missing, ambiguous,
	 *   unsupported or internally inconsistent.  No output was started. */

	FLAC__CUESPLIT_DECODE_ERROR,
	/**< The audio stream could not be decoded completely and exactly. */

	FLAC__CUESPLIT_SOURCE_MD5_MISMATCH,
	/**< Every output finished normally, but the MD5 signature computed over
	 *   the decoded source does not match the non-zero signature in the
	 *   source STREAMINFO block.  Completed outputs are not rolled back. */

	FLAC__CUESPLIT_IO_ERROR,
	/**< A read, begin, write or output-side encoder callback failed. */

	FLAC__CUESPLIT_MEMORY_ERROR,
	/**< A memory allocation failed. */

	FLAC__CUESPLIT_INVALID_ARGUMENT
	/**< The IO structure, one of its callbacks, or the policy was invalid. */

} FLAC__CueSplitStatus;

/** Determines which output owns the audio between a track's CUESHEET
 *  offset and its INDEX01 point (the "pregap").
 */
typedef enum {

	FLAC__CUESPLIT_PREGAP_NEXT = 0,
	/**< A track owns [track.offset, next_track.offset).  The pregap at the
	 *   beginning of a track is therefore part of that same track. */

	FLAC__CUESPLIT_PREGAP_PREVIOUS = 1
	/**< Cuts are made at each track's INDEX01.  A track owns
	 *   [index01, next_index01), so the pregap that precedes a track is
	 *   attached to the previous output.  Audio before the first INDEX01
	 *   is emitted as a separate output with track number 0. */

} FLAC__CueSplitPregapPolicy;

/** Signature for the source read callback.
 *
 *  This has the same short-read and end-of-stream semantics as
 *  FLAC__StreamDecoderReadCallback: return
 *  FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM only if no bytes were
 *  produced and the input is exhausted, and
 *  FLAC__STREAM_DECODER_READ_STATUS_ABORT on an unrecoverable error.
 *
 * \param  client_data  The client data from FLAC__CueSplitIO.
 * \param  buffer       Buffer to fill.
 * \param  bytes        On entry the capacity, on return the byte count.
 */
typedef FLAC__StreamDecoderReadStatus (*FLAC__CueSplitReadCallback)(void *client_data, FLAC__byte buffer[], size_t *bytes);

/** Signature for the begin-output callback.
 *
 *  Called exactly once before the first byte of a new output is written.
 *  If it returns \c true, exactly one matching end callback will follow.
 *  On \c false the splitter stops with FLAC__CUESPLIT_IO_ERROR and no end
 *  callback is issued for this track.
 *
 * \param  client_data  The client data from FLAC__CueSplitIO.
 * \param  track        Output track number (0 only for pre-INDEX01 audio in
 *                      the PREVIOUS policy, otherwise 1..N).
 * \param  samples      Exact number of sample frames the output will hold.
 */
typedef FLAC__bool (*FLAC__CueSplitBeginCallback)(void *client_data, uint32_t track, FLAC__uint64 samples);

/** Signature for the output write callback.
 *
 *  Called with the absolute byte offset inside the current output.  The
 *  offset normally advances sequentially, but the splitter uses it to
 *  rewrite the STREAMINFO block after the audio has been encoded, so a
 *  write may target an earlier offset.  The buffer is only valid for the
 *  duration of the call.
 *
 * \param  client_data  The client data from FLAC__CueSplitIO.
 * \param  track        Output track number.
 * \param  byte_offset  Absolute offset from the start of this output.
 * \param  buffer       Bytes to write.
 * \param  bytes        Number of bytes.
 * \retval false to abort with FLAC__CUESPLIT_IO_ERROR.
 */
typedef FLAC__bool (*FLAC__CueSplitWriteCallback)(void *client_data, uint32_t track, FLAC__uint64 byte_offset, const FLAC__byte buffer[], size_t bytes);

/** Signature for the end-output callback.
 *
 *  Exactly one call follows each successful begin callback.  \a complete is
 *  \c true only after the output was fully encoded and its STREAMINFO block
 *  was rewritten; it does not mean that the source MD5 signature passed.
 *
 * \param  client_data  The client data from FLAC__CueSplitIO.
 * \param  track        Output track number.
 * \param  complete     \c true if the output is complete.
 */
typedef void (*FLAC__CueSplitEndCallback)(void *client_data, uint32_t track, FLAC__bool complete);

/** I/O and output callbacks for FLAC__stream_cuesplit(). */
typedef struct {
	void *client_data;
	/**< Passed unchanged to every callback. */

	FLAC__CueSplitReadCallback read;
	/**< Source reader; the source is strictly forward-only. */

	FLAC__CueSplitBeginCallback begin;
	/**< Starts a new output. */

	FLAC__CueSplitWriteCallback write;
	/**< Writes bytes at an absolute offset inside the current output. */

	FLAC__CueSplitEndCallback end;
	/**< Finishes the current output. */
} FLAC__CueSplitIO;

/** Split a single native, non-ID3 FLAC stream according to its CUESHEET.
 *
 *  Supported sources: 44100 or 48000 Hz, one or two channels, 16 or 24 bits
 *  per sample, a non-zero and exact STREAMINFO total_samples, and exactly
 *  one non-CD CUESHEET whose music tracks are numbered 1..N contiguously
 *  and whose last track is lead-out number 170.
 *
 *  All metadata is read and validated before the first begin callback.  The
 *  function works synchronously and does not return before all encoding is
 *  finished.
 *
 * \param  io      Read and output callbacks; must not be NULL.
 * \param  policy  Which output owns each track's pregap.
 * \retval FLAC__CueSplitStatus
 *    FLAC__CUESPLIT_OK on success, or the error described above.
 */
FLAC_API FLAC__CueSplitStatus FLAC__stream_cuesplit(const FLAC__CueSplitIO *io, FLAC__CueSplitPregapPolicy policy);

/* \} */

#ifdef __cplusplus
}
#endif

#endif
