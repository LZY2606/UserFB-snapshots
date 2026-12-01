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

#ifndef FLAC__PRIVATE__CUE_SPLIT_PLAN_H
#define FLAC__PRIVATE__CUE_SPLIT_PLAN_H

#include <stddef.h>
#include "FLAC/format.h"
#include "FLAC/metadata.h"
#include "FLAC/stream_cuesplit.h"

#define FLAC__CUE_SPLIT_MAX_MUSIC_TRACKS 99u
#define FLAC__CUE_SPLIT_NO_SOURCE_TRACK 0xffffffffu

/** One output stream: a contiguous half-open range of source sample frames. */
typedef struct {
	uint32_t track_number;
	/**< Track number reported to the begin/write/end callbacks. */

	uint32_t source_track;
	/**< Index into the source CUESHEET track array for the music track whose
	 *   metadata this output carries, or FLAC__CUE_SPLIT_NO_SOURCE_TRACK for
	 *   the synthetic track 0 output. */

	FLAC__uint64 source_start;
	/**< First source sample frame, inclusive. */

	FLAC__uint64 source_end;
	/**< Last source sample frame, exclusive. */

	FLAC__uint64 samples;
	/**< source_end - source_start. */

	FLAC__bool synthetic;
	/**< True for the PREVIOUS-policy track 0 output. */
} FLAC__CueSplitSegment;

/** Validated, non-owning view of the source plus the computed routing plan.
 *  The source CUESHEET must outlive the plan. */
typedef struct {
	FLAC__StreamMetadata_StreamInfo stream_info;
	const FLAC__StreamMetadata_CueSheet *cue_sheet;
	FLAC__CueSplitSegment *segments;
	uint32_t num_segments;
} FLAC__CueSplitPlan;

/** Validate STREAMINFO and CUESHEET and compute the output routing plan.
 *  On anything other than FLAC__CUESPLIT_OK, plan->segments is NULL. */
FLAC__CueSplitStatus FLAC__cue_split_plan_build(const FLAC__StreamMetadata *stream_info, const FLAC__StreamMetadata *cue_sheet, FLAC__CueSplitPregapPolicy policy, FLAC__CueSplitPlan *plan);

void FLAC__cue_split_plan_clear(FLAC__CueSplitPlan *plan);

/** Build the CUESHEET metadata object for one planned output.  The caller
 *  owns the returned object and must delete it with
 *  FLAC__metadata_object_delete().  Returns NULL on allocation failure. */
FLAC__StreamMetadata *FLAC__cue_split_build_cuesheet(const FLAC__CueSplitPlan *plan, uint32_t segment_index);

#endif
