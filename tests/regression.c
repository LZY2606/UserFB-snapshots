/*
 * regression.c - checks for the NanoVG path nearest-point (snap) query.
 *
 * Registered through task_support/check.h with task_cases / task_case_count
 * and driven by task_support/driver.c via `bash task_support/run.sh target`.
 * Required groups: distance, transforms, lifecycle.
 *
 * The four headline scenarios requested for the snap feature:
 *   - loop_double_nearest: two equidistant local minima on a closed loop;
 *   - self_intersection_equal_distance: crossing with equal distance;
 *   - different_transforms_concat: two concatenated segments captured under
 *     different transforms;
 *   - rebuild_matches: identical path rebuilt after beginPath gives identical
 *     query results (and old ids never leak, see begin_path_resets_ids).
 */

#include "task_support/check.h"
#include "nanovg.h"

#include <math.h>
#include <string.h>

#ifndef TEST_SQRT2
#define TEST_SQRT2 1.41421356237309504880
#endif

/* ------------------------------------------------------------------ */
/* Stub renderer / context                                             */
/* ------------------------------------------------------------------ */

static int t_create(void *p) { (void)p; return 1; }
static int t_tex(void *p, int type, int w, int h, int flags, const unsigned char *data)
{ (void)p; (void)type; (void)w; (void)h; (void)flags; (void)data; return 1; }
static int t_dtex(void *p, int image) { (void)p; (void)image; return 1; }
static void t_viewport(void *p, float w, float h, float ratio)
{ (void)p; (void)w; (void)h; (void)ratio; }
static void t_flush(void *p) { (void)p; }
static void t_delete(void *p) { (void)p; }
static void t_fill(void *p, NVGpaint *paint, NVGcompositeOperationState op, NVGscissor *scissor,
                   float fringe, const float *bounds, const NVGpath *paths, int count)
{ (void)p; (void)paint; (void)op; (void)scissor; (void)fringe; (void)bounds; (void)paths; (void)count; }
static void t_stroke(void *p, NVGpaint *paint, NVGcompositeOperationState op, NVGscissor *scissor,
                     float fringe, float strokeWidth, const NVGpath *paths, int count)
{ (void)p; (void)paint; (void)op; (void)scissor; (void)fringe; (void)strokeWidth; (void)paths; (void)count; }

static NVGcontext *make_ctx(float dpr)
{
	NVGparams p;
	NVGcontext *ctx;
	memset(&p, 0, sizeof(p));
	p.edgeAntiAlias = 1;
	p.renderCreate = t_create;
	p.renderCreateTexture = t_tex;
	p.renderDeleteTexture = t_dtex;
	p.renderViewport = t_viewport;
	p.renderFlush = t_flush;
	p.renderFill = t_fill;
	p.renderStroke = t_stroke;
	p.renderDelete = t_delete;
	ctx = nvgCreateInternal(&p);
	if (ctx != NULL)
		nvgBeginFrame(ctx, 256.0f, 256.0f, dpr);
	return ctx;
}

/* ------------------------------------------------------------------ */
/* Small independent Bezier oracle (used to cross-check production)     */
/* ------------------------------------------------------------------ */

typedef struct TSeg {
	int kind;				/* 0 line, 1 quad, 2 cubic */
	int path;
	int seg;
	double p[4][2];
} TSeg;

static void bez_oracle(const double p[][2], int n, double t,
					   double *vx, double *vy, double *dx, double *dy)
{
	double q[4][2];
	double qd[3][2];
	int i, r, nd;
	for (i = 0; i <= n; ++i) { q[i][0] = p[i][0]; q[i][1] = p[i][1]; }
	for (r = 1; r <= n; ++r)
		for (i = 0; i <= n - r; ++i) {
			q[i][0] = (1.0 - t)*q[i][0] + t*q[i+1][0];
			q[i][1] = (1.0 - t)*q[i][1] + t*q[i+1][1];
		}
	*vx = q[0][0];
	*vy = q[0][1];
	if (dx == NULL || dy == NULL)
		return;
	nd = n - 1;
	for (i = 0; i < n; ++i) {
		qd[i][0] = (double)n * (p[i+1][0] - p[i][0]);
		qd[i][1] = (double)n * (p[i+1][1] - p[i][1]);
	}
	for (r = 1; r <= nd; ++r)
		for (i = 0; i <= nd - r; ++i) {
			qd[i][0] = (1.0 - t)*qd[i][0] + t*qd[i+1][0];
			qd[i][1] = (1.0 - t)*qd[i][1] + t*qd[i+1][1];
		}
	*dx = qd[0][0];
	*dy = qd[0][1];
}

/* Dense scan plus ternary refinement; independent of the production solver. */
static double seg_oracle_distance(const TSeg *s, double qx, double qy, double *out_t)
{
	int n = s->kind == 0 ? 1 : (s->kind == 1 ? 2 : 3);
	const int N = 1200;
	int i;
	double best = 1e300, bt = 0.0;
	for (i = 0; i <= N; ++i) {
		double t = (double)i / (double)N;
		double x, y, d;
		bez_oracle(s->p, n, t, &x, &y, 0, 0);
		d = hypot(x - qx, y - qy);
		if (d < best) { best = d; bt = t; }
	}
	{
		double lo = bt - 1.0/(double)N, hi = bt + 1.0/(double)N;
		int it;
		if (lo < 0.0) lo = 0.0;
		if (hi > 1.0) hi = 1.0;
		for (it = 0; it < 90; ++it) {
			double m1 = lo + (hi - lo)/3.0, m2 = hi - (hi - lo)/3.0;
			double x1, y1, x2, y2, d1, d2;
			bez_oracle(s->p, n, m1, &x1, &y1, 0, 0);
			bez_oracle(s->p, n, m2, &x2, &y2, 0, 0);
			d1 = hypot(x1 - qx, y1 - qy);
			d2 = hypot(x2 - qx, y2 - qy);
			if (d1 < d2) hi = m2; else lo = m1;
		}
		bt = (lo + hi)*0.5;
	}
	*out_t = bt;
	return best;
}

static int same_snap(const NVGPathSnap *a, const NVGPathSnap *b)
{
	return a->status == b->status &&
		a->path == b->path && a->segment == b->segment && a->command == b->command &&
		a->kind == b->kind && a->closeEdge == b->closeEdge &&
		a->tangentValid == b->tangentValid &&
		fabs((double)a->t - (double)b->t) < 1e-6 &&
		fabs((double)a->x - (double)b->x) < 1e-5 &&
		fabs((double)a->y - (double)b->y) < 1e-5 &&
		fabs((double)a->dx - (double)b->dx) < 1e-5 &&
		fabs((double)a->dy - (double)b->dy) < 1e-5 &&
		fabs((double)a->distance - (double)b->distance) < 1e-5;
}

/* ================================================================== */
/* group: distance                                                     */
/* ================================================================== */

/* Closed loop built from one symmetric cubic arch plus a detour and an
 * explicit ClosePath edge. Query (10,5) has two equal global nearest points
 * on the arch at t = 0.1782028735 and t = 0.8217971265; the tie rule must
 * return the smaller t branch. The closing edge keeps its own identity. */
static int case_loop_double_nearest(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s, miss;
	int builds = -1, nseg = -1;
	double P[4][2] = { {0,0}, {0,20}, {20,20}, {20,0} };
	double tx, x2, y2, dx2, dy2, dpartner;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgBezierTo(ctx, 0, 20, 20, 20, 20, 0);	/* path0 seg0 cmd1: the arch */
	nvgLineTo(ctx, 20, -100);					/* path0 seg1 cmd2 */
	nvgLineTo(ctx, 0, -100);					/* path0 seg2 cmd3 */
	nvgClosePath(ctx);							/* path0 seg3 cmd4: explicit edge */

	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 12, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.status == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(s.kind == NVG_SNAP_CUBIC && s.closeEdge == 0 && s.tangentValid == 1);
	TASK_CHECK(fabs((double)s.t - 0.1782028735) < 1e-4);
	TASK_CHECK(fabs((double)s.x - 1.6790135) < 1e-3);
	TASK_CHECK(fabs((double)s.y - 8.7867966) < 1e-3);
	TASK_CHECK(fabs((double)s.distance - 9.1421356) < 1e-3);
	TASK_CHECK(fabs((double)s.dx - 0.4142136) < 2e-3);
	TASK_CHECK(fabs((double)s.dy - 0.9101797) < 2e-3);
	TASK_CHECK(s.t < 0.5f);					/* smaller-t branch won the tie */

	/* The mirrored partner at t' = 1 - t is exactly equidistant. */
	tx = 1.0 - (double)s.t;
	bez_oracle(P, 3, tx, &x2, &y2, &dx2, &dy2);
	dpartner = hypot(x2 - 10.0, y2 - 5.0);
	TASK_CHECK(fabs(dpartner - (double)s.distance) < 1e-4);
	TASK_CHECK(fabs(x2 - 18.3209865) < 1e-3);
	TASK_CHECK(fabs(y2 - 8.7867966) < 1e-3);

	/* Radius below the nearest distance yields no hit. */
	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 9.0f, &miss) == NVG_SNAP_NONE);
	TASK_CHECK(miss.status == NVG_SNAP_NONE);
	TASK_CHECK(miss.path == -1 && miss.segment == -1 && miss.command == -1);

	/* Explicit ClosePath edge: distinct segment id/command and up tangent. */
	TASK_CHECK(nvgPathNearest(ctx, 0, -50, 2, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 3 && s.command == 4);
	TASK_CHECK(s.kind == NVG_SNAP_LINE && s.closeEdge == 1);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-5);
	TASK_CHECK(fabs((double)s.x) < 1e-4 && fabs((double)s.y + 50.0) < 1e-4);
	TASK_CHECK(fabs((double)s.dx) < 1e-4 && fabs((double)s.dy - 1.0) < 1e-4);

	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(nseg == 4 && builds == 1);
	nvgDeleteInternal(ctx);
	return 0;
}

/* Two sub-paths cross exactly at (5,5): equal distance 0 on both. The
 * path-first tie break must keep path 0 (the first recorded diagonal). */
static int case_self_intersection(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 10, 10);			/* path0 seg0 cmd1: y = x */
	nvgMoveTo(ctx, 0, 10);
	nvgLineTo(ctx, 10, 0);			/* path1 seg0 cmd3: y = 10 - x */

	TASK_CHECK(nvgPathNearest(ctx, 5, 5, 5, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(s.kind == NVG_SNAP_LINE && s.closeEdge == 0);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-6);
	TASK_CHECK(fabs((double)s.x - 5.0) < 1e-5 && fabs((double)s.y - 5.0) < 1e-5);
	TASK_CHECK(s.distance < 1e-5f);
	TASK_CHECK(fabs((double)s.dx - 1.0/TEST_SQRT2) < 1e-4);
	TASK_CHECK(fabs((double)s.dy - 1.0/TEST_SQRT2) < 1e-4);

	/* Slight offset projects onto the first diagonal with the right t. */
	TASK_CHECK(nvgPathNearest(ctx, 5.001f, 5.0f, 2, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.command == 1);
	TASK_CHECK(fabs((double)s.t - 0.50005) < 1e-4);
	TASK_CHECK(fabs((double)s.x - 5.0005) < 1e-3);
	TASK_CHECK(fabs((double)s.y - 5.0005) < 1e-3);
	TASK_CHECK(fabs((double)s.distance - 0.0007071) < 1e-3);

	nvgDeleteInternal(ctx);
	return 0;
}

/* Same-path tie at a shared junction: seg0 t=1 (command 1) and seg1 t=0
 * (command 2) are both at distance 0. Command order decides before t. */
static int case_tie_command_order(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 10, 10);			/* path0 seg0 cmd1, ends at junction */
	nvgLineTo(ctx, 0, 20);			/* path0 seg1 cmd2, starts at junction */

	TASK_CHECK(nvgPathNearest(ctx, 10, 10, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(s.kind == NVG_SNAP_LINE && s.closeEdge == 0);
	TASK_CHECK(fabs((double)s.t - 1.0) < 1e-6);
	TASK_CHECK(fabs((double)s.x - 10.0) < 1e-5 && fabs((double)s.y - 10.0) < 1e-5);
	TASK_CHECK(s.distance < 1e-5f);
	TASK_CHECK(fabs((double)s.dx - 1.0/TEST_SQRT2) < 1e-4);
	TASK_CHECK(fabs((double)s.dy - 1.0/TEST_SQRT2) < 1e-4);

	nvgDeleteInternal(ctx);
	return 0;
}

/* nvgQuadTo must report the quadratic's own parameter and tangent (the
 * library elevates it to a cubic internally; provenance is tracked). */
static int case_quad_parameter(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	TSeg q;
	double rt, rx, ry;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgQuadTo(ctx, 5, 10, 10, 0);	/* Q(t) = (10t, 20t(1-t)) */

	/* Query exactly at the quadratic point t = 0.3 => (3, 4.2). */
	TASK_CHECK(nvgPathNearest(ctx, 3, 4.2f, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.kind == NVG_SNAP_QUAD);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(s.tangentValid == 1);
	TASK_CHECK(fabs((double)s.t - 0.3) < 1e-4);
	TASK_CHECK(fabs((double)s.x - 3.0) < 1e-3 && fabs((double)s.y - 4.2) < 1e-3);
	TASK_CHECK(s.distance < 1e-4f);
	TASK_CHECK(fabs((double)s.dx - 0.7808688) < 2e-3);
	TASK_CHECK(fabs((double)s.dy - 0.6246950) < 2e-3);

	/* Off-curve query against the independent quadratic reference. */
	memset(&q, 0, sizeof(q));
	q.kind = 1;
	q.p[0][0] = 0; q.p[0][1] = 0;
	q.p[1][0] = 5; q.p[1][1] = 10;
	q.p[2][0] = 10; q.p[2][1] = 0;
	TASK_CHECK(nvgPathNearest(ctx, 3.2f, 5.0f, 3, &s) == NVG_SNAP_OK);
	{
		double refd = seg_oracle_distance(&q, 3.2, 5.0, &rt);
		bez_oracle(q.p, 2, rt, &rx, &ry, 0, 0);
		TASK_CHECK(fabs((double)s.distance - refd) < 1e-3);
		TASK_CHECK(fabs((double)s.t - rt) < 2e-3);
		TASK_CHECK(hypot((double)s.x - rx, (double)s.y - ry) < 2e-3);
	}

	nvgDeleteInternal(ctx);
	return 0;
}

/* Fully zero-length segments have no unit tangent; the API must return an
 * explicit degenerate status instead of a bogus direction. */
static int case_degenerate_status(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 7, 7);
	nvgLineTo(ctx, 7, 7);				/* zero-length line segment */
	TASK_CHECK(nvgPathNearest(ctx, 7, 7, 5, &s) == NVG_SNAP_DEGENERATE);
	TASK_CHECK(s.status == NVG_SNAP_DEGENERATE);
	TASK_CHECK(s.tangentValid == 0);
	TASK_CHECK(s.dx == 0.0f && s.dy == 0.0f);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1 && s.kind == NVG_SNAP_LINE);
	TASK_CHECK(fabs((double)s.x - 7.0) < 1e-6 && fabs((double)s.y - 7.0) < 1e-6);
	TASK_CHECK(s.distance < 1e-6f);

	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 1, 1);
	nvgClosePath(ctx);					/* degenerate explicit closure edge */
	TASK_CHECK(nvgPathNearest(ctx, 1, 1, 5, &s) == NVG_SNAP_DEGENERATE);
	TASK_CHECK(s.closeEdge == 1 && s.segment == 0 && s.command == 1);
	TASK_CHECK(fabs((double)s.x - 1.0) < 1e-6 && fabs((double)s.y - 1.0) < 1e-6);

	/* Argument validation. */
	TASK_CHECK(nvgPathNearest(NULL, 0, 0, 1, &s) == NVG_SNAP_BADARGS);
	TASK_CHECK(nvgPathNearest(ctx, 0, 0, -1, &s) == NVG_SNAP_BADARGS);
	TASK_CHECK(nvgPathNearest(ctx, 0, 0, 1, NULL) == NVG_SNAP_BADARGS);

	nvgDeleteInternal(ctx);
	return 0;
}

/* A cubic with an interior cusp (B'(0.5) == 0): the zero-derivative place
 * must still be found as a nearest candidate, and a limiting unit tangent is
 * returned instead of a zero vector (only fully zero-length segments are
 * reported NVG_SNAP_DEGENERATE). */
static int case_cusp_zero_derivative(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	/* P0=(0,0) P1=(0,10) P2=(5,15) P3=(-5,-5): B'(0.5)=0 and
	 * B(0.5)=(1.25,8.75); the limiting tangent is B''(0.5) ~ (-30,-90),
	 * i.e. unit direction (-1,-3)/sqrt(10). */
	TASK_CHECK(ctx != NULL);
	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgBezierTo(ctx, 0, 10, 5, 15, -5, -5);

	TASK_CHECK(nvgPathNearest(ctx, 1.25f, 8.75f, 2, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.status == NVG_SNAP_OK && s.tangentValid == 1);
	TASK_CHECK(s.kind == NVG_SNAP_CUBIC && s.path == 0 && s.segment == 0);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-4);
	TASK_CHECK(fabs((double)s.x - 1.25) < 1e-4 && fabs((double)s.y - 8.75) < 1e-4);
	TASK_CHECK(s.distance < 1e-5f);
	TASK_CHECK(fabs((double)s.dx + 1.0/sqrt(10.0)) < 2e-3);
	TASK_CHECK(fabs((double)s.dy + 3.0/sqrt(10.0)) < 2e-3);

	/* Radius zero still returns an exact on-curve hit. */
	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 100, 0);
	TASK_CHECK(nvgPathNearest(ctx, 50, 0, 0, &s) == NVG_SNAP_OK);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-6);
	TASK_CHECK(fabs((double)s.x - 50.0) < 1e-5 && fabs((double)s.y) < 1e-5);

	nvgDeleteInternal(ctx);
	return 0;
}

/* ================================================================== */
/* group: transforms                                                   */
/* ================================================================== */

/* Two concatenated segments whose explicit points are captured under two
 * different transforms; changing the CTM afterwards (and adding a reflected
 * segment) must not move the captured geometry or its tangents. */
static int case_transforms_concat(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	/* Segment A under identity: captured device geometry (0,0)-(10,0). */
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 10, 0);				/* path0 seg0 cmd1 */
	/* Change transform before adding B. B's endpoint is captured under
	 * translate(0,100); its implicit start joins A's captured end (10,0). */
	nvgTranslate(ctx, 0, 100);
	nvgLineTo(ctx, 0, 10);				/* path0 seg1 cmd2: (10,0)->(0,110) */

	TASK_CHECK(nvgPathNearest(ctx, 5, 0, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-6);
	TASK_CHECK(fabs((double)s.x - 5.0) < 1e-5 && fabs((double)s.y) < 1e-5);
	TASK_CHECK(fabs((double)s.dx - 1.0) < 1e-4 && fabs((double)s.dy) < 1e-4);

	TASK_CHECK(nvgPathNearest(ctx, 5, 55, 2, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 1 && s.command == 2);
	TASK_CHECK(s.kind == NVG_SNAP_LINE);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-6);
	TASK_CHECK(fabs((double)s.x - 5.0) < 1e-4 && fabs((double)s.y - 55.0) < 1e-4);
	TASK_CHECK(fabs((double)s.dx + 0.0905351) < 2e-3);	/* (-10,110)/|..| */
	TASK_CHECK(fabs((double)s.dy - 0.9958954) < 2e-3);

	/* Later CTM changes do not move already captured segments. */
	nvgResetTransform(ctx);
	nvgScale(ctx, -1, 1);					/* reflection for the next segment */
	TASK_CHECK(nvgPathNearest(ctx, 5, 0, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.segment == 0 && s.command == 1);
	TASK_CHECK(fabs((double)s.x - 5.0) < 1e-5 && fabs((double)s.dx - 1.0) < 1e-4);
	TASK_CHECK(nvgPathNearest(ctx, 5, 55, 2, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.segment == 1 && s.command == 2);
	TASK_CHECK(fabs((double)s.y - 55.0) < 1e-4);
	TASK_CHECK(fabs((double)s.dy - 0.9958954) < 2e-3);

	/* New segment captured under the reflected transform: tangent must be
	 * reflected in device space (increasing t runs toward -x). */
	nvgMoveTo(ctx, 0, 0);					/* path1 cmd3 -> (0,0) */
	nvgLineTo(ctx, 10, 0);					/* path1 seg0 cmd4 -> (-10,0) */
	TASK_CHECK(nvgPathNearest(ctx, -5, 0, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 1 && s.segment == 0 && s.command == 4);
	TASK_CHECK(fabs((double)s.t - 0.5) < 1e-6);
	TASK_CHECK(fabs((double)s.x + 5.0) < 1e-5 && fabs((double)s.y) < 1e-5);
	TASK_CHECK(fabs((double)s.dx + 1.0) < 1e-4 && fabs((double)s.dy) < 1e-4);

	nvgDeleteInternal(ctx);
	return 0;
}

/* The query coordinate convention is NanoVG frame (logical) units; DPR is
 * reported for caller-side conversion of physical pointer coordinates. */
static int case_dpr_convention(void)
{
	NVGcontext *ctx2 = make_ctx(2.0f);
	NVGcontext *ctx1 = make_ctx(1.0f);
	NVGPathSnap s;
	TASK_CHECK(ctx2 != NULL && ctx1 != NULL);
	TASK_CHECK(fabs(nvgDevicePixelRatio(ctx2) - 2.0f) < 1e-6f);
	TASK_CHECK(fabs(nvgDevicePixelRatio(ctx1) - 1.0f) < 1e-6f);
	TASK_CHECK(nvgDevicePixelRatio(NULL) == 1.0f);

	nvgBeginPath(ctx2);
	nvgMoveTo(ctx2, 10, 10);
	nvgLineTo(ctx2, 20, 10);				/* frame-space segment at y=10 */

	/* Frame coordinates work directly even though DPR is 2. */
	TASK_CHECK(nvgPathNearest(ctx2, 15, 10, 1, &s) == NVG_SNAP_OK);
	TASK_CHECK(fabs((double)s.x - 15.0) < 1e-4 && fabs((double)s.y - 10.0) < 1e-4);
	TASK_CHECK(fabs((double)s.dx - 1.0) < 1e-4);

	/* Raw physical-device coordinates are NOT the query space: (30,20) is
	 * far from the frame-space segment under radius 1. */
	TASK_CHECK(nvgPathNearest(ctx2, 30, 20, 1, &s) == NVG_SNAP_NONE);

	/* Caller converts physical pointer (30,20) and radius 1 by DPR 2. */
	TASK_CHECK(nvgPathNearest(ctx2, 15, 10, 0.5f, &s) == NVG_SNAP_OK);
	TASK_CHECK(fabs((double)s.x - 15.0) < 1e-4);

	nvgDeleteInternal(ctx2);
	nvgDeleteInternal(ctx1);
	return 0;
}

/* ================================================================== */
/* group: lifecycle                                                   */
/* ================================================================== */

/* The same rich path rebuilt from scratch after beginPath must produce
 * identical answers for the whole query battery, and the cached index must
 * be rebuilt (build count advances, segment count matches). */
static void build_rich_path(NVGcontext *ctx)
{
	nvgResetTransform(ctx);
	nvgBeginPath(ctx);

	/* Sub-path 0 under translate(100,100): symmetric arch + explicit close. */
	nvgTranslate(ctx, 100, 100);
	nvgMoveTo(ctx, 0, 0);
	nvgBezierTo(ctx, 0, 20, 20, 20, 20, 0);
	nvgClosePath(ctx);

	/* Sub-path 1 under scale(2,2): a quad (device controls doubled). */
	nvgResetTransform(ctx);
	nvgScale(ctx, 2, 2);
	nvgMoveTo(ctx, 0, 0);
	nvgQuadTo(ctx, 5, 10, 10, 0);
	nvgClosePath(ctx);						/* closure edge (20,0) -> (0,0) under scale 2 */

	/* Sub-path 2 under translate(0,200): plain line. */
	nvgResetTransform(ctx);
	nvgTranslate(ctx, 0, 200);
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 10, 0);
}

static int case_rebuild_matches(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap a[6], b[6];
	int builds = 0, nseg = 0, i;
	static const float qx[6] = { 110, 110, 6,   5,   100, 500 };
	static const float qy[6] = { 105, 115, 8.4f, 200, 100, 500 };
	static const float qr[6] = { 12,  1,   1,   1,   1,   2 };
	TASK_CHECK(ctx != NULL);

	build_rich_path(ctx);
	for (i = 0; i < 6; ++i)
		TASK_CHECK(nvgPathNearest(ctx, qx[i], qy[i], qr[i], &a[i]) >= NVG_SNAP_NONE);
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(builds == 1 && nseg == 5);	/* 2 + 2 + 1 segments */

	/* Spot-check the first build's answers are the intended geometry.
	 * Query 0 (110,105): the explicit close chord y=100 is distance 5 and
	 * beats the arch's double minima (~9.14), so the closure edge wins. */
	TASK_CHECK(a[0].status == NVG_SNAP_OK);
	TASK_CHECK(a[0].path == 0 && a[0].segment == 1 && a[0].command == 2);
	TASK_CHECK(a[0].kind == NVG_SNAP_LINE && a[0].closeEdge == 1);
	TASK_CHECK(fabs((double)a[0].t - 0.5) < 1e-5);
	TASK_CHECK(fabs((double)a[0].x - 110.0) < 1e-4 && fabs((double)a[0].y - 100.0) < 1e-4);
	TASK_CHECK(fabs((double)a[0].distance - 5.0) < 1e-4);
	/* Close edge runs from the arch end (120,100) back to the move (100,100). */
	TASK_CHECK(fabs((double)a[0].dx + 1.0) < 1e-4 && fabs((double)a[0].dy) < 1e-4);
	/* Query 1 hits the translated arch apex (110,115) at t = 0.5. */
	TASK_CHECK(a[1].status == NVG_SNAP_OK);
	TASK_CHECK(a[1].path == 0 && a[1].segment == 0 && a[1].command == 1);
	TASK_CHECK(a[1].kind == NVG_SNAP_CUBIC);
	TASK_CHECK(fabs((double)a[1].t - 0.5) < 1e-4);
	TASK_CHECK(fabs((double)a[1].x - 110.0) < 1e-3 && fabs((double)a[1].y - 115.0) < 1e-3);
	TASK_CHECK(a[2].kind == NVG_SNAP_QUAD);
	TASK_CHECK(fabs((double)a[2].t - 0.3) < 1e-4);
	TASK_CHECK(fabs((double)a[2].x - 6.0) < 1e-2 && fabs((double)a[2].y - 8.4) < 1e-2);
	TASK_CHECK(fabs((double)a[2].dx - 0.7808688) < 2e-3);
	TASK_CHECK(a[3].path == 2 && a[3].segment == 0 && a[3].command == 7);
	TASK_CHECK(fabs((double)a[3].x - 5.0) < 1e-4 && fabs((double)a[3].y - 200.0) < 1e-4);
	TASK_CHECK(a[5].status == NVG_SNAP_NONE);

	/* Rebuild the identical batch and compare every returned field. */
	build_rich_path(ctx);
	for (i = 0; i < 6; ++i) {
		int st = nvgPathNearest(ctx, qx[i], qy[i], qr[i], &b[i]);
		TASK_CHECK(st == a[i].status);
		TASK_CHECK(same_snap(&a[i], &b[i]));
	}
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(builds == 2 && nseg == 5);

	nvgDeleteInternal(ctx);
	return 0;
}

/* After beginPath a brand-new tiny path must not expose any id/geometry from
 * the previous batch, even with a very large radius; rebuilding the old path
 * restores its ids and answers. An empty batch answers NONE. */
static int case_begin_path_resets_ids(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	NVGPathSnap s;
	int builds = 0, nseg = 0;
	TASK_CHECK(ctx != NULL);

	/* Empty batch on a fresh context (frame begun, no path yet). */
	TASK_CHECK(nvgPathNearest(ctx, 0, 0, 10, &s) == NVG_SNAP_NONE);

	/* Batch A: the four-segment loop from the distance scenario. */
	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgBezierTo(ctx, 0, 20, 20, 20, 20, 0);
	nvgLineTo(ctx, 20, -100);
	nvgLineTo(ctx, 0, -100);
	nvgClosePath(ctx);
	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 12, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1 && s.kind == NVG_SNAP_CUBIC);
	TASK_CHECK(fabs((double)s.t - 0.1782028735) < 1e-4);
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(nseg == 4 && builds == 1);

	/* Batch B: one short line near the origin. */
	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgLineTo(ctx, 1, 0);
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(nseg == 0);				/* index invalidated, lazily rebuilt */

	/* Old hit location with a huge radius: only the new line may answer.
	 * Its numbering restarts at 0/0/1, but its geometry/kind must be B's. */
	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 1000, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1);
	TASK_CHECK(s.kind == NVG_SNAP_LINE && s.closeEdge == 0);
	TASK_CHECK(s.x >= -1e-5f && s.x <= 1.0f + 1e-5f);
	TASK_CHECK(fabs((double)s.y) < 1e-4);
	TASK_CHECK(fabs((double)s.distance - sqrt(106.0)) < 1e-3); /* to (1,0) */
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(nseg == 1 && builds == 2);

	/* Small radius at the old location misses the new path. */
	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 1, &s) == NVG_SNAP_NONE);

	/* Rebuild A: old ids/answers are back and stable. */
	nvgBeginPath(ctx);
	nvgMoveTo(ctx, 0, 0);
	nvgBezierTo(ctx, 0, 20, 20, 20, 20, 0);
	nvgLineTo(ctx, 20, -100);
	nvgLineTo(ctx, 0, -100);
	nvgClosePath(ctx);
	TASK_CHECK(nvgPathNearest(ctx, 10, 5, 12, &s) == NVG_SNAP_OK);
	TASK_CHECK(s.path == 0 && s.segment == 0 && s.command == 1 && s.kind == NVG_SNAP_CUBIC);
	TASK_CHECK(fabs((double)s.t - 0.1782028735) < 1e-4);
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(nseg == 4 && builds == 3);

	nvgDeleteInternal(ctx);
	return 0;
}

/* Repeated drag queries on the same path reuse the cached index (build count
 * stays 1); every returned result is self-consistent with the reported segment
 * parameter and device tangent. Appending commands invalidates and rebuilds. */
static int case_drag_cache_reuse(void)
{
	NVGcontext *ctx = make_ctx(1.0f);
	TSeg tab[96];
	int ntab = 0;
	int i, k, hits = 0, builds = 0, nseg = 0;
	unsigned rng = 0x12345678u;
	TASK_CHECK(ctx != NULL);

	nvgBeginPath(ctx);
	for (i = 0; i < 40; ++i) {
		float x0 = 20.0f + (float)(i % 8) * 30.0f;
		float y0 = 20.0f + (float)(i / 8) * 60.0f;
		int kind = i % 3;
		TSeg *t = &tab[ntab++];
		memset(t, 0, sizeof(*t));
		t->path = i;
		t->seg = 0;
		nvgMoveTo(ctx, x0, y0);
		t->p[0][0] = x0; t->p[0][1] = y0;
		if (kind == 0) {
			float x1 = x0 + 40.0f, y1 = y0 + (i % 2 ? 20.0f : -20.0f);
			nvgLineTo(ctx, x1, y1);
			t->kind = 0;
			t->p[1][0] = x1; t->p[1][1] = y1;
		} else if (kind == 1) {
			float cx = x0 + 20.0f, cy = y0 - 30.0f;
			float x1 = x0 + 60.0f, y1 = y0 + 10.0f;
			nvgQuadTo(ctx, cx, cy, x1, y1);
			t->kind = 1;
			t->p[1][0] = cx; t->p[1][1] = cy;
			t->p[2][0] = x1; t->p[2][1] = y1;
		} else {
			float c1x = x0 + 10.0f, c1y = y0 + 40.0f;
			float c2x = x0 + 50.0f, c2y = y0 - 40.0f;
			float x1 = x0 + 70.0f, y1 = y0;
			nvgBezierTo(ctx, c1x, c1y, c2x, c2y, x1, y1);
			t->kind = 2;
			t->p[1][0] = c1x; t->p[1][1] = c1y;
			t->p[2][0] = c2x; t->p[2][1] = c2y;
			t->p[3][0] = x1; t->p[3][1] = y1;
		}
	}

	/* 64 drag samples: query each recorded segment midpoint with a small
	 * deterministic jitter, exactly like a pointer moving during a drag. */
	for (k = 0; k < 64; ++k) {
		TSeg *src = &tab[k % 40];
		int n = src->kind == 0 ? 1 : (src->kind == 1 ? 2 : 3);
		double mx, my, mdx, mdy, qx, qy;
		NVGPathSnap s;
		int st;
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		bez_oracle(src->p, n, 0.5, &mx, &my, &mdx, &mdy);
		qx = mx + ((double)(rng & 7) - 3.5) * 0.4;
		qy = my + ((double)((rng >> 3) & 7) - 3.5) * 0.4;
		st = nvgPathNearest(ctx, (float)qx, (float)qy, 6.0f, &s);
		if (st == NVG_SNAP_OK) {
			TSeg *win = NULL;
			double px, py, dx, dy, L;
			int j;
			++hits;
			for (j = 0; j < ntab; ++j)
				if (tab[j].path == s.path && tab[j].seg == s.segment) { win = &tab[j]; break; }
			TASK_CHECK(win != NULL);
			n = win->kind == 0 ? 1 : (win->kind == 1 ? 2 : 3);
			bez_oracle(win->p, n, (double)s.t, &px, &py, &dx, &dy);
			TASK_CHECK(fabs(px - (double)s.x) < 2e-3);
			TASK_CHECK(fabs(py - (double)s.y) < 2e-3);
			TASK_CHECK(fabs(hypot(px - qx, py - qy) - (double)s.distance) < 2e-3);
			L = hypot(dx, dy);
			if (L > 1e-9 && s.tangentValid) {
				TASK_CHECK(fabs(dx/L - (double)s.dx) < 3e-3);
				TASK_CHECK(fabs(dy/L - (double)s.dy) < 3e-3);
			}
			TASK_CHECK(s.distance <= 6.0f + 1e-3f);
		} else {
			TASK_CHECK(st == NVG_SNAP_NONE || st == NVG_SNAP_DEGENERATE);
		}
	}
	TASK_CHECK(hits >= 60);
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(builds == 1 && nseg == 40);	/* index reused for every drag query */

	/* Continuing the drawing appends commands: the cached index must rebuild. */
	nvgMoveTo(ctx, 500, 500);
	nvgLineTo(ctx, 510, 500);
	{
		NVGPathSnap s;
		TASK_CHECK(nvgPathNearest(ctx, 505, 500, 1, &s) == NVG_SNAP_OK);
		/* 40 prior sub-paths each contributed a MOVETO + one segment command,
		 * so the appended MOVETO is command 80 and its line is command 81. */
		TASK_CHECK(s.path == 40 && s.segment == 0 && s.command == 81);
		TASK_CHECK(fabs((double)s.x - 505.0) < 1e-4 && fabs((double)s.y - 500.0) < 1e-4);
	}
	TASK_CHECK(nvgPathSnapInfo(ctx, &builds, &nseg) == 1);
	TASK_CHECK(builds == 2 && nseg == 41);

	nvgDeleteInternal(ctx);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Case registration per task_support/check.h                          */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "distance",   "loop_double_nearest",          case_loop_double_nearest },
	{ "distance",   "self_intersection_equal",      case_self_intersection },
	{ "distance",   "tie_command_order",            case_tie_command_order },
	{ "distance",   "quad_original_parameter",     case_quad_parameter },
	{ "distance",   "degenerate_status",            case_degenerate_status },
	{ "distance",   "cusp_zero_derivative",        case_cusp_zero_derivative },
	{ "transforms", "different_transforms_concat",  case_transforms_concat },
	{ "transforms", "dpr_coordinate_convention",    case_dpr_convention },
	{ "lifecycle",  "rebuild_matches",              case_rebuild_matches },
	{ "lifecycle",  "begin_path_resets_ids",        case_begin_path_resets_ids },
	{ "lifecycle",  "drag_cache_reuse",             case_drag_cache_reuse },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
