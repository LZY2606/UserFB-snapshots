/*
	spritebatch_alpha_order.cpp - ordered alpha batching mode for cute_spritebatch.h

	See spritebatch_alpha_order.h for the API contract. This translation unit is
	also the single SPRITEBATCH_IMPLEMENTATION unit for cute_spritebatch.h, so
	it can resolve final texture handles/uvs against the internal atlas state at
	flush time (after any defrag repacking) instead of trusting image ids.

	Ordering algorithm: pushed sprites form a sequence split into segments by
	barriers (explicit barrier commands, or sprites flagged as barriers). Within
	a segment a greedy pass builds batches in submission order: each sprite joins
	the newest batch carrying its resolved texture handle, provided every sprite
	currently after that batch has a coverage rect disjoint from the new sprite's
	rect. Joining appends the sprite after the batch's existing members, so
	overlaps inside the target batch are irrelevant; and a sprite is only moved
	left past sprites it cannot overlap, which preserves the relative order of
	every potentially overlapping pair (directly, and therefore transitively).
	Barriers flush the current segment: barrier sprites are emitted in place as
	singleton batches, and no batching ever crosses a barrier.
*/

#define SPRITEBATCH_IMPLEMENTATION
#include "cute_spritebatch.h"
#include "spritebatch_alpha_order.h"

#include <vector>

typedef struct spritebatch_alpha_pending_t
{
	spritebatch_sprite_t sprite;
	spritebatch_alpha_rect_t rect;
	int flags;
	int is_barrier; // explicit barrier command, carries no sprite
} spritebatch_alpha_pending_t;

struct spritebatch_alpha_order_t
{
	spritebatch_t* sb;
	std::vector<spritebatch_alpha_pending_t> pending;
	std::vector<spritebatch_sprite_t> resolved;
	std::vector<spritebatch_alpha_rect_t> rects;
	std::vector<spritebatch_sprite_t> emit;
};

spritebatch_alpha_order_t* spritebatch_alpha_order_create(spritebatch_t* sb)
{
	spritebatch_alpha_order_t* ao = new spritebatch_alpha_order_t();
	ao->sb = sb;
	return ao;
}

void spritebatch_alpha_order_destroy(spritebatch_alpha_order_t* ao)
{
	delete ao;
}

void spritebatch_alpha_order_clear(spritebatch_alpha_order_t* ao)
{
	ao->pending.clear();
}

void spritebatch_alpha_order_push(spritebatch_alpha_order_t* ao, spritebatch_sprite_t sprite, spritebatch_alpha_rect_t coverage, int flags)
{
#ifdef SPRITEBATCH_SPRITE_GEOMETRY_DEFAULT
	// Mirror spritebatch_internal_fill_internal_sprite so the geometry matches
	// what the regular push path would have produced.
	spritebatch_t* sb = ao->sb;
	sprite.geom.sx = sprite.geom.sx + (sb->atlas_use_border_pixels ? (sprite.geom.sx / (float)sprite.w) * 2.0f : 0);
	sprite.geom.sy = sprite.geom.sy + (sb->atlas_use_border_pixels ? (sprite.geom.sy / (float)sprite.h) * 2.0f : 0);
#endif
	spritebatch_alpha_pending_t p;
	p.sprite = sprite;
	p.rect = coverage;
	p.flags = flags;
	p.is_barrier = 0;
	ao->pending.push_back(p);
}

void spritebatch_alpha_order_barrier(spritebatch_alpha_order_t* ao)
{
	spritebatch_alpha_pending_t p;
	SPRITEBATCH_MEMSET(&p.sprite, 0, sizeof(p.sprite));
	p.rect.x0 = p.rect.y0 = p.rect.x1 = p.rect.y1 = 0;
	p.flags = 0;
	p.is_barrier = 1;
	ao->pending.push_back(p);
}

static int spritebatch_alpha_rects_overlap(spritebatch_alpha_rect_t a, spritebatch_alpha_rect_t b)
{
	// Half-open rects: touching edges do not count as overlapping.
	return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

// Resolves the texture handle and uvs exactly the way
// spritebatch_internal_push_sprite would, so batching keys on the handle that
// flush actually hands to the callback (post-defrag), never on the image id.
static void spritebatch_alpha_resolve(spritebatch_t* sb, const spritebatch_sprite_t* in, spritebatch_sprite_t* out)
{
	*out = *in;

	spritebatch_internal_premade_sprite_t* premade = spritebatch_internal_premade_sprite(sb, in->image_id, out);
	if (!premade)
	{
		void* atlas_ptr = spritebatch_map_find(&sb->sprites_to_atlases, in->image_id);
		if (atlas_ptr)
		{
			spritebatch_internal_atlas_t* atlas = *(spritebatch_internal_atlas_t**)atlas_ptr;
			out->texture_id = atlas->texture_id;

			spritebatch_internal_texture_t* tex = (spritebatch_internal_texture_t*)spritebatch_map_find(&atlas->sprites_to_textures, in->image_id);
			SPRITEBATCH_ASSERT(tex);
			tex->timestamp = 0;
			out->w = tex->w;
			out->h = tex->h;

			float dx = tex->maxx - tex->minx;
			float dy = tex->maxy - tex->miny;
			out->minx = dx * out->minx + tex->minx;
			out->miny = dy * out->miny + tex->miny;
			out->maxx = dx * out->maxx + tex->minx;
			out->maxy = dy * out->maxy + tex->miny;
		}
		else
		{
			spritebatch_internal_lonely_sprite(sb, in->image_id, in->w, in->h, out, 0);
		}
	}
}

// Mirrors the per-batch w/h lookup in spritebatch_flush.
static void spritebatch_alpha_batch_dims(spritebatch_t* sb, SPRITEBATCH_U64 image_id, int* w, int* h)
{
	spritebatch_internal_premade_sprite_t* premade = (spritebatch_internal_premade_sprite_t*)spritebatch_map_find(&sb->sprites_to_premades, image_id);
	if (premade)
	{
		*w = premade->atlas_w;
		*h = premade->atlas_h;
		return;
	}

	void* atlas_ptr = spritebatch_map_find(&sb->sprites_to_atlases, image_id);
	if (atlas_ptr)
	{
		*w = sb->atlas_width_in_pixels;
		*h = sb->atlas_height_in_pixels;
		return;
	}

	spritebatch_internal_lonely_texture_t* tex = (spritebatch_internal_lonely_texture_t*)spritebatch_map_find(&sb->sprites_to_lonely_textures, image_id);
	SPRITEBATCH_ASSERT(tex);
	*w = tex->w;
	*h = tex->h;
	if (sb->atlas_use_border_pixels)
	{
		*w += 2;
		*h += 2;
	}
}

int spritebatch_alpha_order_flush(spritebatch_alpha_order_t* ao)
{
	spritebatch_t* sb = ao->sb;
	int n = (int)ao->pending.size();
	if (!n) return 0;

	// Mirror spritebatch_flush: patch up any missing lonely textures that may
	// have come from atlases decaying and whatnot.
	int texture_count = spritebatch_map_count(&sb->sprites_to_lonely_textures);
	spritebatch_internal_lonely_texture_t* lonely_textures = (spritebatch_internal_lonely_texture_t*)spritebatch_map_items(&sb->sprites_to_lonely_textures);
	for (int i = 0; i < texture_count; ++i)
	{
		spritebatch_internal_lonely_texture_t* lonely = lonely_textures + i;
		if (lonely->texture_id == ~0)
			lonely->texture_id = spritebatch_internal_generate_texture_handle(sb, lonely->image_id, lonely->w, lonely->h);
	}

	// Resolve the handles/uvs that will actually be handed to the callback.
	ao->resolved.resize(n);
	ao->rects.resize(n);
	ao->emit.resize(n);
	for (int i = 0; i < n; ++i)
	{
		ao->rects[i] = ao->pending[i].rect;
		if (!ao->pending[i].is_barrier)
			spritebatch_alpha_resolve(sb, &ao->pending[i].sprite, &ao->resolved[i]);
	}

	struct batch_t
	{
		SPRITEBATCH_U64 texture;
		std::vector<int> sprites; // indices into ao->resolved, in submission order
	};

	std::vector<batch_t> segment;
	int submitted = 0;

	auto emit_batch = [&](const batch_t& bat)
	{
		int m = (int)bat.sprites.size();
		for (int k = 0; k < m; ++k) ao->emit[k] = ao->resolved[bat.sprites[k]];
		int w = 0, h = 0;
		spritebatch_alpha_batch_dims(sb, ao->resolved[bat.sprites[0]].image_id, &w, &h);
		sb->batch_callback(ao->emit.data(), m, w, h, sb->udata);
		++submitted;
	};

	auto flush_segment = [&]()
	{
		for (size_t k = 0; k < segment.size(); ++k) emit_batch(segment[k]);
		segment.clear();
	};

	for (int i = 0; i < n; ++i)
	{
		const spritebatch_alpha_pending_t* p = &ao->pending[i];

		if (p->is_barrier)
		{
			// Explicit barrier: commands before and after it never swap.
			flush_segment();
			continue;
		}

		if (p->flags & SPRITEBATCH_ALPHA_ORDER_BARRIER)
		{
			// Barrier sprite: submitted in place as its own batch.
			flush_segment();
			batch_t single;
			single.texture = ao->resolved[i].texture_id;
			single.sprites.push_back(i);
			emit_batch(single);
			continue;
		}

		SPRITEBATCH_U64 texture = ao->resolved[i].texture_id;

		// Find the newest batch with the same resolved handle that this sprite
		// can join without crossing any sprite it may overlap. Overlapping the
		// target batch's own members is fine (the sprite lands after them);
		// overlapping anything in between is not.
		int join = -1;
		for (int b = (int)segment.size() - 1; b >= 0; --b)
		{
			if (segment[b].texture == texture) { join = b; break; }
			int blocked = 0;
			for (size_t k = 0; k < segment[b].sprites.size(); ++k)
			{
				if (spritebatch_alpha_rects_overlap(ao->rects[segment[b].sprites[k]], ao->rects[i]))
				{
					blocked = 1;
					break;
				}
			}
			if (blocked) break;
		}

		if (join >= 0)
		{
			segment[join].sprites.push_back(i);
		}
		else
		{
			batch_t bat;
			bat.texture = texture;
			bat.sprites.push_back(i);
			segment.push_back(bat);
		}
	}
	flush_segment();

	ao->pending.clear();
	return submitted;
}
