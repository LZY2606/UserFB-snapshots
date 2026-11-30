//
// Precise convex clipping for NanoVG.
//
// When the mode is enabled, every nvgScissor() call turns the rectangle
// into a device-space convex quadrilateral evaluated through the transform
// active at call time. nvgIntersectScissor() clips the current convex
// region against that quadrilateral with an exact Sutherland-Hodgman
// intersection, so nested, rotated, mirrored or degenerate windows keep
// their true convex intersection instead of an axis aligned approximation.
// An empty intersection swallows every following draw.
//
// The clip polygon is handed to backends through renderClipMesh together
// with a coverage mesh: a solid triangle fan plus a one device-pixel wide
// outward ring fading from full to zero coverage, which gives the clip
// edge an anti-aliased transition in device pixels. Fills, strokes and
// text all go through the same path.
//
// Copyright (c) 2013 Mikko Mononen memon@inside.org
//
// This software is provided 'as-is', without any express or implied
// warranty.  In no event will the authors be held liable for any damages
// arising from the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
// 2. Altered source versions must be plainly marked as such, and must not be
//    misrepresented as being the original software.
// 3. This notice may not be removed or altered from any source distribution.
//

#include <math.h>
#include <string.h>

#include "nanovg.h"
#include "nvg_transformed_clip.h"

#define NVG_TCLIP_EPS 1e-9

static float tclip__polyArea(const float* pts, int n)
{
	float area = 0.0f;
	int i;
	for (i = 0; i < n; i++) {
		const float* a = &pts[(i % n) * 2];
		const float* b = &pts[((i + 1) % n) * 2];
		area += a[0] * b[1] - b[0] * a[1];
	}
	return area * 0.5f;
}

static void tclip__reverse(float* pts, int n)
{
	int i, j;
	for (i = 0, j = n - 1; i < j; i++, j--) {
		float tx = pts[i * 2], ty = pts[i * 2 + 1];
		pts[i * 2] = pts[j * 2];
		pts[i * 2 + 1] = pts[j * 2 + 1];
		pts[j * 2] = tx;
		pts[j * 2 + 1] = ty;
	}
}

// Makes the polygon counter clockwise (positive signed area).
static void tclip__makeCCW(float* pts, int n)
{
	if (tclip__polyArea(pts, n) < 0.0f)
		tclip__reverse(pts, n);
}

// Removes consecutive duplicate vertices, returns the new count.
static int tclip__dedup(float* pts, int n)
{
	int i, count = 0;
	for (i = 0; i < n; i++) {
		const float* p = &pts[i * 2];
		if (count > 0) {
			const float* q = &pts[(count - 1) * 2];
			float dx = p[0] - q[0], dy = p[1] - q[1];
			if (dx * dx + dy * dy <= NVG_TCLIP_EPS * NVG_TCLIP_EPS)
				continue;
		}
		pts[count * 2] = p[0];
		pts[count * 2 + 1] = p[1];
		count++;
	}
	if (count > 1) {
		float dx = pts[0] - pts[(count - 1) * 2];
		float dy = pts[1] - pts[(count - 1) * 2 + 1];
		if (dx * dx + dy * dy <= NVG_TCLIP_EPS * NVG_TCLIP_EPS)
			count--;
	}
	return count;
}

// Removes vertices lying on the straight segment between their neighbors,
// which the Sutherland-Hodgman pass can leave on partially aligned edges.
static int tclip__removeCollinear(float* pts, int n)
{
	int i = 0, removed = 1;
	if (n < 4)
		return n;
	// Repeat until a full pass removes nothing (removal changes neighbors).
	while (removed && n >= 4) {
		removed = 0;
		for (i = 0; i < n; ) {
			float* prev = &pts[((i - 1 + n) % n) * 2];
			float* cur = &pts[i * 2];
			float* next = &pts[((i + 1) % n) * 2];
			float ax = cur[0] - prev[0], ay = cur[1] - prev[1];
			float bx = next[0] - cur[0], by = next[1] - cur[1];
			float cross = ax * by - ay * bx;
			float scale = sqrtf((ax * ax + ay * ay) * (bx * bx + by * by));
			int j;
			if (scale > 0.0f && fabsf(cross) <= 1e-7f * scale) {
				// Drop cur by shifting the following vertices forward.
				for (j = i; j < n - 1; j++) {
					pts[j * 2] = pts[(j + 1) * 2];
					pts[j * 2 + 1] = pts[(j + 1) * 2 + 1];
				}
				n--;
				removed = 1;
			} else {
				i++;
			}
		}
	}
	return n;
}

// Exact intersection of two convex polygons, both CCW. Writes the CCW
// result into out and returns its vertex count, or 0 when disjoint,
// degenerate or when the result would overflow the clip vertex limit.
static int tclip__intersect(const float* subj, int sn, const float* clip, int cn,
							float* out)
{
	double in[NVG_CLIP_MAX_VERTS * 2];
	double work[NVG_CLIP_MAX_VERTS * 2];
	int n = sn, i, e;
	if (sn < 3 || cn < 3)
		return 0;
	for (i = 0; i < sn; i++) {
		in[i * 2] = subj[i * 2];
		in[i * 2 + 1] = subj[i * 2 + 1];
	}

	for (e = 0; e < cn; e++) {
		double ax = clip[(e % cn) * 2];
		double ay = clip[(e % cn) * 2 + 1];
		double bx = clip[((e + 1) % cn) * 2];
		double by = clip[((e + 1) % cn) * 2 + 1];
		double ex = bx - ax, ey = by - ay;
		int outn = 0;
		if (n < 3)
			return 0;
		for (i = 0; i < n; i++) {
			double sx = in[i * 2], sy = in[i * 2 + 1];
			double px = in[((i + 1) % n) * 2], py = in[((i + 1) % n) * 2 + 1];
			double cs = ex * (sy - ay) - ey * (sx - ax);
			double cp = ex * (py - ay) - ey * (px - ax);
			int sin = cs >= -NVG_TCLIP_EPS;
			int pin = cp >= -NVG_TCLIP_EPS;
			if (sin && pin) {
				// End point inside.
				if (outn + 1 > NVG_CLIP_MAX_VERTS) return 0;
				work[outn * 2] = px;
				work[outn * 2 + 1] = py;
				outn++;
			} else if (sin && !pin) {
				// Leaving the half plane: emit intersection.
				double t = cs / (cs - cp);
				if (outn + 1 > NVG_CLIP_MAX_VERTS) return 0;
				work[outn * 2] = sx + (px - sx) * t;
				work[outn * 2 + 1] = sy + (py - sy) * t;
				outn++;
			} else if (!sin && pin) {
				// Entering the half plane: emit intersection, then end.
				double t = cs / (cs - cp);
				if (outn + 2 > NVG_CLIP_MAX_VERTS) return 0;
				work[outn * 2] = sx + (px - sx) * t;
				work[outn * 2 + 1] = sy + (py - sy) * t;
				outn++;
				work[outn * 2] = px;
				work[outn * 2 + 1] = py;
				outn++;
			}
		}
		memcpy(in, work, (size_t)outn * 2 * sizeof(double));
		n = outn;
	}

	if (n < 3)
		return 0;
	for (i = 0; i < n; i++) {
		out[i * 2] = (float)in[i * 2];
		out[i * 2 + 1] = (float)in[i * 2 + 1];
	}
	n = tclip__dedup(out, n);
	if (n < 3)
		return 0;
	n = tclip__removeCollinear(out, n);
	if (n < 3)
		return 0;
	tclip__makeCCW(out, n);
	return n;
}

// Builds the device-space quadrilateral of a local rectangle transformed
// by xform. Returns the vertex count (4) on success, 0 for a degenerate
// (zero sized or singular) rect.
static int tclip__rectQuad(const float* xform, float x, float y, float w, float h,
						   float* quad)
{
	float det = xform[0] * xform[3] - xform[2] * xform[1];
	int i;
	static const float corners[4][2] = {
		{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}
	};
	if (w <= 0.0f || h <= 0.0f || fabsf(det) < 1e-12f)
		return 0;
	for (i = 0; i < 4; i++) {
		nvgTransformPoint(&quad[i * 2], &quad[i * 2 + 1], xform,
						  x + corners[i][0] * w, y + corners[i][1] * h);
	}
	tclip__makeCCW(quad, 4);
	return 4;
}

int nvg__tclipBuildCover(const NVGconvexClip* clip, float fringe,
						 NVGvertex* out, int maxVerts)
{
	int n, i, count = 0;
	float cx = 0.0f, cy = 0.0f;
	if (clip == NULL || clip->nverts < 3 || fringe <= 0.0f)
		return 0;
	n = clip->nverts;
	// Triangle fan over the solid interior, full coverage.
	for (i = 0; i < n; i++) {
		cx += clip->verts[i * 2];
		cy += clip->verts[i * 2 + 1];
	}
	cx /= (float)n;
	cy /= (float)n;
	if (maxVerts < 1 + 5 * n)
		return 0;
	out[count].x = cx; out[count].y = cy;
	out[count].u = 1.0f; out[count].v = 1.0f;
	count++;
	for (i = 0; i < n; i++) {
		out[count].x = clip->verts[i * 2];
		out[count].y = clip->verts[i * 2 + 1];
		out[count].u = 1.0f; out[count].v = 1.0f;
		count++;
	}
	// One fringe wide outward ring, coverage 1 on the polygon edge and
	// 0 on the outer edge. For a CCW polygon the outward normal is the
	// right hand normal of each directed edge.
	for (i = 0; i < n; i++) {
		float ax = clip->verts[i * 2], ay = clip->verts[i * 2 + 1];
		float bx = clip->verts[((i + 1) % n) * 2];
		float by = clip->verts[((i + 1) % n) * 2 + 1];
		float ex = bx - ax, ey = by - ay;
		float len = sqrtf(ex * ex + ey * ey);
		float nx, ny;
		if (len < 1e-12f)
			continue;
		nx = ey / len;
		ny = -ex / len;
		out[count].x = ax; out[count].y = ay;
		out[count].u = 1.0f; out[count].v = 1.0f;
		count++;
		out[count].x = bx; out[count].y = by;
		out[count].u = 1.0f; out[count].v = 1.0f;
		count++;
		out[count].x = ax + nx * fringe; out[count].y = ay + ny * fringe;
		out[count].u = 0.0f; out[count].v = 0.0f;
		count++;
		out[count].x = bx + nx * fringe; out[count].y = by + ny * fringe;
		out[count].u = 0.0f; out[count].v = 0.0f;
		count++;
	}
	return count;
}

static void tclip__markDirty(NVGtclipView* v)
{
	*v->dirty = 1;
	*v->emitted = 0;
}

void nvg__tclipOnBeginFrame(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	*v.dirty = 1;
	*v.emitted = 0;
}

void nvg__tclipOnRestore(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	// The restored state carries its own clip polygon; the backend copy
	// must be refreshed even when the previous state looked identical.
	tclip__markDirty(&v);
}

void nvg__tclipOnReset(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	v.clip->nverts = 0;
	*v.active = 0;
	tclip__markDirty(&v);
}

void nvg__tclipOnScissor(NVGcontext* ctx, float x, float y, float w, float h)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	if (!*v.enabled)
		return;
	v.clip->nverts = 0;
	*v.active = 1;
	if (tclip__rectQuad(v.xform, x, y, w, h, v.clip->verts))
		v.clip->nverts = 4;
	tclip__markDirty(&v);
}

void nvg__tclipOnIntersect(NVGcontext* ctx, float x, float y, float w, float h)
{
	NVGtclipView v;
	float quad[NVG_CLIP_MAX_VERTS * 2];
	float result[NVG_CLIP_MAX_VERTS * 2];
	int qn, rn;
	nvg__tclipGetView(ctx, &v);
	if (!*v.enabled)
		return;
	if (!*v.active) {
		nvg__tclipOnScissor(ctx, x, y, w, h);
		return;
	}
	qn = tclip__rectQuad(v.xform, x, y, w, h, quad);
	if (qn == 0) {
		// A degenerate window empties the intersection.
		v.clip->nverts = 0;
		tclip__markDirty(&v);
		return;
	}
	rn = tclip__intersect(v.clip->verts, v.clip->nverts, quad, qn, result);
	if (rn == 0) {
		v.clip->nverts = 0;
	} else {
		memcpy(v.clip->verts, result, (size_t)rn * 2 * sizeof(float));
		v.clip->nverts = rn;
	}
	tclip__markDirty(&v);
}

void nvg__tclipOnResetScissor(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	if (!*v.enabled)
		return;
	v.clip->nverts = 0;
	*v.active = 0;
	tclip__markDirty(&v);
}

int nvg__tclipBeforeDraw(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	if (!*v.enabled)
		return 1;
	if (!nvg__clipBackendSupported(ctx)) {
		// Backends without a clip callback still get the empty clip
		// guarantee enforced by the core draw gate.
		if (*v.active && v.clip->nverts < 3)
			return 0;
		return 1;
	}
	if (*v.dirty || !*v.emitted) {
		if (*v.active)
			nvg__clipEmitMesh(ctx, v.clip);
		else
			nvg__clipEmitMesh(ctx, NULL);
		*v.dirty = 0;
		*v.emitted = 1;
	}
	// An active but empty clip swallows the whole draw.
	if (*v.active && v.clip->nverts < 3)
		return 0;
	return 1;
}

// Public mode API ---------------------------------------------------------

void nvgEnableTransformedClip(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	if (*v.enabled)
		return;
	*v.enabled = 1;
	// The current state starts without a precise clip until the next
	// nvgScissor() call; make sure any stale backend clip is dropped.
	tclip__markDirty(&v);
}

void nvgDisableTransformedClip(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	if (!*v.enabled)
		return;
	*v.enabled = 0;
	*v.active = 0;
	v.clip->nverts = 0;
	*v.dirty = 0;
	*v.emitted = 0;
	if (nvg__clipBackendSupported(ctx))
		nvg__clipEmitMesh(ctx, NULL);
}

int nvgIsTransformedClipEnabled(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	return *v.enabled;
}

int nvgTransformedClipIsEmpty(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	return *v.enabled && *v.active && v.clip->nverts < 3;
}

void nvgResetTransformedClip(NVGcontext* ctx)
{
	NVGtclipView v;
	nvg__tclipGetView(ctx, &v);
	v.clip->nverts = 0;
	*v.active = 0;
	tclip__markDirty(&v);
}
