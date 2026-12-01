/*
** Tests/layer_boolean.c
**
** Registration-only test module for the layered boolean entry of libtess2.
** It is linked with task_support/driver.c (which supplies main()) and is not
** meant to define main itself.  The three task groups are:
**
**   layers     - per-layer winding rules, boolean truth tables, holes,
**                self-intersection, input order / stride / reverse options
**   interfaces - material interfaces under coincident/partial edges, CDT and
**                convex merging, bidirectional adjacency, boundary contours
**   lifecycle  - query emptiness, invalid configuration, object reuse and
**                custom allocator failure
**
** Verification uses an independent double-precision per-layer winding probe,
** exact coordinate-compression rectangle areas, and directed shared-edge /
** two-sided probe checks so that labels are never guessed from centroids.
*/

#include "task_support/check.h"
#include "tesselator.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small geometry / scene model                                        */
/* ------------------------------------------------------------------ */

#define LB_MAX_LC 8
#define LB_MAX_CONTOURS 24
#define LB_MAX_PTS 48
#define LB_PROBE_EPS 0.02

typedef struct {
	double x, y;
} DPt;

typedef struct {
	int layer;
	int n;
	DPt p[LB_MAX_PTS];
} DContour;

typedef struct {
	DContour c[LB_MAX_CONTOURS];
	int nc;
} Scene;

typedef struct {
	double x1, y1, x2, y2;
} DSeg;

static void sceneInit(Scene *s)
{
	memset(s, 0, sizeof(*s));
}

static int sceneAddContour(Scene *s, int layer, const DPt *pts, int n)
{
	DContour *c;
	int i;
	TASK_CHECK(n >= 1 && n <= LB_MAX_PTS && s->nc < LB_MAX_CONTOURS);
	c = &s->c[s->nc++];
	c->layer = layer;
	c->n = n;
	for (i = 0; i < n; ++i)
		c->p[i] = pts[i];
	return 0;
}

/* Axis-aligned rectangle. ccw != 0 gives the CCW order used by the library's
** winding convention (CCW adds +1 inside). */
static void sceneAddRect(Scene *s, int layer, double x0, double y0,
						  double x1, double y1, int ccw)
{
	DPt pts[4];
	if (ccw) {
		pts[0].x = x0; pts[0].y = y0;
		pts[1].x = x1; pts[1].y = y0;
		pts[2].x = x1; pts[2].y = y1;
		pts[3].x = x0; pts[3].y = y1;
	} else {
		pts[0].x = x0; pts[0].y = y0;
		pts[1].x = x0; pts[1].y = y1;
		pts[2].x = x1; pts[2].y = y1;
		pts[3].x = x1; pts[3].y = y0;
	}
	sceneAddContour(s, layer, pts, 4);
}

static double crossAt(DPt a, DPt b, DPt p)
{
	return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

/* Independent directed winding number of p wrt one raw input contour,
** computed in double precision with the standard upward/downward crossing
** rule.  This probe is intentionally separate from the library sweep. */
static int contourWinding(const DContour *c, DPt p)
{
	int wn = 0, i;
	for (i = 0; i < c->n; ++i) {
		DPt a = c->p[i];
		DPt b = c->p[(i + 1) % c->n];
		if (a.y <= p.y) {
			if (b.y > p.y && crossAt(a, b, p) > 0.0)
				++wn;
		} else {
			if (b.y <= p.y && crossAt(a, b, p) < 0.0)
				--wn;
		}
	}
	return wn;
}

static int ruleAccepts(int rule, int winding)
{
	switch (rule) {
	case TESS_WINDING_ODD:          return (winding & 1) != 0;
	case TESS_WINDING_NONZERO:      return winding != 0;
	case TESS_WINDING_POSITIVE:     return winding > 0;
	case TESS_WINDING_NEGATIVE:     return winding < 0;
	case TESS_WINDING_ABS_GEQ_TWO:  return winding >= 2 || winding <= -2;
	}
	return 0;
}

/* Independent per-layer occupancy mask at point p. */
static unsigned int sceneMaskAt(const Scene *s, int layerCount,
								const int *rules, DPt p)
{
	unsigned int mask = 0;
	int layer, i;
	for (layer = 0; layer < layerCount; ++layer) {
		int w = 0;
		for (i = 0; i < s->nc; ++i) {
			if (s->c[i].layer == layer)
				w += contourWinding(&s->c[i], p);
		}
		if (ruleAccepts(rules[layer], w))
			mask |= (1u << layer);
	}
	return mask;
}

/* Exact mask area table for scenes made of axis-aligned contours: compress
** all edge coordinates and integrate every open cell at its center. */
static int rectMaskAreas(const Scene *s, int layerCount, const int *rules,
						 double area[1 << LB_MAX_LC])
{
	double xs[2048];
	double ys[2048];
	int nx = 0, ny = 0, i, j, k;
	for (i = 0; i < s->nc; ++i)
		for (j = 0; j < s->c[i].n; ++j) {
			xs[nx++] = s->c[i].p[j].x;
			ys[ny++] = s->c[i].p[j].y;
		}
	/* sort + unique (inputs are small integer-coordinate rectangles) */
	for (i = 1; i < nx; ++i) {
		double v = xs[i]; int q = i - 1;
		while (q >= 0 && xs[q] > v) { xs[q + 1] = xs[q]; --q; }
		xs[q + 1] = v;
	}
	for (i = 1; i < ny; ++i) {
		double v = ys[i]; int q = i - 1;
		while (q >= 0 && ys[q] > v) { ys[q + 1] = ys[q]; --q; }
		ys[q + 1] = v;
	}
	{
		int ux = 1;
		for (i = 1; i < nx; ++i)
			if (xs[i] != xs[ux - 1]) xs[ux++] = xs[i];
		nx = ux;
	}
	{
		int uy = 1;
		for (i = 1; i < ny; ++i)
			if (ys[i] != ys[uy - 1]) ys[uy++] = ys[i];
		ny = uy;
	}
	memset(area, 0, sizeof(double) * (1 << layerCount));
	for (i = 0; i + 1 < nx; ++i) {
		double dx = xs[i + 1] - xs[i];
		for (j = 0; j + 1 < ny; ++j) {
			double dy = ys[j + 1] - ys[j];
			DPt mid;
			unsigned int m;
			if (dx <= 0.0 || dy <= 0.0) continue;
			mid.x = (xs[i] + xs[i + 1]) * 0.5;
			mid.y = (ys[j] + ys[j + 1]) * 0.5;
			m = sceneMaskAt(s, layerCount, rules, mid);
			TASK_CHECK(m < (1u << layerCount));
			area[m] += dx * dy;
		}
	}
	for (k = 0; k < (1 << layerCount); ++k)
		if (area[k] < 1e-12) area[k] = 0.0;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Result accessors                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
	TESStesselator *t;
	int rc;
	int etype;
	int ps;
	int connected;
	int count;
	int nv;
	const TESSreal *v;
	const TESSindex *e;
	const unsigned int *m;
} Res;

static int elemStride(const Res *r)
{
	return r->ps * (r->connected ? 2 : 1);
}

static const TESSindex *elemPoly(const Res *r, int i)
{
	return r->e + (size_t)i * elemStride(r);
}

static const TESSindex *elemNei(const Res *r, int i)
{
	return elemPoly(r, i) + r->ps;
}

static int elemVertexCount(const Res *r, int i)
{
	const TESSindex *poly = elemPoly(r, i);
	int n = 0;
	while (n < r->ps && poly[n] != TESS_UNDEF)
		++n;
	return n;
}

static DPt vertexPoint(const Res *r, int idx)
{
	DPt p;
	p.x = (double)r->v[2 * idx];
	p.y = (double)r->v[2 * idx + 1];
	return p;
}

/* Signed shoelace area of one emitted polygon (positive == CCW in XY). */
static double polygonSignedArea(const Res *r, int i)
{
	const TESSindex *poly = elemPoly(r, i);
	int n = elemVertexCount(r, i), k;
	double a = 0.0;
	for (k = 0; k < n; ++k) {
		DPt p = vertexPoint(r, poly[k]);
		DPt q = vertexPoint(r, poly[(k + 1) % n]);
		a += p.x * q.y - p.y * q.x;
	}
	return a * 0.5;
}

/* ------------------------------------------------------------------ */
/* Running the new API                                                 */
/* ------------------------------------------------------------------ */

static int collectScene(TESStesselator *t, const Scene *s, int layerCount,
						const int *rules, const unsigned char *accept,
						int elementType, int polySize, int cdt,
						int reverseContours, Res *r)
{
	TESSreal coords[LB_MAX_PTS * 2];
	TESSreal normal[3] = { (TESSreal)0, (TESSreal)0, (TESSreal)1 };
	int i, k;

	memset(r, 0, sizeof(*r));
	r->t = t;
	r->etype = elementType;
	r->ps = polySize;
	r->connected = (elementType == TESS_CONNECTED_POLYGONS);

	tessSetOption(t, TESS_CONSTRAINED_DELAUNAY_TRIANGULATION, cdt ? 1 : 0);
	tessSetOption(t, TESS_REVERSE_CONTOURS, reverseContours ? 1 : 0);

	for (i = 0; i < s->nc; ++i) {
		const DContour *c = &s->c[i];
		for (k = 0; k < c->n; ++k) {
			coords[2 * k] = (TESSreal)c->p[k].x;
			coords[2 * k + 1] = (TESSreal)c->p[k].y;
		}
		tessAddContourLayer(t, c->layer, 2, coords,
							(int)(2 * sizeof(TESSreal)), c->n);
	}

	r->rc = tessTesselateLayers(t, layerCount, rules, accept, elementType,
								polySize, 2, normal);
	r->count = tessGetElementCount(t);
	r->nv = tessGetVertexCount(t);
	r->v = tessGetVertices(t);
	r->e = tessGetElements(t);
	r->m = tessGetElementLayerMasks(t);
	TASK_CHECK(r->rc == 1);
	return 0;
}

static int runScene(const Scene *s, int layerCount, const int *rules,
					const unsigned char *accept, int elementType, int polySize,
					int cdt, int reverseContours, TESSalloc *alloc, Res *r)
{
	TESStesselator *t = tessNewTess(alloc);
	TASK_CHECK(t != NULL);
	if (collectScene(t, s, layerCount, rules, accept, elementType, polySize,
					 cdt, reverseContours, r) != 0) {
		tessDeleteTess(t);
		return 1;
	}
	return 0;
}

static void resDelete(Res *r)
{
	if (r && r->t)
		tessDeleteTess(r->t);
	if (r)
		memset(r, 0, sizeof(*r));
}

/* ------------------------------------------------------------------ */
/* Core verification: labels, no interface crossing, adjacency         */
/* ------------------------------------------------------------------ */

/* Check every emitted polygon against the independent probe.  For connected
** output every shared edge is checked both directions and the probe on the
** neighbor side must carry the neighbor's mask.  Returns the number of
** cross-mask (material interface) shared edges seen. */
static int verifyPolygons(const Scene *s, int layerCount, const int *rules,
						  const unsigned char *accept, const Res *r,
						  int *interfaceEdges)
{
	int i, j, k;
	int iface = 0;

	if (interfaceEdges) *interfaceEdges = 0;
	TASK_CHECK(r->rc == 1);
	TASK_CHECK(r->count >= 0);
	TASK_CHECK(r->nv >= 0);
	if (r->count > 0) {
		TASK_CHECK(r->v != NULL);
		TASK_CHECK(r->e != NULL);
		TASK_CHECK(r->m != NULL);
	}
	for (i = 0; i < r->nv * 2; ++i)
		TASK_CHECK(isfinite((double)r->v[i]));

	for (i = 0; i < r->count; ++i) {
		unsigned int m = r->m[i];
		const TESSindex *poly;
		int n;
		double area;
		TASK_CHECK(m < (1u << layerCount));
		TASK_CHECK(accept[m] != 0);

		poly = elemPoly(r, i);
		n = elemVertexCount(r, i);
		TASK_CHECK(n >= 3);
		TASK_CHECK(n <= r->ps);
		for (j = 0; j < n; ++j) {
			TASK_CHECK(poly[j] >= 0 && poly[j] < r->nv);
			TASK_CHECK(isfinite((double)r->v[2 * poly[j]]));
			TASK_CHECK(isfinite((double)r->v[2 * poly[j] + 1]));
		}

		area = polygonSignedArea(r, i);
		TASK_CHECK(area > -1e-5); /* output loops are CCW for normal +Z */
		/* The sweep/tessellator may emit a zero-area collinear artifact
		** triangle for pathological vertex-on-diagonal coincidences (the task
		** allows contact/collinear input).  Such an element has no interior
		** and no well-defined inside side, so only structural checks apply;
		** all real-area polygons get the full probe treatment below. */
		{
			int degenerate = (fabs(area) < 1e-6);

			/* Dense strictly-interior barycentric lattice of the fan triangles:
			** a polygon spanning a material interface would yield probes with a
			** different mask. */
			if (!degenerate) {
				DPt p0 = vertexPoint(r, poly[0]);
				for (k = 1; k + 1 < n; ++k) {
					DPt p1 = vertexPoint(r, poly[k]);
					DPt p2 = vertexPoint(r, poly[k + 1]);
					int ia, ib, ic;
					for (ia = 1; ia <= 4; ++ia) {
						for (ib = 1; ib <= 5 - ia; ++ib) {
							ic = 6 - ia - ib;
							if (ic < 1) continue;
							DPt q;
							q.x = (ia * p0.x + ib * p1.x + ic * p2.x) / 6.0;
							q.y = (ia * p0.y + ib * p1.y + ic * p2.y) / 6.0;
							TASK_CHECK(sceneMaskAt(s, layerCount, rules, q) == m);
						}
					}
					{
						DPt cq;
						cq.x = (p0.x + p1.x + p2.x) / 3.0;
						cq.y = (p0.y + p1.y + p2.y) / 3.0;
						TASK_CHECK(sceneMaskAt(s, layerCount, rules, cq) == m);
					}
				}
			}

			/* Every directed edge: a small offset to the LEFT (polygon interior,
			** loops are CCW) must carry this element's mask. */
			for (j = 0; j < n; ++j) {
				DPt a = vertexPoint(r, poly[j]);
				DPt b = vertexPoint(r, poly[(j + 1) % n]);
				double dx = b.x - a.x, dy = b.y - a.y;
				double len = sqrt(dx * dx + dy * dy);
				double mx = (a.x + b.x) * 0.5;
				double my = (a.y + b.y) * 0.5;
				DPt ql, qr;
				TASK_CHECK(len > 1e-9);
				ql.x = mx + (-dy / len) * LB_PROBE_EPS;
				ql.y = my + ( dx / len) * LB_PROBE_EPS;
				qr.x = mx - (-dy / len) * LB_PROBE_EPS;
				qr.y = my - ( dx / len) * LB_PROBE_EPS;
				if (!degenerate)
					TASK_CHECK(sceneMaskAt(s, layerCount, rules, ql) == m);

				if (r->connected) {
					const TESSindex *nei = elemNei(r, i);
					TESSindex nb = nei[j];
					if (nb != TESS_UNDEF) {
						const TESSindex *npoly;
						const TESSindex *nnei;
						int nn, found = -1, kk;
						TASK_CHECK(nb >= 0 && nb < r->count);
						nn = elemVertexCount(r, nb);
						npoly = elemPoly(r, nb);
						nnei = elemNei(r, nb);
						/* The shared edge must appear reversed in the neighbour's
						** vertex list and point back at this element. */
						for (kk = 0; kk < nn; ++kk) {
							if (npoly[kk] == poly[(j + 1) % n] &&
								npoly[(kk + 1) % nn] == poly[j]) {
								found = kk;
								break;
							}
						}
						TASK_CHECK(found >= 0);
						TASK_CHECK(nnei[found] == i);
						/* The right-offset probe is the neighbour's interior and
						** must carry the neighbour's label. */
						if (!degenerate)
							TASK_CHECK(sceneMaskAt(s, layerCount, rules, qr) == r->m[nb]);
						if (r->m[nb] != m)
							++iface;
					}
				}
			}
		}
	}
	if (interfaceEdges) *interfaceEdges = iface;
	return 0;
}

/* Aggregate emitted area per mask and compare with the exact table.  Only
** masks selected by accept[] are expected in the output; rejected masks must
** have zero emitted area. */
static int verifyMaskAreas(const Res *r, int layerCount,
						   const unsigned char *accept,
						   const double expected[1 << LB_MAX_LC], double tol)
{
	double got[1 << LB_MAX_LC];
	int mask;
	memset(got, 0, sizeof(got));
	for (mask = 0; mask < r->count; ++mask)
		got[r->m[mask]] += polygonSignedArea(r, mask);
	for (mask = 0; mask < (1 << layerCount); ++mask) {
		if (!accept[mask]) {
			TASK_CHECK(got[mask] == 0.0);
			continue;
		}
		{
			double t = tol + 1e-4 * fabs(expected[mask]);
			TASK_CHECK(fabs(got[mask] - expected[mask]) <= t);
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Boundary contour inspection                                         */
/* ------------------------------------------------------------------ */

static int boundaryContourCount(const Res *r)
{
	return r->count; /* elements are [base,count] pairs */
}

static int boundaryContourVerts(const Res *r, int ci, int *base, int *cnt)
{
	*base = r->e[ci * 2];
	*cnt = r->e[ci * 2 + 1];
	TASK_CHECK(*base >= 0 && *cnt >= 3);
	TASK_CHECK(*base + *cnt <= r->nv);
	return 0;
}

/* Collect all directed boundary segments. */
static int collectBoundarySegments(const Res *r, DSeg *out, int maxSeg, int *nseg)
{
	int ci, total = 0;
	*nseg = 0;
	for (ci = 0; ci < r->count; ++ci) {
		int base, cnt, k;
		if (boundaryContourVerts(r, ci, &base, &cnt) != 0)
			return 1;
		for (k = 0; k < cnt; ++k) {
			TESSindex ia = (TESSindex)(base + k);
			TESSindex ib = (TESSindex)(base + (k + 1) % cnt);
			DPt a = vertexPoint(r, ia);
			DPt b = vertexPoint(r, ib);
			TASK_CHECK(*nseg < maxSeg);
			out[*nseg].x1 = a.x; out[*nseg].y1 = a.y;
			out[*nseg].x2 = b.x; out[*nseg].y2 = b.y;
			++*nseg;
			++total;
		}
	}
	return 0;
}

static int directedSegPresent(const DSeg *segs, int n, double x1, double y1,
							  double x2, double y2, double tol, int *used)
{
	int i;
	for (i = 0; i < n; ++i) {
		if (used[i]) continue;
		if (fabs(segs[i].x1 - x1) <= tol && fabs(segs[i].y1 - y1) <= tol &&
			fabs(segs[i].x2 - x2) <= tol && fabs(segs[i].y2 - y2) <= tol) {
			used[i] = 1;
			return 1;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Shared scenes                                                       */
/* ------------------------------------------------------------------ */

/* Three staggered rectangles; the mask area table is hand-anchored below. */
static void buildTruthScene(Scene *s)
{
	sceneInit(s);
	sceneAddRect(s, 0, 0, 0, 5, 5, 1);  /* A */
	sceneAddRect(s, 1, 3, 1, 8, 6, 1);  /* B */
	sceneAddRect(s, 2, 1, 3, 4, 9, 1);  /* C */
}

/* Two adjacent rectangles sharing the full x=4 edge, traversed in opposite
** directions by the two layers (cross-layer reverse coincidence, scalar
** winding would cancel to zero on the interface). */
static void buildInterfaceScene(Scene *s)
{
	sceneInit(s);
	sceneAddRect(s, 0, 0, 0, 4, 4, 1);  /* left block, mask bit 0 */
	sceneAddRect(s, 1, 4, 0, 8, 4, 1);  /* right block, mask bit 1 */
}

/* Rectangles touching along a partially overlapping collinear segment y=4,
** x in [2,6], with opposite edge directions. */
static void buildPartialScene(Scene *s)
{
	sceneInit(s);
	sceneAddRect(s, 0, 0, 0, 6, 4, 1);  /* lower block */
	sceneAddRect(s, 1, 2, 4, 8, 8, 1);  /* upper block */
}

/* One layer, outer CCW rect with a CW rectangular hole. */
static void buildHoleScene(Scene *s)
{
	sceneInit(s);
	sceneAddRect(s, 0, 0, 0, 10, 10, 1);
	sceneAddRect(s, 0, 3, 3, 7, 7, 0);  /* clockwise hole */
}

/* Self-intersecting bowtie (0,0)-(2,2)-(2,0)-(0,2). */
static void buildBowtieScene(Scene *s)
{
	static const DPt pts[4] = {
		{ 0.0, 0.0 }, { 2.0, 2.0 }, { 2.0, 0.0 }, { 0.0, 2.0 }
	};
	sceneInit(s);
	sceneAddContour(s, 0, pts, 4);
}

/* Three layers with deliberately mixed rules. */
static void buildMixedRulesScene(Scene *s)
{
	sceneInit(s);
	/* layer 0, NONZERO: simple square */
	sceneAddRect(s, 0, 0, 0, 4, 4, 1);
	/* layer 1, ODD: outer square plus same-orientation inner square, so the
	** inner square has winding 2 and drops out under ODD. */
	sceneAddRect(s, 1, 0, 0, 6, 6, 1);
	sceneAddRect(s, 1, 1, 1, 5, 5, 1);
	/* layer 2, ABS_GEQ_TWO: two overlapping squares, only the overlap has
	** winding magnitude >= 2. */
	sceneAddRect(s, 2, 2, 2, 6, 6, 1);
	sceneAddRect(s, 2, 3, 3, 7, 7, 1);
}

/* ================================================================== */
/* GROUP: layers                                                       */
/* ================================================================== */

static int case_layers_truth_table(void)
{
	Scene s;
	static const int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	double expected[1 << 3];
	/* Hand-computed exact mask areas for buildTruthScene() (see derivation
	** in the test notes): masks 1,2,4 are the single-layer cells, 3/5/6
	** pair overlaps and 7 the triple overlap. */
	const double anchor[8] = { 19.0, 13.0, 16.0, 6.0, 11.0, 4.0, 1.0, 2.0 };
	int pattern, k;

	buildTruthScene(&s);
	rectMaskAreas(&s, 3, rules, expected);
	for (k = 0; k < 8; ++k)
		TASK_CHECK(fabs(expected[k] - anchor[k]) < 1e-9);

	/* Six boolean selections covering exact-mask intersection, per-layer
	** union, difference and the full non-empty union. */
	for (pattern = 0; pattern < 6; ++pattern) {
		unsigned char accept[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
		Res r;
		const char *tag;
		switch (pattern) {
		case 0: /* exact A&B only (mask 3) */
			accept[3] = 1; tag = "exact-ab"; break;
		case 1: /* all cells occupied by layer 0 (A) */
			for (k = 0; k < 8; ++k) if (k & 1) accept[k] = 1;
			tag = "layer0-union"; break;
		case 2: /* A minus (B union C): A-only mask 1 */
			accept[1] = 1; tag = "a-difference"; break;
		case 3: /* full union of all three layers */
			for (k = 1; k < 8; ++k) accept[k] = 1;
			tag = "full-union"; break;
		case 4: /* triple intersection mask 7 */
			accept[7] = 1; tag = "triple-intersection"; break;
		default: /* (B union C) minus A: masks 2,4,6 */
			accept[2] = accept[4] = accept[6] = 1;
			tag = "bc-minus-a"; break;
		}
		(void)tag;
		if (runScene(&s, 3, rules, accept, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
			return 1;
		if (verifyPolygons(&s, 3, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
		if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
		/* Every emitted label must be one the table accepts. */
		for (k = 0; k < r.count; ++k)
			TASK_CHECK(accept[r.m[k]] != 0);
		resDelete(&r);
	}

	/* A connected + CDT run on the full union exercises the same truth
	** scene through connectivity output. */
	{
		unsigned char accept[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
		Res r;
		int iface = -1;
		if (runScene(&s, 3, rules, accept, TESS_CONNECTED_POLYGONS, 3, 1, 0,
					 NULL, &r) != 0)
			return 1;
		if (verifyPolygons(&s, 3, rules, accept, &r, &iface) != 0) { resDelete(&r); return 1; }
		if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
		TASK_CHECK(iface > 0); /* the staggered rects have mask boundaries */
		resDelete(&r);
	}
	return 0;
}

static int case_layers_mixed_rules(void)
{
	Scene s;
	static const int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_ODD, TESS_WINDING_ABS_GEQ_TWO
	};
	double expected[8];
	unsigned char accept[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
	Res r;
	buildMixedRulesScene(&s);
	rectMaskAreas(&s, 3, rules, expected);

	if (runScene(&s, 3, rules, accept, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 3, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	/* Anchor the distinctive ABS_GEQ_TWO overlap: the only cells where layer
	** 2's bit is set have total analytic area 9 (the [3,6]x[3,6] overlap). */
	{
		double bit2Area = expected[4] + expected[5] + expected[6] + expected[7];
		TASK_CHECK(fabs(bit2Area - 9.0) < 1e-9);
	}
	resDelete(&r);

	/* Same configuration through connected polygons with CDT and larger
	** poly size: mask identity must survive flipping and merging. */
	if (runScene(&s, 3, rules, accept, TESS_CONNECTED_POLYGONS, 4, 1, 0,
				 NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 3, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 3, accept, expected, 3e-3) != 0) { resDelete(&r); return 1; }
	resDelete(&r);
	return 0;
}

static int case_layers_holes_and_multicontours(void)
{
	Scene s;
	static const int nz[1] = { TESS_WINDING_NONZERO };
	static const int odd[1] = { TESS_WINDING_ODD };
	unsigned char acc1[2] = { 0, 1 };
	double expected[2];
	Res r;

	/* Orientation hole: outer CCW + inner CW, NONZERO keeps the frame. */
	buildHoleScene(&s);
	rectMaskAreas(&s, 1, nz, expected);
	TASK_CHECK(fabs(expected[1] - 84.0) < 1e-9);
	TASK_CHECK(fabs(expected[0] - 16.0) < 1e-9);
	if (runScene(&s, 1, nz, acc1, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 1, nz, acc1, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 1, acc1, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	/* polySize>3 convex grouping must not fill the hole. */
	if (runScene(&s, 1, nz, acc1, TESS_CONNECTED_POLYGONS, 8, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 1, nz, acc1, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 1, acc1, expected, 3e-3) != 0) { resDelete(&r); return 1; }
	resDelete(&r);

	/* Same outer/inner geometry but both contours CCW: NONZERO sees winding
	** 2 in the hole and keeps it; ODD excludes it (parity hole). */
	sceneInit(&s);
	sceneAddRect(&s, 0, 0, 0, 10, 10, 1);
	sceneAddRect(&s, 0, 3, 3, 7, 7, 1);
	rectMaskAreas(&s, 1, nz, expected);
	TASK_CHECK(fabs(expected[1] - 100.0) < 1e-9);
	if (runScene(&s, 1, nz, acc1, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyMaskAreas(&r, 1, acc1, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	resDelete(&r);
	rectMaskAreas(&s, 1, odd, expected);
	TASK_CHECK(fabs(expected[1] - 84.0) < 1e-9);
	if (runScene(&s, 1, odd, acc1, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 1, odd, acc1, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 1, acc1, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	resDelete(&r);

	/* Multiple disjoint contours in one layer: areas add and every label is
	** the single layer mask. */
	sceneInit(&s);
	sceneAddRect(&s, 0, 0, 0, 2, 2, 1);   /* area 4 */
	sceneAddRect(&s, 0, 5, 5, 8, 9, 1);   /* area 12 */
	rectMaskAreas(&s, 1, nz, expected);
	TASK_CHECK(fabs(expected[1] - 16.0) < 1e-9);
	if (runScene(&s, 1, nz, acc1, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 1, nz, acc1, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 1, acc1, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	TASK_CHECK(r.count >= 2);
	resDelete(&r);
	return 0;
}

static int case_layers_self_intersection(void)
{
	Scene s;
	static const int rules[5] = {
		TESS_WINDING_ODD, TESS_WINDING_NONZERO, TESS_WINDING_POSITIVE,
		TESS_WINDING_NEGATIVE, TESS_WINDING_ABS_GEQ_TWO
	};
	/* Bowtie lobes are the triangles (1,1)-(2,2)-(2,0) and
	** (0,0)-(0,2)-(1,1), each of area 1; ODD/NONZERO keep both (total 2),
	** POSITIVE/NEGATIVE keep one oriented lobe (area 1), ABS_GEQ_TWO none. */
	const double wantArea[5] = { 2.0, 2.0, 1.0, 1.0, 0.0 };
	const int wantCount[5] = { 2, 2, 1, 1, 0 };
	unsigned char acc1[2] = { 0, 1 };
	int ri;
	buildBowtieScene(&s);
	for (ri = 0; ri < 5; ++ri) {
		Res r;
		double got;
		if (runScene(&s, 1, &rules[ri], acc1, TESS_POLYGONS, 3,
					 ri == 1 ? 1 : 0, 0, NULL, &r) != 0)
			return 1;
		if (wantArea[ri] == 0.0) {
			TASK_CHECK(r.count == 0);
			TASK_CHECK(r.m == NULL);
			resDelete(&r);
			continue;
		}
		if (verifyPolygons(&s, 1, &rules[ri], acc1, &r, NULL) != 0) { resDelete(&r); return 1; }
		got = 0.0;
		{
			int i;
			for (i = 0; i < r.count; ++i)
				got += polygonSignedArea(&r, i);
		}
		TASK_CHECK(fabs(got - wantArea[ri]) < 2e-3);
		TASK_CHECK(r.count == wantCount[ri]);
		resDelete(&r);
	}
	return 0;
}

static int case_layers_input_order_and_stride(void)
{
	Scene canonical, reordered;
	static const int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	double expected[8], a1[8], a2[8], a3[8];
	unsigned char accept[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
	Res r;
	int i;

	buildTruthScene(&canonical);
	rectMaskAreas(&canonical, 3, rules, expected);

	/* Add the same contours in a permuted layer/contour order. */
	sceneInit(&reordered);
	sceneAddRect(&reordered, 2, 1, 3, 4, 9, 1);  /* C first */
	sceneAddRect(&reordered, 0, 0, 0, 5, 5, 1);  /* A second */
	sceneAddRect(&reordered, 1, 3, 1, 8, 6, 1);  /* B third */
	rectMaskAreas(&reordered, 3, rules, a2);
	for (i = 0; i < 8; ++i)
		TASK_CHECK(fabs(a2[i] - expected[i]) < 1e-9);

	if (runScene(&canonical, 3, rules, accept, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&canonical, 3, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	memset(a1, 0, sizeof a1);
	for (i = 0; i < r.count; ++i) a1[r.m[i]] += polygonSignedArea(&r, i);
	resDelete(&r);

	if (runScene(&reordered, 3, rules, accept, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&reordered, 3, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	memset(a3, 0, sizeof a3);
	for (i = 0; i < r.count; ++i) a3[r.m[i]] += polygonSignedArea(&r, i);
	/* Add-order permutation must not change the per-mask area result. */
	for (i = 0; i < 8; ++i)
		TASK_CHECK(fabs(a1[i] - a3[i]) < 1e-3);
	resDelete(&r);

	/* Stride with padding: feed vertices through a struct with extra bytes. */
	{
		struct PaddedVertex { TESSreal x, y; int pad; };
		struct PaddedVertex pv[4] = {
			{ (TESSreal)0, (TESSreal)0, 0 },
			{ (TESSreal)3, (TESSreal)0, 0 },
			{ (TESSreal)3, (TESSreal)3, 0 },
			{ (TESSreal)0, (TESSreal)3, 0 }
		};
		TESStesselator *t = tessNewTess(NULL);
		static const int r1[1] = { TESS_WINDING_NONZERO };
		unsigned char acc1[2] = { 0, 1 };
		TESSreal normal[3] = { 0, 0, 1 };
		Res rr;
		Scene ss;
		double exp1[2];
		DPt pts[4] = { {0,0},{3,0},{3,3},{0,3} };
		sceneInit(&ss);
		sceneAddContour(&ss, 0, pts, 4);
		rectMaskAreas(&ss, 1, r1, exp1);
		TASK_CHECK(t != NULL);
		tessAddContourLayer(t, 0, 2, pv, (int)sizeof(struct PaddedVertex), 4);
		TASK_CHECK(tessTesselateLayers(t, 1, r1, acc1, TESS_POLYGONS, 3, 2, normal) == 1);
		memset(&rr, 0, sizeof rr);
		rr.t = t; rr.rc = 1; rr.etype = TESS_POLYGONS; rr.ps = 3; rr.connected = 0;
		rr.count = tessGetElementCount(t); rr.nv = tessGetVertexCount(t);
		rr.v = tessGetVertices(t); rr.e = tessGetElements(t); rr.m = tessGetElementLayerMasks(t);
		TASK_CHECK(rr.count >= 2);
		if (verifyPolygons(&ss, 1, r1, acc1, &rr, NULL) != 0) return 1;
		if (verifyMaskAreas(&rr, 1, acc1, exp1, 2e-3) != 0) return 1;
		tessDeleteTess(t);
	}

	/* reverseContours reverses each layer's directed winding: a CCW square
	** under TESS_WINDING_POSITIVE becomes negatively wound and is empty. */
	{
		Scene ss;
		static const int rp[1] = { TESS_WINDING_POSITIVE };
		unsigned char acc1[2] = { 0, 1 };
		Res rr;
		buildTruthScene(&ss); /* not used; build a fresh single square */
		sceneInit(&ss);
		sceneAddRect(&ss, 0, 0, 0, 4, 4, 1);
		if (runScene(&ss, 1, rp, acc1, TESS_POLYGONS, 3, 0, 1, NULL, &rr) != 0)
			return 1;
		TASK_CHECK(rr.count == 0);
		TASK_CHECK(rr.m == NULL);
		resDelete(&rr);
		/* Without reversal the same config keeps the square (area 16). */
		if (runScene(&ss, 1, rp, acc1, TESS_POLYGONS, 3, 0, 0, NULL, &rr) != 0)
			return 1;
		{
			double got = 0.0; int ii;
			for (ii = 0; ii < rr.count; ++ii) got += polygonSignedArea(&rr, ii);
			TASK_CHECK(fabs(got - 16.0) < 2e-3);
		}
		resDelete(&rr);
	}
	return 0;
}

/* ================================================================== */
/* GROUP: interfaces                                                   */
/* ================================================================== */

static int checkInterfaceSegment(const Res *r, double x1, double y1,
								 double x2, double y2, int *foundCross)
{
	int i, j;
	int cross = 0;
	*foundCross = 0;
	for (i = 0; i < r->count; ++i) {
		if (!r->connected) continue;
		{
			const TESSindex *poly = elemPoly(r, i);
			const TESSindex *nei = elemNei(r, i);
			int n = elemVertexCount(r, i);
			for (j = 0; j < n; ++j) {
				TESSindex nb = nei[j];
				DPt a = vertexPoint(r, poly[j]);
				DPt b = vertexPoint(r, poly[(j + 1) % n]);
				if (nb != TESS_UNDEF && r->m[nb] != r->m[i]) {
					++cross;
					if ((fabs(a.x - x1) < 1e-3 && fabs(a.y - y1) < 1e-3 &&
						 fabs(b.x - x2) < 1e-3 && fabs(b.y - y2) < 1e-3) ||
						(fabs(a.x - x2) < 1e-3 && fabs(a.y - y2) < 1e-3 &&
						 fabs(b.x - x1) < 1e-3 && fabs(b.y - y1) < 1e-3))
						*foundCross = 1;
				}
			}
		}
	}
	return cross;
}

static int case_interfaces_cross_layer_coincident(void)
{
	Scene s;
	static const int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 0 };
	double expected[4] = { 0.0, 16.0, 16.0, 0.0 };
	struct Combo { int etype, ps, cdt, connected; } combos[] = {
		{ TESS_CONNECTED_POLYGONS, 3, 0, 1 },
		{ TESS_CONNECTED_POLYGONS, 3, 1, 1 },
		{ TESS_POLYGONS,            3, 0, 0 },
		{ TESS_POLYGONS,            3, 1, 0 },
		{ TESS_CONNECTED_POLYGONS, 8, 0, 1 },
		{ TESS_CONNECTED_POLYGONS, 8, 1, 1 },
		{ TESS_POLYGONS,            8, 0, 0 },
	};
	unsigned ci;
	buildInterfaceScene(&s);
	for (ci = 0; ci < sizeof(combos) / sizeof(combos[0]); ++ci) {
		Res r;
		int iface = 0, foundSeg = 0, cross;
		if (runScene(&s, 2, rules, accept, combos[ci].etype, combos[ci].ps,
					 combos[ci].cdt, 0, NULL, &r) != 0)
			return 1;
		TASK_CHECK(r.connected == combos[ci].connected);
		if (verifyPolygons(&s, 2, rules, accept, &r, &iface) != 0) { resDelete(&r); return 1; }
		if (verifyMaskAreas(&r, 2, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
		if (combos[ci].connected) {
			cross = checkInterfaceSegment(&r, 4.0, 0.0, 4.0, 4.0, &foundSeg);
			TASK_CHECK(cross >= 1);
			TASK_CHECK(foundSeg == 1); /* the full x=4 interface is a shared directed edge */
			TASK_CHECK(iface >= 1);
			/* polySize>3 merges each rect into one polygon: exactly 2 labels */
			if (combos[ci].ps > 3)
				TASK_CHECK(r.count == 2);
		}
		resDelete(&r);
	}

	/* The same geometry with the right layer contour reversed and an
	** orientation-sensitive rule must keep independent layer identity:
	** layer 1 (CW) does not occupy under POSITIVE, so the square carries
	** mask 1 only even though the coincident edges carry opposite deltas. */
	{
		Scene s2;
		static const int rules2[2] = { TESS_WINDING_NONZERO, TESS_WINDING_POSITIVE };
		unsigned char acc2[4] = { 0, 1, 0, 0 };
		Res r;
		sceneInit(&s2);
		sceneAddRect(&s2, 0, 0, 0, 4, 4, 1);   /* CCW layer 0 */
		sceneAddRect(&s2, 1, 0, 0, 4, 4, 0);   /* same square CW layer 1 */
		if (runScene(&s2, 2, rules2, acc2, TESS_POLYGONS, 3, 0, 0, NULL, &r) != 0)
			return 1;
		TASK_CHECK(r.count >= 2);
		{
			int ii;
			for (ii = 0; ii < r.count; ++ii)
				TASK_CHECK(r.m[ii] == 1);
		}
		{
			double got = 0.0; int ii;
			for (ii = 0; ii < r.count; ++ii) got += polygonSignedArea(&r, ii);
			TASK_CHECK(fabs(got - 16.0) < 2e-3);
		}
		resDelete(&r);
	}
	return 0;
}

static int case_interfaces_partial_coincident(void)
{
	Scene s;
	static const int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 0 };
	double expected[4] = { 0.0, 24.0, 24.0, 0.0 };
	Res r;
	int iface = 0, foundSeg = 0;

	buildPartialScene(&s);

	if (runScene(&s, 2, rules, accept, TESS_CONNECTED_POLYGONS, 3, 0, 0,
				 NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 2, rules, accept, &r, &iface) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 2, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	TASK_CHECK(iface >= 1);
	checkInterfaceSegment(&r, 2.0, 4.0, 6.0, 4.0, &foundSeg);
	TASK_CHECK(foundSeg == 1); /* partial overlap [2,6] is the interface */
	resDelete(&r);

	/* CDT on and convex grouping must keep the partial interface. */
	if (runScene(&s, 2, rules, accept, TESS_CONNECTED_POLYGONS, 8, 1, 0,
				 NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 2, rules, accept, &r, &iface) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 2, accept, expected, 3e-3) != 0) { resDelete(&r); return 1; }
	TASK_CHECK(r.count == 2); /* two pentagons (collinear split vertices) */
	checkInterfaceSegment(&r, 2.0, 4.0, 6.0, 4.0, &foundSeg);
	TASK_CHECK(foundSeg == 1);
	resDelete(&r);

	/* Plain polygons (no connectivity array) still satisfy the one-sided
	** probe invariant and area table. */
	if (runScene(&s, 2, rules, accept, TESS_POLYGONS, 3, 1, 0, NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 2, rules, accept, &r, NULL) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 2, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	resDelete(&r);
	return 0;
}

static int case_interfaces_adjacency_probes(void)
{
	Scene s;
	static const int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	unsigned char accept[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
	double expected[8];
	Res r;
	int iface = 0;
	buildTruthScene(&s);
	rectMaskAreas(&s, 3, rules, expected);
	/* Connected triangles with CDT: exhaustive bidirectional adjacency and
	** two-sided label probes over the whole three-layer arrangement. */
	if (runScene(&s, 3, rules, accept, TESS_CONNECTED_POLYGONS, 3, 1, 0,
				 NULL, &r) != 0)
		return 1;
	if (verifyPolygons(&s, 3, rules, accept, &r, &iface) != 0) { resDelete(&r); return 1; }
	if (verifyMaskAreas(&r, 3, accept, expected, 2e-3) != 0) { resDelete(&r); return 1; }
	TASK_CHECK(iface > 0);
	/* Every neighbor index must be reciprocated exactly (already checked in
	** verifyPolygons); additionally count the connected adjacency edges. */
	{
		int edges = 0, i, j;
		for (i = 0; i < r.count; ++i) {
			const TESSindex *nei = elemNei(&r, i);
			int n = elemVertexCount(&r, i);
			for (j = 0; j < n; ++j)
				if (nei[j] != TESS_UNDEF) ++edges;
		}
		TASK_CHECK(edges >= 2 * (r.count - 1)); /* connected mesh patch */
	}
	resDelete(&r);
	return 0;
}

static int case_interfaces_boundary_contours(void)
{
	Res r;
	DSeg segs[128];
	int nseg = 0;
	int used[128];
	DSeg expectedIface[6];
	DSeg expectedHole[8];
	int i;

	/* --- Two adjacent accepted blocks: boundary is the overall outer
	** rectangle split at the shared corners; the x=4 material line must not
	** appear and the mask query must be empty. --- */
	{
		Scene s;
		static const int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
		unsigned char accept[4] = { 0, 1, 1, 0 };
		buildInterfaceScene(&s);
		if (runScene(&s, 2, rules, accept, TESS_BOUNDARY_CONTOURS, 3, 0, 0,
					 NULL, &r) != 0)
			return 1;
		TASK_CHECK(r.m == NULL); /* boundary output has no masks */
		TASK_CHECK(r.count == 1); /* one outer loop (collinear split verts) */
		if (collectBoundarySegments(&r, segs, 128, &nseg) != 0)
			return 1;
		TASK_CHECK(nseg == 6); /* bottom/top split at x=4 plus sides */
		memset(used, 0, sizeof(used));
		expectedIface[0] = (DSeg){ 0,0, 4,0 };
		expectedIface[1] = (DSeg){ 4,0, 8,0 };
		expectedIface[2] = (DSeg){ 8,0, 8,4 };
		expectedIface[3] = (DSeg){ 8,4, 4,4 };
		expectedIface[4] = (DSeg){ 4,4, 0,4 };
		expectedIface[5] = (DSeg){ 0,4, 0,0 };
		for (i = 0; i < 6; ++i)
			TASK_CHECK(directedSegPresent(segs, nseg, expectedIface[i].x1,
										  expectedIface[i].y1, expectedIface[i].x2,
										  expectedIface[i].y2, 1e-3, used));
		for (i = 0; i < nseg; ++i) {
			/* no segment may run along the material interface x=4 */
			TASK_CHECK(!(fabs(segs[i].x1 - 4.0) < 1e-3 &&
						 fabs(segs[i].x2 - 4.0) < 1e-3));
		}
		/* signed area of the outer loop is 32 */
		{
			int base, cnt, k; double a = 0;
			boundaryContourVerts(&r, 0, &base, &cnt);
			for (k = 0; k < cnt; ++k) {
				DPt p = vertexPoint(&r, base + k);
				DPt q = vertexPoint(&r, base + (k + 1) % cnt);
				a += p.x * q.y - p.y * q.x;
			}
			TASK_CHECK(fabs(a * 0.5 - 32.0) < 1e-3);
		}
		resDelete(&r);
	}

	/* --- Orientation hole: outer CCW + inner CW boundary loops, total
	** signed area 84, both directed loops present. --- */
	{
		Scene s;
		static const int rules[1] = { TESS_WINDING_NONZERO };
		unsigned char acc1[2] = { 0, 1 };
		buildHoleScene(&s);
		if (runScene(&s, 1, rules, acc1, TESS_BOUNDARY_CONTOURS, 3, 0, 0,
					 NULL, &r) != 0)
			return 1;
		TASK_CHECK(r.m == NULL);
		TASK_CHECK(r.count == 2); /* outer + inner */
		if (collectBoundarySegments(&r, segs, 128, &nseg) != 0)
			return 1;
		TASK_CHECK(nseg == 8);
		memset(used, 0, sizeof(used));
		expectedHole[0] = (DSeg){ 0,0, 10,0 };
		expectedHole[1] = (DSeg){ 10,0, 10,10 };
		expectedHole[2] = (DSeg){ 10,10, 0,10 };
		expectedHole[3] = (DSeg){ 0,10, 0,0 };
		/* inner hole is CW: (3,3)->(3,7)->(7,7)->(7,3) */
		expectedHole[4] = (DSeg){ 3,3, 3,7 };
		expectedHole[5] = (DSeg){ 3,7, 7,7 };
		expectedHole[6] = (DSeg){ 7,7, 7,3 };
		expectedHole[7] = (DSeg){ 7,3, 3,3 };
		for (i = 0; i < 8; ++i)
			TASK_CHECK(directedSegPresent(segs, nseg, expectedHole[i].x1,
										  expectedHole[i].y1, expectedHole[i].x2,
										  expectedHole[i].y2, 1e-3, used));
		{
			double total = 0; int ci;
			for (ci = 0; ci < r.count; ++ci) {
				int base, cnt, k;
				boundaryContourVerts(&r, ci, &base, &cnt);
				for (k = 0; k < cnt; ++k) {
					DPt p = vertexPoint(&r, base + k);
					DPt q = vertexPoint(&r, base + (k + 1) % cnt);
					total += p.x * q.y - p.y * q.x;
				}
			}
			TASK_CHECK(fabs(total * 0.5 - 84.0) < 1e-3);
		}
		resDelete(&r);
	}
	return 0;
}

/* ================================================================== */
/* GROUP: lifecycle                                                     */
/* ================================================================== */

static int case_lifecycle_initial_and_invalid(void)
{
	TESStesselator *t;
	Scene s;
	static const int rules2[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	static const int badRules[2] = { 99, TESS_WINDING_NONZERO };
	unsigned char accept4[4] = { 0, 1, 1, 0 };
	unsigned char badAccept0[4] = { 1, 1, 1, 1 };

	/* Fresh object: all queries empty, status OK. */
	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);
	TASK_CHECK(tessGetVertexCount(t) == 0);
	TASK_CHECK(tessGetElementCount(t) == 0);
	TASK_CHECK(tessGetVertices(t) == NULL);
	TASK_CHECK(tessGetElements(t) == NULL);
	TASK_CHECK(tessGetVertexIndices(t) == NULL);
	TASK_CHECK(tessGetElementLayerMasks(t) == NULL);
	TASK_CHECK(tessGetStatus(t) == TESS_STATUS_OK);
	tessDeleteTess(t);

	buildInterfaceScene(&s);

	/* Helper: build a collected tess and run one invalid configuration. */
	#define LB_INVALID_TRIAL(label, lc, rr, aa, et, ps, addLayer) do { \
		TESStesselator *tt = tessNewTess(NULL); \
		int li; \
		TASK_CHECK(tt != NULL); \
		for (li = 0; li < s.nc; ++li) \
			tessAddContourLayer(tt, s.c[li].layer, 2, \
				(const TESSreal[]){ (TESSreal)s.c[li].p[0].x, (TESSreal)s.c[li].p[0].y, \
				                    (TESSreal)s.c[li].p[1].x, (TESSreal)s.c[li].p[1].y, \
				                    (TESSreal)s.c[li].p[2].x, (TESSreal)s.c[li].p[2].y, \
				                    (TESSreal)s.c[li].p[3].x, (TESSreal)s.c[li].p[3].y }, \
				2 * (int)sizeof(TESSreal), 4); \
		if (addLayer) \
			tessAddContourLayer(tt, addLayer, 2, (const TESSreal[]){0,0,1,0,1,1,0,1}, \
				2*(int)sizeof(TESSreal), 4); \
		TASK_CHECK(tessTesselateLayers(tt, (lc), (rr), (aa), (et), (ps), 2, \
			(const TESSreal[]){0,0,1}) == 0); \
		TASK_CHECK(tessGetStatus(tt) == TESS_STATUS_INVALID_INPUT); \
		TASK_CHECK(tessGetElementLayerMasks(tt) == NULL); \
		TASK_CHECK(tessGetElementCount(tt) == 0); \
		TASK_CHECK(tessGetElements(tt) == NULL); \
		tessDeleteTess(tt); \
		(void)label; \
	} while (0)

	LB_INVALID_TRIAL("layerCount0", 0, rules2, accept4, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("layerCount9", 9, rules2, accept4, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("rulesNull", 2, NULL, accept4, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("badRule", 2, badRules, accept4, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("acceptNull", 2, rules2, NULL, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("accept0", 2, rules2, badAccept0, TESS_POLYGONS, 3, 0);
	LB_INVALID_TRIAL("layerExceedsCount", 2, rules2, accept4, TESS_POLYGONS, 3, 2);
	LB_INVALID_TRIAL("badElementType", 2, rules2, accept4, 99, 3, 0);
	LB_INVALID_TRIAL("polySizeSmall", 2, rules2, accept4, TESS_POLYGONS, 2, 0);
	#undef LB_INVALID_TRIAL

	/* Out-of-range layer at add time marks invalid input; the object is
	** still safe to delete and the later tesselate call rejects. */
	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);
	tessAddContourLayer(t, 8, 2, (const TESSreal[]){0,0,1,0,1,1,0,1},
						2 * (int)sizeof(TESSreal), 4);
	TASK_CHECK(tessGetStatus(t) == TESS_STATUS_INVALID_INPUT);
	TASK_CHECK(tessTesselateLayers(t, 1, (const int[]){TESS_WINDING_NONZERO},
									(const unsigned char[]){0,1}, TESS_POLYGONS, 3, 2,
									(const TESSreal[]){0,0,1}) == 0);
	TASK_CHECK(tessGetElementLayerMasks(t) == NULL);
	tessDeleteTess(t);

	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);
	tessAddContourLayer(t, -1, 2, (const TESSreal[]){0,0,1,0,1,1,0,1},
						2 * (int)sizeof(TESSreal), 4);
	TASK_CHECK(tessGetStatus(t) == TESS_STATUS_INVALID_INPUT);
	tessDeleteTess(t);

	/* Non-finite / out-of-range coordinates are rejected by the add path. */
	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);
	tessAddContourLayer(t, 0, 2, (const TESSreal[]){0,0, (TESSreal)(1e30f),0,1,1,0,1},
						2 * (int)sizeof(TESSreal), 4);
	TASK_CHECK(tessGetStatus(t) == TESS_STATUS_INVALID_INPUT);
	tessDeleteTess(t);
	return 0;
}

static int case_lifecycle_empty_and_reuse(void)
{
	TESStesselator *t;
	Scene s;
	Res r;
	static const int rules2[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accIntersect[4] = { 0, 0, 0, 1 }; /* only mask 3 */
	unsigned char accNone[256];
	static const int r1[1] = { TESS_WINDING_NONZERO };
	unsigned char acc1[2] = { 0, 1 };
	TESSreal normal[3] = { 0, 0, 1 };
	int i;

	memset(accNone, 0, sizeof accNone); /* accept[0] = 0, everything discarded */

	/* Successful empty region: rc=1, count 0, no masks. */
	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);
	buildInterfaceScene(&s);
	if (collectScene(t, &s, 2, rules2, accNone, TESS_POLYGONS, 3, 0, 0, &r) != 0)
		return 1;
	TASK_CHECK(r.rc == 1);
	TASK_CHECK(r.count == 0);
	TASK_CHECK(r.m == NULL);
	tessDeleteTess(t);

	/* Reuse one object across layered runs, then the old scalar entry, then
	** layered again; no layer state or result pointers may linger. */
	t = tessNewTess(NULL);
	TASK_CHECK(t != NULL);

	/* Run A: the api_consumer-style two overlapping squares, mask 3 only. */
	{
		TESSreal a[8] = { 0,0, 2,0, 2,2, 0,2 };
		TESSreal b[8] = { 1,1, 3,1, 3,3, 1,3 };
		unsigned char accA[4] = { 0,0,0,1 };
		int rulesA[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
		tessAddContourLayer(t, 0, 2, a, 2 * (int)sizeof(TESSreal), 4);
		tessAddContourLayer(t, 1, 2, b, 2 * (int)sizeof(TESSreal), 4);
		TASK_CHECK(tessTesselateLayers(t, 2, rulesA, accA,
									   TESS_CONNECTED_POLYGONS, 3, 2, normal) == 1);
		TASK_CHECK(tessGetElementCount(t) == 2);
		TASK_CHECK(tessGetElementLayerMasks(t) != NULL);
		for (i = 0; i < tessGetElementCount(t); ++i)
			TASK_CHECK(tessGetElementLayerMasks(t)[i] == 3);
		{
			const TESSreal *v = tessGetVertices(t);
			const TESSindex *e = tessGetElements(t);
			double area = 0;
			for (i = 0; i < tessGetElementCount(t); ++i) {
				int x = e[i * 6], y = e[i * 6 + 1], z = e[i * 6 + 2];
				double cr = (double)(v[2*y] - v[2*x]) * (double)(v[2*z+1] - v[2*x+1])
				          - (double)(v[2*y+1] - v[2*x+1]) * (double)(v[2*z] - v[2*x]);
				TASK_CHECK(cr > 0);
				area += cr * 0.5;
			}
			TASK_CHECK(fabs(area - 1.0) < 1e-4);
		}
	}

	/* Run B on the same object: a fresh single rect with a hole scene. The
	** new collection must not carry layer 1 from run A (layerCount=1). */
	buildHoleScene(&s);
	if (collectScene(t, &s, 1, r1, acc1, TESS_POLYGONS, 8, 0, 0, &r) != 0)
		return 1;
	TASK_CHECK(r.count >= 1);
	for (i = 0; i < r.count; ++i)
		TASK_CHECK(r.m[i] == 1);
	{
		double got = 0;
		for (i = 0; i < r.count; ++i) got += polygonSignedArea(&r, i);
		TASK_CHECK(fabs(got - 84.0) < 3e-3);
	}
	/* r holds pointers into t; do not delete via resDelete (t owned here). */
	memset(&r, 0, sizeof r);

	/* Run C: the OLD scalar entry on newly collected plain contours. */
	{
		TESSreal a[8] = { 0,0, 2,0, 2,2, 0,2 };
		TESSreal b[8] = { 1,1, 3,1, 3,3, 1,3 };
		tessAddContour(t, 2, a, 2 * (int)sizeof(TESSreal), 4);
		tessAddContour(t, 2, b, 2 * (int)sizeof(TESSreal), 4);
		TASK_CHECK(tessTesselate(t, TESS_WINDING_NONZERO, TESS_POLYGONS, 3, 2, normal) == 1);
		TASK_CHECK(tessGetElementLayerMasks(t) == NULL);
		{
			const TESSreal *v = tessGetVertices(t);
			const TESSindex *e = tessGetElements(t);
			double area = 0;
			int k;
			for (i = 0; i < tessGetElementCount(t); ++i)
				for (k = 0; k < 3; ++k) {
					TESSindex ia = e[i * 3 + k];
					TESSindex ib = e[i * 3 + (k + 1) % 3];
					area += (double)v[2*ia] * (double)v[2*ib+1]
					      - (double)v[2*ia+1] * (double)v[2*ib];
				}
			/* shoelace sum over triangles counts each triangle twice */
			area *= 0.5;
			TASK_CHECK(fabs(area - 7.0) < 2e-3);
		}
	}

	/* Run D: layered again on the same object with the three-layer scene;
	** masks must be back and correct (no residue from old mode). */
	buildTruthScene(&s);
	{
		static const int rules3[3] = {
			TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
		};
		unsigned char accAll[8] = { 0,1,1,1,1,1,1,1 };
		double exp[8];
		rectMaskAreas(&s, 3, rules3, exp);
		if (collectScene(t, &s, 3, rules3, accAll, TESS_POLYGONS, 3, 0, 0, &r) != 0)
			return 1;
		TASK_CHECK(r.m != NULL);
		if (verifyPolygons(&s, 3, rules3, accAll, &r, NULL) != 0) return 1;
		if (verifyMaskAreas(&r, 3, accAll, exp, 2e-3) != 0) return 1;
		memset(&r, 0, sizeof r);
	}

	tessDeleteTess(t);
	return 0;
}

/* Custom counting allocator that can be armed to fail the Nth alloc call. */
typedef struct {
	TESSalloc alloc;
	int calls;
	int armed;
	int failAt;
	int live;
} FailAlloc;

static void *failMemalloc(void *userData, unsigned int size)
{
	FailAlloc *f = (FailAlloc *)userData;
	++f->calls;
	if (f->armed && f->calls >= f->failAt)
		return NULL;
	{
		void *p = malloc(size);
		if (p) ++f->live;
		return p;
	}
}

static void *failMemrealloc(void *userData, void *ptr, unsigned int size)
{
	(void)userData;
	return realloc(ptr, size);
}

static void failMemfree(void *userData, void *ptr)
{
	FailAlloc *f = (FailAlloc *)userData;
	if (ptr) {
		free(ptr);
		--f->live;
	}
}

static int allocFailureTrial(int k, int *sawFailure)
{
	FailAlloc fa;
	Scene s;
	static const int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 0 };
	TESSreal normal[3] = { 0, 0, 1 };
	TESStesselator *t;
	int setupCalls;
	memset(&fa, 0, sizeof(fa));
	fa.alloc.memalloc = failMemalloc;
	fa.alloc.memrealloc = failMemrealloc;
	fa.alloc.memfree = failMemfree;
	fa.alloc.userData = &fa;

	t = tessNewTess(&fa.alloc);
	TASK_CHECK(t != NULL);
	buildInterfaceScene(&s);
	{
		int i;
		for (i = 0; i < s.nc; ++i) {
			const DContour *c = &s.c[i];
			TESSreal coords[8];
			int j;
			for (j = 0; j < c->n; ++j) {
				coords[2*j] = (TESSreal)c->p[j].x;
				coords[2*j+1] = (TESSreal)c->p[j].y;
			}
			tessAddContourLayer(t, c->layer, 2, coords,
								(int)(2 * sizeof(TESSreal)), c->n);
		}
	}
	setupCalls = fa.calls;
	fa.armed = 1;
	fa.failAt = setupCalls + k;

	{
		int rc = tessTesselateLayers(t, 2, rules, accept,
									TESS_CONNECTED_POLYGONS, 3, 2, normal);
		if (rc == 0) {
			*sawFailure = 1;
			TASK_CHECK(tessGetElementLayerMasks(t) == NULL);
			TASK_CHECK(tessGetStatus(t) == TESS_STATUS_OUT_OF_MEMORY);
		} else {
			TASK_CHECK(rc == 1);
			TASK_CHECK(tessGetElementCount(t) > 0);
			TASK_CHECK(tessGetElementLayerMasks(t) != NULL);
		}
	}
	tessDeleteTess(t);
	TASK_CHECK(fa.live == 0); /* everything allocated through TESSalloc freed */
	return 0;
}

static int case_lifecycle_allocator_failure(void)
{
	int k, sawFailure = 0, successAfterArm = 0;
	for (k = 1; k <= 90; ++k) {
		int before = sawFailure;
		if (allocFailureTrial(k, &sawFailure) != 0)
			return 1;
		if (sawFailure != before)
			++successAfterArm; /* a failure was observed at this threshold */
	}
	/* At least one injected allocation failure must have been exercised. */
	TASK_CHECK(sawFailure > 0);
	TASK_CHECK(successAfterArm > 0);

	/* A failing allocator for tessNewTess itself yields NULL and is handled
	** by the caller contract (nothing to delete). */
	{
		FailAlloc fa;
		memset(&fa, 0, sizeof fa);
		fa.alloc.memalloc = failMemalloc;
		fa.alloc.memrealloc = failMemrealloc;
		fa.alloc.memfree = failMemfree;
		fa.alloc.userData = &fa;
		fa.armed = 1;
		fa.failAt = 1;
		TASK_CHECK(tessNewTess(&fa.alloc) == NULL);
		TASK_CHECK(fa.live == 0);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "layers",     "truth_table_intersection_union_difference",
	  case_layers_truth_table },
	{ "layers",     "three_layer_mixed_winding_rules",
	  case_layers_mixed_rules },
	{ "layers",     "same_layer_holes_and_multiple_contours",
	  case_layers_holes_and_multicontours },
	{ "layers",     "self_intersecting_bowtie_rules",
	  case_layers_self_intersection },
	{ "layers",     "input_order_stride_and_reverse",
	  case_layers_input_order_and_stride },

	{ "interfaces", "cross_layer_reverse_coincident_material_edge",
	  case_interfaces_cross_layer_coincident },
	{ "interfaces", "partial_collinear_overlap",
	  case_interfaces_partial_coincident },
	{ "interfaces", "connected_adjacency_two_sided_probes",
	  case_interfaces_adjacency_probes },
	{ "interfaces", "overall_boundary_contours_only",
	  case_interfaces_boundary_contours },

	{ "lifecycle", "initial_queries_and_invalid_config",
	  case_lifecycle_initial_and_invalid },
	{ "lifecycle", "empty_success_and_object_reuse",
	  case_lifecycle_empty_and_reuse },
	{ "lifecycle", "custom_allocator_failures",
	  case_lifecycle_allocator_failure },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
