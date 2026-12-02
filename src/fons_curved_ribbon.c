//
// Curved glyph ribbon implementation. See fons_curved_ribbon.h for the
// contract. This file is self-contained: it only consumes the public
// fontstash iterator API and never alters the flat text paths.
//
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <float.h>

#include "fons_curved_ribbon.h"

#ifndef FONS_RIBBON_MAX_SLICES_PER_GLYPH
#define FONS_RIBBON_MAX_SLICES_PER_GLYPH 1024
#endif

#define FONS_RIBBON_EPS 1e-6f

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

static float fonsr__minf(float a, float b) { return a < b ? a : b; }
static float fonsr__maxf(float a, float b) { return a > b ? a : b; }

static int fonsr__finite(float v)
{
	// NaN and infinities both fail this check.
	return v == v && fabsf(v) != INFINITY;
}

static float fonsr__clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

// Hoehrmann UTF-8 decoder, same automaton as the one fontstash uses
// internally, replicated so the whole input can be validated up front and
// malformed byte ranges can be reported precisely.
#define FONSR_UTF8_ACCEPT 0
#define FONSR_UTF8_REJECT 12

static unsigned int fonsr__decutf8(unsigned int* state, unsigned int* codep,
								   unsigned int byte)
{
	static const unsigned char utf8d[] = {
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,  9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,9,
		7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,  7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,
		8,8,2,2,2,2,2,2,2,2,2,2,2,2,2,2,  2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
		10,3,3,3,3,3,3,3,3,3,3,3,3,4,3,3, 11,6,6,6,5,8,8,8,8,8,8,8,8,8,8,8,

		0,12,24,36,60,96,84,12,12,12,48,72, 12,12,12,12,12,12,12,12,12,12,12,12,
		12, 0,12,12,12,12,12, 0,12, 0,12,12, 12,24,12,12,12,12,12,24,12,24,12,12,
		12, 0,12,12,12,12,12, 0,12, 0,12,12, 12,24,12,12,12,12,12,24,12,24,12,12,
		12,12,12,12,12,12,12,24,12,12,12,12, 12,24,12,12,12,12,12,12,12,24,12,12,
		12,12,12,12,12,12,12,36,12,36,12,12, 12,36,12,12,12,12,12,36,12,36,12,12,
		12,36,12,12,12,12,12,12,12,12,12,12,
	};
	unsigned int type = utf8d[byte];
	*codep = (*state != FONSR_UTF8_ACCEPT)
		? (byte & 0x3fu) | (*codep << 6)
		: (0xff >> type) & (byte);
	*state = utf8d[256 + *state + type];
	return *state;
}

// Returns 0 when [str, str+len) is well-formed UTF-8. Otherwise *badOff /
// *badLen describe the rejected byte sequence.
static int fonsr__validateUtf8(const char* str, int len, int* badOff, int* badLen)
{
	unsigned int state = FONSR_UTF8_ACCEPT, codep = 0;
	int seqStart = 0;
	int i;
	for (i = 0; i < len; ++i) {
		if (state == FONSR_UTF8_ACCEPT)
			seqStart = i;
		if (fonsr__decutf8(&state, &codep, (unsigned char)str[i]) == FONSR_UTF8_REJECT) {
			*badOff = seqStart;
			*badLen = i - seqStart + 1;
			return -1;
		}
	}
	if (state != FONSR_UTF8_ACCEPT) {
		*badOff = seqStart;
		*badLen = len - seqStart;
		return -1;
	}
	return 0;
}

// ---------------------------------------------------------------------------
// Cubic chain: validation and arc-length parametrisation
// ---------------------------------------------------------------------------

typedef struct {
	float x0, y0, cx1, cy1, cx2, cy2, x1, y1;
	float len;		// arc length of this segment
	float cum0;		// chain arc length at segment start
	float cum1;		// chain arc length at segment end
	float minRadius; // tightest curvature radius found while sampling, FLT_MAX if straight
} fonsrSeg;

static void fonsr__cubicPoint(const fonsrSeg* s, float t, float* x, float* y)
{
	float u = 1.0f - t;
	float b0 = u*u*u;
	float b1 = 3.0f*u*u*t;
	float b2 = 3.0f*u*t*t;
	float b3 = t*t*t;
	*x = b0*s->x0 + b1*s->cx1 + b2*s->cx2 + b3*s->x1;
	*y = b0*s->y0 + b1*s->cy1 + b2*s->cy2 + b3*s->y1;
}

static void fonsr__cubicDeriv(const fonsrSeg* s, float t, float* dx, float* dy)
{
	float u = 1.0f - t;
	*dx = 3.0f*u*u*(s->cx1 - s->x0)
		+ 6.0f*u*t*(s->cx2 - s->cx1)
		+ 3.0f*t*t*(s->x1 - s->cx2);
	*dy = 3.0f*u*u*(s->cy1 - s->y0)
		+ 6.0f*u*t*(s->cy2 - s->cy1)
		+ 3.0f*t*t*(s->y1 - s->cy2);
}

// 5-point Gauss-Legendre quadrature nodes/weights on [0,1].
static const float fonsr__gk5[5] = {
	0.5f - 0.5f*0.906179845938664f, 0.5f - 0.5f*0.538469310105683f, 0.5f,
	0.5f + 0.5f*0.538469310105683f, 0.5f + 0.5f*0.906179845938664f
};
static const float fonsr__gw5[5] = {
	0.236926885056189f*0.5f, 0.478628670499366f*0.5f, 0.568888888888889f*0.5f,
	0.478628670499366f*0.5f, 0.236926885056189f*0.5f
};

static float fonsr__speed(const fonsrSeg* s, float t)
{
	float dx, dy;
	fonsr__cubicDeriv(s, t, &dx, &dy);
	return sqrtf(dx*dx + dy*dy);
}

// Validates the closed G1 chain, fills arc-length metadata. On failure
// *badSeg is the index of the segment whose entry junction or own tangent
// is invalid; segment 0 also owns the closing junction.
static int fonsr__buildChain(const FONScubic* in, int nsegs, fonsrSeg* out,
							 int* badSeg)
{
	int i, k;

	// Pass 1: copy, check the segment's own endpoint tangents, measure it.
	for (i = 0; i < nsegs; ++i) {
		fonsrSeg* s = &out[i];
		s->x0 = in[i].x0;  s->y0 = in[i].y0;
		s->cx1 = in[i].cx1; s->cy1 = in[i].cy1;
		s->cx2 = in[i].cx2; s->cy2 = in[i].cy2;
		s->x1 = in[i].x1;  s->y1 = in[i].y1;
		s->minRadius = FLT_MAX;

		float dsx = s->cx1 - s->x0, dsy = s->cy1 - s->y0;
		float dex = s->x1 - s->cx2, dey = s->y1 - s->cy2;
		if (dsx*dsx + dsy*dsy <= FONS_RIBBON_EPS ||
			dex*dex + dey*dey <= FONS_RIBBON_EPS) {
			*badSeg = i;
			return -1;
		}
		if (!fonsr__finite(s->x0) || !fonsr__finite(s->y0) ||
			!fonsr__finite(s->cx1) || !fonsr__finite(s->cy1) ||
			!fonsr__finite(s->cx2) || !fonsr__finite(s->cy2) ||
			!fonsr__finite(s->x1) || !fonsr__finite(s->y1)) {
			*badSeg = i;
			return -1;
		}

		float len = 0.0f;
		for (k = 0; k < 5; ++k)
			len += fonsr__gw5[k] * fonsr__speed(s, fonsr__gk5[k]);
		if (!(len > FONS_RIBBON_EPS)) {
			*badSeg = i;
			return -1;
		}
		s->len = len;

		// Sample curvature to bound the tessellation error. The curvature
		// radius of a parametric curve is |v|^3 / |v x a|. The dense sample
		// keeps the slice count conservative between curvature extrema.
		for (k = 0; k <= 16; ++k) {
			float t = (float)k / 16.0f;
			float vx, vy, ax, ay;
			fonsr__cubicDeriv(s, t, &vx, &vy);
			float u = 1.0f - t;
			ax = 6.0f*u*(s->cx2 - 2.0f*s->cx1 + s->x0)
			   + 6.0f*t*(s->x1 - 2.0f*s->cx2 + s->cx1);
			ay = 6.0f*u*(s->cy2 - 2.0f*s->cy1 + s->y0)
			   + 6.0f*t*(s->y1 - 2.0f*s->cy2 + s->cy1);
			float v2 = vx*vx + vy*vy;
			float cross = vx*ay - vy*ax;
			if (v2 > FONS_RIBBON_EPS && fabsf(cross) > FONS_RIBBON_EPS) {
				float r = v2 * sqrtf(v2) / fabsf(cross);
				if (r < s->minRadius) s->minRadius = r;
			}
		}
	}

	// Pass 2: every entry junction, including the closing one, must match
	// positions and carry a collinear, same-direction, non-zero tangent.
	float cum = 0.0f;
	for (i = 0; i < nsegs; ++i) {
		out[i].cum0 = cum;
		cum += out[i].len;
		out[i].cum1 = cum;

		int prev = (i + nsegs - 1) % nsegs;
		const fonsrSeg* p = &out[prev];
		const fonsrSeg* s = &out[i];
		float pex = p->x1 - p->cx2, pey = p->y1 - p->cy2;
		float dsx = s->cx1 - s->x0, dsy = s->cy1 - s->y0;
		float pl = sqrtf(pex*pex + pey*pey);
		float sl = sqrtf(dsx*dsx + dsy*dsy);
		float dot = (pex*dsx + pey*dsy) / (pl * sl);
		float cross = (pex*dsy - pey*dsx) / (pl * sl);
		if (p->x1 != s->x0 || p->y1 != s->y0 ||
			dot <= FONS_RIBBON_EPS || fabsf(cross) > 1e-3f) {
			*badSeg = i;
			return -1;
		}
	}
	return 0;
}

// Inverse arc-length lookup: returns the segment index covering chain arc
// 'arc' (wrapped into [0, totalLen)) and the local parameter t.
static int fonsr__locate(const fonsrSeg* segs, int nsegs, float totalLen,
						 float arc, float* tOut)
{
	float a = arc - floorf(arc / totalLen) * totalLen;
	if (a >= totalLen) a = totalLen - FLT_EPSILON;
	if (a < 0.0f) a = 0.0f;
	int lo = 0, hi = nsegs - 1;
	while (lo < hi) {
		int mid = (lo + hi) >> 1;
		if (a < segs[mid].cum1) hi = mid;
		else lo = mid + 1;
	}
	const fonsrSeg* s = &segs[lo];
	float target = a - s->cum0;
	float t = fonsr__clampf(target / s->len, 0.0f, 1.0f);

	// Newton on F(t) = arc length from the segment start; speed can vanish
	// at an interior cusp, so finish with a plain sign-based bisection whose
	// bracket always covers the root (F is monotonic because speed >= 0).
	int iter;
	for (iter = 0; iter < 10; ++iter) {
		float f = 0.0f;
		int k;
		for (k = 0; k < 5; ++k)
			f += fonsr__gw5[k] * fonsr__speed(s, fonsr__gk5[k] * t) * t;
		float v = fonsr__speed(s, t);
		float resid = f - target;
		if (fabsf(resid) <= 1e-4f || v <= FLT_EPSILON)
			break;
		t = fonsr__clampf(t - resid / v, 0.0f, 1.0f);
	}
	float blo = 0.0f, bhi = 1.0f;
	t = fonsr__clampf(t, 0.0f, 1.0f);
	for (iter = 0; iter < 16; ++iter) {
		float f = 0.0f;
		int k;
		for (k = 0; k < 5; ++k)
			f += fonsr__gw5[k] * fonsr__speed(s, fonsr__gk5[k] * t) * t;
		if (f < target) blo = t; else bhi = t;
		t = 0.5f * (blo + bhi);
	}
	*tOut = t;
	return lo;
}

// Frame (point and unit left-hand normal) at a chain arc position.
static void fonsr__frameAt(const fonsrSeg* segs, int nsegs, float totalLen,
						   float arc, float* px, float* py, float* nx, float* ny)
{
	float t;
	int idx = fonsr__locate(segs, nsegs, totalLen, arc, &t);
	const fonsrSeg* s = &segs[idx];
	fonsr__cubicPoint(s, t, px, py);
	float dx, dy;
	fonsr__cubicDeriv(s, t, &dx, &dy);
	float inv = 1.0f / sqrtf(dx*dx + dy*dy);
	dx *= inv; dy *= inv;
	*nx = -dy;
	*ny = dx;
}

// Smallest curvature radius among the segments overlapping [a0, a1) (arc
// coordinates, interval may wrap around the closed chain).
static float fonsr__minRadiusOver(const fonsrSeg* segs, int nsegs,
								  float totalLen, float a0, float a1)
{
	float r = FLT_MAX;
	float p = a0 - floorf(a0 / totalLen) * totalLen;
	if (p >= totalLen) p = 0.0f;
	float span = a1 - a0;
	while (span > FONS_RIBBON_EPS) {
		int lo = 0, hi = nsegs - 1;
		while (lo < hi) {
			int mid = (lo + hi) >> 1;
			if (p < segs[mid].cum1) hi = mid;
			else lo = mid + 1;
		}
		if (segs[lo].minRadius < r) r = segs[lo].minRadius;
		float entry = p > segs[lo].cum0 ? p : segs[lo].cum0;
		float step = fonsr__minf(segs[lo].cum1 - entry, span);
		p += step;
		span -= step;
		if (p >= totalLen - FLT_EPSILON) p = 0.0f;
	}
	return r;
}

// ---------------------------------------------------------------------------
// Mesh accumulation
// ---------------------------------------------------------------------------

static int fonsr__pushVert(FONSribbonMesh* mesh, float x, float y, float s, float t)
{
	void* p;
	// Grow in blocks of 64; capacity is implicit in the allocation size.
	if ((mesh->nverts & 63) == 0) {
		p = realloc(mesh->verts, sizeof(FONSribbonVertex) * (mesh->nverts + 64));
		if (!p) return -1;
		mesh->verts = (FONSribbonVertex*)p;
	}
	FONSribbonVertex* v = &mesh->verts[mesh->nverts];
	v->x = x; v->y = y; v->s = s; v->t = t;
	return mesh->nverts++;
}

static int fonsr__pushSlice(FONSribbonMesh* mesh, const FONSribbonSlice* sl)
{
	void* p;
	if ((mesh->nslices & 63) == 0) {
		p = realloc(mesh->slices, sizeof(FONSribbonSlice) * (mesh->nslices + 64));
		if (!p) return -1;
		mesh->slices = (FONSribbonSlice*)p;
	}
	mesh->slices[mesh->nslices++] = *sl;
	return 0;
}

void fonsCurvedRibbonFree(FONSribbonMesh* mesh)
{
	if (!mesh) return;
	free(mesh->verts);
	free(mesh->slices);
	memset(mesh, 0, sizeof(*mesh));
}

// Raw record of one iterator step.
typedef struct {
	int byteOff, byteLen;
	int hasQuad;
	FONSquad q;
} fonsrRaw;

// Edge of a glyph tessellation: an arc position and the two vertex indices
// on the bottom and top outline.
typedef struct {
	float arc;
	int vBot, vTop;
} fonsrEdge;

static int fonsr__quadValid(const FONSquad* q)
{
	return fonsr__finite(q->x0) && fonsr__finite(q->y0) &&
	       fonsr__finite(q->x1) && fonsr__finite(q->y1) &&
	       fonsr__finite(q->s0) && fonsr__finite(q->t0) &&
	       fonsr__finite(q->s1) && fonsr__finite(q->t1);
}

// Emit the slices of one glyph quad.
static int fonsr__emitGlyph(FONSribbonMesh* mesh, const fonsrSeg* segs, int nsegs,
							float totalLen, float startArc, float originX,
							float tol, const fonsrRaw* raw)
{
	const FONSquad* q = &raw->q;
	float u0 = q->x0 - originX;
	float u1 = q->x1 - originX;
	float width = u1 - u0;
	if (width <= FONS_RIBBON_EPS)
		return 0; // degenerate quad, nothing to bend

	// getQuad always pairs (y0,t0) with the atlas top edge and (y1,t1)
	// with the atlas bottom edge; the sign convention of the y axis is
	// already encoded in the quad values, so the same offsets work for
	// FONS_ZERO_TOPLEFT and FONS_ZERO_BOTTOMLEFT.
	float offTop = q->y0;
	float offBot = q->y1;

	// Tolerance-driven slice count. Chord deviation of a curve of radius r
	// is r(1-cos(a/2)) ~= h^2/(8r), solve for the maximum slice width h.
	float a0 = startArc + u0;
	float a1 = startArc + u1;
	float rMin = fonsr__minRadiusOver(segs, nsegs, totalLen, a0, a1);
	int m;
	if (rMin >= FLT_MAX - 1.0f) {
		m = 1;
	} else {
		float hMax = sqrtf(fonsr__maxf(8.0f * rMin * tol, 0.0f));
		m = (int)ceilf(width / hMax);
		if (m < 1) m = 1;
		if (m > FONS_RIBBON_MAX_SLICES_PER_GLYPH)
			m = FONS_RIBBON_MAX_SLICES_PER_GLYPH;
	}

	// Build sorted edge positions in arc space, forcing a boundary on every
	// period crossing so a glyph straddling the closure is split on the seam.
	float edges[FONS_RIBBON_MAX_SLICES_PER_GLYPH + 4];
	int ne = 0;
	edges[ne++] = a0;
	int k;
	for (k = 1; k < m; ++k)
		edges[ne++] = a0 + width * ((float)k / (float)m);
	edges[ne++] = a1;
	long firstPeriod = (long)ceilf((a0 + FONS_RIBBON_EPS) / totalLen);
	long lastPeriod = (long)floorf((a1 - FONS_RIBBON_EPS) / totalLen);
	long p;
	for (p = firstPeriod; p <= lastPeriod; ++p) {
		if (ne >= (int)(sizeof(edges)/sizeof(edges[0]))) break;
		edges[ne++] = (float)p * totalLen;
	}
	// Insertion sort (ne is small) and drop coincident edges.
	for (k = 1; k < ne; ++k) {
		float v = edges[k];
		int j = k - 1;
		while (j >= 0 && edges[j] > v) { edges[j+1] = edges[j]; --j; }
		edges[j+1] = v;
	}
	int compact = 0;
	for (k = 0; k < ne; ++k) {
		if (compact == 0 || edges[k] - edges[compact-1] > FONS_RIBBON_EPS)
			edges[compact++] = edges[k];
	}
	ne = compact;
	if (ne < 2) return 0;

	fonsrEdge ev[FONS_RIBBON_MAX_SLICES_PER_GLYPH + 4];
	for (k = 0; k < ne; ++k) {
		ev[k].arc = edges[k];
		ev[k].vBot = -1;
		ev[k].vTop = -1;
	}

	// Edges landing on the same physical seam position share vertices, which
	// closes the ribbon across the period without cracks or duplicate slices.
	for (k = 0; k < ne; ++k) {
		float norm = ev[k].arc - floorf(ev[k].arc / totalLen) * totalLen;
		if (norm >= totalLen - 1e-4f) norm = 0.0f;
		int j;
		for (j = 0; j < k; ++j) {
			float onorm = ev[j].arc - floorf(ev[j].arc / totalLen) * totalLen;
			if (onorm >= totalLen - 1e-4f) onorm = 0.0f;
			if (fabsf(onorm - norm) <= 1e-4f) {
				ev[k].vBot = ev[j].vBot;
				ev[k].vTop = ev[j].vTop;
				break;
			}
		}
		if (ev[k].vBot >= 0)
			continue;

		float px, py, nx, ny;
		fonsr__frameAt(segs, nsegs, totalLen, ev[k].arc, &px, &py, &nx, &ny);
		float fu = (ev[k].arc - a0) / width;
		float s = q->s0 + fu * (q->s1 - q->s0);
		int vb = fonsr__pushVert(mesh, px + nx*offBot, py + ny*offBot, s, q->t1);
		int vt = fonsr__pushVert(mesh, px + nx*offTop, py + ny*offTop, s, q->t0);
		if (vb < 0 || vt < 0) return -1;
		ev[k].vBot = vb;
		ev[k].vTop = vt;
	}

	int slicesHere = 0;
	for (k = 1; k < ne; ++k) {
		// v0 left-bottom, v1 right-bottom, v2 right-top, v3 left-top;
		// triangles (v0,v2,v1) and (v0,v3,v2) wind counter-clockwise.
		FONSribbonSlice sl;
		sl.v0 = ev[k-1].vBot;
		sl.v1 = ev[k].vBot;
		sl.v2 = ev[k].vTop;
		sl.v3 = ev[k-1].vTop;
		sl.byteOff = raw->byteOff;
		sl.byteLen = raw->byteLen;
		if (fonsr__pushSlice(mesh, &sl)) return -1;
		++slicesHere;
	}
	if (slicesHere > mesh->maxSlicesPerGlyph)
		mesh->maxSlicesPerGlyph = slicesHere;
	return 0;
}

// ---------------------------------------------------------------------------
// Public entry point
// ---------------------------------------------------------------------------

FONS_DEF FONSribbonResult fonsCurvedRibbon(FONScontext* stash,
		const FONScubic* chain, int nsegs,
		float startArc, float pxTolerance,
		const char* str, int len,
		FONSribbonMesh* out)
{
	FONSribbonResult res = { FONS_RIBBON_OK, -1, -1, 0 };
	fonsrSeg* segs = NULL;
	fonsrRaw* raws = NULL;
	int nraw = 0, craw = 0;
	FONSribbonMesh mesh;
	memset(&mesh, 0, sizeof(mesh));

	if (!stash || !chain || !str || !out || nsegs <= 0 || len <= 0) {
		res.code = FONS_RIBBON_INVALID_ARG;
		return res;
	}
	memset(out, 0, sizeof(*out));
	if (!fonsr__finite(startArc) || !fonsr__finite(pxTolerance)) {
		res.code = FONS_RIBBON_INVALID_ARG;
		return res;
	}
	if (pxTolerance <= 0.0f)
		pxTolerance = 1.0f;

	int badOff, badLen;
	if (fonsr__validateUtf8(str, len, &badOff, &badLen)) {
		res.code = FONS_RIBBON_BAD_UTF8;
		res.badOff = badOff;
		res.badLen = badLen;
		return res;
	}

	segs = (fonsrSeg*)malloc(sizeof(fonsrSeg) * (size_t)nsegs);
	if (!segs) { res.code = FONS_RIBBON_NOMEM; return res; }
	int badSeg;
	if (fonsr__buildChain(chain, nsegs, segs, &badSeg)) {
		res.code = FONS_RIBBON_BAD_CHAIN;
		res.segIndex = badSeg;
		free(segs);
		return res;
	}
	float totalLen = segs[nsegs-1].cum1;
	if (!(totalLen > 0.0f)) {
		res.code = FONS_RIBBON_BAD_CHAIN;
		res.segIndex = 0;
		free(segs);
		return res;
	}

	int aw0, ah0;
	fonsGetAtlasSize(stash, &aw0, &ah0);

	// Walk the stock iterator. Scale, spacing, kerning, fallback fonts and
	// blank advances are all handled inside fonsTextIterNext().
	FONStextIter it;
	if (!fonsTextIterInit(stash, &it, 0.0f, 0.0f, str, str + len)) {
		res.code = FONS_RIBBON_INVALID_ARG;
		free(segs);
		return res;
	}
	FONSquad q;
	float originX = 0.0f;
	int first = 1;
	for (;;) {
		// NaN sentinel: when fons__getGlyph() fails (e.g. the atlas is
		// full) fonsTextIterNext() leaves the quad untouched, so a failed
		// step must never be mistaken for a quad or inherit a previous one.
		q.x0 = q.y0 = q.x1 = q.y1 = NAN;
		q.s0 = q.t0 = q.s1 = q.t1 = NAN;
		int got = fonsTextIterNext(stash, &it, &q);
		if (!got)
			break;
		if (nraw == craw) {
			int ncraw = craw == 0 ? 16 : craw * 2;
			fonsrRaw* nr = (fonsrRaw*)realloc(raws, sizeof(fonsrRaw) * (size_t)ncraw);
			if (!nr) {
				res.code = FONS_RIBBON_NOMEM;
				goto fail;
			}
			raws = nr;
			craw = ncraw;
		}
		fonsrRaw* raw = &raws[nraw++];
		raw->byteOff = (int)(it.str - str);
		raw->byteLen = (int)(it.next - it.str);
		raw->hasQuad = fonsr__quadValid(&q);
		raw->q = q;
		if (first) { originX = it.x; first = 0; }

		// A legal byte range for which this iterator run produced no quad
		// must be reported against its own range; never reuse the previous
		// quad to cover this codepoint.
		if (!raw->hasQuad) {
			res.code = FONS_RIBBON_GLYPH_UNAVAILABLE;
			res.badOff = raw->byteOff;
			res.badLen = raw->byteLen;
			goto fail;
		}
	}

	if (nraw == 0) {
		// Well-formed but empty of codepoints: deliver an empty mesh.
		free(segs);
		free(raws);
		*out = mesh;
		return res;
	}

	int i;
	// A single visible glyph may not span the whole closed baseline.
	for (i = 0; i < nraw; ++i) {
		float w = raws[i].q.x1 - raws[i].q.x0;
		if (w > FONS_RIBBON_EPS && w >= totalLen) {
			res.code = FONS_RIBBON_GLYPH_TOO_WIDE;
			res.badOff = raws[i].byteOff;
			res.badLen = raws[i].byteLen;
			goto fail;
		}
	}

	// Emit glyphs in original order.
	for (i = 0; i < nraw; ++i) {
		if (fonsr__emitGlyph(&mesh, segs, nsegs, totalLen, startArc, originX,
							 pxTolerance, &raws[i])) {
			res.code = FONS_RIBBON_NOMEM;
			goto fail;
		}
	}

	// The atlas size and every glyph location used above must still be
	// valid. An expand/reset triggered from the FONS_ATLAS_FULL callback
	// invalidates the UVs collected earlier: fail outright instead of
	// delivering a partially stale mesh, so the caller can retry.
	int aw1, ah1;
	fonsGetAtlasSize(stash, &aw1, &ah1);
	if (aw1 != aw0 || ah1 != ah0) {
		res.code = FONS_RIBBON_ATLAS_CHANGED;
		goto fail;
	}
	for (i = 0; i < mesh.nverts; ++i) {
		if (mesh.verts[i].s < 0.0f || mesh.verts[i].s > 1.0f ||
			mesh.verts[i].t < 0.0f || mesh.verts[i].t > 1.0f) {
			res.code = FONS_RIBBON_ATLAS_CHANGED;
			goto fail;
		}
	}

	// Read-only verification pass. Every glyph is cached now, so this walk
	// cannot allocate atlas space or trigger a rebuild; compare the freshly
	// produced quads field by field against the ones the mesh was built
	// from. Any divergence means a glyph location moved underneath us.
	FONStextIter verify;
	if (!fonsTextIterInit(stash, &verify, 0.0f, 0.0f, str, str + len)) {
		res.code = FONS_RIBBON_ATLAS_CHANGED;
		goto fail;
	}
	for (i = 0; i < nraw; ++i) {
		FONSquad vq;
		vq.x0 = vq.y0 = vq.x1 = vq.y1 = NAN;
		vq.s0 = vq.t0 = vq.s1 = vq.t1 = NAN;
		if (!fonsTextIterNext(stash, &verify, &vq) ||
			!fonsr__quadValid(&vq)) {
			res.code = FONS_RIBBON_ATLAS_CHANGED;
			goto fail;
		}
		const FONSquad* oq = &raws[i].q;
		if (vq.x0 != oq->x0 || vq.y0 != oq->y0 || vq.x1 != oq->x1 ||
			vq.y1 != oq->y1 || vq.s0 != oq->s0 || vq.t0 != oq->t0 ||
			vq.s1 != oq->s1 || vq.t1 != oq->t1) {
			res.code = FONS_RIBBON_ATLAS_CHANGED;
			goto fail;
		}
	}
	int aw2, ah2;
	fonsGetAtlasSize(stash, &aw2, &ah2);
	if (aw2 != aw0 || ah2 != ah0) {
		res.code = FONS_RIBBON_ATLAS_CHANGED;
		goto fail;
	}

	free(segs);
	free(raws);
	*out = mesh;
	return res;

fail:
	fonsCurvedRibbonFree(&mesh);
	free(segs);
	free(raws);
	return res;
}
