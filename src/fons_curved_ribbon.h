// Curved glyph ribbon output for fontstash.
//
// Maps the quads produced by the regular fontstash text iterator onto a
// closed chain of cubic bezier segments, emitting a triangle mesh where each
// glyph is split into slices that follow the curve. The original pixel
// distance of a glyph along the (straight) baseline is interpreted as arc
// length along the curve chain.
//
// This API only reads the public fontstash iterator state; the classic flat
// text calls keep working unchanged.

#ifndef FONS_CURVED_RIBBON_H
#define FONS_CURVED_RIBBON_H

#include "fontstash.h"

#ifdef __cplusplus
extern "C" {
#endif

// One cubic bezier segment: p[0..1] = P0, p[2..3] = P1, p[4..5] = P2, p[6..7] = P3.
// A curve chain is 'nsegs' segments which must be C1 continuous and closed:
// P3 of segment i coincides with P0 of segment (i+1)%nsegs, the tangent
// direction is continuous across every joint, and no endpoint tangent is zero.
typedef struct FONScurveSeg {
	float p[8];
} FONScurveSeg;

typedef struct FONSribbonVertex {
	float x, y;		// position on the curved ribbon
	float s, t;		// atlas uv (same texel data as the flat quad)
} FONSribbonVertex;

typedef struct FONSribbonSlice {
	unsigned int firstVertex;	// 4 vertices per slice
	unsigned int firstIndex;	// 6 indices per slice (2 triangles)
	unsigned int glyphOrder;	// 0-based order of the source glyph in the string
	unsigned int utf8Offset;	// byte offset of the source glyph in the input string
	unsigned int utf8Length;	// byte length of the source glyph
} FONSribbonSlice;

typedef struct FONSribbonMesh {
	FONSribbonVertex* verts;
	int nverts, cverts;
	unsigned int* indices;
	int nindices, cindices;
	FONSribbonSlice* slices;
	int nslices, cslices;
} FONSribbonMesh;

enum FONSribbonStatus {
	FONS_RIBBON_OK = 0,
	FONS_RIBBON_ERR_ARGS = 1,			// null arguments or bad iterator state
	FONS_RIBBON_ERR_CURVE = 2,		// chain not closed/C1 or zero tangent, see 'segment'
	FONS_RIBBON_ERR_UTF8 = 3,		// invalid utf-8, see 'utf8Offset'
	FONS_RIBBON_ERR_NO_QUAD = 4,	// iterator produced no quad for a valid byte range
	FONS_RIBBON_ERR_GLYPH_TOO_WIDE = 5,	// single glyph wider than the whole baseline
	FONS_RIBBON_ERR_ATLAS_INVALID = 6,	// atlas was reset/rebuilt, uv's cannot be repaired
	FONS_RIBBON_ERR_NOMEM = 7
};

typedef struct FONSribbonError {
	int status;			// one of FONSribbonStatus
	int segment;		// failing curve segment for FONS_RIBBON_ERR_CURVE
	int utf8Offset;		// failing byte range for FONS_RIBBON_ERR_UTF8 / FONS_RIBBON_ERR_NO_QUAD
	int utf8Length;
} FONSribbonError;

void fonsRibbonMeshInit(FONSribbonMesh* mesh);
void fonsRibbonMeshFree(FONSribbonMesh* mesh);

// Validates the curve chain and returns its total arc length, or a negative
// value if the chain is invalid ('segment', when non-null, reports the
// failing segment).
float fonsRibbonCurveLength(const FONScurveSeg* segs, int nsegs, int* segment);

// Lays out 'str' along the closed curve chain and appends nothing on failure.
// 'x','y' are the usual fontstash pen position (alignment rules apply);
// 'arcOffset' shifts the whole string along the chain by that many pixels of
// arc length. 'tolerance' is the max allowed deviation in pixels between a
// slice edge and the true curved outline; more slices are emitted on tighter
// curves. On any error the mesh is emptied and 'err' (when non-null) filled.
int fonsCurvedRibbonText(FONScontext* stash, FONSribbonMesh* mesh,
						 float x, float y, const char* str, const char* end,
						 const FONScurveSeg* segs, int nsegs,
						 float arcOffset, float tolerance,
						 FONSribbonError* err);

#ifdef __cplusplus
}
#endif

#endif // FONS_CURVED_RIBBON_H
