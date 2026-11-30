//
// Regression tests for precise convex (transformed) scissor clipping.
//
// The cases drive the public NanoVG API through a recording backend that
// snapshots every fill/stroke/triangle call and deep copies the clip mesh
// handed to renderClipMesh. The clip module internals are used for the
// coverage mesh and for the same draw gate that the text path
// (nvg__renderText) runs through, since no font is available here.
//
// Groups:
//   normal        - rotated window intersections, shared fill/stroke/text
//                   clip, deferred save/restore submission, AA cover mesh
//   boundary      - empty/disjoint regions, degenerate rectangles,
//                   negative (mirroring) scale, DPR changes
//   compatibility - legacy rectangle scissor behavior, mode round trip and
//                   backends without a clip callback
//
#include <math.h>
#include <string.h>

#include "nanovg.h"
#include "nvg_transformed_clip.h"
#include "task_review/check.h"

enum {
	EV_FILL = 0,
	EV_STROKE,
	EV_TRI,
	EV_CLIP_MESH,
	EV_CLIP_OFF
};

struct test_event {
	int kind;
	float fringe;
	float scExtent0, scExtent1, scXform4, scXform5;
	NVGconvexClip clip;
};
typedef struct test_event test_event;

#define TEST_MAX_EVENTS 256
static test_event g_events[TEST_MAX_EVENTS];
static int g_nev;
static float g_dpr;

static void ev_reset(void)
{
	g_nev = 0;
	memset(g_events, 0, sizeof(g_events));
}

static struct test_event* ev_push(int kind)
{
	struct test_event* e;
	if (g_nev >= TEST_MAX_EVENTS)
		return NULL;
	e = &g_events[g_nev++];
	memset(e, 0, sizeof(*e));
	e->kind = kind;
	return e;
}

static int ev_count(int kind)
{
	int i, n = 0;
	for (i = 0; i < g_nev; i++)
		if (g_events[i].kind == kind)
			n++;
	return n;
}

// Most recent clip mesh event, or NULL when none was emitted.
static const struct test_event* ev_last_clip(void)
{
	int i;
	for (i = g_nev - 1; i >= 0; i--)
		if (g_events[i].kind == EV_CLIP_MESH)
			return &g_events[i];
	return NULL;
}

static int created(void *arg) { (void)arg; return 1; }
static int texture(void *arg, int t, int w, int h, int f, const unsigned char *data)
{ (void)arg;(void)t;(void)w;(void)h;(void)f;(void)data; return 1; }
static int drop_tex(void *arg, int id) { (void)arg;(void)id; return 1; }
static void destroy_be(void *arg) { (void)arg; }
static void viewport_be(void *arg, float w, float h, float r)
{ (void)arg;(void)w;(void)h; g_dpr = r; }
static void cancel_be(void *arg) { (void)arg; }
static void flush_be(void *arg) { (void)arg; }

static void record_scissor(const NVGscissor* sc)
{
	g_events[g_nev - 1].scExtent0 = sc->extent[0];
	g_events[g_nev - 1].scExtent1 = sc->extent[1];
	g_events[g_nev - 1].scXform4 = sc->xform[4];
	g_events[g_nev - 1].scXform5 = sc->xform[5];
}

static void fill_be(void *arg, NVGpaint* paint, NVGcompositeOperationState op, NVGscissor *sc,
					float fringe, const float *bounds, const NVGpath *paths, int count)
{
	struct test_event* e;
	(void)arg;(void)paint;(void)op;(void)fringe;(void)bounds;(void)paths;(void)count;
	e = ev_push(EV_FILL);
	if (e != NULL) record_scissor(sc);
}

static void stroke_be(void *arg, NVGpaint* paint, NVGcompositeOperationState op, NVGscissor *sc,
					  float fringe, float strokeWidth, const NVGpath *paths, int count)
{
	struct test_event* e;
	(void)arg;(void)paint;(void)op;(void)fringe;(void)strokeWidth;(void)paths;(void)count;
	e = ev_push(EV_STROKE);
	if (e != NULL) record_scissor(sc);
}

static void tri_be(void *arg, NVGpaint* paint, NVGcompositeOperationState op, NVGscissor *sc,
				   const NVGvertex *verts, int nverts, float fringe)
{
	(void)arg;(void)paint;(void)op;(void)sc;(void)verts;(void)nverts;(void)fringe;
	ev_push(EV_TRI);
}

// The backend copies the clip immediately: the core may mutate or free its
// own polygon afterwards without affecting what was queued.
static void clip_mesh_be(void *arg, const NVGconvexClip* clip, float fringe)
{
	struct test_event* e;
	(void)arg;
	if (clip == NULL) {
		e = ev_push(EV_CLIP_OFF);
		if (e != NULL) e->fringe = fringe;
		return;
	}
	e = ev_push(EV_CLIP_MESH);
	if (e == NULL) return;
	e->fringe = fringe;
	memcpy(&e->clip, clip, sizeof(*clip));
}

static NVGcontext* make_ctx(int with_clip_callback)
{
	NVGparams args;
	memset(&args, 0, sizeof(args));
	args.userPtr = NULL;
	args.renderCreate = created;
	args.renderCreateTexture = texture;
	args.renderDeleteTexture = drop_tex;
	args.renderDelete = destroy_be;
	args.renderViewport = viewport_be;
	args.renderCancel = cancel_be;
	args.renderFlush = flush_be;
	args.renderFill = fill_be;
	args.renderStroke = stroke_be;
	args.renderTriangles = tri_be;
	if (with_clip_callback)
		args.renderClipMesh = clip_mesh_be;
	return nvgCreateInternal(&args);
}

static void draw_fill(NVGcontext* vg)
{
	nvgBeginPath(vg);
	nvgRect(vg, 0, 0, 10, 10);
	nvgFillColor(vg, nvgRGB(0, 0, 0));
	nvgFill(vg);
}

static void draw_stroke(NVGcontext* vg)
{
	nvgBeginPath(vg);
	nvgRect(vg, 0, 0, 10, 10);
	nvgStrokeColor(vg, nvgRGB(0, 0, 0));
	nvgStroke(vg);
}

static float poly_signed_area(const NVGconvexClip* c)
{
	float area = 0.0f;
	int i;
	for (i = 0; i < c->nverts; i++) {
		const float* a = &c->verts[(i % c->nverts) * 2];
		const float* b = &c->verts[((i + 1) % c->nverts) * 2];
		area += a[0] * b[1] - b[0] * a[1];
	}
	return area * 0.5f;
}

// CCW convex polygon half plane test.
static int poly_contains(const NVGconvexClip* c, float x, float y, float eps)
{
	int i;
	if (c->nverts < 3)
		return 0;
	for (i = 0; i < c->nverts; i++) {
		float ax = c->verts[i * 2], ay = c->verts[i * 2 + 1];
		float bx = c->verts[((i + 1) % c->nverts) * 2];
		float by = c->verts[((i + 1) % c->nverts) * 2 + 1];
		float cross = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
		if (cross < -eps)
			return 0;
	}
	return 1;
}

static float poly_centroid_x(const NVGconvexClip* c)
{
	float s = 0.0f;
	int i;
	for (i = 0; i < c->nverts; i++)
		s += c->verts[i * 2];
	return c->nverts ? s / (float)c->nverts : 0.0f;
}

static float poly_centroid_y(const NVGconvexClip* c)
{
	float s = 0.0f;
	int i;
	for (i = 0; i < c->nverts; i++)
		s += c->verts[i * 2 + 1];
	return c->nverts ? s / (float)c->nverts : 0.0f;
}

// normal ------------------------------------------------------------------

// Two rotated windows: a 45 degree scissor diamond intersected with an
// axis aligned window must yield the exact convex octagon, including the
// seam corner at (6,2) which the legacy AABB approximation would expose.
static int normal_rotated_seam_intersection(void)
{
	NVGcontext* vg = make_ctx(1);
	const float c = 7.0710678f; // 10 * cos(45)
	const NVGconvexClip* clip;
	int i;
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	TASK_CHECK(nvgIsTransformedClipEnabled(vg));
	nvgRotate(vg, nvgDegToRad(45.0f));
	nvgScissor(vg, 0, 0, 10, 10);
	nvgResetTransform(vg);
	nvgIntersectScissor(vg, -6, 2, 12, 10);
	TASK_CHECK(!nvgTransformedClipIsEmpty(vg));

	draw_fill(vg);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 1);
	TASK_CHECK(ev_count(EV_FILL) == 1);
	clip = &g_events[0].clip;
	TASK_CHECK(clip->nverts == 8);
	TASK_CHECK(poly_signed_area(clip) > 0.0f); // counter clockwise

	for (i = 0; i < clip->nverts; i++) {
		float x = clip->verts[i * 2], y = clip->verts[i * 2 + 1];
		// Every vertex lies in the axis aligned window ...
		TASK_CHECK(x >= -6.0f - 1e-3f && x <= 6.0f + 1e-3f);
		TASK_CHECK(y >= 2.0f - 1e-3f && y <= 12.0f + 1e-3f);
		// ... and inside the diamond |x| + |y - c| <= c.
		TASK_CHECK(fabsf(x) + fabsf(y - c) <= c + 1e-3f);
	}
	// Exact intersection clips the seam corner the AABB approximation
	// would have let through.
	TASK_CHECK(!poly_contains(clip, 6.0f, 2.0f, 1e-4f));
	TASK_CHECK(poly_contains(clip, 0.0f, 7.0f, 1e-4f));

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// Three nested windows at different rotations: the result must be the
// exact convex intersection of all three, contained in every window.
static int normal_three_layer_intersection(void)
{
	NVGcontext* vg = make_ctx(1);
	const NVGconvexClip* clip;
	float xforms[3][6];
	float rects[3][4];
	int layer, i;
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);

	nvgScissor(vg, 0, 0, 20, 20);
	nvgCurrentTransform(vg, xforms[0]);
	rects[0][0] = 0; rects[0][1] = 0; rects[0][2] = 20; rects[0][3] = 20;

	nvgRotate(vg, nvgDegToRad(30.0f));
	nvgIntersectScissor(vg, -15, -15, 30, 30);
	nvgCurrentTransform(vg, xforms[1]);
	rects[1][0] = -15; rects[1][1] = -15; rects[1][2] = 30; rects[1][3] = 30;

	nvgResetTransform(vg);
	nvgRotate(vg, nvgDegToRad(-20.0f));
	nvgIntersectScissor(vg, -15, -15, 30, 30);
	nvgCurrentTransform(vg, xforms[2]);
	rects[2][0] = -15; rects[2][1] = -15; rects[2][2] = 30; rects[2][3] = 30;

	TASK_CHECK(!nvgTransformedClipIsEmpty(vg));
	draw_fill(vg);
	clip = &ev_last_clip()->clip;
	TASK_CHECK(clip->nverts >= 3 && clip->nverts <= NVG_CLIP_MAX_VERTS);
	TASK_CHECK(poly_signed_area(clip) > 0.0f);
	TASK_CHECK(poly_signed_area(clip) < 400.0f); // strictly smaller than layer 0
	// The centroid survives all three windows and stays near the square.
	TASK_CHECK(poly_contains(clip, 10.0f, 10.0f, 1e-3f));

	// Every resulting vertex lies inside every one of the three windows.
	for (i = 0; i < clip->nverts; i++) {
		float x = clip->verts[i * 2], y = clip->verts[i * 2 + 1];
		for (layer = 0; layer < 3; layer++) {
			float inv[6], lx, ly;
			TASK_CHECK(nvgTransformInverse(inv, xforms[layer]));
			nvgTransformPoint(&lx, &ly, inv, x, y);
			TASK_CHECK(lx >= rects[layer][0] - 1e-3f && lx <= rects[layer][0] + rects[layer][2] + 1e-3f);
			TASK_CHECK(ly >= rects[layer][1] - 1e-3f && ly <= rects[layer][1] + rects[layer][3] + 1e-3f);
		}
	}

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// Fill, stroke and text share one clip region. The clip is submitted once,
// lazily, before the first draw; the text path runs the identical gate.
static int normal_fill_stroke_text_same_clip(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	nvgRotate(vg, nvgDegToRad(30.0f));
	nvgScissor(vg, 0, 0, 20, 8);

	draw_fill(vg);
	draw_stroke(vg);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 1);
	TASK_CHECK(ev_count(EV_FILL) == 1);
	TASK_CHECK(ev_count(EV_STROKE) == 1);

	// Repeating the gate does not resubmit unchanged clip data.
	TASK_CHECK(nvg__tclipBeforeDraw(vg) == 1);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 1);

	// The text path (nvg__renderText) is swallowed by an empty clip too.
	nvgResetTransform(vg);
	nvgIntersectScissor(vg, 100, 100, 5, 5);
	TASK_CHECK(nvgTransformedClipIsEmpty(vg));
	TASK_CHECK(nvg__tclipBeforeDraw(vg) == 0);
	TASK_CHECK(g_events[g_nev - 1].kind == EV_CLIP_MESH);
	TASK_CHECK(g_events[g_nev - 1].clip.nverts == 0);

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// save -> two strokes -> restore -> one stroke. Clip data queued inside the
// saved state is emitted once and keeps its own lifetime after restore.
static int normal_deferred_clip_lifetime(void)
{
	NVGconvexClip saved;
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

		nvgBeginFrame(vg, 64, 64, 1.0f);
		nvgEnableTransformedClip(vg);
		nvgScissor(vg, 0, 0, 10, 10);
		nvgSave(vg);
		nvgScissor(vg, 20, 20, 10, 10);

		draw_stroke(vg);
		draw_stroke(vg);
		TASK_CHECK(g_nev == 3);
		TASK_CHECK(g_events[0].kind == EV_CLIP_MESH);
		TASK_CHECK(g_events[1].kind == EV_STROKE);
		TASK_CHECK(g_events[2].kind == EV_STROKE);
		TASK_CHECK(fabsf(poly_centroid_x(&g_events[0].clip) - 25.0f) < 1e-4f);
		TASK_CHECK(fabsf(poly_centroid_y(&g_events[0].clip) - 25.0f) < 1e-4f);
		memcpy(&saved, &g_events[0].clip, sizeof(saved));

		// Restore brings back the outer clip; the next draw resubmits.
		nvgRestore(vg);
		draw_stroke(vg);
		TASK_CHECK(g_nev == 5);
		TASK_CHECK(g_events[3].kind == EV_CLIP_MESH);
		TASK_CHECK(g_events[4].kind == EV_STROKE);
		TASK_CHECK(fabsf(poly_centroid_x(&g_events[3].clip) - 5.0f) < 1e-4f);
		TASK_CHECK(fabsf(poly_centroid_y(&g_events[3].clip) - 5.0f) < 1e-4f);

		// The previously queued copy is unaffected by the restore.
		TASK_CHECK(memcmp(&saved, &g_events[0].clip, sizeof(saved)) == 0);

		nvgEndFrame(vg);
		nvgDeleteInternal(vg);
	return 0;
}

// The coverage mesh is a solid fan plus a one-fringe outward AA ring, with
// coverage carried in u (1 inside, 0 on the outer edge).
static int normal_cover_mesh_device_aa(void)
{
	NVGconvexClip square;
	NVGvertex verts[256];
	int n, i, outer = 0;
	float minx = 1e30f, maxx = -1e30f;

	square.nverts = 4;
	square.verts[0] = 0;  square.verts[1] = 0;
	square.verts[2] = 10; square.verts[3] = 0;
	square.verts[4] = 10; square.verts[5] = 10;
	square.verts[6] = 0;  square.verts[7] = 10;

	n = nvg__tclipBuildCover(&square, 0.5f, verts, 256);
	TASK_CHECK(n == 1 + 5 * 4); // fan: 5 verts, ring: 4*4 verts
	TASK_CHECK(verts[0].u == 1.0f); // fan center full coverage
	for (i = 0; i < 5; i++)
		TASK_CHECK(verts[i].u == 1.0f);
	for (i = 5; i < n; i++) {
		if (verts[i].u == 0.0f) {
			outer++;
			minx = fminf(minx, verts[i].x);
			maxx = fmaxf(maxx, verts[i].x);
		}
	}
	TASK_CHECK(outer == 8); // two outer vertices per edge
	// Ring extends exactly one fringe past the square on every side.
	TASK_CHECK(fabsf(minx - (-0.5f)) < 1e-4f);
	TASK_CHECK(fabsf(maxx - 10.5f) < 1e-4f);

	// A different fringe (device pixel ratio) resizes the AA transition.
	n = nvg__tclipBuildCover(&square, 1.0f, verts, 256);
	TASK_CHECK(n == 21);
	minx = 1e30f;
	for (i = 5; i < n; i++)
		if (verts[i].u == 0.0f)
			minx = fminf(minx, verts[i].x);
	TASK_CHECK(fabsf(minx - (-1.0f)) < 1e-4f);

	square.nverts = 0;
	TASK_CHECK(nvg__tclipBuildCover(&square, 0.5f, verts, 256) == 0);
	return 0;
}

// boundary ----------------------------------------------------------------

// Fully disjoint windows produce an empty clip that swallows every draw.
static int boundary_empty_disjoint_swallow(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	nvgScissor(vg, 0, 0, 10, 10);
	nvgIntersectScissor(vg, 100, 100, 5, 5);
	TASK_CHECK(nvgTransformedClipIsEmpty(vg));

	draw_fill(vg);
	draw_stroke(vg);
	TASK_CHECK(ev_count(EV_FILL) == 0);
	TASK_CHECK(ev_count(EV_STROKE) == 0);
	TASK_CHECK(g_events[g_nev - 1].kind == EV_CLIP_MESH);
	TASK_CHECK(g_events[g_nev - 1].clip.nverts == 0);

	// Recovery within the same frame restores drawing.
	nvgResetTransformedClip(vg);
	TASK_CHECK(!nvgTransformedClipIsEmpty(vg));
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 1);
	TASK_CHECK(g_events[g_nev - 2].kind == EV_CLIP_OFF);

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// A zero sized (degenerate) window is empty from the first scissor call.
static int boundary_degenerate_zero_size(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	nvgScissor(vg, 0, 0, 0, 10);
	TASK_CHECK(nvgTransformedClipIsEmpty(vg));
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 0);

	nvgResetScissor(vg);
	TASK_CHECK(!nvgTransformedClipIsEmpty(vg));
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 1);

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// Negative scale mirrors windows; winding is normalized and mirrored
// intersections keep their true area until the mirrored windows go disjoint.
static int boundary_negative_scale_mirror(void)
{
	NVGcontext* vg = make_ctx(1);
	const NVGconvexClip* clip;
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	nvgScale(vg, -1.0f, 1.0f);
	nvgScissor(vg, 0, 0, 10, 10);
	draw_fill(vg);
	clip = &g_events[0].clip;
	TASK_CHECK(clip->nverts == 4);
	TASK_CHECK(fabsf(poly_signed_area(clip) - 100.0f) < 1e-2f);
	TASK_CHECK(fabsf(poly_centroid_x(clip) - (-5.0f)) < 1e-3f);
	TASK_CHECK(fabsf(poly_centroid_y(clip) - 5.0f) < 1e-3f);

	// Local [5,10] maps to device [-5,0]: half of the first window.
	nvgIntersectScissor(vg, 5, 0, 5, 10);
	draw_stroke(vg);
	clip = &ev_last_clip()->clip;
	TASK_CHECK(clip->nverts == 4);
	TASK_CHECK(fabsf(poly_signed_area(clip) - 50.0f) < 1e-2f);

	// Local [-5,0] maps to device [0,5]: completely disjoint.
	nvgIntersectScissor(vg, -5, 0, 5, 10);
	TASK_CHECK(nvgTransformedClipIsEmpty(vg));

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// The AA fringe is one device pixel: it shrinks in point units when the
// device pixel ratio grows.
static int boundary_dpr_change_fringe(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	TASK_CHECK(fabsf(g_dpr - 1.0f) < 1e-6f);
	nvgEnableTransformedClip(vg);
	nvgScissor(vg, 0, 0, 4, 4);
	draw_fill(vg);
	TASK_CHECK(fabsf(g_events[0].fringe - 1.0f) < 1e-6f);
	nvgEndFrame(vg);

	ev_reset();
	nvgBeginFrame(vg, 64, 64, 2.0f);
	TASK_CHECK(fabsf(g_dpr - 2.0f) < 1e-6f);
	nvgEnableTransformedClip(vg);
	nvgScissor(vg, 0, 0, 4, 4);
	draw_fill(vg);
	TASK_CHECK(fabsf(g_events[0].fringe - 0.5f) < 1e-6f);

	{
		NVGconvexClip unit;
		NVGvertex verts[64];
		float minx = 1e30f;
		int i, n;
		unit.nverts = 4;
		unit.verts[0] = 0; unit.verts[1] = 0;
		unit.verts[2] = 4; unit.verts[3] = 0;
		unit.verts[4] = 4; unit.verts[5] = 4;
		unit.verts[6] = 0; unit.verts[7] = 4;
		n = nvg__tclipBuildCover(&unit, g_events[0].fringe, verts, 64);
		TASK_CHECK(n == 21);
		for (i = 5; i < n; i++)
			if (verts[i].u == 0.0f)
				minx = fminf(minx, verts[i].x);
		TASK_CHECK(fabsf(minx - (-0.5f)) < 1e-4f);
	}

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// compatibility -----------------------------------------------------------

// With the mode off, scissor/intersect produce the legacy rectangle state
// documented by task_baseline/baseline.c and no clip callback is emitted.
static int compat_legacy_scissor_matches_baseline(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 2.0f);
	TASK_CHECK(!nvgIsTransformedClipEnabled(vg));
	nvgScissor(vg, 0, 0, 10, 10);
	nvgIntersectScissor(vg, 2, 3, 6, 4);
	draw_fill(vg);

	TASK_CHECK(ev_count(EV_FILL) == 1);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 0);
	TASK_CHECK(ev_count(EV_CLIP_OFF) == 0);
	TASK_CHECK(fabsf(g_events[0].scExtent0 - 3.0f) < 1e-3f);
	TASK_CHECK(fabsf(g_events[0].scExtent1 - 2.0f) < 1e-3f);
	TASK_CHECK(fabsf(g_events[0].scXform4 - 5.0f) < 1e-3f);
	TASK_CHECK(fabsf(g_dpr - 2.0f) < 1e-6f);

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// Enabling and disabling again returns fully to legacy behavior.
static int compat_enable_disable_legacy_restore(void)
{
	NVGcontext* vg = make_ctx(1);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	TASK_CHECK(nvgIsTransformedClipEnabled(vg));
	nvgDisableTransformedClip(vg);
	TASK_CHECK(!nvgIsTransformedClipEnabled(vg));
	TASK_CHECK(!nvgTransformedClipIsEmpty(vg));
	TASK_CHECK(ev_count(EV_CLIP_OFF) == 1);

	nvgScissor(vg, 0, 0, 10, 10);
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 1);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 0);
	TASK_CHECK(g_events[g_nev - 1].scExtent0 > 0.0f);

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

// A backend that keeps the legacy callbacks and has no renderClipMesh keeps
// working; the empty clip guarantee is still enforced by the core gate.
static int compat_backend_without_clip_callback(void)
{
	NVGcontext* vg = make_ctx(0);
	TASK_CHECK(vg != NULL);
	ev_reset();

	nvgBeginFrame(vg, 64, 64, 1.0f);
	nvgEnableTransformedClip(vg);
	nvgScissor(vg, 0, 0, 10, 10);
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 1);
	TASK_CHECK(ev_count(EV_CLIP_MESH) == 0);
	TASK_CHECK(g_events[0].scExtent0 > 0.0f);

	nvgIntersectScissor(vg, 100, 100, 5, 5);
	TASK_CHECK(nvgTransformedClipIsEmpty(vg));
	draw_fill(vg);
	TASK_CHECK(ev_count(EV_FILL) == 1); // still exactly the earlier draw

	nvgEndFrame(vg);
	nvgDeleteInternal(vg);
	return 0;
}

const struct task_case task_cases[] = {
	{ "normal", "rotated_seam_intersection", normal_rotated_seam_intersection },
	{ "normal", "three_layer_intersection", normal_three_layer_intersection },
	{ "normal", "fill_stroke_text_same_clip", normal_fill_stroke_text_same_clip },
	{ "normal", "deferred_clip_lifetime", normal_deferred_clip_lifetime },
	{ "normal", "cover_mesh_device_aa", normal_cover_mesh_device_aa },
	{ "boundary", "empty_disjoint_swallow", boundary_empty_disjoint_swallow },
	{ "boundary", "degenerate_zero_size", boundary_degenerate_zero_size },
	{ "boundary", "negative_scale_mirror", boundary_negative_scale_mirror },
	{ "boundary", "dpr_change_fringe", boundary_dpr_change_fringe },
	{ "compatibility", "legacy_scissor_matches_baseline", compat_legacy_scissor_matches_baseline },
	{ "compatibility", "enable_disable_legacy_restore", compat_enable_disable_legacy_restore },
	{ "compatibility", "backend_without_clip_callback", compat_backend_without_clip_callback },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
