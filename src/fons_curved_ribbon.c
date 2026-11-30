// Curved glyph ribbon output for fontstash.
//
// Reuses the regular fontstash text iterator (scale, spacing, kerning and
// atlas coordinates) and re-maps each emitted quad onto a closed chain of
// cubic bezier segments: the pixel distance of a glyph along the straight
// baseline becomes an arc length along the curve. Each glyph is split into
// slices whose edges follow the local curve normal; uv's are interpolated
// along the original glyph rectangle so the atlas texels stay undistorted.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// Declarations first (through the public header)...
#include "fons_curved_ribbon.h"
// ...then the fontstash implementation in this translation unit.
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"

// Arc length lookup table resolution per cubic segment.
#define FONS_RIBBON_ARC_SAMPLES 32
// Max bisection depth when approximating the curved outline (per glyph span).
#define FONS_RIBBON_MAX_DEPTH 10
// Number of cached glyphs per font verified against atlas resets.
#define FONS_RIBBON_SNAPSHOT 8

typedef struct FONSribbonCurve {
	float* cum;		// nsegs*(FONS_RIBBON_ARC_SAMPLES+1) global cumulative arc lengths
	int nsegs;
	float total;
} FONSribbonCurve;

// ---------------------------------------------------------------------------
// small helpers

static int fons__ribbonGrow(void** arr, int* cap, int need, size_t size)
{
	int nc;
	void* p;
	if (need <= *cap) return 1;
	nc = *cap > 0 ? *cap : 64;
	while (nc < need) nc *= 2;
	p = realloc(*arr, (size_t)nc * size);
	if (p == NULL) return 0;
	*arr = p;
	*cap = nc;
	return 1;
}

static float fons__ribbonDist(float ax, float ay, float bx, float by)
{
	float dx = ax - bx, dy = ay - by;
	return sqrtf(dx*dx + dy*dy);
}

// ---------------------------------------------------------------------------
// utf-8 validation (strict: rejects overlong forms, surrogates, > U+10FFFF)

static int fons__ribbonValidUtf8(const char* str, const char* end, int* badOffset)
{
	const unsigned char* p = (const unsigned char*)str;
	const unsigned char* e = (const unsigned char*)end;
	while (p < e) {
		unsigned char c = p[0];
		int cont, i;
		unsigned char lo, hi;
		if (c < 0x80) { p++; continue; }
		else if (c >= 0xC2 && c <= 0xDF) { cont = 1; lo = 0x80; hi = 0xBF; }
		else if (c == 0xE0) { cont = 2; lo = 0xA0; hi = 0xBF; }
		else if (c >= 0xE1 && c <= 0xEC) { cont = 2; lo = 0x80; hi = 0xBF; }
		else if (c == 0xED) { cont = 2; lo = 0x80; hi = 0x9F; }
		else if (c >= 0xEE && c <= 0xEF) { cont = 2; lo = 0x80; hi = 0xBF; }
		else if (c == 0xF0) { cont = 3; lo = 0x90; hi = 0xBF; }
		else if (c >= 0xF1 && c <= 0xF3) { cont = 3; lo = 0x80; hi = 0xBF; }
		else if (c == 0xF4) { cont = 3; lo = 0x80; hi = 0x8F; }
		else {
			if (badOffset) *badOffset = (int)(p - (const unsigned char*)str);
			return 0;
		}
		if (p + cont >= e) {
			if (badOffset) *badOffset = (int)(p - (const unsigned char*)str);
			return 0;
		}
		if (p[1] < lo || p[1] > hi) {
			if (badOffset) *badOffset = (int)(p - (const unsigned char*)str);
			return 0;
		}
		for (i = 2; i <= cont; i++) {
			if (p[i] < 0x80 || p[i] > 0xBF) {
				if (badOffset) *badOffset = (int)(p - (const unsigned char*)str);
				return 0;
			}
		}
		p += cont + 1;
	}
	return 1;
}

// ---------------------------------------------------------------------------
// curve chain validation and arc length tables

static void fons__ribbonBezier(const FONScurveSeg* seg, float t, float* px, float* py)
{
	float mt = 1.0f - t;
	float a = mt*mt*mt, b = 3.0f*mt*mt*t, c = 3.0f*mt*t*t, d = t*t*t;
	*px = a*seg->p[0] + b*seg->p[2] + c*seg->p[4] + d*seg->p[6];
	*py = a*seg->p[1] + b*seg->p[3] + c*seg->p[5] + d*seg->p[7];
}

// Validates the chain (closed, C1, non-zero endpoint tangents) and builds the
// arc length tables. Returns 1 on success, 0 on invalid input ('badSeg'
// reports the segment at which the check failed).
static int fons__ribbonCurveBuild(const FONScurveSeg* segs, int nsegs,
								  FONSribbonCurve* curve, int* badSeg)
{
	int i, j;
	float maxc = 1.0f, eps, epsTan;
	float* cum;
	float total;

	if (segs == NULL || nsegs < 1) {
		if (badSeg) *badSeg = 0;
		return 0;
	}
	for (i = 0; i < nsegs; i++) {
		for (j = 0; j < 8; j++) {
			float v = segs[i].p[j];
			if (!isfinite(v)) {
				if (badSeg) *badSeg = i;
				return 0;
			}
			if (fabsf(v) > maxc) maxc = fabsf(v);
		}
	}
	eps = 1e-3f * maxc;
	epsTan = 1e-4f * maxc;

	for (i = 0; i < nsegs; i++) {
		const FONScurveSeg* a = &segs[i];
		const FONScurveSeg* b = &segs[(i+1) % nsegs];
		float t0x = a->p[2] - a->p[0], t0y = a->p[3] - a->p[1];
		float t1x = a->p[6] - a->p[4], t1y = a->p[7] - a->p[5];
		float n0x = b->p[2] - b->p[0], n0y = b->p[3] - b->p[1];
		float cross, dot, l1, l2;
		// Endpoint tangents of every segment must be non-zero.
		if (t0x*t0x + t0y*t0y <= epsTan*epsTan ||
			t1x*t1x + t1y*t1y <= epsTan*epsTan) {
			if (badSeg) *badSeg = i;
			return 0;
		}
		// Chain must be closed: end of 'a' meets start of 'b'.
		if (fons__ribbonDist(a->p[6], a->p[7], b->p[0], b->p[1]) > eps) {
			if (badSeg) *badSeg = (i+1) % nsegs;
			return 0;
		}
		// C1: tangent directions must agree across the joint.
		cross = t1x*n0y - t1y*n0x;
		dot = t1x*n0x + t1y*n0y;
		l1 = sqrtf(t1x*t1x + t1y*t1y);
		l2 = sqrtf(n0x*n0x + n0y*n0y);
		if (dot <= 0.0f || fabsf(cross) > 1e-2f * l1 * l2) {
			if (badSeg) *badSeg = (i+1) % nsegs;
			return 0;
		}
	}

	cum = (float*)malloc(sizeof(float) * (size_t)nsegs * (FONS_RIBBON_ARC_SAMPLES+1));
	if (cum == NULL) {
		if (badSeg) *badSeg = 0;
		return 0;
	}
	total = 0.0f;
	for (i = 0; i < nsegs; i++) {
		float px, py, lx, ly;
		fons__ribbonBezier(&segs[i], 0.0f, &lx, &ly);
		cum[i*(FONS_RIBBON_ARC_SAMPLES+1)] = total;
		for (j = 1; j <= FONS_RIBBON_ARC_SAMPLES; j++) {
			fons__ribbonBezier(&segs[i], (float)j / FONS_RIBBON_ARC_SAMPLES, &px, &py);
			total += fons__ribbonDist(lx, ly, px, py);
			cum[i*(FONS_RIBBON_ARC_SAMPLES+1) + j] = total;
			lx = px; ly = py;
		}
	}
	if (!(total > 0.0f)) {
		free(cum);
		if (badSeg) *badSeg = 0;
		return 0;
	}
	curve->cum = cum;
	curve->nsegs = nsegs;
	curve->total = total;
	return 1;
}

// Evaluates position and left normal at arc length 's' (wrapping around the
// closed chain).
static void fons__ribbonEval(const FONScurveSeg* segs, const FONSribbonCurve* curve,
							 float s, float* px, float* py, float* nx, float* ny)
{
	int n = FONS_RIBBON_ARC_SAMPLES;
	int lo, hi, seg, j;
	float local, l0, l1, f, t, mt;
	float dx, dy, len;
	const FONScurveSeg* sg;
	const float* tab;

	// Wrap into [0,total).
	s -= curve->total * floorf(s / curve->total);
	if (s >= curve->total) s = 0.0f;
	if (s < 0.0f) s = 0.0f;

	// Find segment: first whose end length >= s.
	lo = 0; hi = curve->nsegs - 1;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (curve->cum[mid*(n+1) + n] >= s) hi = mid; else lo = mid + 1;
	}
	seg = lo;
	tab = &curve->cum[seg*(n+1)];
	local = s - tab[0];

	// Find sample pair inside the segment.
	lo = 0; hi = n;
	while (lo + 1 < hi) {
		int mid = (lo + hi) / 2;
		if (tab[mid] - tab[0] <= local) lo = mid; else hi = mid;
	}
	j = lo;
	l0 = tab[j] - tab[0];
	l1 = tab[j+1] - tab[0];
	f = (l1 > l0) ? (local - l0) / (l1 - l0) : 0.0f;
	if (f < 0.0f) f = 0.0f;
	if (f > 1.0f) f = 1.0f;
	t = ((float)j + f) / (float)n;

	sg = &segs[seg];
	fons__ribbonBezier(sg, t, px, py);
	mt = 1.0f - t;
	dx = 3.0f*mt*mt*(sg->p[2]-sg->p[0]) + 6.0f*mt*t*(sg->p[4]-sg->p[2]) + 3.0f*t*t*(sg->p[6]-sg->p[4]);
	dy = 3.0f*mt*mt*(sg->p[3]-sg->p[1]) + 6.0f*mt*t*(sg->p[5]-sg->p[3]) + 3.0f*t*t*(sg->p[7]-sg->p[5]);
	len = sqrtf(dx*dx + dy*dy);
	if (len > 1e-12f) {
		*nx = -dy / len;
		*ny = dx / len;
	} else {
		*nx = 0.0f;
		*ny = 1.0f;
	}
}

// ---------------------------------------------------------------------------
// mesh building

typedef struct FONSribbonUvRun {
	int firstSlice;		// slices [firstSlice, nextRun.firstSlice) share these atlas dims
	float w, h;			// atlas size the uv's of this run were computed with
} FONSribbonUvRun;

typedef struct FONSribbonGlyph {
	float a, b;			// arc length span of the glyph quad
	float o0, o1;		// normal offsets of the quad's y0/y1 edges
	float s0, s1, t0, t1;	// atlas uv of the quad
	int utf8Offset, utf8Length;
	int glyphOrder;
} FONSribbonGlyph;

typedef struct FONSribbonBuild {
	FONSribbonMesh* mesh;
	const FONScurveSeg* segs;
	FONSribbonCurve curve;
	float tol;
	FONSribbonUvRun* runs;
	int nruns, cruns;
	int nomem;
} FONSribbonBuild;

static int fons__ribbonEmitSlice(FONSribbonBuild* b, const FONSribbonGlyph* g,
								 float u0, float u1)
{
	FONSribbonMesh* mesh = b->mesh;
	FONSribbonVertex* v;
	unsigned int* idx;
	float f0, f1, su0, su1;
	float px0, py0, nx0, ny0, px1, py1, nx1, ny1;
	int base;

	if (!fons__ribbonGrow((void**)&mesh->verts, &mesh->cverts, mesh->nverts + 4, sizeof(FONSribbonVertex)) ||
		!fons__ribbonGrow((void**)&mesh->indices, &mesh->cindices, mesh->nindices + 6, sizeof(unsigned int)) ||
		!fons__ribbonGrow((void**)&mesh->slices, &mesh->cslices, mesh->nslices + 1, sizeof(FONSribbonSlice))) {
		b->nomem = 1;
		return 0;
	}

	f0 = (u0 - g->a) / (g->b - g->a);
	f1 = (u1 - g->a) / (g->b - g->a);
	su0 = g->s0 + (g->s1 - g->s0) * f0;
	su1 = g->s0 + (g->s1 - g->s0) * f1;

	fons__ribbonEval(b->segs, &b->curve, u0, &px0, &py0, &nx0, &ny0);
	fons__ribbonEval(b->segs, &b->curve, u1, &px1, &py1, &nx1, &ny1);

	base = mesh->nverts;
	v = &mesh->verts[mesh->nverts];
	v[0].x = px0 + nx0 * g->o0; v[0].y = py0 + ny0 * g->o0; v[0].s = su0; v[0].t = g->t0;
	v[1].x = px0 + nx0 * g->o1; v[1].y = py0 + ny0 * g->o1; v[1].s = su0; v[1].t = g->t1;
	v[2].x = px1 + nx1 * g->o0; v[2].y = py1 + ny1 * g->o0; v[2].s = su1; v[2].t = g->t0;
	v[3].x = px1 + nx1 * g->o1; v[3].y = py1 + ny1 * g->o1; v[3].s = su1; v[3].t = g->t1;
	mesh->nverts += 4;

	idx = &mesh->indices[mesh->nindices];
	idx[0] = (unsigned int)base + 0; idx[1] = (unsigned int)base + 1; idx[2] = (unsigned int)base + 2;
	idx[3] = (unsigned int)base + 2; idx[4] = (unsigned int)base + 1; idx[5] = (unsigned int)base + 3;
	mesh->nindices += 6;

	mesh->slices[mesh->nslices].firstVertex = (unsigned int)base;
	mesh->slices[mesh->nslices].firstIndex = (unsigned int)(mesh->nindices - 6);
	mesh->slices[mesh->nslices].glyphOrder = (unsigned int)g->glyphOrder;
	mesh->slices[mesh->nslices].utf8Offset = (unsigned int)g->utf8Offset;
	mesh->slices[mesh->nslices].utf8Length = (unsigned int)g->utf8Length;
	mesh->nslices++;
	return 1;
}

static void fons__ribbonEmitSpan(FONSribbonBuild* b, const FONSribbonGlyph* g,
								 float u0, float u1, int depth)
{
	float total = b->curve.total;
	float seam, mid;
	float dev, d;
	float ax, ay, anx, any, bx, by, bnx, bny, mx, my, mnx, mny;
	static const float eps = 1e-6f;

	if (b->nomem) return;
	if (u1 - u0 < eps) return;

	// Split at the chain closure point so no slice straddles the period.
	seam = (floorf(u0 / total) + 1.0f) * total;
	if (seam < u1 - eps) {
		fons__ribbonEmitSpan(b, g, u0, seam, depth);
		fons__ribbonEmitSpan(b, g, seam, u1, depth);
		return;
	}

	// Deviation of the chord against the curved outline, measured on the
	// baseline and on both stroke edges.
	fons__ribbonEval(b->segs, &b->curve, u0, &ax, &ay, &anx, &any);
	fons__ribbonEval(b->segs, &b->curve, u1, &bx, &by, &bnx, &bny);
	mid = 0.5f * (u0 + u1);
	fons__ribbonEval(b->segs, &b->curve, mid, &mx, &my, &mnx, &mny);

	dev = fons__ribbonDist(mx, my, 0.5f*(ax+bx), 0.5f*(ay+by));
	d = fons__ribbonDist(mx + mnx*g->o0, my + mny*g->o0,
						 0.5f*(ax + anx*g->o0 + bx + bnx*g->o0),
						 0.5f*(ay + any*g->o0 + by + bny*g->o0));
	if (d > dev) dev = d;
	d = fons__ribbonDist(mx + mnx*g->o1, my + mny*g->o1,
						 0.5f*(ax + anx*g->o1 + bx + bnx*g->o1),
						 0.5f*(ay + any*g->o1 + by + bny*g->o1));
	if (d > dev) dev = d;

	if (dev <= b->tol || depth >= FONS_RIBBON_MAX_DEPTH) {
		fons__ribbonEmitSlice(b, g, u0, u1);
		return;
	}
	fons__ribbonEmitSpan(b, g, u0, mid, depth + 1);
	fons__ribbonEmitSpan(b, g, mid, u1, depth + 1);
}

// Notes the atlas dimensions the next slices' uv's are computed with, so a
// mid-layout atlas expansion can be repaired uniformly afterwards.
static int fons__ribbonNoteUvRun(FONSribbonBuild* b, float w, float h)
{
	FONSribbonUvRun* run;
	if (b->nruns > 0) {
		run = &b->runs[b->nruns-1];
		if (run->w == w && run->h == h) return 1;
	}
	if (!fons__ribbonGrow((void**)&b->runs, &b->cruns, b->nruns + 1, sizeof(FONSribbonUvRun))) {
		b->nomem = 1;
		return 0;
	}
	run = &b->runs[b->nruns++];
	run->firstSlice = b->mesh->nslices;
	run->w = w;
	run->h = h;
	return 1;
}

// ---------------------------------------------------------------------------
// atlas snapshot (detects resets/rebuilds that invalidate glyph positions)

typedef struct FONSribbonGlyphSnap {
	int codepoint;
	int x0, y0, x1, y1;
} FONSribbonGlyphSnap;

typedef struct FONSribbonFontSnap {
	int nglyphs;
	FONSribbonGlyphSnap glyphs[FONS_RIBBON_SNAPSHOT];
} FONSribbonFontSnap;

static FONSribbonFontSnap* fons__ribbonSnapFonts(FONScontext* stash)
{
	int i, j, n;
	FONSribbonFontSnap* snaps = (FONSribbonFontSnap*)malloc(sizeof(FONSribbonFontSnap) * (size_t)stash->nfonts);
	if (snaps == NULL) return NULL;
	for (i = 0; i < stash->nfonts; i++) {
		FONSfont* font = stash->fonts[i];
		snaps[i].nglyphs = font->nglyphs;
		n = font->nglyphs < FONS_RIBBON_SNAPSHOT ? font->nglyphs : FONS_RIBBON_SNAPSHOT;
		for (j = 0; j < n; j++) {
			snaps[i].glyphs[j].codepoint = (int)font->glyphs[j].codepoint;
			snaps[i].glyphs[j].x0 = font->glyphs[j].x0;
			snaps[i].glyphs[j].y0 = font->glyphs[j].y0;
			snaps[i].glyphs[j].x1 = font->glyphs[j].x1;
			snaps[i].glyphs[j].y1 = font->glyphs[j].y1;
		}
	}
	return snaps;
}

// Returns 1 if every snapshotted glyph is still cached at the same atlas rect.
static int fons__ribbonFontsIntact(FONScontext* stash, const FONSribbonFontSnap* snaps)
{
	int i, j, n;
	for (i = 0; i < stash->nfonts; i++) {
		FONSfont* font = stash->fonts[i];
		if (font->nglyphs < snaps[i].nglyphs) return 0;
		n = snaps[i].nglyphs < FONS_RIBBON_SNAPSHOT ? snaps[i].nglyphs : FONS_RIBBON_SNAPSHOT;
		for (j = 0; j < n; j++) {
			FONSglyph* g = &font->glyphs[j];
			if ((int)g->codepoint != snaps[i].glyphs[j].codepoint ||
				g->x0 != snaps[i].glyphs[j].x0 || g->y0 != snaps[i].glyphs[j].y0 ||
				g->x1 != snaps[i].glyphs[j].x1 || g->y1 != snaps[i].glyphs[j].y1)
				return 0;
		}
	}
	return 1;
}

// ---------------------------------------------------------------------------
// public api

void fonsRibbonMeshInit(FONSribbonMesh* mesh)
{
	if (mesh == NULL) return;
	memset(mesh, 0, sizeof(*mesh));
}

void fonsRibbonMeshFree(FONSribbonMesh* mesh)
{
	if (mesh == NULL) return;
	free(mesh->verts);
	free(mesh->indices);
	free(mesh->slices);
	memset(mesh, 0, sizeof(*mesh));
}

float fonsRibbonCurveLength(const FONScurveSeg* segs, int nsegs, int* segment)
{
	FONSribbonCurve curve;
	float total;
	if (!fons__ribbonCurveBuild(segs, nsegs, &curve, segment))
		return -1.0f;
	total = curve.total;
	free(curve.cum);
	return total;
}

int fonsCurvedRibbonText(FONScontext* stash, FONSribbonMesh* mesh,
						 float x, float y, const char* str, const char* end,
						 const FONScurveSeg* segs, int nsegs,
						 float arcOffset, float tolerance,
						 FONSribbonError* err)
{
	FONSribbonError dummy;
	FONSribbonBuild b;
	FONSribbonFontSnap* snaps = NULL;
	FONStextIter it;
	const char* estr;
	float baseX;
	int glyphOrder = 0;
	int w0 = 0, h0 = 0, wf = 0, hf = 0;
	int status = FONS_RIBBON_OK;

	if (err == NULL) err = &dummy;
	err->status = FONS_RIBBON_OK;
	err->segment = -1;
	err->utf8Offset = -1;
	err->utf8Length = 0;

	if (mesh == NULL || stash == NULL || str == NULL || segs == NULL || nsegs < 1) {
		if (err) err->status = FONS_RIBBON_ERR_ARGS;
		return FONS_RIBBON_ERR_ARGS;
	}
	// Never deliver a partial mesh: start empty, stay empty on failure.
	mesh->nverts = 0;
	mesh->nindices = 0;
	mesh->nslices = 0;

	estr = end != NULL ? end : str + strlen(str);
	if (estr < str) {
		err->status = FONS_RIBBON_ERR_ARGS;
		return err->status;
	}

	// Validate the text before touching the curve or the stash.
	{
		int bad = 0;
		if (!fons__ribbonValidUtf8(str, estr, &bad)) {
			err->status = FONS_RIBBON_ERR_UTF8;
			err->utf8Offset = bad;
			err->utf8Length = 1;
			return err->status;
		}
	}

	memset(&b, 0, sizeof(b));
	b.mesh = mesh;
	b.segs = segs;
	b.tol = tolerance > 1e-3f ? tolerance : 0.5f;

	if (!fons__ribbonCurveBuild(segs, nsegs, &b.curve, &err->segment)) {
		err->status = FONS_RIBBON_ERR_CURVE;
		return err->status;
	}

	fonsGetAtlasSize(stash, &w0, &h0);
	snaps = fons__ribbonSnapFonts(stash);
	if (snaps == NULL && stash->nfonts > 0) {
		status = FONS_RIBBON_ERR_NOMEM;
		goto done;
	}

	if (!fonsTextIterInit(stash, &it, x, y, str, estr)) {
		status = FONS_RIBBON_ERR_ARGS;
		goto done;
	}
	baseX = it.nextx;

	for (;;) {
		FONSquad q;
		FONSribbonGlyph g;
		float gw;
		// Poison the quad: fonsTextIterNext leaves it untouched when the
		// iterator produced no quad for this byte range (e.g. glyph lookup
		// failed). Never inherit the previous glyph's quad.
		q.x0 = q.y0 = q.x1 = q.y1 = q.s0 = q.t0 = q.s1 = q.t1 = NAN;
		if (!fonsTextIterNext(stash, &it, &q))
			break;
		if (isnan(q.x0)) {
			err->utf8Offset = (int)(it.str - str);
			err->utf8Length = (int)(it.next - it.str);
			status = FONS_RIBBON_ERR_NO_QUAD;
			goto done;
		}
		gw = q.x1 - q.x0;
		if (gw > 0.0f) {
			if (gw >= b.curve.total) {
				err->utf8Offset = (int)(it.str - str);
				err->utf8Length = (int)(it.next - it.str);
				status = FONS_RIBBON_ERR_GLYPH_TOO_WIDE;
				goto done;
			}
			g.a = arcOffset + (q.x0 - baseX);
			g.b = g.a + gw;
			g.o0 = q.y0 - it.y;
			g.o1 = q.y1 - it.y;
			g.s0 = q.s0; g.s1 = q.s1; g.t0 = q.t0; g.t1 = q.t1;
			g.utf8Offset = (int)(it.str - str);
			g.utf8Length = (int)(it.next - it.str);
			g.glyphOrder = glyphOrder;
			fons__ribbonNoteUvRun(&b, (float)stash->params.width, (float)stash->params.height);
			fons__ribbonEmitSpan(&b, &g, g.a, g.b, 0);
			if (b.nomem) {
				status = FONS_RIBBON_ERR_NOMEM;
				goto done;
			}
		}
		glyphOrder++;
	}

	// The result is only valid if the atlas kept its size (or only grew, in
	// which case glyph rects are unchanged and uv's can be rescaled) and no
	// previously cached glyph moved.
	fonsGetAtlasSize(stash, &wf, &hf);
	if (wf < w0 || hf < h0 || !fons__ribbonFontsIntact(stash, snaps)) {
		status = FONS_RIBBON_ERR_ATLAS_INVALID;
		goto done;
	}
	if (wf != w0 || hf != h0) {
		// Atlas grew mid-layout: uniformly repair the uv's computed with the
		// older, smaller dimensions.
		int r, si, vi, send;
		for (r = 0; r < b.nruns; r++) {
			float su = b.runs[r].w / (float)wf;
			float sv = b.runs[r].h / (float)hf;
			if (su == 1.0f && sv == 1.0f) continue;
			send = (r + 1 < b.nruns) ? b.runs[r+1].firstSlice : mesh->nslices;
			for (si = b.runs[r].firstSlice; si < send; si++) {
				unsigned int v0 = mesh->slices[si].firstVertex;
				for (vi = 0; vi < 4; vi++) {
					mesh->verts[v0 + vi].s *= su;
					mesh->verts[v0 + vi].t *= sv;
				}
			}
		}
	}

done:
	free(b.runs);
	free(b.curve.cum);
	free(snaps);
	if (status != FONS_RIBBON_OK) {
		// Failures never deliver a (possibly stale-uv) partial mesh.
		mesh->nverts = 0;
		mesh->nindices = 0;
		mesh->nslices = 0;
		err->status = status;
	}
	return status;
}
