#ifndef NANOSVG_MORPH_H
#define NANOSVG_MORPH_H

#include "nanosvg.h"

#ifdef __cplusplus
extern "C" {
#endif

// Opaque transition plan between two NSVG images.
//
// A plan pairs shapes that share the same id, pairs their contours by
// containment hierarchy (outer rings with outer rings, holes with holes of
// the same parent), aligns winding and start points, and re-segments both
// sides onto a common relative-arc-length split so that cubic segments can
// be interpolated directly.
typedef struct NSVGmorphPlan NSVGmorphPlan;

// Builds a morph plan between two images. Both images must contain only
// closed, even-odd filled, solid color shapes with unique non-empty ids and
// matching id sets. Returns NULL on invalid input. The plan keeps its own
// copies of everything it needs, so the inputs may be deleted afterwards.
NSVGmorphPlan* nsvgMorphPlanCreate(const NSVGimage* first, const NSVGimage* last);

// Renders a frame of the transition as an independent NSVGimage.
// t is clamped to [0,1]; t == 0 and t == 1 return deep copies of the
// original endpoint images. The returned image must be freed with
// nsvgDelete(). Returns NULL on allocation failure or NULL plan.
NSVGimage* nsvgMorphSample(const NSVGmorphPlan* plan, double t);

// Releases the plan and its endpoint copies.
void nsvgMorphPlanDestroy(NSVGmorphPlan* plan);

#ifdef __cplusplus
}
#endif

#endif // NANOSVG_MORPH_H
