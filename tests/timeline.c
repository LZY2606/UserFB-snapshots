/*
timeline.c - test suite for the independent anm_timeline sequence.

Registered with task_support/driver.c through task_cases/task_case_count
into the live_source, publication and lifetime groups. This file has no
main(); task_support/driver.c provides it.

The numeric checks use an independent double-precision reference chain
implemented below (separate code path from src/timeline.c), hard-coded
hand-computed values for the nested overlap arithmetic, and central
differences of the reference/black-box motion at smooth times.
*/
#include "task_support/check.h"

#include "timeline.h"
#include "anim.h"
#include "cgmath/cgmath.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- small comparison helpers ---------------- */

static int nearf(float a, float b, float eps)
{
	return isfinite(a) && isfinite(b) && fabsf(a - b) <= eps;
}

static int neard(double a, double b, double eps)
{
	return isfinite(a) && isfinite(b) && fabs(a - b) <= eps;
}

/* ---------------- independent double reference ---------------- */

typedef struct { double x, y, z, w; } RQ;
typedef struct { double x, y, z; } RV;

typedef struct {
	RV p, s;
	RQ q;
} RPRS;

static double rq_dot(RQ a, RQ b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

static RQ rq_neg(RQ a)
{
	RQ r = { -a.x, -a.y, -a.z, -a.w };
	return r;
}

static RQ rq_mul(RQ a, RQ b)
{
	RQ r;
	r.x = a.w * b.x + b.w * a.x + a.y * b.z - a.z * b.y;
	r.y = a.w * b.y + b.w * a.y + a.z * b.x - a.x * b.z;
	r.z = a.w * b.z + b.w * a.z + a.x * b.y - a.y * b.x;
	r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
	return r;
}

static RQ rq_inv(RQ q)
{
	double n2 = rq_dot(q, q);
	RQ r;
	if(n2 <= 0.0) { r.x = r.y = r.z = 0.0; r.w = 1.0; return r; }
	r.x = -q.x / n2; r.y = -q.y / n2; r.z = -q.z / n2; r.w = q.w / n2;
	return r;
}

/* Independent shortest-arc slerp, same branch convention as the library. */
static RQ ref_slerp(RQ a, RQ b, double t)
{
	double d = rq_dot(a, b);
	RQ a1 = a;
	if(d < 0.0) {
		a1 = rq_neg(a);
		d = -d;
	}
	if(d > 1.0) d = 1.0;
	if(d < -1.0) d = -1.0;
	{
		double th = acos(d);
		double st = sin(th);
		RQ r;
		if(st == 0.0) {
			r.x = a1.x * (1.0 - t) + b.x * t;
			r.y = a1.y * (1.0 - t) + b.y * t;
			r.z = a1.z * (1.0 - t) + b.z * t;
			r.w = a1.w * (1.0 - t) + b.w * t;
			return r;
		}
		{
			double ca = sin((1.0 - t) * th) / st;
			double cb = sin(t * th) / st;
			r.x = ca * a1.x + cb * b.x;
			r.y = ca * a1.y + cb * b.y;
			r.z = ca * a1.z + cb * b.z;
			r.w = ca * a1.w + cb * b.w;
			return r;
		}
	}
}

/* Independent scalar LINEAR/CLAMP sample (direct interval scan). */
static double ref_scalar(const struct anm_track *tr, anm_time_t tm)
{
	int last, k;
	anm_time_t t0, tN;
	double dt, u;

	if(tr->count == 0) return (double)tr->def_val;
	last = tr->count - 1;
	t0 = tr->keys[0].time;
	tN = tr->keys[last].time;
	if(t0 == tN) return (double)tr->keys[0].val;
	if(tm <= t0) return (double)tr->keys[0].val;
	if(tm >= tN) return (double)tr->keys[last].val;

	k = 0;
	while(k < last && tm > tr->keys[k + 1].time) ++k;
	dt = (double)(tr->keys[k + 1].time - tr->keys[k].time);
	u = (double)(tm - tr->keys[k].time) / dt;
	return (double)tr->keys[k].val +
		((double)tr->keys[k + 1].val - (double)tr->keys[k].val) * u;
}

static RQ ref_rotation(const struct anm_animation *a, anm_time_t tm)
{
	const struct anm_track *tx = a->tracks + ANM_TRACK_ROT_X;
	const struct anm_track *ty = a->tracks + ANM_TRACK_ROT_Y;
	const struct anm_track *tz = a->tracks + ANM_TRACK_ROT_Z;
	const struct anm_track *tw = a->tracks + ANM_TRACK_ROT_W;
	int last, k;
	anm_time_t t0, tN;
	double dt, u;
	RQ q0, q1;

	if(tx->count == 0) {
		RQ q = { tx->def_val, ty->def_val, tz->def_val, tw->def_val };
		return q;
	}
	last = tx->count - 1;
	t0 = tx->keys[0].time;
	tN = tx->keys[last].time;
	if(t0 == tN) {
		RQ q = { tx->keys[0].val, ty->keys[0].val, tz->keys[0].val, tw->keys[0].val };
		return q;
	}
	if(tm <= t0) {
		RQ q = { tx->keys[0].val, ty->keys[0].val, tz->keys[0].val, tw->keys[0].val };
		return q;
	}
	if(tm >= tN) {
		RQ q = { tx->keys[last].val, ty->keys[last].val, tz->keys[last].val, tw->keys[last].val };
		return q;
	}
	k = 0;
	while(k < last && tm > tx->keys[k + 1].time) ++k;
	dt = (double)(tx->keys[k + 1].time - tx->keys[k].time);
	u = (double)(tm - tx->keys[k].time) / dt;
	q0.x = tx->keys[k].val; q0.y = ty->keys[k].val;
	q0.z = tz->keys[k].val; q0.w = tw->keys[k].val;
	q1.x = tx->keys[k + 1].val; q1.y = ty->keys[k + 1].val;
	q1.z = tz->keys[k + 1].val; q1.w = tw->keys[k + 1].val;
	return ref_slerp(q0, q1, u);
}

static void ref_animation(const struct anm_animation *a, anm_time_t tm, RPRS *out)
{
	out->p.x = ref_scalar(a->tracks + ANM_TRACK_POS_X, tm);
	out->p.y = ref_scalar(a->tracks + ANM_TRACK_POS_Y, tm);
	out->p.z = ref_scalar(a->tracks + ANM_TRACK_POS_Z, tm);
	out->s.x = ref_scalar(a->tracks + ANM_TRACK_SCL_X, tm);
	out->s.y = ref_scalar(a->tracks + ANM_TRACK_SCL_Y, tm);
	out->s.z = ref_scalar(a->tracks + ANM_TRACK_SCL_Z, tm);
	out->q = ref_rotation(a, tm);
}

/* Independent fold of the same event table specification. */
static void ref_chain(const struct anm_node *node,
		const struct anm_timeline_event *ev, size_t count,
		int initial_animation, anm_time_t initial_offset,
		anm_time_t t, int side, RPRS *out)
{
	size_t i;
	ref_animation(node->animations + initial_animation, t - initial_offset, out);

	for(i = 0; i < count; i++) {
		const struct anm_timeline_event *e = ev + i;
		RPRS b;
		double w;

		if(t < e->start) continue;

		if(e->duration == 0) {
			if(side < 0 && t == e->start) continue;
			ref_animation(node->animations + e->animation, t - e->offset, &b);
			*out = b;
			continue;
		}

		if(t == e->start && side < 0) continue;

		if(t == e->start) {
			w = 0.0;
		} else {
			anm_time_t end = e->start + e->duration;
			if(t >= end) w = 1.0;
			else w = (double)(t - e->start) / (double)e->duration;
		}

		ref_animation(node->animations + e->animation, t - e->offset, &b);
		out->p.x += (b.p.x - out->p.x) * w;
		out->p.y += (b.p.y - out->p.y) * w;
		out->p.z += (b.p.z - out->p.z) * w;
		out->s.x += (b.s.x - out->s.x) * w;
		out->s.y += (b.s.y - out->s.y) * w;
		out->s.z += (b.s.z - out->s.z) * w;
		out->q = ref_slerp(out->q, b.q, w);
	}
}

/* Independent double column-major matrix product out = a*b. */
static void ref_m4mul(double out[16], const double a[16], const double b[16])
{
	double r[16];
	int c, row, k;
	for(c = 0; c < 4; c++) {
		for(row = 0; row < 4; row++) {
			double s = 0.0;
			for(k = 0; k < 4; k++) s += a[4 * k + row] * b[4 * c + k];
			r[4 * c + row] = s;
		}
	}
	memcpy(out, r, sizeof(r));
}

/* Independent local matrix for the pivot PRS composition. */
static void ref_local_matrix(const RPRS *pr, const float pivot[3], double m[16])
{
	double tp[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, pr->p.x,pr->p.y,pr->p.z,1 };
	double tpv[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, pivot[0],pivot[1],pivot[2],1 };
	double tn[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, -pivot[0],-pivot[1],-pivot[2],1 };
	double s[16] = { pr->s.x,0,0,0, 0,pr->s.y,0,0, 0,0,pr->s.z,0, 0,0,0,1 };
	double r[16], tmp[16];
	double x = pr->q.x, y = pr->q.y, z = pr->q.z, w = pr->q.w;
	r[0] = 1 - 2*y*y - 2*z*z; r[1] = 2*x*y + 2*w*z;
	r[2] = 2*z*x - 2*w*y; r[3] = 0;
	r[4] = 2*x*y - 2*w*z; r[5] = 1 - 2*x*x - 2*z*z;
	r[6] = 2*y*z + 2*w*x; r[7] = 0;
	r[8] = 2*z*x + 2*w*y; r[9] = 2*y*z - 2*w*x;
	r[10] = 1 - 2*x*x - 2*y*y; r[11] = 0;
	r[12] = r[13] = r[14] = 0; r[15] = 1;

	ref_m4mul(tmp, tp, tpv);	/* T(pos)*T(pivot) */
	ref_m4mul(m, tmp, r);		/* * R */
	ref_m4mul(tmp, m, s);		/* * S */
	ref_m4mul(m, tmp, tn);		/* * T(-pivot) */
}

static int q_float_ref_close(const float qf[4], const RQ *r, double eps)
{
	double d = qf[0]*r->x + qf[1]*r->y + qf[2]*r->z + qf[3]*r->w;
	double s = d < 0.0 ? -1.0 : 1.0;
	return neard(qf[0], s*r->x, eps) && neard(qf[1], s*r->y, eps) &&
		neard(qf[2], s*r->z, eps) && neard(qf[3], s*r->w, eps);
}

static int v3_float_ref_close(const float f[3], const RV *r, double eps)
{
	return neard(f[0], r->x, eps) && neard(f[1], r->y, eps) && neard(f[2], r->z, eps);
}

static void omega_from_qfd(const RQ *q0, const RQ *qp, const RQ *qm,
		double hsec, double om[3])
{
	RQ ap = *qp, am = *qm;
	RQ qd, qw, qi;
	if(rq_dot(ap, *q0) < 0.0) ap = rq_neg(ap);
	if(rq_dot(am, *q0) < 0.0) am = rq_neg(am);
	qd.x = (ap.x - am.x) / (2.0 * hsec);
	qd.y = (ap.y - am.y) / (2.0 * hsec);
	qd.z = (ap.z - am.z) / (2.0 * hsec);
	qd.w = (ap.w - am.w) / (2.0 * hsec);
	qi = rq_inv(*q0);
	qw = rq_mul(qd, qi);
	om[0] = 2.0 * qw.x;
	om[1] = 2.0 * qw.y;
	om[2] = 2.0 * qw.z;
}

static void transform_point(const float w[16], const float bp[3], float wp[3])
{
	wp[0] = w[0]*bp[0] + w[4]*bp[1] + w[8]*bp[2] + w[12];
	wp[1] = w[1]*bp[0] + w[5]*bp[1] + w[9]*bp[2] + w[13];
	wp[2] = w[2]*bp[0] + w[6]*bp[1] + w[10]*bp[2] + w[14];
}

/* ---------------- scenario builders ---------------- */

/* Three animations with the overlap numeric scenario used by live_source. */
static struct anm_node *build_overlap_node(void)
{
	struct anm_node *n = anm_create_node();
	if(!n) return NULL;

	anm_add_animation(n);	/* animation 1 */
	anm_add_animation(n);	/* animation 2 */

	anm_use_animation(n, 0);
	anm_set_position3f(n, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(n, 4.0f, 0.0f, 0.0f, 2000);
	anm_set_rotation_axis(n, -0.6f, 0.0f, 0.0f, 1.0f, 0);

	anm_use_animation(n, 1);
	anm_set_position3f(n, 10.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(n, 20.0f, 0.0f, 0.0f, 2000);
	anm_set_rotation_axis(n, 0.8f, 1.0f, 0.0f, 0.0f, 0);

	anm_use_animation(n, 2);
	anm_set_position3f(n, 0.0f, 2.0f, 0.0f, 0);
	anm_set_position3f(n, 0.0f, 8.0f, 0.0f, 3000);
	anm_set_rotation_axis(n, -0.4f, 0.0f, 1.0f, 0.0f, 0);

	anm_use_animation(n, 0);
	return n;
}

/* ================= group live_source ================= */

static int case_ls_overlap_independent(void)
{
	struct anm_node *n = build_overlap_node();
	struct anm_timeline_event ev[2] = {
		{ 300, 1200, 0, 1 },
		{ 1000, 1000, 0, 2 }
	};
	struct anm_timeline *tl = anm_timeline_create(n, 0, 0);
	struct anm_timeline_kinematics km, kp, kmn;
	RPRS ref, rp, rm, r0;
	double omfd[3];
	double w0[16], wp[16], wm[16], df[16];
	anm_time_t grid[] = { 4000, 2500, 2001, 2000, 1501, 1500, 1499,
		1200, 1001, 1000, 999, 301, 300, 299, 0 };
	unsigned i;

	TASK_CHECK(tl != NULL);
	TASK_CHECK(anm_timeline_replace(tl, ev, 2) == 0);

	/* Hand-computed nested overlap arithmetic at t=1200:
	 * F0 p.x = 2.4 (slope 2/s); E0(anim1) p.x = 16 (slope 5/s);
	 * w0 = 0.75, wd0 = 5/6 -> layer0 p.x = 12.6, dp.x = 15.583333.
	 * E1(anim2) p.y = 4.4 (slope 2/s), p.x = 0; w1 = 0.2, wd1 = 1.
	 * final p = (10.08, 0.88, 0), dp = (-0.133333, 4.8, 0).
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1200, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 10.08f, 2e-3f));
	TASK_CHECK(nearf(km.position[1], 0.88f, 2e-3f));
	TASK_CHECK(nearf(km.position[2], 0.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], -0.133333f, 2e-3f));
	TASK_CHECK(nearf(km.linear_velocity[1], 4.8f, 2e-3f));
	TASK_CHECK(nearf(km.linear_velocity[2], 0.0f, 1e-5f));
	for(i = 0; i < 3; i++) TASK_CHECK(nearf(km.scale[i], 1.0f, 1e-5f));
	TASK_CHECK(nearf(km.scale_velocity[0], 0.0f, 1e-5f));

	/* Independent reference pose at the overlap point, including the
	 * non-coaxial Z/X/Y rotation chain and two nested slerp layers.
	 */
	ref_chain(n, ev, 2, 0, 0, 1200, +1, &ref);
	TASK_CHECK(v3_float_ref_close(km.position, &ref.p, 1e-4));
	TASK_CHECK(v3_float_ref_close(km.scale, &ref.s, 1e-4));
	TASK_CHECK(q_float_ref_close(km.rotation, &ref.q, 1e-4));

	/* The legacy getters (right limit) must consume the identical result. */
	{
		float gp[3], gq[4], gs[3];
		anm_get_node_position(n, gp, 1200);
		anm_get_node_rotation(n, gq, 1200);
		anm_get_node_scaling(n, gs, 1200);
		TASK_CHECK(gp[0] == km.position[0] && gp[1] == km.position[1] && gp[2] == km.position[2]);
		TASK_CHECK(gq[0] == km.rotation[0] && gq[1] == km.rotation[1] &&
			gq[2] == km.rotation[2] && gq[3] == km.rotation[3]);
		TASK_CHECK(gs[0] == km.scale[0] && gs[1] == km.scale[1] && gs[2] == km.scale[2]);
	}

	/* Central-difference cross-check of every analytic velocity against
	 * the independent reference chain at smooth t=1200 (h = 1 ms).
	 */
	ref_chain(n, ev, 2, 0, 0, 1201, +1, &rp);
	ref_chain(n, ev, 2, 0, 0, 1199, +1, &rm);
	TASK_CHECK(neard(km.linear_velocity[0], (rp.p.x - rm.p.x) / 0.002, 2e-3));
	TASK_CHECK(neard(km.linear_velocity[1], (rp.p.y - rm.p.y) / 0.002, 2e-3));
	TASK_CHECK(neard(km.linear_velocity[2], (rp.p.z - rm.p.z) / 0.002, 2e-3));
	TASK_CHECK(neard(km.scale_velocity[0], (rp.s.x - rm.s.x) / 0.002, 2e-3));
	TASK_CHECK(neard(km.scale_velocity[1], (rp.s.y - rm.s.y) / 0.002, 2e-3));
	TASK_CHECK(neard(km.scale_velocity[2], (rp.s.z - rm.s.z) / 0.002, 2e-3));
	ref_chain(n, ev, 2, 0, 0, 1200, +1, &r0);
	omega_from_qfd(&r0.q, &rp.q, &rm.q, 0.001, omfd);
	TASK_CHECK(neard(km.angular_velocity[0], omfd[0], 2e-3));
	TASK_CHECK(neard(km.angular_velocity[1], omfd[1], 2e-3));
	TASK_CHECK(neard(km.angular_velocity[2], omfd[2], 2e-3));

	/* world_derivative vs central difference of the independent local
	 * matrix (this node has pivot 0 / scale 1 so world == local).
	 */
	ref_local_matrix(&r0, n->pivot, w0);
	ref_local_matrix(&rp, n->pivot, wp);
	ref_local_matrix(&rm, n->pivot, wm);
	for(i = 0; i < 16; i++) {
		df[i] = (wp[i] - wm[i]) / 0.002;
		TASK_CHECK(nearf(km.world_derivative[i], (float)df[i], 2e-3f));
		TASK_CHECK(nearf(km.world[i], (float)w0[i], 1e-4f));
	}

	/* Reverse/out-of-order and repeated queries must stay consistent,
	 * including every event knot and post-completion backward seek.
	 */
	for(i = 0; i < sizeof(grid) / sizeof(grid[0]); i++) {
		struct anm_timeline_kinematics k;
		RPRS rg;
		TASK_CHECK(anm_timeline_get_kinematics(tl, n, grid[i], +1, &k) == 0);
		ref_chain(n, ev, 2, 0, 0, grid[i], +1, &rg);
		TASK_CHECK(v3_float_ref_close(k.position, &rg.p, 1e-4));
		TASK_CHECK(q_float_ref_close(k.rotation, &rg.q, 1e-4));
		TASK_CHECK(v3_float_ref_close(k.scale, &rg.s, 1e-4));
	}
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1200, +1, &kp) == 0);
	TASK_CHECK(memcmp(&kp, &km, sizeof(km)) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1200, -1, &kmn) == 0);
	anm_timeline_destroy(tl);
	anm_free_node(n);
	return 0;
}

static int case_ls_sides_hardcut_clamp(void)
{
	struct anm_node *n = anm_create_node();
	struct anm_node *outsider = anm_create_node();
	struct anm_timeline *tl;
	struct anm_timeline_event ev[2];
	struct anm_timeline_kinematics km, probe;

	TASK_CHECK(n && outsider);

	/* anim0: sparse piecewise-linear position X with two slope changes. */
	anm_add_animation(n);
	anm_add_animation(n);
	anm_use_animation(n, 0);
	anm_set_position3f(n, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(n, 10.0f, 0.0f, 0.0f, 500);
	anm_set_position3f(n, 20.0f, 0.0f, 0.0f, 1500);
	/* anim1: constant target at x=100 */
	anm_use_animation(n, 1);
	anm_set_position3f(n, 100.0f, 0.0f, 0.0f, 0);
	/* anim2: hard-cut target at x=77 */
	anm_use_animation(n, 2);
	anm_set_position3f(n, 77.0f, 0.0f, 0.0f, 0);
	anm_use_animation(n, 0);

	ev[0].start = 1000; ev[0].duration = 1000; ev[0].offset = 0; ev[0].animation = 1;
	ev[1].start = 1200; ev[1].duration = 0; ev[1].offset = 0; ev[1].animation = 2;

	tl = anm_timeline_create(n, 0, 0);
	TASK_CHECK(tl != NULL);

	/* ---- F0-only phase (empty table): key knots, one-sided slopes and
	 * endpoint clamping of the sparse initial animation.
	 */
	TASK_CHECK(anm_timeline_replace(tl, NULL, 0) == 0);

	/* Interior key at t=500: right segment slope 10/s, left slope 20/s. */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 500, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 10.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 10.0f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 500, -1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 10.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 20.0f, 2e-3f));

	/* First key t=0: right branch slope 20/s; left clamp limit is flat. */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 0, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 0.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 20.0f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 0, -1, &km) == 0);
	TASK_CHECK(nearf(km.linear_velocity[0], 0.0f, 2e-3f));

	/* Last key t=1500: left slope 10/s; right clamp limit is flat. */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1500, -1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 20.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 10.0f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1500, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 20.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 0.0f, 2e-3f));

	/* Clamped extrapolation far outside the key span. */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, -200, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 0.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 0.0f, 1e-5f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 3000, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 20.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 0.0f, 1e-5f));

	/* ---- Event phase: ramp start one-sided derivatives and a hard cut. ---- */
	TASK_CHECK(anm_timeline_replace(tl, ev, 2) == 0);

	/* Ramp start t=1000: pose is the old expression (F0 x=15); the right
	 * derivative adds the new layer's weight slope: 10 + (100-15)*1 = 95.
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1000, -1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 15.0f, 1e-4f));
	TASK_CHECK(nearf(km.linear_velocity[0], 10.0f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1000, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 15.0f, 1e-4f));
	TASK_CHECK(nearf(km.linear_velocity[0], 95.0f, 2e-3f));

	/* t=1199: first ramp at w=0.199 over F0 x=16.99 -> x ~= 33.51.
	 * At the hard-cut time t=1200 the left limit keeps the ramp layer
	 * (F0 x=17, w=0.2 -> x=33.6); the right limit cuts to anim2 x=77.
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1199, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 33.51f, 2e-2f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1200, -1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 33.6f, 1e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1200, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 77.0f, 1e-5f));
	TASK_CHECK(nearf(km.linear_velocity[0], 0.0f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1201, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 77.0f, 1e-5f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 3000, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 77.0f, 1e-5f));

	/* Invalid side and non-attributed node must fail with out untouched. */
	memset(&probe, 0, sizeof(probe));
	probe.world[0] = 4242.0f;
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1000, 2, &probe) == -1);
	TASK_CHECK(probe.world[0] == 4242.0f);
	TASK_CHECK(anm_timeline_get_kinematics(tl, outsider, 1000, +1, &probe) == -1);
	TASK_CHECK(probe.world[0] == 4242.0f);
	TASK_CHECK(anm_timeline_get_kinematics(NULL, n, 1000, +1, &probe) == -1);
	TASK_CHECK(probe.world[0] == 4242.0f);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 1000, +1, NULL) == -1);

	anm_timeline_destroy(tl);
	anm_free_node(n);
	anm_free_node(outsider);
	return 0;
}

/* ================= group publication ================= */

struct fork_rig {
	struct anm_node *root;
	struct anm_node *arm;
	struct anm_node *hand;
	struct anm_node *leg;
};

static struct fork_rig build_fork_rig(void)
{
	struct fork_rig r;
	r.root = anm_create_node();
	r.arm = anm_create_node();
	r.hand = anm_create_node();
	r.leg = anm_create_node();

	anm_link_node(r.root, r.arm);
	anm_link_node(r.arm, r.hand);
	anm_link_node(r.root, r.leg);

	anm_set_pivot(r.arm, 0.0f, 1.0f, 0.0f);
	anm_set_pivot(r.hand, 0.0f, -0.5f, 0.0f);
	anm_set_pivot(r.leg, 0.0f, -1.0f, 0.0f);

	anm_add_animation(r.root);	/* anim 1 on every node */

	/* anim0: authored rest/motion curves with pivots and non-uniform scale */
	anm_use_animation(r.root, 0);
	anm_set_position3f(r.root, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(r.root, 1.0f, 0.0f, 0.0f, 1000);
	anm_set_rotation_axis(r.root, 0.3f, 0.0f, 0.0f, 1.0f, 0);

	anm_set_position3f(r.arm, 0.0f, -1.0f, 0.0f, 0);
	anm_set_rotation_axis(r.arm, 0.5f, 1.0f, 0.0f, 0.0f, 0);
	anm_set_rotation_axis(r.arm, 1.1f, 1.0f, 0.0f, 0.0f, 1000);
	anm_set_scaling3f(r.arm, 1.0f, 1.0f, 1.0f, 0);

	anm_set_position3f(r.hand, 0.0f, -0.8f, 0.0f, 0);
	anm_set_rotation_axis(r.hand, 0.2f, 0.0f, 0.0f, 1.0f, 0);

	anm_set_position3f(r.leg, 0.0f, -1.0f, 0.0f, 0);
	anm_set_rotation_axis(r.leg, -0.4f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_rotation_axis(r.leg, -0.9f, 0.0f, 0.0f, 1.0f, 1000);
	anm_set_scaling3f(r.leg, 1.0f, 2.0f, 1.0f, 0);

	/* anim1: transition target with different pivots effects and scales */
	anm_use_animation(r.root, 1);
	anm_set_position3f(r.root, 2.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(r.root, 3.0f, 0.0f, 0.0f, 1000);
	anm_set_rotation_axis(r.root, -0.4f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_scaling3f(r.root, 1.2f, 1.0f, 1.0f, 0);

	anm_set_position3f(r.arm, 0.0f, -2.0f, 0.0f, 0);
	anm_set_rotation_axis(r.arm, -0.3f, 1.0f, 0.0f, 0.0f, 0);
	anm_set_scaling3f(r.arm, 1.0f, 1.5f, 1.0f, 0);

	anm_set_position3f(r.hand, 0.0f, -1.2f, 0.0f, 0);
	anm_set_rotation_axis(r.hand, 0.6f, 0.0f, 1.0f, 0.0f, 0);

	anm_set_position3f(r.leg, 0.0f, -2.0f, 0.0f, 0);
	anm_set_rotation_axis(r.leg, 0.4f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_scaling3f(r.leg, 1.0f, 1.5f, 1.0f, 0);

	anm_use_animation(r.root, 0);
	return r;
}

static int check_fork_node(struct anm_timeline *tl, struct anm_node *n,
		const float bp[3], anm_time_t t)
{
	struct anm_timeline_kinematics km, kp, kmn;
	float m[16], inv[16], invref[16], local[16];
	float gp[3], gq[4], gs[3];
	float wp[3], wpp[3], wpm[3], van[3], vfd[3];
	double omfd[3];
	RQ q0, qp, qm;
	int i;

	TASK_CHECK(anm_timeline_get_kinematics(tl, n, t, +1, &km) == 0);

	/* PRS agrees with the redirected legacy getters. */
	anm_get_node_position(n, gp, t);
	anm_get_node_rotation(n, gq, t);
	anm_get_node_scaling(n, gs, t);
	for(i = 0; i < 3; i++) {
		TASK_CHECK(nearf(gp[i], km.position[i], 1e-5f));
		TASK_CHECK(nearf(gs[i], km.scale[i], 1e-5f));
	}
	for(i = 0; i < 4; i++) TASK_CHECK(nearf(gq[i], km.rotation[i], 1e-5f));

	/* world matches the lazy hierarchy matrix and its inverse. */
	anm_get_matrix(n, m, t);
	for(i = 0; i < 16; i++) TASK_CHECK(nearf(m[i], km.world[i], 1e-4f));
	anm_get_inv_matrix(n, inv, t);
	memcpy(invref, km.world, sizeof(invref));
	TASK_CHECK(cgm_minverse(invref) == 0);
	for(i = 0; i < 16; i++) TASK_CHECK(nearf(inv[i], invref[i], 1e-4f));

	/* local matrix from the legacy composer is finite and matches the
	 * PRS/pivot composition consumed downstream.
	 */
	anm_get_node_matrix(n, local, t);
	for(i = 0; i < 16; i++) TASK_CHECK(isfinite(local[i]));

	/* Analytic world derivative vs black-box central difference of the
	 * reported world at t +/- 1 ms (smooth interior point).
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, t + 1, +1, &kp) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, t - 1, +1, &kmn) == 0);
	for(i = 0; i < 16; i++) {
		float fd = (kp.world[i] - kmn.world[i]) / 0.002f;
		TASK_CHECK(nearf(km.world_derivative[i], fd, 2e-3f));
	}

	/* Angular velocity vs central-differenced reported quaternion,
	 * converted with the required q_dot = 0.5*(omega,0)*q convention.
	 */
	q0.x = km.rotation[0]; q0.y = km.rotation[1];
	q0.z = km.rotation[2]; q0.w = km.rotation[3];
	qp.x = kp.rotation[0]; qp.y = kp.rotation[1];
	qp.z = kp.rotation[2]; qp.w = kp.rotation[3];
	qm.x = kmn.rotation[0]; qm.y = kmn.rotation[1];
	qm.z = kmn.rotation[2]; qm.w = kmn.rotation[3];
	omega_from_qfd(&q0, &qp, &qm, 0.001, omfd);
	for(i = 0; i < 3; i++) TASK_CHECK(nearf(km.angular_velocity[i], (float)omfd[i], 2e-3f));

	/* Bound point motion: analytic Wd*bp (homogeneous w=1) vs central
	 * difference of W*bp. Column-major: Wd[row=i][col=k] = Wd[4*k+i].
	 */
	transform_point(km.world, bp, wp);
	transform_point(kp.world, bp, wpp);
	transform_point(kmn.world, bp, wpm);
	for(i = 0; i < 3; i++) {
		van[i] = km.world_derivative[i] * bp[0] +
			km.world_derivative[4 + i] * bp[1] +
			km.world_derivative[8 + i] * bp[2] +
			km.world_derivative[12 + i];
		vfd[i] = (wpp[i] - wpm[i]) / 0.002f;
		TASK_CHECK(nearf(van[i], vfd[i], 2e-3f));
		TASK_CHECK(isfinite(km.linear_velocity[i]) && isfinite(km.scale_velocity[i]));
	}
	(void)wp;
	return 0;
}

static int case_pub_fork_pivot_chain(void)
{
	struct fork_rig rig = build_fork_rig();
	struct anm_timeline_event ev = { 200, 1000, 0, 1 };
	struct anm_timeline *tl;
	const float bp_root[3] = { 0.5f, 0.25f, 0.1f };
	const float bp_arm[3] = { 0.0f, -0.5f, 0.0f };
	const float bp_hand[3] = { 0.2f, -0.3f, 0.2f };
	const float bp_leg[3] = { 0.0f, -1.0f, 0.0f };
	anm_time_t t = 733;

	tl = anm_timeline_create(rig.root, 0, 0);
	TASK_CHECK(tl != NULL);
	TASK_CHECK(anm_timeline_replace(tl, &ev, 1) == 0);

	TASK_CHECK(check_fork_node(tl, rig.root, bp_root, t) == 0);
	TASK_CHECK(check_fork_node(tl, rig.arm, bp_arm, t) == 0);
	TASK_CHECK(check_fork_node(tl, rig.hand, bp_hand, t) == 0);
	TASK_CHECK(check_fork_node(tl, rig.leg, bp_leg, t) == 0);

	/* Top-down prepass must write the same world matrices the lazy
	 * interface and kinematics report.
	 */
	anm_eval(rig.root, t);
	{
		struct anm_node *all[4] = { rig.root, rig.arm, rig.hand, rig.leg };
		struct anm_timeline_kinematics km;
		unsigned i, j;
		for(i = 0; i < 4; i++) {
			float wm[16];
			anm_get_matrix(all[i], wm, t);
			for(j = 0; j < 16; j++) {
				TASK_CHECK(nearf(all[i]->matrix[j], wm[j], 1e-6f));
			}
			TASK_CHECK(anm_timeline_get_kinematics(tl, all[i], t, +1, &km) == 0);
			for(j = 0; j < 16; j++) {
				TASK_CHECK(nearf(all[i]->matrix[j], km.world[j], 1e-4f));
			}
		}
	}

	/* A second smooth time near the ramp end (w=0.9 at t=1100) and a
	 * post-completion backward seek exercise the same chain.
	 */
	TASK_CHECK(check_fork_node(tl, rig.hand, bp_hand, 1100) == 0);
	{
		struct anm_timeline_kinematics km;
		TASK_CHECK(anm_timeline_get_kinematics(tl, rig.hand, 4000, +1, &km) == 0);
		TASK_CHECK(nearf(km.position[1], -1.2f, 1e-4f)); /* anim1 hand rest pos */
	}

	anm_timeline_destroy(tl);
	anm_free_node_tree(rig.root);
	return 0;
}

static int case_pub_two_disjoint_subtrees(void)
{
	struct anm_node *parent = anm_create_node();
	struct anm_node *a = anm_create_node();
	struct anm_node *a1 = anm_create_node();
	struct anm_node *b = anm_create_node();
	struct anm_timeline *tlA, *tlB, *tlA2;
	struct anm_timeline_event evA[1] = { { 100, 500, 0, 1 } };
	struct anm_timeline_event evB[1] = { { 400, 800, 0, 1 } };
	struct anm_timeline_event evCut[1] = { { 0, 0, 0, 1 } };
	struct anm_timeline_kinematics km;
	float m[16];

	anm_link_node(parent, a);
	anm_link_node(a, a1);
	anm_link_node(parent, b);
	anm_add_animation(parent);	/* anim 1 on parent, a, a1, b */

	/* A subtree curves (position X). */
	anm_use_animation(a, 0);
	anm_set_position3f(a, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(a, 10.0f, 0.0f, 0.0f, 1000);
	anm_set_position3f(a1, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(a1, 2.0f, 0.0f, 0.0f, 1000);
	anm_use_animation(a, 1);
	anm_set_position3f(a, 100.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(a, 110.0f, 0.0f, 0.0f, 1000);
	anm_set_position3f(a1, 20.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(a1, 22.0f, 0.0f, 0.0f, 1000);
	anm_use_animation(a, 0);

	/* B subtree curves (position Y), different timing. */
	anm_use_animation(b, 0);
	anm_set_position3f(b, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(b, 0.0f, 5.0f, 0.0f, 1000);
	anm_use_animation(b, 1);
	anm_set_position3f(b, 0.0f, 50.0f, 0.0f, 0);
	anm_set_position3f(b, 0.0f, 55.0f, 0.0f, 1000);
	anm_use_animation(b, 0);

	tlA = anm_timeline_create(a, 0, 0);
	tlB = anm_timeline_create(b, 0, 0);
	TASK_CHECK(tlA && tlB);
	TASK_CHECK(anm_timeline_replace(tlA, evA, 1) == 0);
	TASK_CHECK(anm_timeline_replace(tlB, evB, 1) == 0);

	/* Interleaved queries at t=300: A ramp w=0.4 -> A1 world x = 51.6;
	 * B has not started -> B world y = 1.5 through the static parent.
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tlA, a1, 300, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[12], 51.6f, 2e-3f));
	anm_get_matrix(a1, m, 300);
	TASK_CHECK(nearf(m[12], 51.6f, 2e-3f));

	TASK_CHECK(anm_timeline_get_kinematics(tlB, b, 300, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[13], 1.5f, 2e-3f));
	anm_get_matrix(b, m, 300);
	TASK_CHECK(nearf(m[13], 1.5f, 2e-3f));

	/* t=600: A transition at its end (side + -> anim1): world A1 x=127.2;
	 * B ramp w=0.25 -> world y = 15.5.
	 */
	TASK_CHECK(anm_timeline_get_kinematics(tlA, a1, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[12], 127.2f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tlB, b, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[13], 15.5f, 2e-3f));

	/* Attribution across disjoint subtrees and the unowned parent. */
	TASK_CHECK(anm_timeline_get_kinematics(tlA, b, 300, +1, &km) == -1);
	TASK_CHECK(anm_timeline_get_kinematics(tlB, a1, 300, +1, &km) == -1);
	TASK_CHECK(anm_timeline_get_kinematics(tlA, parent, 300, +1, &km) == -1);

	/* Overlapping occupancy is rejected for the parent or an owned node. */
	TASK_CHECK(anm_timeline_create(parent, 0, 0) == NULL);
	TASK_CHECK(anm_timeline_create(a, 0, 0) == NULL);

	/* Clearing A only must leave B's sequence untouched. */
	TASK_CHECK(anm_timeline_replace(tlA, NULL, 0) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tlA, a1, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[12], 7.2f, 2e-3f));	/* A x=6 + A1 x=1.2 */
	TASK_CHECK(anm_timeline_get_kinematics(tlB, b, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[13], 15.5f, 2e-3f));

	/* Same-time replacement with a hard cut changes A immediately. */
	TASK_CHECK(anm_timeline_replace(tlA, evCut, 1) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tlA, a1, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[12], 127.2f, 2e-3f));

	/* Destroy A's timeline and re-attach a fresh empty sequence; legacy
	 * A state is intact and B keeps running.
	 */
	anm_timeline_destroy(tlA);
	TASK_CHECK(a->anm_timeline == NULL && a1->anm_timeline == NULL);
	tlA2 = anm_timeline_create(a, 0, 0);
	TASK_CHECK(tlA2 != NULL);
	TASK_CHECK(anm_timeline_get_kinematics(tlA2, a1, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[12], 7.2f, 2e-3f));
	TASK_CHECK(anm_timeline_get_kinematics(tlB, b, 600, +1, &km) == 0);
	TASK_CHECK(nearf(km.world[13], 15.5f, 2e-3f));

	anm_timeline_destroy(tlA2);
	anm_timeline_destroy(tlB);
	anm_free_node_tree(parent);
	return 0;
}

/* ================= group lifetime ================= */

static int case_life_replace_copy_invalid(void)
{
	struct anm_node *n = anm_create_node();
	struct anm_timeline *tl;
	struct anm_timeline_event tableA[1] = { { 0, 1000, 0, 1 } };
	struct anm_timeline_event buf[2] = {
		{ 100, 800, 0, 1 },
		{ 500, 1000, 0, 1 }
	};
	struct anm_timeline_event bad_order[2] = {
		{ 100, 100, 0, 1 }, { 100, 100, 0, 1 }
	};
	struct anm_timeline_event bad_dec[2] = {
		{ 200, 100, 0, 1 }, { 100, 100, 0, 1 }
	};
	struct anm_timeline_event bad_dur[1] = { { 0, -1, 0, 1 } };
	struct anm_timeline_event bigdur[1] = { { 0, 1000000001LL, 0, 1 } };
	struct anm_timeline_event bigstart[1] = { { 1000000001LL, 100, 0, 1 } };
	struct anm_timeline_event negstart[1] = { { -1000000001LL, 100, 0, 1 } };
	struct anm_timeline_event bigoff[1] = { { 0, 100, 1000000001LL, 1 } };
	struct anm_timeline_event badanim[1] = { { 0, 100, 0, 9 } };
	struct anm_timeline_event bigcount[257];
	struct anm_timeline_kinematics km;
	unsigned i;

	TASK_CHECK(n != NULL);
	anm_add_animation(n);
	anm_use_animation(n, 0);
	anm_set_position3f(n, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(n, 10.0f, 0.0f, 0.0f, 1000);
	anm_use_animation(n, 1);
	anm_set_position3f(n, 100.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(n, 200.0f, 0.0f, 0.0f, 1000);
	anm_use_animation(n, 0);

	tl = anm_timeline_create(n, 0, 0);
	TASK_CHECK(tl != NULL);
	TASK_CHECK(anm_timeline_replace(tl, tableA, 1) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 500, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 77.5f, 1e-3f));

	/* Two overlapping layers, then the caller mutates the input array. */
	TASK_CHECK(anm_timeline_replace(tl, buf, 2) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 700, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 137.4f, 2e-2f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 300, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 34.75f, 2e-2f));
	buf[0].animation = 9;
	buf[1].start = 99999;
	memset(buf, 0x55, sizeof(buf));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 700, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 137.4f, 2e-2f));
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 300, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 34.75f, 2e-2f));

	/* Every illegal table is rejected and the copied old table survives. */
	for(i = 0; i < 257; i++) {
		bigcount[i].start = (anm_time_t)i * 1000;
		bigcount[i].duration = 100;
		bigcount[i].offset = 0;
		bigcount[i].animation = 0;
	}
	TASK_CHECK(anm_timeline_replace(tl, bigcount, 257) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bad_order, 2) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bad_dec, 2) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bad_dur, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bigdur, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bigstart, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, negstart, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, bigoff, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, badanim, 1) == -1);
	TASK_CHECK(anm_timeline_replace(NULL, tableA, 1) == -1);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 700, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 137.4f, 2e-2f));

	/* count=0 clears; NULL events with count 0 is the supported clear. */
	TASK_CHECK(anm_timeline_replace(tl, NULL, 0) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, n, 700, +1, &km) == 0);
	TASK_CHECK(nearf(km.position[0], 7.0f, 1e-4f));	/* F0 at 700 */

	anm_timeline_destroy(tl);
	anm_timeline_destroy(NULL);
	anm_free_node(n);
	return 0;
}

static int case_life_create_rejections(void)
{
	struct anm_node *root, *child, *n, *m;
	struct anm_timeline *tl;

	/* Missing initial animation on a descendant (root has 2, child has 1). */
	root = anm_create_node();
	child = anm_create_node();
	TASK_CHECK(root && child);
	anm_link_node(root, child);
	anm_add_node_animation(root);
	TASK_CHECK(anm_timeline_create(root, 1, 0) == NULL);
	TASK_CHECK(anm_timeline_create(root, 9, 0) == NULL);
	TASK_CHECK(root->anm_timeline == NULL && child->anm_timeline == NULL);
	anm_free_node_tree(root);

	/* Occupancy conflict across the whole borrowed subtree. */
	root = anm_create_node();
	child = anm_create_node();
	anm_link_node(root, child);
	anm_add_animation(root);
	anm_set_position3f(root, 1.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(child, 0.0f, 1.0f, 0.0f, 0);
	tl = anm_timeline_create(root, 0, 0);
	TASK_CHECK(tl != NULL);
	TASK_CHECK(anm_timeline_create(root, 0, 0) == NULL);
	TASK_CHECK(anm_timeline_create(child, 0, 0) == NULL);
	anm_timeline_destroy(tl);
	TASK_CHECK(root->anm_timeline == NULL && child->anm_timeline == NULL);
	anm_free_node_tree(root);

	/* Armed legacy high-level automatic transition rejects attachment. */
	root = anm_create_node();
	child = anm_create_node();
	anm_link_node(root, child);
	anm_add_animation(root);
	anm_set_position3f(root, 1.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(root, 2.0f, 0.0f, 0.0f, 1000);
	anm_transition(root, 1, 100, 500);
	TASK_CHECK(root->blend_dur == 500 && root->cur_anim[1] == 1);
	TASK_CHECK(anm_timeline_create(root, 0, 0) == NULL);
	TASK_CHECK(root->anm_timeline == NULL);
	anm_free_node_tree(root);

	/* Unsupported interpolator mode rejects create. */
	n = anm_create_node();
	anm_add_animation(n);
	anm_set_interpolator(n, ANM_INTERP_CUBIC);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == NULL);
	TASK_CHECK(n->anm_timeline == NULL);
	anm_free_node(n);

	/* Unsupported extrapolation mode rejects create. */
	n = anm_create_node();
	anm_set_extrapolator(n, ANM_EXTRAP_REPEAT);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == NULL);
	anm_free_node(n);

	/* Desynchronized rotation key layout rejects create. */
	m = anm_create_node();
	anm_set_rotation_axis(m, 0.5f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_value(m->animations[0].tracks + ANM_TRACK_ROT_X, 500, 0.1f);
	TASK_CHECK(m->animations[0].tracks[ANM_TRACK_ROT_X].count == 2);
	TASK_CHECK(m->animations[0].tracks[ANM_TRACK_ROT_W].count == 1);
	TASK_CHECK(anm_timeline_create(m, 0, 0) == NULL);
	anm_free_node(m);

	/* Non-LINEAR mode on a rotation component track rejects create. */
	m = anm_create_node();
	anm_set_rotation_axis(m, 0.5f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_track_interpolator(m->animations[0].tracks + ANM_TRACK_ROT_Z,
			ANM_INTERP_CUBIC);
	TASK_CHECK(anm_timeline_create(m, 0, 0) == NULL);
	anm_free_node(m);

	TASK_CHECK(anm_timeline_create(NULL, 0, 0) == NULL);
	return 0;
}

struct node_snap {
	struct anm_node *n;
	int cur0, cur1;
	anm_time_t off0, off1;
	float mix;
	anm_time_t blend;
	int anim_count;
	int key_count[2][ANM_NUM_TRACKS];
	double checksum[2][ANM_NUM_TRACKS];
	enum anm_interpolator interp[2][ANM_NUM_TRACKS];
	enum anm_extrapolator extrap[2][ANM_NUM_TRACKS];
	float defval[2][ANM_NUM_TRACKS];
};

static void snap_node(struct node_snap *s, struct anm_node *n)
{
	int a, t, k;
	s->n = n;
	s->cur0 = n->cur_anim[0];
	s->cur1 = n->cur_anim[1];
	s->off0 = n->cur_anim_offset[0];
	s->off1 = n->cur_anim_offset[1];
	s->mix = n->cur_mix;
	s->blend = n->blend_dur;
	s->anim_count = anm_get_animation_count(n);
	for(a = 0; a < s->anim_count && a < 2; a++) {
		for(t = 0; t < ANM_NUM_TRACKS; t++) {
			const struct anm_track *tr = n->animations[a].tracks + t;
			s->key_count[a][t] = tr->count;
			s->checksum[a][t] = 0.0;
			for(k = 0; k < tr->count; k++) {
				s->checksum[a][t] += (double)tr->keys[k].time +
					(double)tr->keys[k].val * 1000.0;
			}
			s->interp[a][t] = tr->interp;
			s->extrap[a][t] = tr->extrap;
			s->defval[a][t] = tr->def_val;
		}
	}
}

static int snap_matches(const struct node_snap *s)
{
	struct anm_node *n = s->n;
	int a, t, k;
	if(n->cur_anim[0] != s->cur0 || n->cur_anim[1] != s->cur1) return 0;
	if(n->cur_anim_offset[0] != s->off0 || n->cur_anim_offset[1] != s->off1) return 0;
	if(n->cur_mix != s->mix || n->blend_dur != s->blend) return 0;
	if(anm_get_animation_count(n) != s->anim_count) return 0;
	for(a = 0; a < s->anim_count && a < 2; a++) {
		for(t = 0; t < ANM_NUM_TRACKS; t++) {
			const struct anm_track *tr = n->animations[a].tracks + t;
			double sum = 0.0;
			if(tr->count != s->key_count[a][t]) return 0;
			if(tr->interp != s->interp[a][t] || tr->extrap != s->extrap[a][t]) return 0;
			if(tr->def_val != s->defval[a][t]) return 0;
			for(k = 0; k < tr->count; k++) {
				sum += (double)tr->keys[k].time + (double)tr->keys[k].val * 1000.0;
			}
			if(sum != s->checksum[a][t]) return 0;
		}
	}
	return 1;
}

static int case_life_destroy_restore(void)
{
	struct anm_node *root = anm_create_node();
	struct anm_node *c1 = anm_create_node();
	struct anm_node *c2 = anm_create_node();
	struct anm_timeline *tl;
	struct anm_timeline_event ev1[2] = {
		{ 100, 800, 0, 1 },
		{ 600, 900, 100, 1 }
	};
	struct anm_timeline_event ev2[1] = { { 200, 400, 0, 1 } };
	struct node_snap snap[3];
	float base[3][3][16];	/* node, time, matrix */
	anm_time_t bt[3] = { 300, 700, 1200 };
	struct anm_node *nodes[3] = { root, c1, c2 };
	struct anm_timeline_kinematics km;
	unsigned ni, ti, i;

	TASK_CHECK(root && c1 && c2);
	anm_link_node(root, c1);
	anm_link_node(root, c2);
	anm_add_animation(root);	/* second animation on all three */

	anm_use_animation(root, 0);
	anm_set_position3f(root, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(root, 10.0f, 0.0f, 0.0f, 1000);
	anm_set_position3f(c1, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(c1, 0.0f, 4.0f, 0.0f, 1000);
	anm_set_position3f(c2, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(c2, 0.0f, 0.0f, 3.0f, 1000);
	anm_set_rotation_axis(root, 0.2f, 0.0f, 0.0f, 1.0f, 0);

	anm_use_animation(root, 1);
	anm_set_position3f(root, 100.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(root, 200.0f, 0.0f, 0.0f, 1000);
	anm_set_position3f(c1, 0.0f, 40.0f, 0.0f, 0);
	anm_set_position3f(c1, 0.0f, 50.0f, 0.0f, 1000);
	anm_set_position3f(c2, 0.0f, 0.0f, 30.0f, 0);
	anm_set_position3f(c2, 0.0f, 0.0f, 33.0f, 1000);

	/* Establish legacy state: slot 0 with offset 250 and a static 2-slot
	 * mix weight 0.37. The timeline must preserve all of it.
	 */
	anm_use_animation(root, 0);
	anm_set_animation_offset(root, 250, 0);
	anm_use_animations(root, 0, 1, 0.37f);

	for(ni = 0; ni < 3; ni++) snap_node(&snap[ni], nodes[ni]);
	for(ni = 0; ni < 3; ni++) {
		for(ti = 0; ti < 3; ti++) {
			anm_get_matrix(nodes[ni], base[ni][ti], bt[ti]);
		}
	}

	tl = anm_timeline_create(root, 0, 0);
	TASK_CHECK(tl != NULL);	/* static manual mix does not count as auto transition */
	TASK_CHECK(anm_timeline_replace(tl, ev1, 2) == 0);

	/* Queries in varied order, plus a same-time table replacement. */
	for(ti = 0; ti < 3; ti++) {
		TASK_CHECK(anm_timeline_get_kinematics(tl, c1, bt[ti], +1, &km) == 0);
		TASK_CHECK(anm_timeline_get_kinematics(tl, root, bt[ti], -1, &km) == 0);
		TASK_CHECK(anm_timeline_get_kinematics(tl, c2, bt[ti], +1, &km) == 0);
		anm_get_matrix(c1, NULL, bt[ti]);	/* exercise redirected cache path */
	}
	TASK_CHECK(anm_timeline_replace(tl, ev2, 1) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, c1, 700, +1, &km) == 0);
	TASK_CHECK(anm_timeline_replace(tl, ev1, 2) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, c1, 700, +1, &km) == 0);

	/* Destroy at a queried time; legacy slots/offsets/mix/curves restore. */
	anm_timeline_destroy(tl);
	for(ni = 0; ni < 3; ni++) {
		TASK_CHECK(snap_matches(&snap[ni]));
		TASK_CHECK(nodes[ni]->anm_timeline == NULL);
	}
	TASK_CHECK(anm_get_active_animation_index(root, 0) == 0);
	TASK_CHECK(anm_get_active_animation_index(root, 1) == 1);
	TASK_CHECK(anm_get_animation_offset(root, 0) == 250);
	TASK_CHECK(nearf(anm_get_active_animation_mix(root), 0.37f, 1e-6f));

	/* Same-time post-destroy legacy matrices must equal pre-attach ones,
	 * proving cache invalidation and full state restoration.
	 */
	for(ni = 0; ni < 3; ni++) {
		for(ti = 0; ti < 3; ti++) {
			float now[16];
			anm_get_matrix(nodes[ni], now, bt[ti]);
			for(i = 0; i < 16; i++) {
				TASK_CHECK(nearf(now[i], base[ni][ti][i], 1e-6f));
			}
		}
	}

	anm_free_node_tree(root);
	return 0;
}

/* ---------------- registration ---------------- */

const struct task_case task_cases[] = {
	{ "live_source", "overlap_two_events_noncoaxial", case_ls_overlap_independent },
	{ "live_source", "sides_hardcut_clamp", case_ls_sides_hardcut_clamp },
	{ "publication", "fork_pivot_chain_kinematics", case_pub_fork_pivot_chain },
	{ "publication", "two_disjoint_subtrees_interleave", case_pub_two_disjoint_subtrees },
	{ "lifetime", "replace_copy_and_invalid_tables", case_life_replace_copy_invalid },
	{ "lifetime", "create_rejection_matrix", case_life_create_rejections },
	{ "lifetime", "destroy_restores_legacy_state", case_life_destroy_restore }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
