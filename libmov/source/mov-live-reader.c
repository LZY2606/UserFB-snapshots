/*
 * mov-live-reader.c
 *
 * Live fMP4 reassembly built on the production moov/tfhd/tfdt/trun/sample
 * parsers.  The initialization segment is parsed exactly once (through the
 * shared reader machinery); each push parses exactly one moof the same way.
 * The resulting samples are staged against a private payload copy, validated
 * as a whole, and only then merged into the per-track pending queues.
 */
#include "mov-live-reader.h"
#include "mov-reader.h"
#include "mov-internal.h"
#include "mov-memory-buffer.h"
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct mov_live_sample_entry
{
	uint32_t track;
	uint32_t timescale;
	uint64_t dts;
	int64_t pts;
	uint32_t duration;
	int flags;
	uint8_t* data;
	size_t bytes;
	uint64_t offset; // source byte offset within the fragment (validation only)
};

struct mov_live_track
{
	uint32_t track;
	uint32_t timescale;

	struct mov_live_sample_entry* samples; // pending, ordered by dts
	size_t count;
	size_t capacity;

	uint64_t watermark; // native ticks, initial 0
};

struct mov_live_reader_t
{
	int finished;

	size_t max_bytes;
	uint32_t max_samples;
	uint64_t used_bytes;
	size_t used_samples;

	struct mov_live_track* tracks;
	size_t track_count;

	struct mov_reader_t* base; // shared production parser (owns init metadata)
	struct mov_t* parse; // == &base->mov
	struct mov_memory_buffer_t in; // borrowed input for the current push
	uint8_t* io_buffer; // memory the base reader reads/writes through
	size_t io_capacity;
};

/* ---- 96-bit product comparison (exact, no truncation) ------------------- */

struct mov_live_u96
{
	uint32_t limb[3]; // little endian
};

static void mov_live_mul_u64_u32(uint64_t a, uint32_t b, struct mov_live_u96* r)
{
	uint64_t a0 = (uint32_t)a;
	uint64_t a1 = a >> 32;
	uint64_t p0 = a0 * b;
	uint64_t p1 = a1 * b;
	uint64_t t = p1 + (p0 >> 32);
	r->limb[0] = (uint32_t)p0;
	r->limb[1] = (uint32_t)t;
	r->limb[2] = (uint32_t)(t >> 32);
}

// compare a*b with c*d, where b and d are 32-bit timescales
static int mov_live_mul_cmp(uint64_t a, uint32_t b, uint64_t c, uint32_t d)
{
	int i;
	struct mov_live_u96 x, y;
	mov_live_mul_u64_u32(a, b, &x);
	mov_live_mul_u64_u32(c, d, &y);
	for (i = 2; i >= 0; i--)
	{
		if (x.limb[i] < y.limb[i])
			return -1;
		if (x.limb[i] > y.limb[i])
			return 1;
	}
	return 0;
}

// compare a.dts/a.ts with b.dts/b.ts, exact
static int mov_live_time_cmp(const struct mov_live_sample_entry* a, const struct mov_live_sample_entry* b)
{
	return mov_live_mul_cmp(a->dts, b->timescale, b->dts, a->timescale);
}

/* ---- small helpers ------------------------------------------------------ */

static struct mov_live_track* mov_live_find_track(mov_live_reader_t* r, uint32_t track)
{
	size_t i;
	for (i = 0; i < r->track_count; i++)
	{
		if (r->tracks[i].track == track)
			return &r->tracks[i];
	}
	return NULL;
}

static int mov_live_identical(const struct mov_live_sample_entry* a, const struct mov_live_sample_entry* b)
{
	if (a->dts != b->dts || a->duration != b->duration || a->pts != b->pts
		|| a->flags != b->flags || a->bytes != b->bytes)
		return 0;
	if (a->bytes > 0 && (NULL == a->data || NULL == b->data || 0 != memcmp(a->data, b->data, a->bytes)))
		return 0;
	return 1;
}

static void mov_live_entry_release(struct mov_live_sample_entry* s)
{
	free(s->data);
	s->data = NULL;
}

/* ---- creation ----------------------------------------------------------- */

static int mov_live_validate_init(mov_live_reader_t* r)
{
	size_t i;
	struct mov_t* mov = r->parse;

	if (0 == (mov->parse_flags & MOV_PARSE_FTYP))
		return -EINVAL;
	if (0 == (mov->parse_flags & MOV_PARSE_MOOV))
		return -EINVAL;
	if (0 == (mov->parse_flags & MOV_PARSE_MVEX))
		return -EINVAL;
	if (mov->parse_flags & (MOV_PARSE_ENCRYPTED | MOV_PARSE_ELST | MOV_PARSE_EXTERNAL_DREF | MOV_PARSE_MDAT))
		return -EINVAL;
	if (mov->track_count < 1 || mov->track_count > 2)
		return -EINVAL;

	for (i = 0; i < (size_t)mov->track_count; i++)
	{
		struct mov_track_t* t = &mov->tracks[i];
		if (0 == t->tkhd.track_ID || 0 == t->mdhd.timescale)
			return -EINVAL;
		if (1 != t->stsd.entry_count)
			return -EINVAL; // single sample description only
		if (0 == t->fragment_trex_present)
			return -EINVAL; // trex required
		if (0 != t->sample_count)
			return -EINVAL; // media sample tables must be empty
		if (MOV_VIDEO == t->handler_type)
		{
			if (MOV_H264 != t->tag)
				return -EINVAL; // at most one avc1 video track
		}
		else if (MOV_AUDIO == t->handler_type)
		{
			if (MOV_MP4A != t->tag)
				return -EINVAL; // at most one mp4a audio track
		}
		else
		{
			return -EINVAL;
		}
	}

	if (2 == mov->track_count)
	{
		if (mov->tracks[0].tkhd.track_ID == mov->tracks[1].tkhd.track_ID)
			return -EINVAL;
		if (mov->tracks[0].handler_type == mov->tracks[1].handler_type)
			return -EINVAL;
	}
	return 0;
}

static int mov_live_tracks_build(mov_live_reader_t* r)
{
	size_t i;
	struct mov_t* mov = r->parse;

	r->tracks = (struct mov_live_track*)calloc((size_t)mov->track_count, sizeof(*r->tracks));
	if (NULL == r->tracks)
		return -ENOMEM;
	r->track_count = (size_t)mov->track_count;
	for (i = 0; i < r->track_count; i++)
	{
		r->tracks[i].track = mov->tracks[i].tkhd.track_ID;
		r->tracks[i].timescale = mov->tracks[i].mdhd.timescale;
		r->tracks[i].watermark = 0;
	}
	return 0;
}

mov_live_reader_t* mov_live_reader_create(const void* init, size_t init_bytes, size_t max_bytes, uint32_t max_samples)
{
	mov_live_reader_t* r;
	struct mov_memory_buffer_t buffer;

	if (NULL == init || 0 == init_bytes || 0 == max_bytes || 0 == max_samples)
		return NULL;

	// copy the init segment: the parser keeps pointers into its input buffer
	r = (mov_live_reader_t*)calloc(1, sizeof(*r));
	if (NULL == r)
		return NULL;
	r->io_buffer = (uint8_t*)malloc(init_bytes ? init_bytes : 1);
	if (NULL == r->io_buffer)
	{
		free(r);
		return NULL;
	}
	memcpy(r->io_buffer, init, init_bytes);
	r->io_capacity = init_bytes;

	buffer.ptr = r->io_buffer;
	buffer.bytes = init_bytes;
	buffer.off = 0;
	buffer.capacity = init_bytes;
	buffer.maxsize = init_bytes;

	// parse the initialization segment exactly once, bounded to init_bytes
	r->base = mov_reader_create_internal(mov_memory_buffer(), &buffer, (uint64_t)init_bytes, 1);
	if (NULL == r->base)
	{
		free(r->io_buffer);
		free(r);
		return NULL;
	}
	r->parse = &r->base->mov;
	r->max_bytes = max_bytes;
	r->max_samples = max_samples;
	// the init-time io.param pointed at a stack buffer; point it back at the
	// persistent input state so nothing dangles between calls
	r->in.ptr = r->io_buffer;
	r->in.bytes = init_bytes;
	r->in.off = 0;
	r->in.capacity = init_bytes;
	r->in.maxsize = init_bytes;
	r->parse->io.param = &r->in;

	if (0 != mov_live_validate_init(r) || 0 != mov_live_tracks_build(r))
	{
		mov_live_reader_destroy(r);
		return NULL;
	}
	return r;
}

void mov_live_reader_destroy(mov_live_reader_t* r)
{
	size_t i, j;
	if (NULL == r)
		return;

	for (i = 0; i < r->track_count; i++)
	{
		for (j = 0; j < r->tracks[i].count; j++)
			mov_live_entry_release(&r->tracks[i].samples[j]);
		free(r->tracks[i].samples);
	}
	free(r->tracks);
	if (r->base)
		mov_reader_destroy(r->base);
	free(r->io_buffer);
	free(r);
}

/* ---- fragment parsing --------------------------------------------------- */

static void mov_live_reset_parser(mov_live_reader_t* r)
{
	int i;
	struct mov_t* mov = r->parse;
	mov->parse_flags = 0;
	mov->moof_count = 0;
	mov->moof_in_moof = 0;
	mov->moof_offset = mov->implicit_offset = 0;
	mov->moof_end = 0;
	for (i = 0; i < mov->track_count; i++)
	{
		struct mov_track_t* t = &mov->tracks[i];
		t->sample_count = 0;
		t->sample_offset = 0;
		t->fragment_traf_count = 0;
		t->fragment_started = 0;
		t->fragment_has_tfdt = 0;
		t->fragment_run_count = 0;
		t->fragment_first_run_offset = 1;
		t->fragment_efit = 0;
		t->tfdt_dts = 0;
	}
}

static int mov_live_check_traf(mov_live_reader_t* r)
{
	int i;
	struct mov_t* mov = r->parse;
	(void)r;
	for (i = 0; i < mov->track_count; i++)
	{
		struct mov_track_t* t = &mov->tracks[i];
		if (0 == t->fragment_traf_count)
			continue; // track may be absent from a fragment
		if (0 == (t->tfhd.flags & MOV_TFHD_FLAG_DEFAULT_BASE_IS_MOOF))
			return -EINVAL; // default-base-is-moof required
		if (t->tfhd.flags & MOV_TFHD_FLAG_BASE_DATA_OFFSET)
			return -EINVAL; // explicit base offsets are not allowed
		if (0 == t->sample_count)
			continue; // empty traf: no tfdt/run required
		if (0 == t->fragment_has_tfdt)
			return -EINVAL; // non-empty traf requires tfdt
		if (0 == t->fragment_run_count)
			return -EINVAL; // non-empty traf requires a run
		if (0 == t->fragment_first_run_offset)
			return -EINVAL; // first run needs an explicit trun offset
	}
	return 0;
}

static int mov_live_mdat_range(mov_live_reader_t* r, size_t bytes, uint64_t* mdat_start, uint64_t* mdat_end)
{
	uint64_t pos, size;
	uint32_t type;
	const uint8_t* p = r->in.ptr;

	if (r->parse->moof_end + 8 > bytes)
		return -EINVAL;
	pos = r->parse->moof_end;
	if (pos + 8 > bytes)
		return -EINVAL;
	size = ((uint64_t)p[pos] << 24) | ((uint64_t)p[pos + 1] << 16) | ((uint64_t)p[pos + 2] << 8) | p[pos + 3];
	type = ((uint32_t)p[pos + 4] << 24) | ((uint32_t)p[pos + 5] << 16) | ((uint32_t)p[pos + 6] << 8) | p[pos + 7];
	if (MOV_TAG('m', 'd', 'a', 't') != type)
		return -EINVAL;
	if (8 == size)
	{
		if (pos + 16 > bytes)
			return -EINVAL;
		size = ((uint64_t)p[pos + 8] << 56) | ((uint64_t)p[pos + 9] << 48)
			| ((uint64_t)p[pos + 10] << 40) | ((uint64_t)p[pos + 11] << 32)
			| ((uint64_t)p[pos + 12] << 24) | ((uint64_t)p[pos + 13] << 16)
			| ((uint64_t)p[pos + 14] << 8) | p[pos + 15];
		if (size < 16 || size > bytes - pos)
			return -EINVAL;
		*mdat_start = pos + 16;
		*mdat_end = pos + size;
	}
	else
	{
		if (size < 8 || size > bytes - pos)
			return -EINVAL;
		*mdat_start = pos + 8;
		*mdat_end = pos + size;
	}
	if (*mdat_end != bytes)
		return -EINVAL; // exactly one moof + one mdat, nothing trailing
	return 0;
}

struct mov_live_staged
{
	struct mov_live_sample_entry* entries;
	size_t count;
	size_t capacity;
	uint8_t* adopted; // entry payload moved into a queued plan
};

static void mov_live_staged_free(struct mov_live_staged* s, int committed)
{
	size_t i;
	for (i = 0; i < s->count; i++)
	{
		if (!committed || NULL == s->adopted || !s->adopted[i])
			free(s->entries[i].data);
	}
	free(s->entries);
	free(s->adopted);
	memset(s, 0, sizeof(*s));
}

static int mov_live_staged_add(struct mov_live_staged* s, const struct mov_live_sample_entry* e)
{
	struct mov_live_sample_entry* p;
	if (s->count == s->capacity)
	{
		size_t cap = s->capacity ? s->capacity * 2 : 16;
		p = (struct mov_live_sample_entry*)realloc(s->entries, cap * sizeof(*p));
		if (NULL == p)
			return -ENOMEM;
		s->entries = p;
		s->capacity = cap;
	}
	s->entries[s->count++] = *e;
	return 0;
}

struct mov_live_span { uint64_t start, end; };
static int mov_live_span_cmp(const void* a, const void* b)
{
	const struct mov_live_span* x = (const struct mov_live_span*)a;
	const struct mov_live_span* y = (const struct mov_live_span*)b;
	if (x->start < y->start) return -1;
	if (x->start > y->start) return 1;
	return 0;
}

static int mov_live_stage_fragment(mov_live_reader_t* r, size_t bytes, struct mov_live_staged* staged)
{
	int i, err;
	uint32_t k;
	uint64_t mdat_start, mdat_end;
	struct mov_t* mov = r->parse;
	struct mov_live_span* spans;
	size_t span_count;

	err = mov_live_mdat_range(r, bytes, &mdat_start, &mdat_end);
	if (0 != err)
		return err;

	for (i = 0; i < mov->track_count; i++)
	{
		struct mov_track_t* t = &mov->tracks[i];
		if (0 == t->fragment_traf_count)
			continue;
		for (k = 0; k < t->sample_count; k++)
		{
			struct mov_sample_t* smp = &t->samples[k];
			struct mov_live_sample_entry e;
			uint64_t dts, end;

			dts = (uint64_t)smp->dts;
			end = dts + smp->duration;
			if (smp->dts < 0 || smp->duration < 1 || end > (uint64_t)INT64_MAX)
				return -EINVAL;
			if (smp->pts < 0 || smp->pts > INT64_MAX)
				return -EINVAL;
			if (smp->offset < mdat_start || smp->offset > mdat_end)
				return -EINVAL;
			if (smp->bytes > mdat_end - smp->offset)
				return -EINVAL;

			memset(&e, 0, sizeof(e));
			e.track = t->tkhd.track_ID;
			e.timescale = t->mdhd.timescale;
			e.dts = dts;
			e.pts = smp->pts;
			e.duration = smp->duration;
			e.flags = smp->flags;
			e.bytes = smp->bytes;
			e.offset = smp->offset;
			if (smp->bytes > 0)
			{
				e.data = (uint8_t*)malloc(smp->bytes);
				if (NULL == e.data)
					return -ENOMEM;
				memcpy(e.data, r->in.ptr + smp->offset, smp->bytes);
			}
			if (0 != mov_live_staged_add(staged, &e))
			{
				free(e.data);
				return -ENOMEM;
			}
		}
	}

	// no two sample byte ranges may overlap within the fragment
	spans = staged->count ? (struct mov_live_span*)malloc(staged->count * sizeof(*spans)) : NULL;
	if (staged->count && NULL == spans)
		return -ENOMEM;
	for (i = 0, span_count = 0; i < (int)staged->count; i++)
	{
		if (staged->entries[i].bytes > 0)
		{
			spans[span_count].start = staged->entries[i].offset;
			spans[span_count].end = staged->entries[i].offset + staged->entries[i].bytes;
			span_count++;
		}
	}
	qsort(spans, span_count, sizeof(*spans), mov_live_span_cmp);
	for (i = 1; i < (int)span_count; i++)
	{
		if (spans[i].start < spans[i - 1].end)
		{
			free(spans);
			return -EINVAL; // overlapping sample ranges
		}
	}
	free(spans);
	return 0;
}

/* ---- merge planning ----------------------------------------------------- */

struct mov_live_plan
{
	int active;
	struct mov_live_sample_entry* out;
	size_t count;
	uint8_t* retained; // per old entry: survived (survivor or dedupe)
	uint8_t* owned; // per output entry: payload was adopted from staged
};

static size_t mov_live_plan_span(uint64_t* lo, uint64_t* hi,
	const struct mov_live_staged* staged, uint32_t track, size_t* first, size_t* count)
{
	size_t i, n;
	*first = staged->count;
	*count = 0;
	*lo = 0;
	*hi = 0;
	for (i = 0, n = 0; i < staged->count; i++)
	{
		if (staged->entries[i].track != track)
			continue;
		if (0 == n)
		{
			*first = i;
			*lo = staged->entries[i].dts;
			*hi = staged->entries[i].dts + staged->entries[i].duration;
		}
		else
		{
			uint64_t end = staged->entries[i].dts + staged->entries[i].duration;
			if (end > *hi)
				*hi = end;
		}
		n++;
	}
	*count = n;
	return n;
}

static int mov_live_plan_track(mov_live_reader_t* r, size_t ti, const struct mov_live_staged* staged, struct mov_live_plan* plan)
{
	struct mov_live_track* t = &r->tracks[ti];
	size_t first, new_count;
	uint64_t lo, hi;
	size_t i, j, k;
	size_t prefix = 0, suffix = 0;
	size_t out_count;
	struct mov_live_sample_entry* out;
	size_t* dedupe; // per new entry: old index or SIZE_MAX

	memset(plan, 0, sizeof(*plan));
	if (0 == mov_live_plan_span(&lo, &hi, staged, t->track, &first, &new_count))
		return 0; // track absent from this fragment

	// validate the new run: strictly increasing, positive duration, no overlap
	for (i = 0; i < new_count; i++)
	{
		const struct mov_live_sample_entry* e = &staged->entries[first + i];
		if (e->duration < 1)
			return -EINVAL;
		if (i > 0)
		{
			const struct mov_live_sample_entry* p = &staged->entries[first + i - 1];
			if (e->dts <= p->dts)
				return -EINVAL;
			if (e->dts < p->dts + p->duration)
				return -EINVAL;
		}
		if (e->dts < t->watermark)
		{
			// below the watermark: only an exact retransmission is accepted
			int found = 0;
			for (k = 0; k < t->count; k++)
			{
				if (mov_live_identical(&t->samples[k], e))
				{
					found = 1;
					break;
				}
			}
			if (!found)
				return -EINVAL;
		}
	}

	// every old sample overlapping [lo, hi) must be fully covered
	for (k = 0; k < t->count; k++)
	{
		struct mov_live_sample_entry* o = &t->samples[k];
		if (o->dts >= hi || o->dts + o->duration <= lo)
			continue;
		if (o->dts < lo || o->dts + o->duration > hi)
			return -EINVAL; // would split an old sample
	}
	for (k = 0; k < t->count; k++)
	{
		struct mov_live_sample_entry* o = &t->samples[k];
		if (o->dts + o->duration <= lo)
			prefix++;
		else if (o->dts >= hi)
			suffix++;
	}

	dedupe = (size_t*)malloc(new_count * sizeof(*dedupe));
	if (NULL == dedupe)
		return -ENOMEM;
	for (j = 0; j < new_count; j++)
	{
		dedupe[j] = SIZE_MAX;
		for (k = 0; k < t->count; k++)
		{
			if (mov_live_identical(&t->samples[k], &staged->entries[first + j]))
			{
				dedupe[j] = k;
				break;
			}
		}
	}

	// A new sample whose [dts, dts+duration) meets a surviving old sample
	// without matching it would form an overlapping queue; reject the whole
	// fragment rather than silently ordering it.  An exact duplicate outside
	// the rewritten span likewise has no place in the queue.
	for (j = 0; j < new_count; j++)
	{
		const struct mov_live_sample_entry* e = &staged->entries[first + j];
		if (dedupe[j] != SIZE_MAX)
		{
			const struct mov_live_sample_entry* o = &t->samples[dedupe[j]];
			int overlaps_span = !(o->dts >= hi || o->dts + o->duration <= lo);
			if (!overlaps_span)
			{
				free(dedupe);
				return -EINVAL; // duplicate retransmission of already queued data
			}
			continue;
		}
		for (k = 0; k < t->count; k++)
		{
			const struct mov_live_sample_entry* o = &t->samples[k];
			int overlaps_span = !(o->dts >= hi || o->dts + o->duration <= lo);
			if (overlaps_span)
				continue; // replaced sample, fully covered
			if (e->dts < o->dts + o->duration && o->dts < e->dts + e->duration)
			{
				free(dedupe);
				return -EINVAL;
			}
		}
	}

	out_count = prefix + new_count + suffix;
	out = (struct mov_live_sample_entry*)malloc((out_count ? out_count : 1) * sizeof(*out));
	plan->retained = (uint8_t*)calloc(t->count ? t->count : 1, 1);
	plan->owned = (uint8_t*)calloc(out_count ? out_count : 1, 1);
	if (NULL == out || NULL == plan->retained || NULL == plan->owned)
	{
		free(dedupe);
		free(out);
		free(plan->retained);
		free(plan->owned);
		memset(plan, 0, sizeof(*plan));
		return -ENOMEM;
	}

	i = 0;
	// prefix survivors
	for (k = 0; k < t->count; k++)
	{
		if (t->samples[k].dts + t->samples[k].duration <= lo)
		{
			out[i] = t->samples[k];
			plan->retained[k] = 1;
			i++;
		}
	}
	// new entries (dedupe to an identical old payload when possible)
	for (j = 0; j < new_count; j++)
	{
		if (dedupe[j] != SIZE_MAX)
		{
			out[i] = t->samples[dedupe[j]];
			plan->retained[dedupe[j]] = 1;
			// staged counterpart is not adopted; its payload is released later
		}
		else
		{
			out[i] = staged->entries[first + j];
			((struct mov_live_staged*)staged)->adopted[first + j] = 1;
			plan->owned[i] = 1;
		}
		i++;
	}
	// suffix survivors
	for (k = 0; k < t->count; k++)
	{
		if (t->samples[k].dts >= hi)
		{
			out[i] = t->samples[k];
			plan->retained[k] = 1;
			i++;
		}
	}

	free(dedupe);
	plan->active = 1;
	plan->out = out;
	plan->count = i;
	return 0;
}

/* ---- push --------------------------------------------------------------- */

static int mov_live_budget_ok(mov_live_reader_t* r, const struct mov_live_plan* plans)
{
	size_t ti, k;
	uint64_t bytes = 0;
	size_t samples = 0;
	for (ti = 0; ti < r->track_count; ti++)
	{
		struct mov_live_track* t = &r->tracks[ti];
		if (plans[ti].active)
		{
			for (k = 0; k < plans[ti].count; k++)
			{
				if (plans[ti].out[k].bytes > UINT64_MAX - bytes)
					return 0;
				bytes += plans[ti].out[k].bytes;
			}
			if (samples > SIZE_MAX - plans[ti].count)
				return 0;
			samples += plans[ti].count;
		}
		else
		{
			for (k = 0; k < t->count; k++)
			{
				if (t->samples[k].bytes > UINT64_MAX - bytes)
					return 0;
				bytes += t->samples[k].bytes;
			}
			if (samples > SIZE_MAX - t->count)
				return 0;
			samples += t->count;
		}
	}
	return bytes <= r->max_bytes && samples <= (size_t)r->max_samples;
}

static void mov_live_plan_free(struct mov_live_plan* plan)
{
	free(plan->out);
	free(plan->retained);
	free(plan->owned);
	memset(plan, 0, sizeof(*plan));
}

static void mov_live_commit(mov_live_reader_t* r, struct mov_live_plan* plans)
{
	size_t ti, k;
	uint64_t bytes = 0;
	size_t samples = 0;
	for (ti = 0; ti < r->track_count; ti++)
	{
		struct mov_live_track* t = &r->tracks[ti];
		if (plans[ti].active)
		{
			struct mov_live_sample_entry* old = t->samples;
			size_t old_count = t->count;
			t->samples = plans[ti].out;
			t->count = plans[ti].count;
			t->capacity = plans[ti].count;
			plans[ti].out = NULL; // ownership moved
			for (k = 0; k < old_count; k++)
			{
				if (plans[ti].retained[k])
					continue;
				mov_live_entry_release(&old[k]);
			}
			free(old);
		}
		for (k = 0; k < t->count; k++)
		{
			bytes += t->samples[k].bytes;
			samples++;
		}
	}
	r->used_bytes = bytes;
	r->used_samples = samples;
}

int mov_live_reader_push(mov_live_reader_t* r, const void* fragment, size_t bytes)
{
	int i, err;
	struct mov_live_plan plans[2];

	if (NULL == r)
		return -EINVAL;
	if (r->finished)
		return -EPERM;
	if (NULL == fragment || bytes < 8)
		return -EINVAL;

	mov_live_reset_parser(r);
	// fragment inputs are read through a private copy so the parser never
	// retains pointers into caller memory
	if (bytes > r->io_capacity)
	{
		uint8_t* p = (uint8_t*)realloc(r->io_buffer, bytes);
		if (NULL == p)
			return -ENOMEM;
		r->io_buffer = p;
		r->io_capacity = bytes;
	}
	memcpy(r->io_buffer, fragment, bytes);
	r->in.ptr = r->io_buffer;
	r->in.bytes = bytes;
	r->in.off = 0;
	r->in.capacity = bytes;
	r->in.maxsize = bytes;
	r->parse->io.param = &r->in;
	r->base->root.size = bytes;

	if (0 != mov_reader_box(r->parse, &r->base->root) || mov_buffer_error(&r->parse->io))
		return -EINVAL;
	if (1 != r->parse->moof_count || 0 != r->parse->moof_offset)
		return -EINVAL; // exactly one moof at offset 0
	if (0 != mov_live_check_traf(r))
		return -EINVAL;

	{
		struct mov_live_staged staged;
		memset(&staged, 0, sizeof(staged));
		err = mov_live_stage_fragment(r, bytes, &staged);
		if (0 == err && staged.count > 0)
		{
			staged.adopted = (uint8_t*)calloc(staged.count, 1);
			if (NULL == staged.adopted)
				err = -ENOMEM;
		}
		if (0 != err)
		{
			mov_live_staged_free(&staged, 0);
			return err;
		}

		memset(plans, 0, sizeof(plans));
		for (i = 0; i < (int)r->track_count && 0 == err; i++)
			err = mov_live_plan_track(r, (size_t)i, &staged, &plans[i]);
		if (0 == err && !mov_live_budget_ok(r, plans))
			err = -EINVAL;
		if (0 != err)
		{
			for (i = 0; i < (int)r->track_count; i++)
				mov_live_plan_free(&plans[i]);
			mov_live_staged_free(&staged, 0);
			return err;
		}

		mov_live_commit(r, plans);
		for (i = 0; i < (int)r->track_count; i++)
			mov_live_plan_free(&plans[i]);
		mov_live_staged_free(&staged, 1);
	}
	return 0;
}

/* ---- advance ------------------------------------------------------------ */

int mov_live_reader_advance(mov_live_reader_t* r, const mov_live_watermark_t* marks, size_t count)
{
	size_t i, j;
	if (NULL == r)
		return -EINVAL;
	if (r->finished)
		return -EPERM;
	if (0 == count)
		return 0;
	if (NULL == marks)
		return -EINVAL;

	// validate the whole call first so it is atomic
	for (i = 0; i < count; i++)
	{
		struct mov_live_track* t = mov_live_find_track(r, marks[i].track);
		if (NULL == t)
			return -EINVAL;
		if (marks[i].dts < t->watermark)
			return -EINVAL; // watermarks are monotonic
		for (j = 0; j < i; j++)
		{
			if (marks[j].track == marks[i].track)
				return -EINVAL; // duplicate track
		}
	}

	for (i = 0; i < count; i++)
	{
		struct mov_live_track* t = mov_live_find_track(r, marks[i].track);
		t->watermark = marks[i].dts;
	}
	return 0;
}

/* ---- pull --------------------------------------------------------------- */

static int mov_live_releasable(mov_live_reader_t* r, const struct mov_live_sample_entry* e)
{
	size_t k;
	if (r->finished)
		return 1;
	for (k = 0; k < r->track_count; k++)
	{
		struct mov_live_track* t = &r->tracks[k];
		// e.dts/e.timescale < t->watermark/t->timescale, exactly
		if (mov_live_mul_cmp(e->dts, t->timescale, t->watermark, e->timescale) >= 0)
			return 0;
	}
	return 1;
}

int mov_live_reader_pull(mov_live_reader_t* r, mov_live_reader_onread onread, void* opaque)
{
	struct mov_live_track* best_track = NULL;
	size_t ti;
	struct mov_live_sample_entry* e;
	mov_live_sample_t out;
	int rc;

	if (NULL == r || NULL == onread)
		return -EINVAL;

	// choose the globally earliest releasable sample (ties: smaller track ID)
	for (ti = 0; ti < r->track_count; ti++)
	{
		struct mov_live_track* t = &r->tracks[ti];
		if (0 == t->count)
			continue;
		e = &t->samples[0];
		if (!mov_live_releasable(r, e))
			continue;
		if (NULL == best_track)
		{
			best_track = t;
			continue;
		}
		{
			int c = mov_live_time_cmp(e, &best_track->samples[0]);
			if (c < 0 || (0 == c && t->track < best_track->track))
				best_track = t;
		}
	}
	if (NULL == best_track)
		return 0; // nothing releasable

	e = &best_track->samples[0];
	memset(&out, 0, sizeof(out));
	out.track = e->track;
	out.timescale = e->timescale;
	out.dts = e->dts;
	out.pts = e->pts;
	out.duration = e->duration;
	out.flags = e->flags;
	out.data = e->data;
	out.bytes = e->bytes;

	rc = onread(opaque, &out);
	if (0 != rc)
		return rc; // sample not consumed; retry sees the same data

	// consume exactly this sample
	{
		size_t remaining = best_track->count - 1;
		uint32_t nbytes = (uint32_t)e->bytes;
		mov_live_entry_release(e);
		if (remaining > 0)
			memmove(&best_track->samples[0], &best_track->samples[1],
				remaining * sizeof(best_track->samples[0]));
		best_track->count = remaining;
		if (r->used_samples > 0)
			r->used_samples--;
		if (r->used_bytes >= nbytes)
			r->used_bytes -= nbytes;
	}
	return 1;
}

/* ---- finish ------------------------------------------------------------- */

int mov_live_reader_finish(mov_live_reader_t* r)
{
	if (NULL == r)
		return -EINVAL;
	r->finished = 1; // removes every watermark barrier for pull()
	return 0;
}
