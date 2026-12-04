/*
libanim - hierarchical keyframe animation library
Copyright (C) 2012-2024 John Tsiombikas <nuclear@member.fsf.org>

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU Lesser General Public License as published
by the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU Lesser General Public License for more details.

You should have received a copy of the GNU Lesser General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

/* Implementation of the seekable transition sequence declared in timeline.h.
 *
 * The whole expression of one node is rebuilt from scratch for every query:
 * the initial animation followed by every active event. The source branch is
 * always re-sampled at the query time (never frozen and never reconstructed by
 * replaying events in order), which is what makes arbitrary seeking, reverse
 * queries and overlapping transitions mutually consistent.
 *
 * Every sampled value carries its analytic time derivative. Scalar tracks use
 * piecewise linear segments with one-sided slopes at keys and clamp ends,
 * rotation tracks use shortest-arc slerp whose angular velocity is derived
 * from both endpoints and the blend weight, and the hierarchy matrices are
 * differentiated through the same pivot / non-uniform-scale chain used by
 * anim.c. No finite differences are taken anywhere.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "timeline.h"
#include "timeline_internal.h"
#include "cgmath/cgmath.h"

#define TIME_LIMIT			1000000000L	/* 1e9 ms */
#define SLERP_ANGLE_LIMIT		2.8f
#define SLERP_EPS			1e-7f
#define QUAT_UNIT_TOL			1e-4f

/* Per-node legacy playback state saved at attachment and restored on detach.
 * The timeline never mutates these fields itself.
 */
struct saved_state {
	int cur_anim[2];
	anm_time_t cur_anim_offset[2];
	float cur_mix;
	anm_time_t blend_dur;
};

struct node_link {
	struct anm_node *node;
	struct saved_state saved;
};

struct anm_timeline {
	struct anm_node *root;
	struct node_link *nodes;
	int node_count;

	int initial_anim;
	anm_time_t initial_offset;

	struct anm_timeline_event *events;
	size_t event_count;

	struct anm_timeline *reg_next;
};

/* Attachment registry: every attached subtree is disjoint from all the others.
 * Plain single-threaded linked list.
 */
static struct anm_timeline *registry;

/* A value together with its time derivative (per second). */
struct vec3_vd {
	float v[3];
	float d[3];
};

struct quat_vd {
	float q[4];		/* x,y,z,w */
	float omega[3];		/* parent frame, q_dot = 0.5*(omega,0)*q */
};

struct prs_vd {
	struct vec3_vd pos;
	struct quat_vd rot;
	struct vec3_vd scl;
};

/* ---- small quaternion / matrix helpers ---- */

static void quat_mul(cgm_quat *res, const cgm_quat *a, const cgm_quat *b)
{
	cgm_quat tmp = *a;
	cgm_qmul(&tmp, b);
	*res = tmp;
}

/* parent-frame angular velocity from a quaternion and its derivative */
static void omega_from_qdot(float omega[3], const float qdot[4], const float q[4])
{
	cgm_quat conj, qd, prod;
	conj.x = -q[0]; conj.y = -q[1]; conj.z = -q[2]; conj.w = q[3];
	qd.x = qdot[0]; qd.y = qdot[1]; qd.z = qdot[2]; qd.w = qdot[3];
	quat_mul(&prod, &qd, &conj);
	omega[0] = 2.0f * prod.x;
	omega[1] = 2.0f * prod.y;
	omega[2] = 2.0f * prod.z;
}

/* quaternion derivative q_dot = 0.5 * (omega, 0) (x) q */
static void quat_derivative(float qdot[4], const float q[4], const float omega[3])
{
	cgm_quat p, qq, prod;
	p.x = omega[0]; p.y = omega[1]; p.z = omega[2]; p.w = 0.0f;
	qq.x = q[0]; qq.y = q[1]; qq.z = q[2]; qq.w = q[3];
	quat_mul(&prod, &p, &qq);
	qdot[0] = 0.5f * prod.x;
	qdot[1] = 0.5f * prod.y;
	qdot[2] = 0.5f * prod.z;
	qdot[3] = 0.5f * prod.w;
}

/* Angular velocity of the shortest-arc slerp from moving source qs to moving
 * target qt (already sign-adjusted to the shortest arc), with parent-frame
 * angular velocities om_s/om_t, blend weight w in [0,1] and its per-second
 * derivative wdot.
 *
 * res = a*qs + b*qt, a = sin((1-w)theta)/sin(theta),
 * b = sin(w*theta)/sin(theta), theta = acos(qs . qt) the slerp angle. Every
 * term is differentiated analytically: the slerp coefficients in both w and
 * theta, the relative angle through d = qt qs^{-1} (d.w = cos(theta/2), so
 * theta_dot = -d_dot.w / sin(theta)), and the moving endpoints via their own
 * quaternion derivatives. No finite differences are used anywhere.
 */
static void slerp_blend_omega(float omega[3], const float qs[4],
		const float qt[4], const float om_s[3], const float om_t[3],
		float w, float wdot)
{
	cgm_quat qs_inv, qd_s, qd_t, qsinv_dot;
	cgm_quat d, d_dot, term, tmp, rv;
	float dot, theta, sin_theta, theta_dot;
	float a, b, adot, bdot;
	float qdS[4], qdT[4], res[4], res_dot[4], res_inv[4];
	float da_dw, db_dw, da_dth, db_dth, f, g;
	int i;

	dot = qs[0] * qt[0] + qs[1] * qt[1] + qs[2] * qt[2] + qs[3] * qt[3];
	if(dot > 1.0f) dot = 1.0f;
	if(dot < -1.0f) dot = -1.0f;
	theta = acosf(dot);
	sin_theta = sinf(theta);

	if(sin_theta < SLERP_EPS) {
		/* coincident orientations: the result follows the source */
		for(i = 0; i < 3; i++) omega[i] = om_s[i];
		return;
	}

	qs_inv.x = -qs[0]; qs_inv.y = -qs[1]; qs_inv.z = -qs[2]; qs_inv.w = qs[3];

	quat_derivative(qdS, qs, om_s);
	quat_derivative(qdT, qt, om_t);
	qd_s.x = qdS[0]; qd_s.y = qdS[1]; qd_s.z = qdS[2]; qd_s.w = qdS[3];
	qd_t.x = qdT[0]; qd_t.y = qdT[1]; qd_t.z = qdT[2]; qd_t.w = qdT[3];

	/* (qs^{-1})_dot = -qs^{-1} qd_s qs^{-1} */
	quat_mul(&tmp, &qs_inv, &qd_s);
	quat_mul(&qsinv_dot, &tmp, &qs_inv);
	cgm_qneg(&qsinv_dot);

	/* d = qt qs^{-1}; d_dot = qd_t qs^{-1} + qt (qs^{-1})_dot */
	quat_mul(&d, (const cgm_quat *)qt, &qs_inv);
	quat_mul(&d_dot, &qd_t, &qs_inv);
	quat_mul(&term, (const cgm_quat *)qt, &qsinv_dot);
	d_dot.x += term.x; d_dot.y += term.y;
	d_dot.z += term.z; d_dot.w += term.w;

	/* d rotates by theta (its half-angle is theta/2, d.w = cos(theta/2)) */
	theta_dot = -d_dot.w / sin_theta;

	f = (1.0f - w) * theta;
	g = w * theta;
	a = sinf(f) / sin_theta;
	b = sinf(g) / sin_theta;

	da_dw = -theta * cosf(f) / sin_theta;
	db_dw = theta * cosf(g) / sin_theta;
	da_dth = ((1.0f - w) * cosf(f) * sin_theta -
			sinf(f) * cosf(theta)) / (sin_theta * sin_theta);
	db_dth = (w * cosf(g) * sin_theta -
			sinf(g) * cosf(theta)) / (sin_theta * sin_theta);

	adot = da_dw * wdot + da_dth * theta_dot;
	bdot = db_dw * wdot + db_dth * theta_dot;

	/* res_dot = a_dot qs + a qs_dot + b_dot qt + b qt_dot */
	for(i = 0; i < 4; i++) {
		res[i] = a * qs[i] + b * qt[i];
		res_dot[i] = adot * qs[i] + a * qdS[i] +
				bdot * qt[i] + b * qdT[i];
	}
	{
		float len = sqrtf(res[0] * res[0] + res[1] * res[1] +
				res[2] * res[2] + res[3] * res[3]);
		if(len > 0.0f) {
			float inv = 1.0f / len;
			for(i = 0; i < 4; i++) res[i] *= inv;
		}
	}

	/* omega = 2 * vector(res_dot res^{-1}); res is unit, inverse = conjugate */
	res_inv[0] = -res[0]; res_inv[1] = -res[1];
	res_inv[2] = -res[2]; res_inv[3] = res[3];
	{
		cgm_quat rd;
		rd.x = res_dot[0]; rd.y = res_dot[1];
		rd.z = res_dot[2]; rd.w = res_dot[3];
		quat_mul(&rv, &rd, (const cgm_quat *)res_inv);
		omega[0] = 2.0f * rv.x;
		omega[1] = 2.0f * rv.y;
		omega[2] = 2.0f * rv.z;
	}

	for(i = 0; i < 3; i++) {
		if(!(omega[i] == omega[i])) omega[i] = 0.0f;	/* NaN guard */
	}
}

/* skew-symmetric [omega]_x as a 4x4 with the homogeneous row/col zeroed */
static void skew_matrix(float *m, const float w[3])
{
	memset(m, 0, 16 * sizeof(float));
	m[1] = w[2];	m[2] = -w[1];
	m[4] = -w[2];	m[6] = w[0];
	m[8] = w[1];	m[9] = -w[0];
	m[15] = 1.0f;
}

static void matrix_add(float *a, const float *b)
{
	int i;
	for(i = 0; i < 16; i++) {
		a[i] += b[i];
	}
}

/* post-multiply by a diagonal scale-derivative matrix diag(d0,d1,d2,0) */
static void post_scale_deriv(float *m, const float d[3])
{
	m[0] *= d[0]; m[4] *= d[1]; m[8]  *= d[2]; m[12] = 0.0f;
	m[1] *= d[0]; m[5] *= d[1]; m[9]  *= d[2]; m[13] = 0.0f;
	m[2] *= d[0]; m[6] *= d[1]; m[10] *= d[2]; m[14] = 0.0f;
	m[3] = m[7] = m[11] = m[15] = 0.0f;
}

/* column scaling of a rotation 3x3: dst[c*4+r] = src[c*4+r] * s[c], i.e.
 * the R*S combination used by anm_get_node_matrix (NOT cgm_mscale, which
 * scales rows and would compute S*R).
 */
static void column_scale3(float *dst, const float *src, const float s[3])
{
	int c, r;
	for(c = 0; c < 3; c++) {
		for(r = 0; r < 3; r++) {
			dst[c * 4 + r] = src[c * 4 + r] * s[c];
		}
	}
}

/* ---- scalar / quaternion track evaluation with analytic derivatives ---- */

static float segment_slope(const struct anm_track *tr, int i0, int i1)
{
	float dt = (float)(tr->keys[i1].time - tr->keys[i0].time) / 1000.0f;
	if(dt == 0.0f) return 0.0f;
	return (tr->keys[i1].val - tr->keys[i0].val) / dt;
}

/* Piecewise-linear, clamp-extrapolated scalar track. Returns the value and the
 * one-sided derivative (per second) requested by side (-1 left, +1 right).
 */
static void eval_scalar(const struct anm_track *tr, anm_time_t tm, int side,
		float *val, float *vel)
{
	int last, idx;

	if(tr->count == 0) {
		*val = tr->def_val;
		*vel = 0.0f;
		return;
	}
	if(tr->count == 1) {
		*val = tr->keys[0].val;
		*vel = 0.0f;
		return;
	}

	last = tr->count - 1;

	if(tm <= tr->keys[0].time) {
		*val = tr->keys[0].val;
		*vel = (tm == tr->keys[0].time && side > 0) ?
				segment_slope(tr, 0, 1) : 0.0f;
		return;
	}
	if(tm >= tr->keys[last].time) {
		*val = tr->keys[last].val;
		*vel = (tm == tr->keys[last].time && side < 0) ?
				segment_slope(tr, last - 1, last) : 0.0f;
		return;
	}

	idx = anm_get_key_interval(tr, tm);	/* 0 <= idx < last */

	if(tm == tr->keys[idx].time) {
		*val = tr->keys[idx].val;
		*vel = (side < 0) ? segment_slope(tr, idx - 1, idx) :
				segment_slope(tr, idx, idx + 1);
		return;
	}

	{
		float dt = (float)(tr->keys[idx + 1].time - tr->keys[idx].time);
		float u = (float)(tm - tr->keys[idx].time) / dt;
		*val = tr->keys[idx].val +
				(tr->keys[idx + 1].val - tr->keys[idx].val) * u;
		*vel = segment_slope(tr, idx, idx + 1);
	}
}

/* shortest-arc relative angle of two key quaternions */
static float quat_relative_angle(const float a[4], const float b[4])
{
	float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
	if(dot < 0.0f) dot = -dot;
	if(dot > 1.0f) dot = 1.0f;
	if(dot < -1.0f) dot = -1.0f;
	return acosf(dot);
}

/* Slerp of one segment, value plus parent-frame angular velocity. qA/qB are
 * unit quaternions already on the shortest arc; omA/omB are their parent-frame
 * angular velocities; u in [0,1], udot its derivative per second.
 */
static void slerp_segment(float res[4], float omega[3],
		const float qA[4], const float qB[4],
		const float omA[3], const float omB[3],
		float u, float udot)
{
	float dot, angle, sin_a, a, b, adot, bdot;
	float qdot[4];
	int i;

	dot = qA[0] * qB[0] + qA[1] * qB[1] + qA[2] * qB[2] + qA[3] * qB[3];
	if(dot > 1.0f) dot = 1.0f;
	if(dot < -1.0f) dot = -1.0f;
	angle = acosf(dot);
	sin_a = sinf(angle);

	if(sin_a < SLERP_EPS) {
		/* coincident orientations: no weighting-induced rotation */
		for(i = 0; i < 4; i++) res[i] = qA[i];
		for(i = 0; i < 3; i++) {
			omega[i] = omA[i] + u * (omB[i] - omA[i]);
		}
		return;
	}

	a = sinf((1.0f - u) * angle) / sin_a;
	b = sinf(u * angle) / sin_a;
	adot = -cosf((1.0f - u) * angle) * angle / sin_a * udot;
	bdot = cosf(u * angle) * angle / sin_a * udot;

	for(i = 0; i < 4; i++) {
		res[i] = a * qA[i] + b * qB[i];
		/* weight-driven derivative plus each moving endpoint's own
		 * derivative 0.5*(omega,0)(x)q, weighted by the slerp coefficient
		 */
		qdot[i] = adot * qA[i] + bdot * qB[i];
	}
	{
		float qdA[4], qdB[4];
		quat_derivative(qdA, qA, omA);
		quat_derivative(qdB, qB, omB);
		for(i = 0; i < 4; i++) {
			qdot[i] += a * qdA[i] + b * qdB[i];
		}
	}
	{
		float len = sqrtf(res[0] * res[0] + res[1] * res[1] +
				res[2] * res[2] + res[3] * res[3]);
		if(len > 0.0f) {
			float inv = 1.0f / len;
			for(i = 0; i < 4; i++) res[i] *= inv;
		}
	}

	omega_from_qdot(omega, qdot, res);
}

/* Rotation track set (four synchronized quaternion tracks), clamp
 * extrapolated, with one-sided angular velocity.
 */
static void eval_quat(const struct anm_animation *anim, anm_time_t tm, int side,
		struct quat_vd *out)
{
	const struct anm_track *tx = anim->tracks + ANM_TRACK_ROT_X;
	const struct anm_track *ty = anim->tracks + ANM_TRACK_ROT_Y;
	const struct anm_track *tz = anim->tracks + ANM_TRACK_ROT_Z;
	const struct anm_track *tw = anim->tracks + ANM_TRACK_ROT_W;
	int last, idx, i0, i1, i;
	float qA[4], qB[4], u, udot, dt;

	if(tx->count == 0) {
		out->q[0] = tx->def_val;
		out->q[1] = ty->def_val;
		out->q[2] = tz->def_val;
		out->q[3] = tw->def_val;
		out->omega[0] = out->omega[1] = out->omega[2] = 0.0f;
		return;
	}
	if(tx->count == 1) {
		out->q[0] = tx->keys[0].val;
		out->q[1] = ty->keys[0].val;
		out->q[2] = tz->keys[0].val;
		out->q[3] = tw->keys[0].val;
		out->omega[0] = out->omega[1] = out->omega[2] = 0.0f;
		return;
	}

	last = tx->count - 1;

	if(tm <= tx->keys[0].time) {
		out->q[0] = tx->keys[0].val;
		out->q[1] = ty->keys[0].val;
		out->q[2] = tz->keys[0].val;
		out->q[3] = tw->keys[0].val;
		out->omega[0] = out->omega[1] = out->omega[2] = 0.0f;
		if(tm == tx->keys[0].time && side > 0) {
			i0 = 0; i1 = 1; u = 0.0f;
			goto run_segment;
		}
		return;
	}
	if(tm >= tx->keys[last].time) {
		out->q[0] = tx->keys[last].val;
		out->q[1] = ty->keys[last].val;
		out->q[2] = tz->keys[last].val;
		out->q[3] = tw->keys[last].val;
		out->omega[0] = out->omega[1] = out->omega[2] = 0.0f;
		if(tm == tx->keys[last].time && side < 0) {
			i0 = last - 1; i1 = last; u = 1.0f;
			goto run_segment;
		}
		return;
	}

	idx = anm_get_key_interval(tx, tm);	/* 0 <= idx < last */

	if(tm == tx->keys[idx].time) {
		out->q[0] = tx->keys[idx].val;
		out->q[1] = ty->keys[idx].val;
		out->q[2] = tz->keys[idx].val;
		out->q[3] = tw->keys[idx].val;
		if(side < 0) {
			i0 = idx - 1;
			i1 = idx;
			u = 1.0f;
		} else {
			i0 = idx;
			i1 = idx + 1;
			u = 0.0f;
		}
	} else {
		i0 = idx;
		i1 = idx + 1;
		dt = (float)(tx->keys[i1].time - tx->keys[i0].time);
		u = (float)(tm - tx->keys[i0].time) / dt;
	}

run_segment:
	for(i = 0; i < 4; i++) {
		const struct anm_track *tr = anim->tracks + ANM_TRACK_ROT_X + i;
		qA[i] = tr->keys[i0].val;
		qB[i] = tr->keys[i1].val;
	}
	if(qA[0] * qB[0] + qA[1] * qB[1] + qA[2] * qB[2] +
			qA[3] * qB[3] < 0.0f) {
		qB[0] = -qB[0]; qB[1] = -qB[1];
		qB[2] = -qB[2]; qB[3] = -qB[3];
	}
	dt = (float)(tx->keys[i1].time - tx->keys[i0].time) / 1000.0f;
	udot = dt > 0.0f ? 1.0f / dt : 0.0f;
	slerp_segment(out->q, out->omega, qA, qB,
			(float[3]){0, 0, 0}, (float[3]){0, 0, 0}, u, udot);
}

/* sample one animation's full local PRS with derivatives at local time */
static void sample_animation(const struct anm_node *node, int anim_idx,
		anm_time_t local_tm, int side, struct prs_vd *out)
{
	const struct anm_animation *anim = node->animations + anim_idx;
	int i;

	for(i = 0; i < 3; i++) {
		eval_scalar(anim->tracks + ANM_TRACK_POS_X + i, local_tm, side,
				out->pos.v + i, out->pos.d + i);
		eval_scalar(anim->tracks + ANM_TRACK_SCL_X + i, local_tm, side,
				out->scl.v + i, out->scl.d + i);
	}
	eval_quat(anim, local_tm, side, &out->rot);
}

/* ---- one transition layer: lerp PRS, shortest-arc slerp rotation, derivatives */

static void blend_layer(struct prs_vd *cur, const struct prs_vd *tgt,
		float w, float wdot)
{
	int i;

	for(i = 0; i < 3; i++) {
		float pdiff = tgt->pos.v[i] - cur->pos.v[i];
		float sdiff = tgt->scl.v[i] - cur->scl.v[i];

		cur->pos.d[i] = cur->pos.d[i] + wdot * pdiff +
				w * (tgt->pos.d[i] - cur->pos.d[i]);
		cur->pos.v[i] = cur->pos.v[i] + w * pdiff;

		cur->scl.d[i] = cur->scl.d[i] + wdot * sdiff +
				w * (tgt->scl.d[i] - cur->scl.d[i]);
		cur->scl.v[i] = cur->scl.v[i] + w * sdiff;
	}

	{
		float qs[4], qt[4], om_s[3], om_t[3];
		float dot, angle, sin_a, a, b;
		float res[4], omega[3];

		for(i = 0; i < 4; i++) {
			qs[i] = cur->rot.q[i];
			qt[i] = tgt->rot.q[i];
		}
		for(i = 0; i < 3; i++) {
			om_s[i] = cur->rot.omega[i];
			om_t[i] = tgt->rot.omega[i];
		}

		dot = qs[0] * qt[0] + qs[1] * qt[1] + qs[2] * qt[2] + qs[3] * qt[3];
		if(dot < 0.0f) {
			qt[0] = -qt[0]; qt[1] = -qt[1]; qt[2] = -qt[2]; qt[3] = -qt[3];
			dot = -dot;
		}
		if(dot > 1.0f) dot = 1.0f;
		if(dot < -1.0f) dot = -1.0f;
		angle = acosf(dot);
		sin_a = sinf(angle);

		if(sin_a < SLERP_EPS) {
			/* coincident orientations: the relative rotation is identity */
			for(i = 0; i < 4; i++) cur->rot.q[i] = qs[i];
			for(i = 0; i < 3; i++) cur->rot.omega[i] = om_s[i];
			return;
		}

		a = sinf((1.0f - w) * angle) / sin_a;
		b = sinf(w * angle) / sin_a;

		for(i = 0; i < 4; i++) {
			res[i] = a * qs[i] + b * qt[i];
		}
		{
			float len = sqrtf(res[0] * res[0] + res[1] * res[1] +
					res[2] * res[2] + res[3] * res[3]);
			if(len > 0.0f) {
				float inv = 1.0f / len;
				for(i = 0; i < 4; i++) res[i] *= inv;
			}
		}

		/* analytic angular velocity through the moving relative rotation */
		slerp_blend_omega(omega, qs, qt, om_s, om_t, w, wdot);

		for(i = 0; i < 4; i++) cur->rot.q[i] = res[i];
		for(i = 0; i < 3; i++) cur->rot.omega[i] = omega[i];
	}
}

/* weight and one-sided derivative of the clamped ramp of one event */
static void event_ramp(const struct anm_timeline_event *ev, anm_time_t tm,
		int side, float *w, float *wdot)
{
	anm_time_t end = ev->start + ev->duration;
	float dur_sec = (float)ev->duration / 1000.0f;

	if(tm <= ev->start) {
		*w = 0.0f;
		*wdot = (tm == ev->start && side > 0 && ev->duration > 0) ?
				1.0f / dur_sec : 0.0f;
	} else if(tm >= end) {
		*w = 1.0f;
		*wdot = (tm == end && side < 0 && ev->duration > 0) ?
				1.0f / dur_sec : 0.0f;
	} else {
		*w = (float)(tm - ev->start) / (float)ev->duration;
		*wdot = 1.0f / dur_sec;
	}
}

/* rebuild the full local PRS expression of one node for one query time */
static void evaluate_node(const struct anm_timeline *tl, struct anm_node *node,
		anm_time_t tm, int side, struct prs_vd *cur)
{
	size_t i;

	sample_animation(node, tl->initial_anim, tm - tl->initial_offset, side, cur);

	for(i = 0; i < tl->event_count; i++) {
		const struct anm_timeline_event *ev = tl->events + i;
		if(tm < ev->start) {
			break;
		}

		if(ev->duration == 0) {
			/* hard cut: right limit switches, left limit keeps the source */
			if(tm > ev->start || (tm == ev->start && side > 0)) {
				sample_animation(node, ev->animation, tm - ev->offset,
						side, cur);
			}
			continue;
		}

		{
			struct prs_vd tgt;
			float w, wdot;
			sample_animation(node, ev->animation, tm - ev->offset, side, &tgt);
			event_ramp(ev, tm, side, &w, &wdot);
			blend_layer(cur, &tgt, w, wdot);
		}
	}
}

/* build local matrix and its derivative, mirroring anm_get_node_matrix */
static void local_matrix(const struct anm_node *node, const struct prs_vd *prs,
		float *m, float *mdot)
{
	float rmat[16], rdot[16], sdot_mat[16], adot[16];
	float bmat[16], bdot[16], wx[16];
	int i;

	cgm_mrotation_quat(rmat, (const cgm_quat *)prs->rot.q);
	skew_matrix(wx, prs->rot.omega);
	/* cgmath stores the transpose of the standard active matrix, so the
	 * q_dot = 0.5*(omega,0)q convention yields R_dot = R * [omega]_x here
	 * (the two factors only commute for rotation about a single axis).
	 */
	cgm_mcopy(rdot, rmat);
	cgm_mmul(rdot, wx);

	/* A = R * S (column scaling, exactly as anm_get_node_matrix) */
	cgm_mzero(m);
	column_scale3(m, rmat, prs->scl.v);

	/* A_dot = R_dot * S + R * S_dot */
	cgm_mzero(adot);
	column_scale3(adot, rdot, prs->scl.v);
	cgm_mcopy(sdot_mat, rmat);
	post_scale_deriv(sdot_mat, prs->scl.d);
	matrix_add(adot, sdot_mat);

	/* B: upper block A, translation (pivot + position) */
	cgm_mzero(bmat);
	for(i = 0; i < 3; i++) {
		bmat[i] = m[i];
		bmat[4 + i] = m[4 + i];
		bmat[8 + i] = m[8 + i];
	}
	bmat[12] = node->pivot[0] + prs->pos.v[0];
	bmat[13] = node->pivot[1] + prs->pos.v[1];
	bmat[14] = node->pivot[2] + prs->pos.v[2];
	bmat[15] = 1.0f;

	/* B_dot: upper block A_dot, translation position derivative */
	cgm_mzero(bdot);
	for(i = 0; i < 3; i++) {
		bdot[i] = adot[i];
		bdot[4 + i] = adot[4 + i];
		bdot[8 + i] = adot[8 + i];
	}
	bdot[12] = prs->pos.d[0];
	bdot[13] = prs->pos.d[1];
	bdot[14] = prs->pos.d[2];

	/* M = T(-pivot) * B ; M_dot = T(-pivot) * B_dot (pivot is constant) */
	cgm_mcopy(m, bmat);
	cgm_mpretranslate(m, -node->pivot[0], -node->pivot[1], -node->pivot[2]);
	cgm_mcopy(mdot, bdot);
	cgm_mpretranslate(mdot, -node->pivot[0], -node->pivot[1], -node->pivot[2]);
}

/* ---- subtree traversal ---- */

static int subtree_contains(const struct anm_node *root, const struct anm_node *node)
{
	const struct anm_node *n = root;
	for(;;) {
		const struct anm_node *child;
		if(n == node) return 1;
		child = n->child;
		if(child) {
			n = child;
			continue;
		}
		while(n != root && n->next == 0) {
			n = n->parent;
		}
		if(n == root) return 0;
		n = n->next;
	}
}

static int count_subtree(const struct anm_node *root)
{
	int count = 0;
	const struct anm_node *n = root;
	for(;;) {
		const struct anm_node *child;
		count++;
		child = n->child;
		if(child) {
			n = child;
			continue;
		}
		while(n != root && n->next == 0) {
			n = n->parent;
		}
		if(n == root) break;
		n = n->next;
	}
	return count;
}

static int node_eligible(const struct anm_node *node, int initial_anim)
{
	if(anm_get_animation_count((struct anm_node *)node) <= initial_anim) {
		return 0;	/* missing the initial animation */
	}
	if(node->cur_anim[1] != -1) {
		return 0;	/* a legacy high-level transition is armed */
	}
	return 1;
}

/* validate every track of every animation of one node */
static int node_tracks_supported(const struct anm_node *node)
{
	int na, a, t;
	na = anm_get_animation_count((struct anm_node *)node);

	for(a = 0; a < na; a++) {
		const struct anm_animation *anim = node->animations + a;

		for(t = 0; t < ANM_NUM_TRACKS; t++) {
			const struct anm_track *tr = anim->tracks + t;
			if(tr->count == 0) continue;
			if(tr->interp != ANM_INTERP_LINEAR ||
					tr->extrap != ANM_EXTRAP_CLAMP) {
				return 0;
			}
		}

		/* rotation: the four components must be synchronized unit quaternions */
		{
			const struct anm_track *rx = anim->tracks + ANM_TRACK_ROT_X;
			const struct anm_track *ry = anim->tracks + ANM_TRACK_ROT_Y;
			const struct anm_track *rz = anim->tracks + ANM_TRACK_ROT_Z;
			const struct anm_track *rw = anim->tracks + ANM_TRACK_ROT_W;
			int n = rx->count, k;

			if(ry->count != n || rz->count != n || rw->count != n) {
				return 0;
			}
			for(k = 0; k < n; k++) {
				float q[4], len;
				if(ry->keys[k].time != rx->keys[k].time ||
						rz->keys[k].time != rx->keys[k].time ||
						rw->keys[k].time != rx->keys[k].time) {
					return 0;
				}
				q[0] = rx->keys[k].val;
				q[1] = ry->keys[k].val;
				q[2] = rz->keys[k].val;
				q[3] = rw->keys[k].val;
				len = sqrtf(q[0] * q[0] + q[1] * q[1] +
						q[2] * q[2] + q[3] * q[3]);
				if(fabsf(len - 1.0f) > QUAT_UNIT_TOL) {
					return 0;
				}
			}
			for(k = 1; k < n; k++) {
				float qa[4], qb[4];
				qa[0] = rx->keys[k - 1].val;
				qa[1] = ry->keys[k - 1].val;
				qa[2] = rz->keys[k - 1].val;
				qa[3] = rw->keys[k - 1].val;
				qb[0] = rx->keys[k].val;
				qb[1] = ry->keys[k].val;
				qb[2] = rz->keys[k].val;
				qb[3] = rw->keys[k].val;
				if(2.0f * quat_relative_angle(qa, qb) >=
						SLERP_ANGLE_LIMIT) {
					return 0;
				}
			}
		}

		/* positive scale */
		for(t = 0; t < 3; t++) {
			const struct anm_track *tr = anim->tracks + ANM_TRACK_SCL_X + t;
			int k;
			for(k = 0; k < tr->count; k++) {
				if(tr->keys[k].val <= 0.0f) {
					return 0;
				}
			}
		}
	}
	return 1;
}

struct anm_timeline *anm_timeline_create(struct anm_node *root,
		int initial_animation, anm_time_t initial_offset)
{
	struct anm_timeline *tl, *it;
	struct anm_node *n;
	int idx, count;

	if(!root || initial_animation < 0) {
		return 0;
	}
	if(llabs(initial_offset) > TIME_LIMIT) {
		return 0;
	}

	count = count_subtree(root);
	if(count <= 0) {
		return 0;
	}

	tl = malloc(sizeof *tl);
	if(!tl) return 0;
	memset(tl, 0, sizeof *tl);
	tl->root = root;
	tl->initial_anim = initial_animation;
	tl->initial_offset = initial_offset;

	tl->nodes = malloc((size_t)count * sizeof *tl->nodes);
	if(!tl->nodes) {
		free(tl);
		return 0;
	}
	tl->node_count = count;

	/* fill links, check eligibility and track support, save legacy state */
	idx = 0;
	n = root;
	for(;;) {
		struct anm_node *child;
		if(!node_eligible(n, initial_animation) ||
				!node_tracks_supported(n)) {
			free(tl->nodes);
			free(tl);
			return 0;
		}
		tl->nodes[idx].node = n;
		tl->nodes[idx].saved.cur_anim[0] = n->cur_anim[0];
		tl->nodes[idx].saved.cur_anim[1] = n->cur_anim[1];
		tl->nodes[idx].saved.cur_anim_offset[0] = n->cur_anim_offset[0];
		tl->nodes[idx].saved.cur_anim_offset[1] = n->cur_anim_offset[1];
		tl->nodes[idx].saved.cur_mix = n->cur_mix;
		tl->nodes[idx].saved.blend_dur = n->blend_dur;
		idx++;

		child = n->child;
		if(child) {
			n = child;
			continue;
		}
		while(n != root && n->next == 0) {
			n = n->parent;
		}
		if(n == root) break;
		n = n->next;
	}

	/* reject overlap with any already attached (disjoint) subtree */
	for(it = registry; it; it = it->reg_next) {
		int i;
		for(i = 0; i < tl->node_count; i++) {
			if(subtree_contains(it->root, tl->nodes[i].node)) {
				free(tl->nodes);
				free(tl);
				return 0;
			}
		}
	}

	tl->reg_next = registry;
	registry = tl;

	/* legacy matrix caches must not survive the change of data source */
	anm_invalidate_node_cache(root);
	return tl;
}

static int valid_event_table(const struct anm_timeline *tl,
		const struct anm_timeline_event *events, size_t count)
{
	size_t i;
	int min_anims = INT_MAX;
	int n;

	if(count > ANM_TIMELINE_MAX_EVENTS) {
		return 0;
	}
	for(n = 0; n < tl->node_count; n++) {
		int c = anm_get_animation_count(tl->nodes[n].node);
		if(c < min_anims) min_anims = c;
	}

	for(i = 0; i < count; i++) {
		const struct anm_timeline_event *ev = events + i;
		if(i > 0 && ev->start <= events[i - 1].start) {
			return 0;	/* starts must be strictly increasing */
		}
		if(ev->duration < 0 || ev->duration > TIME_LIMIT) {
			return 0;
		}
		if(llabs(ev->start) > TIME_LIMIT || llabs(ev->offset) > TIME_LIMIT) {
			return 0;
		}
		if(ev->animation < 0 || ev->animation >= min_anims) {
			return 0;
		}
	}
	return 1;
}

int anm_timeline_replace(struct anm_timeline *tl,
		const struct anm_timeline_event *events, size_t count)
{
	struct anm_timeline_event *copy;

	if(!tl) return -1;
	if(count > 0 && !events) return -1;
	if(!valid_event_table(tl, events, count)) {
		return -1;
	}

	copy = 0;
	if(count > 0) {
		copy = malloc(count * sizeof *copy);
		if(!copy) return -1;
		memcpy(copy, events, count * sizeof *copy);
	}

	free(tl->events);
	tl->events = copy;
	tl->event_count = count;

	/* the expression changed; drop any matrices cached under the old one */
	anm_invalidate_node_cache(tl->root);
	return 0;
}

void anm_timeline_destroy(struct anm_timeline *tl)
{
	struct anm_timeline **pp;
	int i;

	if(!tl) return;

	for(pp = &registry; *pp; pp = &(*pp)->reg_next) {
		if(*pp == tl) {
			*pp = tl->reg_next;
			break;
		}
	}

	for(i = 0; i < tl->node_count; i++) {
		struct anm_node *n = tl->nodes[i].node;
		const struct saved_state *s = &tl->nodes[i].saved;
		n->cur_anim[0] = s->cur_anim[0];
		n->cur_anim[1] = s->cur_anim[1];
		n->cur_anim_offset[0] = s->cur_anim_offset[0];
		n->cur_anim_offset[1] = s->cur_anim_offset[1];
		n->cur_mix = s->cur_mix;
		n->blend_dur = s->blend_dur;
	}

	anm_invalidate_node_cache(tl->root);

	free(tl->events);
	free(tl->nodes);
	free(tl);
}

/* recursive fold over the hierarchy, accumulating world matrix + derivative */
static void evaluate_subtree(const struct anm_timeline *tl, struct anm_node *node,
		anm_time_t tm, int side,
		const float *parent_w, const float *parent_wd,
		const struct anm_node *target, struct anm_timeline_kinematics *out,
		int *found)
{
	struct prs_vd prs;
	float local[16], local_d[16], world[16], world_d[16], term[16];
	struct anm_node *child;
	int i;

	evaluate_node(tl, node, tm, side, &prs);
	local_matrix(node, &prs, local, local_d);

	if(parent_w) {
		cgm_mcopy(world, local);
		cgm_mmul(world, parent_w);			/* W = M * Wp */

		cgm_mcopy(term, local_d);
		cgm_mmul(term, parent_w);			/* M_dot * Wp */
		cgm_mcopy(world_d, local);
		cgm_mmul(world_d, parent_wd);		/* M * Wp_dot */
		matrix_add(world_d, term);
	} else {
		cgm_mcopy(world, local);
		cgm_mcopy(world_d, local_d);
	}

	if(node == target) {
		for(i = 0; i < 3; i++) {
			out->position[i] = prs.pos.v[i];
			out->scale[i] = prs.scl.v[i];
			out->linear_velocity[i] = prs.pos.d[i];
			out->scale_velocity[i] = prs.scl.d[i];
			out->angular_velocity[i] = prs.rot.omega[i];
		}
		for(i = 0; i < 4; i++) out->rotation[i] = prs.rot.q[i];
		cgm_mcopy(out->world, world);
		cgm_mcopy(out->world_derivative, world_d);
		*found = 1;
	}

	for(child = node->child; child; child = child->next) {
		evaluate_subtree(tl, child, tm, side, world, world_d,
				target, out, found);
	}
}

int anm_timeline_get_kinematics(struct anm_timeline *tl,
		const struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_kinematics *out)
{
	int found = 0;

	if(!tl || !node || !out) return -1;
	if(side != ANM_SIDE_LEFT && side != ANM_SIDE_RIGHT) return -1;
	if(llabs(time) > TIME_LIMIT) return -1;
	if(!subtree_contains(tl->root, node)) return -1;

	evaluate_subtree(tl, tl->root, time, side, 0, 0, node, out, &found);
	return found ? 0 : -1;
}

/* ---- bridge used by the legacy node getters while a timeline is attached ---- */

static struct anm_timeline *find_timeline(const struct anm_node *node)
{
	struct anm_timeline *it;
	for(it = registry; it; it = it->reg_next) {
		if(subtree_contains(it->root, node)) {
			return it;
		}
	}
	return 0;
}

int anm_timeline_node_attached(const struct anm_node *node)
{
	return find_timeline(node) != 0;
}

void anm_timeline_node_position(const struct anm_node *node, anm_time_t tm,
		float *pos)
{
	struct anm_timeline *tl = find_timeline(node);
	struct prs_vd prs;
	if(!tl) return;
	evaluate_node(tl, (struct anm_node *)node, tm, ANM_SIDE_RIGHT, &prs);
	pos[0] = prs.pos.v[0];
	pos[1] = prs.pos.v[1];
	pos[2] = prs.pos.v[2];
}

void anm_timeline_node_rotation(const struct anm_node *node, anm_time_t tm,
		float *quat)
{
	struct anm_timeline *tl = find_timeline(node);
	struct prs_vd prs;
	if(!tl) return;
	evaluate_node(tl, (struct anm_node *)node, tm, ANM_SIDE_RIGHT, &prs);
	quat[0] = prs.rot.q[0];
	quat[1] = prs.rot.q[1];
	quat[2] = prs.rot.q[2];
	quat[3] = prs.rot.q[3];
}

void anm_timeline_node_scaling(const struct anm_node *node, anm_time_t tm,
		float *scale)
{
	struct anm_timeline *tl = find_timeline(node);
	struct prs_vd prs;
	if(!tl) return;
	evaluate_node(tl, (struct anm_node *)node, tm, ANM_SIDE_RIGHT, &prs);
	scale[0] = prs.scl.v[0];
	scale[1] = prs.scl.v[1];
	scale[2] = prs.scl.v[2];
}
