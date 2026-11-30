//
// Internal glue between the NanoVG core (nanovg.c) and the precise
// convex clip implementation (nvg_transformed_clip.c).
//
// The public API and the NVGconvexClip structure live in nanovg.h.
// This header is not part of the public surface.
//
#ifndef NVG_TRANSFORMED_CLIP_H
#define NVG_TRANSFORMED_CLIP_H

#include "nanovg.h"

#ifdef __cplusplus
extern "C" {
#endif

// Builds the anti-aliased cover mesh for a convex clip polygon.
// The output starts with a triangle fan covering the polygon interior
// (coverage 1, stored in NVGvertex.u) followed by a one-fringe wide
// outward ring whose inner edge has coverage 1 and outer edge 0.
// Vertices live in the same device space as the clip polygon.
// A polygon with n edges needs 7*n + 1 vertices.
// Returns the number of vertices written, or 0 if the polygon is empty
// or the output buffer (maxVerts) is too small.
int nvg__tclipBuildCover(const NVGconvexClip* clip, float fringe,
						 NVGvertex* out, int maxVerts);

// Mutable view onto the clip related bits of a context. The core fills
// this in so the clip module never touches context internals directly.
struct NVGtclipView {
	NVGconvexClip* clip;	// current state's device-space convex polygon
	int* active;			// 1 while a precise clip is active in the state
	const float* xform;		// current transform (local -> device space)
	int* enabled;			// precise clip mode switch (context wide)
	int* dirty;				// clip data changed, backend needs an update
	int* emitted;			// current clip data has been sent to the backend
};
typedef struct NVGtclipView NVGtclipView;

void nvg__tclipGetView(NVGcontext* ctx, NVGtclipView* view);

// Core lifecycle hooks, called from nanovg.c.
void nvg__tclipOnBeginFrame(NVGcontext* ctx);
void nvg__tclipOnRestore(NVGcontext* ctx);
void nvg__tclipOnReset(NVGcontext* ctx);
void nvg__tclipOnScissor(NVGcontext* ctx, float x, float y, float w, float h);
void nvg__tclipOnIntersect(NVGcontext* ctx, float x, float y, float w, float h);
void nvg__tclipOnResetScissor(NVGcontext* ctx);

// Called immediately before a fill, stroke or text draw is forwarded to
// the backend. Returns 1 when the draw should proceed, 0 when the active
// precise clip is empty and the draw must be swallowed. When the backend
// supports renderClipMesh, updated clip data is emitted before the first
// draw that needs it.
int nvg__tclipBeforeDraw(NVGcontext* ctx);

// Forwards clip data to the backend renderClipMesh callback. clip == NULL
// disables clipping, an empty polygon (nverts == 0) asks the backend to
// swallow every following draw. Does nothing when the backend does not
// provide the callback.
void nvg__clipEmitMesh(NVGcontext* ctx, const NVGconvexClip* clip);
// 1 when the active backend implements renderClipMesh.
int nvg__clipBackendSupported(NVGcontext* ctx);

#ifdef __cplusplus
}
#endif

#endif // NVG_TRANSFORMED_CLIP_H
