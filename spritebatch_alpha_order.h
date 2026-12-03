/*
	spritebatch_alpha_order.h - ordered alpha batching mode for cute_spritebatch.h

	An explicit opt-in mode for 2D passes (fog layers, decals, foreground sprites)
	that blend with source-over and arrive already sorted the way the artist wants.
	Plain texture sorting would recolor overlapping translucent sprites, so this
	mode instead compresses texture batches only where sprites are allowed to
	swap, and preserves the original relative order of any two sprites whose
	coverage may touch the same output pixel.

	Usage:

		spritebatch_alpha_order_t* ao = spritebatch_alpha_order_create(&sb);

		// For each sprite, in draw order, supply a half-open device-pixel
		// coverage rect [x0,x1) x [y0,y1). The rect must conservatively contain
		// every pixel the sprite may write, including rotation, mirroring and
		// sampling edges, computed with the same transform and clipping the
		// submit callback will apply. The library never guesses how geom is
		// projected to device space; over-estimating the rect only reduces
		// batching, never correctness.
		spritebatch_alpha_order_push(ao, sprite, coverage, 0);

		// If a caller cannot guarantee a sprite's coverage, it must either
		// mark the sprite as a barrier (submitted in place, nothing reorders
		// across it) or submit an explicit barrier command between sprites.
		spritebatch_alpha_order_push(ao, sprite, coverage, SPRITEBATCH_ALPHA_ORDER_BARRIER);
		spritebatch_alpha_order_barrier(ao);

		int batch_count = spritebatch_alpha_order_flush(ao);
		spritebatch_alpha_order_destroy(ao);

	Batching decisions are made with the texture handle and uvs that flush
	actually hands to the batch callback (resolved against the post-defrag
	atlas state), never with image ids that defrag may later repack. The old
	`sprites_sorter_callback` path in `spritebatch_flush` is untouched and
	keeps its existing behavior.

	Currently supports the default quad geometry (SPRITEBATCH_SPRITE_GEOMETRY
	left at its default) with regular source-over alpha in a single pass.
*/

#ifndef SPRITEBATCH_ALPHA_ORDER_H
#define SPRITEBATCH_ALPHA_ORDER_H

#include "cute_spritebatch.h"

#ifdef __cplusplus
extern "C" {
#endif

// Half-open device-pixel coverage rectangle: [x0, x1) x [y0, y1).
// Two sprites whose rects intersect (share at least one pixel) keep their
// original relative order; sprites with disjoint rects may be reordered to
// compress texture batches.
typedef struct spritebatch_alpha_rect_t
{
	int x0, y0;
	int x1, y1;
} spritebatch_alpha_rect_t;

typedef struct spritebatch_alpha_order_t spritebatch_alpha_order_t;

// Flag for `spritebatch_alpha_order_push`: marks the sprite itself as a barrier.
// The sprite is submitted in place as its own batch; commands before and after
// it are never swapped and no batching crosses it.
#define SPRITEBATCH_ALPHA_ORDER_BARRIER 1

spritebatch_alpha_order_t* spritebatch_alpha_order_create(spritebatch_t* sb);
void spritebatch_alpha_order_destroy(spritebatch_alpha_order_t* ao);

// Pushes a sprite in draw order together with its conservative half-open
// device-pixel coverage rect. `flags` accepts SPRITEBATCH_ALPHA_ORDER_BARRIER.
void spritebatch_alpha_order_push(spritebatch_alpha_order_t* ao, spritebatch_sprite_t sprite, spritebatch_alpha_rect_t coverage, int flags);

// Submits an explicit barrier command. Nothing is drawn; commands before and
// after the barrier are never swapped and no batching crosses it.
void spritebatch_alpha_order_barrier(spritebatch_alpha_order_t* ao);

// Resolves final texture handles/uvs, reorders within the allowed windows to
// compress texture batches, and reports batches through the spritebatch's
// `submit_batch_fn` callback. Returns the number of batches submitted.
int spritebatch_alpha_order_flush(spritebatch_alpha_order_t* ao);

// Drops all pushed sprites without submitting anything.
void spritebatch_alpha_order_clear(spritebatch_alpha_order_t* ao);

#ifdef __cplusplus
}
#endif

#endif // SPRITEBATCH_ALPHA_ORDER_H
