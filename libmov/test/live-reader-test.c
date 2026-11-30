/*
 * live-reader-test.c - regression tests for mov-live-reader
 *
 * Groups: reorder, watermarks, atomic, lifetime.
 * Fragments are hand-built where protocol behaviour is the point (small
 * boxes, off-nominal fields); the production fmp4 writer supplies the
 * initialization segment and a real dual-track round trip.
 */
#include "task_support/check.h"
#include "mov-live-reader.h"
#include "mov-format.h"
#include "fmp4-writer.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- a tiny byte buffer ------------------------------------------------- */

struct buf
{
	uint8_t* p;
	size_t n;
	size_t cap;
};

static void buf_free(struct buf* b)
{
	free(b->p);
	memset(b, 0, sizeof(*b));
}

static void buf_reserve(struct buf* b, size_t extra)
{
	if (b->n + extra > b->cap)
	{
		size_t cap = b->cap ? b->cap : 256;
		while (cap < b->n + extra)
			cap *= 2;
		b->p = (uint8_t*)realloc(b->p, cap);
		if (NULL == b->p)
			abort();
		b->cap = cap;
	}
}

static void put8(struct buf* b, uint8_t v)
{
	buf_reserve(b, 1);
	b->p[b->n++] = v;
}

static void put32(struct buf* b, uint32_t v)
{
	put8(b, (uint8_t)(v >> 24));
	put8(b, (uint8_t)(v >> 16));
	put8(b, (uint8_t)(v >> 8));
	put8(b, (uint8_t)v);
}

static void put64(struct buf* b, uint64_t v)
{
	put32(b, (uint32_t)(v >> 32));
	put32(b, (uint32_t)v);
}

static void put(struct buf* b, const void* p, size_t n)
{
	buf_reserve(b, n);
	memcpy(b->p + b->n, p, n);
	b->n += n;
}

static size_t box_begin(struct buf* b, const char* type)
{
	size_t at = b->n;
	put32(b, 0);
	put(b, type, 4);
	return at;
}

static void box_end(struct buf* b, size_t at)
{
	uint32_t size = (uint32_t)(b->n - at);
	b->p[at + 0] = (uint8_t)(size >> 24);
	b->p[at + 1] = (uint8_t)(size >> 16);
	b->p[at + 2] = (uint8_t)(size >> 8);
	b->p[at + 3] = (uint8_t)size;
}

static void fresh(struct buf* b)
{
	buf_free(b);
	memset(b, 0, sizeof(*b));
}

/* ---- production writer (init segment + round trip) ---------------------- */

struct membuf
{
	uint8_t* data;
	size_t bytes, pos, cap;
};

static int mrd(void* o, void* d, uint64_t n)
{
	struct membuf* b = (struct membuf*)o;
	if (n > b->bytes - b->pos)
		return -1;
	memcpy(d, b->data + b->pos, (size_t)n);
	b->pos += (size_t)n;
	return 0;
}

static int mwr(void* o, const void* d, uint64_t n)
{
	struct membuf* b = (struct membuf*)o;
	if (n > SIZE_MAX - b->pos)
		return -1;
	if (b->pos + (size_t)n > b->cap)
	{
		size_t cap = b->pos + (size_t)n + 4096;
		uint8_t* p = (uint8_t*)realloc(b->data, cap);
		if (NULL == p)
			return -1;
		b->data = p;
		b->cap = cap;
	}
	memcpy(b->data + b->pos, d, (size_t)n);
	b->pos += (size_t)n;
	if (b->pos > b->bytes)
		b->bytes = b->pos;
	return 0;
}

static int msk(void* o, int64_t off)
{
	struct membuf* b = (struct membuf*)o;
	if (off < 0)
		off += (int64_t)b->bytes;
	if (off < 0 || (uint64_t)off > b->bytes)
		return -1;
	b->pos = (size_t)off;
	return 0;
}

static int64_t mtl(void* o)
{
	return (int64_t)((struct membuf*)o)->pos;
}

static const struct mov_buffer_t s_io = { mrd, mwr, msk, mtl };

static void mfree(struct membuf* b)
{
	free(b->data);
	memset(b, 0, sizeof(*b));
}

static fmp4_writer_t* writer_setup(struct membuf* b)
{
	static const uint8_t avcc[] = {
		1, 0x42, 0xc0, 0x0a, 0xff, 0xe1, 0, 21, 0x67, 0x42, 0xc0, 0x0a, 0xda, 0x7b,
		1, 0x10, 0, 0, 3, 0, 0x10, 0, 0, 3, 3, 0xc0, 0xf1, 0x22, 0x6a,
		1, 0, 4, 0x68, 0xce, 0x0f, 0xc8
	};
	static const uint8_t asc[] = { 0x11, 0x90 };
	fmp4_writer_t* w = fmp4_writer_create(&s_io, b, MOV_FLAG_SEGMENT);
	if (NULL == w)
		return NULL;
	if (fmp4_writer_add_video(w, MOV_OBJECT_H264, 16, 16, avcc, sizeof(avcc)) < 0
		|| fmp4_writer_add_audio(w, MOV_OBJECT_AAC, 2, 16, 48000, asc, sizeof(asc)) < 0)
	{
		fmp4_writer_destroy(w);
		return NULL;
	}
	return w;
}

/* Build the init segment with the production writer. */
static int build_init(struct buf* init)
{
	struct membuf b = { 0 };
	fmp4_writer_t* w = writer_setup(&b);
	if (NULL == w)
		return -1;
	if (0 != fmp4_writer_init_segment(w))
	{
		fmp4_writer_destroy(w);
		mfree(&b);
		return -1;
	}
	fmp4_writer_destroy(w);
	put(init, b.data, b.bytes);
	mfree(&b);
	return 0;
}

/* One real dual-track fragment from the production writer: two video samples
   (8 bytes, ending in vmark, vmark+1) and two audio samples (4 bytes ending in
   amark, amark+1).  Two samples per track give the writer a positive default
   duration to inherit. */
static int build_writer_fragment(struct buf* frag, int64_t pts_ms, int64_t dts_ms, uint8_t vmark, uint8_t amark)
{
	struct membuf b = { 0 };
	fmp4_writer_t* w = writer_setup(&b);
	uint8_t vp[2][8] = {
		{ 0, 0, 0, 4, 0x65, 0x88, 0x84, 0 },
		{ 0, 0, 0, 4, 0x65, 0x88, 0x84, 0 },
	};
	uint8_t ap[2][4] = {
		{ 0x31, 0x42, 0x53, 0 },
		{ 0x31, 0x42, 0x53, 0 },
	};
	size_t start;
	if (NULL == w)
		return -1;
	vp[0][7] = vmark;
	vp[1][7] = (uint8_t)(vmark + 1);
	ap[0][3] = amark;
	ap[1][3] = (uint8_t)(amark + 1);
	/* non-key frames never force an early fragment flush */
	if (0 != fmp4_writer_write(w, 0, vp[0], sizeof(vp[0]), pts_ms, dts_ms, 0)
		|| 0 != fmp4_writer_write(w, 1, ap[0], sizeof(ap[0]), pts_ms, dts_ms, 0)
		|| 0 != fmp4_writer_write(w, 0, vp[1], sizeof(vp[1]), pts_ms + 40, dts_ms + 40, 0)
		|| 0 != fmp4_writer_write(w, 1, ap[1], sizeof(ap[1]), pts_ms + 20, dts_ms + 20, 0)
		|| 0 != fmp4_writer_save_segment(w))
	{
		fmp4_writer_destroy(w);
		mfree(&b);
		return -1;
	}
	fmp4_writer_destroy(w);
	start = b.bytes;
	{
		size_t i;
		for (i = 0; i + 8 <= b.bytes; i++)
		{
			if (0 == memcmp(b.data + i + 4, "moof", 4))
			{
				start = i;
				break;
			}
		}
	}
	if (start >= b.bytes)
	{
		mfree(&b);
		return -1;
	}
	put(frag, b.data + start, b.bytes - start);
	mfree(&b);
	return 0;
}

/* Change the audio mdhd timescale (the audio track is the second mdhd). */
static int init_set_audio_timescale(struct buf* init, uint32_t timescale)
{
	size_t i;
	unsigned seen = 0;
	for (i = 4; i + 28 <= init->n; i++)
	{
		if (0 == memcmp(init->p + i, "mdhd", 4))
		{
			seen++;
			if (2 == seen)
			{
				size_t at = i + ((init->p[i + 4] == 1) ? 24 : 16);
				if (at + 4 > init->n)
					return -1;
				init->p[at + 0] = (uint8_t)(timescale >> 24);
				init->p[at + 1] = (uint8_t)(timescale >> 16);
				init->p[at + 2] = (uint8_t)(timescale >> 8);
				init->p[at + 3] = (uint8_t)timescale;
				return 0;
			}
		}
	}
	return -1;
}

/* ---- hand-built moof+mdat ----------------------------------------------- */

struct fsample
{
	uint32_t duration;
	uint32_t size;   /* video 8-byte, audio 4-byte convention is not required */
	uint32_t flags;  /* used when want_flags */
	int32_t cto;     /* used when want_cto */
	uint8_t marker;  /* every payload byte is this value */
};

struct ftrack
{
	uint32_t track;
	uint64_t tfdt;
	uint32_t count;
	const struct fsample* samples;
};

/* Emit exactly one moof + mdat.  Every trun carries an explicit data_offset,
   plus duration and size.  Optional sample flags / composition offsets apply
   to all sample-bearing runs. */
static void build_frag(struct buf* out, const struct ftrack* tracks, size_t ntracks,
	int tfdt_v1, int want_flags, int want_cto, int cto_v1,
	int offset_v1)
{
	struct buf b = { 0 };
	struct buf data = { 0 };
	size_t* off_at = (size_t*)calloc(ntracks ? ntracks : 1, sizeof(size_t));
	size_t moof, mdat;
	size_t t, i;

	if (NULL == off_at)
		abort();

	moof = box_begin(&b, "moof");
	{
		size_t mfhd = box_begin(&b, "mfhd");
		put32(&b, 0);
		put32(&b, 1);
		box_end(&b, mfhd);
	}
	for (t = 0; t < ntracks; t++)
	{
		size_t traf = box_begin(&b, "traf");
		size_t tfhd = box_begin(&b, "tfhd");
		put32(&b, 0x020000 /* default-base-is-moof */);
		put32(&b, tracks[t].track);
		box_end(&b, tfhd);
		{
			size_t tfdt = box_begin(&b, "tfdt");
			put8(&b, tfdt_v1 ? 1 : 0);
			put8(&b, 0); put8(&b, 0); put8(&b, 0);
			if (tfdt_v1)
				put64(&b, tracks[t].tfdt);
			else
				put32(&b, (uint32_t)tracks[t].tfdt);
			box_end(&b, tfdt);
		}
		{
			uint32_t flags = 0x0001 /* data offset */ | 0x0200 | 0x0100;
			size_t trun;
			if (want_flags)
				flags |= 0x0400;
			if (want_cto)
				flags |= 0x0800;
			trun = box_begin(&b, "trun");
			put8(&b, (want_cto && cto_v1) ? 1 : 0);
			put8(&b, (uint8_t)(flags >> 16));
			put8(&b, (uint8_t)(flags >> 8));
			put8(&b, (uint8_t)flags);
			put32(&b, tracks[t].count);
			off_at[t] = b.n;
			put32(&b, 0); /* patched below */
			for (i = 0; i < tracks[t].count; i++)
			{
				put32(&b, tracks[t].samples[i].duration);
				put32(&b, tracks[t].samples[i].size);
				if (want_flags)
					put32(&b, tracks[t].samples[i].flags);
				if (want_cto)
					put32(&b, (uint32_t)tracks[t].samples[i].cto);
			}
			box_end(&b, trun);
		}
		box_end(&b, traf);
	}
	box_end(&b, moof);

	/* payload, one contiguous block per track in track order */
	for (t = 0; t < ntracks; t++)
	{
		for (i = 0; i < tracks[t].count; i++)
		{
			uint32_t j;
			for (j = 0; j < tracks[t].samples[i].size; j++)
				put8(&data, tracks[t].samples[i].marker);
		}
	}
	mdat = box_begin(&b, "mdat");
	put(&b, data.p, data.n);
	box_end(&b, mdat);
	{
		size_t payload = mdat + 8;
		size_t offset = payload;
		size_t payload_end = payload + data.n;
		for (t = 0; t < ntracks; t++)
		{
			uint32_t off = (uint32_t)offset;
			b.p[off_at[t] + 0] = (uint8_t)(off >> 24);
			b.p[off_at[t] + 1] = (uint8_t)(off >> 16);
			b.p[off_at[t] + 2] = (uint8_t)(off >> 8);
			b.p[off_at[t] + 3] = (uint8_t)off;
			for (i = 0; i < tracks[t].count; i++)
				offset += tracks[t].samples[i].size;
		}
		if (offset != payload_end)
			abort();
	}
	put(out, b.p, b.n);
	free(off_at);
	buf_free(&b);
	buf_free(&data);
	(void)offset_v1;
}

/* convenience: a single-track fragment with uniform samples */
static void build_simple(struct buf* out, uint32_t track, uint64_t tfdt,
	uint32_t count, uint32_t duration, uint32_t size, uint8_t base)
{
	struct fsample samples[16];
	struct ftrack t;
	uint32_t i;
	if (count > 16)
		abort();
	for (i = 0; i < count; i++)
	{
		samples[i].duration = duration;
		samples[i].size = size;
		samples[i].flags = MOV_AV_FLAG_KEYFREAME;
		samples[i].cto = 0;
		samples[i].marker = (uint8_t)(base + i);
	}
	t.track = track;
	t.tfdt = tfdt;
	t.count = count;
	t.samples = samples;
	build_frag(out, &t, 1, 1, 0, 0, 0, 0);
}

/* ---- observed sample log ------------------------------------------------ */

#define MAX_LOG 256

struct observed
{
	struct
	{
		uint32_t track;
		uint32_t timescale;
		uint64_t dts;
		int64_t pts;
		uint32_t duration;
		int flags;
		uint8_t marker;
		size_t bytes;
	} log[MAX_LOG];
	size_t count;
	int reject_at; /* 1-based pull-callback count to reject, 0 = never */
};

static int on_sample(void* opaque, const mov_live_sample_t* s)
{
	struct observed* o = (struct observed*)opaque;
	if (o->count < MAX_LOG)
	{
		o->log[o->count].track = s->track;
		o->log[o->count].timescale = s->timescale;
		o->log[o->count].dts = s->dts;
		o->log[o->count].pts = s->pts;
		o->log[o->count].duration = s->duration;
		o->log[o->count].flags = s->flags;
		o->log[o->count].bytes = s->bytes;
		o->log[o->count].marker = s->bytes ? ((const uint8_t*)s->data)[s->bytes - 1] : 0;
	}
	o->count++;
	if (o->reject_at > 0 && (int)o->count == o->reject_at)
		return -42;
	return 0;
}

static int pull_all(mov_live_reader_t* r, struct observed* o)
{
	int delivered = 0;
	int rc;
	for (;;)
	{
		rc = mov_live_reader_pull(r, on_sample, o);
		if (rc < 0)
			return rc;
		if (0 == rc)
			return delivered ? 1 : 0;
		delivered = 1;
	}
}

static void watermark(mov_live_reader_t* r, uint32_t track, uint64_t dts)
{
	mov_live_watermark_t m;
	int rc;
	m.track = track;
	m.dts = dts;
	rc = mov_live_reader_advance(r, &m, 1);
	if (0 != rc)
		abort();
}

/* ======================= reorder group ================================== */

static int case_fragment2_before_fragment1(void)
{
	struct buf init = { 0 }, f1 = { 0 }, f2 = { 0 };
	mov_live_reader_t* r;
	struct observed o;
	struct fsample v1[2], a1[2], v2[2], a2[2];
	struct ftrack t1[2], t2[2];

	TASK_CHECK(0 == build_init(&init));
	v1[0] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 1 };
	v1[1] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 2 };
	a1[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 1 };
	a1[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 2 };
	t1[0] = (struct ftrack){ 1, 0, 2, v1 };
	t1[1] = (struct ftrack){ 2, 0, 2, a1 };
	build_frag(&f1, t1, 2, 1, 0, 0, 0, 0);

	v2[0] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 3 };
	v2[1] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 4 };
	a2[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 3 };
	a2[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 4 };
	t2[0] = (struct ftrack){ 1, 80, 2, v2 };
	t2[1] = (struct ftrack){ 2, 960, 2, a2 };
	build_frag(&f2, t2, 2, 1, 0, 0, 0, 0);

	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, f2.p, f2.n));
	TASK_CHECK(0 == mov_live_reader_push(r, f1.p, f1.n));

	/* all native timescales are 1000 here; publish 80 for video and 960 for
	   audio, so only the first fragment of each track is releasable */
	/* publish a common high watermark: every queued sample is now strictly
	   earlier than all track watermarks and must come out in global order */
	watermark(r, 1, 100000);
	watermark(r, 2, 100000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(8 == o.count);
	/* global dts order (all timescale 1000): v0 a0 v40 v80 v120 a480 a960 a1440 */
	TASK_CHECK(1 == o.log[0].track && 0 == o.log[0].dts && 1 == o.log[0].marker);
	TASK_CHECK(2 == o.log[1].track && 0 == o.log[1].dts && 1 == o.log[1].marker);
	TASK_CHECK(1 == o.log[2].track && 40 == o.log[2].dts && 2 == o.log[2].marker);
	TASK_CHECK(1 == o.log[3].track && 80 == o.log[3].dts && 3 == o.log[3].marker);
	TASK_CHECK(1 == o.log[4].track && 120 == o.log[4].dts && 4 == o.log[4].marker);
	TASK_CHECK(2 == o.log[5].track && 480 == o.log[5].dts && 2 == o.log[5].marker);
	TASK_CHECK(2 == o.log[6].track && 960 == o.log[6].dts && 3 == o.log[6].marker);
	TASK_CHECK(2 == o.log[7].track && 1440 == o.log[7].dts && 4 == o.log[7].marker);
	TASK_CHECK(1000 == o.log[0].timescale && 6 == o.log[1].bytes);
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&f1); buf_free(&f2);
	return 0;
}

static int case_cross_fragment_missing_track(void)
{
	struct buf init = { 0 }, fv = { 0 }, fa = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&fv, 1, 0, 2, 40, 8, 1);
	build_simple(&fa, 2, 0, 2, 480, 6, 1);

	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, fa.p, fa.n)); /* audio arrives first */
	TASK_CHECK(0 == mov_live_reader_push(r, fv.p, fv.n));
	/* a sample is released only once strictly earlier than every track's
	   watermark, so publish common high values */
	watermark(r, 1, 1000);
	watermark(r, 2, 960);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(4 == o.count);
	/* timescale 1000 both: v0 a0 v40 a480 */
	TASK_CHECK(1 == o.log[0].track && 0 == o.log[0].dts);
	TASK_CHECK(2 == o.log[1].track && 0 == o.log[1].dts);
	TASK_CHECK(1 == o.log[2].track && 40 == o.log[2].dts);
	TASK_CHECK(2 == o.log[3].track && 480 == o.log[3].dts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&fv); buf_free(&fa);
	return 0;
}

static int case_interleave_under_one_ms(void)
{
	/* audio timescale 48000, video 1000: audio native 47 (~0.979ms) must
	   sort before video native 1 (1ms) with exact rational comparison. */
	struct buf init = { 0 }, fv = { 0 }, fa = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	TASK_CHECK(0 == init_set_audio_timescale(&init, 48000));
	build_simple(&fv, 1, 1, 1, 40, 8, 9);
	build_simple(&fa, 2, 47, 1, 480, 6, 5);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, fv.p, fv.n));
	TASK_CHECK(0 == mov_live_reader_push(r, fa.p, fa.n));
	watermark(r, 1, 100);
	watermark(r, 2, 100);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(2 == o.log[0].track && 48000 == o.log[0].timescale && 47 == o.log[0].dts);
	TASK_CHECK(1 == o.log[1].track && 1000 == o.log[1].timescale && 1 == o.log[1].dts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&fv); buf_free(&fa);
	return 0;
}

static int case_multi_run(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	{
		struct buf b = { 0 };
		size_t moof, trun_off, mdat_at;
		moof = box_begin(&b, "moof");
		{
			size_t mf = box_begin(&b, "mfhd"); put32(&b, 0); put32(&b, 1); box_end(&b, mf);
		}
		{
			size_t traf = box_begin(&b, "traf");
			size_t tfhd = box_begin(&b, "tfhd"); put32(&b, 0x020000); put32(&b, 1); box_end(&b, tfhd);
			size_t tfdt = box_begin(&b, "tfdt");
			put8(&b, 1); put8(&b, 0); put8(&b, 0); put8(&b, 0); put64(&b, 0); box_end(&b, tfdt);
			{
				size_t trun = box_begin(&b, "trun");
				uint32_t flags = 0x0001 | 0x0200 | 0x0100;
				put8(&b, 0); put8(&b, (uint8_t)(flags >> 16)); put8(&b, (uint8_t)(flags >> 8)); put8(&b, (uint8_t)flags);
				put32(&b, 2);
				trun_off = b.n; put32(&b, 0);
				put32(&b, 40); put32(&b, 8);
				put32(&b, 40); put32(&b, 8);
				box_end(&b, trun);
			}
			{
				/* no data_offset: continues from the previous run */
				size_t trun = box_begin(&b, "trun");
				uint32_t flags = 0x0200 | 0x0100;
				put8(&b, 0); put8(&b, (uint8_t)(flags >> 16)); put8(&b, (uint8_t)(flags >> 8)); put8(&b, (uint8_t)flags);
				put32(&b, 1);
				put32(&b, 40); put32(&b, 8);
				box_end(&b, trun);
			}
			box_end(&b, traf);
		}
		box_end(&b, moof);
		mdat_at = b.n;
		{
			size_t mdat = box_begin(&b, "mdat");
			size_t i;
			for (i = 0; i < 24; i++)
				put8(&b, (uint8_t)(1 + i / 8));
			box_end(&b, mdat);
		}
		{
			uint32_t off = (uint32_t)(mdat_at + 8);
			b.p[trun_off] = (uint8_t)(off >> 24); b.p[trun_off + 1] = (uint8_t)(off >> 16);
			b.p[trun_off + 2] = (uint8_t)(off >> 8); b.p[trun_off + 3] = (uint8_t)off;
		}
		put(&frag, b.p, b.n);
		buf_free(&b);
	}
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 200);
	watermark(r, 2, 200);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(3 == o.count);
	TASK_CHECK(0 == o.log[0].dts && 1 == o.log[0].marker && 40 == o.log[0].duration);
	TASK_CHECK(40 == o.log[1].dts && 2 == o.log[1].marker);
	TASK_CHECK(80 == o.log[2].dts && 3 == o.log[2].marker);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_b_frame_offsets(void)
{
	struct buf init = { 0 }, frag = { 0 };
	struct fsample s[3];
	struct ftrack t;
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	s[0] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 80, 1 };
	s[1] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, -40, 2 };
	s[2] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 3 };
	t = (struct ftrack){ 1, 0, 3, s };
	build_frag(&frag, &t, 1, 1, 0, 1, 1, 0); /* trun v1, signed cto */
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 200);
	watermark(r, 2, 200);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(3 == o.count);
	TASK_CHECK(0 == o.log[0].dts && 80 == o.log[0].pts);
	TASK_CHECK(40 == o.log[1].dts && 0 == o.log[1].pts);
	TASK_CHECK(80 == o.log[2].dts && 80 == o.log[2].pts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_writer_dual_track_roundtrip(void)
{
	/* original writer produces init + one dual-track fragment */
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	TASK_CHECK(0 == build_writer_fragment(&frag, 0, 0, 0x11, 0x22));
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 1000);
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(4 == o.count);
	TASK_CHECK(1 == o.log[0].track && 0 == o.log[0].dts && 8 == o.log[0].bytes && 0x11 == o.log[0].marker);
	TASK_CHECK(2 == o.log[1].track && 0 == o.log[1].dts && 4 == o.log[1].bytes && 0x22 == o.log[1].marker);
	TASK_CHECK(2 == o.log[2].track && 20 == o.log[2].dts && 0x23 == o.log[2].marker);
	TASK_CHECK(1 == o.log[3].track && 40 == o.log[3].dts && 0x12 == o.log[3].marker);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

/* ======================= atomic group ==================================== */

static int case_mid_replacement_splits_differently_keeps_tail(void)
{
	/* old video dts 0/10/20/30 dur 10; new 10/15 dur 5 replaces [10,20) */
	struct buf init = { 0 }, oldf = { 0 }, newf = { 0 };
	struct fsample old_s[4];
	struct fsample new_s[2];
	struct ftrack t;
	mov_live_reader_t* r;
	struct observed o;
	size_t i;

	TASK_CHECK(0 == build_init(&init));
	for (i = 0; i < 4; i++)
		old_s[i] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, (uint8_t)(1 + i) };
	t = (struct ftrack){ 1, 0, 4, old_s };
	build_frag(&oldf, &t, 1, 1, 0, 0, 0, 0);
	new_s[0] = (struct fsample){ 5, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xA0 };
	new_s[1] = (struct fsample){ 5, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xA1 };
	t = (struct ftrack){ 1, 10, 2, new_s };
	build_frag(&newf, &t, 1, 1, 0, 0, 0, 0);

	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, oldf.p, oldf.n));
	TASK_CHECK(0 == mov_live_reader_push(r, newf.p, newf.n));
	watermark(r, 1, 1000);
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(5 == o.count);
	TASK_CHECK(0 == o.log[0].dts && 1 == o.log[0].marker && 10 == o.log[0].duration);
	TASK_CHECK(10 == o.log[1].dts && 0xA0 == o.log[1].marker && 5 == o.log[1].duration);
	TASK_CHECK(15 == o.log[2].dts && 0xA1 == o.log[2].marker && 5 == o.log[2].duration);
	TASK_CHECK(20 == o.log[3].dts && 3 == o.log[3].marker && 10 == o.log[3].duration);
	TASK_CHECK(30 == o.log[4].dts && 4 == o.log[4].marker);
	/* verify original native timescale preserved on the survivors */
	TASK_CHECK(1000 == o.log[0].timescale && 1000 == o.log[4].timescale);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&oldf); buf_free(&newf);
	return 0;
}

static int case_one_fragment_two_tracks_partial_replacement(void)
{
	/* one old fragment holds both tracks; a patch replaces only audio
	   middle samples.  Video untouched, audio tail preserved. */
	struct buf init = { 0 }, oldf = { 0 }, patch = { 0 };
	struct fsample vs[2], as[4], ps[2];
	struct ftrack oldt[2], pt[1];
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	vs[0] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 1 };
	vs[1] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, 0, 2 };
	as[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 1 };
	as[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 2 };
	as[2] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 3 };
	as[3] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 4 };
	oldt[0] = (struct ftrack){ 1, 0, 2, vs };
	oldt[1] = (struct ftrack){ 2, 0, 4, as };
	build_frag(&oldf, oldt, 2, 1, 0, 0, 0, 0);

	ps[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x50 };
	ps[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x51 };
	pt[0] = (struct ftrack){ 2, 480, 2, ps };
	build_frag(&patch, pt, 1, 1, 0, 0, 0, 0);

	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, oldf.p, oldf.n));
	TASK_CHECK(0 == mov_live_reader_push(r, patch.p, patch.n));
	watermark(r, 1, 2000);
	watermark(r, 2, 2000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(6 == o.count);
	/* global order: v0 a0 v40 a480 a960 a1440 (native 1000 ticks) */
	TASK_CHECK(1 == o.log[0].track && 1 == o.log[0].marker);
	TASK_CHECK(2 == o.log[1].track && 1 == o.log[1].marker);
	TASK_CHECK(1 == o.log[2].track && 2 == o.log[2].marker);
	TASK_CHECK(2 == o.log[3].track && 0x50 == o.log[3].marker);
	TASK_CHECK(2 == o.log[4].track && 0x51 == o.log[4].marker);
	TASK_CHECK(2 == o.log[5].track && 4 == o.log[5].marker);
	TASK_CHECK(0 == o.log[1].dts && 480 == o.log[3].dts && 960 == o.log[4].dts && 1440 == o.log[5].dts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&oldf); buf_free(&patch);
	return 0;
}

static int case_later_track_splits_old_sample_rejects(void)
{
	/* video part is a legal replacement, but audio would split an old sample;
	   the whole fragment must be rejected and the queue unchanged. */
	struct buf init = { 0 }, oldf = { 0 }, frag = { 0 };
	struct fsample ov[4], oa[4], nv[2], na[2];
	struct ftrack oldt[2], newt[2];
	mov_live_reader_t* r;
	struct observed o;
	size_t i;

	TASK_CHECK(0 == build_init(&init));
	for (i = 0; i < 4; i++)
	{
		ov[i] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, (uint8_t)(1 + i) };
		oa[i] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, (uint8_t)(0x10 + i) };
	}
	oldt[0] = (struct ftrack){ 1, 0, 4, ov };
	oldt[1] = (struct ftrack){ 2, 0, 4, oa };
	build_frag(&oldf, oldt, 2, 1, 0, 0, 0, 0);

	nv[0] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0x70 };
	nv[1] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0x71 };
	na[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x90 };
	na[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x91 };
	newt[0] = (struct ftrack){ 1, 10, 2, nv }; /* replaces video [10,30) */
	newt[1] = (struct ftrack){ 2, 240, 2, na }; /* splits old audio 1 */
	build_frag(&frag, newt, 2, 1, 0, 0, 0, 0);

	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, oldf.p, oldf.n));
	TASK_CHECK(mov_live_reader_push(r, frag.p, frag.n) < 0);
	/* rejected fragment changed nothing; an exact retransmit is harmless */
	TASK_CHECK(0 == mov_live_reader_push(r, oldf.p, oldf.n));
	/* a corrected fragment (audio aligned to a full old sample) now submits */
	{
		struct buf fixed = { 0 };
		struct fsample fv[2], fa[2];
		struct ftrack ft[2];
		fv[0] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0x70 };
		fv[1] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0x71 };
		fa[0] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x90 };
		fa[1] = (struct fsample){ 480, 6, MOV_AV_FLAG_KEYFREAME, 0, 0x91 };
		ft[0] = (struct ftrack){ 1, 10, 2, fv };
		ft[1] = (struct ftrack){ 2, 480, 2, fa }; /* covers old audio 1 and 2 */
		build_frag(&fixed, ft, 2, 1, 0, 0, 0, 0);
		TASK_CHECK(0 == mov_live_reader_push(r, fixed.p, fixed.n));
		buf_free(&fixed);
	}
	watermark(r, 1, 2000);
	watermark(r, 2, 2000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(8 == o.count);
	/* video 0 old, video 10/20 replaced, video 30 old;
	   audio 0 old, audio 480/960 replaced, audio 1440 old */
	{
		static const uint32_t track_order[8] = { 1, 2, 1, 1, 1, 2, 2, 2 };
		static const uint8_t marker_order[8] = { 1, 0x10, 0x70, 0x71, 4, 0x90, 0x91, 0x13 };
		for (i = 0; i < 8; i++)
			TASK_CHECK(track_order[i] == o.log[i].track && marker_order[i] == o.log[i].marker);
		TASK_CHECK(10 == o.log[0].duration && 480 == o.log[1].duration);
	}
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&oldf); buf_free(&frag);
	return 0;
}

static int case_budget_exact_and_transient(void)
{
	/* max_bytes 16 / max_samples 2. */
	struct buf init = { 0 }, f1 = { 0 }, f2 = { 0 }, f3 = { 0 }, f4 = { 0 };
	struct fsample s1[1], s3[2];
	struct ftrack t;
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	s1[0] = (struct fsample){ 20, 8, MOV_AV_FLAG_KEYFREAME, 0, 1 };
	t = (struct ftrack){ 1, 0, 1, s1 };
	build_frag(&f1, &t, 1, 1, 0, 0, 0, 0);
	build_simple(&f2, 1, 20, 1, 20, 8, 2);
	s3[0] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xA0 };
	s3[1] = (struct fsample){ 10, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xA1 };
	t = (struct ftrack){ 1, 0, 2, s3 };
	build_frag(&f3, &t, 1, 1, 0, 0, 0, 0);
	{
		struct fsample s4[2] = {
			{ 20, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xB0 },
			{ 20, 8, MOV_AV_FLAG_KEYFREAME, 0, 0xB1 },
		};
		struct ftrack t4 = { 1, 40, 2, s4 };
		build_frag(&f4, &t4, 1, 1, 0, 0, 0, 0);
	}

	/* exact transient: one queued [0,20) is fully replaced by two halves;
	   final count 2 / bytes 16 equals the budget exactly. */
	r = mov_live_reader_create(init.p, init.n, 16, 2);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, f1.p, f1.n));
	TASK_CHECK(0 == mov_live_reader_push(r, f3.p, f3.n));
	watermark(r, 1, 1000);
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(0 == o.log[0].dts && 0xA0 == o.log[0].marker);
	TASK_CHECK(10 == o.log[1].dts && 0xA1 == o.log[1].marker);
	mov_live_reader_destroy(r);

	/* fill the budget exactly, then check over-limit rejection and enqueue
	   after consuming. */
	r = mov_live_reader_create(init.p, init.n, 24, 3);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, f1.p, f1.n)); /* dts 0, one sample */
	TASK_CHECK(0 == mov_live_reader_push(r, f2.p, f2.n)); /* dts 20, one sample */
	/* f4 has two samples at dts 40/50 -> 4 samples/32 bytes > budget */
	TASK_CHECK(mov_live_reader_push(r, f4.p, f4.n) < 0);
	watermark(r, 1, 30); /* releases dts 0 and 20 */
	watermark(r, 2, 30);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count && 1 == o.log[0].marker && 2 == o.log[1].marker);
	/* budget is free, and dts 40/50 are above the watermark */
	TASK_CHECK(0 == mov_live_reader_push(r, f4.p, f4.n));
	watermark(r, 1, 1000);
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count && 0xB0 == o.log[0].marker && 0xB1 == o.log[1].marker);
	TASK_CHECK(40 == o.log[0].dts && 60 == o.log[1].dts);
	mov_live_reader_destroy(r);

	buf_free(&init); buf_free(&f1); buf_free(&f2); buf_free(&f3); buf_free(&f4);
	return 0;
}

/* ======================= watermarks group ================================ */

static int case_watermark_monotonic_and_atomic(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	{
		mov_live_watermark_t m[2];
		m[0].track = 1; m[0].dts = 80;
		m[1].track = 2; m[1].dts = 1000000;
		TASK_CHECK(0 == mov_live_reader_advance(r, m, 2));
	}
	{
		mov_live_watermark_t bad = { 9, 5 };
		TASK_CHECK(mov_live_reader_advance(r, &bad, 1) < 0); /* unknown track */
	}
	{
		mov_live_watermark_t m[2];
		m[0].track = 1; m[0].dts = 200;
		m[1].track = 1; m[1].dts = 300;
		TASK_CHECK(mov_live_reader_advance(r, m, 2) < 0); /* duplicate */
	}
	{
		mov_live_watermark_t m = { 1, 40 };
		TASK_CHECK(mov_live_reader_advance(r, &m, 1) < 0); /* decreasing */
	}
	{
		mov_live_watermark_t m[2];
		m[0].track = 1; m[0].dts = 160; /* atomic: prior failure left 80 */
		m[1].track = 9; m[1].dts = 0;   /* unknown: whole call rejected */
		TASK_CHECK(mov_live_reader_advance(r, m, 2) < 0);
	}
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o));
	TASK_CHECK(1 == o.count && 0 == o.log[0].dts);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o)); /* dts 40 < 80 */
	TASK_CHECK(1 == o.count && 40 == o.log[0].dts);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_watermark_exact_strictly_less(void)
{
	/* A sample at exactly the watermark is not releasable. */
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 40, 1, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 40); /* not strictly greater */
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	watermark(r, 1, 41);
	TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o));
	TASK_CHECK(1 == o.count && 40 == o.log[0].dts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_no_audio_skip_past_video_barrier(void)
{
	/* One sample is released only once every track's watermark is past it.
	   Video dts 100 with video watermark 100 blocks all samples at or after
	   100, including otherwise-earlier audio, until it advances. */
	struct buf init = { 0 }, fv = { 0 }, fa = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&fv, 1, 100, 1, 40, 8, 1);
	build_simple(&fa, 2, 0, 3, 480, 6, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, fa.p, fa.n));
	TASK_CHECK(0 == mov_live_reader_push(r, fv.p, fv.n));
	watermark(r, 1, 100);  /* video dts 100 is not strictly earlier */
	watermark(r, 2, 1440); /* audio watermark is far ahead */
	memset(&o, 0, sizeof(o));
	/* Only samples strictly earlier than EVERY track watermark release: the
	   video barrier at 100 holds back audio 480 and 960 too, so audio cannot
	   run ahead of missing video.  Only audio 0 (< 100 and < 1440) is free. */
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(1 == o.count);
	TASK_CHECK(2 == o.log[0].track && 0 == o.log[0].dts);
	/* advance the video watermark; audio 480/960 and video 100 now release in
	   global order, while audio 1440 stays behind its own watermark */
	watermark(r, 1, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(3 == o.count);
	TASK_CHECK(1 == o.log[0].track && 100 == o.log[0].dts);
	TASK_CHECK(2 == o.log[1].track && 480 == o.log[1].dts);
	TASK_CHECK(2 == o.log[2].track && 960 == o.log[2].dts);
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&fv); buf_free(&fa);
	return 0;
}

static int case_late_content_after_delivery(void)
{
	struct buf init = { 0 }, f1 = { 0 }, late = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&f1, 1, 40, 1, 40, 8, 2);
	build_simple(&late, 1, 0, 1, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, f1.p, f1.n));
	watermark(r, 1, 80);
	watermark(r, 2, 100000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(1 == o.count && 40 == o.log[0].dts);
	TASK_CHECK(mov_live_reader_push(r, late.p, late.n) < 0);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&f1); buf_free(&late);
	return 0;
}

static int case_identical_retransmit_after_watermark(void)
{
	/* exact retransmission of a still-queued sample is accepted even when it
	   is below the watermark, and it does not duplicate or double-charge. */
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 40, 2, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 40); /* both queued samples are now below the watermark */
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n)); /* exact retransmit */
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 1000);
	watermark(r, 2, 1000);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(40 == o.log[0].dts && 80 == o.log[1].dts);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

/* ======================= lifetime group ================================== */

static int case_callback_retry_same_data(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	watermark(r, 1, 100);
	watermark(r, 2, 100);
	memset(&o, 0, sizeof(o));
	o.reject_at = 1;
	TASK_CHECK(-42 == mov_live_reader_pull(r, on_sample, &o));
	TASK_CHECK(1 == o.count);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o));
	TASK_CHECK(1 == o.count && 0 == o.log[0].dts && 1 == o.log[0].marker);
	TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o));
	TASK_CHECK(2 == o.count && 40 == o.log[1].dts && 2 == o.log[1].marker);
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_input_buffer_borrowed(void)
{
	struct buf init = { 0 }, frag = { 0 }, copy = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	put(&copy, frag.p, frag.n);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	/* scribble on both caller buffers around the push */
	{
		struct buf keep = { 0 };
		put(&keep, copy.p, copy.n);
		memset(frag.p, 0xEE, frag.n);
		TASK_CHECK(0 == mov_live_reader_push(r, copy.p, copy.n));
		memset(copy.p, 0xEE, copy.n);
		buf_free(&copy);
		copy = keep;
	}
	/* scrubbed init and fragment buffers after create/push */
	memset(init.p, 0xEE, init.n);
	watermark(r, 1, 100);
	watermark(r, 2, 100);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(1 == o.log[0].marker && 2 == o.log[1].marker);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag); buf_free(&copy);
	return 0;
}

static int case_finish_drains_and_blocks(void)
{
	struct buf init = { 0 }, frag = { 0 }, late = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	build_simple(&late, 1, 80, 1, 40, 8, 3);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	TASK_CHECK(0 == mov_live_reader_finish(r));
	TASK_CHECK(0 == mov_live_reader_finish(r));
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(mov_live_reader_push(r, late.p, late.n) < 0);
	{
		mov_live_watermark_t m = { 1, 1000 };
		TASK_CHECK(mov_live_reader_advance(r, &m, 1) < 0);
	}
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag); buf_free(&late);
	return 0;
}

static int case_new_track_on_later_fragment(void)
{
	struct buf init = { 0 }, f1 = { 0 }, f2 = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&f1, 1, 0, 1, 40, 8, 1);
	build_simple(&f2, 2, 0, 1, 480, 6, 2);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, f1.p, f1.n));
	TASK_CHECK(0 == mov_live_reader_push(r, f2.p, f2.n));
	watermark(r, 1, 40);
	watermark(r, 2, 480);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(1 == pull_all(r, &o));
	TASK_CHECK(2 == o.count);
	TASK_CHECK(1 == o.log[0].track && 1 == o.log[0].marker);
	TASK_CHECK(2 == o.log[1].track && 2 == o.log[1].marker);
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&f1); buf_free(&f2);
	return 0;
}

static int case_bad_mdat_and_truncated_run(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	/* first sample size inflated so its byte range leaves the mdat */
	{
		struct buf bad = { 0 };
		size_t i;
		put(&bad, frag.p, frag.n);
		for (i = 0; i + 20 <= bad.n; i++)
		{
			if (0 == memcmp(bad.p + i + 4, "trun", 4))
			{
				size_t entry = i + 16 + 4 + 4; /* skip data_offset + duration */
				bad.p[entry + 0] = 0x7F; /* first sample size -> 0x7F000000 */
				break;
			}
		}
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	/* truncated mdat: declared box runs past the input */
	{
		struct buf bad = { 0 };
		put(&bad, frag.p, frag.n - 4);
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	/* truncated later run: multi-run moof whose second run has no data */
	{
		struct buf b = { 0 };
		size_t moof, trun_off, mdat_at;
		moof = box_begin(&b, "moof");
		{
			size_t mf = box_begin(&b, "mfhd"); put32(&b, 0); put32(&b, 1); box_end(&b, mf);
		}
		{
			size_t traf = box_begin(&b, "traf");
			size_t tfhd = box_begin(&b, "tfhd"); put32(&b, 0x020000); put32(&b, 1); box_end(&b, tfhd);
			size_t tfdt = box_begin(&b, "tfdt");
			put8(&b, 1); put8(&b, 0); put8(&b, 0); put8(&b, 0); put64(&b, 0); box_end(&b, tfdt);
			{
				size_t trun = box_begin(&b, "trun");
				uint32_t flags = 0x0001 | 0x0200 | 0x0100;
				put8(&b, 0); put8(&b, (uint8_t)(flags >> 16)); put8(&b, (uint8_t)(flags >> 8)); put8(&b, (uint8_t)flags);
				put32(&b, 1);
				trun_off = b.n; put32(&b, 0);
				put32(&b, 40); put32(&b, 8);
				box_end(&b, trun);
			}
			{
				/* second run claims 8 more bytes that are not in the mdat */
				size_t trun = box_begin(&b, "trun");
				uint32_t flags = 0x0200 | 0x0100;
				put8(&b, 0); put8(&b, (uint8_t)(flags >> 16)); put8(&b, (uint8_t)(flags >> 8)); put8(&b, (uint8_t)flags);
				put32(&b, 1);
				put32(&b, 40); put32(&b, 8);
				box_end(&b, trun);
			}
			box_end(&b, traf);
		}
		box_end(&b, moof);
		mdat_at = b.n;
		{
			size_t mdat = box_begin(&b, "mdat");
			size_t i;
			for (i = 0; i < 8; i++) put8(&b, 1); /* only one sample present */
			box_end(&b, mdat);
		}
		{
			uint32_t off = (uint32_t)(mdat_at + 8);
			b.p[trun_off] = (uint8_t)(off >> 24); b.p[trun_off + 1] = (uint8_t)(off >> 16);
			b.p[trun_off + 2] = (uint8_t)(off >> 8); b.p[trun_off + 3] = (uint8_t)off;
		}
		TASK_CHECK(mov_live_reader_push(r, b.p, b.n) < 0);
		buf_free(&b);
	}
	/* the valid fragment still queues afterwards */
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_bad_fields_rejected(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 1, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	/* zero duration */
	{
		struct buf bad = { 0 };
		size_t i;
		put(&bad, frag.p, frag.n);
		for (i = 0; i + 20 <= bad.n; i++)
		{
			if (0 == memcmp(bad.p + i + 4, "trun", 4))
			{
				size_t entry = i + 16 + 4; /* data_offset then duration */
				bad.p[entry + 0] = 0; bad.p[entry + 1] = 0;
				bad.p[entry + 2] = 0; bad.p[entry + 3] = 0;
				break;
			}
		}
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	/* missing tfdt */
	{
		struct buf bad = { 0 };
		size_t i;
		put(&bad, frag.p, frag.n);
		for (i = 0; i + 8 <= bad.n; i++)
		{
			if (0 == memcmp(bad.p + i + 4, "tfdt", 4))
			{
				memcpy(bad.p + i + 4, "free", 4);
				break;
			}
		}
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	/* explicit base-data-offset instead of default-base-is-moof */
	{
		/* hand-built moof with tfhd flag base-data-offset and a real 8-byte
		   base value, so the box parses cleanly but the live reader rejects
		   the non-moof-relative addressing. */
		struct buf bad = { 0 };
		size_t moof, trun_off, mdat_at;
		moof = box_begin(&bad, "moof");
		{
			size_t mf = box_begin(&bad, "mfhd"); put32(&bad, 0); put32(&bad, 1); box_end(&bad, mf);
		}
		{
			size_t traf = box_begin(&bad, "traf");
			size_t tfhd = box_begin(&bad, "tfhd");
			put32(&bad, 0x000001 /* base-data-offset-present */);
			put32(&bad, 1);
			put64(&bad, 0); /* base_data_offset, patched below */
			box_end(&bad, tfhd);
			{
				size_t tfdt = box_begin(&bad, "tfdt");
				put8(&bad, 1); put8(&bad, 0); put8(&bad, 0); put8(&bad, 0); put64(&bad, 0); box_end(&bad, tfdt);
			}
			{
				size_t trun = box_begin(&bad, "trun");
				uint32_t flags = 0x0001 | 0x0200 | 0x0100;
				put8(&bad, 0); put8(&bad, (uint8_t)(flags >> 16)); put8(&bad, (uint8_t)(flags >> 8)); put8(&bad, (uint8_t)flags);
				put32(&bad, 1);
				trun_off = bad.n; put32(&bad, 0);
				put32(&bad, 40); put32(&bad, 8);
				box_end(&bad, trun);
			}
			box_end(&bad, traf);
		}
		box_end(&bad, moof);
		mdat_at = bad.n;
		{
			size_t mdat = box_begin(&bad, "mdat");
			size_t i;
			for (i = 0; i < 8; i++) put8(&bad, 1);
			box_end(&bad, mdat);
		}
		{
			/* base_data_offset points at the mdat payload, trun offset 0 */
			uint32_t boff = (uint32_t)(mdat_at + 8);
			size_t tfhd_at;
			size_t i;
			for (i = 0; i + 8 <= moof; i++)
				if (0 == memcmp(bad.p + i + 4, "tfhd", 4)) { tfhd_at = i; break; }
			(void)tfhd_at;
			{
				/* encode base into the tfhd base field and set trun offset 0 */
				size_t base_field = i + 16; /* size,type,ver/flags,track_ID */
				bad.p[base_field + 0] = 0; bad.p[base_field + 1] = 0;
				bad.p[base_field + 2] = 0; bad.p[base_field + 3] = 0;
				bad.p[base_field + 4] = (uint8_t)(boff >> 24); bad.p[base_field + 5] = (uint8_t)(boff >> 16);
				bad.p[base_field + 6] = (uint8_t)(boff >> 8); bad.p[base_field + 7] = (uint8_t)boff;
			}
			bad.p[trun_off + 0] = 0; bad.p[trun_off + 1] = 0;
			bad.p[trun_off + 2] = 0; bad.p[trun_off + 3] = 0;
		}
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	/* negative composition offset making pts negative is rejected */
	{
		struct fsample s[1];
		struct ftrack t;
		struct buf bad = { 0 };
		s[0] = (struct fsample){ 40, 8, MOV_AV_FLAG_KEYFREAME, -100, 1 };
		t = (struct ftrack){ 1, 0, 1, s };
		build_frag(&bad, &t, 1, 1, 0, 1, 1, 0);
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

static int case_bad_init_rejected(void)
{
	struct buf init = { 0 }, empty = { 0 }, edit = { 0 }, enc = { 0 };
	size_t i;

	TASK_CHECK(0 == build_init(&init));
	/* empty init */
	TASK_CHECK(NULL == mov_live_reader_create(empty.p, 0, 1, 1));
	/* zero limits */
	TASK_CHECK(NULL == mov_live_reader_create(init.p, init.n, 0, 1));
	TASK_CHECK(NULL == mov_live_reader_create(init.p, init.n, 1, 0));
	/* truncated init is not a complete ftyp/moov */
	TASK_CHECK(NULL == mov_live_reader_create(init.p, init.n / 2, 4096, 64));

	/* A complete moov that carries an edit list must be rejected.  Insert an
	   edts/elst just before the end of the first trak (after its mdia, so the
	   parser already knows the track). */
	{
		struct buf src = { 0 };
		put(&src, init.p, init.n);
		/* locate the first trak and its size */
		for (i = 0; i + 8 <= src.n; i++)
		{
			if (0 == memcmp(src.p + i + 4, "trak", 4))
			{
				size_t start_of_trak = i;
				uint32_t trak_size = ((uint32_t)src.p[i] << 24) | ((uint32_t)src.p[i + 1] << 16) | ((uint32_t)src.p[i + 2] << 8) | src.p[i + 3];
				struct buf ins = { 0 };
				size_t edts = box_begin(&ins, "edts");
				size_t elst = box_begin(&ins, "elst");
				put32(&ins, 0);   /* version/flags */
				put32(&ins, 0);   /* entry count */
				box_end(&ins, elst);
				box_end(&ins, edts);
				put(&edit, src.p, start_of_trak + trak_size);
				put(&edit, ins.p, ins.n);
				put(&edit, src.p + start_of_trak + trak_size, src.n - (start_of_trak + trak_size));
				/* grow the trak box and the containing moov box */
				{
					uint32_t add = (uint32_t)ins.n;
					uint32_t ns = trak_size + add;
					edit.p[start_of_trak] = (uint8_t)(ns >> 24);
					edit.p[start_of_trak + 1] = (uint8_t)(ns >> 16);
					edit.p[start_of_trak + 2] = (uint8_t)(ns >> 8);
					edit.p[start_of_trak + 3] = (uint8_t)ns;
				}
				{
					size_t pos = 0;
					while (pos + 8 <= edit.n)
					{
						uint32_t size = ((uint32_t)edit.p[pos] << 24) | ((uint32_t)edit.p[pos + 1] << 16) | ((uint32_t)edit.p[pos + 2] << 8) | edit.p[pos + 3];
						if (0 == memcmp(edit.p + pos + 4, "moov", 4))
						{
							uint32_t ns = size + (uint32_t)ins.n;
							edit.p[pos] = (uint8_t)(ns >> 24); edit.p[pos + 1] = (uint8_t)(ns >> 16);
							edit.p[pos + 2] = (uint8_t)(ns >> 8); edit.p[pos + 3] = (uint8_t)ns;
							break;
						}
						if (size < 8)
							break;
						pos += size;
					}
				}
				buf_free(&ins);
				buf_free(&src);
				break;
			}
		}
	}
	TASK_CHECK(edit.n > init.n);
	TASK_CHECK(NULL == mov_live_reader_create(edit.p, edit.n, 4096, 64));

	/* An 'encv' sample entry must be rejected as encrypted. */
	{
		struct buf src = { 0 };
		put(&src, init.p, init.n);
		for (i = 0; i + 8 <= src.n; i++)
		{
			if (0 == memcmp(src.p + i + 4, "avc1", 4))
			{
				memcpy(src.p + i + 4, "encv", 4);
				break;
			}
		}
		put(&enc, src.p, src.n);
		buf_free(&src);
	}
	TASK_CHECK(NULL == mov_live_reader_create(enc.p, enc.n, 4096, 64));

	buf_free(&init); buf_free(&edit); buf_free(&enc);
	return 0;
}

static int case_byte_budget_and_retransmit(void)
{
	/* max_bytes = 16, max_samples = 8.  Two 8-byte samples exactly fill the
	   byte budget.  An identical retransmission must not double-charge. */
	struct buf init = { 0 }, frag = { 0 }, big = { 0 };
	mov_live_reader_t* r;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 2, 40, 8, 1);
	build_simple(&big, 1, 100, 1, 40, 8, 3);
	r = mov_live_reader_create(init.p, init.n, 16, 8);
	TASK_CHECK(NULL != r);
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n)); /* dedupe, still 16 */
	TASK_CHECK(mov_live_reader_push(r, big.p, big.n) < 0);    /* 24 bytes > 16 */
	/* consuming one sample frees 8 bytes: the big sample cannot fit but a
	   one-sample 8-byte fragment at dts 80 can */
	watermark(r, 1, 40);
	watermark(r, 2, 1);
	{
		struct observed o;
		memset(&o, 0, sizeof(o));
		TASK_CHECK(1 == mov_live_reader_pull(r, on_sample, &o));
		TASK_CHECK(1 == o.count && 0 == o.log[0].dts);
	}
	{
		struct buf one = { 0 };
		build_simple(&one, 1, 80, 1, 40, 8, 5);
		TASK_CHECK(0 == mov_live_reader_push(r, one.p, one.n));
		buf_free(&one);
	}
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag); buf_free(&big);
	return 0;
}

static int case_argument_validation(void)
{
	struct buf init = { 0 }, frag = { 0 };
	mov_live_reader_t* r;
	struct observed o;

	TASK_CHECK(0 == build_init(&init));
	build_simple(&frag, 1, 0, 1, 40, 8, 1);
	r = mov_live_reader_create(init.p, init.n, 4096, 64);
	TASK_CHECK(NULL != r);
	TASK_CHECK(mov_live_reader_push(r, NULL, 0) < 0);
	TASK_CHECK(mov_live_reader_push(NULL, frag.p, frag.n) < 0);
	TASK_CHECK(mov_live_reader_advance(r, NULL, 1) < 0);
	TASK_CHECK(0 == mov_live_reader_advance(r, NULL, 0)); /* empty set is a no-op */
	TASK_CHECK(mov_live_reader_pull(r, NULL, &o) < 0);
	memset(&o, 0, sizeof(o));
	TASK_CHECK(0 == mov_live_reader_pull(r, on_sample, &o)); /* nothing releasable */
	/* a fragment that is not a moof at all */
	TASK_CHECK(mov_live_reader_push(r, init.p, init.n) < 0);
	/* a moof without any mdat */
	{
		struct buf bad = { 0 };
		size_t i;
		put(&bad, frag.p, frag.n);
		for (i = 0; i + 8 <= bad.n; i++)
		{
			if (0 == memcmp(bad.p + i + 4, "mdat", 4))
			{
				uint32_t sz = ((uint32_t)bad.p[i + 4] << 24) | ((uint32_t)bad.p[i + 5] << 16)
					| ((uint32_t)bad.p[i + 6] << 8) | bad.p[i + 7];
				(void)sz;
				bad.n = i; /* drop the mdat box */
				break;
			}
		}
		TASK_CHECK(mov_live_reader_push(r, bad.p, bad.n) < 0);
		buf_free(&bad);
	}
	TASK_CHECK(0 == mov_live_reader_push(r, frag.p, frag.n));
	mov_live_reader_destroy(r);
	buf_free(&init); buf_free(&frag);
	return 0;
}

/* ======================= registration ==================================== */

const struct task_case task_cases[] = {
	{ "reorder", "fragment2_before_fragment1", case_fragment2_before_fragment1 },
	{ "reorder", "cross_fragment_missing_track", case_cross_fragment_missing_track },
	{ "reorder", "interleave_under_one_ms", case_interleave_under_one_ms },
	{ "reorder", "multi_run", case_multi_run },
	{ "reorder", "b_frame_offsets", case_b_frame_offsets },
	{ "reorder", "writer_dual_track_roundtrip", case_writer_dual_track_roundtrip },

	{ "watermarks", "monotonic_and_atomic", case_watermark_monotonic_and_atomic },
	{ "watermarks", "exact_strictly_less", case_watermark_exact_strictly_less },
	{ "watermarks", "no_audio_skip_past_video_barrier", case_no_audio_skip_past_video_barrier },
	{ "watermarks", "late_content_after_delivery", case_late_content_after_delivery },
	{ "watermarks", "identical_retransmit_after_watermark", case_identical_retransmit_after_watermark },

	{ "atomic", "mid_replacement_splits_differently_keeps_tail", case_mid_replacement_splits_differently_keeps_tail },
	{ "atomic", "one_fragment_two_tracks_partial_replacement", case_one_fragment_two_tracks_partial_replacement },
	{ "atomic", "later_track_splits_old_sample_rejects", case_later_track_splits_old_sample_rejects },
	{ "atomic", "budget_exact_and_transient", case_budget_exact_and_transient },

	{ "lifetime", "callback_retry_same_data", case_callback_retry_same_data },
	{ "lifetime", "input_buffer_borrowed", case_input_buffer_borrowed },
	{ "lifetime", "finish_drains_and_blocks", case_finish_drains_and_blocks },
	{ "lifetime", "new_track_on_later_fragment", case_new_track_on_later_fragment },
	{ "lifetime", "bad_mdat_and_truncated_run", case_bad_mdat_and_truncated_run },
	{ "lifetime", "bad_fields_rejected", case_bad_fields_rejected },
	{ "lifetime", "bad_init_rejected", case_bad_init_rejected },
	{ "lifetime", "byte_budget_and_retransmit", case_byte_budget_and_retransmit },
	{ "lifetime", "argument_validation", case_argument_validation },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
