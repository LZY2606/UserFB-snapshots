//
// nvg_transformed_clip.h
//
// Reusable exact convex clipping for NanoVG's optional transformed-scissor
// mode.
//
// The historical NanoVG scissor stores a single transformed rectangle and,
// when scissor layers are intersected, merges them through an axis-aligned
// bounding box approximation.  When two windows carry different rotations
// (for example a label window attached to a rotating part inside a fixed
// panel window), that approximation keeps diagonal corner regions that are
// outside the real convex intersection, so strokes leak past the seam.
//
// This module instead turns every scissor call into the actual quadrilateral
// produced by the transform in effect at call time, and intersects the
// resulting convex polygons with Sutherland-Hodgman clipping.  Mirrored
// (negative scale) rectangles are winding-normalised, degenerate rectangles
// and completely disjoint windows produce an empty region, and every region
// carries a device-pixel antialiasing width expressed in NanoVG's frame
// coordinate units (one unit == 1/devicePixelRatio device pixels, matching
// NanoVG's `fringe`).
//
// The types are value types with fixed storage: backends can copy an
// NVGTClip into a queued draw record and the snapshot keeps its own lifetime
// after the core state is saved/restored or the clip is replaced.
//
#ifndef NVG_TRANSFORMED_CLIP_H
#define NVG_TRANSFORMED_CLIP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NVG_TCLIP_MAX_VERTS 48

typedef struct NVGTClipPoint {
	float x, y;
} NVGTClipPoint;

/*
 * A convex clip region in NanoVG frame/backend coordinates (the same space
 * as NVGvertex positions handed to renderFill/renderStroke/renderTriangles).
 *
 * n == 0 && !empty : no clip active (legacy behaviour, everything visible).
 * empty != 0       : the intersection is empty/degenerate; every draw must be
 *                    swallowed (coverage is always 0).
 * n >= 3           : convex polygon pts[0..n-1], normalised to positive
 *                    (CCW in the stored numeric plane) winding.
 * edgeAA           : full ramp width for the edge antialiasing transition in
 *                    frame units, normally 1.0f / devicePixelRatio so the
 *                    transition is exactly one device pixel wide.
 * dpr              : device pixel ratio captured with the clip.
 * cx,cy,hw,hh      : axis-aligned bounding box (centre and half extents),
 *                    provided for convenience and legacy-style consumers.
 */
typedef struct NVGTClip {
	int n;
	int empty;
	float edgeAA;
	float dpr;
	NVGTClipPoint pts[NVG_TCLIP_MAX_VERTS];
	float cx, cy;
	float hw, hh;
} NVGTClip;

/* Reset to the inactive "no clip" state. */
void nvgTClipReset(NVGTClip* clip);

/* Value copy (safe for queued backend records). */
void nvgTClipCopy(NVGTClip* dst, const NVGTClip* src);

/*
 * Transform the four corners of a call-time rectangle (x,y,w,h) by the
 * 2x3 affine matrix in NanoVG layout t[6] = {a,b,c,d,e,f}:
 *   x' = a*x + c*y + e
 *   y' = b*x + d*y + f
 * The output order follows the rectangle corners
 * (x,y),(x+w,y),(x+w,y+h),(x,y+h); use nvgTClipSetRect when winding
 * normalisation and degeneracy handling are wanted.
 */
void nvgTClipRectQuad(NVGTClipPoint out[4], const float xform[6],
					  float x, float y, float w, float h);

/*
 * Replace `clip` with the call-time rectangle transformed by xform.
 * dpr is the current frame device pixel ratio (used for the AA width).
 * Zero/negative-area rectangles (including exact zero width/height) become
 * an empty clip.
 */
void nvgTClipSetRect(NVGTClip* clip, const float xform[6],
					 float x, float y, float w, float h, float dpr);

/*
 * Intersect an existing convex clip `a` with the call-time rectangle
 * (x,y,w,h) under xform and store the exact convex intersection in `out`.
 * `a` may be inactive (the new rectangle then becomes the result) or empty
 * (the result stays empty).  Multi-layer intersections accumulate through
 * repeated calls.
 */
void nvgTClipIntersectRect(NVGTClip* out, const NVGTClip* a,
						   const float xform[6],
						   float x, float y, float w, float h, float dpr);

/* Intersect two convex polygons (Sutherland-Hodgman).  Either operand may be
 * inactive (n < 3, empty == 0); an empty operand yields an empty result. */
void nvgTClipIntersectPoly(NVGTClip* out, const NVGTClip* a, const NVGTClip* b);

/*
 * Outward edge plane for edge i: plane[0]*x + plane[1]*y + plane[2] >= 0
 * on the outside of the polygon.  Returns 1 on success, 0 if i is invalid.
 * Backends (e.g. the GL shader) evaluate these planes for exact convex
 * clipping with the same device-pixel ramp as nvgTClipCoverage().
 */
int nvgTClipEdgePlane(const NVGTClip* clip, int i, float plane[4]);

/*
 * Antialiased coverage of a point against the clip: 1 fully inside,
 * 0 fully outside, with a linear one-device-pixel transition across each
 * edge (matching the legacy scissor ramp convention centred on the edge).
 * Inactive clips cover everything; empty clips cover nothing.
 */
float nvgTClipCoverage(const NVGTClip* clip, float x, float y);

/* Signed doubled area of the stored polygon (positive for normalised CCW). */
float nvgTClipArea2(const NVGTClip* clip);

/* 1 if the clip has a non-empty visible region. */
int nvgTClipVisible(const NVGTClip* clip);

#ifdef __cplusplus
}
#endif

#endif /* NVG_TRANSFORMED_CLIP_H */
