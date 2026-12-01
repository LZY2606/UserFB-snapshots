/* Tests for the libFLAC single-pass CUESHEET splitter.
 *
 * Sources are produced with the regular stream encoder and metadata API.
 * Every produced output is decoded independently with the regular stream
 * decoder and compared sample-by-sample against the source PCM and the
 * expected routing.
 */

#include "task_support/check.h"

#include <FLAC/format.h>
#include <FLAC/metadata.h>
#include <FLAC/stream_cuesplit.h>
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif

/***********************************************************************
 *
 * Allocation accounting
 *
 * On Darwin the libc allocator is interposed so that every allocation
 * made through malloc()/calloc()/realloc() by code under test (libFLAC)
 * can be tracked.  Test-owned buffers always come from a separate malloc
 * zone and are therefore invisible to the counters.
 *
 ***********************************************************************/

#if defined(__APPLE__)

/* Every pointer that reaches these functions came from the default malloc
 * zone: test-owned buffers are always allocated in a separate zone and are
 * released with malloc_zone_free() directly. */
static size_t alloc_live;
static size_t alloc_peak;
static int alloc_tracking;
static malloc_zone_t *alloc_test_zone;

static void alloc_add_(void *p)
{
	if(alloc_tracking && p != NULL && malloc_zone_from_ptr(p) == malloc_default_zone()) {
		size_t size = malloc_size(p);
		alloc_live += size;
		if(alloc_live > alloc_peak)
			alloc_peak = alloc_live;
	}
}

static void alloc_subtract_(void *p)
{
	/* Only pointers that live in the default zone are counted, and only those
	 * can safely be passed to malloc_size(). */
	if(alloc_tracking && p != NULL && malloc_zone_from_ptr(p) == malloc_default_zone()) {
		size_t size = malloc_size(p);
		if(size <= alloc_live)
			alloc_live -= size;
	}
}

void *malloc(size_t size)
{
	void *p = malloc_zone_malloc(malloc_default_zone(), size);
	alloc_add_(p);
	return p;
}

void *calloc(size_t count, size_t size)
{
	void *p = malloc_zone_calloc(malloc_default_zone(), count, size);
	alloc_add_(p);
	return p;
}

void *realloc(void *pointer, size_t size)
{
	void *p;
	if(pointer == NULL)
		return malloc(size);
	if(size == 0) {
		free(pointer);
		return NULL;
	}
	alloc_subtract_(pointer);
	p = malloc_zone_realloc(malloc_default_zone(), pointer, size);
	alloc_add_(p);
	return p;
}

void free(void *pointer)
{
	malloc_zone_t *zone;
	if(pointer == NULL)
		return;
	alloc_subtract_(pointer);
	zone = malloc_zone_from_ptr(pointer);
	if(zone != NULL)
		malloc_zone_free(zone, pointer);
}

static malloc_zone_t *test_zone_(void)
{
	if(alloc_test_zone == NULL)
		alloc_test_zone = malloc_create_zone(0, 0);
	return alloc_test_zone;
}

static void *test_malloc_(size_t size)
{
	return malloc_zone_malloc(test_zone_(), size ? size : 1);
}

static void *test_calloc_(size_t count, size_t size)
{
	return malloc_zone_calloc(test_zone_(), count ? count : 1, size ? size : 1);
}

static void *test_realloc_(void *pointer, size_t size)
{
	if(pointer == NULL)
		return test_malloc_(size);
	if(size == 0) {
		malloc_zone_free(test_zone_(), pointer);
		return NULL;
	}
	return malloc_zone_realloc(test_zone_(), pointer, size);
}

static void test_free_(void *pointer)
{
	if(pointer != NULL)
		malloc_zone_free(test_zone_(), pointer);
}

static void alloc_start_(void)
{
	alloc_live = 0;
	alloc_peak = 0;
	alloc_tracking = 1;
}

static size_t alloc_stop_(void)
{
	alloc_tracking = 0;
	return alloc_peak;
}

#else /* !__APPLE__ */

static void *test_malloc_(size_t size)
{
	return malloc(size ? size : 1);
}

static void *test_calloc_(size_t count, size_t size)
{
	return calloc(count ? count : 1, size ? size : 1);
}

static void *test_realloc_(void *pointer, size_t size)
{
	return realloc(pointer, size);
}

static void test_free_(void *pointer)
{
	free(pointer);
}

static void alloc_start_(void)
{
}

static size_t alloc_stop_(void)
{
	return 0;
}

#endif

#define tmalloc test_malloc_
#define tcalloc test_calloc_
#define trealloc test_realloc_
#define tfree test_free_

/***********************************************************************
 *
 * Byte buffers (all test-owned memory)
 *
 ***********************************************************************/

typedef struct {
	FLAC__byte *data;
	size_t size;
	size_t cap;
} ByteBuffer;

static void buffer_init_(ByteBuffer *buffer)
{
	buffer->data = NULL;
	buffer->size = 0;
	buffer->cap = 0;
}

static void buffer_clear_(ByteBuffer *buffer)
{
	tfree(buffer->data);
	buffer_init_(buffer);
}

static int buffer_ensure_(ByteBuffer *buffer, size_t capacity)
{
	size_t new_cap;
	void *p;

	if(capacity <= buffer->cap)
		return 1;
	new_cap = buffer->cap ? buffer->cap * 2 : 256;
	if(new_cap < capacity)
		new_cap = capacity;
	p = trealloc(buffer->data, new_cap);
	if(p == NULL)
		return 0;
	buffer->data = (FLAC__byte *)p;
	buffer->cap = new_cap;
	return 1;
}

/* Store at an absolute offset, growing and zero-filling as required.  This
 * models the output write callback, which may rewrite the STREAMINFO block
 * after the audio has already been written. */
static int buffer_store_(ByteBuffer *buffer, FLAC__uint64 offset, const FLAC__byte *data, size_t bytes)
{
	size_t off;

	if(offset > (FLAC__uint64)SIZE_MAX)
		return 0;
	off = (size_t)offset;
	if(bytes == 0)
		return 1;
	if(off > SIZE_MAX - bytes)
		return 0;
	if(!buffer_ensure_(buffer, off + bytes))
		return 0;
	if(off > buffer->size)
		memset(buffer->data + buffer->size, 0, off - buffer->size);
	memcpy(buffer->data + off, data, bytes);
	if(off + bytes > buffer->size)
		buffer->size = off + bytes;
	return 1;
}

/* === PART 2 MARKER === */

/***********************************************************************
 *
 * Source construction
 *
 ***********************************************************************/

typedef struct {
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t bits_per_sample;
	uint32_t blocksize;
	FLAC__uint64 total_samples;
	FLAC__uint64 track_offsets[100];   /* music tracks followed by lead-out */
	FLAC__uint8 track_numbers[100];
	FLAC__uint64 pregap[100];          /* INDEX00 offset per music track, 0 = none */
	FLAC__uint64 index01_extra[100];   /* INDEX01 offset relative to track start */
	uint32_t num_extra_indices[100];   /* additional indices numbered 2, 3, ... */
	FLAC__uint64 extra_index_offsets[100][4]; /* relative to the track start */
	const char *catalog;
	FLAC__bool extra_metadata;         /* add SEEKTABLE/APPLICATION/PICTURE/PADDING */
	FLAC__bool break_md5;              /* corrupt the STREAMINFO MD5 after encoding */
	uint32_t num_tracks;               /* music tracks, excluding lead-out */
} SourceSpec;

typedef struct {
	ByteBuffer bytes;
	size_t pos;         /* write position used by the source encoder */
	FLAC__int32 *pcm;   /* channel-major source PCM, total_samples * channels */
} Source;

static FLAC__int32 source_sample_(uint32_t channel, FLAC__uint64 index, uint32_t bits_per_sample)
{
	uint32_t v = (uint32_t)(index & 0xffffffffu);
	int32_t magnitude;

	v ^= channel * 0x9e3779b1u;
	v = v * 1103515245u + 12345u;
	magnitude = (int32_t)(v >> 8);
	magnitude &= (int32_t)((1u << (bits_per_sample - 1)) - 1u);
	return magnitude - (int32_t)(1u << (bits_per_sample - 2));
}

static int source_render_pcm_(const SourceSpec *spec, Source *source)
{
	FLAC__uint64 i;
	uint32_t c;

	source->pcm = (FLAC__int32 *)tcalloc((size_t)(spec->total_samples * spec->channels), sizeof(FLAC__int32));
	if(source->pcm == NULL)
		return 0;
	for(i = 0; i < spec->total_samples; i++)
		for(c = 0; c < spec->channels; c++)
			source->pcm[i * spec->channels + c] = source_sample_(c, i, spec->bits_per_sample);
	return 1;
}

static FLAC__StreamEncoderWriteStatus source_write_cb_(const FLAC__StreamEncoder *encoder, const FLAC__byte buffer[], size_t bytes, uint32_t samples, uint32_t current_frame, void *client_data)
{
	Source *source = (Source *)client_data;
	(void)encoder;
	(void)samples;
	(void)current_frame;
	if(!buffer_store_(&source->bytes, (FLAC__uint64)source->pos, buffer, bytes))
		return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
	source->pos += bytes;
	return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

static FLAC__StreamEncoderSeekStatus source_seek_cb_(const FLAC__StreamEncoder *encoder, FLAC__uint64 absolute_byte_offset, void *client_data)
{
	Source *source = (Source *)client_data;
	(void)encoder;
	if(absolute_byte_offset > (FLAC__uint64)source->bytes.size)
		return FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
	source->pos = (size_t)absolute_byte_offset;
	return FLAC__STREAM_ENCODER_SEEK_STATUS_OK;
}

static FLAC__StreamEncoderTellStatus source_tell_cb_(const FLAC__StreamEncoder *encoder, FLAC__uint64 *absolute_byte_offset, void *client_data)
{
	Source *source = (Source *)client_data;
	(void)encoder;
	*absolute_byte_offset = (FLAC__uint64)source->pos;
	return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}

static FLAC__StreamMetadata *source_build_cuesheet_(const SourceSpec *spec)
{
	FLAC__StreamMetadata *cue = FLAC__metadata_object_new(FLAC__METADATA_TYPE_CUESHEET);
	uint32_t t;

	if(cue == NULL)
		return NULL;
	if(spec->catalog != NULL) {
		strncpy(cue->data.cue_sheet.media_catalog_number, spec->catalog, sizeof(cue->data.cue_sheet.media_catalog_number) - 1);
	}
	cue->data.cue_sheet.lead_in = 0;
	cue->data.cue_sheet.is_cd = false;

	if(!FLAC__metadata_object_cuesheet_resize_tracks(cue, spec->num_tracks + 1))
		goto fail;

	for(t = 0; t < spec->num_tracks; t++) {
		FLAC__StreamMetadata_CueSheet_Track *track = &cue->data.cue_sheet.tracks[t];
		uint32_t base = spec->pregap[t] != 0 ? 2 : 1;
		uint32_t num_indices = base + spec->num_extra_indices[t];
		uint32_t k;

		track->number = spec->track_numbers[t];
		track->offset = spec->track_offsets[t];
		track->type = 0;
		track->pre_emphasis = (t % 2) ? 1 : 0;
		{
			char isrc[13];
			memset(isrc, 0, sizeof(isrc));
			snprintf(isrc, sizeof(isrc), "USX%02u%07u", (t + 1) % 100, (unsigned)(spec->track_offsets[t] % 10000000u));
			memcpy(track->isrc, isrc, 12);
		}
		if(!FLAC__metadata_object_cuesheet_track_resize_indices(cue, t, num_indices))
			goto fail;
		if(spec->pregap[t] != 0) {
			track->indices[0].number = 0;
			track->indices[0].offset = 0;
			track->indices[1].number = 1;
			track->indices[1].offset = spec->pregap[t];
		}
		else {
			track->indices[0].number = 1;
			track->indices[0].offset = spec->index01_extra[t];
		}
		for(k = 0; k < spec->num_extra_indices[t]; k++) {
			track->indices[base + k].number = (FLAC__uint8)(2 + k);
			track->indices[base + k].offset = spec->extra_index_offsets[t][k];
		}
	}

	{
		FLAC__StreamMetadata_CueSheet_Track *leadout = &cue->data.cue_sheet.tracks[spec->num_tracks];
		leadout->number = 170;
		leadout->offset = spec->track_offsets[spec->num_tracks];
		leadout->type = 0;
		leadout->pre_emphasis = 0;
	}

	if(!FLAC__metadata_object_cuesheet_is_legal(cue, false, NULL))
		goto fail;
	return cue;

fail:
	FLAC__metadata_object_delete(cue);
	return NULL;
}

static int source_build_metadata_(const SourceSpec *spec, FLAC__StreamMetadata **blocks, uint32_t *num_blocks, FLAC__StreamMetadata **cue_out)
{
	uint32_t n = 0;
	FLAC__StreamMetadata *cue;

	cue = source_build_cuesheet_(spec);
	if(cue == NULL)
		return 0;
	blocks[n++] = cue;

	if(spec->extra_metadata) {
		FLAC__StreamMetadata *seektable = FLAC__metadata_object_new(FLAC__METADATA_TYPE_SEEKTABLE);
		FLAC__StreamMetadata *application = FLAC__metadata_object_new(FLAC__METADATA_TYPE_APPLICATION);
		FLAC__StreamMetadata *picture = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PICTURE);
		FLAC__StreamMetadata *padding = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PADDING);
		FLAC__byte app_data[4] = { 1, 2, 3, 4 };
		FLAC__byte pic_data[8] = { 9, 8, 7, 6, 5, 4, 3, 2 };

		if(seektable == NULL || application == NULL || picture == NULL || padding == NULL) {
			FLAC__metadata_object_delete(seektable);
			FLAC__metadata_object_delete(application);
			FLAC__metadata_object_delete(picture);
			FLAC__metadata_object_delete(padding);
			goto fail;
		}
		if(!FLAC__metadata_object_seektable_template_append_spaced_points(seektable, 4, spec->total_samples) ||
		   !FLAC__metadata_object_application_set_data(application, app_data, sizeof(app_data), true) ||
		   !FLAC__metadata_object_picture_set_mime_type(picture, "image/png", true) ||
		   !FLAC__metadata_object_picture_set_data(picture, pic_data, sizeof(pic_data), true)) {
			FLAC__metadata_object_delete(seektable);
			FLAC__metadata_object_delete(application);
			FLAC__metadata_object_delete(picture);
			FLAC__metadata_object_delete(padding);
			goto fail;
		}
		application->data.application.id[0] = 't';
		application->data.application.id[1] = 'e';
		application->data.application.id[2] = 's';
		application->data.application.id[3] = 't';
		padding->length = 64;
		blocks[n++] = seektable;
		blocks[n++] = application;
		blocks[n++] = picture;
		blocks[n++] = padding;
	}

	*num_blocks = n;
	*cue_out = cue;
	return 1;

fail:
	FLAC__metadata_object_delete(cue);
	return 0;
}

static int source_encode_(const SourceSpec *spec, Source *source)
{
	FLAC__StreamEncoder *encoder = NULL;
	FLAC__StreamMetadata *blocks[8];
	FLAC__StreamMetadata *cue = NULL;
	uint32_t num_blocks = 0;
	FLAC__StreamEncoderInitStatus init_status;
	FLAC__int32 *interleaved = NULL;
	FLAC__uint64 i;
	int ok = 0;

	buffer_init_(&source->bytes);
	source->pos = 0;
	source->pcm = NULL;

	if(!source_render_pcm_(spec, source))
		goto done;
	if(!source_build_metadata_(spec, blocks, &num_blocks, &cue))
		goto done;

	interleaved = (FLAC__int32 *)tmalloc((size_t)(spec->total_samples * spec->channels) * sizeof(FLAC__int32));
	if(interleaved == NULL)
		goto done;
	for(i = 0; i < spec->total_samples; i++) {
		uint32_t c;
		for(c = 0; c < spec->channels; c++)
			interleaved[i * spec->channels + c] = source->pcm[i * spec->channels + c];
	}

	encoder = FLAC__stream_encoder_new();
	if(encoder == NULL)
		goto done;
	FLAC__stream_encoder_set_channels(encoder, spec->channels);
	FLAC__stream_encoder_set_bits_per_sample(encoder, spec->bits_per_sample);
	FLAC__stream_encoder_set_sample_rate(encoder, spec->sample_rate);
	FLAC__stream_encoder_set_blocksize(encoder, spec->blocksize);
	FLAC__stream_encoder_set_compression_level(encoder, 0);
	FLAC__stream_encoder_set_total_samples_estimate(encoder, spec->total_samples);
	FLAC__stream_encoder_set_metadata(encoder, blocks, num_blocks);

	init_status = FLAC__stream_encoder_init_stream(encoder, source_write_cb_, source_seek_cb_, source_tell_cb_, NULL, source);
	if(init_status != FLAC__STREAM_ENCODER_INIT_STATUS_OK)
		goto done;
	if(!FLAC__stream_encoder_process_interleaved(encoder, interleaved, (uint32_t)spec->total_samples))
		goto done;
	if(!FLAC__stream_encoder_finish(encoder))
		goto done;

	ok = 1;

done:
	if(encoder != NULL)
		FLAC__stream_encoder_delete(encoder);
	while(num_blocks > 0)
		FLAC__metadata_object_delete(blocks[--num_blocks]);
	tfree(interleaved);
	if(!ok) {
		buffer_clear_(&source->bytes);
		tfree(source->pcm);
		source->pcm = NULL;
	}
	return ok;
}

/* === PART 3 MARKER === */

/***********************************************************************
 *
 * Split IO harness
 *
 ***********************************************************************/

#define MAX_SEGMENTS 100

typedef struct {
	uint32_t track;
	FLAC__uint64 expected_samples;
	ByteBuffer bytes;
	FLAC__bool begun;
	FLAC__bool ended;
	FLAC__bool complete;
	FLAC__uint64 max_end;   /* high-water mark of written offsets */
	uint32_t writes;
} OutputRecord;

typedef struct {
	/* Source reading */
	const FLAC__byte *source;
	size_t source_size;
	size_t source_pos;
	size_t read_chunk;          /* 0 means "ask for everything" */
	uint32_t read_calls;
	size_t bytes_read;

	/* Events */
	char events[4096];

	/* Outputs */
	OutputRecord outputs[MAX_SEGMENTS];
	uint32_t num_outputs;
	uint32_t active_outputs;
	uint32_t max_active_outputs;
	uint32_t begin_count;
	uint32_t end_count;
	uint32_t bad_end_count;
	uint32_t opened_tracks;

	/* Fault injection */
	uint32_t fail_read_call;      /* 0 = disabled */
	uint32_t fail_begin_index;    /* 0 = disabled */
	uint32_t fail_write_call;     /* 0 = disabled */
	uint32_t write_calls;
} SplitHarness;

static void harness_init_(SplitHarness *h, const Source *source)
{
	memset(h, 0, sizeof(*h));
	h->source = source->bytes.data;
	h->source_size = source->bytes.size;
	h->read_chunk = 0;
}

static void harness_event_(SplitHarness *h, const char *event, uint32_t track)
{
	char entry[64];
	size_t used = strlen(h->events);
	snprintf(entry, sizeof(entry), "%s%u;", event, track);
	if(used + strlen(entry) < sizeof(h->events))
		strcat(h->events, entry);
}

static FLAC__StreamDecoderReadStatus harness_read_(void *client_data, FLAC__byte buffer[], size_t *bytes)
{
	SplitHarness *h = (SplitHarness *)client_data;
	size_t request = *bytes;
	size_t available;
	size_t take;

	h->read_calls++;
	if(h->fail_read_call != 0 && h->read_calls == h->fail_read_call) {
		harness_event_(h, "R!", 0);
		*bytes = 0;
		return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
	}
	if(request == 0) {
		*bytes = 0;
		return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
	}
	if(h->source_pos >= h->source_size) {
		*bytes = 0;
		return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
	}
	available = h->source_size - h->source_pos;
	take = available;
	if(h->read_chunk != 0 && take > h->read_chunk)
		take = h->read_chunk;
	if(take > request)
		take = request;
	memcpy(buffer, h->source + h->source_pos, take);
	h->source_pos += take;
	h->bytes_read += take;
	*bytes = take;
	return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
}

static FLAC__bool harness_begin_(void *client_data, uint32_t track, FLAC__uint64 samples)
{
	SplitHarness *h = (SplitHarness *)client_data;
	OutputRecord *output;

	h->begin_count++;
	harness_event_(h, "B", track);
	if(h->fail_begin_index != 0 && h->begin_count == h->fail_begin_index)
		return false;
	if(h->num_outputs >= MAX_SEGMENTS)
		return false;
	if(h->active_outputs != 0)
		return false; /* only one output may be active */
	output = &h->outputs[h->num_outputs++];
	memset(output, 0, sizeof(*output));
	output->track = track;
	output->expected_samples = samples;
	output->begun = true;
	buffer_init_(&output->bytes);
	h->active_outputs = 1;
	h->opened_tracks++;
	if(h->opened_tracks > h->max_active_outputs)
		h->max_active_outputs = h->opened_tracks;
	return true;
}

static FLAC__bool harness_write_(void *client_data, uint32_t track, FLAC__uint64 byte_offset, const FLAC__byte buffer[], size_t bytes)
{
	SplitHarness *h = (SplitHarness *)client_data;
	OutputRecord *output;

	if(h->active_outputs != 1 || h->num_outputs == 0)
		return false;
	output = &h->outputs[h->num_outputs - 1];
	if(output->track != track)
		return false;

	h->write_calls++;
	if(h->fail_write_call != 0 && h->write_calls == h->fail_write_call) {
		harness_event_(h, "W!", track);
		return false;
	}

	output->writes++;
	/* The output stream may rewrite its own earlier bytes; offsets must at
	 * least always address the current output. */
	if(!buffer_store_(&output->bytes, byte_offset, buffer, bytes))
		return false;
	if(byte_offset + bytes > output->max_end)
		output->max_end = byte_offset + bytes;
	return true;
}

static void harness_end_(void *client_data, uint32_t track, FLAC__bool complete)
{
	SplitHarness *h = (SplitHarness *)client_data;
	OutputRecord *output;

	if(h->active_outputs != 1 || h->num_outputs == 0) {
		h->bad_end_count++;
		return;
	}
	output = &h->outputs[h->num_outputs - 1];
	if(output->track != track) {
		h->bad_end_count++;
		return;
	}
	output->ended = true;
	output->complete = complete;
	h->active_outputs = 0;
	h->end_count++;
	h->opened_tracks = 0;
	harness_event_(h, complete ? "E+" : "E-", track);
}

static void harness_io_(SplitHarness *h, FLAC__CueSplitIO *io)
{
	io->client_data = h;
	io->read = harness_read_;
	io->begin = harness_begin_;
	io->write = harness_write_;
	io->end = harness_end_;
}

/* Mark an end callback with complete=false for a previous run's record. */

static void harness_clear_(SplitHarness *h)
{
	uint32_t i;
	for(i = 0; i < h->num_outputs; i++)
		buffer_clear_(&h->outputs[i].bytes);
	h->num_outputs = 0;
}

/* === PART 4 MARKER === */

/***********************************************************************
 *
 * Independent verification with the regular stream decoder
 *
 ***********************************************************************/

typedef struct {
	const FLAC__byte *data;
	size_t size;
	size_t pos;
	FLAC__int32 *pcm;      /* channel-major decoded PCM */
	size_t pcm_capacity;   /* in samples per channel */
	FLAC__uint64 samples;
	FLAC__uint32 channels;
	FLAC__uint32 bits_per_sample;
	FLAC__uint32 sample_rate;
	FLAC__uint64 total_samples;
	FLAC__byte md5sum[16];
	FLAC__bool md5_nonzero;
	FLAC__bool have_streaminfo;
	FLAC__bool have_cuesheet;
	FLAC__StreamMetadata *cuesheet;
	FLAC__bool saw_error;
	FLAC__bool md5_ok;
	uint32_t count_streaminfo;
	uint32_t count_vorbis_comment;
	uint32_t count_cuesheet;
	uint32_t count_seektable;
	uint32_t count_application;
	uint32_t count_picture;
	uint32_t count_padding;
	uint32_t count_other;
} Decoded;

typedef struct {
	Decoded *decoded;
} DecodeState;

static FLAC__StreamDecoderReadStatus decode_read_(const FLAC__StreamDecoder *decoder, FLAC__byte buffer[], size_t *bytes, void *client_data)
{
	DecodeState *state = (DecodeState *)client_data;
	Decoded *d = state->decoded;
	size_t available;
	(void)decoder;

	if(*bytes == 0)
		return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
	if(d->pos >= d->size) {
		*bytes = 0;
		return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
	}
	available = d->size - d->pos;
	if(available > *bytes)
		available = *bytes;
	memcpy(buffer, d->data + d->pos, available);
	d->pos += available;
	*bytes = available;
	return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
}

static FLAC__StreamDecoderWriteStatus decode_write_(const FLAC__StreamDecoder *decoder, const FLAC__Frame *frame, const FLAC__int32 * const buffer[], void *client_data)
{
	DecodeState *state = (DecodeState *)client_data;
	Decoded *d = state->decoded;
	uint32_t i, c;
	(void)decoder;

	if(++d->channels == 0) { /* never true; keeps compiler quiet about unused fields */
	}
	d->channels = frame->header.channels;
	d->bits_per_sample = frame->header.bits_per_sample;
	d->sample_rate = frame->header.sample_rate;

	if(d->samples + frame->header.blocksize > d->pcm_capacity) {
		size_t new_cap = (size_t)(d->samples + frame->header.blocksize) * 2;
		FLAC__int32 *new_pcm = (FLAC__int32 *)trealloc(d->pcm, new_cap * frame->header.channels * sizeof(FLAC__int32));
		if(new_pcm == NULL)
			return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
		d->pcm = new_pcm;
		d->pcm_capacity = new_cap;
	}
	for(i = 0; i < frame->header.blocksize; i++)
		for(c = 0; c < frame->header.channels; c++)
			d->pcm[(size_t)(d->samples + i) * frame->header.channels + c] = buffer[c][i];
	d->samples += frame->header.blocksize;
	return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void decode_metadata_(const FLAC__StreamDecoder *decoder, const FLAC__StreamMetadata *metadata, void *client_data)
{
	DecodeState *state = (DecodeState *)client_data;
	Decoded *d = state->decoded;
	uint32_t i;

	(void)decoder;

	switch(metadata->type) {
	case FLAC__METADATA_TYPE_STREAMINFO: d->count_streaminfo++; break;
	case FLAC__METADATA_TYPE_VORBIS_COMMENT: d->count_vorbis_comment++; break;
	case FLAC__METADATA_TYPE_CUESHEET: d->count_cuesheet++; break;
	case FLAC__METADATA_TYPE_SEEKTABLE: d->count_seektable++; break;
	case FLAC__METADATA_TYPE_APPLICATION: d->count_application++; break;
	case FLAC__METADATA_TYPE_PICTURE: d->count_picture++; break;
	case FLAC__METADATA_TYPE_PADDING: d->count_padding++; break;
	default: d->count_other++; break;
	}

	if(metadata->type == FLAC__METADATA_TYPE_STREAMINFO) {
		FLAC__byte acc = 0;
		d->have_streaminfo = true;
		d->total_samples = metadata->data.stream_info.total_samples;
		memcpy(d->md5sum, metadata->data.stream_info.md5sum, 16);
		for(i = 0; i < 16; i++)
			acc |= d->md5sum[i];
		d->md5_nonzero = acc != 0;
	}
	else if(metadata->type == FLAC__METADATA_TYPE_CUESHEET) {
		if(d->cuesheet != NULL)
			FLAC__metadata_object_delete(d->cuesheet);
		d->cuesheet = FLAC__metadata_object_clone(metadata);
		d->have_cuesheet = d->cuesheet != NULL;
	}
}

static void decode_error_(const FLAC__StreamDecoder *decoder, FLAC__StreamDecoderErrorStatus status, void *client_data)
{
	DecodeState *state = (DecodeState *)client_data;
	(void)decoder;
	(void)status;
	state->decoded->saw_error = true;
}

static int decode_buffer_(const FLAC__byte *data, size_t size, Decoded *decoded)
{
	FLAC__StreamDecoder *decoder;
	DecodeState state;
	FLAC__StreamDecoderInitStatus init_status;
	int ok;

	memset(decoded, 0, sizeof(*decoded));
	decoded->data = data;
	decoded->size = size;
	state.decoded = decoded;

	decoder = FLAC__stream_decoder_new();
	if(decoder == NULL)
		return 0;

	FLAC__stream_decoder_set_md5_checking(decoder, true);
	/* Count every metadata block type so inheritance can be asserted. */
	FLAC__stream_decoder_set_metadata_respond_all(decoder);

	init_status = FLAC__stream_decoder_init_stream(decoder, decode_read_, NULL, NULL, NULL, NULL, decode_write_, decode_metadata_, decode_error_, &state);
	if(init_status != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
		FLAC__stream_decoder_delete(decoder);
		return 0;
	}
	ok = FLAC__stream_decoder_process_until_end_of_stream(decoder);
	decoded->md5_ok = FLAC__stream_decoder_finish(decoder);
	FLAC__stream_decoder_delete(decoder);
	return ok;
}

static void decoded_clear_(Decoded *decoded)
{
	tfree(decoded->pcm);
	decoded->pcm = NULL;
	if(decoded->cuesheet != NULL) {
		FLAC__metadata_object_delete(decoded->cuesheet);
		decoded->cuesheet = NULL;
	}
}

/* === PART 5 MARKER === */

/***********************************************************************
 *
 * Reference plan shared by the tests
 *
 ***********************************************************************/

typedef struct {
	uint32_t track;
	FLAC__uint64 start;
	FLAC__uint64 end;
	FLAC__bool synthetic;
} RefSegment;

static uint32_t reference_plan_(const SourceSpec *spec, FLAC__CueSplitPregapPolicy policy, RefSegment *segments)
{
	uint32_t n = 0;
	uint32_t t;

	if(policy == FLAC__CUESPLIT_PREGAP_PREVIOUS) {
		FLAC__uint64 first_cut = spec->track_offsets[0] + (spec->pregap[0] != 0 ? spec->pregap[0] : spec->index01_extra[0]);
		if(first_cut > 0) {
			segments[n].track = 0;
			segments[n].start = 0;
			segments[n].end = first_cut;
			segments[n].synthetic = true;
			n++;
		}
		for(t = 0; t < spec->num_tracks; t++) {
			FLAC__uint64 start = spec->track_offsets[t] + (spec->pregap[t] != 0 ? spec->pregap[t] : spec->index01_extra[t]);
			FLAC__uint64 end = (t + 1 < spec->num_tracks) ? (spec->track_offsets[t+1] + (spec->pregap[t+1] != 0 ? spec->pregap[t+1] : spec->index01_extra[t+1])) : spec->track_offsets[spec->num_tracks];
			segments[n].track = t + 1;
			segments[n].start = start;
			segments[n].end = end;
			segments[n].synthetic = false;
			n++;
		}
	}
	else {
		for(t = 0; t < spec->num_tracks; t++) {
			segments[n].track = t + 1;
			segments[n].start = spec->track_offsets[t];
			segments[n].end = spec->track_offsets[t+1];
			segments[n].synthetic = false;
			n++;
		}
	}
	return n;
}

/* Enumerate the absolute index offsets of source music track t, in order. */
static uint32_t source_track_indices_(const SourceSpec *spec, uint32_t t, FLAC__uint64 *absolute, uint32_t max)
{
	uint32_t n = 0;
	uint32_t k;

	if(spec->pregap[t] != 0) {
		if(n < max)
			absolute[n] = spec->track_offsets[t];
		n++;
		if(n < max)
			absolute[n] = spec->track_offsets[t] + spec->pregap[t];
		n++;
	}
	else {
		if(n < max)
			absolute[n] = spec->track_offsets[t] + spec->index01_extra[t];
		n++;
	}
	for(k = 0; k < spec->num_extra_indices[t]; k++) {
		if(n < max)
			absolute[n] = spec->track_offsets[t] + spec->extra_index_offsets[t][k];
		n++;
	}
	return n;
}

static void source_isrc_(uint32_t t, FLAC__uint64 offset, char out[13])
{
	memset(out, 0, 13);
	snprintf(out, 13, "USX%02u%07u", (t + 1) % 100, (unsigned)(offset % 10000000u));
}

/* Verify one produced output: exact PCM, STREAMINFO, and CUESHEET metadata. */
static int verify_output_(const SourceSpec *spec, const Source *source, const RefSegment *seg, const OutputRecord *output, int check_samples)
{
	Decoded decoded;
	FLAC__uint64 expected_samples = seg->end - seg->start;
	int ok = 1;

	if(!output->begun || !output->ended || !output->complete)
		ok = 0;

	if(!decode_buffer_(output->bytes.data, output->bytes.size, &decoded)) {
		decoded_clear_(&decoded);
		return 0;
	}

	if(decoded.saw_error)
		ok = 0;
	/* The independent decoder verified the output's non-zero STREAMINFO MD5
	 * against the PCM it actually decoded. */
	if(!decoded.md5_ok)
		ok = 0;
	if(!decoded.have_streaminfo || !decoded.md5_nonzero)
		ok = 0;
	if(decoded.total_samples != expected_samples)
		ok = 0;
	if(decoded.samples != expected_samples)
		ok = 0;
	if(decoded.channels != spec->channels || decoded.bits_per_sample != spec->bits_per_sample || decoded.sample_rate != spec->sample_rate)
		ok = 0;
	/* Exactly one CUESHEET; none of the source's other metadata blocks. */
	if(decoded.count_streaminfo != 1 || decoded.count_cuesheet != 1 || decoded.count_seektable != 0 ||
	   decoded.count_application != 0 || decoded.count_picture != 0 ||
	   decoded.count_padding != 0 || decoded.count_other != 0)
		ok = 0;

	if(check_samples && ok) {
		FLAC__uint64 i;
		uint32_t c;
		for(i = 0; i < decoded.samples && ok; i++) {
			for(c = 0; c < spec->channels; c++) {
				FLAC__int32 expected = source->pcm[(size_t)(seg->start + i) * spec->channels + c];
				if(decoded.pcm[(size_t)i * spec->channels + c] != expected) {
					ok = 0;
					break;
				}
			}
		}
	}

	if(ok) {
		const FLAC__StreamMetadata_CueSheet *cue;
		if(!decoded.have_cuesheet || decoded.cuesheet == NULL) {
			ok = 0;
		}
		else {
			cue = &decoded.cuesheet->data.cue_sheet;
			if(cue->is_cd || cue->lead_in != 0)
				ok = 0;
			if(spec->catalog != NULL && strncmp(cue->media_catalog_number, spec->catalog, 12) != 0)
				ok = 0;
			if(cue->num_tracks != 2) {
				ok = 0;
			}
			else {
				const FLAC__StreamMetadata_CueSheet_Track *music = &cue->tracks[0];
				const FLAC__StreamMetadata_CueSheet_Track *leadout = &cue->tracks[1];

				if(leadout->number != 170 || leadout->offset != expected_samples)
					ok = 0;
				if(music->offset != 0 || music->type != 0)
					ok = 0;

				if(seg->synthetic) {
					if(music->number != 1 || music->pre_emphasis != 0 || music->isrc[0] != '\0')
						ok = 0;
					if(music->num_indices != 1 || music->indices[0].number != 1 || music->indices[0].offset != 0)
						ok = 0;
				}
				else {
					uint32_t t = seg->track - 1;
					FLAC__uint64 source_absolute[8];
					uint32_t source_count = source_track_indices_(spec, t, source_absolute, 8);
					uint32_t expected_count = 0;
					uint32_t j;
					char isrc[13];

					if(music->number != spec->track_numbers[t])
						ok = 0;
					if((uint32_t)music->pre_emphasis != (t % 2))
						ok = 0;
					source_isrc_(t, spec->track_offsets[t], isrc);
					if(strncmp(music->isrc, isrc, 12) != 0)
						ok = 0;

					for(j = 0; j < source_count; j++) {
						if(source_absolute[j] >= seg->start && source_absolute[j] < seg->end)
							expected_count++;
					}
					if(music->num_indices != expected_count) {
						ok = 0;
					}
					else {
						uint32_t out_index = 0;
						for(j = 0; j < source_count; j++) {
							FLAC__uint64 absolute = source_absolute[j];
							if(absolute < seg->start || absolute >= seg->end)
								continue;
							if(music->indices[out_index].offset != absolute - seg->start)
								ok = 0;
							out_index++;
						}
					}
				}
			}
		}
	}

	decoded_clear_(&decoded);
	return ok;
}

/* === PART 6 MARKER === */

/***********************************************************************
 *
 * Shared test driving
 *
 ***********************************************************************/

typedef struct {
	SourceSpec spec;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
} Fixture;

static int fixture_prepare_(Fixture *f)
{
	Decoded source_check;

	memset(&f->harness, 0, sizeof(f->harness));
	if(!source_encode_(&f->spec, &f->source))
		return 0;
	/* The generated source must itself be complete and carry a real MD5. */
	if(!decode_buffer_(f->source.bytes.data, f->source.bytes.size, &source_check))
		return 0;
	if(!source_check.md5_ok || !source_check.md5_nonzero || source_check.saw_error) {
		decoded_clear_(&source_check);
		return 0;
	}
	decoded_clear_(&source_check);
	harness_init_(&f->harness, &f->source);
	harness_io_(&f->harness, &f->io);
	return 1;
}

static void fixture_clear_(Fixture *f)
{
	harness_clear_(&f->harness);
	buffer_clear_(&f->source.bytes);
	tfree(f->source.pcm);
	f->source.pcm = NULL;
}

/* Run the splitter and compare every output against the reference plan. */
static int run_and_verify_(Fixture *f, FLAC__CueSplitPregapPolicy policy, int check_samples)
{
	RefSegment reference[MAX_SEGMENTS];
	uint32_t expected = reference_plan_(&f->spec, policy, reference);
	FLAC__CueSplitStatus status;
	uint32_t i;

	status = FLAC__stream_cuesplit(&f->io, policy);
	TASK_CHECK(status == FLAC__CUESPLIT_OK);
	TASK_CHECK(f->harness.begin_count == f->harness.end_count);
	TASK_CHECK(f->harness.bad_end_count == 0);
	TASK_CHECK(f->harness.max_active_outputs <= 1);
	TASK_CHECK(f->harness.num_outputs == expected);
	if(f->harness.num_outputs != expected)
		return 1;

	for(i = 0; i < expected; i++) {
		TASK_CHECK(f->harness.outputs[i].track == reference[i].track);
		TASK_CHECK(f->harness.outputs[i].expected_samples == reference[i].end - reference[i].start);
		TASK_CHECK(verify_output_(&f->spec, &f->source, &reference[i], &f->harness.outputs[i], check_samples));
	}
	/* The source was consumed exactly once and no bytes are left over. */
	TASK_CHECK(f->harness.bytes_read == f->source.bytes.size);

	return 0;
}

static void base_spec_(SourceSpec *spec, uint32_t sample_rate, uint32_t channels, uint32_t bits_per_sample, FLAC__uint64 total_samples)
{
	memset(spec, 0, sizeof(*spec));
	spec->sample_rate = sample_rate;
	spec->channels = channels;
	spec->bits_per_sample = bits_per_sample;
	spec->blocksize = 576;
	spec->total_samples = total_samples;
	spec->catalog = "1234567890123";
}

/***********************************************************************
 *
 * routing group
 *
 ***********************************************************************/

/* Three tracks with pregaps, exercising both policies. */
static int case_pregap_policies(void)
{
	Fixture f;
	FLAC__CueSplitPregapPolicy policies[2] = { FLAC__CUESPLIT_PREGAP_NEXT, FLAC__CUESPLIT_PREGAP_PREVIOUS };
	uint32_t p;

	for(p = 0; p < 2; p++) {
		memset(&f, 0, sizeof(f));
		base_spec_(&f.spec, 44100, 2, 16, 5000);
		f.spec.num_tracks = 3;
		f.spec.track_offsets[0] = 0;
		f.spec.track_offsets[1] = 1500;
		f.spec.track_offsets[2] = 3200;
		f.spec.track_offsets[3] = 5000;
		f.spec.track_numbers[0] = 1;
		f.spec.track_numbers[1] = 2;
		f.spec.track_numbers[2] = 3;
		f.spec.pregap[0] = 300;
		f.spec.pregap[1] = 250;
		f.spec.pregap[2] = 400;

		TASK_CHECK(fixture_prepare_(&f));
		if(run_and_verify_(&f, policies[p], 1))
			return 1;
		if(policies[p] == FLAC__CUESPLIT_PREGAP_NEXT)
			TASK_CHECK(f.harness.num_outputs == 3);
		else
			TASK_CHECK(f.harness.num_outputs == 4); /* includes track 0 */
		fixture_clear_(&f);
	}
	return 0;
}

/* PREVIOUS policy with hidden audio before the first INDEX01. */
static int case_hidden_first_track_audio(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 1, 16, 4000);
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 2000;
	f.spec.track_offsets[2] = 4000;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;
	f.spec.pregap[0] = 700;
	f.spec.pregap[1] = 0;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_PREVIOUS, 1))
		return 1;
	TASK_CHECK(f.harness.num_outputs == 3);
	TASK_CHECK(f.harness.outputs[0].track == 0);
	TASK_CHECK(f.harness.outputs[0].expected_samples == 700);
	TASK_CHECK(f.harness.outputs[1].expected_samples == 1300); /* 2000-700 */
	TASK_CHECK(f.harness.outputs[2].expected_samples == 2000); /* 4000-2000 */
	fixture_clear_(&f);
	return 0;
}

/* No pregaps at all: both policies produce identical cuts. */
static int case_no_pregap(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 48000, 2, 16, 3000);
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1200;
	f.spec.track_offsets[2] = 3000;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_PREVIOUS, 1))
		return 1;
	/* No audio precedes the first INDEX01, so there is no track 0. */
	TASK_CHECK(f.harness.num_outputs == 2);
	fixture_clear_(&f);
	return 0;
}

/* A single source frame spans several output boundaries. */
static int case_frame_spans_many_cuts(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 4000);
	f.spec.blocksize = 4096; /* one frame covers everything */
	f.spec.num_tracks = 5;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 500;
	f.spec.track_offsets[2] = 1100;
	f.spec.track_offsets[3] = 1400;
	f.spec.track_offsets[4] = 2500;
	f.spec.track_offsets[5] = 4000;
	{
		uint32_t t;
		for(t = 0; t < 5; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = (t == 2) ? 1 : 0;
		}
	}

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	fixture_clear_(&f);

	/* PREVIOUS with the same dense cuts. */
	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 4000);
	f.spec.blocksize = 4096;
	f.spec.num_tracks = 5;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 500;
	f.spec.track_offsets[2] = 1100;
	f.spec.track_offsets[3] = 1400;
	f.spec.track_offsets[4] = 2500;
	f.spec.track_offsets[5] = 4000;
	{
		uint32_t t;
		for(t = 0; t < 5; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = (t == 2) ? 1 : 0;
		}
	}
	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_PREVIOUS, 1))
		return 1;
	fixture_clear_(&f);
	return 0;
}

/* Final partial frame shorter than the encoder blocksize. */
static int case_short_tail_frame(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 48000, 1, 24, 1000);
	f.spec.blocksize = 576;
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 300;
	f.spec.track_offsets[2] = 1000;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	fixture_clear_(&f);
	return 0;
}

/* Mono 24-bit and stereo 16-bit formats. */
static int case_mono24_and_stereo16(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 1, 24, 3600);
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1700;
	f.spec.track_offsets[2] = 3600;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;
	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	fixture_clear_(&f);

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 48000, 2, 16, 3600);
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1700;
	f.spec.track_offsets[2] = 3600;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;
	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	fixture_clear_(&f);
	return 0;
}

/* Tracks with INDEX02/INDEX03 points: only indices inside the output interval
 * survive, renumbered from the local start. */
static int case_multiple_indices(void)
{
	Fixture f;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 4000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1200;
	f.spec.track_offsets[2] = 2500;
	f.spec.track_offsets[3] = 4000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++)
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
	}
	f.spec.pregap[0] = 200;
	f.spec.num_extra_indices[0] = 2;
	f.spec.extra_index_offsets[0][0] = 600;
	f.spec.extra_index_offsets[0][1] = 1000;
	f.spec.num_extra_indices[1] = 1;
	f.spec.extra_index_offsets[1][0] = 400;
	f.spec.num_extra_indices[2] = 3;
	f.spec.extra_index_offsets[2][0] = 300;
	f.spec.extra_index_offsets[2][1] = 700;
	f.spec.extra_index_offsets[2][2] = 1200;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	/* Track 1 (output 0): INDEX00 at 0, INDEX01 at 200, INDEX02 at 600 and
	 * INDEX03 at 1000, all relative to the output start (which is 0). */
	{
		Decoded d;
		TASK_CHECK(decode_buffer_(f.harness.outputs[0].bytes.data, f.harness.outputs[0].bytes.size, &d));
		TASK_CHECK(d.cuesheet != NULL);
		if(d.cuesheet != NULL) {
			const FLAC__StreamMetadata_CueSheet *cue = &d.cuesheet->data.cue_sheet;
			TASK_CHECK(cue->tracks[0].num_indices == 4);
			TASK_CHECK(cue->tracks[0].indices[0].number == 0 && cue->tracks[0].indices[0].offset == 0);
			TASK_CHECK(cue->tracks[0].indices[1].number == 1 && cue->tracks[0].indices[1].offset == 200);
			TASK_CHECK(cue->tracks[0].indices[2].number == 2 && cue->tracks[0].indices[2].offset == 600);
			TASK_CHECK(cue->tracks[0].indices[3].number == 3 && cue->tracks[0].indices[3].offset == 1000);
		}
		decoded_clear_(&d);
	}
	fixture_clear_(&f);

	/* Under PREVIOUS the pregap indices fall into the preceding output; the
	 * last track's INDEX02.. points must survive on it. */
	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 4000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1200;
	f.spec.track_offsets[2] = 2500;
	f.spec.track_offsets[3] = 4000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++)
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
	}
	f.spec.pregap[0] = 200;
	f.spec.num_extra_indices[0] = 2;
	f.spec.extra_index_offsets[0][0] = 600;
	f.spec.extra_index_offsets[0][1] = 1000;
	f.spec.num_extra_indices[1] = 1;
	f.spec.extra_index_offsets[1][0] = 400;
	f.spec.num_extra_indices[2] = 3;
	f.spec.extra_index_offsets[2][0] = 300;
	f.spec.extra_index_offsets[2][1] = 700;
	f.spec.extra_index_offsets[2][2] = 1200;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_PREVIOUS, 1))
		return 1;
	fixture_clear_(&f);
	return 0;
}

/* Source carries SEEKTABLE/APPLICATION/PICTURE/PADDING/VORBIS_COMMENT; the
 * outputs must contain none of them. */
static int case_extra_metadata_not_inherited(void)
{
	Fixture f;
	uint32_t i;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 2500);
	f.spec.num_tracks = 2;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1000;
	f.spec.track_offsets[2] = 2500;
	f.spec.track_numbers[0] = 1;
	f.spec.track_numbers[1] = 2;
	f.spec.extra_metadata = true;

	TASK_CHECK(fixture_prepare_(&f));
	if(run_and_verify_(&f, FLAC__CUESPLIT_PREGAP_NEXT, 1))
		return 1;
	for(i = 0; i < f.harness.num_outputs; i++) {
		Decoded decoded;
		TASK_CHECK(decode_buffer_(f.harness.outputs[i].bytes.data, f.harness.outputs[i].bytes.size, &decoded));
		TASK_CHECK(decoded.have_cuesheet);
		TASK_CHECK(decoded.cuesheet != NULL && decoded.cuesheet->data.cue_sheet.num_tracks == 2);
		/* The source had a seektable/application/picture/padding; the output
		 * must keep only STREAMINFO, VORBIS_COMMENT and CUESHEET. */
		TASK_CHECK(decoded.count_seektable == 0);
		TASK_CHECK(decoded.count_application == 0);
		TASK_CHECK(decoded.count_picture == 0);
		TASK_CHECK(decoded.count_padding == 0);
		TASK_CHECK(decoded.count_other == 0);
		TASK_CHECK(decoded.count_cuesheet == 1);
		decoded_clear_(&decoded);
	}
	fixture_clear_(&f);
	return 0;
}

/* === PART 7 MARKER === */

/***********************************************************************
 *
 * metadata group
 *
 ***********************************************************************/

static int case_missing_cuesheet(void)
{
	/* Encode a plain FLAC without a CUESHEET. */
	FLAC__StreamEncoder *encoder;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
	FLAC__int32 interleaved[800];
	FLAC__StreamEncoderInitStatus init_status;
	uint32_t i;
	FLAC__CueSplitStatus status;

	memset(&source, 0, sizeof(source));
	buffer_init_(&source.bytes);
	for(i = 0; i < 800; i++)
		interleaved[i] = (FLAC__int32)(i * 37u) - 1000;
	encoder = FLAC__stream_encoder_new();
	TASK_CHECK(encoder != NULL);
	FLAC__stream_encoder_set_channels(encoder, 2);
	FLAC__stream_encoder_set_bits_per_sample(encoder, 16);
	FLAC__stream_encoder_set_sample_rate(encoder, 44100);
	FLAC__stream_encoder_set_blocksize(encoder, 256);
	FLAC__stream_encoder_set_total_samples_estimate(encoder, 400);
	init_status = FLAC__stream_encoder_init_stream(encoder, source_write_cb_, NULL, NULL, NULL, &source);
	TASK_CHECK(init_status == FLAC__STREAM_ENCODER_INIT_STATUS_OK);
	TASK_CHECK(FLAC__stream_encoder_process_interleaved(encoder, interleaved, 400));
	TASK_CHECK(FLAC__stream_encoder_finish(encoder));
	FLAC__stream_encoder_delete(encoder);

	memset(&harness, 0, sizeof(harness));
	harness_init_(&harness, &source);
	harness_io_(&harness, &io);
	status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
	TASK_CHECK(harness.begin_count == 0);
	harness_clear_(&harness);
	buffer_clear_(&source.bytes);
	return 0;
}

/* A valid source with an intentionally damaged index layout must be rejected
 * before the first begin.  Each case edits the encoded CUESHEET in place and
 * re-encodes, because the encoder validates CUESHEETs itself. */
static int case_bad_index_layouts(void)
{
	static const struct {
		const char *name;
		uint32_t track;      /* music track to damage */
		int kind;
	} cases[] = {
		{ "index01_missing", 0, 0 },
		{ "index00_offset", 0, 1 },
		{ "index_gap", 1, 2 },
		{ "index_out_of_range", 1, 3 },
		{ "track_offset_order", 0, 4 },
		{ "non_audio_track", 0, 5 },
		{ "leadout_offset", 1, 6 },
		{ "leadout_index", 1, 7 },
		{ "track_number_gap", 1, 8 },
		{ "index_overflow", 1, 9 }
	};
	uint32_t c;
	uint32_t exercised = 0;

	for(c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		FLAC__StreamMetadata *cue;
		FLAC__StreamMetadata *blocks[1];
		SourceSpec spec;
		Source source;
		SplitHarness harness;
		FLAC__CueSplitIO io;
		FLAC__StreamEncoder *encoder;
		FLAC__StreamEncoderInitStatus init_status;
		FLAC__StreamMetadata_CueSheet *cs;
		FLAC__int32 *interleaved;
		FLAC__uint64 i;
		FLAC__CueSplitStatus status;

		memset(&source, 0, sizeof(source));
		buffer_init_(&source.bytes);
		memset(&spec, 0, sizeof(spec));
		base_spec_(&spec, 44100, 2, 16, 2400);
		spec.num_tracks = 2;
		spec.track_offsets[0] = 0;
		spec.track_offsets[1] = 1000;
		spec.track_offsets[2] = 2400;
		spec.track_numbers[0] = 1;
		spec.track_numbers[1] = 2;
		spec.pregap[0] = 200;
		spec.pregap[1] = 150;
		TASK_CHECK(source_render_pcm_(&spec, &source));

		cue = source_build_cuesheet_(&spec);
		TASK_CHECK(cue != NULL);
		cs = &cue->data.cue_sheet;
		switch(cases[c].kind) {
		case 0:
			/* Remove INDEX01 from track 0, leaving only INDEX00. */
			TASK_CHECK(FLAC__metadata_object_cuesheet_track_resize_indices(cue, 0, 1));
			cs->tracks[0].indices[0].number = 0;
			cs->tracks[0].indices[0].offset = 0;
			break;
		case 1:
			/* INDEX00 not at the track offset. */
			cs->tracks[0].indices[0].offset = 5;
			break;
		case 2:
			/* Break INDEX number continuity on track 1. */
			cs->tracks[1].indices[1].number = 3;
			break;
		case 3:
			/* Push INDEX01 out of the track's interval. */
			cs->tracks[1].indices[1].offset = 2000;
			break;
		case 4:
			/* First track no longer starts at zero. */
			cs->tracks[0].offset = 10;
			cs->tracks[1].offset = 1000;
			break;
		case 5:
			/* A non-audio music track. */
			cs->tracks[0].type = 1;
			break;
		case 6:
			/* Lead-out no longer equals total_samples. */
			cs->tracks[2].offset = spec.total_samples - 1;
			break;
		case 7:
			/* Lead-out carries an index. */
			TASK_CHECK(FLAC__metadata_object_cuesheet_track_resize_indices(cue, 2, 1));
			cs->tracks[2].indices[0].number = 1;
			cs->tracks[2].indices[0].offset = 0;
			break;
		case 8:
			/* Track numbers are not contiguous (1, 4). */
			cs->tracks[1].number = 4;
			break;
		case 9:
			/* Track offset + INDEX offset overflows 64 bits. */
			cs->tracks[1].indices[1].offset = (FLAC__uint64)~(FLAC__uint64)0 - 500;
			break;
		}

		interleaved = (FLAC__int32 *)tmalloc((size_t)(spec.total_samples * spec.channels) * sizeof(FLAC__int32));
		TASK_CHECK(interleaved != NULL);
		for(i = 0; i < spec.total_samples; i++) {
			uint32_t ch;
			for(ch = 0; ch < spec.channels; ch++)
				interleaved[i * spec.channels + ch] = source.pcm[i * spec.channels + ch];
		}

		encoder = FLAC__stream_encoder_new();
		TASK_CHECK(encoder != NULL);
		FLAC__stream_encoder_set_channels(encoder, spec.channels);
		FLAC__stream_encoder_set_bits_per_sample(encoder, spec.bits_per_sample);
		FLAC__stream_encoder_set_sample_rate(encoder, spec.sample_rate);
		FLAC__stream_encoder_set_blocksize(encoder, spec.blocksize);
		FLAC__stream_encoder_set_compression_level(encoder, 0);
		FLAC__stream_encoder_set_total_samples_estimate(encoder, spec.total_samples);
		blocks[0] = cue;
		FLAC__stream_encoder_set_metadata(encoder, blocks, 1);
		init_status = FLAC__stream_encoder_init_stream(encoder, source_write_cb_, NULL, NULL, NULL, &source);
		if(init_status != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
			/* Some defects are caught by the encoder; that is fine, they can
			 * never be present in a real source.  Skip. */
			FLAC__stream_encoder_delete(encoder);
			FLAC__metadata_object_delete(cue);
			tfree(interleaved);
			buffer_clear_(&source.bytes);
			tfree(source.pcm);
			continue;
		}
		TASK_CHECK(FLAC__stream_encoder_process_interleaved(encoder, interleaved, (uint32_t)spec.total_samples));
		TASK_CHECK(FLAC__stream_encoder_finish(encoder));
		FLAC__stream_encoder_delete(encoder);
		FLAC__metadata_object_delete(cue);
		tfree(interleaved);

		memset(&harness, 0, sizeof(harness));
		harness_init_(&harness, &source);
		harness_io_(&harness, &io);
		status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
		TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
		TASK_CHECK(harness.begin_count == 0);
		TASK_CHECK(harness.num_outputs == 0);
		exercised++;

		harness_clear_(&harness);
		buffer_clear_(&source.bytes);
		tfree(source.pcm);
	}
	/* Most defects pass the encoder's own CUESHEET validation, so these
	 * really exercise the splitter's validation. */
	TASK_CHECK(exercised >= 7);
	return 0;
}

/* A CD cuesheet (is_cd=true) is not a valid split source. */
static int case_cd_cuesheet_rejected(void)
{
	SourceSpec spec;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
	FLAC__StreamMetadata *cue;
	FLAC__StreamMetadata *blocks[1];
	FLAC__StreamEncoder *encoder;
	FLAC__int32 *interleaved;
	FLAC__uint64 i;
	FLAC__CueSplitStatus status;
	uint32_t t;

	memset(&spec, 0, sizeof(spec));
	base_spec_(&spec, 44100, 2, 16, 588 * 6);
	spec.num_tracks = 2;
	spec.track_offsets[0] = 0;
	spec.track_offsets[1] = 588 * 3;
	spec.track_offsets[2] = 588 * 6;
	spec.track_numbers[0] = 1;
	spec.track_numbers[1] = 2;

	memset(&source, 0, sizeof(source));
	buffer_init_(&source.bytes);
	source.pos = 0;
	TASK_CHECK(source_render_pcm_(&spec, &source));

	cue = source_build_cuesheet_(&spec);
	TASK_CHECK(cue != NULL);
	cue->data.cue_sheet.is_cd = true;
	cue->data.cue_sheet.lead_in = 2 * 44100;
	/* Make all offsets CD-DA legal (multiples of 588). */
	for(t = 0; t < spec.num_tracks; t++) {
		FLAC__uint64 pregap = 588;
		FLAC__MetadataType unused = FLAC__METADATA_TYPE_CUESHEET; (void)unused;
		TASK_CHECK(FLAC__metadata_object_cuesheet_track_resize_indices(cue, t, 2));
		cue->data.cue_sheet.tracks[t].indices[0].number = 0;
		cue->data.cue_sheet.tracks[t].indices[0].offset = 0;
		cue->data.cue_sheet.tracks[t].indices[1].number = 1;
		cue->data.cue_sheet.tracks[t].indices[1].offset = pregap;
	}
	TASK_CHECK(FLAC__metadata_object_cuesheet_is_legal(cue, true, NULL));

	interleaved = (FLAC__int32 *)tmalloc((size_t)(spec.total_samples * spec.channels) * sizeof(FLAC__int32));
	TASK_CHECK(interleaved != NULL);
	for(i = 0; i < spec.total_samples; i++) {
		uint32_t c;
		for(c = 0; c < spec.channels; c++)
			interleaved[i * spec.channels + c] = source.pcm[i * spec.channels + c];
	}
	encoder = FLAC__stream_encoder_new();
	TASK_CHECK(encoder != NULL);
	FLAC__stream_encoder_set_channels(encoder, spec.channels);
	FLAC__stream_encoder_set_bits_per_sample(encoder, spec.bits_per_sample);
	FLAC__stream_encoder_set_sample_rate(encoder, spec.sample_rate);
	FLAC__stream_encoder_set_blocksize(encoder, 588);
	FLAC__stream_encoder_set_compression_level(encoder, 0);
	FLAC__stream_encoder_set_total_samples_estimate(encoder, spec.total_samples);
	blocks[0] = cue;
	FLAC__stream_encoder_set_metadata(encoder, blocks, 1);
	TASK_CHECK(FLAC__stream_encoder_init_stream(encoder, source_write_cb_, source_seek_cb_, source_tell_cb_, NULL, &source) == FLAC__STREAM_ENCODER_INIT_STATUS_OK);
	TASK_CHECK(FLAC__stream_encoder_process_interleaved(encoder, interleaved, (uint32_t)spec.total_samples));
	TASK_CHECK(FLAC__stream_encoder_finish(encoder));
	FLAC__stream_encoder_delete(encoder);
	FLAC__metadata_object_delete(cue);
	tfree(interleaved);

	memset(&harness, 0, sizeof(harness));
	harness_init_(&harness, &source);
	harness_io_(&harness, &io);
	status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
	TASK_CHECK(harness.begin_count == 0);

	harness_clear_(&harness);
	buffer_clear_(&source.bytes);
	tfree(source.pcm);
	return 0;
}

/* Two CUESHEET blocks are ambiguous and must be rejected. */
static int case_duplicate_cuesheet_rejected(void)
{
	SourceSpec spec;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
	FLAC__StreamMetadata *cue_a;
	FLAC__StreamMetadata *cue_b;
	FLAC__StreamMetadata *blocks[2];
	FLAC__StreamEncoder *encoder;
	FLAC__int32 *interleaved;
	FLAC__uint64 i;
	FLAC__CueSplitStatus status;

	memset(&spec, 0, sizeof(spec));
	base_spec_(&spec, 44100, 2, 16, 2000);
	spec.num_tracks = 2;
	spec.track_offsets[0] = 0;
	spec.track_offsets[1] = 900;
	spec.track_offsets[2] = 2000;
	spec.track_numbers[0] = 1;
	spec.track_numbers[1] = 2;

	memset(&source, 0, sizeof(source));
	buffer_init_(&source.bytes);
	source.pos = 0;
	TASK_CHECK(source_render_pcm_(&spec, &source));

	cue_a = source_build_cuesheet_(&spec);
	cue_b = source_build_cuesheet_(&spec);
	TASK_CHECK(cue_a != NULL && cue_b != NULL);

	interleaved = (FLAC__int32 *)tmalloc((size_t)(spec.total_samples * spec.channels) * sizeof(FLAC__int32));
	TASK_CHECK(interleaved != NULL);
	for(i = 0; i < spec.total_samples; i++) {
		uint32_t c;
		for(c = 0; c < spec.channels; c++)
			interleaved[i * spec.channels + c] = source.pcm[i * spec.channels + c];
	}
	encoder = FLAC__stream_encoder_new();
	TASK_CHECK(encoder != NULL);
	FLAC__stream_encoder_set_channels(encoder, spec.channels);
	FLAC__stream_encoder_set_bits_per_sample(encoder, spec.bits_per_sample);
	FLAC__stream_encoder_set_sample_rate(encoder, spec.sample_rate);
	FLAC__stream_encoder_set_blocksize(encoder, spec.blocksize);
	FLAC__stream_encoder_set_compression_level(encoder, 0);
	FLAC__stream_encoder_set_total_samples_estimate(encoder, spec.total_samples);
	blocks[0] = cue_a;
	blocks[1] = cue_b;
	FLAC__stream_encoder_set_metadata(encoder, blocks, 2);
	status = FLAC__stream_encoder_init_stream(encoder, source_write_cb_, source_seek_cb_, source_tell_cb_, NULL, &source) == FLAC__STREAM_ENCODER_INIT_STATUS_OK ? FLAC__CUESPLIT_OK : FLAC__CUESPLIT_INVALID_METADATA;
	if(status == FLAC__CUESPLIT_OK) {
		TASK_CHECK(FLAC__stream_encoder_process_interleaved(encoder, interleaved, (uint32_t)spec.total_samples));
		TASK_CHECK(FLAC__stream_encoder_finish(encoder));
	}
	FLAC__stream_encoder_delete(encoder);
	FLAC__metadata_object_delete(cue_a);
	FLAC__metadata_object_delete(cue_b);
	tfree(interleaved);

	if(status == FLAC__CUESPLIT_OK) {
		memset(&harness, 0, sizeof(harness));
		harness_init_(&harness, &source);
		harness_io_(&harness, &io);
		status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
		TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
		TASK_CHECK(harness.begin_count == 0);
		harness_clear_(&harness);
	}

	buffer_clear_(&source.bytes);
	tfree(source.pcm);
	return 0;
}

/* total_samples == 0 in STREAMINFO means the length is unknown. */
static int case_unknown_total_samples(void)
{
	SourceSpec spec;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
	FLAC__CueSplitStatus status;

	memset(&spec, 0, sizeof(spec));
	base_spec_(&spec, 44100, 2, 16, 2000);
	spec.num_tracks = 2;
	spec.track_offsets[0] = 0;
	spec.track_offsets[1] = 800;
	spec.track_offsets[2] = 2000;
	spec.track_numbers[0] = 1;
	spec.track_numbers[1] = 2;

	memset(&source, 0, sizeof(source));
	if(!source_encode_(&spec, &source))
		return 1;
	/* A seekable encoder always fills in total_samples; clear the 36-bit
	 * field in STREAMINFO to model a stream of unknown length. */
	{
		FLAC__byte *d = source.bytes.data;
		TASK_CHECK(source.bytes.size > 26);
		d[21] &= 0xf0u;
		d[22] = 0;
		d[23] = 0;
		d[24] = 0;
		d[25] = 0;
	}

	memset(&harness, 0, sizeof(harness));
	harness_init_(&harness, &source);
	harness_io_(&harness, &io);
	status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
	TASK_CHECK(harness.begin_count == 0);
	TASK_CHECK(harness.num_outputs == 0);

	harness_clear_(&harness);
	buffer_clear_(&source.bytes);
	tfree(source.pcm);
	return 0;
}

/* Unsupported source formats must be rejected as invalid metadata. */
static int case_unsupported_formats(void)
{
	static const uint32_t rates[] = { 32000, 96000 };
	static const uint32_t bps[] = { 8, 32 };
	uint32_t i, j;

	for(i = 0; i < 2; i++) {
		for(j = 0; j < 2; j++) {
			SourceSpec spec;
			Source source;
			SplitHarness harness;
			FLAC__CueSplitIO io;
			FLAC__CueSplitStatus status;

			memset(&spec, 0, sizeof(spec));
			base_spec_(&spec, rates[i], 2, bps[j], 2000);
			spec.num_tracks = 2;
			spec.track_offsets[0] = 0;
			spec.track_offsets[1] = 800;
			spec.track_offsets[2] = 2000;
			spec.track_numbers[0] = 1;
			spec.track_numbers[1] = 2;

			if(!source_encode_(&spec, &source))
				continue; /* format not encodable by this build */

			memset(&harness, 0, sizeof(harness));
			harness_init_(&harness, &source);
			harness_io_(&harness, &io);
			status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
			TASK_CHECK(status == FLAC__CUESPLIT_INVALID_METADATA);
			TASK_CHECK(harness.begin_count == 0);

			harness_clear_(&harness);
			buffer_clear_(&source.bytes);
			tfree(source.pcm);
		}
	}
	return 0;
}

/* === PART 8 MARKER === */

/***********************************************************************
 *
 * streaming group
 *
 ***********************************************************************/

/* Strictly forward, one-byte reads: every source byte is delivered once and
 * the event log shows outputs opened and closed strictly in sequence. */
static int case_forward_only_one_byte(void)
{
	Fixture f;
	RefSegment reference[MAX_SEGMENTS];
	uint32_t expected;
	uint32_t i;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 2000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 700;
	f.spec.track_offsets[2] = 1300;
	f.spec.track_offsets[3] = 2000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = 50 * (t + 1);
		}
	}
	TASK_CHECK(fixture_prepare_(&f));
	/* The harness only ever advances its cursor: there is no seek hook at
	 * all in FLAC__CueSplitIO, and one-byte reads make re-reading obvious. */
	f.harness.read_chunk = 1;

	expected = reference_plan_(&f.spec, FLAC__CUESPLIT_PREGAP_PREVIOUS, reference);
	TASK_CHECK(FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_PREVIOUS) == FLAC__CUESPLIT_OK);

	/* Every byte was read exactly once, and only one final EOF probe. */
	TASK_CHECK(f.harness.bytes_read == f.source.bytes.size);
	TASK_CHECK(f.harness.read_calls == f.source.bytes.size + 1);
	TASK_CHECK(f.harness.num_outputs == expected);
	TASK_CHECK(f.harness.begin_count == f.harness.end_count);
	TASK_CHECK(f.harness.max_active_outputs == 1);

	/* Event log: track 0 then 1..N, each begin immediately followed by an end
	 * before the next begin. */
	{
		char expected_log[512];
		size_t used = 0;
		for(i = 0; i < expected; i++) {
			char b[24], e[24];
			snprintf(b, sizeof(b), "B%u;", reference[i].track);
			snprintf(e, sizeof(e), "E+%u;", reference[i].track);
			if(used + strlen(b) + strlen(e) < sizeof(expected_log)) {
				memcpy(expected_log + used, b, strlen(b)); used += strlen(b);
				memcpy(expected_log + used, e, strlen(e)); used += strlen(e);
			}
		}
		expected_log[used] = '\0';
		TASK_CHECK(strcmp(f.harness.events, expected_log) == 0);
	}

	for(i = 0; i < expected; i++)
		TASK_CHECK(verify_output_(&f.spec, &f.source, &reference[i], &f.harness.outputs[i], 1));

	fixture_clear_(&f);
	return 0;
}

/* A read callback failure must surface as IO_ERROR and close the active
 * output with complete=false, without starting anything new. */
static int case_read_callback_failure(void)
{
	Fixture f;
	FLAC__CueSplitStatus status;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 3000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 800;
	f.spec.track_offsets[2] = 1600;
	f.spec.track_offsets[3] = 3000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++)
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
	}
	TASK_CHECK(fixture_prepare_(&f));
	/* Fail well into the audio, after the metadata and at least one output. */
	f.harness.read_chunk = 1;
	f.harness.fail_read_call = (uint32_t)(f.source.bytes.size / 2);

	status = FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_IO_ERROR);
	TASK_CHECK(f.harness.begin_count == f.harness.end_count);
	TASK_CHECK(f.harness.bad_end_count == 0);
	TASK_CHECK(f.harness.num_outputs >= 1);
	{
		OutputRecord *last = &f.harness.outputs[f.harness.num_outputs - 1];
		TASK_CHECK(last->ended && !last->complete);
	}
	TASK_CHECK(f.harness.active_outputs == 0);
	/* No further output was opened after the failure. */
	TASK_CHECK(f.harness.begin_count == f.harness.num_outputs);
	{
		/* No begin may follow the failure marker. */
		const char *marker = strstr(f.harness.events, "R!");
		TASK_CHECK(marker != NULL);
		TASK_CHECK(marker != NULL && strchr(marker, 'B') == NULL);
	}

	fixture_clear_(&f);
	return 0;
}

/* A begin callback failure is an IO_ERROR with no matching end. */
static int case_begin_callback_failure(void)
{
	Fixture f;
	FLAC__CueSplitStatus status;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 3000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 900;
	f.spec.track_offsets[2] = 1800;
	f.spec.track_offsets[3] = 3000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++)
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
	}
	TASK_CHECK(fixture_prepare_(&f));
	/* Fail the second begin. */
	f.harness.fail_begin_index = 2;

	status = FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_IO_ERROR);
	/* The first output completed; the failed begin has no end. */
	TASK_CHECK(f.harness.begin_count == 2);
	TASK_CHECK(f.harness.end_count == 1);
	TASK_CHECK(f.harness.num_outputs == 1);
	TASK_CHECK(f.harness.outputs[0].ended && f.harness.outputs[0].complete);
	TASK_CHECK(f.harness.bad_end_count == 0);
	TASK_CHECK(f.harness.active_outputs == 0);
	/* The failed begin must be the last begin event. */
	{
		const char *failed = strstr(f.harness.events, "B2;");
		TASK_CHECK(failed != NULL);
		TASK_CHECK(failed != NULL && strchr(failed + 3, 'B') == NULL);
	}

	fixture_clear_(&f);
	return 0;
}

/* A write callback failure is an IO_ERROR; the open output ends incomplete. */
static int case_write_callback_failure(void)
{
	Fixture f;
	FLAC__CueSplitStatus status;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 48000, 1, 16, 3000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 900;
	f.spec.track_offsets[2] = 1700;
	f.spec.track_offsets[3] = 3000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++)
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
	}
	TASK_CHECK(fixture_prepare_(&f));
	/* Fail during audio: metadata writes (STREAMINFO, VORBIS_COMMENT,
	 * CUESHEET) happen first. */
	f.harness.fail_write_call = 12;

	status = FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_IO_ERROR);
	TASK_CHECK(f.harness.begin_count == f.harness.end_count);
	TASK_CHECK(f.harness.bad_end_count == 0);
	TASK_CHECK(f.harness.num_outputs >= 1);
	if(f.harness.num_outputs > 0) {
		OutputRecord *last = &f.harness.outputs[f.harness.num_outputs - 1];
		TASK_CHECK(last->ended && !last->complete);
	}
	TASK_CHECK(f.harness.active_outputs == 0);
	/* No output must have been begun after the failure. */
	TASK_CHECK(f.harness.begin_count == f.harness.num_outputs);
	{
		/* No begin may follow the failure marker. */
		const char *marker = strstr(f.harness.events, "W!");
		TASK_CHECK(marker != NULL);
		TASK_CHECK(marker != NULL && strchr(marker, 'B') == NULL);
	}

	fixture_clear_(&f);
	return 0;
}

static int encode_with_broken_md5_(SourceSpec *spec, Source *source)
{
	/* Build the source normally, then flip one byte of STREAMINFO's MD5.  The
	 * decoded audio is unaffected, so per-output PCM can still be verified. */
	static const size_t md5_offset = 4 /* fLaC */ + 4 /* block header */ + 18 /* MD5 in STREAMINFO */;
	FLAC__byte before;
	if(!source_encode_(spec, source))
		return 0;
	if(source->bytes.size <= md5_offset + 15)
		return 0;
	before = source->bytes.data[md5_offset + 15];
	source->bytes.data[md5_offset + 15] = (FLAC__byte)(before ^ 0xa5);
	return 1;
}

/* A source with a wrong, non-zero MD5: all outputs complete normally, then
 * the late check reports SOURCE_MD5_MISMATCH. */
static int case_source_md5_mismatch(void)
{
	Fixture f;
	RefSegment reference[MAX_SEGMENTS];
	uint32_t expected, i;
	FLAC__CueSplitStatus status;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 3600);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 1100;
	f.spec.track_offsets[2] = 2200;
	f.spec.track_offsets[3] = 3600;
	{
		uint32_t t;
		for(t = 0; t < 3; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = 30 * (t + 1);
		}
	}

	memset(&f.harness, 0, sizeof(f.harness));
	if(!encode_with_broken_md5_(&f.spec, &f.source))
		return 1;
	harness_init_(&f.harness, &f.source);
	harness_io_(&f.harness, &f.io);

	expected = reference_plan_(&f.spec, FLAC__CUESPLIT_PREGAP_PREVIOUS, reference);
	status = FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_PREVIOUS);
	TASK_CHECK(status == FLAC__CUESPLIT_SOURCE_MD5_MISMATCH);

	/* All outputs were completed and are individually valid. */
	TASK_CHECK(f.harness.num_outputs == expected);
	TASK_CHECK(f.harness.begin_count == f.harness.end_count);
	for(i = 0; i < f.harness.num_outputs; i++) {
		TASK_CHECK(f.harness.outputs[i].ended);
		TASK_CHECK(f.harness.outputs[i].complete);
		TASK_CHECK(verify_output_(&f.spec, &f.source, &reference[i], &f.harness.outputs[i], 1));
	}

	fixture_clear_(&f);
	return 0;
}

/* A corrupt audio frame must produce DECODE_ERROR; the active output ends
 * incomplete and nothing is started afterwards. */
static int case_decode_error(void)
{
	Fixture f;
	FLAC__CueSplitStatus status;
	size_t md5_offset = 4 + 4 + 18;
	size_t body_start;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 44100, 2, 16, 6000);
	f.spec.num_tracks = 3;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 2000;
	f.spec.track_offsets[2] = 4000;
	f.spec.track_offsets[3] = 6000;
	{
		uint32_t t;
		for(t = 0; t < 3; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = 100 * (t + 1);
		}
	}

	memset(&f.harness, 0, sizeof(f.harness));
	if(!source_encode_(&f.spec, &f.source))
		return 1;
	/* Keep the MD5 consistent with the audio so the failure is a decode
	 * error, not an MD5 mismatch: zero it out, then damage the frame body. */
	{
		size_t i;
		for(i = 0; i < 16; i++)
			f.source.bytes.data[md5_offset + i] = 0;
	}
	/* Find a byte well past the metadata and corrupt it.  The source uses a
	 * real seekable STREAMINFO, so metadata (STREAMINFO + VORBIS_COMMENT +
	 * CUESHEET) precedes the audio. */
	body_start = (f.source.bytes.size / 4) * 3;
	if(body_start + 4 >= f.source.bytes.size)
		return 1;
	/* Damage a run of bytes to make frame CRC checks fail. */
	{
		size_t i;
		for(i = 0; i < 8; i++)
			f.source.bytes.data[body_start + i] ^= 0xff;
	}

	harness_init_(&f.harness, &f.source);
	harness_io_(&f.harness, &f.io);
	status = FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_PREVIOUS);
	TASK_CHECK(status == FLAC__CUESPLIT_DECODE_ERROR);
	TASK_CHECK(f.harness.begin_count == f.harness.end_count);
	TASK_CHECK(f.harness.bad_end_count == 0);
	TASK_CHECK(f.harness.active_outputs == 0);
	TASK_CHECK(f.harness.num_outputs >= 1);
	if(f.harness.num_outputs > 0) {
		OutputRecord *last = &f.harness.outputs[f.harness.num_outputs - 1];
		TASK_CHECK(last->ended && !last->complete);
	}

	fixture_clear_(&f);
	return 0;
}

/* The final interval may end on the lead-out; verify the last output's
 * STREAMINFO covers exactly the remaining samples with no sample dropped or
 * duplicated at the cut. */
static int case_exact_cover_no_gap(void)
{
	Fixture f;
	RefSegment reference[MAX_SEGMENTS];
	uint32_t expected, i;
	FLAC__uint64 total = 0;

	memset(&f, 0, sizeof(f));
	base_spec_(&f.spec, 48000, 2, 16, 1237);
	f.spec.blocksize = 100;
	f.spec.num_tracks = 4;
	f.spec.track_offsets[0] = 0;
	f.spec.track_offsets[1] = 101;
	f.spec.track_offsets[2] = 500;
	f.spec.track_offsets[3] = 1000;
	f.spec.track_offsets[4] = 1237;
	{
		uint32_t t;
		for(t = 0; t < 4; t++) {
			f.spec.track_numbers[t] = (FLAC__uint8)(t + 1);
			f.spec.pregap[t] = 7 * (t + 1);
		}
	}

	TASK_CHECK(fixture_prepare_(&f));
	expected = reference_plan_(&f.spec, FLAC__CUESPLIT_PREGAP_PREVIOUS, reference);
	TASK_CHECK(FLAC__stream_cuesplit(&f.io, FLAC__CUESPLIT_PREGAP_PREVIOUS) == FLAC__CUESPLIT_OK);
	TASK_CHECK(f.harness.num_outputs == expected);
	for(i = 0; i < expected; i++) {
		TASK_CHECK(verify_output_(&f.spec, &f.source, &reference[i], &f.harness.outputs[i], 1));
		total += reference[i].end - reference[i].start;
	}
	/* Union of the disjoint outputs must be the whole source. */
	TASK_CHECK(total == f.spec.total_samples);
	for(i = 1; i < expected; i++)
		TASK_CHECK(reference[i].start == reference[i-1].end);

	fixture_clear_(&f);
	return 0;
}

/* A source with a zero MD5 splits normally with no mismatch reported. */
static int case_zero_source_md5_accepted(void)
{
	SourceSpec spec;
	Source source;
	SplitHarness harness;
	FLAC__CueSplitIO io;
	FLAC__CueSplitStatus status;
	static const size_t md5_offset = 4 + 4 + 18;
	uint32_t i;

	memset(&spec, 0, sizeof(spec));
	base_spec_(&spec, 44100, 2, 16, 2000);
	spec.num_tracks = 2;
	spec.track_offsets[0] = 0;
	spec.track_offsets[1] = 900;
	spec.track_offsets[2] = 2000;
	spec.track_numbers[0] = 1;
	spec.track_numbers[1] = 2;

	if(!source_encode_(&spec, &source))
		return 1;
	/* Zero the MD5 in STREAMINFO. */
	for(i = 0; i < 16; i++)
		source.bytes.data[md5_offset + i] = 0;

	memset(&harness, 0, sizeof(harness));
	harness_init_(&harness, &source);
	harness_io_(&harness, &io);
	status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
	TASK_CHECK(status == FLAC__CUESPLIT_OK);
	TASK_CHECK(harness.num_outputs == 2);

	harness_clear_(&harness);
	buffer_clear_(&source.bytes);
	tfree(source.pcm);
	return 0;
}

/* The working set must not grow with track length: a 10x longer source must
 * not need materially more memory during the split. */
static int case_workspace_independent_of_length(void)
{
	static const FLAC__uint64 lengths[2] = { 4000, 40000 };
	size_t peaks[2];
	uint32_t k;

	for(k = 0; k < 2; k++) {
		SourceSpec spec;
		Source source;
		SplitHarness harness;
		FLAC__CueSplitIO io;
		FLAC__CueSplitStatus status;

		memset(&spec, 0, sizeof(spec));
		base_spec_(&spec, 44100, 2, 16, lengths[k]);
		spec.num_tracks = 2;
		spec.track_offsets[0] = 0;
		spec.track_offsets[1] = lengths[k] / 2;
		spec.track_offsets[2] = lengths[k];
		spec.track_numbers[0] = 1;
		spec.track_numbers[1] = 2;

		if(!source_encode_(&spec, &source))
			return 1;
		memset(&harness, 0, sizeof(harness));
		harness_init_(&harness, &source);
		harness_io_(&harness, &io);
		harness.read_chunk = 4096;

		alloc_start_();
		status = FLAC__stream_cuesplit(&io, FLAC__CUESPLIT_PREGAP_NEXT);
		peaks[k] = alloc_stop_();
		TASK_CHECK(status == FLAC__CUESPLIT_OK);
		TASK_CHECK(harness.num_outputs == 2);

		harness_clear_(&harness);
		buffer_clear_(&source.bytes);
		tfree(source.pcm);
	}

#if defined(__APPLE__)
	/* The interposition must actually observe libFLAC's allocations. */
	TASK_CHECK(peaks[0] > 0);
	/* Allow a small constant slack (allocator bookkeeping) but no growth
	 * proportional to the 10x length increase. */
	TASK_CHECK(peaks[1] <= peaks[0] + (peaks[0] / 2) + 65536);
#endif
	return 0;
}

/***********************************************************************
 *
 * Registration
 *
 ***********************************************************************/

const struct task_case task_cases[] = {
	{ "routing", "pregap_policies", case_pregap_policies },
	{ "routing", "hidden_first_track_audio", case_hidden_first_track_audio },
	{ "routing", "no_pregap", case_no_pregap },
	{ "routing", "frame_spans_many_cuts", case_frame_spans_many_cuts },
	{ "routing", "short_tail_frame", case_short_tail_frame },
	{ "routing", "mono24_and_stereo16", case_mono24_and_stereo16 },
	{ "routing", "multiple_indices", case_multiple_indices },
	{ "routing", "extra_metadata_not_inherited", case_extra_metadata_not_inherited },

	{ "metadata", "missing_cuesheet", case_missing_cuesheet },
	{ "metadata", "bad_index_layouts", case_bad_index_layouts },
	{ "metadata", "cd_cuesheet_rejected", case_cd_cuesheet_rejected },
	{ "metadata", "duplicate_cuesheet_rejected", case_duplicate_cuesheet_rejected },
	{ "metadata", "unknown_total_samples", case_unknown_total_samples },
	{ "metadata", "unsupported_formats", case_unsupported_formats },

	{ "streaming", "forward_only_one_byte", case_forward_only_one_byte },
	{ "streaming", "read_callback_failure", case_read_callback_failure },
	{ "streaming", "begin_callback_failure", case_begin_callback_failure },
	{ "streaming", "write_callback_failure", case_write_callback_failure },
	{ "streaming", "decode_error", case_decode_error },
	{ "streaming", "source_md5_mismatch", case_source_md5_mismatch },
	{ "streaming", "exact_cover_no_gap", case_exact_cover_no_gap },
	{ "streaming", "zero_source_md5_accepted", case_zero_source_md5_accepted },
	{ "streaming", "workspace_independent_of_length", case_workspace_independent_of_length }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
