#ifndef NANOSVG_MORPH_H
#define NANOSVG_MORPH_H

#include "nanosvg.h"

#ifdef __cplusplus
extern "C" {
#endif

// Reusable morph plan between two SVG images.
//
// Shapes are matched by their (non-empty, unique) id.  Within every matched
// shape the closed contours are paired by containment: top level outer rings
// are paired one-to-one by minimum squared centroid distance, then the direct
// children of every paired ring are paired the same way, recursively.
//
// The plan keeps private copies of both input images, so callers may release
// their inputs right after nsvgMorphPlanCreate() returns.
typedef struct NSVGmorphPlan NSVGmorphPlan;

// Builds a plan from two images.  Returns NULL on invalid input: a shape with
// a missing or duplicate id, an open path, intersecting / self-intersecting
// contours, non solid-colour paints, or a containment hierarchy that cannot be
// matched between the two images.  The inputs are never modified.
NSVGmorphPlan* nsvgMorphPlanCreate(const NSVGimage* first, const NSVGimage* last);

// Samples the interpolation at time t (values outside [0,1] clamp to the
// endpoints).  The returned image is independent of the plan and of every
// other sampled image; release it with nsvgDelete().  At t == 0 and t == 1 the
// original images are copied verbatim so rasterisation is bit-identical.
NSVGimage* nsvgMorphSample(const NSVGmorphPlan* plan, double t);

// Releases a plan and its private copies of the input images.
void nsvgMorphPlanDestroy(NSVGmorphPlan* plan);

#ifdef __cplusplus
}
#endif

#endif // NANOSVG_MORPH_H
