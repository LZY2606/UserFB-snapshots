#include "nanosvg_morph.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MORPH_SUBDIV 16        /* polyline subdivisions per cubic segment */
#define MORPH_ALIGN_SAMPLES 32 /* equidistant samples for start point search */
#define MORPH_EPS 1e-9         /* relative arc length epsilon */

/* ------------------------------------------------------------------ */
/* Contour: a closed cubic loop plus its flattened polyline geometry  */
/* ------------------------------------------------------------------ */

typedef struct {
	float* pts;   /* 2*(3*nseg+1) cubic control points, pts[last] == pts[0] */
	int nseg;
	double* poly; /* nseg*MORPH_SUBDIV vertices (x,y) of the flattened loop */
	int npoly;
	double* scum; /* per segment: MORPH_SUBDIV+1 cumulative local lengths */
	double* cum;  /* nseg+1 cumulative lengths at segment starts */
	double total; /* total arc length */
	double area;  /* signed area (winding) */
	double cx, cy;/* centroid */
	double scale; /* long side of the bounding box */
	int index;    /* index within the shape's path list */
	int parent;   /* containing contour index or -1 */
	int depth;    /* containment depth */
} MorphContour;

typedef struct {
	int npts;   /* 3*nseg+1, identical for a and b */
	float* a;   /* start contour points */
	float* b;   /* end contour points, aligned to a */
} MorphPath;

typedef struct {
	char id[64];
	float ca[4]; /* start RGBA, alpha includes shape opacity */
	float cb[4]; /* end RGBA, alpha includes shape opacity */
	MorphPath* paths;
	int npaths;
} MorphShape;

struct NSVGmorphPlan {
	float w0, h0, w1, h1;
	MorphShape* shapes;
	int nshapes;
	NSVGimage* img0; /* deep copy of the start image */
	NSVGimage* img1; /* deep copy of the end image */
};

typedef struct {
	MorphPath* items;
	int n, cap;
} PathVec;

static void contour_free(MorphContour* c)
{
	free(c->pts);
	free(c->poly);
	free(c->scum);
	free(c->cum);
	memset(c, 0, sizeof(*c));
}

static void cubic_eval(const float* p, double t, double* x, double* y)
{
	double u = 1.0 - t;
	double w0 = u*u*u, w1 = 3.0*u*u*t, w2 = 3.0*u*t*t, w3 = t*t*t;
	*x = w0*p[0] + w1*p[2] + w2*p[4] + w3*p[6];
	*y = w0*p[1] + w1*p[3] + w2*p[5] + w3*p[7];
}

/* Recomputes the flattened geometry from c->pts. */
static int contour_recalc(MorphContour* c)
{
	const int K = MORPH_SUBDIV;
	int i, j;
	double area, cx, cy, minx, miny, maxx, maxy;

	free(c->poly);
	free(c->scum);
	free(c->cum);
	c->poly = NULL;
	c->scum = NULL;
	c->cum = NULL;

	c->npoly = c->nseg * K;
	c->poly = (double*)malloc(sizeof(double) * 2 * (size_t)c->npoly);
	c->scum = (double*)malloc(sizeof(double) * (size_t)c->nseg * (K + 1));
	c->cum = (double*)malloc(sizeof(double) * (size_t)(c->nseg + 1));
	if (c->poly == NULL || c->scum == NULL || c->cum == NULL)
		return -1;

	for (i = 0; i < c->nseg; ++i) {
		const float* seg = &c->pts[i * 6];
		double px = 0, py = 0, len = 0;
		for (j = 0; j <= K; ++j) {
			double x, y;
			cubic_eval(seg, (double)j / K, &x, &y);
			if (j < K) {
				c->poly[(i*K + j)*2 + 0] = x;
				c->poly[(i*K + j)*2 + 1] = y;
			}
			if (j > 0)
				len += hypot(x - px, y - py);
			c->scum[i*(K+1) + j] = len;
			px = x;
			py = y;
		}
	}
	c->cum[0] = 0;
	for (i = 0; i < c->nseg; ++i)
		c->cum[i+1] = c->cum[i] + c->scum[i*(K+1) + K];
	c->total = c->cum[c->nseg];

	area = 0;
	cx = 0;
	cy = 0;
	minx = miny = DBL_MAX;
	maxx = maxy = -DBL_MAX;
	for (i = 0; i < c->npoly; ++i) {
		int k = (i + 1) % c->npoly;
		double x0 = c->poly[i*2+0], y0 = c->poly[i*2+1];
		double x1 = c->poly[k*2+0], y1 = c->poly[k*2+1];
		double cr = x0*y1 - x1*y0;
		area += cr;
		cx += (x0 + x1) * cr;
		cy += (y0 + y1) * cr;
		if (x0 < minx) minx = x0;
		if (x0 > maxx) maxx = x0;
		if (y0 < miny) miny = y0;
		if (y0 > maxy) maxy = y0;
	}
	area *= 0.5;
	c->area = area;
	if (fabs(area) > 1e-12) {
		c->cx = cx / (6.0 * area);
		c->cy = cy / (6.0 * area);
	} else {
		cx = 0;
		cy = 0;
		for (i = 0; i < c->npoly; ++i) {
			cx += c->poly[i*2+0];
			cy += c->poly[i*2+1];
		}
		c->cx = cx / c->npoly;
		c->cy = cy / c->npoly;
	}
	c->scale = maxx - minx;
	if (maxy - miny > c->scale)
		c->scale = maxy - miny;

	if (!(c->total > 0) || !isfinite(c->total))
		return -1;
	if (!(fabs(c->area) > 1e-12))
		return -1;
	if (!(c->scale > 0))
		return -1;
	return 0;
}

static int contour_load(MorphContour* c, const NSVGpath* path, int index)
{
	int nseg = (path->npts - 1) / 3;
	int i, keep = 0, w, first = 1;

	memset(c, 0, sizeof(*c));
	c->index = index;
	c->parent = -1;

	/* Drop zero-length segments (e.g. the degenerate cubic a 'Z' command
	   appends when the path already ends at its start point); they carry
	   no arc length and would unbalance the common segmentation. */
	for (i = 0; i < nseg; ++i) {
		const float* p0 = &path->pts[(3*i+0)*2];
		const float* c1 = &path->pts[(3*i+1)*2];
		const float* c2 = &path->pts[(3*i+2)*2];
		const float* p1 = &path->pts[(3*i+3)*2];
		if (p0[0] == c1[0] && p0[1] == c1[1] &&
		    p0[0] == c2[0] && p0[1] == c2[1] &&
		    p0[0] == p1[0] && p0[1] == p1[1])
			continue;
		++keep;
	}
	if (keep == 0)
		return -1;
	c->nseg = keep;
	c->pts = (float*)malloc(sizeof(float) * 2 * (size_t)(3*keep + 1));
	if (c->pts == NULL)
		return -1;
	w = 2;
	for (i = 0; i < nseg; ++i) {
		const float* p0 = &path->pts[(3*i+0)*2];
		const float* c1 = &path->pts[(3*i+1)*2];
		const float* c2 = &path->pts[(3*i+2)*2];
		const float* p1 = &path->pts[(3*i+3)*2];
		if (p0[0] == c1[0] && p0[1] == c1[1] &&
		    p0[0] == c2[0] && p0[1] == c2[1] &&
		    p0[0] == p1[0] && p0[1] == p1[1])
			continue;
		if (first) {
			c->pts[0] = p0[0];
			c->pts[1] = p0[1];
			first = 0;
		}
		c->pts[w++] = c1[0];
		c->pts[w++] = c1[1];
		c->pts[w++] = c2[0];
		c->pts[w++] = c2[1];
		c->pts[w++] = p1[0];
		c->pts[w++] = p1[1];
	}
	/* enforce exact closure */
	c->pts[(3*keep)*2+0] = c->pts[0];
	c->pts[(3*keep)*2+1] = c->pts[1];
	return contour_recalc(c);
}

/* Point at absolute arc length s along the flattened loop. */
static void contour_sample(const MorphContour* c, double s, double* x, double* y)
{
	const int K = MORPH_SUBDIV;
	int i = 0, k = 0, v0, v1;
	double loc, denom, f;
	const double* row;

	if (s < 0) s = 0;
	if (s > c->total) s = c->total;
	while (i < c->nseg - 1 && s > c->cum[i+1])
		++i;
	loc = s - c->cum[i];
	row = &c->scum[i*(K+1)];
	if (row[K] <= 0) {
		*x = c->poly[(i*K)*2+0];
		*y = c->poly[(i*K)*2+1];
		return;
	}
	while (k < K - 1 && loc > row[k+1])
		++k;
	denom = row[k+1] - row[k];
	f = denom > 0 ? (loc - row[k]) / denom : 0;
	v0 = i*K + k;
	v1 = (v0 + 1) % c->npoly;
	*x = c->poly[v0*2+0] + (c->poly[v1*2+0] - c->poly[v0*2+0]) * f;
	*y = c->poly[v0*2+1] + (c->poly[v1*2+1] - c->poly[v0*2+1]) * f;
}

/* Reverses the winding of the contour in place. */
static int contour_reverse(MorphContour* c)
{
	int n = c->nseg, j, k;
	float* np = (float*)malloc(sizeof(float) * 2 * (size_t)(3*n + 1));
	if (np == NULL)
		return -1;
	np[0] = c->pts[0];
	np[1] = c->pts[1];
	for (j = 0; j < n; ++j) {
		k = n - 1 - j;
		/* old segment k runs P_k -> P_{k+1}; emit it backwards */
		np[(3*j+1)*2+0] = c->pts[(3*k+2)*2+0];
		np[(3*j+1)*2+1] = c->pts[(3*k+2)*2+1];
		np[(3*j+2)*2+0] = c->pts[(3*k+1)*2+0];
		np[(3*j+2)*2+1] = c->pts[(3*k+1)*2+1];
		np[(3*j+3)*2+0] = c->pts[(3*k)*2+0];
		np[(3*j+3)*2+1] = c->pts[(3*k)*2+1];
	}
	free(c->pts);
	c->pts = np;
	return contour_recalc(c);
}

/* Rotates the contour so that it starts at the beginning of segment 'start'. */
static int contour_rotate(MorphContour* c, int start)
{
	int n = c->nseg, m, k;
	float* np = (float*)malloc(sizeof(float) * 2 * (size_t)(3*n + 1));
	if (np == NULL)
		return -1;
	np[0] = c->pts[(3*start)*2+0];
	np[1] = c->pts[(3*start)*2+1];
	for (m = 0; m < n; ++m) {
		k = (start + m) % n;
		np[(3*m+1)*2+0] = c->pts[(3*k+1)*2+0];
		np[(3*m+1)*2+1] = c->pts[(3*k+1)*2+1];
		np[(3*m+2)*2+0] = c->pts[(3*k+2)*2+0];
		np[(3*m+2)*2+1] = c->pts[(3*k+2)*2+1];
		np[(3*m+3)*2+0] = c->pts[(3*k+3)*2+0];
		np[(3*m+3)*2+1] = c->pts[(3*k+3)*2+1];
	}
	free(c->pts);
	c->pts = np;
	return contour_recalc(c);
}

/* ------------------------------------------------------------------ */
/* Contour relations                                                  */
/* ------------------------------------------------------------------ */

static double cross2(double ax, double ay, double bx, double by, double px, double py)
{
	return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static int on_seg(double ax, double ay, double bx, double by, double px, double py)
{
	double e = 1e-9;
	return px >= (ax < bx ? ax : bx) - e && px <= (ax > bx ? ax : bx) + e &&
	       py >= (ay < by ? ay : by) - e && py <= (ay > by ? ay : by) + e;
}

static int seg_intersect(double ax, double ay, double bx, double by,
                         double cx, double cy, double dx, double dy)
{
	double d1 = cross2(cx, cy, dx, dy, ax, ay);
	double d2 = cross2(cx, cy, dx, dy, bx, by);
	double d3 = cross2(ax, ay, bx, by, cx, cy);
	double d4 = cross2(ax, ay, bx, by, dx, dy);
	if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) &&
	    ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0)))
		return 1;
	if (d1 == 0 && on_seg(cx, cy, dx, dy, ax, ay)) return 1;
	if (d2 == 0 && on_seg(cx, cy, dx, dy, bx, by)) return 1;
	if (d3 == 0 && on_seg(ax, ay, bx, by, cx, cy)) return 1;
	if (d4 == 0 && on_seg(ax, ay, bx, by, dx, dy)) return 1;
	return 0;
}

static int contours_intersect(const MorphContour* a, const MorphContour* b)
{
	int i, j, i2, j2;
	for (i = 0; i < a->npoly; ++i) {
		i2 = (i + 1) % a->npoly;
		for (j = 0; j < b->npoly; ++j) {
			j2 = (j + 1) % b->npoly;
			if (seg_intersect(a->poly[i*2], a->poly[i*2+1], a->poly[i2*2], a->poly[i2*2+1],
			                  b->poly[j*2], b->poly[j*2+1], b->poly[j2*2], b->poly[j2*2+1]))
				return 1;
		}
	}
	return 0;
}

static int point_in_contour(const MorphContour* c, double x, double y)
{
	int inside = 0, i, j;
	for (i = 0, j = c->npoly - 1; i < c->npoly; j = i++) {
		double xi = c->poly[i*2+0], yi = c->poly[i*2+1];
		double xj = c->poly[j*2+0], yj = c->poly[j*2+1];
		if ((yi > y) != (yj > y)) {
			double xint = xi + (xj - xi) * (y - yi) / (yj - yi);
			if (x < xint)
				inside = !inside;
		}
	}
	return inside;
}

/* Computes containment depth and parent for every contour. */
static int build_hierarchy(MorphContour* cs, int n)
{
	int i, j;
	char* inside = (char*)calloc((size_t)n * n, 1);
	if (inside == NULL)
		return -1;
	for (i = 0; i < n; ++i) {
		cs[i].depth = 0;
		cs[i].parent = -1;
	}
	for (i = 0; i < n; ++i) {
		for (j = 0; j < n; ++j) {
			if (i == j) continue;
			if (point_in_contour(&cs[j], cs[i].poly[0], cs[i].poly[1])) {
				inside[i*n + j] = 1;
				cs[i].depth++;
			}
		}
	}
	for (i = 0; i < n; ++i) {
		if (cs[i].depth > 0) {
			int found = -1, cnt = 0;
			for (j = 0; j < n; ++j) {
				if (inside[i*n + j] && cs[j].depth == cs[i].depth - 1) {
					found = j;
					++cnt;
				}
			}
			if (cnt != 1) {
				free(inside);
				return -1;
			}
			cs[i].parent = found;
		}
	}
	free(inside);
	return 0;
}

/* ------------------------------------------------------------------ */
/* One-to-one pairing by minimum sum of squared centroid distances.   */
/* Ties resolve to the lexicographically smallest list of end         */
/* contour indices.                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
	const MorphContour* ca;
	const MorphContour* cb;
	const int* la;   /* start contour indices, ascending */
	const int* lb;   /* end contour indices, ascending */
	int n;
	int* cur;
	int* best;       /* best[depth] = end contour index for la[depth] */
	char* used;
	double bestCost;
} Assign;

static void assign_dfs(Assign* as, int depth, double cost)
{
	int j;
	if (depth == as->n) {
		if (cost < as->bestCost) {
			as->bestCost = cost;
			memcpy(as->best, as->cur, sizeof(int) * (size_t)as->n);
		}
		return;
	}
	for (j = 0; j < as->n; ++j) {
		const MorphContour* a;
		const MorphContour* b;
		double dx, dy, c;
		if (as->used[j]) continue;
		a = &as->ca[as->la[depth]];
		b = &as->cb[as->lb[j]];
		dx = a->cx - b->cx;
		dy = a->cy - b->cy;
		c = cost + dx*dx + dy*dy;
		/* enumerating candidates in ascending end-index order and only
		   keeping strictly better costs yields the lexicographically
		   smallest index list among all minimum cost assignments */
		if (c < as->bestCost) {
			as->used[j] = 1;
			as->cur[depth] = as->lb[j];
			assign_dfs(as, depth + 1, c);
			as->used[j] = 0;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Contour alignment: winding, start point, common segmentation       */
/* ------------------------------------------------------------------ */

static int cmp_double(const void* pa, const void* pb)
{
	double a = *(const double*)pa, b = *(const double*)pb;
	return a < b ? -1 : (a > b ? 1 : 0);
}

/* Merges the interior relative arc length boundaries of both contours. */
static int build_cuts(const MorphContour* a, const MorphContour* b, double** outCuts)
{
	int na = a->nseg - 1, nb = b->nseg - 1;
	int i, n = 0, m;
	double* cuts;
	*outCuts = NULL;
	if (na + nb <= 0)
		return 0;
	cuts = (double*)malloc(sizeof(double) * (size_t)(na + nb));
	if (cuts == NULL)
		return -1;
	for (i = 1; i < a->nseg; ++i) {
		double u = a->cum[i] / a->total;
		if (u > MORPH_EPS && u < 1.0 - MORPH_EPS)
			cuts[n++] = u;
	}
	for (i = 1; i < b->nseg; ++i) {
		double u = b->cum[i] / b->total;
		if (u > MORPH_EPS && u < 1.0 - MORPH_EPS)
			cuts[n++] = u;
	}
	qsort(cuts, (size_t)n, sizeof(double), cmp_double);
	m = 0;
	for (i = 0; i < n; ++i) {
		if (m == 0 || cuts[i] - cuts[m-1] > MORPH_EPS)
			cuts[m++] = cuts[i];
	}
	*outCuts = cuts;
	return m;
}

/* Splits a cubic (p0..p3) at parameter t, emitting left tail points. */
static void cubic_split(const double* p, double t, double* leftTail, double* right)
{
	double p01x = p[0] + (p[2]-p[0])*t, p01y = p[1] + (p[3]-p[1])*t;
	double p12x = p[2] + (p[4]-p[2])*t, p12y = p[3] + (p[5]-p[3])*t;
	double p23x = p[4] + (p[6]-p[4])*t, p23y = p[5] + (p[7]-p[5])*t;
	double p012x = p01x + (p12x-p01x)*t, p012y = p01y + (p12y-p01y)*t;
	double p123x = p12x + (p23x-p12x)*t, p123y = p12y + (p23y-p12y)*t;
	double px = p012x + (p123x-p012x)*t, py = p012y + (p123y-p012y)*t;
	leftTail[0] = p01x; leftTail[1] = p01y;
	leftTail[2] = p012x; leftTail[3] = p012y;
	leftTail[4] = px; leftTail[5] = py;
	right[0] = px; right[1] = py;
	right[2] = p123x; right[3] = p123y;
	right[4] = p23x; right[5] = p23y;
	right[6] = p[6]; right[7] = p[7];
}

/* Re-segments the contour at the given relative arc length cuts.
   Returns a new point array with nseg + (cuts inside) segments. */
static float* split_contour(const MorphContour* c, const double* cuts, int ncuts, int* outNseg)
{
	const int K = MORPH_SUBDIV;
	int i, k, w, total;
	float* out;
	const double* row;

	total = c->nseg + ncuts;
	out = (float*)malloc(sizeof(float) * 2 * (size_t)(3*total + 1));
	if (out == NULL)
		return NULL;
	out[0] = c->pts[0];
	out[1] = c->pts[1];
	w = 2;
	total = c->nseg;

	for (i = 0; i < c->nseg; ++i) {
		double lo = c->cum[i] / c->total;
		double hi = c->cum[i+1] / c->total;
		double cur[8], done;
		int j;

		cur[0] = c->pts[(3*i+0)*2+0]; cur[1] = c->pts[(3*i+0)*2+1];
		cur[2] = c->pts[(3*i+1)*2+0]; cur[3] = c->pts[(3*i+1)*2+1];
		cur[4] = c->pts[(3*i+2)*2+0]; cur[5] = c->pts[(3*i+2)*2+1];
		cur[6] = c->pts[(3*i+3)*2+0]; cur[7] = c->pts[(3*i+3)*2+1];
		done = 0;
		row = &c->scum[i*(K+1)];

		for (j = 0; j < ncuts; ++j) {
			double u = cuts[j];
			double target, t, tadj, denom, f;
			double leftTail[6], right[8];
			if (u <= lo + MORPH_EPS || u >= hi - MORPH_EPS)
				continue;
			if (row[K] <= 0)
				continue;
			target = u * c->total - c->cum[i];
			k = 0;
			while (k < K - 1 && target > row[k+1])
				++k;
			denom = row[k+1] - row[k];
			f = denom > 0 ? (target - row[k]) / denom : 0;
			t = (k + f) / K;
			if (t < 1e-9) t = 1e-9;
			if (t > 1.0 - 1e-9) t = 1.0 - 1e-9;
			tadj = (t - done) / (1.0 - done);
			if (tadj < 1e-9) tadj = 1e-9;
			if (tadj > 1.0 - 1e-9) tadj = 1.0 - 1e-9;
			cubic_split(cur, tadj, leftTail, right);
			out[w++] = (float)leftTail[0];
			out[w++] = (float)leftTail[1];
			out[w++] = (float)leftTail[2];
			out[w++] = (float)leftTail[3];
			out[w++] = (float)leftTail[4];
			out[w++] = (float)leftTail[5];
			memcpy(cur, right, sizeof(cur));
			done = t;
			++total;
		}
		out[w++] = (float)cur[2];
		out[w++] = (float)cur[3];
		out[w++] = (float)cur[4];
		out[w++] = (float)cur[5];
		out[w++] = (float)cur[6];
		out[w++] = (float)cur[7];
	}
	*outNseg = total;
	return out;
}

/* Aligns contour b to contour a (winding, start point, common split)
   and produces the interpolated point arrays. */
static int align_pair(MorphPath* out, const MorphContour* a, MorphContour* b)
{
	int i, j, bestJ, nc, nsA, nsB;
	double bestD;
	double* cuts = NULL;
	float* pa;
	float* pb;

	memset(out, 0, sizeof(*out));

	/* unify winding */
	if ((a->area > 0) != (b->area > 0)) {
		if (contour_reverse(b))
			return -1;
	}

	/* choose the start position among the segment endpoints of b */
	bestJ = 0;
	bestD = DBL_MAX;
	for (j = 0; j < b->nseg; ++j) {
		double q = b->cum[j] / b->total;
		double d = 0;
		for (i = 0; i < MORPH_ALIGN_SAMPLES; ++i) {
			double f = (double)i / MORPH_ALIGN_SAMPLES;
			double ax, ay, bx, by, dx, dy, fb;
			contour_sample(a, f * a->total, &ax, &ay);
			fb = q + f;
			if (fb >= 1.0) fb -= 1.0;
			contour_sample(b, fb * b->total, &bx, &by);
			dx = (ax - a->cx) / a->scale - (bx - b->cx) / b->scale;
			dy = (ay - a->cy) / a->scale - (by - b->cy) / b->scale;
			d += dx*dx + dy*dy;
		}
		if (d < bestD - 1e-9) {
			bestD = d;
			bestJ = j;
		}
	}
	if (bestJ != 0) {
		if (contour_rotate(b, bestJ))
			return -1;
	}

	/* common segmentation by relative arc length */
	nc = build_cuts(a, b, &cuts);
	if (nc < 0)
		return -1;
	pa = split_contour(a, cuts, nc, &nsA);
	pb = split_contour(b, cuts, nc, &nsB);
	free(cuts);
	if (pa == NULL || pb == NULL || nsA != nsB) {
		free(pa);
		free(pb);
		return -1;
	}
	out->npts = 3*nsA + 1;
	out->a = pa;
	out->b = pb;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Shape pairing                                                      */
/* ------------------------------------------------------------------ */

static int pathvec_push(PathVec* v, const MorphPath* mp)
{
	if (v->n == v->cap) {
		int ncap = v->cap ? v->cap * 2 : 8;
		MorphPath* ni = (MorphPath*)realloc(v->items, sizeof(MorphPath) * (size_t)ncap);
		if (ni == NULL)
			return -1;
		v->items = ni;
		v->cap = ncap;
	}
	v->items[v->n++] = *mp;
	return 0;
}

static int collect_children(const MorphContour* cs, int n, int parent, int** outList)
{
	int i, count = 0;
	int* list = (int*)malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
	if (list == NULL)
		return -1;
	for (i = 0; i < n; ++i) {
		int isChild = parent < 0 ? (cs[i].depth == 0) : (cs[i].parent == parent);
		if (isChild)
			list[count++] = i;
	}
	*outList = list;
	return count;
}

/* Pairs the direct children of parent contours (pa, pb), emits aligned
   morph paths, and recurses into each paired parent. */
static int build_level(MorphContour* ca, MorphContour* cb, int n, int pa, int pb, PathVec* vec)
{
	int* la = NULL;
	int* lb = NULL;
	int* pairs = NULL;
	int* cur = NULL;
	char* used = NULL;
	int na, nb, k, ret = -1;
	Assign as;

	na = collect_children(ca, n, pa, &la);
	nb = collect_children(cb, n, pb, &lb);
	if (na < 0 || nb < 0 || na != nb)
		goto done;
	if (na == 0) {
		ret = 0;
		goto done;
	}
	pairs = (int*)malloc(sizeof(int) * (size_t)na);
	cur = (int*)malloc(sizeof(int) * (size_t)na);
	used = (char*)calloc((size_t)na, 1);
	if (pairs == NULL || cur == NULL || used == NULL)
		goto done;

	memset(&as, 0, sizeof(as));
	as.ca = ca;
	as.cb = cb;
	as.la = la;
	as.lb = lb;
	as.n = na;
	as.cur = cur;
	as.best = pairs;
	as.used = used;
	as.bestCost = DBL_MAX;
	assign_dfs(&as, 0, 0.0);

	for (k = 0; k < na; ++k) {
		int ia = la[k], ib = pairs[k];
		MorphPath mp;
		if (align_pair(&mp, &ca[ia], &cb[ib]))
			goto done;
		if (pathvec_push(vec, &mp)) {
			free(mp.a);
			free(mp.b);
			goto done;
		}
		if (build_level(ca, cb, n, ia, ib, vec))
			goto done;
	}
	ret = 0;
done:
	free(la);
	free(lb);
	free(pairs);
	free(cur);
	free(used);
	return ret;
}

static int count_paths(const NSVGshape* s)
{
	int n = 0;
	const NSVGpath* p;
	for (p = s->paths; p != NULL; p = p->next)
		++n;
	return n;
}

static void effective_color(const NSVGshape* s, float* out)
{
	unsigned int c = s->fill.color;
	out[0] = (float)(c & 0xff) / 255.0f;
	out[1] = (float)((c >> 8) & 0xff) / 255.0f;
	out[2] = (float)((c >> 16) & 0xff) / 255.0f;
	out[3] = (float)((c >> 24) & 0xff) / 255.0f * s->opacity;
}

static int build_shape(MorphShape* out, const NSVGshape* sa, const NSVGshape* sb)
{
	int na = count_paths(sa), nb = count_paths(sb);
	int i, j, ret = -1;
	MorphContour* ca = NULL;
	MorphContour* cb = NULL;
	PathVec vec;
	const NSVGpath* p;

	memset(&vec, 0, sizeof(vec));
	if (na == 0 || na != nb)
		return -1;
	ca = (MorphContour*)calloc((size_t)na, sizeof(MorphContour));
	cb = (MorphContour*)calloc((size_t)nb, sizeof(MorphContour));
	if (ca == NULL || cb == NULL)
		goto done;

	i = 0;
	for (p = sa->paths; p != NULL; p = p->next, ++i) {
		if (contour_load(&ca[i], p, i))
			goto done;
	}
	i = 0;
	for (p = sb->paths; p != NULL; p = p->next, ++i) {
		if (contour_load(&cb[i], p, i))
			goto done;
	}

	/* contours within one shape must not intersect */
	for (i = 0; i < na; ++i) {
		for (j = i + 1; j < na; ++j) {
			if (contours_intersect(&ca[i], &ca[j]))
				goto done;
			if (contours_intersect(&cb[i], &cb[j]))
				goto done;
		}
	}

	if (build_hierarchy(ca, na) || build_hierarchy(cb, nb))
		goto done;
	if (build_level(ca, cb, na, -1, -1, &vec))
		goto done;

	memcpy(out->id, sa->id, sizeof(out->id));
	effective_color(sa, out->ca);
	effective_color(sb, out->cb);
	out->paths = vec.items;
	out->npaths = vec.n;
	vec.items = NULL;
	vec.n = 0;
	ret = 0;
done:
	for (i = 0; i < vec.n; ++i) {
		free(vec.items[i].a);
		free(vec.items[i].b);
	}
	free(vec.items);
	if (ca != NULL) {
		for (i = 0; i < na; ++i)
			contour_free(&ca[i]);
		free(ca);
	}
	if (cb != NULL) {
		for (i = 0; i < nb; ++i)
			contour_free(&cb[i]);
		free(cb);
	}
	return ret;
}

/* ------------------------------------------------------------------ */
/* Image duplication                                                  */
/* ------------------------------------------------------------------ */

static NSVGimage* dup_image(const NSVGimage* img)
{
	NSVGimage* out;
	NSVGshape** tail;
	const NSVGshape* s;

	if (img == NULL)
		return NULL;
	out = (NSVGimage*)calloc(1, sizeof(NSVGimage));
	if (out == NULL)
		return NULL;
	out->width = img->width;
	out->height = img->height;
	tail = &out->shapes;
	for (s = img->shapes; s != NULL; s = s->next) {
		NSVGshape* d = (NSVGshape*)calloc(1, sizeof(NSVGshape));
		NSVGpath** ptail;
		const NSVGpath* p;
		if (d == NULL) {
			nsvgDelete(out);
			return NULL;
		}
		*tail = d;
		tail = &d->next;
		*d = *s;
		d->next = NULL;
		/* morph plans only carry solid fills without gradients */
		if (d->fill.type != NSVG_PAINT_COLOR)
			d->fill.type = NSVG_PAINT_NONE;
		if (d->stroke.type != NSVG_PAINT_COLOR)
			d->stroke.type = NSVG_PAINT_NONE;
		d->paths = NULL;
		ptail = &d->paths;
		for (p = s->paths; p != NULL; p = p->next) {
			NSVGpath* q = nsvgDuplicatePath((NSVGpath*)p);
			if (q == NULL) {
				nsvgDelete(out);
				return NULL;
			}
			*ptail = q;
			ptail = &q->next;
		}
	}
	return out;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

static int shape_validate(const NSVGshape* s)
{
	const NSVGpath* p;
	if (s->id[0] == '\0')
		return -1;
	if (s->fill.type != NSVG_PAINT_COLOR)
		return -1;
	if (s->stroke.type != NSVG_PAINT_NONE)
		return -1;
	if (s->paths == NULL)
		return -1;
	for (p = s->paths; p != NULL; p = p->next) {
		if (!p->closed)
			return -1;
		if (p->npts < 4 || (p->npts - 1) % 3 != 0)
			return -1;
	}
	return 0;
}

NSVGmorphPlan* nsvgMorphPlanCreate(const NSVGimage* first, const NSVGimage* last)
{
	NSVGmorphPlan* plan;
	const NSVGshape* s0;
	const NSVGshape* s1;
	const NSVGshape* t;
	int n0 = 0, n1 = 0, built = 0;

	if (first == NULL || last == NULL || first->shapes == NULL || last->shapes == NULL)
		return NULL;

	for (s0 = first->shapes; s0 != NULL; s0 = s0->next) {
		if (shape_validate(s0))
			return NULL;
		++n0;
	}
	for (s1 = last->shapes; s1 != NULL; s1 = s1->next) {
		if (shape_validate(s1))
			return NULL;
		++n1;
	}
	if (n0 != n1)
		return NULL;

	/* ids must be unique within each image */
	for (s0 = first->shapes; s0 != NULL; s0 = s0->next)
		for (t = s0->next; t != NULL; t = t->next)
			if (strcmp(s0->id, t->id) == 0)
				return NULL;
	for (s1 = last->shapes; s1 != NULL; s1 = s1->next)
		for (t = s1->next; t != NULL; t = t->next)
			if (strcmp(s1->id, t->id) == 0)
				return NULL;

	plan = (NSVGmorphPlan*)calloc(1, sizeof(NSVGmorphPlan));
	if (plan == NULL)
		return NULL;
	plan->w0 = first->width;
	plan->h0 = first->height;
	plan->w1 = last->width;
	plan->h1 = last->height;
	plan->shapes = (MorphShape*)calloc((size_t)n0, sizeof(MorphShape));
	if (plan->shapes == NULL) {
		free(plan);
		return NULL;
	}

	for (s0 = first->shapes; s0 != NULL; s0 = s0->next) {
		s1 = NULL;
		for (t = last->shapes; t != NULL; t = t->next) {
			if (strcmp(s0->id, t->id) == 0) {
				s1 = t;
				break;
			}
		}
		if (s1 == NULL)
			goto fail;
		if (build_shape(&plan->shapes[built], s0, s1))
			goto fail;
		++built;
	}
	plan->nshapes = built;

	plan->img0 = dup_image(first);
	plan->img1 = dup_image(last);
	if (plan->img0 == NULL || plan->img1 == NULL)
		goto fail;
	return plan;

fail:
	plan->nshapes = built;
	nsvgMorphPlanDestroy(plan);
	return NULL;
}

static unsigned char morph_byte(float v)
{
	if (!(v > 0))
		return 0;
	if (v > 1.0f)
		v = 1.0f;
	return (unsigned char)(v * 255.0f + 0.5f);
}

NSVGimage* nsvgMorphSample(const NSVGmorphPlan* plan, double t)
{
	NSVGimage* img;
	NSVGshape** tail;
	float ft;
	int si, pi, i;

	if (plan == NULL)
		return NULL;
	if (!(t > 0.0))
		return dup_image(plan->img0);
	if (t >= 1.0)
		return dup_image(plan->img1);
	ft = (float)t;

	img = (NSVGimage*)calloc(1, sizeof(NSVGimage));
	if (img == NULL)
		return NULL;
	img->width = plan->w0 + (plan->w1 - plan->w0) * ft;
	img->height = plan->h0 + (plan->h1 - plan->h0) * ft;
	tail = &img->shapes;

	for (si = 0; si < plan->nshapes; ++si) {
		const MorphShape* ms = &plan->shapes[si];
		NSVGshape* s = (NSVGshape*)calloc(1, sizeof(NSVGshape));
		NSVGpath** ptail;
		float rgba[4];
		if (s == NULL) {
			nsvgDelete(img);
			return NULL;
		}
		*tail = s;
		tail = &s->next;
		memcpy(s->id, ms->id, sizeof(s->id));
		for (i = 0; i < 4; ++i)
			rgba[i] = ms->ca[i] + (ms->cb[i] - ms->ca[i]) * ft;
		s->fill.type = NSVG_PAINT_COLOR;
		s->fill.color = (unsigned int)morph_byte(rgba[0]) |
		                ((unsigned int)morph_byte(rgba[1]) << 8) |
		                ((unsigned int)morph_byte(rgba[2]) << 16) |
		                ((unsigned int)morph_byte(rgba[3]) << 24);
		s->stroke.type = NSVG_PAINT_NONE;
		s->opacity = 1.0f;
		s->fillRule = NSVG_FILLRULE_EVENODD;
		s->flags = NSVG_FLAGS_VISIBLE;
		/* same default paint order as the parser: fill, stroke, markers;
		   a zeroed field would decode to NSVG_PAINT_FILL in all three
		   slots and paint the fill three times */
		s->paintOrder = NSVG_PAINT_FILL | (NSVG_PAINT_STROKE << 2) | (NSVG_PAINT_MARKERS << 4);
		ptail = &s->paths;
		for (pi = 0; pi < ms->npaths; ++pi) {
			const MorphPath* mp = &ms->paths[pi];
			NSVGpath* p = (NSVGpath*)calloc(1, sizeof(NSVGpath));
			if (p == NULL) {
				nsvgDelete(img);
				return NULL;
			}
			*ptail = p;
			ptail = &p->next;
			p->npts = mp->npts;
			p->closed = 1;
			p->pts = (float*)malloc(sizeof(float) * 2 * (size_t)mp->npts);
			if (p->pts == NULL) {
				nsvgDelete(img);
				return NULL;
			}
			for (i = 0; i < mp->npts * 2; ++i)
				p->pts[i] = mp->a[i] + (mp->b[i] - mp->a[i]) * ft;
			p->bounds[0] = p->bounds[1] = FLT_MAX;
			p->bounds[2] = p->bounds[3] = -FLT_MAX;
			for (i = 0; i < mp->npts; ++i) {
				float x = p->pts[i*2+0], y = p->pts[i*2+1];
				if (x < p->bounds[0]) p->bounds[0] = x;
				if (y < p->bounds[1]) p->bounds[1] = y;
				if (x > p->bounds[2]) p->bounds[2] = x;
				if (y > p->bounds[3]) p->bounds[3] = y;
			}
			if (pi == 0) {
				memcpy(s->bounds, p->bounds, sizeof(s->bounds));
			} else {
				if (p->bounds[0] < s->bounds[0]) s->bounds[0] = p->bounds[0];
				if (p->bounds[1] < s->bounds[1]) s->bounds[1] = p->bounds[1];
				if (p->bounds[2] > s->bounds[2]) s->bounds[2] = p->bounds[2];
				if (p->bounds[3] > s->bounds[3]) s->bounds[3] = p->bounds[3];
			}
		}
	}
	return img;
}

void nsvgMorphPlanDestroy(NSVGmorphPlan* plan)
{
	int si, pi;
	if (plan == NULL)
		return;
	for (si = 0; si < plan->nshapes; ++si) {
		MorphShape* ms = &plan->shapes[si];
		for (pi = 0; pi < ms->npaths; ++pi) {
			free(ms->paths[pi].a);
			free(ms->paths[pi].b);
		}
		free(ms->paths);
	}
	free(plan->shapes);
	nsvgDelete(plan->img0);
	nsvgDelete(plan->img1);
	free(plan);
}
