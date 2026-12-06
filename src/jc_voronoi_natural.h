// Copyright (c) 2026 task environment
// For the MIT license of the bundled jc_voronoi library, see LICENSE.

#ifndef JC_VORONOI_NATURAL_H
#define JC_VORONOI_NATURAL_H

// Natural-neighbour (Sibson) interpolation weights built on top of the
// bundled jc_voronoi diagram generator.
//
// The point set and the clipping rectangle are supplied once to
// jcv_natural_create(). The returned owning object keeps the original
// Voronoi diagram and the identity (input index and polygon) of every
// original cell alive for the lifetime of the object.
//
// For every query position q, the implementation temporarily inserts q into
// a copy of the site set, generates one additional Voronoi diagram and takes
// q's new cell Q. The weight of original site i is the area of
// Q intersect the original cell of site i divided by the total area of Q:
//
//     w_i(q) = area(Q /\\ P_i) / area(Q)
//
// Only sites with a non-zero overlap are reported, ordered by ascending
// original input index. The weights are the Sibson natural-neighbour
// coordinates: they are non-negative, sum to one and vary continuously as q
// crosses Voronoi edges or four-way (cocircular) vertices. The same weights
// can therefore be reused to blend any per-site attribute (colour, ...).
//
// Support is only claimed when the inserted cell Q lies completely inside the
// clipping rectangle. If Q touches the rectangle (or q is outside it and is
// pruned), jcv_natural_weights() returns 0 and the caller's output array and
// *count are left untouched, so a caller near the boundary can fall back to
// another strategy. A query that is bit-for-bit equal to an original site
// returns the single weight { site = that index, weight = 1 }.

#include "jc_voronoi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct jcv_natural jcv_natural;

typedef struct jcv_natural_weight_
{
    int     site;    // Original input index of the contributing site
    double  weight;  // Share of the inserted query cell, in [0, 1]
} jcv_natural_weight;

// Creates the owning query object for count sites in points[] and the given
// clipping rectangle.
//
// Requirements (all checked, failure returns NULL):
//   * points != NULL, rect != NULL and count >= 3;
//   * rect is finite and non-degenerate (min.x < max.x, min.y < max.y);
//   * every point is finite, pairwise distinct (exact coordinate equality)
//     and strictly inside the rectangle (min < p < max on both axes);
//   * the point set contains at least three non-collinear sites.
//
// The object owns its own copy of the points and of the generated diagram;
// the caller may release points/rect immediately after the call.
// Returns NULL when the arguments are invalid or allocation / diagram
// generation fails.
jcv_natural* jcv_natural_create(const jcv_point* points, int count, const jcv_rect* rect);

// Releases the object and everything it owns. NULL is accepted.
void jcv_natural_destroy(jcv_natural* natural);

// Computes the natural-neighbour weights for query q.
//
// On success returns 1, writes at most capacity entries into weights[] and
// stores the number of reported (non-zero, input-ordered) weights in *count.
//
// On failure returns 0 and leaves weights[0..capacity-1] and *count exactly
// as they were before the call. Failure covers: invalid object/count pointer,
// NULL output storage with positive capacity, non-finite q, capacity too
// small for the result, or an inserted query cell that touches (or falls
// outside) the clipping rectangle.
//
// When q equals an original site coordinate exactly, the call succeeds with
// one weight of 1.0 for that site (subject to capacity >= 1).
int jcv_natural_weights(const jcv_natural* natural, jcv_point q,
                        jcv_natural_weight* weights, int capacity, int* count);

#ifdef __cplusplus
}
#endif

#endif // JC_VORONOI_NATURAL_H
