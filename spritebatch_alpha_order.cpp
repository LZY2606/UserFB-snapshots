/*
	cute_spritebatch ordered alpha mode.

	Order-preserving texture batch compression for source-over alpha passes
	(fog layers, decals, foreground sprites). See "Ordered alpha mode" in
	cute_spritebatch.h for the full documentation of the contract.

	The reorder below is a linear extension of a partial order: sprite j must
	stay behind every earlier sprite i whose conservative device-pixel coverage
	rect overlaps j's. Any pair that cannot cover the same output pixel may be
	reordered freely, which is what allows texture batches to be compressed.
	Batching keys are the final texture handles resolved by `spritebatch_flush`
	(the exact handles and uvs handed to `submit_batch_fn`), never `image_id`s,
	so atlas repacking done by `spritebatch_defrag` is always accounted for.
*/

#include "cute_spritebatch.h"
#include <string.h>

static int spritebatch_ordered_extents_overlap(const spritebatch_ordered_extent_t* a, const spritebatch_ordered_extent_t* b)
{
	// Half-open rects: merely touching edges do not count as overlap.
	return a->min_x < b->max_x && b->min_x < a->max_x &&
	       a->min_y < b->max_y && b->min_y < a->max_y;
}

// Submits [lo, hi) in submission order, merging only already-adjacent runs of
// the same texture. Used as a correctness-preserving fallback if the scratch
// allocations for the reordering pass fail.
static int spritebatch_ordered_submit_as_is(spritebatch_t* sb, int lo, int hi)
{
	int batches = 0;
	int i = lo;
	while (i < hi)
	{
		int j = i + 1;
		while (j < hi && sb->sprites[j].texture_id == sb->sprites[i].texture_id) ++j;
		int w, h;
		spritebatch_internal_texture_dims(sb, sb->sprites[i].image_id, &w, &h);
		sb->batch_callback(sb->sprites + i, j - i, w, h, sb->udata);
		++batches;
		i = j;
	}
	return batches;
}

// Reorders the barrier-free range [lo, hi) to compress texture batches, while
// preserving the relative order of every pair of sprites whose coverage
// extents overlap (directly or transitively).
static int spritebatch_ordered_flush_range(spritebatch_t* sb, int lo, int hi)
{
	int n = hi - lo;
	if (n <= 0) return 0;

	spritebatch_sprite_t* sprites = sb->sprites + lo;
	spritebatch_ordered_meta_t* meta = sb->sprites_meta + lo;

	int* indegree = (int*)SPRITEBATCH_MALLOC(sizeof(int) * n, sb->mem_ctx);
	unsigned char* emitted = (unsigned char*)SPRITEBATCH_MALLOC(n, sb->mem_ctx);
	spritebatch_sprite_t* scratch = (spritebatch_sprite_t*)SPRITEBATCH_MALLOC(sizeof(spritebatch_sprite_t) * n, sb->mem_ctx);
	if (!indegree || !emitted || !scratch)
	{
		if (indegree) SPRITEBATCH_FREE(indegree, sb->mem_ctx);
		if (emitted) SPRITEBATCH_FREE(emitted, sb->mem_ctx);
		if (scratch) SPRITEBATCH_FREE(scratch, sb->mem_ctx);
		return spritebatch_ordered_submit_as_is(sb, lo, hi);
	}
	SPRITEBATCH_MEMSET(emitted, 0, n);

	// Direct occlusion dependencies: j may not be emitted before any earlier
	// sprite whose extent overlaps j's. Indirect (transitive) occlusion
	// predecessors are respected automatically, since they must be emitted
	// before anything that depends on them.
	for (int j = 0; j < n; ++j)
	{
		int d = 0;
		for (int i = 0; i < j; ++i)
			if (spritebatch_ordered_extents_overlap(&meta[i].extent, &meta[j].extent)) ++d;
		indegree[j] = d;
	}

	int batches = 0;
	int done = 0;
	while (done < n)
	{
		// The first unscheduled sprite anchors the next batch. All of its
		// occlusion predecessors have already been emitted, so it is ready.
		int first = 0;
		while (emitted[first]) ++first;
		SPRITEBATCH_U64 texture_id = sprites[first].texture_id;
		int run_lo = done;

		// Pull every ready sprite sharing the anchor's final texture handle
		// forward into the batch. A single in-order pass is enough: when a
		// sprite is visited, all of its possible predecessors were visited
		// earlier in the pass, so its indegree is already final for this pass.
		for (int j = first; j < n; ++j)
		{
			if (emitted[j] || indegree[j] || sprites[j].texture_id != texture_id) continue;
			emitted[j] = 1;
			scratch[done++] = sprites[j];
			for (int k = j + 1; k < n; ++k)
			{
				if (!emitted[k] && spritebatch_ordered_extents_overlap(&meta[j].extent, &meta[k].extent))
					--indegree[k];
			}
		}

		int w, h;
		spritebatch_internal_texture_dims(sb, scratch[run_lo].image_id, &w, &h);
		sb->batch_callback(scratch + run_lo, done - run_lo, w, h, sb->udata);
		++batches;
	}

	SPRITEBATCH_FREE(scratch, sb->mem_ctx);
	SPRITEBATCH_FREE(emitted, sb->mem_ctx);
	SPRITEBATCH_FREE(indegree, sb->mem_ctx);
	return batches;
}

// Ordered alpha mode replacement for the sort + batch loop in
// `spritebatch_flush`. Installed on `spritebatch_t::ordered_submit` by
// `spritebatch_set_ordered_alpha_mode`.
static int spritebatch_ordered_submit(spritebatch_t* sb)
{
	int batches = 0;
	int segment_lo = 0;
	for (int i = 0; i < sb->sprite_count; ++i)
	{
		int flags = sb->sprites_meta[i].flags;
		if (flags == SPRITEBATCH_ORDERED_NONE) continue;

		// Barriers are submitted exactly in place: nothing on either side of
		// a barrier is swapped, and batches never merge across one.
		batches += spritebatch_ordered_flush_range(sb, segment_lo, i);
		if (flags == SPRITEBATCH_ORDERED_BARRIER_SPRITE)
		{
			int w, h;
			spritebatch_internal_texture_dims(sb, sb->sprites[i].image_id, &w, &h);
			sb->batch_callback(sb->sprites + i, 1, w, h, sb->udata);
			++batches;
		}
		segment_lo = i + 1;
	}
	batches += spritebatch_ordered_flush_range(sb, segment_lo, sb->sprite_count);
	return batches;
}

void spritebatch_set_ordered_alpha_mode(spritebatch_t* sb, int enabled)
{
	sb->ordered_submit = enabled ? spritebatch_ordered_submit : (int (*)(spritebatch_t*))0;
}

void spritebatch_push_ordered(spritebatch_t* sb, spritebatch_sprite_t sprite, spritebatch_ordered_extent_t extent)
{
	spritebatch_internal_sprite_t s;
	if (!spritebatch_internal_fill_internal_sprite(sb, sprite, &s)) return;
	s.ordered_flags = SPRITEBATCH_ORDERED_NONE;
	s.extent = extent;
	spritebatch_internal_append_sprite(sb, s);
}

void spritebatch_push_ordered_barrier(spritebatch_t* sb, spritebatch_sprite_t sprite)
{
	spritebatch_internal_sprite_t s;
	if (!spritebatch_internal_fill_internal_sprite(sb, sprite, &s)) return;
	s.ordered_flags = SPRITEBATCH_ORDERED_BARRIER_SPRITE;
	s.extent.min_x = 0;
	s.extent.min_y = 0;
	s.extent.max_x = 0;
	s.extent.max_y = 0;
	spritebatch_internal_append_sprite(sb, s);
}

void spritebatch_push_barrier(spritebatch_t* sb)
{
	spritebatch_sprite_t empty;
	memset(&empty, 0, sizeof(empty));
	spritebatch_internal_sprite_t s;
	if (!spritebatch_internal_fill_internal_sprite(sb, empty, &s)) return;
	s.ordered_flags = SPRITEBATCH_ORDERED_BARRIER_MARKER;
	s.extent.min_x = 0;
	s.extent.min_y = 0;
	s.extent.max_x = 0;
	s.extent.max_y = 0;
	spritebatch_internal_append_sprite(sb, s);
}
