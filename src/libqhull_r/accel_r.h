/*<html><pre>  -<a                             href="qh-accel_r.htm"
  >-------------------------------</a><a name="TOP">-</a>

   accel_r.h

   Internal acceleration structures for incremental Delaunay insertion
   in the reentrant qhull library.

   Two read-mostly indexes live in qhT->qh_accel (opaque pointer):

     1. a hash map from external point addresses (qh.other_points entries)
        to their set index, replacing the linear qh_setindex() scan in
        qh_pointid().  The observed point ids are unchanged.

     2. a uniform 2-D spatial hash over live lower-Delaunay facets, used
        by qh_findbestfacet() to start the standard facet search in the
        neighborhood of the new point instead of at qh.facet_list.

   The indexes are cache hints only.  Every lookup has a safe fallback to
   the original qhull code paths, so results are identical to the
   unmodified library.  All storage is freed by qh_accel_free() from
   qh_freebuffers().

   Copyright (c) 2026
*/

#ifndef qhDEFaccel_r
#define qhDEFaccel_r 1

#include "libqhull_r.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Free all acceleration storage.  Safe with a NULL qh->qh_accel. */
void qh_accel_free(qhT *qh);

/* Lifecycle hooks called from qh_newfacet(), qh_delfacet(), and
   qh_setfacetplane().  No-op until the indexes exist. */
void qh_accel_newfacet(qhT *qh, facetT *facet);
void qh_accel_delfacet(qhT *qh, facetT *facet);
void qh_accel_setplane(qhT *qh, facetT *facet);

/* Record an qh.other_points entry (point -> set index). */
void qh_accel_note_other(qhT *qh, pointT *point, int index);

/* Return the qh.other_points set index for point, or -1 if absent.
   Returns -1 when the index is not available; callers fall back to
   qh_setindex(). */
int  qh_accel_other_index(qhT *qh, pointT *point);

/* Return a live lower-Delaunay facet near/contains the 2-D location of
   point (point[0], point[1]), or NULL if no seed can be offered. */
facetT *qh_accel_locate(qhT *qh, pointT *point);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* qhDEFaccel_r */
