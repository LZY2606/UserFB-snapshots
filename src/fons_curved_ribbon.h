//
// Curved glyph ribbon output for fontstash.
//
// Lays out text with the existing fonsTextIterNext() iterator (scale,
// spacing, kerning, fallback fonts and blank advances keep their original
// behaviour), then maps every glyph rectangle onto a closed, first-order
// continuous chain of cubic Bezier segments by converting the glyph's
// pixel distance along the baseline into arc length on the chain.
//
#ifndef FONS_CURVED_RIBBON_H
#define FONS_CURVED_RIBBON_H

#include "fontstash.h"

#ifdef __cplusplus
extern "C" {
#endif

// A cubic Bezier segment. The chain is closed and G1-continuous: the end
// point of each segment equals the next segment's start, the last segment
// ends on the first one's start, and no control polygon may have a zero
// tangent (p1 != p0, p2 != p3; junction tangents are only required to be
// non-zero, the caller is responsible for their directions).
typedef struct FONScubic {
	float x0, y0, cx1, cy1, cx2, cy2, x1, y1;
} FONScubic;

// A single vertex of the tessellated ribbon. (x, y) is the mapped position,
// (s, t) is the atlas coordinate interpolated from the original glyph quad.
typedef struct FONSribbonVertex {
	float x, y, s, t;
} FONSribbonVertex;

// One tessellation slice (two triangles wound counter-clockwise).
// byteOff / byteLen record the UTF-8 byte range of the glyph that owns the
// slice, measured inside the string passed to fonsCurvedRibbon().
typedef struct FONSribbonSlice {
	int v0, v1, v2, v3;	// quad corners: left-bottom, right-bottom, right-top, left-top
	int byteOff, byteLen;
} FONSribbonSlice;

// Output mesh. Vertices are shared along slice borders and along the seam of
// a glyph that wraps around the closed chain, so the ribbon has no cracks or
// duplicated slices. The arrays are heap allocated and must be released with
// fonsCurvedRibbonFree().
typedef struct FONSribbonMesh {
	FONSribbonVertex* verts;
	int nverts;
	FONSribbonSlice* slices;
	int nslices;
	int maxSlicesPerGlyph;	// largest slice count produced for one glyph span
} FONSribbonMesh;

enum FONSribbonError {
	FONS_RIBBON_OK = 0,
	FONS_RIBBON_INVALID_ARG = 1,		// NULL pointers, empty chain/string ...
	FONS_RIBBON_BAD_CHAIN = 2,			// open junction, non-matching closure or zero tangent
	FONS_RIBBON_BAD_UTF8 = 3,			// malformed UTF-8; badOff/badLen identify the run
	FONS_RIBBON_GLYPH_UNAVAILABLE = 4,	// iterator emitted no quad for a legal byte range
	FONS_RIBBON_GLYPH_TOO_WIDE = 5,		// a visible glyph is wider than the whole baseline
	FONS_RIBBON_ATLAS_CHANGED = 6,		// atlas was resized/reset while building the mesh
	FONS_RIBBON_NOMEM = 7
};

typedef struct FONSribbonResult {
	int code;			// one of FONSribbonError
	int segIndex;		// offending chain segment for FONS_RIBBON_BAD_CHAIN, else -1
	int badOff, badLen;	// offending UTF-8 byte range for FONS_RIBBON_BAD_UTF8 /
						// FONS_RIBBON_GLYPH_UNAVAILABLE, else -1 / 0
} FONSribbonResult;

FONS_DEF void fonsCurvedRibbonFree(FONSribbonMesh* mesh);

// Build the curved ribbon for [str, str+len).
//   chain/nsegs : closed cubic chain, total arc length is the baseline length
//   startArc    : arc length position of the pen's starting point
//   pxTolerance : maximum deviation in pixels allowed between a slice edge
//                 and the curved outline at the top and bottom of a glyph;
//                 a value <= 0 selects a sane default of one pixel
// The call only succeeds while the atlas size and all glyph locations used
// during the build stay valid. On any failure no mesh is delivered and the
// caller is expected to fix the input or retry (e.g. after expanding the
// atlas); a failure never returns a mesh carrying stale UV coordinates.
FONS_DEF FONSribbonResult fonsCurvedRibbon(FONScontext* stash,
		const FONScubic* chain, int nsegs,
		float startArc, float pxTolerance,
		const char* str, int len,
		FONSribbonMesh* out);

#ifdef __cplusplus
}
#endif

#endif // FONS_CURVED_RIBBON_H
