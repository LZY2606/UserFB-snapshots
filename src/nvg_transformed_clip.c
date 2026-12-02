//
// nvg_transformed_clip.c
//
// Exact convex transformed-scissor intersection for NanoVG.  See
// nvg_transformed_clip.h for the design overview.  This translation unit
// depends only on the C standard library / libm so the clipping code is
// reusable outside NanoVG as well.
//

#include "nvg_transformed_clip.h"

#include <math.h>
#include <string.h>

#define NTC_AREA_EPS 1e-7f		// doubled-area below this is treated as degenerate
#define NTC_DUP_DIST2 1e-12f		// consecutive duplicate point threshold (squared)
#define NTC_CROSS_EPS 1e-6f		// collinear cross threshold (units^2-ish)
#define NTC_SMALL_DEN 1e-12f

typedef struct NTCVec {
	float x, y;
} NTCVec;

static float ntc_cross(float ax, float ay, float bx, float by)
{
	return ax * by - ay * bx;
}

static float ntc_area2_points(const NVGTClipPoint* p, int n)
{
	float a = 0.0f;
	int i;
	for (i = 0; i < n; ++i) {
		int j = (i + 1) % n;
		a += p[i].x * p[j].y - p[j].x * p[i].y;
	}
	return a;
}

static void ntc_reverse(NVGTClipPoint* p, int n)
{
	int i, j;
	for (i = 0, j = n - 1; i < j; ++i, --j) {
		NVGTClipPoint tmp = p[i];
		p[i] = p[j];
		p[j] = tmp;
	}
}

static float ntc_dist2(const NVGTClipPoint* a, const NVGTClipPoint* b)
{
	float dx = a->x - b->x, dy = a->y - b->y;
	return dx * dx + dy * dy;
}

/* Remove consecutive duplicate vertices (cyclic) and collinear middle
 * vertices so the stored polygon has one vertex per real corner. */
static int ntc_clean(NVGTClipPoint* out, int cap, const NVGTClipPoint* in, int n)
{
	NVGTClipPoint tmp[NVG_TCLIP_MAX_VERTS * 2 + 8];
	int m = 0, i, pass;

	if (n > (int)(sizeof(tmp) / sizeof(tmp[0])))
		n = (int)(sizeof(tmp) / sizeof(tmp[0]));

	/* Drop consecutive duplicates, including the wrap-around pair. */
	for (i = 0; i < n; ++i) {
		if (m > 0 && ntc_dist2(&tmp[m - 1], &in[i]) <= NTC_DUP_DIST2)
			continue;
		tmp[m++] = in[i];
	}
	while (m > 1 && ntc_dist2(&tmp[0], &tmp[m - 1]) <= NTC_DUP_DIST2)
		--m;
	if (m < 3) {
		for (i = 0; i < m && i < cap; ++i)
			out[i] = tmp[i];
		return m;
	}

	/* Remove collinear points.  A couple of passes settle chains of them. */
	for (pass = 0; pass < 3; ++pass) {
		NVGTClipPoint cleaned[NVG_TCLIP_MAX_VERTS * 2 + 8];
		int cn = 0, changed = 0;
		for (i = 0; i < m; ++i) {
			NVGTClipPoint prev = tmp[(i + m - 1) % m];
			NVGTClipPoint cur = tmp[i];
			NVGTClipPoint next = tmp[(i + 1) % m];
			float ex = cur.x - prev.x, ey = cur.y - prev.y;
			float fx = next.x - cur.x, fy = next.y - cur.y;
			float cr = ntc_cross(ex, ey, fx, fy);
			float len2 = ex * ex + ey * ey;
			if (fabsf(cr) <= NTC_CROSS_EPS * (1.0f + len2)) {
				/* Collinear: drop cur only if it lies between prev/next
				 * (or the edges point the same way). */
				float dot = ex * fx + ey * fy;
				if (dot >= 0.0f) {
					changed = 1;
					continue;
				}
			}
			cleaned[cn++] = cur;
		}
		if (!changed || cn < 3) {
			m = cn;
			for (i = 0; i < m; ++i)
				tmp[i] = cleaned[i];
			break;
		}
		m = cn;
		for (i = 0; i < m; ++i)
			tmp[i] = cleaned[i];
	}

	if (m > cap)
		m = cap;
	for (i = 0; i < m; ++i)
		out[i] = tmp[i];
	return m;
}

/* A point is inside (or on) the half-plane to the left of directed edge a->e
 * of a positively wound convex clip polygon. */
static int ntc_inside_edge(const NVGTClipPoint* a, const NVGTClipPoint* e,
						   const NVGTClipPoint* p)
{
	float dx = e->x - a->x, dy = e->y - a->y;
	float cr = ntc_cross(dx, dy, p->x - a->x, p->y - a->y);
	float len = sqrtf(dx * dx + dy * dy);
	return cr >= -1e-5f * (1.0f + len);
}

/* Intersect segment p->q with the infinite line through clip edge a->e. */
static NVGTClipPoint ntc_edge_intersect(const NVGTClipPoint* p, const NVGTClipPoint* q,
										const NVGTClipPoint* a, const NVGTClipPoint* e)
{
	float rx = q->x - p->x, ry = q->y - p->y;
	float dx = e->x - a->x, dy = e->y - a->y;
	float den = ntc_cross(dx, dy, rx, ry);
	float t = 0.0f;
	NVGTClipPoint r;
	if (fabsf(den) > NTC_SMALL_DEN) {
		float cr = ntc_cross(dx, dy, p->x - a->x, p->y - a->y);
		t = -cr / den;
		if (t < 0.0f) t = 0.0f;
		else if (t > 1.0f) t = 1.0f;
	}
	r.x = p->x + t * rx;
	r.y = p->y + t * ry;
	return r;
}

/* Sutherland-Hodgman clipping of convex subject `subj` by convex clip `clip`
 * (both positively wound).  Returns the number of output vertices. */
static int ntc_sutherland_hodgman(NVGTClipPoint* out, int outcap,
								 const NVGTClipPoint* subj, int nsubj,
								 const NVGTClipPoint* clip, int nclip)
{
	NVGTClipPoint input[NVG_TCLIP_MAX_VERTS * 2 + 8];
	NVGTClipPoint output[NVG_TCLIP_MAX_VERTS * 2 + 8];
	int nin = nsubj, nout = 0, e, i;

	if (nin > (int)(sizeof(input) / sizeof(input[0])))
		nin = (int)(sizeof(input) / sizeof(input[0]));
	memcpy(input, subj, sizeof(NVGTClipPoint) * nin);

	for (e = 0; e < nclip; ++e) {
		const NVGTClipPoint* a = &clip[e];
		const NVGTClipPoint* b = &clip[(e + 1) % nclip];
		int cur_n = nin;
		nout = 0;
		if (cur_n == 0)
			break;
		for (i = 0; i < cur_n; ++i) {
			const NVGTClipPoint* cur = &input[i];
			const NVGTClipPoint* prev = &input[(i + cur_n - 1) % cur_n];
			int curIn = ntc_inside_edge(a, b, cur);
			int prevIn = ntc_inside_edge(a, b, prev);
			if (curIn) {
				if (!prevIn) {
					if (nout < (int)(sizeof(output) / sizeof(output[0])))
						output[nout++] = ntc_edge_intersect(prev, cur, a, b);
				}
				if (nout < (int)(sizeof(output) / sizeof(output[0])))
					output[nout++] = *cur;
			} else if (prevIn) {
				if (nout < (int)(sizeof(output) / sizeof(output[0])))
					output[nout++] = ntc_edge_intersect(prev, cur, a, b);
			}
		}
		nin = nout;
		if (nin > 0)
			memcpy(input, output, sizeof(NVGTClipPoint) * nin);
	}

	if (nout > outcap)
		nout = outcap;
	if (nout > 0)
		memcpy(out, output, sizeof(NVGTClipPoint) * nout);
	return nout;
}

static void ntc_store(NVGTClip* clip, const NVGTClipPoint* raw, int n,
					 float dpr, float edgeAA)
{
	NVGTClipPoint cleaned[NVG_TCLIP_MAX_VERTS];
	int cn, i;
	float area2;

	memset(clip, 0, sizeof(*clip));
	clip->dpr = dpr > 0.0f ? dpr : 1.0f;
	clip->edgeAA = edgeAA > 0.0f ? edgeAA : 1.0f / clip->dpr;

	if (n < 3) {
		clip->empty = 1;
		return;
	}

	cn = ntc_clean(cleaned, NVG_TCLIP_MAX_VERTS, raw, n);
	if (cn < 3) {
		clip->empty = 1;
		return;
	}

	area2 = ntc_area2_points(cleaned, cn);
	if (fabsf(area2) <= NTC_AREA_EPS) {
		clip->empty = 1;
		return;
	}
	if (area2 < 0.0f) {
		ntc_reverse(cleaned, cn);
		area2 = -area2;
	}

	clip->n = cn;
	for (i = 0; i < cn; ++i)
		clip->pts[i] = cleaned[i];

	{
		float minx = cleaned[0].x, maxx = cleaned[0].x;
		float miny = cleaned[0].y, maxy = cleaned[0].y;
		for (i = 1; i < cn; ++i) {
			if (cleaned[i].x < minx) minx = cleaned[i].x;
			if (cleaned[i].x > maxx) maxx = cleaned[i].x;
			if (cleaned[i].y < miny) miny = cleaned[i].y;
			if (cleaned[i].y > maxy) maxy = cleaned[i].y;
		}
		clip->cx = (minx + maxx) * 0.5f;
		clip->cy = (miny + maxy) * 0.5f;
		clip->hw = (maxx - minx) * 0.5f;
		clip->hh = (maxy - miny) * 0.5f;
	}
}

void nvgTClipReset(NVGTClip* clip)
{
	if (clip == NULL)
		return;
	memset(clip, 0, sizeof(*clip));
}

void nvgTClipCopy(NVGTClip* dst, const NVGTClip* src)
{
	if (dst == NULL)
		return;
	if (src == NULL) {
		memset(dst, 0, sizeof(*dst));
		return;
	}
	*dst = *src;
}

void nvgTClipRectQuad(NVGTClipPoint out[4], const float xform[6],
					  float x, float y, float w, float h)
{
	float lx[4] = { x, x + w, x + w, x };
	float ly[4] = { y, y, y + h, y + h };
	int i;
	if (out == NULL || xform == NULL)
		return;
	for (i = 0; i < 4; ++i) {
		out[i].x = lx[i] * xform[0] + ly[i] * xform[2] + xform[4];
		out[i].y = lx[i] * xform[1] + ly[i] * xform[3] + xform[5];
	}
}

void nvgTClipSetRect(NVGTClip* clip, const float xform[6],
					 float x, float y, float w, float h, float dpr)
{
	NVGTClipPoint quad[4];
	float ratio = dpr > 0.0f ? dpr : 1.0f;

	if (clip == NULL)
		return;
	memset(clip, 0, sizeof(*clip));
	clip->dpr = ratio;
	clip->edgeAA = 1.0f / ratio;

	/* Non-positive (or NaN) width/height is a degenerate window. */
	if (!(w > 0.0f) || !(h > 0.0f) || xform == NULL) {
		clip->empty = 1;
		return;
	}

	nvgTClipRectQuad(quad, xform, x, y, w, h);
	ntc_store(clip, quad, 4, ratio, 1.0f / ratio);
}

void nvgTClipIntersectPoly(NVGTClip* out, const NVGTClip* a, const NVGTClip* b)
{
	NVGTClipPoint raw[NVG_TCLIP_MAX_VERTS];
	int n;
	float dpr, aa;

	if (out == NULL)
		return;

	if (a == NULL || b == NULL) {
		nvgTClipReset(out);
		return;
	}
	if (a->empty || b->empty) {
		nvgTClipReset(out);
		out->empty = 1;
		out->dpr = a->dpr > 0.0f ? a->dpr : b->dpr;
		out->edgeAA = out->dpr > 0.0f ? 1.0f / out->dpr : 1.0f;
		return;
	}
	/* Inactive operand: intersection is the other polygon. */
	if (a->n < 3) {
		nvgTClipCopy(out, b);
		return;
	}
	if (b->n < 3) {
		nvgTClipCopy(out, a);
		return;
	}

	dpr = a->dpr > 0.0f ? a->dpr : b->dpr;
	aa = a->edgeAA > 0.0f ? a->edgeAA : b->edgeAA;

	n = ntc_sutherland_hodgman(raw, NVG_TCLIP_MAX_VERTS,
							   a->pts, a->n, b->pts, b->n);
	ntc_store(out, raw, n, dpr, aa);
}

void nvgTClipIntersectRect(NVGTClip* out, const NVGTClip* a,
						   const float xform[6],
						   float x, float y, float w, float h, float dpr)
{
	NVGTClip rectClip;
	NVGTClip intersected;
	float ratio = dpr > 0.0f ? dpr : (a != NULL && a->dpr > 0.0f ? a->dpr : 1.0f);

	if (out == NULL)
		return;

	nvgTClipSetRect(&rectClip, xform, x, y, w, h, ratio);

	if (a == NULL || (a->n < 3 && !a->empty)) {
		nvgTClipCopy(out, &rectClip);
		return;
	}

	nvgTClipIntersectPoly(&intersected, a, &rectClip);
	/* The newest call defines the current frame's device-pixel AA width. */
	intersected.dpr = ratio;
	intersected.edgeAA = 1.0f / ratio;
	*out = intersected;
}

int nvgTClipEdgePlane(const NVGTClip* clip, int i, float plane[4])
{
	const NVGTClipPoint* p;
	const NVGTClipPoint* q;
	float dx, dy, len, nx, ny;

	if (clip == NULL || plane == NULL || i < 0 || i >= clip->n)
		return 0;
	if (clip->empty || clip->n < 3)
		return 0;

	p = &clip->pts[i];
	q = &clip->pts[(i + 1) % clip->n];
	dx = q->x - p->x;
	dy = q->y - p->y;
	len = sqrtf(dx * dx + dy * dy);
	if (len <= NTC_SMALL_DEN)
		return 0;

	/* Positive winding keeps the interior on the left of each edge, so the
	 * outward unit normal is (dy, -dx)/len. */
	nx = dy / len;
	ny = -dx / len;
	plane[0] = nx;
	plane[1] = ny;
	plane[2] = -(nx * p->x + ny * p->y);
	plane[3] = 0.0f;
	return 1;
}

float nvgTClipCoverage(const NVGTClip* clip, float x, float y)
{
	int i;
	float aa, cov = 1.0f;

	if (clip == NULL)
		return 1.0f;
	if (clip->empty)
		return 0.0f;
	if (clip->n < 3)
		return 1.0f;

	aa = clip->edgeAA > 1e-6f ? clip->edgeAA : 1.0f;

	for (i = 0; i < clip->n; ++i) {
		float plane[4];
		float sd, ci;
		if (!nvgTClipEdgePlane(clip, i, plane))
			continue;
		sd = plane[0] * x + plane[1] * y + plane[2]; /* >=0 outside */
		ci = 0.5f - sd / aa;
		if (ci < 0.0f) ci = 0.0f;
		else if (ci > 1.0f) ci = 1.0f;
		if (ci < cov)
			cov = ci;
	}
	return cov;
}

float nvgTClipArea2(const NVGTClip* clip)
{
	if (clip == NULL || clip->n < 3)
		return 0.0f;
	return ntc_area2_points(clip->pts, clip->n);
}

int nvgTClipVisible(const NVGTClip* clip)
{
	return clip != NULL && !clip->empty && clip->n >= 3;
}
