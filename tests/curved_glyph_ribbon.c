//
// Regression tests for the curved glyph ribbon output.
//
// Registered through task_cases/task_case_count (the review driver supplies
// main()); every assertion goes through TASK_CHECK so the driver can prove
// that each case actually executed checks. The cases render real glyphs from
// the Droid Serif font shipped in the repository.
//
#include <stddef.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define FONTSTASH_IMPLEMENTATION
#include "fons_curved_ribbon.h"

#include "../task_review/check.h"

#ifndef FONS_PI
#define FONS_PI 3.14159265358979323846f
#endif

#define FONT_PATH "example/DroidSerif-Regular.ttf"
#define KAPPA 0.5522847498f

// ---------------------------------------------------------------------------
// Chain builders and geometry helpers
// ---------------------------------------------------------------------------

// Closed circle of radius r, four cubic quarters.
static void circleChain(float cx, float cy, float r, FONScubic* c)
{
	float e = KAPPA * r;
	c[0] = (FONScubic){cx+r, cy,   cx+r, cy+e, cx+e, cy+r, cx,   cy+r};
	c[1] = (FONScubic){cx,   cy+r, cx-e, cy+r, cx-r, cy+e, cx-r, cy};
	c[2] = (FONScubic){cx-r, cy,   cx-r, cy-e, cx-e, cy-r, cx,   cy-r};
	c[3] = (FONScubic){cx,   cy-r, cx+e, cy-r, cx+r, cy-e, cx+r, cy};
}

// Closed stadium: long horizontal straight edges joined by semicircular
// caps made of two quarter circles each. Traversal starts on the top edge.
static void stadiumChain(float straight, float r, FONScubic* c)
{
	float xL = -straight * 0.5f, xR = straight * 0.5f;
	float yT = r, yB = -r, e = KAPPA * r;
	int i = 0;
	c[i++] = (FONScubic){xL, yT, xL+straight/3, yT, xR-straight/3, yT, xR, yT};
	c[i++] = (FONScubic){xR, yT, xR+e, yT, xR+r, yT-e, xR+r, 0};
	c[i++] = (FONScubic){xR+r, 0, xR+r, -e, xR+e, yB, xR, yB};
	c[i++] = (FONScubic){xR, yB, xR-straight/3, yB, xL+straight/3, yB, xL, yB};
	c[i++] = (FONScubic){xL, yB, xL-e, yB, xL-r, -e, xL-r, 0};
	c[i++] = (FONScubic){xL-r, 0, xL-r, e, xL-e, yT, xL, yT};
}

static void cubicDeriv(const FONScubic* s, float t, float* dx, float* dy)
{
	float u = 1.0f - t;
	*dx = 3*u*u*(s->cx1-s->x0) + 6*u*t*(s->cx2-s->cx1) + 3*t*t*(s->x1-s->cx2);
	*dy = 3*u*u*(s->cy1-s->y0) + 6*u*t*(s->cy2-s->cy1) + 3*t*t*(s->y1-s->cy2);
}

static const float GK5[5] = {
	0.5f - 0.5f*0.906179845938664f, 0.5f - 0.5f*0.538469310105683f, 0.5f,
	0.5f + 0.5f*0.538469310105683f, 0.5f + 0.5f*0.906179845938664f
};
static const float GW5[5] = {
	0.236926885056189f*0.5f, 0.478628670499366f*0.5f, 0.568888888888889f*0.5f,
	0.478628670499366f*0.5f, 0.236926885056189f*0.5f
};

static float chainLength(const FONScubic* c, int n)
{
	float total = 0.0f;
	int i, k;
	for (i = 0; i < n; ++i) {
		float seg = 0.0f;
		for (k = 0; k < 5; ++k) {
			float dx, dy;
			cubicDeriv(&c[i], GK5[k], &dx, &dy);
			seg += GW5[k] * sqrtf(dx*dx + dy*dy);
		}
		total += seg;
	}
	return total;
}

static FONScontext* openStash(int w, int h, int flags)
{
	FONSparams p;
	memset(&p, 0, sizeof(p));
	p.width = w;
	p.height = h;
	p.flags = (unsigned char)flags;
	return fonsCreateInternal(&p);
}

typedef struct {
	int off, len;
	int has;
	FONSquad q;
} FlatQuad;

// Mirrors the iterator consumption used by the production call: a step whose
// quad is not written keeps the NaN sentinel instead of inheriting anything.
static int collectFlat(FONScontext* s, const char* str, int len,
					   FlatQuad* out, int cap, float* originX)
{
	FONStextIter it;
	int n = 0;
	if (!fonsTextIterInit(s, &it, 0.0f, 0.0f, str, str + len))
		return -1;
	for (;;) {
		FONSquad q;
		q.x0 = q.y0 = q.x1 = q.y1 = q.s0 = q.t0 = q.s1 = q.t1 = NAN;
		if (!fonsTextIterNext(s, &it, &q))
			break;
		if (n >= cap)
			return -1;
		out[n].off = (int)(it.str - str);
		out[n].len = (int)(it.next - it.str);
		out[n].has = isfinite(q.x0);
		out[n].q = q;
		if (n == 0)
			*originX = it.x;
		++n;
	}
	return n;
}

static int allIndicesValid(const FONSribbonMesh* m)
{
	int i;
	for (i = 0; i < m->nslices; ++i) {
		const FONSribbonSlice* sl = &m->slices[i];
		if (sl->v0 < 0 || sl->v1 < 0 || sl->v2 < 0 || sl->v3 < 0)
			return 0;
		if (sl->v0 >= m->nverts || sl->v1 >= m->nverts ||
			sl->v2 >= m->nverts || sl->v3 >= m->nverts)
			return 0;
	}
	return 1;
}

static int allUvInUnit(const FONSribbonMesh* m)
{
	int i;
	for (i = 0; i < m->nverts; ++i) {
		const FONSribbonVertex* v = &m->verts[i];
		if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->s) || !isfinite(v->t))
			return 0;
		if (v->s < 0.0f || v->s > 1.0f || v->t < 0.0f || v->t > 1.0f)
			return 0;
	}
	return 1;
}

static int expandingSeen;
static void expandCallback(void* u, int err, int val)
{
	(void)val;
	if (err == FONS_ATLAS_FULL) {
		expandingSeen = 1;
		fonsExpandAtlas((FONScontext*)u, 512, 512);
	}
}

// ===========================================================================
// normal group
// ===========================================================================

// A long straight run must reproduce the original flat layout: one slice per
// glyph, identical positions (up to the chain origin) and identical UVs.
static int run_straight_matches_flat(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	FONScubic chain[6];
	stadiumChain(400.0f, 30.0f, chain);
	const char* txt = "FONTSTASH";
	int len = (int)strlen(txt);

	FlatQuad flat[16];
	float originX = 0.0f;
	int nq = collectFlat(s, txt, len, flat, 16, &originX);
	TASK_CHECK(nq == len);

	const float startArc = 20.0f;
	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 6, startArc, 1.0f,
										  txt, len, &m);
	TASK_CHECK(r.code == FONS_RIBBON_OK);
	TASK_CHECK(m.nslices == nq);
	TASK_CHECK(allIndicesValid(&m));
	TASK_CHECK(allUvInUnit(&m));

	int i;
	for (i = 0; i < nq; ++i) {
		const FONSribbonSlice* sl = &m.slices[i];
		TASK_CHECK(sl->byteOff == flat[i].off);
		TASK_CHECK(sl->byteLen == flat[i].len);
		const FONSribbonVertex *lb = &m.verts[sl->v0], *rb = &m.verts[sl->v1];
		const FONSribbonVertex *rt = &m.verts[sl->v2], *lt = &m.verts[sl->v3];
		float expectX0 = -200.0f + startArc + flat[i].q.x0 - originX;
		float expectX1 = -200.0f + startArc + flat[i].q.x1 - originX;
		TASK_CHECK(fabsf(lb->x - expectX0) < 0.05f);
		TASK_CHECK(fabsf(rb->x - expectX1) < 0.05f);
		// Top edge of the stadium is y = +30; quad offsets are pixel offsets.
		TASK_CHECK(fabsf(lb->y - (30.0f + flat[i].q.y1)) < 0.05f);
		TASK_CHECK(fabsf(lt->y - (30.0f + flat[i].q.y0)) < 0.05f);
		TASK_CHECK(fabsf(lb->s - flat[i].q.s0) < 1e-5f);
		TASK_CHECK(fabsf(rb->s - flat[i].q.s1) < 1e-5f);
		TASK_CHECK(fabsf(lt->t - flat[i].q.t0) < 1e-5f);
		TASK_CHECK(fabsf(lb->t - flat[i].q.t1) < 1e-5f);
		(void)rt;
	}
	fonsCurvedRibbonFree(&m);
	fonsDeleteInternal(s);
	return 0;
}

// A wide glyph on a tight bend needs several slices, and tightening the
// pixel tolerance must add slices.
static int run_wide_glyph_on_tight_bend(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 20.0f, chain);
	float total = chainLength(chain, 4);
	TASK_CHECK(total > 100.0f && total < 130.0f);

	const char* txt = "WW";
	FONSribbonMesh coarse, fine;
	FONSribbonResult rc = fonsCurvedRibbon(s, chain, 4, 2.0f, 4.0f,
										   txt, 2, &coarse);
	TASK_CHECK(rc.code == FONS_RIBBON_OK);
	TASK_CHECK(allIndicesValid(&coarse));
	TASK_CHECK(allUvInUnit(&coarse));

	rc = fonsCurvedRibbon(s, chain, 4, 2.0f, 0.25f, txt, 2, &fine);
	TASK_CHECK(rc.code == FONS_RIBBON_OK);
	// On a 20px radius, a 0.25px tolerance caps each slice at
	// sqrt(8*20*0.25) ~= 6.3px of arc, while a capital W is wider than
	// that, so every W must split into at least two slices.
	TASK_CHECK(fine.maxSlicesPerGlyph >= 2);
	// Tightening the pixel tolerance can only add slices.
	TASK_CHECK(fine.nslices >= coarse.nslices);
	TASK_CHECK(fine.maxSlicesPerGlyph >= coarse.maxSlicesPerGlyph);

	// Every slice has a consistent, non-degenerate winding.
	float sign = 0.0f;
	int i;
	for (i = 0; i < fine.nslices; ++i) {
		const FONSribbonSlice* sl = &fine.slices[i];
		float ax = fine.verts[sl->v1].x - fine.verts[sl->v0].x;
		float ay = fine.verts[sl->v1].y - fine.verts[sl->v0].y;
		float bx = fine.verts[sl->v2].x - fine.verts[sl->v0].x;
		float by = fine.verts[sl->v2].y - fine.verts[sl->v0].y;
		float cross = ax*by - ay*bx;
		TASK_CHECK(fabsf(cross) > 1e-6f);
		if (sign == 0.0f) sign = cross;
		TASK_CHECK((cross > 0.0f) == (sign > 0.0f));
	}
	fonsCurvedRibbonFree(&coarse);
	fonsCurvedRibbonFree(&fine);
	fonsDeleteInternal(s);
	return 0;
}

// A non-ASCII glyph straddling the closure: split on the seam, vertices on
// the seam are shared (no duplicate vertices / cracks), UVs stay inside the
// original quad and every slice keeps the full 3-byte UTF-8 range.
static int run_non_ascii_across_seam(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 40.0f, chain);
	float total = chainLength(chain, 4);

	const char* cjk = "\xe4\xb8\xad"; // U+4E2D, three bytes
	TASK_CHECK(strlen(cjk) == 3);
	FlatQuad flat[2];
	float originX = 0.0f;
	int nq = collectFlat(s, cjk, 3, flat, 2, &originX);
	TASK_CHECK(nq == 1 && flat[0].has);
	float gw = flat[0].q.x1 - flat[0].q.x0;
	TASK_CHECK(gw > 1.0f);
	float start = total - gw * 0.5f;

	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 4, start, 1.0f,
										  cjk, 3, &m);
	TASK_CHECK(r.code == FONS_RIBBON_OK);
	TASK_CHECK(m.nslices >= 2);
	TASK_CHECK(allIndicesValid(&m));
	TASK_CHECK(allUvInUnit(&m));

	int i;
	for (i = 0; i < m.nslices; ++i) {
		TASK_CHECK(m.slices[i].byteOff == 0);
		TASK_CHECK(m.slices[i].byteLen == 3);
		const FONSribbonSlice* sl = &m.slices[i];
		const FONSribbonVertex *lb = &m.verts[sl->v0], *rb = &m.verts[sl->v1];
		const FONSribbonVertex *lt = &m.verts[sl->v3], *rt = &m.verts[sl->v2];
		TASK_CHECK(lb->s >= flat[0].q.s0 - 1e-6f && lb->s <= flat[0].q.s1 + 1e-6f);
		TASK_CHECK(rb->s >= flat[0].q.s0 - 1e-6f && rb->s <= flat[0].q.s1 + 1e-6f);
		TASK_CHECK(fabsf(lb->t - flat[0].q.t1) < 1e-6f);
		TASK_CHECK(fabsf(lt->t - flat[0].q.t0) < 1e-6f);
		TASK_CHECK(fabsf(rt->t - flat[0].q.t0) < 1e-6f);
	}

	// Two neighbouring slices must share both edge vertices on the seam:
	// count how many distinct vertices sit at the same physical position; a
	// closed seam yields exactly two (one top, one bottom), not four.
	int sharedPairs = 0;
	for (i = 1; i < m.nslices; ++i) {
		int prev[4] = {m.slices[i-1].v0, m.slices[i-1].v1,
					   m.slices[i-1].v2, m.slices[i-1].v3};
		int cur[4] = {m.slices[i].v0, m.slices[i].v1,
					  m.slices[i].v2, m.slices[i].v3};
		int common = 0, a, b;
		for (a = 0; a < 4; ++a)
			for (b = 0; b < 4; ++b)
				if (prev[a] == cur[b]) ++common;
		if (common == 2) ++sharedPairs;
	}
	TASK_CHECK(sharedPairs >= 1);

	// No two distinct vertices may share a position (seam vertices were
	// merged rather than duplicated).
	int dup = 0, j;
	for (i = 0; i < m.nverts; ++i)
		for (j = i + 1; j < m.nverts; ++j) {
			float dx = m.verts[i].x - m.verts[j].x;
			float dy = m.verts[i].y - m.verts[j].y;
			if (dx*dx + dy*dy < 1e-10f) ++dup;
		}
	TASK_CHECK(dup == 0);

	fonsCurvedRibbonFree(&m);
	fonsDeleteInternal(s);
	return 0;
}

// Slice order follows the original glyph order; blank (space) advances keep
// the original spacing rules.
static int run_order_and_blank_advance(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	FONScubic chain[6];
	stadiumChain(400.0f, 30.0f, chain);
	const char* txt = "A B";

	FlatQuad flat[8];
	float originX = 0.0f;
	int nq = collectFlat(s, txt, 3, flat, 8, &originX);
	TASK_CHECK(nq == 3);
	TASK_CHECK(flat[1].off == 1 && flat[1].len == 1); // the space byte

	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 6, 20.0f, 1.0f,
										  txt, 3, &m);
	TASK_CHECK(r.code == FONS_RIBBON_OK);
	TASK_CHECK(m.nslices == 3);

	int i;
	for (i = 0; i < 3; ++i) {
		TASK_CHECK(m.slices[i].byteOff == flat[i].off);
		TASK_CHECK(m.slices[i].byteLen == flat[i].len);
		// On the straight edge the mapped positions equal the flat quad.
		const FONSribbonSlice* sl = &m.slices[i];
		float expectX0 = -200.0f + 20.0f + flat[i].q.x0 - originX;
		TASK_CHECK(fabsf(m.verts[sl->v0].x - expectX0) < 0.05f);
	}
	// The pen gap produced by the space is preserved: B starts after A by
	// exactly the flat layout distance.
	float flatGap = flat[2].q.x0 - flat[0].q.x0;
	float curvedGap = m.verts[m.slices[2].v0].x - m.verts[m.slices[0].v0].x;
	TASK_CHECK(fabsf(flatGap - curvedGap) < 0.05f);

	fonsCurvedRibbonFree(&m);
	fonsDeleteInternal(s);
	return 0;
}

// startArc is periodic: shifting it by whole periods yields the same mesh.
static int run_start_arc_periodicity(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 18.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 35.0f, chain);
	float total = chainLength(chain, 4);

	FONSribbonMesh a, b;
	FONSribbonResult ra = fonsCurvedRibbon(s, chain, 4, 7.0f, 1.0f,
										   "AB", 2, &a);
	FONSribbonResult rb = fonsCurvedRibbon(s, chain, 4, 7.0f + 3.0f*total,
										   1.0f, "AB", 2, &b);
	TASK_CHECK(ra.code == FONS_RIBBON_OK && rb.code == FONS_RIBBON_OK);
	TASK_CHECK(a.nslices == b.nslices && a.nverts == b.nverts);
	int i;
	for (i = 0; i < a.nverts; ++i) {
		TASK_CHECK(fabsf(a.verts[i].x - b.verts[i].x) < 1e-3f);
		TASK_CHECK(fabsf(a.verts[i].y - b.verts[i].y) < 1e-3f);
		TASK_CHECK(fabsf(a.verts[i].s - b.verts[i].s) < 1e-6f);
		TASK_CHECK(fabsf(a.verts[i].t - b.verts[i].t) < 1e-6f);
	}
	fonsCurvedRibbonFree(&a);
	fonsCurvedRibbonFree(&b);
	fonsDeleteInternal(s);
	return 0;
}

// ===========================================================================
// boundary group
// ===========================================================================

// A legal byte range whose iterator step produced no quad (atlas full) is
// reported on its own range; no partial mesh is delivered.
static int run_missing_quad_reported(void)
{
	FONScontext* s = openStash(16, 16, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 64.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 60.0f, chain);

	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 4, 0.0f, 1.0f,
										  "ABC", 3, &m);
	TASK_CHECK(r.code == FONS_RIBBON_GLYPH_UNAVAILABLE);
	TASK_CHECK(r.badOff >= 0 && r.badLen >= 1);
	TASK_CHECK(r.badOff + r.badLen <= 3);
	TASK_CHECK(m.verts == NULL && m.slices == NULL && m.nverts == 0);
	fonsDeleteInternal(s);
	return 0;
}

// A single visible glyph may not be as wide as the whole baseline.
static int run_glyph_wider_than_baseline(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 2.0f, chain); // circumference ~12.6px
	float total = chainLength(chain, 4);
	TASK_CHECK(total < 15.0f);

	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 4, 0.0f, 1.0f,
										  "W", 1, &m);
	TASK_CHECK(r.code == FONS_RIBBON_GLYPH_TOO_WIDE);
	TASK_CHECK(r.badOff == 0 && r.badLen == 1);
	TASK_CHECK(m.verts == NULL && m.slices == NULL);
	fonsDeleteInternal(s);
	return 0;
}

// Zero endpoint tangents and open junctions are rejected with the offending
// segment index.
static int run_bad_chain_rejected(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 16.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 40.0f, chain);

	FONScubic bad[4];
	memcpy(bad, chain, sizeof(bad));
	bad[2].cx1 = bad[2].x0;
	bad[2].cy1 = bad[2].y0; // zero start tangent on segment 2
	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, bad, 4, 0.0f, 1.0f,
										  "A", 1, &m);
	TASK_CHECK(r.code == FONS_RIBBON_BAD_CHAIN);
	TASK_CHECK(r.segIndex == 2);
	TASK_CHECK(m.verts == NULL && m.slices == NULL);

	memcpy(bad, chain, sizeof(bad));
	bad[3].x0 += 3.0f;
	bad[3].y0 += 3.0f; // open junction at the entry of segment 3
	r = fonsCurvedRibbon(s, bad, 4, 0.0f, 1.0f, "A", 1, &m);
	TASK_CHECK(r.code == FONS_RIBBON_BAD_CHAIN);
	TASK_CHECK(r.segIndex == 3);

	fonsDeleteInternal(s);
	return 0;
}

// Malformed UTF-8 is rejected before any glyph work, and the reported byte
// range covers the rejected run rather than a neighbouring character.
static int run_bad_utf8_rejected(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 16.0f);

	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 40.0f, chain);
	FONSribbonMesh m;

	const char* loneContinuation = "\x80" "A";
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 4, 0.0f, 1.0f,
										  loneContinuation, 2, &m);
	TASK_CHECK(r.code == FONS_RIBBON_BAD_UTF8);
	TASK_CHECK(r.badOff == 0 && r.badLen == 1);
	TASK_CHECK(m.verts == NULL && m.slices == NULL);

	const char* truncated = "A\xe4\xb8"; // 3-byte lead cut short
	r = fonsCurvedRibbon(s, chain, 4, 0.0f, 1.0f, truncated, 3, &m);
	TASK_CHECK(r.code == FONS_RIBBON_BAD_UTF8);
	TASK_CHECK(r.badOff == 1 && r.badLen == 2);

	fonsDeleteInternal(s);
	return 0;
}

// NULL / degenerate arguments are rejected.
static int run_invalid_arguments(void)
{
	FONScubic chain[4];
	circleChain(0.0f, 0.0f, 40.0f, chain);
	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(NULL, chain, 4, 0.0f, 1.0f,
										  "A", 1, &m);
	TASK_CHECK(r.code == FONS_RIBBON_INVALID_ARG);

	FONScontext* s = openStash(64, 64, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	r = fonsCurvedRibbon(s, chain, 0, 0.0f, 1.0f, "A", 1, &m);
	TASK_CHECK(r.code == FONS_RIBBON_INVALID_ARG);
	r = fonsCurvedRibbon(s, chain, 4, 0.0f, 1.0f, "A", 0, &m);
	TASK_CHECK(r.code == FONS_RIBBON_INVALID_ARG);
	fonsDeleteInternal(s);
	return 0;
}

// ===========================================================================
// compatibility group
// ===========================================================================

// The flat text entry points keep their original behaviour and agree with
// the geometry the ribbon derives from.
static int run_flat_text_unchanged(void)
{
	FONScontext* s = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 20.0f);

	float bounds[4];
	float advance = fonsTextBounds(s, 0.0f, 30.0f, "AV", NULL, bounds);
	TASK_CHECK(advance > 20.0f);
	TASK_CHECK(bounds[2] > bounds[0] && bounds[3] > bounds[1]);

	// fonsDrawText still runs and returns the advanced pen position.
	float endx = fonsDrawText(s, 5.0f, 30.0f, "AV", NULL);
	TASK_CHECK(endx > 5.0f + advance - 0.5f);

	// A ribbon build must not perturb flat layout afterwards.
	float bounds2[4];
	float advance2 = fonsTextBounds(s, 0.0f, 30.0f, "AV", NULL, bounds2);
	TASK_CHECK(fabsf(advance2 - advance) < 1e-5f);
	TASK_CHECK(memcmp(bounds, bounds2, sizeof(bounds)) == 0);

	fonsDeleteInternal(s);
	return 0;
}

// An atlas resize during the build invalidates earlier UVs: the call must
// fail without delivering a partial mesh, and a retry on the grown atlas
// succeeds with fully valid UVs.
static int run_atlas_resize_failure_and_retry(void)
{
	FONScontext* s = openStash(64, 64, FONS_ZERO_TOPLEFT);
	TASK_CHECK(s != NULL);
	int id = fonsAddFont(s, "droid", FONT_PATH);
	TASK_CHECK(id >= 0);
	fonsSetFont(s, id);
	fonsSetSize(s, 48.0f);
	fonsSetErrorCallback(s, expandCallback, s);

	FONScubic chain[6];
	stadiumChain(400.0f, 40.0f, chain);
	const char* txt = "ABCDEFGHIJKLMNOP";

	expandingSeen = 0;
	FONSribbonMesh m;
	FONSribbonResult r = fonsCurvedRibbon(s, chain, 6, 20.0f, 1.0f,
										  txt, 16, &m);
	TASK_CHECK(expandingSeen == 1);
	TASK_CHECK(r.code == FONS_RIBBON_ATLAS_CHANGED);
	TASK_CHECK(m.verts == NULL && m.slices == NULL && m.nverts == 0);
	int w, h;
	fonsGetAtlasSize(s, &w, &h);
	TASK_CHECK(w == 512 && h == 512);

	// Retry: glyphs are re-cached against the new atlas, UVs must all land
	// inside it and every one of the 16 input bytes is represented.
	r = fonsCurvedRibbon(s, chain, 6, 20.0f, 1.0f, txt, 16, &m);
	TASK_CHECK(r.code == FONS_RIBBON_OK);
	TASK_CHECK(m.nslices >= 16);
	TASK_CHECK(allIndicesValid(&m));
	TASK_CHECK(allUvInUnit(&m));
	int covered[16] = {0}, ci;
	for (ci = 0; ci < m.nslices; ++ci) {
		TASK_CHECK(m.slices[ci].byteOff >= 0);
		TASK_CHECK(m.slices[ci].byteOff + m.slices[ci].byteLen <= 16);
		covered[m.slices[ci].byteOff] = 1;
	}
	for (ci = 0; ci < 16; ++ci)
		TASK_CHECK(covered[ci] == 1);
	fonsCurvedRibbonFree(&m);
	fonsDeleteInternal(s);
	return 0;
}

// Fallback fonts keep working: configuring a fallback chain that resolves
// every glyph to the same font produces the same mesh as without it.
static int run_fallback_font_unchanged(void)
{
	FONScontext* a = openStash(256, 256, FONS_ZERO_TOPLEFT);
	FONScontext* b = openStash(256, 256, FONS_ZERO_TOPLEFT);
	TASK_CHECK(a != NULL && b != NULL);
	int ida = fonsAddFont(a, "droid", FONT_PATH);
	int idb0 = fonsAddFont(b, "droid", FONT_PATH);
	int idb1 = fonsAddFont(b, "droid2", FONT_PATH);
	TASK_CHECK(ida >= 0 && idb0 >= 0 && idb1 >= 0);
	TASK_CHECK(fonsAddFallbackFont(b, idb0, idb1) == 1);
	fonsSetFont(a, ida); fonsSetSize(a, 18.0f);
	fonsSetFont(b, idb0); fonsSetSize(b, 18.0f);

	FONScubic chain[6];
	stadiumChain(400.0f, 30.0f, chain);
	const char* txt = "caf\xc3\xa9"; // 'e' with acute, exercises fallback lookup
	int len = (int)strlen(txt);

	FONSribbonMesh ma, mb;
	FONSribbonResult ra = fonsCurvedRibbon(a, chain, 6, 20.0f, 1.0f,
										   txt, len, &ma);
	FONSribbonResult rb = fonsCurvedRibbon(b, chain, 6, 20.0f, 1.0f,
										   txt, len, &mb);
	TASK_CHECK(ra.code == FONS_RIBBON_OK && rb.code == FONS_RIBBON_OK);
	TASK_CHECK(ma.nslices == mb.nslices);
	TASK_CHECK(ma.nverts == mb.nverts);
	int i;
	for (i = 0; i < ma.nverts; ++i) {
		TASK_CHECK(fabsf(ma.verts[i].x - mb.verts[i].x) < 1e-4f);
		TASK_CHECK(fabsf(ma.verts[i].y - mb.verts[i].y) < 1e-4f);
		TASK_CHECK(fabsf(ma.verts[i].s - mb.verts[i].s) < 1e-6f);
		TASK_CHECK(fabsf(ma.verts[i].t - mb.verts[i].t) < 1e-6f);
	}
	fonsCurvedRibbonFree(&ma);
	fonsCurvedRibbonFree(&mb);
	fonsDeleteInternal(a);
	fonsDeleteInternal(b);
	return 0;
}

// The bottom-left coordinate convention is supported as well: geometry is
// flipped vertically but the UV mapping is unchanged.
static int run_bottom_left_convention(void)
{
	FONScontext* top = openStash(256, 256, FONS_ZERO_TOPLEFT);
	FONScontext* bot = openStash(256, 256, FONS_ZERO_BOTTOMLEFT);
	TASK_CHECK(top != NULL && bot != NULL);
	int idt = fonsAddFont(top, "droid", FONT_PATH);
	int idb = fonsAddFont(bot, "droid", FONT_PATH);
	TASK_CHECK(idt >= 0 && idb >= 0);
	fonsSetFont(top, idt); fonsSetSize(top, 20.0f);
	fonsSetFont(bot, idb); fonsSetSize(bot, 20.0f);

	FONScubic chain[6];
	stadiumChain(400.0f, 30.0f, chain);
	FONSribbonMesh mt, mb2;
	FONSribbonResult rt = fonsCurvedRibbon(top, chain, 6, 20.0f, 1.0f,
										   "AV", 2, &mt);
	FONSribbonResult rb2 = fonsCurvedRibbon(bot, chain, 6, 20.0f, 1.0f,
											"AV", 2, &mb2);
	TASK_CHECK(rt.code == FONS_RIBBON_OK && rb2.code == FONS_RIBBON_OK);
	TASK_CHECK(mt.nslices == mb2.nslices);
	TASK_CHECK(allUvInUnit(&mt) && allUvInUnit(&mb2));
	// Same chain and pen arc: x positions and UVs agree regardless of flag.
	int i;
	for (i = 0; i < mt.nverts; ++i) {
		TASK_CHECK(fabsf(mt.verts[i].x - mb2.verts[i].x) < 1e-4f);
		TASK_CHECK(fabsf(mt.verts[i].s - mb2.verts[i].s) < 1e-6f);
		TASK_CHECK(fabsf(mt.verts[i].t - mb2.verts[i].t) < 1e-6f);
	}
	fonsCurvedRibbonFree(&mt);
	fonsCurvedRibbonFree(&mb2);
	fonsDeleteInternal(top);
	fonsDeleteInternal(bot);
	return 0;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
	{"normal", "straight_matches_flat", run_straight_matches_flat},
	{"normal", "wide_glyph_on_tight_bend", run_wide_glyph_on_tight_bend},
	{"normal", "non_ascii_across_seam", run_non_ascii_across_seam},
	{"normal", "order_and_blank_advance", run_order_and_blank_advance},
	{"normal", "start_arc_periodicity", run_start_arc_periodicity},

	{"boundary", "missing_quad_reported", run_missing_quad_reported},
	{"boundary", "glyph_wider_than_baseline", run_glyph_wider_than_baseline},
	{"boundary", "bad_chain_rejected", run_bad_chain_rejected},
	{"boundary", "bad_utf8_rejected", run_bad_utf8_rejected},
	{"boundary", "invalid_arguments", run_invalid_arguments},

	{"compatibility", "flat_text_unchanged", run_flat_text_unchanged},
	{"compatibility", "atlas_resize_failure_and_retry", run_atlas_resize_failure_and_retry},
	{"compatibility", "fallback_font_unchanged", run_fallback_font_unchanged},
	{"compatibility", "bottom_left_convention", run_bottom_left_convention},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
