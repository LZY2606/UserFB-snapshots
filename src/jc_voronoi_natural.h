// Natural-neighbour (Sibson) interpolation weights built on top of jc_voronoi.
//
// The object owns one normal jcv_diagram for the original site set and the
// clipping rectangle supplied at creation.  Each query is handled by inserting
// the query point into a *temporary* copy of the site set, generating only that
// one extra diagram, and intersecting the resulting query cell with every
// pre-insertion site cell of the owned original diagram.  The original diagram
// and the caller's point array are never modified by a query.
//
// The library scalar type follows jc_voronoi.h (float in the supplied build);
// all polygon intersection and area arithmetic below is done in double.

#ifndef JC_VORONOI_NATURAL_H
#define JC_VORONOI_NATURAL_H

#include "jc_voronoi.h" /* jcv_point, jcv_rect */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct jcv_natural_weight_
{
    int     site;   /* Original input index of the contributing site. */
    double  weight; /* Intersection area / query-cell area, in (0, 1]. */
} jcv_natural_weight;

typedef struct jcv_natural jcv_natural;

/*
 * Creates an owned natural-neighbour query object.
 *
 * points/count describe the original colour samples and rect is the clipping
 * rectangle shared by all diagrams.  Creation requires:
 *   - count >= 3;
 *   - every point is finite;
 *   - all points are pairwise distinct;
 *   - every point lies strictly inside rect (not on its border);
 *   - rect is finite with min.x < max.x and min.y < max.y.
 * The interpolation domain exercised by the task contains at least three
 * non-collinear sites; degenerate (e.g. collinear) legal sets are accepted
 * too and each query is still gated by the full-containment rule below.
 *
 * Returns NULL when any argument is invalid or allocation/diagram setup
 * fails.  The caller keeps ownership of the points/rect memory; the values are
 * copied.
 */
jcv_natural* jcv_natural_create(const jcv_point* points, int count,
                                const jcv_rect* rect);

/* Releases the object and its owned diagram.  Safe to call with NULL. */
void jcv_natural_destroy(jcv_natural* natural);

/*
 * Computes the natural-neighbour weights for query q.
 *
 * On success returns 1, writes the nonzero weights in ascending original
 * input-index order into out[0 .. *count) (at most capacity entries) and sets
 * *count to the number of written weights.  A query whose coordinates exactly
 * match an original site returns the single weight {that site index, 1.0}.
 *
 * The general query is only supported when the inserted query cell is fully
 * contained in the clipping rectangle; if the cell touches (or would be cut by)
 * the rectangle border the call fails with 0 so callers can choose another
 * strategy instead of normalising over clipped area.
 *
 * On failure (NULL object/output/count, non-finite q, insufficient capacity,
 * unsupported boundary contact or geometry failure) the function returns 0 and
 * leaves *count and the out buffer untouched, so previously returned results
 * remain readable.
 */
int jcv_natural_weights(const jcv_natural* natural, jcv_point q,
                        jcv_natural_weight* out, int capacity, int* count);

#ifdef __cplusplus
}
#endif

#endif /* JC_VORONOI_NATURAL_H */
