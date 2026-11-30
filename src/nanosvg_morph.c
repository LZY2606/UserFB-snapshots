/*
 * Morph planning for NanoSVG.
 *
 * Pairs the closed contours of two images that share the same shape ids,
 * aligns their winding and start point, and stores a common cubic
 * subdivision (by relative arc length) of every contour pair.  Sampling
 * interpolates control points and colours, producing a fresh NSVGimage that
 * never aliases the plan or any other sample.
 */

#include "nanosvg_morph.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MORPH_FLAT_STEPS 16     /* flattening steps per cubic for topology tests */
#define MORPH_ARC_STEPS 32      /* chord samples per cubic for arc-length lookup */
#define MORPH_ALIGN_SAMPLES 32  /* equidistant samples used to pick a start point */
#define MORPH_FRAC_EPS 1e-12

typedef struct { double x, y; } MVec;

/* A closed contour with its control points in traversal order:
 * p[0] is the start, then triples (c1, c2, end) per cubic segment. */
typedef struct {
	int nseg;
	MVec* p;          /* 3*nseg + 1 points */
	MVec* flat;       /* flattened polygon */
	int nflat;
	double area;      /* signed area of the flattened polygon */
	MVec centroid;
	MVec bmin, bmax;
	double longSide;
	int parent;       /* containing contour index, -1 for top level */
	int* children;    /* direct child contour indices, ascending */
	int nchildren;
} MContour;

/* A contour prepared for arc-length work. */
typedef struct {
	int nseg;
	MVec* p;
	double* seglen;   /* per segment chord length */
	double* cum;      /* nseg+1 global cumulative lengths */
	double total;
	double* lut;      /* nseg * (MORPH_ARC_STEPS+1) local cumulative lengths */
} MTraversal;

/* One paired contour, stored as K corresponding cubic pieces. */
typedef struct {
	int K;
	MVec* pa;         /* K*4 control points, first image */
	MVec* pb;         /* K*4 control points, last image */
} MPair;

typedef struct {
	char id[64];
	double rgba0[4];  /* effective RGBA bytes (alpha includes shape opacity) */
	double rgba1[4];
	char fillRule;
	unsigned char paintOrder;
	unsigned char flags;
	int npairs;
	MPair* pairs;
} MShape;

struct NSVGmorphPlan {
	NSVGimage* first; /* private deep copies of the inputs */
	NSVGimage* last;
	int nshapes;
	MShape* shapes;
};

/* ------------------------------------------------------------------------- */
/* Small vector / cubic helpers                                              */
/* ------------------------------------------------------------------------- */

static double morph_min(double a, double b) { return a < b ? a : b; }
static double morph_max(double a, double b) { return a > b ? a : b; }

static double morph_clamp(double v, double lo, double hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static MVec mvec(double x, double y)
{
	MVec v;
	v.x = x;
	v.y = y;
	return v;
}

static MVec mvec_lerp(MVec a, MVec b, double t)
{
	return mvec(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
}

static double mvec_dist2(MVec a, MVec b)
{
	double dx = a.x - b.x;
	double dy = a.y - b.y;
	return dx*dx + dy*dy;
}

static MVec cubic_eval(const MVec* c, double t)
{
	double mt = 1.0 - t;
	double b0 = mt*mt*mt;
	double b1 = 3.0*mt*mt*t;
	double b2 = 3.0*mt*t*t;
	double b3 = t*t*t;
	return mvec(b0*c[0].x + b1*c[1].x + b2*c[2].x + b3*c[3].x,
	            b0*c[0].y + b1*c[1].y + b2*c[2].y + b3*c[3].y);
}

static void cubic_split_left(const MVec* c, double t, MVec out[4])
{
	MVec ab = mvec_lerp(c[0], c[1], t);
	MVec bc = mvec_lerp(c[1], c[2], t);
	MVec cd = mvec_lerp(c[2], c[3], t);
	MVec abc = mvec_lerp(ab, bc, t);
	MVec bcd = mvec_lerp(bc, cd, t);
	MVec abcd = mvec_lerp(abc, bcd, t);
	out[0] = c[0];
	out[1] = ab;
	out[2] = abc;
	out[3] = abcd;
}

static void cubic_split_right(const MVec* c, double t, MVec out[4])
{
	MVec ab = mvec_lerp(c[0], c[1], t);
	MVec bc = mvec_lerp(c[1], c[2], t);
	MVec cd = mvec_lerp(c[2], c[3], t);
	MVec abc = mvec_lerp(ab, bc, t);
	MVec bcd = mvec_lerp(bc, cd, t);
	MVec abcd = mvec_lerp(abc, bcd, t);
	out[0] = abcd;
	out[1] = bcd;
	out[2] = cd;
	out[3] = c[3];
}

/* Extracts the sub-curve of c over [u0, u1] (0 <= u0 <= u1 <= 1). */
static void cubic_sub(const MVec* c, double u0, double u1, MVec out[4])
{
	MVec left[4];
	if (u1 <= 0.0) {
		out[0] = out[1] = out[2] = out[3] = c[0];
		return;
	}
	if (u1 >= 1.0) {
		memcpy(left, c, sizeof(left));
	} else {
		cubic_split_left(c, u1, left);
	}
	if (u0 <= 0.0) {
		memcpy(out, left, sizeof(left));
		return;
	}
	cubic_split_right(left, u0 / u1, out);
}

/* ------------------------------------------------------------------------- */
/* Arc-length traversal                                                      */
/* ------------------------------------------------------------------------- */

static int traversal_init(MTraversal* t, const MVec* pts, int nseg)
{
	int i, ok = 0, used = 0;
	double total = 0.0;
	int lutn = nseg * (MORPH_ARC_STEPS + 1);

	/* The parser can leave a degenerate closing segment whose endpoints all
	 * coincide with the start.  Drop zero-length segments so an arc-length
	 * split can never skip over a following one. */
	memset(t, 0, sizeof(*t));
	t->p = (MVec*)malloc(sizeof(MVec) * (size_t)(3*nseg + 1));
	t->seglen = (double*)malloc(sizeof(double) * (size_t)nseg);
	t->cum = (double*)malloc(sizeof(double) * (size_t)(nseg + 1));
	t->lut = (double*)malloc(sizeof(double) * (size_t)lutn);
	if (!t->p || !t->seglen || !t->cum || !t->lut) goto done;

	t->p[0] = pts[0];
	for (i = 0; i < nseg; ++i) {
		const MVec* c = &pts[3*i];
		double* lut;
		double acc = 0.0;
		MVec prev = c[0];

		/* Measure the segment first. */
		{
			double tmplut[MORPH_ARC_STEPS + 1];
			int k;
			tmplut[0] = 0.0;
			for (k = 1; k <= MORPH_ARC_STEPS; ++k) {
				MVec q = cubic_eval(c, (double)k / (double)MORPH_ARC_STEPS);
				acc += sqrt(mvec_dist2(prev, q));
				prev = q;
				tmplut[k] = acc;
			}
			if (acc <= 1e-12) continue; /* skip degenerate segment */
			lut = &t->lut[used * (MORPH_ARC_STEPS + 1)];
			memcpy(lut, tmplut, sizeof(tmplut));
		}
		{
			int b;
			const MVec* src = &pts[3*i];
			MVec* dst = &t->p[3*used];
			if (used == 0) dst[0] = src[0];
			for (b = 0; b < 3; ++b) dst[b + 1] = src[b + 1];
		}
		t->seglen[used] = acc;
		t->cum[used] = total;
		total += acc;
		++used;
	}
	if (used == 0) goto done;
	t->nseg = used;
	t->cum[used] = total;
	t->total = total;
	ok = total > 0.0;
done:
	if (!ok) {
		free(t->p); free(t->seglen); free(t->cum); free(t->lut);
		memset(t, 0, sizeof(*t));
	}
	return ok;
}

static void traversal_free(MTraversal* t)
{
	free(t->p);
	free(t->seglen);
	free(t->cum);
	free(t->lut);
	memset(t, 0, sizeof(*t));
}

/* Inverts a local arc length to a segment parameter. */
static double traversal_invert(const MTraversal* t, int seg, double local)
{
	const double* lut = &t->lut[seg * (MORPH_ARC_STEPS + 1)];
	double len = t->seglen[seg];
	int lo = 0, hi = MORPH_ARC_STEPS;

	if (local <= 0.0 || len <= 0.0) return 0.0;
	if (local >= len) return 1.0;
	/* Find the LUT cell containing local: lut[lo] <= local <= lut[lo+1]. */
	while (lo + 1 < hi) {
		int mid = (lo + hi) / 2;
		if (lut[mid] <= local) lo = mid;
		else hi = mid;
	}
	{
		double l0 = lut[lo], l1 = lut[lo + 1];
		double f = (l1 > l0) ? (local - l0) / (l1 - l0) : 0.0;
		return ((double)lo + f) / (double)MORPH_ARC_STEPS;
	}
}

/* Chooses the segment that owns a fraction.  At an exact boundary the later
 * segment is chosen, so an interval beginning on a boundary stays entirely
 * inside the following segment; a small tolerance absorbs round-off from
 * multiplying the fraction by the total length. */
static int traversal_segment(const MTraversal* t, double frac, double* targetOut)
{
	double target = morph_clamp(frac, 0.0, 1.0) * t->total;
	double eps = 1e-9 * t->total;
	int lo = 0, hi = t->nseg - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (t->cum[mid] <= target + eps) lo = mid;
		else hi = mid - 1;
	}
	if (targetOut) *targetOut = target;
	return lo;
}

static MVec traversal_point(const MTraversal* t, double frac)
{
	double target;
	int seg = traversal_segment(t, frac, &target);
	double local = morph_clamp(target - t->cum[seg], 0.0, t->seglen[seg]);
	double u = traversal_invert(t, seg, local);
	return cubic_eval(&t->p[3*seg], u);
}

/* Returns the sub-parameters of the interval [f0,f1] inside one segment. */
static void traversal_interval(const MTraversal* t, double f0, double f1,
                               int* segOut, double* u0Out, double* u1Out)
{
	double target0, target1, local0, local1;
	int seg = traversal_segment(t, f0, &target0);

	target1 = morph_clamp(f1, 0.0, 1.0) * t->total;
	local0 = morph_clamp(target0 - t->cum[seg], 0.0, t->seglen[seg]);
	local1 = morph_clamp(target1 - t->cum[seg], 0.0, t->seglen[seg]);
	*segOut = seg;
	*u0Out = traversal_invert(t, seg, local0);
	*u1Out = traversal_invert(t, seg, local1);
}

/* Builds a traversal whose segment order starts at segment k. */
static MVec* rotate_points(const MVec* p, int nseg, int k)
{
	MVec* q = (MVec*)malloc(sizeof(MVec) * (size_t)(3*nseg + 1));
	int s, idx = 1;
	if (!q) return NULL;
	q[0] = p[3*k];
	for (s = 0; s < nseg; ++s) {
		int seg = (k + s) % nseg;
		q[idx++] = p[3*seg + 1];
		q[idx++] = p[3*seg + 2];
		q[idx++] = p[3*seg + 3];
	}
	return q;
}

/* Reverses the traversal direction while keeping p[0] as the start. */
static MVec* reverse_points(const MVec* p, int nseg)
{
	MVec* r = (MVec*)malloc(sizeof(MVec) * (size_t)(3*nseg + 1));
	int k, m;
	if (!r) return NULL;
	for (k = 0; k < nseg; ++k) {
		for (m = 0; m < 4; ++m)
			r[3*k + m] = p[3*(nseg - k) - m];
	}
	r[3*nseg] = r[0];
	return r;
}

static MVec* copy_points(const MVec* p, int nseg)
{
	MVec* r = (MVec*)malloc(sizeof(MVec) * (size_t)(3*nseg + 1));
	if (r) memcpy(r, p, sizeof(MVec) * (size_t)(3*nseg + 1));
	return r;
}

/* ------------------------------------------------------------------------- */
/* Contour construction and geometry tests                                   */
/* ------------------------------------------------------------------------- */

static int contour_build(MContour* c, const NSVGpath* path)
{
	int nseg, i, s, nflat;
	double a2 = 0.0, cx = 0.0, cy = 0.0;

	memset(c, 0, sizeof(*c));
	c->parent = -1;
	if (path->npts < 4 || ((path->npts - 1) % 3) != 0) return 0;
	nseg = (path->npts - 1) / 3;

	c->nseg = nseg;
	c->p = (MVec*)malloc(sizeof(MVec) * (size_t)path->npts);
	if (!c->p) return 0;
	for (i = 0; i < path->npts; ++i)
		c->p[i] = mvec(path->pts[i*2], path->pts[i*2+1]);

	/* The parser guarantees a closed prefix is repeated as the last point. */
	{
		MVec d = mvec(c->p[0].x - c->p[3*nseg].x, c->p[0].y - c->p[3*nseg].y);
		if (d.x*d.x + d.y*d.y > 1e-10) return 0;
	}

	nflat = nseg * MORPH_FLAT_STEPS;
	c->flat = (MVec*)malloc(sizeof(MVec) * (size_t)(nflat > 0 ? nflat : 1));
	if (!c->flat) return 0;
	nflat = 0;
	for (s = 0; s < nseg; ++s) {
		const MVec* q = &c->p[3*s];
		for (i = 0; i < MORPH_FLAT_STEPS; ++i) {
			MVec v = cubic_eval(q, (double)i / (double)MORPH_FLAT_STEPS);
			/* Drop duplicated vertices (degenerate closing segments leave a
			 * run of them at the seam). */
			if (nflat > 0 && mvec_dist2(v, c->flat[nflat - 1]) < 1e-16) continue;
			c->flat[nflat++] = v;
		}
	}
	/* Drop a final duplicate of the first vertex too. */
	while (nflat > 1 && mvec_dist2(c->flat[nflat - 1], c->flat[0]) < 1e-16) --nflat;
	c->nflat = nflat;

	c->bmin = c->bmax = c->flat[0];
	for (i = 0; i < nflat; ++i) {
		int j = (i + 1) % nflat;
		const MVec* pi = &c->flat[i];
		const MVec* pj = &c->flat[j];
		double cross = pi->x * pj->y - pj->x * pi->y;
		a2 += cross;
		cx += (pi->x + pj->x) * cross;
		cy += (pi->y + pj->y) * cross;
		c->bmin.x = morph_min(c->bmin.x, pi->x);
		c->bmin.y = morph_min(c->bmin.y, pi->y);
		c->bmax.x = morph_max(c->bmax.x, pi->x);
		c->bmax.y = morph_max(c->bmax.y, pi->y);
	}
	c->area = a2 * 0.5;
	if (fabs(c->area) < 1e-12) return 0;
	c->centroid = mvec(cx / (3.0 * a2), cy / (3.0 * a2));

	c->longSide = morph_max(c->bmax.x - c->bmin.x, c->bmax.y - c->bmin.y);
	if (!(c->longSide > 0.0)) return 0;
	return 1;
}

static void contour_free(MContour* c)
{
	free(c->p);
	free(c->flat);
	free(c->children);
	memset(c, 0, sizeof(*c));
}

static int orient(const MVec* a, const MVec* b, const MVec* c)
{
	double v = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
	if (v > 1e-14) return 1;
	if (v < -1e-14) return -1;
	return 0;
}

static int on_segment(const MVec* a, const MVec* b, const MVec* p)
{
	double minx = morph_min(a->x, b->x), maxx = morph_max(a->x, b->x);
	double miny = morph_min(a->y, b->y), maxy = morph_max(a->y, b->y);
	if (p->x < minx - 1e-12 || p->x > maxx + 1e-12) return 0;
	if (p->y < miny - 1e-12 || p->y > maxy + 1e-12) return 0;
	return orient(a, b, p) == 0;
}

/* Closed-segment intersection test, touching counts as intersecting. */
static int seg_intersect(const MVec* a, const MVec* b, const MVec* c, const MVec* d)
{
	int o1 = orient(a, b, c);
	int o2 = orient(a, b, d);
	int o3 = orient(c, d, a);
	int o4 = orient(c, d, b);
	if (o1 != o2 && o3 != o4) return 1;
	if (o1 == 0 && on_segment(a, b, c)) return 1;
	if (o2 == 0 && on_segment(a, b, d)) return 1;
	if (o3 == 0 && on_segment(c, d, a)) return 1;
	if (o4 == 0 && on_segment(c, d, b)) return 1;
	return 0;
}

static int contour_self_intersects(const MContour* c)
{
	int i, j;
	if (c->nflat < 3) return 1;
	for (i = 0; i < c->nflat; ++i) {
		int i2 = (i + 1) % c->nflat;
		for (j = i + 1; j < c->nflat; ++j) {
			int j2 = (j + 1) % c->nflat;
			if (i == j || i2 == j || j2 == i) continue;
			if (seg_intersect(&c->flat[i], &c->flat[i2], &c->flat[j], &c->flat[j2]))
				return 1;
		}
	}
	return 0;
}

static int contours_intersect(const MContour* a, const MContour* b)
{
	int i, j;
	for (i = 0; i < a->nflat; ++i) {
		int i2 = (i + 1) % a->nflat;
		for (j = 0; j < b->nflat; ++j) {
			int j2 = (j + 1) % b->nflat;
			if (seg_intersect(&a->flat[i], &a->flat[i2], &b->flat[j], &b->flat[j2]))
				return 1;
		}
	}
	return 0;
}

static int contour_contains_point(const MContour* c, MVec p)
{
	int i, inside = 0;
	for (i = 0; i < c->nflat; ++i) {
		int j = (i + 1) % c->nflat;
		const MVec* a = &c->flat[i];
		const MVec* b = &c->flat[j];
		if (((a->y > p.y) != (b->y > p.y))) {
			double x = a->x + (p.y - a->y) * (b->x - a->x) / (b->y - a->y);
			if (x > p.x) inside = !inside;
		}
	}
	return inside;
}

/* Fills c->parent / c->children from containment.  Returns 0 on failure. */
static int contours_hierarchy(MContour* cs, int n)
{
	int i, j;

	for (i = 0; i < n; ++i) {
		int parent = -1;
		double best = 0.0;
		for (j = 0; j < n; ++j) {
			double area;
			if (i == j) continue;
			if (fabs(cs[j].area) <= fabs(cs[i].area)) continue;
			if (!contour_contains_point(&cs[j], cs[i].flat[0])) continue;
			area = fabs(cs[j].area);
			if (parent < 0 || area < best) {
				parent = j;
				best = area;
			}
		}
		cs[i].parent = parent;
	}
	for (i = 0; i < n; ++i)
		if (cs[i].parent >= 0) cs[cs[i].parent].nchildren++;
	for (i = 0; i < n; ++i) {
		MContour* c = &cs[i];
		if (c->nchildren > 0) {
			c->children = (int*)malloc(sizeof(int) * (size_t)c->nchildren);
			if (!c->children) return 0;
		}
		c->nchildren = 0;
	}
	for (i = 0; i < n; ++i)
		if (cs[i].parent >= 0)
			cs[cs[i].parent].children[cs[cs[i].parent].nchildren++] = i;
	return 1;
}

static int collect_roots(const MContour* cs, int n, int** out, int* count)
{
	int i, k = 0;
	int* idx = (int*)malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
	if (!idx) return 0;
	for (i = 0; i < n; ++i)
		if (cs[i].parent < 0) idx[k++] = i;
	*out = idx;
	*count = k;
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Start-point alignment                                                     */
/* ------------------------------------------------------------------------- */

static void contour_samples(const MTraversal* t, const MContour* c, MVec out[MORPH_ALIGN_SAMPLES])
{
	int i;
	for (i = 0; i < MORPH_ALIGN_SAMPLES; ++i) {
		MVec p = traversal_point(t, (double)i / (double)MORPH_ALIGN_SAMPLES);
		out[i] = mvec((p.x - c->centroid.x) / c->longSide,
		              (p.y - c->centroid.y) / c->longSide);
	}
}

static double sample_score(const MVec* a, const MVec* b)
{
	double s = 0.0;
	int i;
	for (i = 0; i < MORPH_ALIGN_SAMPLES; ++i)
		s += mvec_dist2(a[i], b[i]);
	return s;
}


/* ------------------------------------------------------------------------- */
/* One-to-one pairing by minimum squared centroid distance                   */
/* ------------------------------------------------------------------------- */

/* Hungarian assignment for a square cost matrix; returns row->col.  The
 * total cost is minimal; among minima callers pick lexicographically. */
static int hungarian(const double* cost, int n, int* colOfRow)
{
	double* u = (double*)calloc((size_t)n + 1, sizeof(double));
	double* v = (double*)calloc((size_t)n + 1, sizeof(double));
	int* p = (int*)calloc((size_t)n + 1, sizeof(int));
	int* way = (int*)calloc((size_t)n + 1, sizeof(int));
	int i, j;
	if (!u || !v || !p || !way) {
		free(u); free(v); free(p); free(way);
		return 0;
	}
	for (i = 1; i <= n; ++i) {
		p[0] = i;
		{
			int j0 = 0;
			double* minv = (double*)malloc(sizeof(double) * (size_t)(n + 1));
			char* used = (char*)calloc((size_t)n + 1, sizeof(char));
			if (!minv || !used) {
				free(minv); free(used);
				free(u); free(v); free(p); free(way);
				return 0;
			}
			for (j = 0; j <= n; ++j) minv[j] = HUGE_VAL;
			do {
				int i0 = p[j0], j1 = 0;
				double delta = HUGE_VAL;
				used[j0] = 1;
				for (j = 1; j <= n; ++j) {
					if (used[j]) continue;
					{
						double cur = cost[(i0 - 1)*n + (j - 1)] - u[i0] - v[j];
						if (cur < minv[j]) { minv[j] = cur; way[j] = j0; }
						if (minv[j] < delta) { delta = minv[j]; j1 = j; }
					}
				}
				for (j = 0; j <= n; ++j) {
					if (used[j]) { u[p[j]] += delta; v[j] -= delta; }
					else minv[j] -= delta;
				}
				j0 = j1;
			} while (p[j0] != 0);
			do {
				int j1 = way[j0];
				p[j0] = p[j1];
				j0 = j1;
			} while (j0);
			free(minv); free(used);
		}
	}
	for (j = 1; j <= n; ++j)
		if (p[j] > 0) colOfRow[p[j] - 1] = j - 1;
	free(u); free(v); free(p); free(way);
	return 1;
}

/* Minimum total cost of assigning row positions rowIdx[0..r-1] to column
 * positions colIdx[0..r-1] of the cost matrix (r == c). */
static int min_assignment(const double* cost, int n, const int* rowIdx,
                          const int* colIdx, int r, double* total)
{
	int a, b, ok = 0;
	double* sub = NULL;
	int* subCol = NULL;

	if (r == 0) { *total = 0.0; return 1; }
	sub = (double*)malloc(sizeof(double) * (size_t)r * (size_t)r);
	subCol = (int*)malloc(sizeof(int) * (size_t)r);
	if (!sub || !subCol) goto done;
	for (a = 0; a < r; ++a)
		for (b = 0; b < r; ++b)
			sub[a*r + b] = cost[rowIdx[a]*n + colIdx[b]];
	if (!hungarian(sub, r, subCol)) goto done;
	*total = 0.0;
	for (a = 0; a < r; ++a) *total += sub[a*r + subCol[a]];
	ok = 1;
done:
	free(sub); free(subCol);
	return ok;
}

/* Lexicographically smallest optimal assignment.  Rows are the children of
 * the first parent, columns those of the last parent, both ascending; the
 * result is the chosen column position for every row position. */
static int pair_children(const MContour* ca, const int* rows, int n,
                         const MContour* cb, const int* cols, int** outCol)
{
	double* cost = (double*)malloc(sizeof(double) * (size_t)n * (size_t)n);
	int* colOfRow = (int*)malloc(sizeof(int) * (size_t)n);
	int* assign = (int*)malloc(sizeof(int) * (size_t)n);
	int* remRows = (int*)malloc(sizeof(int) * (size_t)n);
	int* remCols = (int*)malloc(sizeof(int) * (size_t)n);
	int i, j, k, ok = 0;
	double budget = 0.0, spent = 0.0;

	*outCol = NULL;
	if (!cost || !colOfRow || !assign || !remRows || !remCols) goto done;
	for (i = 0; i < n; ++i)
		for (j = 0; j < n; ++j)
			cost[i*n + j] = mvec_dist2(ca[rows[i]].centroid, cb[cols[j]].centroid);

	if (!hungarian(cost, n, colOfRow)) goto done;
	for (i = 0; i < n; ++i) budget += cost[i*n + colOfRow[i]];

	for (i = 0; i < n; ++i) {
		int placed = 0;
		for (j = 0; j < n && !placed; ++j) {
			int used = 0, nr = 0, nc = 0;
			double rest = 0.0;
			for (k = 0; k < i; ++k)
				if (assign[k] == j) used = 1;
			if (used) continue;
			for (k = i + 1; k < n; ++k) remRows[nr++] = k;
			for (k = 0; k < n; ++k) {
				int taken = 0, z;
				for (z = 0; z < i; ++z)
					if (assign[z] == k) taken = 1;
				if (taken || k == j) continue;
				remCols[nc++] = k;
			}
			if (nr != nc) goto done;
			if (!min_assignment(cost, n, remRows, remCols, nr, &rest)) goto done;
			if (fabs(spent + cost[i*n + j] + rest - budget)
			        <= 1e-9 * (1.0 + fabs(budget))) {
				assign[i] = j;
				spent += cost[i*n + j];
				placed = 1;
			}
		}
		if (!placed) goto done;
	}

	*outCol = (int*)malloc(sizeof(int) * (size_t)n);
	if (!*outCol) goto done;
	for (i = 0; i < n; ++i) (*outCol)[i] = cols[assign[i]];
	ok = 1;
done:
	if (!ok) { free(*outCol); *outCol = NULL; }
	free(cost); free(colOfRow); free(assign); free(remRows); free(remCols);
	return ok;
}



/* ------------------------------------------------------------------------- */
/* Shape/image cloning helpers                                               */
/* ------------------------------------------------------------------------- */

static int morph_clone_paint(NSVGpaint* dst, const NSVGpaint* src)
{
	dst->type = src->type;
	if (src->type == NSVG_PAINT_LINEAR_GRADIENT || src->type == NSVG_PAINT_RADIAL_GRADIENT) {
		const NSVGgradient* g = src->gradient;
		NSVGgradient* copy;
		int stops;
		size_t size;
		dst->gradient = NULL;
		if (g == NULL) return 1;
		stops = g->nstops > 0 ? g->nstops : 1;
		size = sizeof(NSVGgradient) + (size_t)(stops - 1) * sizeof(NSVGgradientStop);
		copy = (NSVGgradient*)malloc(size);
		if (copy == NULL) return 0;
		memcpy(copy, g, size);
		dst->gradient = copy;
	} else {
		dst->color = src->color;
	}
	return 1;
}

static void morph_free_paint(NSVGpaint* paint)
{
	if (paint->type == NSVG_PAINT_LINEAR_GRADIENT || paint->type == NSVG_PAINT_RADIAL_GRADIENT)
		free(paint->gradient);
}

static void morph_free_paths(NSVGpath* path)
{
	while (path) {
		NSVGpath* next = path->next;
		free(path->pts);
		free(path);
		path = next;
	}
}

static void morph_free_shape(NSVGshape* shape)
{
	morph_free_paths(shape->paths);
	morph_free_paint(&shape->fill);
	morph_free_paint(&shape->stroke);
	free(shape);
}

/* Tight-enough bounds from a flattened sampling of the path. */
static void morph_path_bounds(NSVGpath* path)
{
	int i, s, nseg = (path->npts - 1) / 3;
	float b[4];
	int have = 0;
	for (s = 0; s < nseg; ++s) {
		for (i = 0; i <= MORPH_FLAT_STEPS; ++i) {
			double u = (double)i / (double)MORPH_FLAT_STEPS;
			double mt = 1.0 - u, x, y;
			const float* q = &path->pts[s*6];
			double b0 = mt*mt*mt, b1 = 3.0*mt*mt*u, b2 = 3.0*mt*u*u, b3 = u*u*u;
			x = b0*q[0] + b1*q[2] + b2*q[4] + b3*q[6];
			y = b0*q[1] + b1*q[3] + b2*q[5] + b3*q[7];
			if (!have) { b[0] = b[2] = (float)x; b[1] = b[3] = (float)y; have = 1; }
			else {
				if (x < b[0]) b[0] = (float)x;
				if (y < b[1]) b[1] = (float)y;
				if (x > b[2]) b[2] = (float)x;
				if (y > b[3]) b[3] = (float)y;
			}
		}
	}
	if (have) memcpy(path->bounds, b, sizeof(b));
	else memset(path->bounds, 0, sizeof(b));
}

static void morph_shape_bounds(NSVGshape* shape)
{
	NSVGpath* p;
	int have = 0;
	for (p = shape->paths; p; p = p->next) {
		morph_path_bounds(p);
		if (!have) { memcpy(shape->bounds, p->bounds, sizeof(shape->bounds)); have = 1; }
		else {
			shape->bounds[0] = shape->bounds[0] < p->bounds[0] ? shape->bounds[0] : p->bounds[0];
			shape->bounds[1] = shape->bounds[1] < p->bounds[1] ? shape->bounds[1] : p->bounds[1];
			shape->bounds[2] = shape->bounds[2] > p->bounds[2] ? shape->bounds[2] : p->bounds[2];
			shape->bounds[3] = shape->bounds[3] > p->bounds[3] ? shape->bounds[3] : p->bounds[3];
		}
	}
	if (!have) memset(shape->bounds, 0, sizeof(shape->bounds));
}

/* ------------------------------------------------------------------------- */
/* Shape preparation                                                         */
/* ------------------------------------------------------------------------- */

static int shape_rgba(const NSVGshape* s, double rgba[4])
{
	unsigned int c = s->fill.color;
	if (s->fill.type != NSVG_PAINT_COLOR) return 0;
	rgba[0] = (double)(c & 0xff);
	rgba[1] = (double)((c >> 8) & 0xff);
	rgba[2] = (double)((c >> 16) & 0xff);
	rgba[3] = (double)((c >> 24) & 0xff) * (double)s->opacity;
	return 1;
}

/* Collects and validates every contour of a shape.  On failure frees all
 * storage and returns NULL. */
static MContour* shape_contours(const NSVGshape* s, int* count)
{
	int n = 0, i = 0, ok = 1;
	const NSVGpath* p;
	MContour* cs;

	*count = 0;
	for (p = s->paths; p != NULL; p = p->next) {
		if (!p->closed) return NULL;
		++n;
	}
	if (n == 0) return NULL;
	cs = (MContour*)calloc((size_t)n, sizeof(MContour));
	if (!cs) return NULL;

	for (p = s->paths; p != NULL; p = p->next) {
		if (!contour_build(&cs[i], p)) { ok = 0; ++i; break; }
		++i;
	}
	if (ok) {
		for (i = 0; i < n; ++i) {
			if (contour_self_intersects(&cs[i])) { ok = 0; break; }
		}
	}
	if (ok) {
		for (i = 0; i < n; ++i) {
			int j;
			for (j = i + 1; j < n; ++j) {
				if (contours_intersect(&cs[i], &cs[j])) { ok = 0; break; }
			}
			if (!ok) break;
		}
	}
	if (ok && !contours_hierarchy(cs, n)) ok = 0;
	if (!ok) {
		for (i = 0; i < n; ++i) contour_free(&cs[i]);
		free(cs);
		return NULL;
	}
	*count = n;
	return cs;
}


/* Builds the paired cubic list for one contour pair.  Both contours are
 * rotated to their aligned start and wound consistently; K is the union of
 * the two segment boundaries after the start point is fixed. */
static int build_pair(MPair* pair, const MTraversal* ta, const MTraversal* tb)
{
	int k, ka, kb, K = 0;
	double* fracs;
	MVec* pa;
	MVec* pb;

	fracs = (double*)malloc(sizeof(double) * (size_t)(ta->nseg + tb->nseg + 2));
	if (!fracs) return 0;
	ka = kb = 0;
	fracs[K++] = 0.0;
	while (ka < ta->nseg || kb < tb->nseg) {
		double na = ka < ta->nseg ? ta->cum[ka + 1] / ta->total : 2.0;
		double nb = kb < tb->nseg ? tb->cum[kb + 1] / tb->total : 2.0;
		double next;
		if (ka >= ta->nseg) { next = nb; ++kb; }
		else if (kb >= tb->nseg) { next = na; ++ka; }
		else if (na < nb - MORPH_FRAC_EPS) { next = na; ++ka; }
		else if (nb < na - MORPH_FRAC_EPS) { next = nb; ++kb; }
		else { next = na; ++ka; ++kb; }
		if (next > fracs[K-1] + MORPH_FRAC_EPS)
			fracs[K++] = next;
	}
	if (K < 2) { free(fracs); return 0; }
	pair->K = K - 1;
	pair->pa = (MVec*)malloc(sizeof(MVec) * 4 * (size_t)(K - 1));
	pair->pb = (MVec*)malloc(sizeof(MVec) * 4 * (size_t)(K - 1));
	pa = pair->pa;
	pb = pair->pb;
	if (!pa || !pb) return 0;

	/* Walk both traversals, splitting only at the collected fractions. */
	for (k = 0; k + 1 < K; ++k) {
		double f0 = fracs[k], f1 = fracs[k + 1];
		int sA, sB;
		double u0, u1, v0, v1;
		traversal_interval(ta, f0, f1, &sA, &u0, &u1);
		traversal_interval(tb, f0, f1, &sB, &v0, &v1);
		cubic_sub(&ta->p[3*sA], u0, u1, &pa[4*k]);
		cubic_sub(&tb->p[3*sB], v0, v1, &pb[4*k]);
	}
	free(fracs);
	return 1;
}

static void pair_free(MPair* pair)
{
	free(pair->pa);
	free(pair->pb);
	memset(pair, 0, sizeof(*pair));
}

/* ------------------------------------------------------------------------- */
/* Hierarchy-aware contour matching                                          */
/* ------------------------------------------------------------------------- */

typedef struct {
	MPair* items;
	int count;
	int cap;
} PairList;

static int pairlist_push(PairList* l, const MPair* p)
{
	if (l->count == l->cap) {
		int cap = l->cap ? l->cap * 2 : 8;
		MPair* items = (MPair*)realloc(l->items, sizeof(MPair) * (size_t)cap);
		if (!items) return 0;
		l->items = items;
		l->cap = cap;
	}
	l->items[l->count++] = *p;
	return 1;
}

static void pairlist_free(PairList* l)
{
	int i;
	for (i = 0; i < l->count; ++i) pair_free(&l->items[i]);
	free(l->items);
	memset(l, 0, sizeof(*l));
}

/* Builds one aligned pair between contour ia of A and contour ib of B.
 * The first contour keeps its original start.  Winding is unified to A's
 * direction by reversing B when required; the B start is then chosen among
 * its original segment endpoints (in the end contour's own order, so ties
 * favour the earlier one) by normalised equal-arc comparison. */
static int make_pair(MPair* out, const MContour* ca, const MContour* cb,
                     const MTraversal* ta)
{
	MVec as[MORPH_ALIGN_SAMPLES];
	int nsegB = cb->nseg;
	int sameWinding = (ca->area > 0.0) == (cb->area > 0.0);
	int k0, bestK0 = 0, have = 0;
	double best = 0.0;
	MVec* reversed = NULL;
	MVec* chosen = NULL;
	MTraversal tb;
	int ok = 0;

	memset(out, 0, sizeof(*out));
	if (!ta) return 0;
	contour_samples(ta, ca, as);

	if (!sameWinding) {
		reversed = reverse_points(cb->p, nsegB);
		if (!reversed) return 0;
	}

	/* Enumerate the end contour's original segment starts in path order. */
	for (k0 = 0; k0 < nsegB; ++k0) {
		MVec* rot;
		MTraversal tmp;
		MVec bs[MORPH_ALIGN_SAMPLES];
		double score;
		int rotIdx = sameWinding ? k0 : (nsegB - k0) % nsegB;
		rot = rotate_points(sameWinding ? cb->p : reversed, nsegB, rotIdx);
		if (!rot) goto done;
		if (!traversal_init(&tmp, rot, nsegB)) { free(rot); goto done; }
		free(rot);
		contour_samples(&tmp, cb, bs);
		traversal_free(&tmp);
		score = sample_score(as, bs);
		if (!have || score < best) {
			best = score;
			bestK0 = k0;
			have = 1;
		}
	}
	if (!have) goto done;

	{
		int rotIdx = sameWinding ? bestK0 : (nsegB - bestK0) % nsegB;
		chosen = rotate_points(sameWinding ? cb->p : reversed, nsegB, rotIdx);
		if (!chosen) goto done;
	}
	if (!traversal_init(&tb, chosen, nsegB)) goto done;
	ok = build_pair(out, ta, &tb);
	traversal_free(&tb);
done:
	free(reversed);
	free(chosen);
	return ok;
}

/* Recursively pairs children of a matched parent pair.  On any structural
 * mismatch (counts, recursion failure) returns 0. */
static int match_children(const MContour* ca, int ia, const MContour* cb, int ib,
                          PairList* list);

static int match_pair_recursive(const MContour* ca, int ia, const MContour* cb, int ib,
                                PairList* list)
{
	MVec* pa;
	MVec* pb;
	MTraversal ta;
	MPair pair;
	int ok;

	pa = copy_points(ca[ia].p, ca[ia].nseg);
	if (!pa) return 0;
	(void)pb;
	if (!traversal_init(&ta, pa, ca[ia].nseg)) { free(pa); return 0; }
	ok = make_pair(&pair, &ca[ia], &cb[ib], &ta);
	traversal_free(&ta);
	free(pa);
	if (!ok) return 0;
	if (!pairlist_push(list, &pair)) { pair_free(&pair); return 0; }
	if (!match_children(ca, ia, cb, ib, list)) return 0;
	return 1;
}

static int match_children(const MContour* ca, int ia, const MContour* cb, int ib,
                          PairList* list)
{
	int n = ca[ia].nchildren;
	int* col = NULL;
	int i, ok = 0;

	if (n != cb[ib].nchildren) return 0;
	if (n == 0) return 1;
	if (!pair_children(ca, ca[ia].children, n, cb, cb[ib].children, &col)) return 0;
	ok = 1;
	for (i = 0; i < n && ok; ++i)
		ok = match_pair_recursive(ca, ca[ia].children[i], cb, col[i], list);
	free(col);
	return ok;
}

/* Builds all pairs for one shape id. */
static int build_shape_pairs(MShape* ms, const NSVGshape* a, const NSVGshape* b)
{
	int na = 0, nb = 0, nra = 0, nrb = 0, i, ok = 0;
	MContour* ca = NULL;
	MContour* cb = NULL;
	int* rootsA = NULL;
	int* rootsB = NULL;
	PairList list;
	memset(&list, 0, sizeof(list));

	if (!shape_rgba(a, ms->rgba0) || !shape_rgba(b, ms->rgba1)) goto done;

	ca = shape_contours(a, &na);
	cb = shape_contours(b, &nb);
	if (!ca || !cb) goto done;
	if (!collect_roots(ca, na, &rootsA, &nra)) goto done;
	if (!collect_roots(cb, nb, &rootsB, &nrb)) goto done;
	if (nra != nrb || nra == 0) goto done;

	/* Pair top-level outers with the same minimal-centroid rule. */
	{
		int* col = NULL;
		if (!pair_children(ca, rootsA, nra, cb, rootsB, &col)) goto done;
		ok = 1;
		for (i = 0; i < nra && ok; ++i)
			ok = match_pair_recursive(ca, rootsA[i], cb, col[i], &list);
		free(col);
	}
	if (!ok) goto done;

	ms->npairs = list.count;
	ms->pairs = list.items;
	list.items = NULL;
	list.count = list.cap = 0;
	ok = ms->npairs > 0;
done:
	if (ca) { int k; for (k = 0; k < na; ++k) contour_free(&ca[k]); free(ca); }
	if (cb) { int k; for (k = 0; k < nb; ++k) contour_free(&cb[k]); free(cb); }
	free(rootsA);
	free(rootsB);
	pairlist_free(&list);
	return ok;
}

/* ------------------------------------------------------------------------- */
/* Plan construction                                                         */
/* ------------------------------------------------------------------------- */

static void free_shape_pairs(MShape* ms)
{
	int i;
	for (i = 0; i < ms->npairs; ++i) pair_free(&ms->pairs[i]);
	free(ms->pairs);
	ms->pairs = NULL;
	ms->npairs = 0;
}

static void plan_free_content(NSVGmorphPlan* plan)
{
	int i;
	if (!plan) return;
	if (plan->shapes) {
		for (i = 0; i < plan->nshapes; ++i) free_shape_pairs(&plan->shapes[i]);
		free(plan->shapes);
	}
	if (plan->first) nsvgDelete(plan->first);
	if (plan->last) nsvgDelete(plan->last);
	plan->shapes = NULL;
	plan->nshapes = 0;
	plan->first = plan->last = NULL;
}

static NSVGshape* find_shape(const NSVGimage* img, const char* id)
{
	NSVGshape* s;
	NSVGshape* found = NULL;
	for (s = img->shapes; s != NULL; s = s->next) {
		if (strcmp(s->id, id)) continue;
		if (found != NULL) return NULL; /* duplicate id */
		found = s;
	}
	return found;
}

static int image_ids_valid(const NSVGimage* img)
{
	NSVGshape* a;
	NSVGshape* b;
	for (a = img->shapes; a != NULL; a = a->next) {
		if (a->id[0] == '\0') return 0;
		for (b = a->next; b != NULL; b = b->next)
			if (!strcmp(a->id, b->id)) return 0;
	}
	return 1;
}

static NSVGimage* clone_image(const NSVGimage* src);

NSVGmorphPlan* nsvgMorphPlanCreate(const NSVGimage* first, const NSVGimage* last)
{
	NSVGmorphPlan* plan;
	int n = 0, i = 0;
	NSVGshape* s;

	if (!first || !last || !first->shapes || !last->shapes) return NULL;
	if (!image_ids_valid(first) || !image_ids_valid(last)) return NULL;
	for (s = first->shapes; s != NULL; s = s->next) ++n;
	if (n == 0) return NULL;

	plan = (NSVGmorphPlan*)calloc(1, sizeof(NSVGmorphPlan));
	if (!plan) return NULL;
	plan->first = clone_image(first);
	plan->last = clone_image(last);
	if (!plan->first || !plan->last) { nsvgMorphPlanDestroy(plan); return NULL; }

	plan->shapes = (MShape*)calloc((size_t)n, sizeof(MShape));
	if (!plan->shapes) { nsvgMorphPlanDestroy(plan); return NULL; }
	plan->nshapes = n;

	for (s = plan->first->shapes; s != NULL; s = s->next, ++i) {
		NSVGshape* mate = find_shape(plan->last, s->id);
		MShape* ms = &plan->shapes[i];
		if (!mate) { nsvgMorphPlanDestroy(plan); return NULL; }
		strncpy(ms->id, s->id, sizeof(ms->id) - 1);
		ms->id[sizeof(ms->id) - 1] = '\0';
		ms->fillRule = s->fillRule;
		ms->paintOrder = s->paintOrder;
		ms->flags = s->flags;
		if (!build_shape_pairs(ms, s, mate)) {
			nsvgMorphPlanDestroy(plan);
			return NULL;
		}
	}

	/* Every id of the last image must have been consumed. */
	for (s = plan->last->shapes; s != NULL; s = s->next) {
		if (!find_shape(plan->first, s->id)) { nsvgMorphPlanDestroy(plan); return NULL; }
	}
	return plan;
}

void nsvgMorphPlanDestroy(NSVGmorphPlan* plan)
{
	if (!plan) return;
	plan_free_content(plan);
	free(plan);
}

/* ------------------------------------------------------------------------- */
/* Sampling                                                                  */
/* ------------------------------------------------------------------------- */

static int copy_path_list(NSVGpath** dst, const NSVGpath* src)
{
	NSVGpath* head = NULL;
	NSVGpath* tail = NULL;
	const NSVGpath* p;
	for (p = src; p != NULL; p = p->next) {
		NSVGpath* q = nsvgDuplicatePath((NSVGpath*)p);
		if (!q) {
			while (head) { NSVGpath* nx = head->next; free(head->pts); free(head); head = nx; }
			return 0;
		}
		if (!head) head = q; else tail->next = q;
		tail = q;
	}
	*dst = head;
	return 1;
}

static int copy_shape_attrs(NSVGshape* dst, const NSVGshape* src)
{
	memcpy(dst, src, sizeof(NSVGshape));
	dst->paths = NULL;
	dst->next = NULL;
	dst->fill.gradient = NULL;
	dst->stroke.gradient = NULL;
	if (!morph_clone_paint(&dst->fill, &src->fill)) return 0;
	if (!morph_clone_paint(&dst->stroke, &src->stroke)) {
		if (dst->fill.type == NSVG_PAINT_LINEAR_GRADIENT ||
		    dst->fill.type == NSVG_PAINT_RADIAL_GRADIENT)
			free(dst->fill.gradient);
		return 0;
	}
	return 1;
}

static NSVGimage* clone_image(const NSVGimage* src)
{
	NSVGimage* img;
	NSVGshape* tail = NULL;
	const NSVGshape* s;

	img = (NSVGimage*)calloc(1, sizeof(NSVGimage));
	if (!img) return NULL;
	img->width = src->width;
	img->height = src->height;
	for (s = src->shapes; s != NULL; s = s->next) {
		NSVGshape* d = (NSVGshape*)malloc(sizeof(NSVGshape));
		if (!d) { nsvgDelete(img); return NULL; }
		if (!copy_shape_attrs(d, s) || !copy_path_list(&d->paths, s->paths)) {
			morph_free_paint(&d->fill);
			morph_free_paint(&d->stroke);
			morph_free_paths(d->paths);
			free(d);
			nsvgDelete(img);
			return NULL;
		}
		if (!tail) img->shapes = d; else tail->next = d;
		tail = d;
	}
	return img;
}

static double lerp_channel(double a, double b, double t)
{
	double v = a + (b - a) * t;
	return morph_clamp(floor(v + 0.5), 0.0, 255.0);
}

static NSVGpath* build_sample_paths(const MPair* pair, double t)
{
	int k, npts = pair->K * 3 + 1;
	NSVGpath* path = (NSVGpath*)calloc(1, sizeof(NSVGpath));
	float* pts;
	float* bounds;
	if (!path) return NULL;
	pts = (float*)malloc(sizeof(float) * 2 * (size_t)npts);
	if (!pts) { free(path); return NULL; }
	path->pts = pts;
	path->npts = npts;
	path->closed = 1;
	for (k = 0; k < pair->K; ++k) {
		MVec c[4];
		int m;
		for (m = 0; m < 4; ++m) {
			MVec a = pair->pa[4*k + m];
			MVec b = pair->pb[4*k + m];
			c[m] = mvec(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
		}
		if (k == 0) {
			pts[0] = (float)c[0].x;
			pts[1] = (float)c[0].y;
		}
		pts[2*(3*k + 1) + 0] = (float)c[1].x;
		pts[2*(3*k + 1) + 1] = (float)c[1].y;
		pts[2*(3*k + 2) + 0] = (float)c[2].x;
		pts[2*(3*k + 2) + 1] = (float)c[2].y;
		pts[2*(3*k + 3) + 0] = (float)c[3].x;
		pts[2*(3*k + 3) + 1] = (float)c[3].y;
	}
	/* Bounding box is refined from cubic samples after all pairs are built. */
	bounds = path->bounds;
	bounds[0] = bounds[1] = pts[0];
	bounds[2] = bounds[3] = pts[1];
	for (k = 0; k < npts; ++k) {
		float x = pts[2*k], y = pts[2*k + 1];
		if (x < bounds[0]) bounds[0] = x;
		if (y < bounds[1]) bounds[1] = y;
		if (x > bounds[2]) bounds[2] = x;
		if (y > bounds[3]) bounds[3] = y;
	}
	return path;
}

static NSVGshape* build_sample_shape(const MShape* ms, const NSVGshape* model, double t)
{
	NSVGshape* shape = (NSVGshape*)malloc(sizeof(NSVGshape));
	int i;

	if (!shape) return NULL;
	if (!copy_shape_attrs(shape, model)) { free(shape); return NULL; }
	shape->opacity = 1.0f;
	if (shape->fill.type == NSVG_PAINT_COLOR) {
		double r = lerp_channel(ms->rgba0[0], ms->rgba1[0], t);
		double g = lerp_channel(ms->rgba0[1], ms->rgba1[1], t);
		double b = lerp_channel(ms->rgba0[2], ms->rgba1[2], t);
		double a = lerp_channel(ms->rgba0[3], ms->rgba1[3], t);
		shape->fill.color = (unsigned int)r | ((unsigned int)g << 8) |
		                    ((unsigned int)b << 16) | ((unsigned int)a << 24);
	}
	shape->fillRule = ms->fillRule;
	shape->paintOrder = ms->paintOrder;
	shape->flags = ms->flags;
	for (i = 0; i < ms->npairs; ++i) {
		NSVGpath* path = build_sample_paths(&ms->pairs[i], t);
		NSVGpath* tail;
		if (!path) { morph_free_shape(shape); return NULL; }
		if (!shape->paths) shape->paths = path;
		else { for (tail = shape->paths; tail->next; tail = tail->next) {} tail->next = path; }
	}
	morph_shape_bounds(shape);
	return shape;
}

NSVGimage* nsvgMorphSample(const NSVGmorphPlan* plan, double t)
{
	NSVGimage* out;
	NSVGshape* tail = NULL;
	const NSVGshape* model;
	MShape* ms;
	int i;

	if (!plan) return NULL;
	if (t <= 0.0) return clone_image(plan->first);
	if (t >= 1.0) return clone_image(plan->last);

	out = (NSVGimage*)calloc(1, sizeof(NSVGimage));
	if (!out) return NULL;
	out->width = plan->first->width;
	out->height = plan->first->height;

	model = plan->first->shapes;
	ms = plan->shapes;
	for (i = 0; i < plan->nshapes; ++i, model = model->next, ++ms) {
		NSVGshape* shape = build_sample_shape(ms, model, t);
		if (!shape) { nsvgDelete(out); return NULL; }
		if (!tail) out->shapes = shape; else tail->next = shape;
		tail = shape;
	}
	return out;
}
