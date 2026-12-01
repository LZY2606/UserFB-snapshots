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

#include <stdlib.h> /* for malloc()/free() */
#include <string.h> /* for memcpy() */

#include "private/cue_split_plan.h"

#define FLAC__UINT64_MAX_ ((FLAC__uint64)~(FLAC__uint64)0)

/* Validate the source STREAMINFO constraints that the splitter supports. */
static FLAC__CueSplitStatus validate_stream_info_(const FLAC__StreamMetadata_StreamInfo *si)
{
	if(si->sample_rate != 44100 && si->sample_rate != 48000)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(si->channels != 1 && si->channels != 2)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(si->bits_per_sample != 16 && si->bits_per_sample != 24)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(si->total_samples == 0)
		return FLAC__CUESPLIT_INVALID_METADATA;
	return FLAC__CUESPLIT_OK;
}

/* Return the absolute position of a track's INDEX01 point, or false if the
 * track does not have a well-formed one. */
static FLAC__bool track_index01_(const FLAC__StreamMetadata_CueSheet_Track *track, FLAC__uint64 *absolute)
{
	uint32_t j;

	for(j = 0; j < track->num_indices; j++) {
		if(track->indices[j].number == 1) {
			if(track->indices[j].offset > FLAC__UINT64_MAX_ - track->offset)
				return false;
			*absolute = track->offset + track->indices[j].offset;
			return true;
		}
	}
	return false;
}

/* Validate one music track and its indices against its half-open interval. */
static FLAC__CueSplitStatus validate_music_track_(const FLAC__StreamMetadata_CueSheet_Track *track, uint32_t expected_number, FLAC__uint64 next_offset)
{
	uint32_t j;
	FLAC__uint64 absolute;

	if(track->number != expected_number)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(track->type != 0)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(track->offset >= next_offset)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(track->num_indices == 0)
		return FLAC__CUESPLIT_INVALID_METADATA;

	/* The first index must be INDEX00 (offset 0, followed by INDEX01 with a
	 * positive offset) or INDEX01 (offset 0). */
	if(track->indices[0].number == 0) {
		if(track->num_indices < 2)
			return FLAC__CUESPLIT_INVALID_METADATA;
		if(track->indices[0].offset != 0)
			return FLAC__CUESPLIT_INVALID_METADATA;
		if(track->indices[1].number != 1)
			return FLAC__CUESPLIT_INVALID_METADATA;
		if(track->indices[1].offset == 0)
			return FLAC__CUESPLIT_INVALID_METADATA;
	}
	else if(track->indices[0].number == 1) {
		if(track->indices[0].offset != 0)
			return FLAC__CUESPLIT_INVALID_METADATA;
	}
	else
		return FLAC__CUESPLIT_INVALID_METADATA;

	for(j = 0; j < track->num_indices; j++) {
		if(j > 0) {
			if(track->indices[j].number != track->indices[j-1].number + 1)
				return FLAC__CUESPLIT_INVALID_METADATA;
			if(track->indices[j].offset <= track->indices[j-1].offset)
				return FLAC__CUESPLIT_INVALID_METADATA;
		}
		/* coordinate overflow */
		if(track->indices[j].offset > FLAC__UINT64_MAX_ - track->offset)
			return FLAC__CUESPLIT_INVALID_METADATA;
		absolute = track->offset + track->indices[j].offset;
		/* half-open interval [track->offset, next_offset) */
		if(absolute < track->offset || absolute >= next_offset)
			return FLAC__CUESPLIT_INVALID_METADATA;
	}

	/* INDEX01 must exist (the checks above guarantee it for the INDEX00 case). */
	if(!track_index01_(track, &absolute))
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(absolute < track->offset || absolute >= next_offset)
		return FLAC__CUESPLIT_INVALID_METADATA;

	return FLAC__CUESPLIT_OK;
}

static FLAC__CueSplitStatus validate_cue_sheet_(const FLAC__StreamMetadata_CueSheet *cue, FLAC__uint64 total_samples)
{
	uint32_t i;
	uint32_t num_music_tracks;

	if(cue == NULL)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(cue->is_cd)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(cue->num_tracks < 2) /* at least one music track plus the lead-out */
		return FLAC__CUESPLIT_INVALID_METADATA;

	num_music_tracks = cue->num_tracks - 1;
	if(num_music_tracks > FLAC__CUE_SPLIT_MAX_MUSIC_TRACKS)
		return FLAC__CUESPLIT_INVALID_METADATA;

	/* lead-out */
	if(cue->tracks[num_music_tracks].number != 170)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(cue->tracks[num_music_tracks].num_indices != 0)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(cue->tracks[num_music_tracks].offset != total_samples)
		return FLAC__CUESPLIT_INVALID_METADATA;

	/* first music track starts at zero */
	if(cue->tracks[0].offset != 0)
		return FLAC__CUESPLIT_INVALID_METADATA;

	for(i = 0; i < num_music_tracks; i++) {
		const FLAC__uint64 next_offset = cue->tracks[i+1].offset;
		FLAC__CueSplitStatus status;

		if(i > 0 && cue->tracks[i].offset <= cue->tracks[i-1].offset)
			return FLAC__CUESPLIT_INVALID_METADATA;

		status = validate_music_track_(&cue->tracks[i], i + 1, next_offset);
		if(status != FLAC__CUESPLIT_OK)
			return status;
	}

	return FLAC__CUESPLIT_OK;
}

FLAC__CueSplitStatus FLAC__cue_split_plan_build(const FLAC__StreamMetadata *stream_info, const FLAC__StreamMetadata *cue_sheet, FLAC__CueSplitPregapPolicy policy, FLAC__CueSplitPlan *plan)
{
	FLAC__CueSplitStatus status;
	uint32_t i;
	uint32_t num_music_tracks;
	uint32_t num_segments;

	if(plan == NULL)
		return FLAC__CUESPLIT_INVALID_ARGUMENT;
	plan->segments = NULL;
	plan->num_segments = 0;
	plan->cue_sheet = NULL;

	if(policy != FLAC__CUESPLIT_PREGAP_NEXT && policy != FLAC__CUESPLIT_PREGAP_PREVIOUS)
		return FLAC__CUESPLIT_INVALID_ARGUMENT;
	if(stream_info == NULL || stream_info->type != FLAC__METADATA_TYPE_STREAMINFO)
		return FLAC__CUESPLIT_INVALID_METADATA;
	if(cue_sheet == NULL || cue_sheet->type != FLAC__METADATA_TYPE_CUESHEET)
		return FLAC__CUESPLIT_INVALID_METADATA;

	status = validate_stream_info_(&stream_info->data.stream_info);
	if(status != FLAC__CUESPLIT_OK)
		return status;

	status = validate_cue_sheet_(&cue_sheet->data.cue_sheet, stream_info->data.stream_info.total_samples);
	if(status != FLAC__CUESPLIT_OK)
		return status;

	num_music_tracks = cue_sheet->data.cue_sheet.num_tracks - 1;
	num_segments = num_music_tracks;

	if(policy == FLAC__CUESPLIT_PREGAP_PREVIOUS) {
		FLAC__uint64 first_index01;
		if(!track_index01_(&cue_sheet->data.cue_sheet.tracks[0], &first_index01))
			return FLAC__CUESPLIT_INVALID_METADATA;
		if(first_index01 > 0)
			num_segments++;
	}

	plan->segments = (FLAC__CueSplitSegment *)calloc(num_segments, sizeof(FLAC__CueSplitSegment));
	if(plan->segments == NULL)
		return FLAC__CUESPLIT_MEMORY_ERROR;

	plan->stream_info = stream_info->data.stream_info;
	plan->cue_sheet = &cue_sheet->data.cue_sheet;
	plan->num_segments = num_segments;

	if(policy == FLAC__CUESPLIT_PREGAP_NEXT) {
		for(i = 0; i < num_music_tracks; i++) {
			FLAC__CueSplitSegment *seg = &plan->segments[i];
			seg->track_number = cue_sheet->data.cue_sheet.tracks[i].number;
			seg->source_track = i;
			seg->synthetic = false;
			seg->source_start = cue_sheet->data.cue_sheet.tracks[i].offset;
			seg->source_end = cue_sheet->data.cue_sheet.tracks[i+1].offset;
			seg->samples = seg->source_end - seg->source_start;
		}
	}
	else {
		uint32_t seg_index = 0;
		FLAC__uint64 cut;

		if(!track_index01_(&cue_sheet->data.cue_sheet.tracks[0], &cut))
			status = FLAC__CUESPLIT_INVALID_METADATA;
		if(status == FLAC__CUESPLIT_OK && cut > 0) {
			FLAC__CueSplitSegment *seg = &plan->segments[seg_index++];
			seg->track_number = 0;
			seg->source_track = FLAC__CUE_SPLIT_NO_SOURCE_TRACK;
			seg->synthetic = true;
			seg->source_start = 0;
			seg->source_end = cut;
			seg->samples = cut;
		}

		for(i = 0; status == FLAC__CUESPLIT_OK && i < num_music_tracks; i++) {
			FLAC__uint64 start, end;
			FLAC__CueSplitSegment *seg;
			if(!track_index01_(&cue_sheet->data.cue_sheet.tracks[i], &start)) {
				status = FLAC__CUESPLIT_INVALID_METADATA;
				break;
			}
			if(i + 1 < num_music_tracks) {
				if(!track_index01_(&cue_sheet->data.cue_sheet.tracks[i+1], &end)) {
					status = FLAC__CUESPLIT_INVALID_METADATA;
					break;
				}
			}
			else
				end = stream_info->data.stream_info.total_samples;

			if(end <= start) {
				status = FLAC__CUESPLIT_INVALID_METADATA;
				break;
			}

			seg = &plan->segments[seg_index++];
			seg->track_number = cue_sheet->data.cue_sheet.tracks[i].number;
			seg->source_track = i;
			seg->synthetic = false;
			seg->source_start = start;
			seg->source_end = end;
			seg->samples = end - start;
		}

		if(status == FLAC__CUESPLIT_OK && seg_index != num_segments)
			status = FLAC__CUESPLIT_INVALID_METADATA;
	}

	if(status != FLAC__CUESPLIT_OK) {
		free(plan->segments);
		plan->segments = NULL;
		plan->num_segments = 0;
		plan->cue_sheet = NULL;
		return status;
	}

	return FLAC__CUESPLIT_OK;
}

void FLAC__cue_split_plan_clear(FLAC__CueSplitPlan *plan)
{
	if(plan == NULL)
		return;
	free(plan->segments);
	plan->segments = NULL;
	plan->num_segments = 0;
	plan->cue_sheet = NULL;
}

/* Copy an ISRC string (12 bytes plus NUL). */
static void copy_isrc_(char destination[13], const char source[13])
{
	memcpy(destination, source, 13);
	destination[12] = '\0';
}

FLAC__StreamMetadata *FLAC__cue_split_build_cuesheet(const FLAC__CueSplitPlan *plan, uint32_t segment_index)
{
	const FLAC__CueSplitSegment *seg;
	FLAC__StreamMetadata *object;
	FLAC__StreamMetadata_CueSheet *cue;
	FLAC__StreamMetadata_CueSheet_Track *music;
	FLAC__StreamMetadata_CueSheet_Track *leadout;
	const FLAC__StreamMetadata_CueSheet *source;
	uint32_t j;
	uint32_t kept;
	uint32_t music_index;
	uint32_t first_kept;

	if(plan == NULL || segment_index >= plan->num_segments)
		return NULL;

	seg = &plan->segments[segment_index];
	source = plan->cue_sheet;

	object = FLAC__metadata_object_new(FLAC__METADATA_TYPE_CUESHEET);
	if(object == NULL)
		return NULL;

	cue = &object->data.cue_sheet;
	memcpy(cue->media_catalog_number, source->media_catalog_number, sizeof(cue->media_catalog_number));
	cue->media_catalog_number[sizeof(cue->media_catalog_number) - 1] = '\0';
	cue->lead_in = 0;
	cue->is_cd = false;

	if(!FLAC__metadata_object_cuesheet_resize_tracks(object, 2)) {
		FLAC__metadata_object_delete(object);
		return NULL;
	}

	music = &cue->tracks[0];
	leadout = &cue->tracks[1];

	if(seg->synthetic) {
		memset(music, 0, sizeof(*music));
		music->number = 1;
		music->offset = 0;
		music->type = 0;
		music->pre_emphasis = 0;
		if(!FLAC__metadata_object_cuesheet_track_resize_indices(object, 0, 1)) {
			FLAC__metadata_object_delete(object);
			return NULL;
		}
		music->indices[0].number = 1;
		music->indices[0].offset = 0;
	}
	else {
		const FLAC__StreamMetadata_CueSheet_Track *src = &source->tracks[seg->source_track];

		kept = 0;
		first_kept = 0;
		for(j = 0; j < src->num_indices; j++) {
			FLAC__uint64 absolute = src->offset + src->indices[j].offset;
			if(absolute >= seg->source_start && absolute < seg->source_end) {
				if(kept == 0)
					first_kept = j;
				kept++;
			}
		}
		if(kept == 0) { /* cannot happen for a validated source plan */
			FLAC__metadata_object_delete(object);
			return NULL;
		}

		memset(music, 0, sizeof(*music));
		music->number = src->number;
		music->offset = 0;
		copy_isrc_(music->isrc, src->isrc);
		music->type = 0;
		music->pre_emphasis = src->pre_emphasis;

		if(!FLAC__metadata_object_cuesheet_track_resize_indices(object, 0, kept)) {
			FLAC__metadata_object_delete(object);
			return NULL;
		}
		music_index = 0;
		for(j = first_kept; j < src->num_indices && music_index < kept; j++) {
			FLAC__uint64 absolute = src->offset + src->indices[j].offset;
			if(absolute < seg->source_start || absolute >= seg->source_end)
				break;
			music->indices[music_index].number = src->indices[j].number;
			music->indices[music_index].offset = absolute - seg->source_start;
			music_index++;
		}
		if(music_index != kept) {
			FLAC__metadata_object_delete(object);
			return NULL;
		}
	}

	memset(leadout, 0, sizeof(*leadout));
	leadout->number = 170;
	leadout->offset = seg->samples;
	leadout->type = 0;
	leadout->pre_emphasis = 0;

	return object;
}
