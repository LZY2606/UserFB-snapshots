// Regression tests for the curved glyph ribbon API (src/fons_curved_ribbon.c).
// Cases are registered through task_cases/task_case_count and run by the
// shared task_review driver; assertions use TASK_CHECK.

#include <stddef.h>
#include <string.h>
#include <math.h>

#include "fontstash.h"
#include "fons_curved_ribbon.h"
#include "task_review/check.h"

#define FONT_PATH "example/DroidSerif-Regular.ttf"
#define CIRCLE_K 0.5522847498f

static FONScontext* makeStash(int w, int h)
{
	FONSparams params;
	FONScontext* stash;
	int font;
	memset(&params, 0, sizeof(params));
	params.width = w;
	params.height = h;
	params.flags = FONS_ZERO_TOPLEFT;
	stash = fonsCreateInternal(&params);
	if (stash == NULL) return NULL;
	font = fonsAddFont(stash, "droid", FONT_PATH);
	if (font < 0) {
		fonsDeleteInternal(stash);
		return NULL;
	}
	fonsSetFont(stash, font);
	return stash;
}

static void seg(FONScurveSeg* s, float x0, float y0, float x1, float y1,
				float x2, float y2, float x3, float y3)
{
	s->p[0] = x0; s->p[1] = y0; s->p[2] = x1; s->p[3] = y1;
	s->p[4] = x2; s->p[5] = y2; s->p[6] = x3; s->p[7] = y3;
}

// Closed C1 circle approximation, 4 segments, starting at (cx+r, cy).
static int makeCircle(FONScurveSeg* segs, float cx, float cy, float r)
{
	float k = CIRCLE_K * r;
	seg(&segs[0], cx+r, cy,   cx+r, cy+k, cx+k, cy+r, cx,   cy+r);
	seg(&segs[1], cx,   cy+r, cx-k, cy+r, cx-r, cy+k, cx-r, cy);
	seg(&segs[2], cx-r, cy,   cx-r, cy-k, cx-k, cy-r, cx,   cy-r);
	seg(&segs[3], cx,   cy-r, cx+k, cy-r, cx+r, cy-k, cx+r, cy);
	return 4;
}

// Closed C1 rounded rectangle, 8 segments, starting at (x+r, y) going
// clockwise (in screen space) along the top edge.
static int makeRoundedRect(FONScurveSeg* segs, float x, float y, float w, float h, float r)
{
	float k = CIRCLE_K * r;
	float sx = (w - 2*r) / 3.0f, sy = (h - 2*r) / 3.0f;
	seg(&segs[0], x+r,   y,   x+r+sx,   y,   x+w-r-sx, y,       x+w-r, y);
	seg(&segs[1], x+w-r, y,   x+w-r+k*r, y,  x+w, y+r-k*r,      x+w,   y+r);
	seg(&segs[2], x+w,   y+r, x+w, y+r+sy,   x+w, y+h-r-sy,     x+w,   y+h-r);
	seg(&segs[3], x+w,   y+h-r, x+w, y+h-r+k*r, x+w-r+k*r, y+h, x+w-r, y+h);
	seg(&segs[4], x+w-r, y+h, x+w-r-sx, y+h, x+r+sx, y+h,       x+r,   y+h);
	seg(&segs[5], x+r,   y+h, x+r-k*r, y+h,  x, y+h-r+k*r,      x,     y+h-r);
	seg(&segs[6], x,     y+h-r, x, y+h-r-sy, x, y+r+sy,         x,     y+r);
	seg(&segs[7], x,     y+r, x, y+r-k*r,    x+r-k*r, y,        x+r,   y);
	return 8;
}

// ---------------------------------------------------------------------------
// normal group

static int test_normal_straight_matches_flat(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	FONStextIter it;
	FONSquad q[2];
	float baseX = 0, baseY = 0;
	int nq = 0, i;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 20);

	// Flat reference layout of "AV".
	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, "AV", NULL));
	baseX = it.nextx;
	while (nq < 2 && fonsTextIterNext(stash, &it, &q[nq])) {
		baseY = it.y;
		nq++;
	}
	TASK_CHECK(nq == 2);

	// The top edge of this chain is exactly straight: arc length s maps to
	// point (200 + s, 0) with normal (0, 1).
	makeRoundedRect(segs, 0, 0, 2000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "AV", NULL,
									segs, 8, 10.0f, 0.25f, &err) == FONS_RIBBON_OK);
	// Zero curvature: exactly one slice per glyph.
	TASK_CHECK(mesh.nslices == 2);
	TASK_CHECK(mesh.nverts == 8);
	TASK_CHECK(mesh.nindices == 12);
	for (i = 0; i < 2; i++) {
		FONSribbonSlice* sl = &mesh.slices[i];
		FONSribbonVertex* v = &mesh.verts[sl->firstVertex];
		float ex0 = 200.0f + 10.0f + (q[i].x0 - baseX);
		float ex1 = 200.0f + 10.0f + (q[i].x1 - baseX);
		TASK_CHECK(sl->glyphOrder == (unsigned int)i);
		TASK_CHECK(sl->utf8Offset == (unsigned int)i && sl->utf8Length == 1);
		TASK_CHECK(fabsf(v[0].x - ex0) < 0.02f);
		TASK_CHECK(fabsf(v[2].x - ex1) < 0.02f);
		TASK_CHECK(fabsf(v[0].y - (q[i].y0 - baseY)) < 0.02f);
		TASK_CHECK(fabsf(v[1].y - (q[i].y1 - baseY)) < 0.02f);
		TASK_CHECK(fabsf(v[2].y - (q[i].y0 - baseY)) < 0.02f);
		TASK_CHECK(fabsf(v[3].y - (q[i].y1 - baseY)) < 0.02f);
		// uv's interpolate the original glyph rectangle.
		TASK_CHECK(v[0].s == q[i].s0 && v[0].t == q[i].t0);
		TASK_CHECK(v[1].s == q[i].s0 && v[1].t == q[i].t1);
		TASK_CHECK(v[2].s == q[i].s1 && v[2].t == q[i].t0);
		TASK_CHECK(v[3].s == q[i].s1 && v[3].t == q[i].t1);
	}
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_normal_glyph_order_and_utf8_ranges(void)
{
	FONScurveSeg segs[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	/* "ABé" — é is 2 utf-8 bytes starting at offset 2. */
	static const char* text = "AB\xC3\xA9";
	static const unsigned int wantOff[3] = {0, 1, 2};
	static const unsigned int wantLen[3] = {1, 1, 2};
	unsigned int seen[3] = {0, 0, 0};
	unsigned int prevOrder = 0;
	int i;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 24);
	makeCircle(segs, 0, 0, 200);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, text, NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_OK);
	TASK_CHECK(mesh.nslices >= 3);
	for (i = 0; i < mesh.nslices; i++) {
		FONSribbonSlice* sl = &mesh.slices[i];
		TASK_CHECK(sl->glyphOrder < 3);
		TASK_CHECK(sl->glyphOrder >= prevOrder);	/* geometry keeps glyph order */
		prevOrder = sl->glyphOrder;
		TASK_CHECK(sl->utf8Offset == wantOff[sl->glyphOrder]);
		TASK_CHECK(sl->utf8Length == wantLen[sl->glyphOrder]);
		seen[sl->glyphOrder]++;
	}
	TASK_CHECK(seen[0] > 0 && seen[1] > 0 && seen[2] > 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_normal_wide_glyph_tight_curve(void)
{
	FONScurveSeg segs[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	FONStextIter it;
	FONSquad q;
	float baseY, o0, o1;
	int i;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 40);
	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, "W", NULL));
	TASK_CHECK(fonsTextIterNext(stash, &it, &q));
	baseY = it.y;
	o0 = q.y0 - baseY;
	o1 = q.y1 - baseY;

	// Wide glyph on a tight circle: a single rigid quad would leave the
	// track, slices must follow the offset circles.
	makeCircle(segs, 0, 0, 60);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "W", NULL,
									segs, 4, 0.0f, 0.25f, &err) == FONS_RIBBON_OK);
	TASK_CHECK(mesh.nslices >= 3);
	for (i = 0; i < mesh.nverts; i++) {
		int side0 = (i % 4) == 0 || (i % 4) == 2;
		float o = side0 ? o0 : o1;
		float r = sqrtf(mesh.verts[i].x * mesh.verts[i].x +
						mesh.verts[i].y * mesh.verts[i].y);
		TASK_CHECK(fabsf(r - (60.0f - o)) < 0.4f);
	}
	// Adjacent slices share their boundary vertices: no cracks.
	for (i = 0; i + 1 < mesh.nslices; i++) {
		FONSribbonVertex* a = &mesh.verts[mesh.slices[i].firstVertex];
		FONSribbonVertex* b = &mesh.verts[mesh.slices[i+1].firstVertex];
		TASK_CHECK(fabsf(a[2].x - b[0].x) < 1e-4f && fabsf(a[2].y - b[0].y) < 1e-4f);
		TASK_CHECK(fabsf(a[3].x - b[1].x) < 1e-4f && fabsf(a[3].y - b[1].y) < 1e-4f);
		TASK_CHECK(mesh.slices[i].utf8Offset == 0 && mesh.slices[i].utf8Length == 1);
	}
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_normal_seam_crossing_nonascii_uv(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	FONStextIter it;
	FONSquad q;
	static const char* text = "\xC3\xA9";	/* é */
	float total, baseX, a0, w, arcOffset;
	int i;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 30);
	makeRoundedRect(segs, 0, 0, 2000, 600, 200);
	total = fonsRibbonCurveLength(segs, 8, NULL);
	TASK_CHECK(total > 0.0f);

	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, text, NULL));
	baseX = it.nextx;
	TASK_CHECK(fonsTextIterNext(stash, &it, &q));
	a0 = q.x0 - baseX;
	w = q.x1 - q.x0;
	TASK_CHECK(w > 0.0f);

	// Center the glyph exactly on the chain closure point.
	arcOffset = total - a0 - w * 0.5f;
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, text, NULL,
									segs, 8, arcOffset, 0.25f, &err) == FONS_RIBBON_OK);
	// The glyph is split at the period boundary.
	TASK_CHECK(mesh.nslices >= 2);
	for (i = 0; i < mesh.nslices; i++) {
		TASK_CHECK(mesh.slices[i].utf8Offset == 0);
		TASK_CHECK(mesh.slices[i].utf8Length == 2);		/* é = 0xC3 0xA9 */
		TASK_CHECK(mesh.slices[i].glyphOrder == 0);
	}
	// Vertices close along the seam and uv's continue without a break.
	for (i = 0; i + 1 < mesh.nslices; i++) {
		FONSribbonVertex* a = &mesh.verts[mesh.slices[i].firstVertex];
		FONSribbonVertex* b = &mesh.verts[mesh.slices[i+1].firstVertex];
		TASK_CHECK(fabsf(a[2].x - b[0].x) < 1e-4f && fabsf(a[2].y - b[0].y) < 1e-4f);
		TASK_CHECK(fabsf(a[3].x - b[1].x) < 1e-4f && fabsf(a[3].y - b[1].y) < 1e-4f);
		TASK_CHECK(fabsf(a[2].s - b[0].s) < 1e-7f);
		TASK_CHECK(fabsf(a[3].s - b[1].s) < 1e-7f);
	}
	// The slices tile the original glyph uv interval exactly once.
	TASK_CHECK(mesh.verts[mesh.slices[0].firstVertex].s == q.s0);
	TASK_CHECK(mesh.verts[mesh.slices[mesh.nslices-1].firstVertex + 2].s == q.s1);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

// ---------------------------------------------------------------------------
// boundary group

static int test_boundary_invalid_utf8(void)
{
	FONScurveSeg segs[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 20);
	makeCircle(segs, 0, 0, 100);
	fonsRibbonMeshInit(&mesh);

	/* truncated multi-byte sequence */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A\xC3", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_UTF8);
	TASK_CHECK(err.utf8Offset == 1);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0);
	/* overlong encoding */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "\xC0\x80", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_UTF8);
	TASK_CHECK(err.utf8Offset == 0);
	/* invalid lead byte after valid prefix */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "ok\xFF", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_UTF8);
	TASK_CHECK(err.utf8Offset == 2);
	/* valid 3-byte sequence passes validation */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "\xE2\x82\xAC", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_OK);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_boundary_curve_validation(void)
{
	FONScurveSeg circle[4];
	FONScurveSeg bad[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	int segIdx = -1;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 20);
	makeCircle(circle, 0, 0, 100);
	fonsRibbonMeshInit(&mesh);

	/* valid closed chain has a positive length */
	TASK_CHECK(fonsRibbonCurveLength(circle, 4, &segIdx) > 0.0f);
	/* a single arc is not closed */
	TASK_CHECK(fonsRibbonCurveLength(circle, 1, &segIdx) < 0.0f);
	TASK_CHECK(segIdx == 0);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A", NULL,
									circle, 1, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_CURVE);
	TASK_CHECK(err.segment == 0);

	/* zero endpoint tangent in segment 1 */
	memcpy(bad, circle, sizeof(bad));
	bad[1].p[2] = bad[1].p[0];
	bad[1].p[3] = bad[1].p[1];
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A", NULL,
									bad, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_CURVE);
	TASK_CHECK(err.segment == 1);

	/* position gap at the start of segment 2 */
	memcpy(bad, circle, sizeof(bad));
	bad[2].p[0] += 5.0f;
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A", NULL,
									bad, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_CURVE);
	TASK_CHECK(err.segment == 2);

	/* tangent direction break across the joint into segment 2 */
	memcpy(bad, circle, sizeof(bad));
	bad[1].p[4] = bad[1].p[6] + 10.0f;	/* end tangent of seg 1 now points sideways */
	bad[1].p[5] = bad[1].p[7];
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A", NULL,
									bad, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_CURVE);
	TASK_CHECK(err.segment == 2);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_boundary_glyph_too_wide(void)
{
	FONScurveSeg segs[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 100);
	/* circumference ~63px, a 100px 'W' is wider than the whole baseline */
	makeCircle(segs, 0, 0, 10);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "W", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_GLYPH_TOO_WIDE);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_boundary_iterator_no_quad(void)
{
	FONScurveSeg segs[4];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(64, 64);

	TASK_CHECK(stash != NULL);
	makeCircle(segs, 0, 0, 100);
	fonsRibbonMeshInit(&mesh);

	/* size 0.1 -> isize < 2 -> the iterator produces no quad at all */
	fonsSetSize(stash, 0.1f);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "AB", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_NO_QUAD);
	TASK_CHECK(err.utf8Offset == 0);
	TASK_CHECK(err.utf8Length == 1);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0);

	/* a good call in between must not let a later no-quad call inherit
	   the previous quad or mesh */
	fonsSetSize(stash, 20);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_OK);
	TASK_CHECK(mesh.nslices > 0);
	fonsSetSize(stash, 0.1f);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "B", NULL,
									segs, 4, 0.0f, 0.5f, &err) == FONS_RIBBON_ERR_NO_QUAD);
	TASK_CHECK(err.utf8Offset == 0);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static void onAtlasFullExpand(void* uptr, int error, int val)
{
	FONScontext* stash = (FONScontext*)uptr;
	int w, h;
	(void)val;
	if (error != FONS_ATLAS_FULL) return;
	fonsGetAtlasSize(stash, &w, &h);
	fonsExpandAtlas(stash, w * 2, h * 2);
}

static int test_boundary_atlas_expand_uv_repair(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(64, 64);
	static const char* text = "ABCDEFGHIJKLMNOPQRST";
	FONStextIter it;
	FONSquad q;
	int w0 = 0, h0 = 0, wf = 0, hf = 0;
	int i, gi;

	TASK_CHECK(stash != NULL);
	fonsSetErrorCallback(stash, onAtlasFullExpand, stash);
	fonsSetSize(stash, 24);
	fonsGetAtlasSize(stash, &w0, &h0);
	makeRoundedRect(segs, 0, 0, 4000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	/* 20 distinct glyphs do not fit in 64x64: the atlas grows mid-layout */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, text, NULL,
									segs, 8, 10.0f, 0.5f, &err) == FONS_RIBBON_OK);
	fonsGetAtlasSize(stash, &wf, &hf);
	TASK_CHECK(wf > w0 || hf > h0);
	TASK_CHECK(mesh.nslices >= 20);

	/* every uv must match the quad the flat iterator reports now (uniform
	   uv repair after the growth) */
	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, text, NULL));
	gi = 0;
	while (fonsTextIterNext(stash, &it, &q)) {
		int first = -1, last = -1;
		for (i = 0; i < mesh.nslices; i++) {
			if ((int)mesh.slices[i].glyphOrder != gi) continue;
			if (first < 0) first = i;
			last = i;
		}
		TASK_CHECK(first >= 0);
		if (first >= 0) {
			FONSribbonVertex* vf = &mesh.verts[mesh.slices[first].firstVertex];
			FONSribbonVertex* vl = &mesh.verts[mesh.slices[last].firstVertex];
			TASK_CHECK(fabsf(vf[0].s - q.s0) < 1e-4f);
			TASK_CHECK(fabsf(vf[0].t - q.t0) < 1e-4f);
			TASK_CHECK(fabsf(vf[1].t - q.t1) < 1e-4f);
			TASK_CHECK(fabsf(vl[2].s - q.s1) < 1e-4f);
			TASK_CHECK(fabsf(vl[3].t - q.t1) < 1e-4f);
		}
		gi++;
	}
	TASK_CHECK(gi == 20);
	for (i = 0; i < mesh.nverts; i++) {
		TASK_CHECK(mesh.verts[i].s >= 0.0f && mesh.verts[i].s <= 1.0f);
		TASK_CHECK(mesh.verts[i].t >= 0.0f && mesh.verts[i].t <= 1.0f);
	}
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static void onAtlasFullReset(void* uptr, int error, int val)
{
	FONScontext* stash = (FONScontext*)uptr;
	(void)val;
	if (error == FONS_ATLAS_FULL)
		fonsResetAtlas(stash, 64, 64);
}

static int test_boundary_atlas_reset_invalidates(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(64, 64);
	static const char* text = "ABCDEFGHIJKLMNOPQRST";
	FONStextIter it;
	FONSquad q;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 24);
	/* cache a canary glyph that the reset below will wipe out */
	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, "?", NULL));
	TASK_CHECK(fonsTextIterNext(stash, &it, &q));
	fonsSetErrorCallback(stash, onAtlasFullReset, stash);

	makeRoundedRect(segs, 0, 0, 4000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	/* reset rebuilds the atlas: previous glyph positions are gone, the call
	   must fail cleanly instead of delivering stale uv's */
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, text, NULL,
									segs, 8, 10.0f, 0.5f, &err) == FONS_RIBBON_ERR_ATLAS_INVALID);
	TASK_CHECK(mesh.nslices == 0 && mesh.nverts == 0 && mesh.nindices == 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

// ---------------------------------------------------------------------------
// compatibility group

static int test_compat_flat_api_unchanged(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	FONStextIter it;
	FONSquad q0[2], q1[2];
	float adv, bounds[4];
	int n;

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 20);

	/* baseline behaviour of the classic iterator */
	TASK_CHECK(fonsTextIterInit(stash, &it, 10, 28, "AV", NULL));
	TASK_CHECK(fonsTextIterNext(stash, &it, &q0[0]));
	TASK_CHECK(q0[0].x1 > q0[0].x0 && q0[0].s1 > q0[0].s0);
	adv = it.nextx;
	TASK_CHECK(fonsTextIterNext(stash, &it, &q0[1]));
	TASK_CHECK(it.nextx > adv && q0[1].x1 > q0[1].x0);
	TASK_CHECK(!fonsTextIterNext(stash, &it, &q0[1]));

	/* a ribbon call must not disturb the classic state */
	makeRoundedRect(segs, 0, 0, 2000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "AV", NULL,
									segs, 8, 10.0f, 0.5f, &err) == FONS_RIBBON_OK);
	TASK_CHECK(mesh.nslices > 0);

	TASK_CHECK(fonsTextIterInit(stash, &it, 10, 28, "AV", NULL));
	n = 0;
	while (n < 2 && fonsTextIterNext(stash, &it, &q1[n])) n++;
	TASK_CHECK(n == 2);
	TASK_CHECK(q0[0].x0 == q1[0].x0 && q0[0].x1 == q1[0].x1);
	TASK_CHECK(q0[0].s0 == q1[0].s0 && q0[0].s1 == q1[0].s1);
	TASK_CHECK(q0[1].x0 == q1[1].x0 && q0[1].y0 == q1[1].y0);

	TASK_CHECK(fonsDrawText(stash, 10, 28, "AV", NULL) > 0.0f);
	TASK_CHECK(fonsTextBounds(stash, 10, 28, "AV", NULL, bounds) > 0.0f);
	TASK_CHECK(bounds[2] > bounds[0]);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_compat_whitespace_advance(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	FONStextIter it;
	FONSquad q;
	float prev, adv[3];
	int n, i;
	unsigned int seen[3] = {0, 0, 0};

	TASK_CHECK(stash != NULL);
	fonsSetSize(stash, 20);

	/* whitespace advances the pen exactly like in the flat layout */
	TASK_CHECK(fonsTextIterInit(stash, &it, 0, 0, "A B", NULL));
	prev = it.nextx;
	n = 0;
	while (n < 3 && fonsTextIterNext(stash, &it, &q)) {
		adv[n] = it.nextx;
		TASK_CHECK(it.nextx > prev);
		prev = it.nextx;
		n++;
	}
	TASK_CHECK(n == 3);
	TASK_CHECK(adv[1] > adv[0] && adv[2] > adv[1]);

	makeRoundedRect(segs, 0, 0, 2000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, "A B", NULL,
									segs, 8, 10.0f, 0.5f, &err) == FONS_RIBBON_OK);
	for (i = 0; i < mesh.nslices; i++) {
		FONSribbonSlice* sl = &mesh.slices[i];
		TASK_CHECK(sl->glyphOrder < 3);
		TASK_CHECK(sl->utf8Offset == sl->glyphOrder);	/* "A B": offsets 0,1,2 */
		TASK_CHECK(sl->utf8Length == 1);
		seen[sl->glyphOrder]++;
	}
	TASK_CHECK(seen[0] > 0 && seen[1] > 0 && seen[2] > 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

static int test_compat_fallback_and_missing_glyph(void)
{
	FONScurveSeg segs[8];
	FONSribbonMesh mesh;
	FONSribbonError err;
	FONScontext* stash = makeStash(256, 256);
	int droid;
	/* "A世B": U+4E16 is 3 utf-8 bytes at offset 1 */
	static const char* text = "A\xE4\xB8\x96\x42";
	static const unsigned int wantOff[3] = {0, 1, 4};
	static const unsigned int wantLen[3] = {1, 3, 1};
	unsigned int seen[3] = {0, 0, 0};
	int i;

	TASK_CHECK(stash != NULL);
	droid = fonsGetFontByName(stash, "droid");
	TASK_CHECK(droid >= 0);
	/* fallback registration keeps working as before */
	TASK_CHECK(fonsAddFallbackFont(stash, droid, droid) == 1);
	fonsSetSize(stash, 24);

	makeRoundedRect(segs, 0, 0, 2000, 600, 200);
	fonsRibbonMeshInit(&mesh);
	TASK_CHECK(fonsCurvedRibbonText(stash, &mesh, 0, 0, text, NULL,
									segs, 8, 10.0f, 0.5f, &err) == FONS_RIBBON_OK);
	for (i = 0; i < mesh.nslices; i++) {
		FONSribbonSlice* sl = &mesh.slices[i];
		TASK_CHECK(sl->glyphOrder < 3);
		TASK_CHECK(sl->utf8Offset == wantOff[sl->glyphOrder]);
		TASK_CHECK(sl->utf8Length == wantLen[sl->glyphOrder]);
		seen[sl->glyphOrder]++;
	}
	/* all three code points produced geometry, in original order */
	TASK_CHECK(seen[0] > 0 && seen[1] > 0 && seen[2] > 0);
	fonsRibbonMeshFree(&mesh);
	fonsDeleteInternal(stash);
	return 0;
}

// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
	{"normal", "straight_matches_flat", test_normal_straight_matches_flat},
	{"normal", "glyph_order_and_utf8_ranges", test_normal_glyph_order_and_utf8_ranges},
	{"normal", "wide_glyph_tight_curve", test_normal_wide_glyph_tight_curve},
	{"normal", "seam_crossing_nonascii_uv", test_normal_seam_crossing_nonascii_uv},
	{"boundary", "invalid_utf8", test_boundary_invalid_utf8},
	{"boundary", "curve_validation", test_boundary_curve_validation},
	{"boundary", "glyph_too_wide", test_boundary_glyph_too_wide},
	{"boundary", "iterator_no_quad", test_boundary_iterator_no_quad},
	{"boundary", "atlas_expand_uv_repair", test_boundary_atlas_expand_uv_repair},
	{"boundary", "atlas_reset_invalidates", test_boundary_atlas_reset_invalidates},
	{"compatibility", "flat_api_unchanged", test_compat_flat_api_unchanged},
	{"compatibility", "whitespace_advance", test_compat_whitespace_advance},
	{"compatibility", "fallback_and_missing_glyph", test_compat_fallback_and_missing_glyph},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
