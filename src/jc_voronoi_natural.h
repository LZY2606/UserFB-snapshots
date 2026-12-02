// Natural neighbor (Sibson) interpolation weights on top of jc_voronoi.
//
// A jcv_natural object owns a Voronoi diagram built once from a fixed point
// set and a clipping rectangle. For a query position q it hypothetically
// inserts q into that diagram: the cell q would get is intersected with the
// original cells, and each site's share of the new cell's area is returned as
// that site's weight. The weights are continuous in q, sum to 1, reproduce
// affine functions of the site coordinates exactly, and can be reused to
// blend any per-site attribute.
//
// Only queries whose inserted cell lies completely inside the clipping
// rectangle are supported. If the inserted cell would touch the rectangle,
// jcv_natural_weights reports no support instead of normalizing clipped-away
// area, so callers near the real boundary can pick another strategy.

#ifndef JC_VORONOI_NATURAL_H
#define JC_VORONOI_NATURAL_H

#include "jc_voronoi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct jcv_natural_ jcv_natural;

typedef struct jcv_natural_weight_
{
    int    site;    // Index into the original input point array
    double weight;  // Share of the inserted cell's area, in (0, 1]
} jcv_natural_weight;

// Creates an owning query object from a point set and its clipping rectangle.
// Requires at least 3 sites that are finite, pairwise distinct, not all
// collinear, and strictly inside the rectangle; the rectangle must be finite
// and non-degenerate. Returns NULL on any invalid input or on allocation
// failure.
jcv_natural* jcv_natural_create( const jcv_point* points, int count, const jcv_rect* rect );

// Releases the query object and the diagram it owns. NULL is accepted.
void jcv_natural_destroy( jcv_natural* natural );

// Computes the natural neighbor weights of q.
//
// On success returns 1, writes up to capacity entries (sites with non-zero
// weight, ordered by ascending input index) to out, and stores the number of
// entries in count. If q has the same coordinates as an input site, the
// result is that single site with weight 1.
//
// Returns 0 without modifying out or count when
//  - any argument is invalid (NULL, negative capacity, non-finite q),
//  - capacity is too small for the result,
//  - the inserted cell of q would touch the clipping rectangle (unsupported,
//    no clipped area is silently normalized away).
int jcv_natural_weights( const jcv_natural* natural, jcv_point q, jcv_natural_weight* out, int capacity, int* count );

#ifdef __cplusplus
}
#endif

#endif // JC_VORONOI_NATURAL_H
