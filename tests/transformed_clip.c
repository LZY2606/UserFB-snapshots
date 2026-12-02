/*
 * tests/transformed_clip.c
 *
 * Regression for the explicit precise transformed-convex-scissor mode and
 * the reusable convex clipping implementation in src/nvg_transformed_clip.c.
 *
 * The file only registers task_cases[] / task_case_count for the generic
 * task_review/driver.c runner (which supplies main() and task_check()); all
 * assertions go through TASK_CHECK.  A recording NVG backend implements the
 * same NVGparams callback contract as the real GL backend and snapshots the
 * NVGTClip value attached to every draw, so queued records can be inspected
 * after the frame is flushed.
 *
 * Groups:
 *   normal       - module primitives, call-time transform quads, the rotated
 *                  seam-corner intersection, fill/stroke/text sharing a clip
 *   boundary     - mirrored negative scale, degenerate/empty clips, disjoint
 *                  windows and recovery, DPR-dependent device-pixel AA
 *   compatibility- legacy NVGscissor callback contract, save/restore queue
 *                  lifetime with the deferred two-strokes/restore/one-stroke
 *                  sequence
 */

#include "task_review/check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nanovg.h"
#include "nvg_transformed_clip.h"
#include "clip_font_data.h"

/* ------------------------------------------------------------------ */
/* Recording backend                                                    */
/* ------------------------------------------------------------------ */

enum {
	REC_FILL = 1,
	REC_STROKE = 2,
	REC_TRIANGLES = 3
};

typedef struct RecEntry {
	int kind;
	NVGTClip clip;			/* owned value snapshot of scissor->tclip */
	float fringe;
	float strokeWidth;
	int npaths;
	int nfill0;
	int nstroke0;
	int nverts;
	float bounds[4];		/* triangle vertex bounds */
	float sxform[6];		/* legacy NVGscissor.xform snapshot */
	float sext[2];			/* legacy NVGscissor.extent snapshot */
} RecEntry;

typedef struct Rec {
	NVGparams params;
	RecEntry* entries;
	int nentries;
	int capentries;
	int flushed;
	int nextTexture;
	int createCalls;
	float view[3];
} Rec;

static RecEntry* rec_push(Rec* r, int kind, const NVGscissor* scissor, float fringe)
{
	RecEntry* e;
	if (r->nentries == r->capentries) {
		int nc = r->capentries ? r->capentries * 2 : 16;
		RecEntry* ne = (RecEntry*)realloc(r->entries, (size_t)nc * sizeof(RecEntry));
		if (ne == NULL) return NULL;
		r->entries = ne;
		r->capentries = nc;
	}
	e = &r->entries[r->nentries++];
	memset(e, 0, sizeof(*e));
	e->kind = kind;
	e->fringe = fringe;
	if (scissor != NULL) {
		e->clip = scissor->tclip;	/* value copy: the record owns its clip */
		memcpy(e->sxform, scissor->xform, sizeof(e->sxform));
		memcpy(e->sext, scissor->extent, sizeof(e->sext));
	}
	return e;
}

static int rec_create(void* userPtr)
{
	Rec* r = (Rec*)userPtr;
	++r->createCalls;
	return 1;
}

static int rec_create_texture(void* userPtr, int type, int w, int h, int flags,
							  const unsigned char* data)
{
	Rec* r = (Rec*)userPtr;
	(void)type; (void)w; (void)h; (void)flags; (void)data;
	return ++r->nextTexture;
}

static int rec_delete_texture(void* userPtr, int image)
{
	(void)userPtr; (void)image;
	return 1;
}

static int rec_update_texture(void* userPtr, int image, int x, int y, int w, int h,
							  const unsigned char* data)
{
	(void)userPtr; (void)image; (void)x; (void)y; (void)w; (void)h; (void)data;
	return 1;
}

static int rec_texture_size(void* userPtr, int image, int* w, int* h)
{
	(void)userPtr; (void)image;
	if (w != NULL) *w = 512;
	if (h != NULL) *h = 512;
	return 1;
}

static void rec_delete(void* userPtr)
{
	(void)userPtr;
}

static void rec_viewport(void* userPtr, float width, float height, float dpr)
{
	Rec* r = (Rec*)userPtr;
	r->view[0] = width;
	r->view[1] = height;
	r->view[2] = dpr;
}

static void rec_cancel(void* userPtr)
{
	Rec* r = (Rec*)userPtr;
	r->nentries = 0;
	r->flushed = 0;
}

static void rec_flush(void* userPtr)
{
	((Rec*)userPtr)->flushed = 1;	/* deferred commit point */
}

static void rec_fill(void* userPtr, NVGpaint* paint, NVGcompositeOperationState op,
					 NVGscissor* scissor, float fringe, const float* bounds,
					 const NVGpath* paths, int npaths)
{
	Rec* r = (Rec*)userPtr;
	RecEntry* e = rec_push(r, REC_FILL, scissor, fringe);
	(void)paint; (void)op;
	if (e == NULL) return;
	e->npaths = npaths;
	if (bounds != NULL) memcpy(e->bounds, bounds, sizeof(e->bounds));
	if (npaths > 0 && paths != NULL) e->nfill0 = paths[0].nfill;
}

static void rec_stroke(void* userPtr, NVGpaint* paint, NVGcompositeOperationState op,
					   NVGscissor* scissor, float fringe, float strokeWidth,
					   const NVGpath* paths, int npaths)
{
	Rec* r = (Rec*)userPtr;
	RecEntry* e = rec_push(r, REC_STROKE, scissor, fringe);
	(void)paint; (void)op;
	if (e == NULL) return;
	e->strokeWidth = strokeWidth;
	e->npaths = npaths;
	if (npaths > 0 && paths != NULL) {
		e->nfill0 = paths[0].nfill;
		e->nstroke0 = paths[0].nstroke;
	}
}

static void rec_triangles(void* userPtr, NVGpaint* paint, NVGcompositeOperationState op,
						  NVGscissor* scissor, const NVGvertex* verts, int nverts,
						  float fringe)
{
	Rec* r = (Rec*)userPtr;
	RecEntry* e = rec_push(r, REC_TRIANGLES, scissor, fringe);
	int i;
	(void)paint; (void)op;
	if (e == NULL) return;
	e->nverts = nverts;
	if (nverts > 0 && verts != NULL) {
		float minx = verts[0].x, maxx = verts[0].x;
		float miny = verts[0].y, maxy = verts[0].y;
		for (i = 1; i < nverts; ++i) {
			if (verts[i].x < minx) minx = verts[i].x;
			if (verts[i].x > maxx) maxx = verts[i].x;
			if (verts[i].y < miny) miny = verts[i].y;
			if (verts[i].y > maxy) maxy = verts[i].y;
		}
		e->bounds[0] = minx; e->bounds[1] = miny;
		e->bounds[2] = maxx; e->bounds[3] = maxy;
	}
}

static NVGcontext* rec_open(Rec* r, int precise)
{
	NVGcontext* vg;
	memset(r, 0, sizeof(*r));
	r->params.userPtr = r;
	r->params.edgeAntiAlias = 1;
	r->params.renderCreate = rec_create;
	r->params.renderCreateTexture = rec_create_texture;
	r->params.renderDeleteTexture = rec_delete_texture;
	r->params.renderUpdateTexture = rec_update_texture;
	r->params.renderGetTextureSize = rec_texture_size;
	r->params.renderViewport = rec_viewport;
	r->params.renderCancel = rec_cancel;
	r->params.renderFlush = rec_flush;
	r->params.renderFill = rec_fill;
	r->params.renderStroke = rec_stroke;
	r->params.renderTriangles = rec_triangles;
	r->params.renderDelete = rec_delete;
	vg = nvgCreateInternal(&r->params);
	if (vg != NULL && precise)
		nvgSetTransformedClipEnabled(vg, 1);
	return vg;
}

static void rec_close(Rec* r, NVGcontext* vg)
{
	nvgDeleteInternal(vg);
	free(r->entries);
	r->entries = NULL;
	r->nentries = r->capentries = 0;
}

static RecEntry* rec_find(Rec* r, int kind, int which)
{
	int i, seen = 0;
	for (i = 0; i < r->nentries; ++i) {
		if (r->entries[i].kind == kind) {
			if (seen == which) return &r->entries[i];
			++seen;
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Geometry helpers                                                     */
/* ------------------------------------------------------------------ */

static int fnear(float a, float b, float eps)
{
	return fabsf(a - b) <= eps;
}

/* Transform the four call-order corners of a rect with a nanovg xform. */
static void rect_quad(const float xform[6], float x, float y, float w, float h,
					 float q[4][2])
{
	float lx[4] = { x, x + w, x + w, x };
	float ly[4] = { y, y, y + h, y + h };
	int i;
	for (i = 0; i < 4; ++i)
		nvgTransformPoint(&q[i][0], &q[i][1], xform, lx[i], ly[i]);
}

/* Independent convex-quad membership for call-order quads (consistent
 * winding); used to cross-check the module's intersection on a grid. */
static int quad_contains(const float q[4][2], float x, float y)
{
	int pos = 0, neg = 0, i;
	for (i = 0; i < 4; ++i) {
		int j = (i + 1) & 3;
		float cr = (q[j][0] - q[i][0]) * (y - q[i][1])
				 - (q[j][1] - q[i][1]) * (x - q[i][0]);
		if (cr > 1e-5f) ++pos;
		else if (cr < -1e-5f) ++neg;
	}
	return pos == 0 || neg == 0;
}

/* Every clip vertex must coincide with one of the expected quad corners and
 * vice versa (order/winding independent). */
static int clip_matches_quad_set(const NVGTClip* c, const float q[4][2], float eps)
{
	int i, j, matched[NVG_TCLIP_MAX_VERTS];
	if (c->n != 4) return 0;
	memset(matched, 0, sizeof(matched));
	for (i = 0; i < 4; ++i) {
		int found = 0;
		for (j = 0; j < c->n; ++j) {
			if (!matched[j] && fnear(c->pts[j].x, q[i][0], eps)
							&& fnear(c->pts[j].y, q[i][1], eps)) {
				matched[j] = 1;
				found = 1;
				break;
			}
		}
		if (!found) return 0;
	}
	return 1;
}

static int clip_has_point(const NVGTClip* c, float x, float y, float eps)
{
	int i;
	for (i = 0; i < c->n; ++i)
		if (fnear(c->pts[i].x, x, eps) && fnear(c->pts[i].y, y, eps))
			return 1;
	return 0;
}

static unsigned clip_fingerprint(const NVGTClip* c)
{
	unsigned h = 2166136261u;
	const unsigned char* p = (const unsigned char*)c;
	size_t i;
	for (i = 0; i < sizeof(*c); ++i) {
		h ^= p[i];
		h *= 16777619u;
	}
	return h;
}

/* Reconstruct the frame-space quad encoded by a legacy NVGscissor snapshot
 * after nvgIntersectScissor(): xform linear part is the current transform and
 * its translation is the transformed merged-rect centre; extent holds the
 * merged rect half extents in current user space. */
static void legacy_quad(const RecEntry* e, float q[4][2])
{
	float hx = e->sext[0], hy = e->sext[1];
	float cx = e->sxform[4], cy = e->sxform[5];
	float c0x = e->sxform[0], c0y = e->sxform[1]; /* X*(1,0) */
	float c1x = e->sxform[2], c1y = e->sxform[3]; /* X*(0,1) */
	q[0][0] = cx - hx * c0x - hy * c1x; q[0][1] = cy - hx * c0y - hy * c1y;
	q[1][0] = cx + hx * c0x - hy * c1x; q[1][1] = cy + hx * c0y - hy * c1y;
	q[2][0] = cx + hx * c0x + hy * c1x; q[2][1] = cy + hx * c0y + hy * c1y;
	q[3][0] = cx - hx * c0x + hy * c1x; q[3][1] = cy - hx * c0y + hy * c1y;
}

static void draw_big_fill(NVGcontext* vg)
{
	nvgBeginPath(vg);
	nvgRect(vg, -400.0f, -400.0f, 800.0f, 800.0f);
	nvgFillColor(vg, nvgRGB(200, 60, 60));
	nvgFill(vg);
}

/* ------------------------------------------------------------------ */
/* Group: normal                                                        */
/* ------------------------------------------------------------------ */

static int case_normal_module_primitives(void)
{
	NVGTClip c, inter, a, b, mirror;
	float xform[6] = { 1, 0, 0, 1, 0, 0 };
	NVGTClipPoint quad[4];
	int i;

	/* Rect quad with identity transform. */
	nvgTClipRectQuad(quad, xform, 10.0f, 20.0f, 30.0f, 40.0f);
	TASK_CHECK(fnear(quad[0].x, 10, 1e-5f) && fnear(quad[0].y, 20, 1e-5f));
	TASK_CHECK(fnear(quad[1].x, 40, 1e-5f) && fnear(quad[1].y, 20, 1e-5f));
	TASK_CHECK(fnear(quad[2].x, 40, 1e-5f) && fnear(quad[2].y, 60, 1e-5f));
	TASK_CHECK(fnear(quad[3].x, 10, 1e-5f) && fnear(quad[3].y, 60, 1e-5f));

	nvgTClipSetRect(&c, xform, 10.0f, 20.0f, 30.0f, 40.0f, 1.0f);
	TASK_CHECK(c.n == 4 && !c.empty);
	TASK_CHECK(fnear(nvgTClipArea2(&c), 2400.0f, 1e-3f)); /* doubled area */
	TASK_CHECK(fnear(c.edgeAA, 1.0f, 1e-6f) && fnear(c.dpr, 1.0f, 1e-6f));
	TASK_CHECK(fnear(nvgTClipCoverage(&c, 25.0f, 40.0f), 1.0f, 1e-3f));
	TASK_CHECK(fnear(nvgTClipCoverage(&c, 10.0f, 40.0f), 0.5f, 1e-3f));
	TASK_CHECK(nvgTClipCoverage(&c, 5.0f, 40.0f) <= 0.01f);

	/* Intersection of two axis-aligned rectangles is the exact overlap. */
	nvgTClipSetRect(&a, xform, 0.0f, 0.0f, 100.0f, 100.0f, 1.0f);
	nvgTClipSetRect(&b, xform, 50.0f, 50.0f, 100.0f, 100.0f, 1.0f);
	nvgTClipIntersectPoly(&inter, &a, &b);
	TASK_CHECK(inter.n == 4 && !inter.empty);
	TASK_CHECK(fnear(nvgTClipArea2(&inter), 5000.0f, 1e-3f)); /* 50x50 overlap */
	TASK_CHECK(clip_has_point(&inter, 50, 50, 1e-4f));
	TASK_CHECK(clip_has_point(&inter, 100, 100, 1e-4f));
	TASK_CHECK(nvgTClipCoverage(&inter, 40.0f, 75.0f) <= 0.01f);

	/* Negative scale mirrors the quad; winding is normalised, area stays. */
	{
		float sx[6] = { -1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
		nvgTClipSetRect(&mirror, sx, 0.0f, 0.0f, 10.0f, 10.0f, 2.0f);
		TASK_CHECK(mirror.n == 4 && !mirror.empty);
		TASK_CHECK(nvgTClipArea2(&mirror) > 0.0f);
		TASK_CHECK(fnear(nvgTClipArea2(&mirror), 200.0f, 1e-3f));
		TASK_CHECK(clip_has_point(&mirror, 0, 0, 1e-4f));
		TASK_CHECK(clip_has_point(&mirror, -10, 10, 1e-4f));
		TASK_CHECK(fnear(mirror.edgeAA, 0.5f, 1e-6f)); /* DPR 2 -> 1 device px */
		TASK_CHECK(fnear(nvgTClipCoverage(&mirror, -5.0f, 5.0f), 1.0f, 1e-3f));
		TASK_CHECK(nvgTClipCoverage(&mirror, 5.0f, 5.0f) <= 0.01f);
	}

	/* Completely disjoint polygons -> empty. */
	{
		NVGTClip d1, d2, out;
		nvgTClipSetRect(&d1, xform, 0.0f, 0.0f, 10.0f, 10.0f, 1.0f);
		nvgTClipSetRect(&d2, xform, 50.0f, 50.0f, 10.0f, 10.0f, 1.0f);
		nvgTClipIntersectPoly(&out, &d1, &d2);
		TASK_CHECK(out.empty && out.n == 0 && !nvgTClipVisible(&out));
		TASK_CHECK(nvgTClipCoverage(&out, 5.0f, 5.0f) == 0.0f);
	}
	(void)i;
	return 0;
}

static int case_normal_call_transform_quad(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	float xf[6], expected[4][2];
	RecEntry* fill;
	int i;
	TASK_CHECK(vg != NULL);

	nvgBeginFrame(vg, 128.0f, 128.0f, 1.0f);
	nvgTranslate(vg, 30.0f, 40.0f);
	nvgRotate(vg, 0.35f);
	nvgCurrentTransform(vg, xf);
	nvgScissor(vg, 10.0f, 20.0f, 30.0f, 40.0f);

	draw_big_fill(vg);
	nvgEndFrame(vg);

	TASK_CHECK(rec.flushed == 1);
	TASK_CHECK(rec.nentries >= 1);
	TASK_CHECK(fnear(rec.view[0], 128.0f, 1e-6f) && fnear(rec.view[2], 1.0f, 1e-6f));

	fill = rec_find(&rec, REC_FILL, 0);
	TASK_CHECK(fill != NULL);
	TASK_CHECK(fill->clip.n == 4 && !fill->clip.empty);
	TASK_CHECK(fnear(fill->clip.edgeAA, 1.0f, 1e-6f));
	TASK_CHECK(fnear(fill->sext[0], 15.0f, 1e-4f) && fnear(fill->sext[1], 20.0f, 1e-4f));

	rect_quad(xf, 10.0f, 20.0f, 30.0f, 40.0f, expected);
	TASK_CHECK(clip_matches_quad_set(&fill->clip, expected, 1e-3f));
	for (i = 0; i < 4; ++i) {
		TASK_CHECK(isfinite(fill->clip.pts[i].x) && isfinite(fill->clip.pts[i].y));
	}

	rec_close(&rec, vg);
	return 0;
}

/* The user's device-diagram case: a fixed axis-aligned panel window and a
 * 45 degree rotating part window overlap.  The old AABB merge keeps the
 * rotating corner at L=(100,167.88) (it lies inside the legacy merged
 * rectangle) while the exact convex intersection is an octagon whose panel
 * edge cuts that corner; precise mode gives L zero coverage. */
static int case_normal_rotated_seam_exact_intersection(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	float xf[6], qOuter[4][2], qInner[4][2];
	float leakX, leakY;
	RecEntry *stroke, *fill;
	int gx, gy, agreement = 0, mismatches = 0;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 200.0f, 200.0f, 2.0f);

	/* Outer fixed panel window, identity transform at call time. */
	nvgScissor(vg, 40.0f, 40.0f, 120.0f, 120.0f);

	/* Rotating part coordinate frame: pivot (100,100), 45 degrees. */
	nvgTranslate(vg, 100.0f, 100.0f);
	nvgRotate(vg, NVG_PI / 4.0f);
	nvgCurrentTransform(vg, xf);

	/* Inner label/part window: centred 100x100 square in part space. */
	nvgIntersectScissor(vg, -50.0f, -50.0f, 100.0f, 100.0f);

	/* The two strokes/fills whose outline used to leak at the seam. */
	nvgBeginPath(vg);
	nvgRect(vg, -50.0f, -50.0f, 100.0f, 100.0f);
	nvgStrokeWidth(vg, 4.0f);
	nvgStrokeColor(vg, nvgRGB(255, 0, 0));
	nvgStroke(vg);

	nvgBeginPath(vg);
	nvgRect(vg, -50.0f, -50.0f, 100.0f, 100.0f);
	nvgFillColor(vg, nvgRGB(0, 120, 255));
	nvgFill(vg);

	nvgEndFrame(vg);

	TASK_CHECK(rec.flushed == 1);
	stroke = rec_find(&rec, REC_STROKE, 0);
	fill = rec_find(&rec, REC_FILL, 0);
	TASK_CHECK(stroke != NULL && fill != NULL);
	TASK_CHECK(stroke->nstroke0 >= 4);
	TASK_CHECK(fill->nfill0 >= 4);

	rect_quad((const float[]){1,0,0,1,0,0}, 40, 40, 120, 120, qOuter);
	rect_quad(xf, -50, -50, 100, 100, qInner);
	nvgTransformPoint(&leakX, &leakY, xf, 48.0f, 48.0f);
	TASK_CHECK(fnear(leakX, 100.0f, 1e-3f) && fnear(leakY, 167.882f, 0.01f));

	/* Exact intersection is the predicted 8-vertex octagon. */
	TASK_CHECK(stroke->clip.n == 8 && !stroke->clip.empty);
	TASK_CHECK(fnear(nvgTClipArea2(&stroke->clip), 19082.25f, 1.0f));
	TASK_CHECK(clip_has_point(&stroke->clip, 40.0f, 89.289f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 40.0f, 110.711f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 89.289f, 40.0f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 110.711f, 40.0f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 160.0f, 89.289f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 160.0f, 110.711f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 89.289f, 160.0f, 0.02f));
	TASK_CHECK(clip_has_point(&stroke->clip, 110.711f, 160.0f, 0.02f));

	/* The seam corner that used to leak is now fully clipped; the seam edge
	 * itself gets the device-pixel AA mid coverage; the centre stays in. */
	TASK_CHECK(nvgTClipCoverage(&stroke->clip, leakX, leakY) <= 0.01f);
	TASK_CHECK(nvgTClipCoverage(&stroke->clip, 100.0f, 100.0f) >= 0.99f);
	{
		float seam = nvgTClipCoverage(&stroke->clip, 100.0f, 160.0f);
		TASK_CHECK(seam > 0.35f && seam < 0.65f);
	}
	/* Fill and stroke are constrained by the identical region. */
	TASK_CHECK(memcmp(&stroke->clip, &fill->clip, sizeof(NVGTClip)) == 0);

	/* Grid cross-check against an independent "inside both source quads"
	 * membership test.  cov > 0.5 is exactly inside the normalised polygon. */
	for (gx = 44; gx <= 156; gx += 8) {
		for (gy = 44; gy <= 156; gy += 8) {
			int expected = quad_contains(qOuter, (float)gx, (float)gy)
						&& quad_contains(qInner, (float)gx, (float)gy);
			int got = nvgTClipCoverage(&stroke->clip, (float)gx, (float)gy) > 0.5f;
			if (expected == got) ++agreement; else ++mismatches;
		}
	}
	TASK_CHECK(mismatches == 0);
	TASK_CHECK(agreement > 100);

	/* Legacy mode on the identical scene keeps the approximate merged
	 * rectangle, and the same leak point is inside it: this is the leak the
	 * precise mode removes. */
	{
		Rec legacy;
		NVGcontext* vg2 = rec_open(&legacy, 0);
		RecEntry* ls;
		float lq[4][2];
		TASK_CHECK(vg2 != NULL);
		nvgBeginFrame(vg2, 200.0f, 200.0f, 2.0f);
		nvgScissor(vg2, 40.0f, 40.0f, 120.0f, 120.0f);
		nvgTranslate(vg2, 100.0f, 100.0f);
		nvgRotate(vg2, NVG_PI / 4.0f);
		nvgIntersectScissor(vg2, -50.0f, -50.0f, 100.0f, 100.0f);
		nvgBeginPath(vg2);
		nvgRect(vg2, -50.0f, -50.0f, 100.0f, 100.0f);
		nvgStroke(vg2);
		nvgEndFrame(vg2);
		ls = rec_find(&legacy, REC_STROKE, 0);
		TASK_CHECK(ls != NULL);
		TASK_CHECK(ls->clip.n == 0 && !ls->clip.empty); /* legacy data only */
		legacy_quad(ls, lq);
		TASK_CHECK(quad_contains(lq, leakX, leakY));
		rec_close(&legacy, vg2);
	}

	rec_close(&rec, vg);
	return 0;
}

static int case_normal_fill_stroke_text_share_clip(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	float xf[6], expected[4][2];
	RecEntry *fill, *stroke, *tri;
	int font, i, triCount = 0;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 160.0f, 160.0f, 2.0f);

	font = nvgCreateFontMem(vg, "clip", (unsigned char*)clip_font_data,
							(int)clip_font_len, 0);
	TASK_CHECK(font >= 0);
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, 24.0f);
	nvgFillColor(vg, nvgRGB(10, 20, 30));

	nvgTranslate(vg, 80.0f, 80.0f);
	nvgRotate(vg, 0.4f);
	nvgCurrentTransform(vg, xf);
	nvgScissor(vg, -60.0f, -50.0f, 120.0f, 100.0f);

	/* Fill */
	nvgBeginPath(vg);
	nvgRect(vg, -80.0f, -80.0f, 160.0f, 160.0f);
	nvgFill(vg);

	/* Stroke */
	nvgBeginPath(vg);
	nvgMoveTo(vg, -70.0f, 0.0f);
	nvgLineTo(vg, 70.0f, 0.0f);
	nvgStrokeWidth(vg, 3.0f);
	nvgStrokeColor(vg, nvgRGB(255, 255, 255));
	nvgStroke(vg);

	/* Text (real embedded subset font -> renderTriangles path) */
	nvgText(vg, -42.0f, 12.0f, "CLIP", NULL);

	nvgEndFrame(vg);

	TASK_CHECK(rec.flushed == 1);
	fill = rec_find(&rec, REC_FILL, 0);
	stroke = rec_find(&rec, REC_STROKE, 0);
	tri = rec_find(&rec, REC_TRIANGLES, 0);
	TASK_CHECK(fill != NULL && stroke != NULL && tri != NULL);

	rect_quad(xf, -60, -50, 120, 100, expected);
	TASK_CHECK(clip_matches_quad_set(&fill->clip, expected, 1e-3f));
	TASK_CHECK(memcmp(&stroke->clip, &fill->clip, sizeof(NVGTClip)) == 0);
	TASK_CHECK(memcmp(&tri->clip, &fill->clip, sizeof(NVGTClip)) == 0);
	TASK_CHECK(fnear(fill->fringe, 0.5f, 1e-6f)); /* DPR 2 -> one device px */
	TASK_CHECK(fnear(tri->fringe, 0.5f, 1e-6f));

	for (i = 0; i < rec.nentries; ++i) {
		TASK_CHECK(memcmp(&rec.entries[i].clip, &fill->clip, sizeof(NVGTClip)) == 0);
		if (rec.entries[i].kind == REC_TRIANGLES) {
			++triCount;
			TASK_CHECK(rec.entries[i].nverts >= 3);
			TASK_CHECK(isfinite(rec.entries[i].bounds[0]));
		}
	}
	TASK_CHECK(triCount >= 1);
	TASK_CHECK(tri->nverts >= 3);

	rec_close(&rec, vg);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: boundary                                                      */
/* ------------------------------------------------------------------ */

static int case_boundary_mirrored_negative_scale(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	float xf1[6], xf2[6], q1[4][2], q2[4][2];
	RecEntry *e1, *e2;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 128.0f, 128.0f, 1.0f);

	/* Mirror horizontally: x -> -x. */
	nvgScale(vg, -1.0f, 1.0f);
	nvgCurrentTransform(vg, xf1);
	nvgScissor(vg, 0.0f, 0.0f, 40.0f, 30.0f);
	draw_big_fill(vg);

	/* Mirror again on the other axis: composed transform is -1,-1 (180). */
	nvgScale(vg, 1.0f, -1.0f);
	nvgCurrentTransform(vg, xf2);
	nvgIntersectScissor(vg, 0.0f, -10.0f, 40.0f, 30.0f);
	draw_big_fill(vg);

	nvgEndFrame(vg);

	e1 = rec_find(&rec, REC_FILL, 0);
	e2 = rec_find(&rec, REC_FILL, 1);
	TASK_CHECK(e1 != NULL && e2 != NULL);

	/* First window: mirrored quad with positive normalised area. */
	rect_quad(xf1, 0, 0, 40, 30, q1);
	TASK_CHECK(e1->clip.n == 4 && !e1->clip.empty);
	TASK_CHECK(nvgTClipArea2(&e1->clip) > 0.0f);
	TASK_CHECK(clip_matches_quad_set(&e1->clip, q1, 1e-3f));
	TASK_CHECK(nvgTClipCoverage(&e1->clip, -20.0f, 15.0f) >= 0.99f);
	TASK_CHECK(nvgTClipCoverage(&e1->clip, 10.0f, 15.0f) <= 0.01f);

	/* Intersection of the two mirrored windows is the thin strip y in [0,10]
	 * inside x in [-40,0]. */
	rect_quad(xf2, 0, -10, 40, 30, q2);
	TASK_CHECK(e2->clip.n == 4 && !e2->clip.empty);
	TASK_CHECK(clip_has_point(&e2->clip, -40.0f, 0.0f, 1e-3f));
	TASK_CHECK(clip_has_point(&e2->clip, 0.0f, 10.0f, 1e-3f));
	TASK_CHECK(nvgTClipCoverage(&e2->clip, -20.0f, 5.0f) >= 0.99f);
	TASK_CHECK(nvgTClipCoverage(&e2->clip, -20.0f, 20.0f) <= 0.01f); /* outside 2nd */
	TASK_CHECK(nvgTClipCoverage(&e2->clip, -20.0f, -15.0f) <= 0.01f); /* outside 1st */

	rec_close(&rec, vg);
	return 0;
}

static int case_boundary_degenerate_and_empty(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	RecEntry *e0, *e1, *e2, *e3;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 128.0f, 128.0f, 2.0f);

	/* Zero-height window: degenerate -> empty swallows the draw. */
	nvgScissor(vg, 10.0f, 60.0f, 100.0f, 0.0f);
	draw_big_fill(vg);
	nvgBeginPath(vg);
	nvgRect(vg, 0, 0, 128, 128);
	nvgStroke(vg);

	/* Zero-width window as well. */
	nvgScissor(vg, 60.0f, 10.0f, 0.0f, 100.0f);
	draw_big_fill(vg);

	/* Reset removes the clip entirely; drawing is visible again. */
	nvgResetScissor(vg);
	draw_big_fill(vg);

	nvgEndFrame(vg);

	e0 = rec_find(&rec, REC_FILL, 0);
	e1 = rec_find(&rec, REC_STROKE, 0);
	e2 = rec_find(&rec, REC_FILL, 1);
	e3 = rec_find(&rec, REC_FILL, 2);
	TASK_CHECK(e0 != NULL && e1 != NULL && e2 != NULL && e3 != NULL);
	TASK_CHECK(e0->clip.empty && e0->clip.n == 0);
	TASK_CHECK(e1->clip.empty && e1->clip.n == 0);
	TASK_CHECK(e2->clip.empty && e2->clip.n == 0);
	TASK_CHECK(!nvgTClipVisible(&e0->clip));
	TASK_CHECK(nvgTClipCoverage(&e0->clip, 50.0f, 60.0f) == 0.0f);
	TASK_CHECK(nvgTClipCoverage(&e0->clip, 999.0f, 999.0f) == 0.0f);

	/* The callback contract is still invoked for every draw (the backend is
	 * told the region is empty rather than the core silently changing the
	 * call pattern). */
	TASK_CHECK(rec.nentries == 4);
	/* After reset the snapshot is the inactive clip and legacy sentinel. */
	TASK_CHECK(!e3->clip.empty && e3->clip.n == 0);
	TASK_CHECK(e3->sext[0] < 0.0f && e3->sext[1] < 0.0f);

	rec_close(&rec, vg);
	return 0;
}

static int case_boundary_disjoint_and_recovery(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	RecEntry *emptyFill, *resetFill, *freshFill;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 128.0f, 128.0f, 1.0f);

	nvgScissor(vg, 10.0f, 10.0f, 40.0f, 40.0f);		/* window A */
	nvgIntersectScissor(vg, 80.0f, 80.0f, 40.0f, 40.0f);	/* window B: disjoint */
	draw_big_fill(vg);

	TASK_CHECK(rec.nentries == 1);
	emptyFill = rec_find(&rec, REC_FILL, 0);
	TASK_CHECK(emptyFill != NULL && emptyFill->clip.empty);
	/* Points inside either original window are outside the empty result. */
	TASK_CHECK(nvgTClipCoverage(&emptyFill->clip, 30.0f, 30.0f) == 0.0f);
	TASK_CHECK(nvgTClipCoverage(&emptyFill->clip, 100.0f, 100.0f) == 0.0f);

	/* Reset clears the empty state. */
	nvgResetScissor(vg);
	draw_big_fill(vg);
	resetFill = rec_find(&rec, REC_FILL, 1);
	TASK_CHECK(resetFill != NULL && resetFill->clip.n == 0 && !resetFill->clip.empty);

	/* A new scissor after an empty intersection works normally. */
	nvgScissor(vg, 0.0f, 0.0f, 128.0f, 128.0f);
	draw_big_fill(vg);
	freshFill = rec_find(&rec, REC_FILL, 2);
	TASK_CHECK(freshFill != NULL && freshFill->clip.n == 4 && !freshFill->clip.empty);
	TASK_CHECK(nvgTClipCoverage(&freshFill->clip, 64.0f, 64.0f) >= 0.99f);

	nvgEndFrame(vg);
	rec_close(&rec, vg);
	return 0;
}

static int case_boundary_dpr_aa_transition(void)
{
	int dpr;
	for (dpr = 1; dpr <= 3; ++dpr) {
		Rec rec;
		NVGcontext* vg = rec_open(&rec, 1);
		RecEntry* e;
		float aa, covOutQuarter, covOutHalf, covInQuarter;
		float fixedOutside;
		TASK_CHECK(vg != NULL);
		nvgBeginFrame(vg, 160.0f, 160.0f, (float)dpr);
		nvgScissor(vg, 20.0f, 20.0f, 80.0f, 60.0f);
		draw_big_fill(vg);
		nvgEndFrame(vg);

		e = rec_find(&rec, REC_FILL, 0);
		TASK_CHECK(e != NULL);
		TASK_CHECK(e->clip.n == 4 && !e->clip.empty);
		TASK_CHECK(fnear(e->clip.dpr, (float)dpr, 1e-6f));
		TASK_CHECK(fnear(e->clip.edgeAA, 1.0f / (float)dpr, 1e-6f));
		TASK_CHECK(fnear(e->fringe, 1.0f / (float)dpr, 1e-6f));
		TASK_CHECK(clip_has_point(&e->clip, 20, 20, 1e-4f));
		TASK_CHECK(clip_has_point(&e->clip, 100, 80, 1e-4f));

		/* Device-pixel invariant: sampling at fractions of edgeAA gives the
		 * same coverage regardless of DPR (the band is one device pixel). */
		aa = e->clip.edgeAA;
		covOutQuarter = nvgTClipCoverage(&e->clip, 60.0f, 20.0f - 0.25f * aa);
		covOutHalf = nvgTClipCoverage(&e->clip, 60.0f, 20.0f - 0.5f * aa);
		covInQuarter = nvgTClipCoverage(&e->clip, 60.0f, 20.0f + 0.25f * aa);
		TASK_CHECK(fnear(covOutQuarter, 0.25f, 0.02f));
		TASK_CHECK(covOutHalf <= 0.01f);
		TASK_CHECK(fnear(covInQuarter, 0.75f, 0.02f));

		/* Fixed window-space offset (0.25 units outside the top edge) maps to
		 * a different device-pixel distance as DPR changes. */
		fixedOutside = nvgTClipCoverage(&e->clip, 60.0f, 19.75f);
		if (dpr == 1) TASK_CHECK(fnear(fixedOutside, 0.25f, 0.02f));
		if (dpr == 2) TASK_CHECK(fixedOutside <= 0.01f);
		if (dpr == 3) TASK_CHECK(fixedOutside <= 0.01f);

		rec_close(&rec, vg);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: compatibility                                                 */
/* ------------------------------------------------------------------ */

static int case_compatibility_legacy_callback_contract(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 0); /* precise mode explicitly off */
	RecEntry* fill1, *fill2;

	TASK_CHECK(vg != NULL);
	TASK_CHECK(nvgTransformedClipEnabled(vg) == 0);
	nvgSetTransformedClipEnabled(vg, 1);
	TASK_CHECK(nvgTransformedClipEnabled(vg) == 1);
	nvgSetTransformedClipEnabled(vg, 0);
	TASK_CHECK(nvgTransformedClipEnabled(vg) == 0);

	/* Exact sequence/values asserted by task_baseline/baseline.c. */
	nvgBeginFrame(vg, 64.0f, 64.0f, 2.0f);
	nvgScissor(vg, 0.0f, 0.0f, 10.0f, 10.0f);
	nvgIntersectScissor(vg, 2.0f, 3.0f, 6.0f, 4.0f);
	nvgBeginPath(vg);
	nvgRect(vg, 0.0f, 0.0f, 11.0f, 11.0f);
	nvgFill(vg);

	/* Reset keeps the historical sentinel encoding. */
	nvgResetScissor(vg);
	nvgBeginPath(vg);
	nvgRect(vg, 0.0f, 0.0f, 11.0f, 11.0f);
	nvgFill(vg);

	nvgEndFrame(vg);

	TASK_CHECK(rec.nentries == 2);
	fill1 = rec_find(&rec, REC_FILL, 0);
	fill2 = rec_find(&rec, REC_FILL, 1);
	TASK_CHECK(fill1 != NULL && fill2 != NULL);

	TASK_CHECK(fnear(fill1->sext[0], 3.0f, 0.001f));
	TASK_CHECK(fnear(fill1->sext[1], 2.0f, 0.001f));
	TASK_CHECK(fnear(fill1->sxform[4], 5.0f, 0.001f));
	TASK_CHECK(fnear(fill1->sxform[5], 5.0f, 0.001f));
	TASK_CHECK(fnear(fill1->fringe, 0.5f, 0.001f));
	TASK_CHECK(fill1->npaths == 1 && fill1->nfill0 >= 4);
	/* Legacy mode never populates the precise polygon. */
	TASK_CHECK(fill1->clip.n == 0 && !fill1->clip.empty);
	TASK_CHECK(fill2->sext[0] < 0.0f && fill2->sext[1] < 0.0f);
	TASK_CHECK(fill2->clip.n == 0);

	rec_close(&rec, vg);
	return 0;
}

/* save -> two strokes (queued with the inner intersection clip) -> restore ->
 * one stroke (queued with the restored outer clip); then a later clip change
 * and a fourth stroke must not mutate the already queued snapshots.  The
 * recorder commits its queue in renderFlush (nvgEndFrame), mirroring the GL
 * backend's per-call uniform/call records. */
static int case_compatibility_save_restore_queue_lifetime(void)
{
	Rec rec;
	NVGcontext* vg = rec_open(&rec, 1);
	RecEntry *s0, *s1, *s2, *s3;
	NVGTClip snap0, snap1, snap2;
	unsigned fp0, fp1, fp2;

	TASK_CHECK(vg != NULL);
	nvgBeginFrame(vg, 200.0f, 200.0f, 2.0f);

	/* Outer fixed panel clip on the base state. */
	nvgScissor(vg, 40.0f, 40.0f, 120.0f, 120.0f);

	nvgSave(vg);
	{
		/* Rotating part window intersected inside the saved state. */
		nvgTranslate(vg, 100.0f, 100.0f);
		nvgRotate(vg, NVG_PI / 4.0f);
		nvgIntersectScissor(vg, -50.0f, -50.0f, 100.0f, 100.0f);

		/* First queued stroke inside the save. */
		nvgBeginPath(vg);
		nvgRect(vg, -50.0f, -50.0f, 100.0f, 100.0f);
		nvgStrokeWidth(vg, 3.0f);
		nvgStrokeColor(vg, nvgRGB(255, 0, 0));
		nvgStroke(vg);

		/* Second queued stroke inside the save. */
		nvgBeginPath(vg);
		nvgMoveTo(vg, -60.0f, 0.0f);
		nvgLineTo(vg, 60.0f, 0.0f);
		nvgStrokeWidth(vg, 2.0f);
		nvgStrokeColor(vg, nvgRGB(0, 255, 0));
		nvgStroke(vg);
	}
	nvgRestore(vg);

	/* Third stroke after restore: the base state's outer panel clip is back. */
	nvgBeginPath(vg);
	nvgRect(vg, 40.0f, 40.0f, 120.0f, 120.0f);
	nvgStrokeWidth(vg, 2.0f);
	nvgStrokeColor(vg, nvgRGB(0, 0, 255));
	nvgStroke(vg);

	/* Snapshot the queued clip data by value, then mutate the live state. */
	s0 = rec_find(&rec, REC_STROKE, 0);
	s1 = rec_find(&rec, REC_STROKE, 1);
	s2 = rec_find(&rec, REC_STROKE, 2);
	TASK_CHECK(s0 != NULL && s1 != NULL && s2 != NULL);
	snap0 = s0->clip;
	snap1 = s1->clip;
	snap2 = s2->clip;
	fp0 = clip_fingerprint(&snap0);
	fp1 = clip_fingerprint(&snap1);
	fp2 = clip_fingerprint(&snap2);

	/* A new clip replaces the current (restored base) region and another draw
	 * is queued; this must not touch earlier records' owned clip data. */
	nvgScissor(vg, 0.0f, 0.0f, 10.0f, 10.0f);
	nvgBeginPath(vg);
	nvgRect(vg, 0.0f, 0.0f, 10.0f, 10.0f);
	nvgStroke(vg);

	nvgEndFrame(vg); /* deferred commit / flush */

	TASK_CHECK(rec.flushed == 1);
	TASK_CHECK(rec.nentries == 4);
	TASK_CHECK(rec.entries[0].kind == REC_STROKE);
	TASK_CHECK(rec.entries[1].kind == REC_STROKE);
	TASK_CHECK(rec.entries[2].kind == REC_STROKE);
	TASK_CHECK(rec.entries[3].kind == REC_STROKE);

	s0 = rec_find(&rec, REC_STROKE, 0);
	s1 = rec_find(&rec, REC_STROKE, 1);
	s2 = rec_find(&rec, REC_STROKE, 2);
	s3 = rec_find(&rec, REC_STROKE, 3);
	TASK_CHECK(s0 != NULL && s1 != NULL && s2 != NULL && s3 != NULL);

	/* The two strokes queued inside save own the same octagonal intersection
	 * (DPR 2 AA width 0.5); the leak corner is gone, centre survives. */
	TASK_CHECK(s0->clip.n == 8 && !s0->clip.empty);
	TASK_CHECK(s1->clip.n == 8 && !s1->clip.empty);
	TASK_CHECK(memcmp(&s0->clip, &s1->clip, sizeof(NVGTClip)) == 0);
	TASK_CHECK(nvgTClipCoverage(&s0->clip, 100.0f, 167.882f) <= 0.01f);
	TASK_CHECK(nvgTClipCoverage(&s0->clip, 100.0f, 100.0f) >= 0.99f);
	TASK_CHECK(fnear(s0->clip.edgeAA, 0.5f, 1e-6f));

	/* The post-restore stroke owns the restored outer panel quad. */
	TASK_CHECK(s2->clip.n == 4 && !s2->clip.empty);
	TASK_CHECK(clip_has_point(&s2->clip, 40, 40, 1e-4f));
	TASK_CHECK(clip_has_point(&s2->clip, 160, 160, 1e-4f));
	TASK_CHECK(nvgTClipCoverage(&s2->clip, 100.0f, 100.0f) >= 0.99f);
	TASK_CHECK(nvgTClipCoverage(&s2->clip, 30.0f, 100.0f) <= 0.01f);

	/* The fourth (post-mutation) record owns the new tiny clip. */
	TASK_CHECK(s3->clip.n == 4);
	TASK_CHECK(clip_has_point(&s3->clip, 0, 0, 1e-4f));
	TASK_CHECK(clip_has_point(&s3->clip, 10, 10, 1e-4f));

	/* Earlier queued clip data kept its own lifetime: byte-identical to the
	 * snapshots taken before the later clip change and flush. */
	TASK_CHECK(memcmp(&s0->clip, &snap0, sizeof(NVGTClip)) == 0);
	TASK_CHECK(memcmp(&s1->clip, &snap1, sizeof(NVGTClip)) == 0);
	TASK_CHECK(memcmp(&s2->clip, &snap2, sizeof(NVGTClip)) == 0);
	TASK_CHECK(clip_fingerprint(&s0->clip) == fp0);
	TASK_CHECK(clip_fingerprint(&s1->clip) == fp1);
	TASK_CHECK(clip_fingerprint(&s2->clip) == fp2);

	rec_close(&rec, vg);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry for task_review/driver.c                               */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "normal", "module_rect_quad_polygon_intersection", case_normal_module_primitives },
	{ "normal", "call_time_transform_quad_reaches_backend", case_normal_call_transform_quad },
	{ "normal", "rotated_seam_corner_exact_intersection", case_normal_rotated_seam_exact_intersection },
	{ "normal", "fill_stroke_text_share_same_clip", case_normal_fill_stroke_text_share_clip },
	{ "boundary", "mirrored_negative_scale_windows", case_boundary_mirrored_negative_scale },
	{ "boundary", "degenerate_thin_clips_swallow_draw", case_boundary_degenerate_and_empty },
	{ "boundary", "disjoint_windows_and_reset_recovery", case_boundary_disjoint_and_recovery },
	{ "boundary", "dpr_change_device_pixel_aa", case_boundary_dpr_aa_transition },
	{ "compatibility", "legacy_scissor_callback_contract", case_compatibility_legacy_callback_contract },
	{ "compatibility", "save_restore_queued_clip_lifetime", case_compatibility_save_restore_queue_lifetime },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
