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

#ifdef HAVE_CONFIG_H
#  include <config.h>
#endif

#include <string.h> /* for memcpy()/memset() */

#include "FLAC/stream_cuesplit.h"
#include "FLAC/stream_decoder.h"
#include "FLAC/stream_encoder.h"
#include "private/cue_split_plan.h"

#define CUESPLIT_ENCODER_BLOCKSIZE 4096u
#define CUESPLIT_PREFIX_LENGTH 4u

typedef struct {
	const FLAC__CueSplitIO *io;
	FLAC__CueSplitPlan plan;

	/* Source side */
	FLAC__byte prefix[CUESPLIT_PREFIX_LENGTH];
	size_t prefix_length;
	FLAC__bool prefix_checked;
	FLAC__bool invalid_prefix;
	FLAC__bool io_read_failed;
	FLAC__uint64 source_pos;
	FLAC__bool source_md5;
	FLAC__bool metadata_phase;
	FLAC__bool audio_error;
	FLAC__bool metadata_error;

	/* Metadata collection */
	FLAC__StreamMetadata *source_stream_info;
	FLAC__StreamMetadata *source_cue_sheet;
	uint32_t cue_sheet_count;
	FLAC__bool metadata_clone_failed;

	/* Output side */
	const FLAC__CueSplitSegment *segment;
	uint32_t segment_index;
	FLAC__bool segment_started;
	FLAC__StreamEncoder *encoder;
	FLAC__StreamMetadata *segment_cue_sheet;
	FLAC__uint64 output_position;
	FLAC__CueSplitStatus fail_status;
	FLAC__bool aborting;
} CueSplitContext;

static FLAC__CueSplitStatus set_failure_(CueSplitContext *ctx, FLAC__CueSplitStatus status)
{
	if(ctx->fail_status == FLAC__CUESPLIT_OK)
		ctx->fail_status = status;
	ctx->aborting = true;
	return ctx->fail_status;
}

/***********************************************************************
 *
 * Source decoding callbacks
 *
 ***********************************************************************/

static FLAC__StreamDecoderReadStatus cuesplit_read_callback_(const FLAC__StreamDecoder *decoder, FLAC__byte buffer[], size_t *bytes, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;
	static const FLAC__byte signature[CUESPLIT_PREFIX_LENGTH] = { 'f', 'L', 'a', 'C' };
	FLAC__StreamDecoderReadStatus status;
	size_t produced;

	(void)decoder;

	if(ctx->aborting) {
		*bytes = 0;
		return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
	}

	status = ctx->io->read(ctx->io->client_data, buffer, bytes);
	if(status == FLAC__STREAM_DECODER_READ_STATUS_ABORT) {
		ctx->io_read_failed = true;
		*bytes = 0;
		return status;
	}

	produced = *bytes;

	/* The decoder silently skips leading ID3v2 tags; this API only accepts a
	 * bare native FLAC stream, so check the very first bytes. */
	if(!ctx->prefix_checked && !ctx->invalid_prefix && produced > 0) {
		size_t copy = CUESPLIT_PREFIX_LENGTH - ctx->prefix_length;
		size_t i;
		if(copy > produced)
			copy = produced;
		memcpy(ctx->prefix + ctx->prefix_length, buffer, copy);
		ctx->prefix_length += copy;
		for(i = 0; i < ctx->prefix_length; i++) {
			if(ctx->prefix[i] != signature[i]) {
				ctx->invalid_prefix = true;
				ctx->prefix_checked = true;
				*bytes = 0;
				return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
			}
		}
		if(ctx->prefix_length == CUESPLIT_PREFIX_LENGTH)
			ctx->prefix_checked = true;
	}

	return status;
}

static void cuesplit_metadata_callback_(const FLAC__StreamDecoder *decoder, const FLAC__StreamMetadata *metadata, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;
	FLAC__StreamMetadata *clone;

	(void)decoder;

	if(metadata->type == FLAC__METADATA_TYPE_STREAMINFO) {
		if(ctx->source_stream_info == NULL) {
			clone = FLAC__metadata_object_clone(metadata);
			if(clone == NULL)
				ctx->metadata_clone_failed = true;
			else
				ctx->source_stream_info = clone;
		}
	}
	else if(metadata->type == FLAC__METADATA_TYPE_CUESHEET) {
		ctx->cue_sheet_count++;
		/* Keep only the first block; the count records duplicates. */
		if(ctx->cue_sheet_count == 1) {
			clone = FLAC__metadata_object_clone(metadata);
			if(clone == NULL)
				ctx->metadata_clone_failed = true;
			else
				ctx->source_cue_sheet = clone;
		}
	}
}

static void cuesplit_error_callback_(const FLAC__StreamDecoder *decoder, FLAC__StreamDecoderErrorStatus status, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;

	(void)decoder;
	(void)status;

	/* Data errors reported before any frame (e.g. a corrupt metadata block)
	 * are metadata errors; afterwards they are decode errors. */
	if(ctx->metadata_phase)
		ctx->metadata_error = true;
	else
		ctx->audio_error = true;
	ctx->aborting = true;
}

static FLAC__StreamDecoderWriteStatus cuesplit_write_callback_(const FLAC__StreamDecoder *decoder, const FLAC__Frame *frame, const FLAC__int32 * const buffer[], void *client_data);

/***********************************************************************
 *
 * Encoder callbacks (per output)
 *
 ***********************************************************************/

static FLAC__StreamEncoderWriteStatus cuesplit_encoder_write_callback_(const FLAC__StreamEncoder *encoder, const FLAC__byte data[], size_t bytes, uint32_t samples, uint32_t current_frame, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;

	(void)encoder;
	(void)samples;
	(void)current_frame;

	if(ctx->aborting)
		return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;

	if(!ctx->io->write(ctx->io->client_data, ctx->segment->track_number, ctx->output_position, data, bytes)) {
		set_failure_(ctx, FLAC__CUESPLIT_IO_ERROR);
		return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
	}

	ctx->output_position += (FLAC__uint64)bytes;
	return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

static FLAC__StreamEncoderSeekStatus cuesplit_encoder_seek_callback_(const FLAC__StreamEncoder *encoder, FLAC__uint64 absolute_byte_offset, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;

	(void)encoder;

	if(ctx->aborting)
		return FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;

	ctx->output_position = absolute_byte_offset;
	return FLAC__STREAM_ENCODER_SEEK_STATUS_OK;
}

static FLAC__StreamEncoderTellStatus cuesplit_encoder_tell_callback_(const FLAC__StreamEncoder *encoder, FLAC__uint64 *absolute_byte_offset, void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;

	(void)encoder;

	*absolute_byte_offset = ctx->output_position;
	return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}

/***********************************************************************
 *
 * Output lifecycle
 *
 ***********************************************************************/

static void finish_current_segment_(CueSplitContext *ctx, FLAC__bool complete)
{
	FLAC__bool ok = complete && !ctx->aborting;
	if(ctx->encoder != NULL) {
		if(ok) {
			if(!FLAC__stream_encoder_finish(ctx->encoder)) {
				FLAC__StreamEncoderState state = FLAC__stream_encoder_get_state(ctx->encoder);
				if(state == FLAC__STREAM_ENCODER_CLIENT_ERROR)
					set_failure_(ctx, FLAC__CUESPLIT_IO_ERROR);
				else if(state == FLAC__STREAM_ENCODER_MEMORY_ALLOCATION_ERROR)
					set_failure_(ctx, FLAC__CUESPLIT_MEMORY_ERROR);
				else
					set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
				ok = false;
			}
		}
		else {
			/* Flush/close the encoder, discarding further output. */
			ctx->aborting = true;
			(void)FLAC__stream_encoder_finish(ctx->encoder);
		}
		FLAC__stream_encoder_delete(ctx->encoder);
		ctx->encoder = NULL;
	}

	if(ctx->segment_cue_sheet != NULL) {
		FLAC__metadata_object_delete(ctx->segment_cue_sheet);
		ctx->segment_cue_sheet = NULL;
	}

	if(ctx->segment_started) {
		ctx->io->end(ctx->io->client_data, ctx->segment->track_number, ok);
		ctx->segment_started = false;
	}
}

static FLAC__bool start_current_segment_(CueSplitContext *ctx)
{
	FLAC__StreamEncoder *encoder;
	FLAC__StreamMetadata *cue_sheet;
	FLAC__StreamMetadata *metadata[1];
	FLAC__StreamEncoderInitStatus init_status;

	if(ctx->segment_started)
		return true;

	if(!ctx->io->begin(ctx->io->client_data, ctx->segment->track_number, ctx->segment->samples)) {
		set_failure_(ctx, FLAC__CUESPLIT_IO_ERROR);
		return false;
	}
	ctx->segment_started = true;
	ctx->output_position = 0;

	cue_sheet = FLAC__cue_split_build_cuesheet(&ctx->plan, ctx->segment_index);
	if(cue_sheet == NULL) {
		set_failure_(ctx, FLAC__CUESPLIT_MEMORY_ERROR);
		finish_current_segment_(ctx, false);
		return false;
	}
	ctx->segment_cue_sheet = cue_sheet;

	encoder = FLAC__stream_encoder_new();
	if(encoder == NULL) {
		set_failure_(ctx, FLAC__CUESPLIT_MEMORY_ERROR);
		finish_current_segment_(ctx, false);
		return false;
	}
	ctx->encoder = encoder;

	FLAC__stream_encoder_set_channels(encoder, ctx->plan.stream_info.channels);
	FLAC__stream_encoder_set_bits_per_sample(encoder, ctx->plan.stream_info.bits_per_sample);
	FLAC__stream_encoder_set_sample_rate(encoder, ctx->plan.stream_info.sample_rate);
	FLAC__stream_encoder_set_compression_level(encoder, 5);
	FLAC__stream_encoder_set_blocksize(encoder, CUESPLIT_ENCODER_BLOCKSIZE);
	FLAC__stream_encoder_set_total_samples_estimate(encoder, ctx->segment->samples);

	metadata[0] = cue_sheet;
	FLAC__stream_encoder_set_metadata(encoder, metadata, 1);

	init_status = FLAC__stream_encoder_init_stream(encoder, cuesplit_encoder_write_callback_, cuesplit_encoder_seek_callback_, cuesplit_encoder_tell_callback_, NULL, ctx);
	if(init_status != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
		FLAC__StreamEncoderState state = FLAC__stream_encoder_get_state(encoder);
		if(state == FLAC__STREAM_ENCODER_MEMORY_ALLOCATION_ERROR)
			set_failure_(ctx, FLAC__CUESPLIT_MEMORY_ERROR);
		else if(state == FLAC__STREAM_ENCODER_CLIENT_ERROR)
			set_failure_(ctx, FLAC__CUESPLIT_IO_ERROR);
		else
			set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
		finish_current_segment_(ctx, false);
		return false;
	}

	return true;
}

static FLAC__bool feed_samples_(CueSplitContext *ctx, const FLAC__int32 * const buffer[], uint32_t count)
{
	if(!start_current_segment_(ctx))
		return false;
	if(!FLAC__stream_encoder_process(ctx->encoder, buffer, count)) {
		FLAC__StreamEncoderState state = FLAC__stream_encoder_get_state(ctx->encoder);
		if(state == FLAC__STREAM_ENCODER_CLIENT_ERROR)
			set_failure_(ctx, FLAC__CUESPLIT_IO_ERROR);
		else if(state == FLAC__STREAM_ENCODER_MEMORY_ALLOCATION_ERROR)
			set_failure_(ctx, FLAC__CUESPLIT_MEMORY_ERROR);
		else
			set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
		return false;
	}
	return true;
}

/* Finish the current segment if its last sample was just emitted, then move
 * to the next planned segment. */
static FLAC__bool close_finished_segment_(CueSplitContext *ctx)
{
	if(ctx->source_pos < ctx->segment->source_end)
		return true;

	/* Every planned segment is non-empty, so at least one sample went through
	 * start_current_segment_() before we get here. */
	finish_current_segment_(ctx, true);
	ctx->segment_index++;
	if(ctx->segment_index >= ctx->plan.num_segments) {
		ctx->segment = NULL;
		return true;
	}
	ctx->segment = &ctx->plan.segments[ctx->segment_index];
	return true;
}

static FLAC__StreamDecoderWriteStatus cuesplit_write_callback_(const FLAC__StreamDecoder *decoder, const FLAC__Frame *frame, const FLAC__int32 * const buffer[], void *client_data)
{
	CueSplitContext *ctx = (CueSplitContext *)client_data;
	const FLAC__int32 *views[FLAC__MAX_CHANNELS];
	uint32_t block_offset = 0;
	uint32_t blocksize = frame->header.blocksize;
	uint32_t channels = frame->header.channels;
	uint32_t c;

	(void)decoder;

	if(ctx->aborting) {
		if(ctx->audio_error || ctx->metadata_error)
			set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
		return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
	}

	if(channels != ctx->plan.stream_info.channels ||
	   frame->header.bits_per_sample != ctx->plan.stream_info.bits_per_sample ||
	   frame->header.sample_rate != ctx->plan.stream_info.sample_rate) {
		set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
		return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
	}

	if(ctx->source_pos > ctx->plan.stream_info.total_samples ||
	   (FLAC__uint64)blocksize > ctx->plan.stream_info.total_samples - ctx->source_pos) {
		set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
		return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
	}

	while(block_offset < blocksize) {
		FLAC__uint64 remaining;
		uint32_t chunk;

		if(ctx->aborting)
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;

		if(ctx->segment == NULL) {
			set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
		}

		if(ctx->source_pos < ctx->segment->source_start || ctx->source_pos >= ctx->segment->source_end) {
			set_failure_(ctx, FLAC__CUESPLIT_DECODE_ERROR);
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
		}

		remaining = ctx->segment->source_end - ctx->source_pos;
		chunk = blocksize - block_offset;
		if((FLAC__uint64)chunk > remaining)
			chunk = (uint32_t)remaining;

		for(c = 0; c < channels; c++)
			views[c] = buffer[c] + block_offset;

		if(!feed_samples_(ctx, views, chunk))
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;

		block_offset += chunk;
		ctx->source_pos += chunk;

		if(!close_finished_segment_(ctx))
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
		if(ctx->aborting)
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
	}

	return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

/***********************************************************************
 *
 * Public entry point
 *
 ***********************************************************************/

static void clear_context_(CueSplitContext *ctx)
{
	FLAC__cue_split_plan_clear(&ctx->plan);
	if(ctx->source_stream_info != NULL)
		FLAC__metadata_object_delete(ctx->source_stream_info);
	if(ctx->source_cue_sheet != NULL)
		FLAC__metadata_object_delete(ctx->source_cue_sheet);
	if(ctx->encoder != NULL) {
		FLAC__stream_encoder_delete(ctx->encoder);
		ctx->encoder = NULL;
	}
	if(ctx->segment_cue_sheet != NULL) {
		FLAC__metadata_object_delete(ctx->segment_cue_sheet);
		ctx->segment_cue_sheet = NULL;
	}
	ctx->source_stream_info = NULL;
	ctx->source_cue_sheet = NULL;
}

FLAC_API FLAC__CueSplitStatus FLAC__stream_cuesplit(const FLAC__CueSplitIO *io, FLAC__CueSplitPregapPolicy policy)
{
	CueSplitContext ctx;
	FLAC__StreamDecoder *decoder = NULL;
	FLAC__StreamDecoderInitStatus init_status;
	FLAC__CueSplitStatus status;
	FLAC__bool md5_ok;
	FLAC__StreamDecoderState final_state;

	if(io == NULL || io->read == NULL || io->begin == NULL || io->write == NULL || io->end == NULL)
		return FLAC__CUESPLIT_INVALID_ARGUMENT;
	if(policy != FLAC__CUESPLIT_PREGAP_NEXT && policy != FLAC__CUESPLIT_PREGAP_PREVIOUS)
		return FLAC__CUESPLIT_INVALID_ARGUMENT;

	memset(&ctx, 0, sizeof(ctx));
	ctx.io = io;
	ctx.metadata_phase = true;

	/* ---- Phase 1: read and validate all metadata; start no output ---- */

	decoder = FLAC__stream_decoder_new();
	if(decoder == NULL)
		return FLAC__CUESPLIT_MEMORY_ERROR;

	FLAC__stream_decoder_set_md5_checking(decoder, true);
	FLAC__stream_decoder_set_metadata_respond(decoder, FLAC__METADATA_TYPE_CUESHEET);

	init_status = FLAC__stream_decoder_init_stream(decoder, cuesplit_read_callback_, NULL, NULL, NULL, NULL, cuesplit_write_callback_, cuesplit_metadata_callback_, cuesplit_error_callback_, &ctx);
	if(init_status != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
		FLAC__stream_decoder_delete(decoder);
		return FLAC__CUESPLIT_MEMORY_ERROR;
	}

	if(!FLAC__stream_decoder_process_until_end_of_metadata(decoder)) {
		FLAC__StreamDecoderState state = FLAC__stream_decoder_get_state(decoder);
		FLAC__bool read_failed = ctx.io_read_failed;
		(void)FLAC__stream_decoder_finish(decoder);
		FLAC__stream_decoder_delete(decoder);
		clear_context_(&ctx);
		if(read_failed)
			return FLAC__CUESPLIT_IO_ERROR;
		if(state == FLAC__STREAM_DECODER_MEMORY_ALLOCATION_ERROR)
			return FLAC__CUESPLIT_MEMORY_ERROR;
		return FLAC__CUESPLIT_INVALID_METADATA;
	}

	if(ctx.io_read_failed || ctx.invalid_prefix || ctx.metadata_error || ctx.metadata_clone_failed ||
	   ctx.source_stream_info == NULL || ctx.source_cue_sheet == NULL || ctx.cue_sheet_count != 1) {
		(void)FLAC__stream_decoder_finish(decoder);
		FLAC__stream_decoder_delete(decoder);
		clear_context_(&ctx);
		if(ctx.metadata_clone_failed)
			return FLAC__CUESPLIT_MEMORY_ERROR;
		if(ctx.io_read_failed)
			return FLAC__CUESPLIT_IO_ERROR;
		return FLAC__CUESPLIT_INVALID_METADATA;
	}

	status = FLAC__cue_split_plan_build(ctx.source_stream_info, ctx.source_cue_sheet, policy, &ctx.plan);
	if(status != FLAC__CUESPLIT_OK) {
		(void)FLAC__stream_decoder_finish(decoder);
		FLAC__stream_decoder_delete(decoder);
		clear_context_(&ctx);
		return status;
	}

	ctx.source_md5 = false;
	{
		uint32_t i;
		FLAC__byte acc = 0;
		for(i = 0; i < 16; i++)
			acc |= ctx.plan.stream_info.md5sum[i];
		ctx.source_md5 = acc != 0;
	}

	ctx.segment_index = 0;
	ctx.segment = &ctx.plan.segments[0];
	ctx.metadata_phase = false;

	/* ---- Phase 2: decode once, forwarding samples to the active output ---- */

	(void)FLAC__stream_decoder_process_until_end_of_stream(decoder);
	final_state = FLAC__stream_decoder_get_state(decoder);

	/* Close a dangling segment after any failure. */
	if(ctx.segment_started)
		finish_current_segment_(&ctx, false);

	if(ctx.io_read_failed)
		status = FLAC__CUESPLIT_IO_ERROR;
	else if(ctx.audio_error)
		status = FLAC__CUESPLIT_DECODE_ERROR;
	else if(ctx.fail_status != FLAC__CUESPLIT_OK)
		status = ctx.fail_status;
	else if(final_state == FLAC__STREAM_DECODER_MEMORY_ALLOCATION_ERROR)
		status = FLAC__CUESPLIT_MEMORY_ERROR;
	else if(final_state != FLAC__STREAM_DECODER_END_OF_STREAM && final_state != FLAC__STREAM_DECODER_UNINITIALIZED)
		status = FLAC__CUESPLIT_DECODE_ERROR;
	else if(ctx.segment_index != ctx.plan.num_segments || ctx.source_pos != ctx.plan.stream_info.total_samples)
		status = FLAC__CUESPLIT_DECODE_ERROR;
	else
		status = FLAC__CUESPLIT_OK;

	md5_ok = FLAC__stream_decoder_finish(decoder);
	FLAC__stream_decoder_delete(decoder);

	if(status == FLAC__CUESPLIT_OK && ctx.source_md5 && !md5_ok)
		status = FLAC__CUESPLIT_SOURCE_MD5_MISMATCH;

	clear_context_(&ctx);
	return status;
}
