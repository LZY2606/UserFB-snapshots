/*
libanim - independent animation transition sequence
Copyright (C) 2026 John Tsiombikas <nuclear@member.fsf.org>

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

/*
Implementation notes
-------------------
The sequence is evaluated as a nested expression over the copied event
table without ever building a blend tree or baking poses:

	F0(t) = PRS of the initial animation sampled at t - initial_offset
	Fi(t) = Fi-1(t) blended toward event i's animation sampled at
			t - event.offset with weight w_i(t) = clamp((t-start)/dur,0,1)

Every source layer is re-sampled at the absolute query time, so an
interrupted source keeps evolving exactly as its own tracks/blends dictate.

All evaluation math is done in double precision; the public float arrays
are filled at the boundary. Derivatives are analytic with respect to
seconds (track times are milliseconds, hence the *1000 conversion).
Rotation layers use the same shortest-arc slerp convention as cgm_qslerp
(flip the first endpoint when the dot product is negative), and the slerp
expression is differentiated in full: both moving endpoints, the weight,
and the arc angle which itself depends on the endpoints.
*/
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "timeline.h"
#include "anim.h"

#define TL_MAX_EVENTS		256
#define TL_TIME_LIMIT		1000000000LL	/* ms */
#define TL_MS_PER_SEC		1000.0

/* ---- double precision vector / quaternion / matrix helpers ---- */

typedef struct {
	double x, y, z;
} v3d;

typedef struct {
	double x, y, z, w;
} q4d;

struct tl_event {
	anm_time_t start;
	anm_time_t duration;
	anm_time_t offset;
	int animation;
};

struct anm_timeline {
	struct anm_node *root;
	int initial_animation;
	anm_time_t initial_offset;

	struct tl_event *events;	/* copied, whole-table replacement */
	size_t count;
};

/* A sampled PRS expression together with its analytic time derivatives.
 * dq is the raw derivative of the (possibly slerped) quaternion components
 * with respect to seconds.
 */
struct prs {
	v3d p;
	q4d q;
	v3d s;
	v3d dp;
	q4d dq;
	v3d ds;
};

static void prs_set_identity(struct prs *p)
{
	p->p.x = p->p.y = p->p.z = 0.0;
	p->q.x = p->q.y = p->q.z = 0.0;
	p->q.w = 1.0;
	p->s.x = p->s.y = p->s.z = 1.0;
	p->dp.x = p->dp.y = p->dp.z = 0.0;
	p->dq.x = p->dq.y = p->dq.z = p->dq.w = 0.0;
	p->ds.x = p->ds.y = p->ds.z = 0.0;
}

static q4d q_mul(const q4d *a, const q4d *b)
{
	q4d r;
	r.x = a->w * b->x + b->w * a->x + a->y * b->z - a->z * b->y;
	r.y = a->w * b->y + b->w * a->y + a->z * b->x - a->x * b->z;
	r.z = a->w * b->z + b->w * a->z + a->x * b->y - a->y * b->x;
	r.w = a->w * b->w - a->x * b->x - a->y * b->y - a->z * b->z;
	return r;
}

static q4d q_inverse(const q4d *q)
{
	double n2 = q->x * q->x + q->y * q->y + q->z * q->z + q->w * q->w;
	q4d r;
	if(n2 <= 0.0) {
		r.x = r.y = r.z = 0.0;
		r.w = 1.0;
		return r;
	}
	{
		double inv = 1.0 / n2;
		r.x = -q->x * inv;
		r.y = -q->y * inv;
		r.z = -q->z * inv;
		r.w = q->w * inv;
	}
	return r;
}

/* Shortest-arc slerp with the exact cgm_qslerp branch convention, plus the
 * total time derivative of the result when endpoints and weight move.
 *
 * A/B are the endpoint quaternions and Ad/Bd their derivatives per second;
 * w is the slerp parameter and wdot its derivative per second.
 */
static void q_slerp_mix(q4d *res, q4d *dres, const q4d *a, const q4d *ad,
		const q4d *b, const q4d *bd, double w, double wdot)
{
	double dot = a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w;
	q4d a0 = *a;
	q4d ad0 = *ad;
	int flipped = 0;

	if(dot < 0.0) {
		/* interpolate across the shortest arc by negating the first endpoint */
		a0.x = -a->x; a0.y = -a->y; a0.z = -a->z; a0.w = -a->w;
		ad0.x = -ad->x; ad0.y = -ad->y; ad0.z = -ad->z; ad0.w = -ad->w;
		dot = -dot;
		flipped = 1;
	}
	if(dot < -1.0) dot = -1.0;
	if(dot > 1.0) dot = 1.0;

	{
		double theta = acos(dot);
		double st = sin(theta);

		if(st == 0.0) {
			/* degenerate coincident endpoints: same linear fallback as cgm_qslerp */
			double omw = 1.0 - w;
			res->x = a0.x * omw + b->x * w;
			res->y = a0.y * omw + b->y * w;
			res->z = a0.z * omw + b->z * w;
			res->w = a0.w * omw + b->w * w;

			dres->x = -wdot * a0.x + omw * ad0.x + wdot * b->x + w * bd->x;
			dres->y = -wdot * a0.y + omw * ad0.y + wdot * b->y + w * bd->y;
			dres->z = -wdot * a0.z + omw * ad0.z + wdot * b->z + w * bd->z;
			dres->w = -wdot * a0.w + omw * ad0.w + wdot * b->w + w * bd->w;
			(void)flipped;
			return;
		}

		{
			double alpha = (1.0 - w) * theta;
			double beta = w * theta;
			double c1 = sin(alpha) / st;
			double c2 = sin(beta) / st;

			res->x = c1 * a0.x + c2 * b->x;
			res->y = c1 * a0.y + c2 * b->y;
			res->z = c1 * a0.z + c2 * b->z;
			res->w = c1 * a0.w + c2 * b->w;

			/* derivative of the arc angle from the moving endpoints */
			{
				double ddot = ad0.x * b->x + a0.x * bd->x +
					ad0.y * b->y + a0.y * bd->y +
					ad0.z * b->z + a0.z * bd->z +
					ad0.w * b->w + a0.w * bd->w;
				double thetad = -ddot / st;
				double ct = cos(theta);

				double alphad = -wdot * theta + (1.0 - w) * thetad;
				double betad = wdot * theta + w * thetad;

				double dc1 = cos(alpha) * alphad / st -
					sin(alpha) * ct * thetad / (st * st);
				double dc2 = cos(beta) * betad / st -
					sin(beta) * ct * thetad / (st * st);

				dres->x = dc1 * a0.x + c1 * ad0.x + dc2 * b->x + c2 * bd->x;
				dres->y = dc1 * a0.y + c1 * ad0.y + dc2 * b->y + c2 * bd->y;
				dres->z = dc1 * a0.z + c1 * ad0.z + dc2 * b->z + c2 * bd->z;
				dres->w = dc1 * a0.w + c1 * ad0.w + dc2 * b->w + c2 * bd->w;
			}
		}
	}
}

/* Linear PRS blend (position/scale) with analytic derivative. */
static void blend_vec3(v3d *a, const v3d *b, double w, double wdot,
		v3d *da, const v3d *db)
{
	double a0[3] = { a->x, a->y, a->z };
	double b0[3] = { b->x, b->y, b->z };
	double da0[3] = { da->x, da->y, da->z };
	double db0[3] = { db->x, db->y, db->z };
	double r[3], dr[3];
	int i;

	for(i = 0; i < 3; i++) {
		r[i] = a0[i] + (b0[i] - a0[i]) * w;
		dr[i] = da0[i] + (db0[i] - da0[i]) * w + (b0[i] - a0[i]) * wdot;
	}
	a->x = r[0]; a->y = r[1]; a->z = r[2];
	da->x = dr[0]; da->y = dr[1]; da->z = dr[2];
}

static void blend_prs_layer(struct prs *a, const struct prs *b, double w, double wdot)
{
	blend_vec3(&a->p, &b->p, w, wdot, &a->dp, &b->dp);
	blend_vec3(&a->s, &b->s, w, wdot, &a->ds, &b->ds);
	q_slerp_mix(&a->q, &a->dq, &a->q, &a->dq, &b->q, &b->dq, w, wdot);
}

/* ---- track sampling with one-sided limits and analytic derivatives ---- */

/* Evaluate one scalar LINEAR/CLAMP track at time tm (ms).
 * side selects the left (-1) or right (+1) limit at exact key knots.
 * Returns the value and stores the per-second derivative in *dsec.
 */
static double scalar_sample(const struct anm_track *tr, anm_time_t tm,
		int side, double *dsec)
{
	int last;
	anm_time_t t0, tN;

	*dsec = 0.0;

	if(tr->count == 0) {
		return (double)tr->def_val;
	}

	last = tr->count - 1;
	t0 = tr->keys[0].time;
	tN = tr->keys[last].time;

	if(t0 == tN) {
		return (double)tr->keys[0].val;
	}

	if(tm < t0) {
		return (double)tr->keys[0].val;	/* clamped extrapolation */
	}
	if(tm > tN) {
		return (double)tr->keys[last].val;	/* clamped extrapolation */
	}

	if(tm == t0) {
		if(side > 0) {
			double dt = (double)(tr->keys[1].time - t0);
			*dsec = ((double)tr->keys[1].val - (double)tr->keys[0].val) / dt * TL_MS_PER_SEC;
		}
		return (double)tr->keys[0].val;
	}

	if(tm == tN) {
		if(side < 0) {
			double dt = (double)(tN - tr->keys[last - 1].time);
			*dsec = ((double)tr->keys[last].val - (double)tr->keys[last - 1].val) / dt * TL_MS_PER_SEC;
		}
		return (double)tr->keys[last].val;
	}

	{
		int k = anm_get_key_interval(tr, tm);
		if(k < 0) k = 0;
		if(k >= last) k = last - 1;

		/* exact interior key, left limit: use the segment ending here */
		if(tm == tr->keys[k].time && side < 0 && k > 0) {
			int j = k - 1;
			double dt = (double)(tr->keys[j + 1].time - tr->keys[j].time);
			*dsec = ((double)tr->keys[j + 1].val - (double)tr->keys[j].val) / dt * TL_MS_PER_SEC;
			return (double)tr->keys[k].val;
		}

		{
			double dt = (double)(tr->keys[k + 1].time - tr->keys[k].time);
			double u = (double)(tm - tr->keys[k].time) / dt;
			double v0 = (double)tr->keys[k].val;
			double v1 = (double)tr->keys[k + 1].val;
			*dsec = (v1 - v0) / dt * TL_MS_PER_SEC;
			return v0 + (v1 - v0) * u;
		}
	}
}

static q4d rotation_key(const struct anm_animation *anim, int idx)
{
	const struct anm_track *tx = anim->tracks + ANM_TRACK_ROT_X;
	const struct anm_track *ty = anim->tracks + ANM_TRACK_ROT_Y;
	const struct anm_track *tz = anim->tracks + ANM_TRACK_ROT_Z;
	const struct anm_track *tw = anim->tracks + ANM_TRACK_ROT_W;
	q4d q;
	q.x = (double)tx->keys[idx].val;
	q.y = (double)ty->keys[idx].val;
	q.z = (double)tz->keys[idx].val;
	q.w = (double)tw->keys[idx].val;
	return q;
}

static q4d rotation_default(const struct anm_animation *anim)
{
	q4d q;
	q.x = (double)anim->tracks[ANM_TRACK_ROT_X].def_val;
	q.y = (double)anim->tracks[ANM_TRACK_ROT_Y].def_val;
	q.z = (double)anim->tracks[ANM_TRACK_ROT_Z].def_val;
	q.w = (double)anim->tracks[ANM_TRACK_ROT_W].def_val;
	return q;
}

/* Sample the four synchronized rotation tracks with per-second derivative. */
static void rotation_sample(const struct anm_animation *anim, anm_time_t tm,
		int side, q4d *q, q4d *dq)
{
	const struct anm_track *tx = anim->tracks + ANM_TRACK_ROT_X;
	int last;
	anm_time_t t0, tN;
	q4d zero = { 0.0, 0.0, 0.0, 0.0 };

	dq->x = dq->y = dq->z = dq->w = 0.0;

	if(tx->count == 0) {
		*q = rotation_default(anim);
		return;
	}

	last = tx->count - 1;
	t0 = tx->keys[0].time;
	tN = tx->keys[last].time;

	if(t0 == tN) {
		*q = rotation_key(anim, 0);
		return;
	}

	if(tm < t0) {
		*q = rotation_key(anim, 0);
		return;
	}
	if(tm > tN) {
		*q = rotation_key(anim, last);
		return;
	}

	if(tm == t0) {
		if(side > 0) {
			double dt = (double)(tx->keys[1].time - t0);
			q4d q0 = rotation_key(anim, 0);
			q4d q1 = rotation_key(anim, 1);
			q_slerp_mix(q, dq, &q0, &zero, &q1, &zero, 0.0, TL_MS_PER_SEC / dt);
		} else {
			*q = rotation_key(anim, 0);
		}
		return;
	}

	if(tm == tN) {
		if(side < 0) {
			double dt = (double)(tN - tx->keys[last - 1].time);
			q4d q0 = rotation_key(anim, last - 1);
			q4d q1 = rotation_key(anim, last);
			q_slerp_mix(q, dq, &q0, &zero, &q1, &zero, 1.0, TL_MS_PER_SEC / dt);
		} else {
			*q = rotation_key(anim, last);
		}
		return;
	}

	{
		int k = anm_get_key_interval(tx, tm);
		if(k < 0) k = 0;
		if(k >= last) k = last - 1;

		if(tm == tx->keys[k].time && side < 0 && k > 0) {
			int j = k - 1;
			double dt = (double)(tx->keys[j + 1].time - tx->keys[j].time);
			q4d q0 = rotation_key(anim, j);
			q4d q1 = rotation_key(anim, j + 1);
			q_slerp_mix(q, dq, &q0, &zero, &q1, &zero, 1.0, TL_MS_PER_SEC / dt);
			return;
		}

		{
			double dt = (double)(tx->keys[k + 1].time - tx->keys[k].time);
			double u = (double)(tm - tx->keys[k].time) / dt;
			q4d q0 = rotation_key(anim, k);
			q4d q1 = rotation_key(anim, k + 1);
			q_slerp_mix(q, dq, &q0, &zero, &q1, &zero, u, TL_MS_PER_SEC / dt);
		}
	}
}

/* Sample all ten tracks of one animation at an already offset-shifted time. */
static void eval_animation_prs(const struct anm_animation *anim,
		anm_time_t tm, int side, struct prs *out)
{
	out->p.x = scalar_sample(anim->tracks + ANM_TRACK_POS_X, tm, side, &out->dp.x);
	out->p.y = scalar_sample(anim->tracks + ANM_TRACK_POS_Y, tm, side, &out->dp.y);
	out->p.z = scalar_sample(anim->tracks + ANM_TRACK_POS_Z, tm, side, &out->dp.z);

	out->s.x = scalar_sample(anim->tracks + ANM_TRACK_SCL_X, tm, side, &out->ds.x);
	out->s.y = scalar_sample(anim->tracks + ANM_TRACK_SCL_Y, tm, side, &out->ds.y);
	out->s.z = scalar_sample(anim->tracks + ANM_TRACK_SCL_Z, tm, side, &out->ds.z);

	rotation_sample(anim, tm, side, &out->q, &out->dq);
}

/* ---- timeline chain evaluation for one node ---- */

static int eval_timeline_node(struct anm_timeline *tl, const struct anm_node *node,
		anm_time_t time, int side, struct prs *out)
{
	int ai = tl->initial_animation;

	if(ai < 0 || ai >= anm_get_animation_count(node)) {
		return -1;
	}

	/* F0: initial animation at time - initial_offset */
	eval_animation_prs(node->animations + ai, time - tl->initial_offset, side, out);

	/* Fold every event layer in order. The accumulated expression is the
	 * only state; no blend tree is allocated or expanded.
	 */
	for(size_t i = 0; i < tl->count; i++) {
		const struct tl_event *e = tl->events + i;
		struct prs target;
		double w, wdot;

		if(time < e->start) {
			/* Fi = Fi-1 */
			continue;
		}

		if(e->duration == 0) {
			/* hard cut: from start on, take the new action directly */
			if(side < 0 && time == e->start) {
				continue;	/* left limit is the previous expression */
			}
			if(e->animation < 0 || e->animation >= anm_get_animation_count(node)) {
				return -1;
			}
			eval_animation_prs(node->animations + e->animation,
					time - e->offset, side, &target);
			*out = target;
			continue;
		}

		{
			anm_time_t end = e->start + e->duration;

			if(time == e->start) {
				if(side < 0) {
					/* left limit of the ramp: weight is still clamped to 0 */
					continue;
				}
				w = 0.0;
				wdot = TL_MS_PER_SEC / (double)e->duration;	/* right slope */
			} else if(time >= end) {
				if(time == end && side < 0) {
					/* left limit at the ramp end keeps the incoming slope */
					w = 1.0;
					wdot = TL_MS_PER_SEC / (double)e->duration;
				} else {
					w = 1.0;	/* clamped */
					wdot = 0.0;
				}
			} else {
				w = (double)(time - e->start) / (double)e->duration;
				wdot = TL_MS_PER_SEC / (double)e->duration;
			}
		}

		if(e->animation < 0 || e->animation >= anm_get_animation_count(node)) {
			return -1;
		}
		eval_animation_prs(node->animations + e->animation,
				time - e->offset, side, &target);
		blend_prs_layer(out, &target, w, wdot);
	}

	return 0;
}

/* Read-only PRS evaluation for ancestors outside a borrowed subtree.
 * These nodes keep using the legacy active-slot state; we replicate the
 * result of the legacy getters (including the optional two-slot blend)
 * without touching any legacy playback state.
 */
static void eval_legacy_node(const struct anm_node *node, anm_time_t time,
		int side, struct prs *out)
{
	int count = anm_get_animation_count(node);
	int a0 = node->cur_anim[0];

	prs_set_identity(out);

	if(a0 < 0 || a0 >= count) {
		return;
	}

	eval_animation_prs(node->animations + a0, time - node->cur_anim_offset[0],
			side, out);

	{
		int a1 = node->cur_anim[1];
		if(a1 >= 0 && a1 < count) {
			struct prs blend;
			double w, wdot = 0.0;

			eval_animation_prs(node->animations + a1,
					time - node->cur_anim_offset[1], side, &blend);

			if(node->blend_dur >= 0) {
				/* armed high-level transition; mirror animation_time() */
				anm_time_t start = node->cur_anim_offset[1];
				anm_time_t dur = node->blend_dur;

				if(dur <= 0) {
					w = (time >= start) ? 1.0 : 0.0;
				} else {
					anm_time_t end = start + dur;
					if(time <= start) {
						w = 0.0;
						wdot = (time == start && side > 0) ?
							TL_MS_PER_SEC / (double)dur : 0.0;
					} else if(time >= end) {
						w = 1.0;
						wdot = (time == end && side < 0) ?
							TL_MS_PER_SEC / (double)dur : 0.0;
					} else {
						w = (double)(time - start) / (double)dur;
						wdot = TL_MS_PER_SEC / (double)dur;
					}
				}
			} else {
				w = (double)node->cur_mix;	/* explicit static two-slot mix */
			}

			blend_prs_layer(out, &blend, w, wdot);
		}
	}
}

/* ---- matrix composition with analytic derivative ---- */

/* Matrices are 16 floats/doubles in OpenGL column-major order:
 * element (row r, column c) lives at m[4*c + r], and m4_mul computes
 * the standard mathematical product out = a * b.
 */
static void m4_identity(double m[16])
{
	static const double id[16] = {
		1.0, 0.0, 0.0, 0.0,
		0.0, 1.0, 0.0, 0.0,
		0.0, 0.0, 1.0, 0.0,
		0.0, 0.0, 0.0, 1.0
	};
	memcpy(m, id, sizeof(id));
}

static void m4_zero(double m[16])
{
	memset(m, 0, 16 * sizeof(double));
}

static void m4_mul(double out[16], const double a[16], const double b[16])
{
	double r[16];
	int c, row, k;
	for(c = 0; c < 4; c++) {
		for(row = 0; row < 4; row++) {
			double s = 0.0;
			for(k = 0; k < 4; k++) {
				s += a[4 * k + row] * b[4 * c + k];
			}
			r[4 * c + row] = s;
		}
	}
	memcpy(out, r, sizeof(r));
}

static void m4_translation(double m[16], double x, double y, double z)
{
	m4_identity(m);
	m[12] = x;
	m[13] = y;
	m[14] = z;
}

/* derivative of T(x(t),y(t),z(t)): only the translation column moves */
static void m4_translation_deriv(double m[16], double x, double y, double z)
{
	m4_zero(m);
	m[12] = x;
	m[13] = y;
	m[14] = z;
}

static void m4_scale(double m[16], double x, double y, double z)
{
	m4_zero(m);
	m[0] = x;
	m[5] = y;
	m[10] = z;
	m[15] = 1.0;
}

static void m4_scale_deriv(double m[16], double x, double y, double z)
{
	m4_zero(m);
	m[0] = x;
	m[5] = y;
	m[10] = z;
}

/* Same entries as cgm_mrotation_quat, in double precision. */
static void m4_quat(double m[16], const q4d *q)
{
	double xsq2 = 2.0 * q->x * q->x;
	double ysq2 = 2.0 * q->y * q->y;
	double zsq2 = 2.0 * q->z * q->z;

	m[3] = m[7] = m[11] = m[12] = m[13] = m[14] = 0.0;
	m[15] = 1.0;

	m[0] = 1.0 - ysq2 - zsq2;
	m[1] = 2.0 * q->x * q->y + 2.0 * q->w * q->z;
	m[2] = 2.0 * q->z * q->x - 2.0 * q->w * q->y;
	m[4] = 2.0 * q->x * q->y - 2.0 * q->w * q->z;
	m[5] = 1.0 - xsq2 - zsq2;
	m[6] = 2.0 * q->y * q->z + 2.0 * q->w * q->x;
	m[8] = 2.0 * q->z * q->x + 2.0 * q->w * q->y;
	m[9] = 2.0 * q->y * q->z - 2.0 * q->w * q->x;
	m[10] = 1.0 - xsq2 - ysq2;
}

/* Analytic derivative of m4_quat with respect to time, given q_dot. */
static void m4_quat_deriv(double m[16], const q4d *q, const q4d *qd)
{
	m4_zero(m);

	m[0] = -4.0 * q->y * qd->y - 4.0 * q->z * qd->z;
	m[5] = -4.0 * q->x * qd->x - 4.0 * q->z * qd->z;
	m[10] = -4.0 * q->x * qd->x - 4.0 * q->y * qd->y;

	m[1] = 2.0 * (qd->x * q->y + q->x * qd->y +
			qd->w * q->z + q->w * qd->z);
	m[2] = 2.0 * (qd->z * q->x + q->z * qd->x -
			qd->w * q->y - q->w * qd->y);
	m[4] = 2.0 * (qd->x * q->y + q->x * qd->y -
			qd->w * q->z - q->w * qd->z);
	m[6] = 2.0 * (qd->y * q->z + q->y * qd->z +
			qd->w * q->x + q->w * qd->x);
	m[8] = 2.0 * (qd->z * q->x + q->z * qd->x +
			qd->w * q->y + q->w * qd->y);
	m[9] = 2.0 * (qd->y * q->z + q->y * qd->z -
			qd->w * q->x - q->w * qd->x);
	/* m[3,7,11,12,13,14,15] stay zero */
}

/* Advance the accumulated product (M, Md) by one local factor (F, Fd):
 *	M'  = M * F
 *	Md' = Md * F + M * Fd
 * This is the product rule used both for the pivot/PRS composition and
 * for the parent chain.
 */
static void product_apply(double m[16], double md[16],
		const double f[16], const double fd[16])
{
	double nm[16], nmd[16], tmp[16];
	int i;

	m4_mul(nm, m, f);
	m4_mul(nmd, md, f);
	m4_mul(tmp, m, fd);
	for(i = 0; i < 16; i++) {
		nmd[i] += tmp[i];
	}
	memcpy(m, nm, sizeof(nm));
	memcpy(md, nmd, sizeof(nmd));
}

/* Build the node local matrix and its derivative from the sampled PRS.
 * This mirrors anm_get_node_matrix exactly:
 *	L = T(pos) * T(pivot) * R(rot) * S(scale) * T(-pivot)
 * (the library builds T(pivot)*R*S with pos added to the translation and
 * then effectively post-multiplies T(-pivot)).
 */
static void compose_local(const struct prs *pr, const float pivot[3],
		double lmat[16], double lder[16])
{
	double m[16], md[16], f[16], fd[16];

	m4_identity(m);
	m4_zero(md);

	m4_translation(f, pr->p.x, pr->p.y, pr->p.z);
	m4_translation_deriv(fd, pr->dp.x, pr->dp.y, pr->dp.z);
	product_apply(m, md, f, fd);

	m4_translation(f, (double)pivot[0], (double)pivot[1], (double)pivot[2]);
	m4_zero(fd);
	product_apply(m, md, f, fd);

	m4_quat(f, &pr->q);
	m4_quat_deriv(fd, &pr->q, &pr->dq);
	product_apply(m, md, f, fd);

	m4_scale(f, pr->s.x, pr->s.y, pr->s.z);
	m4_scale_deriv(fd, pr->ds.x, pr->ds.y, pr->ds.z);
	product_apply(m, md, f, fd);

	m4_translation(f, -(double)pivot[0], -(double)pivot[1], -(double)pivot[2]);
	m4_zero(fd);
	product_apply(m, md, f, fd);

	memcpy(lmat, m, sizeof(m));
	memcpy(lder, md, sizeof(md));
}

/* ---- validation ---- */

static int track_mode_supported(const struct anm_track *tr)
{
	return tr->interp == ANM_INTERP_LINEAR && tr->extrap == ANM_EXTRAP_CLAMP;
}

/* Rotation tracks must either all be empty (default constants) or carry
 * four components with identical key counts and synchronized key times.
 */
static int rotation_layout_supported(const struct anm_animation *anim)
{
	const struct anm_track *t[4];
	int i, k, count;

	t[0] = anim->tracks + ANM_TRACK_ROT_X;
	t[1] = anim->tracks + ANM_TRACK_ROT_Y;
	t[2] = anim->tracks + ANM_TRACK_ROT_Z;
	t[3] = anim->tracks + ANM_TRACK_ROT_W;

	count = t[0]->count;
	if(count == 0) {
		for(i = 1; i < 4; i++) {
			if(t[i]->count != 0) {
				return -1;
			}
		}
		return 0;
	}

	for(i = 1; i < 4; i++) {
		if(t[i]->count != count) {
			return -1;
		}
	}
	for(k = 0; k < count; k++) {
		anm_time_t tm = t[0]->keys[k].time;
		for(i = 1; i < 4; i++) {
			if(t[i]->keys[k].time != tm) {
				return -1;
			}
		}
	}
	return 0;
}

static int animation_usable_on_node(const struct anm_node *node, int aidx)
{
	int count = anm_get_animation_count(node);
	int i;
	const struct anm_animation *anim;

	if(aidx < 0 || aidx >= count) {
		return -1;
	}
	anim = node->animations + aidx;

	for(i = 0; i < ANM_NUM_TRACKS; i++) {
		if(!track_mode_supported(anim->tracks + i)) {
			return -1;
		}
	}
	if(rotation_layout_supported(anim) != 0) {
		return -1;
	}
	return 0;
}

static int walk_tree(struct anm_node *node,
		int (*visit)(struct anm_node *node, void *arg), void *arg)
{
	struct anm_node *child;

	if(!node) {
		return 0;
	}
	if(visit(node, arg) != 0) {
		return -1;
	}
	for(child = node->child; child; child = child->next) {
		if(walk_tree(child, visit, arg) != 0) {
			return -1;
		}
	}
	return 0;
}

struct create_check_ctx {
	int initial_animation;
};

static int create_check_node(struct anm_node *node, void *arg)
{
	struct create_check_ctx *ctx = arg;

	if(node->anm_timeline != NULL) {
		return -1;	/* already owned by another timeline */
	}
	if(node->blend_dur >= 0) {
		return -1;	/* armed legacy high-level automatic transition */
	}
	if(animation_usable_on_node(node, ctx->initial_animation) != 0) {
		return -1;
	}
	return 0;
}

static int attach_node(struct anm_node *node, void *arg)
{
	node->anm_timeline = (struct anm_timeline *)arg;
	return 0;
}

static int detach_node(struct anm_node *node, void *arg)
{
	if(node->anm_timeline == (struct anm_timeline *)arg) {
		node->anm_timeline = NULL;
	}
	return 0;
}

struct event_check_ctx {
	int animation;
};

static int event_check_node(struct anm_node *node, void *arg)
{
	struct event_check_ctx *ctx = arg;
	return animation_usable_on_node(node, ctx->animation);
}

static int event_fields_valid(const struct anm_timeline_event *e)
{
	if(e->start < -TL_TIME_LIMIT || e->start > TL_TIME_LIMIT) {
		return -1;
	}
	if(e->duration < 0 || e->duration > TL_TIME_LIMIT) {
		return -1;
	}
	if(e->offset < -TL_TIME_LIMIT || e->offset > TL_TIME_LIMIT) {
		return -1;
	}
	return 0;
}

/* ---- public API ---- */

struct anm_timeline *anm_timeline_create(struct anm_node *root,
		int initial_animation, anm_time_t initial_offset)
{
	struct anm_timeline *tl;
	struct create_check_ctx ctx;

	if(!root) {
		return NULL;
	}
	if(initial_offset < -TL_TIME_LIMIT || initial_offset > TL_TIME_LIMIT) {
		return NULL;
	}

	ctx.initial_animation = initial_animation;
	if(walk_tree(root, create_check_node, &ctx) != 0) {
		return NULL;
	}

	tl = calloc(1, sizeof(*tl));
	if(!tl) {
		return NULL;
	}

	tl->root = root;
	tl->initial_animation = initial_animation;
	tl->initial_offset = initial_offset;
	tl->events = NULL;
	tl->count = 0;

	/* Borrow the whole subtree. The walk cannot fail (attach always succeeds). */
	walk_tree(root, attach_node, tl);

	/* Drop any legacy matrix cache entries so queries through the redirected
	 * getters and anm_get_matrix immediately see timeline results.
	 */
	anm_invalidate_node_cache(root);

	return tl;
}

int anm_timeline_replace(struct anm_timeline *tl,
		const struct anm_timeline_event *events, size_t count)
{
	size_t i;
	struct tl_event *newtab = NULL;

	if(!tl) {
		return -1;
	}
	if(count > TL_MAX_EVENTS) {
		return -1;
	}
	if(count != 0 && events == NULL) {
		return -1;
	}

	/* Validate the complete new table against the live tree before touching
	 * the old table, so any failure keeps the previous sequence and cache.
	 */
	for(i = 0; i < count; i++) {
		const struct anm_timeline_event *e = events + i;
		struct event_check_ctx ctx;

		if(event_fields_valid(e) != 0) {
			return -1;
		}
		if(i > 0 && e->start <= events[i - 1].start) {
			return -1;	/* starts must be strictly increasing */
		}
		ctx.animation = e->animation;
		if(walk_tree(tl->root, event_check_node, &ctx) != 0) {
			return -1;
		}
	}

	if(count != 0) {
		newtab = malloc(count * sizeof(*newtab));
		if(!newtab) {
			return -1;	/* old table untouched */
		}
		memcpy(newtab, events, count * sizeof(*newtab));
	}

	free(tl->events);
	tl->events = newtab;
	tl->count = count;

	/* Same-time replacement must be immediately visible through cached
	 * legacy matrices as well.
	 */
	anm_invalidate_node_cache(tl->root);
	return 0;
}

void anm_timeline_destroy(struct anm_timeline *tl)
{
	if(!tl) {
		return;
	}

	if(tl->root) {
		anm_invalidate_node_cache(tl->root);
		walk_tree(tl->root, detach_node, tl);
	}

	free(tl->events);
	free(tl);
}

int anm_timeline_eval_pose(struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_pose *pose)
{
	struct anm_timeline *tl;
	struct prs pr;

	if(!node || !pose) {
		return -1;
	}
	tl = node->anm_timeline;
	if(!tl) {
		return -1;	/* not attached: caller keeps the legacy path */
	}
	if(side != -1 && side != 1) {
		return -1;
	}
	if(eval_timeline_node(tl, node, time, side, &pr) != 0) {
		return -1;
	}

	pose->position[0] = (float)pr.p.x;
	pose->position[1] = (float)pr.p.y;
	pose->position[2] = (float)pr.p.z;
	pose->rotation[0] = (float)pr.q.x;
	pose->rotation[1] = (float)pr.q.y;
	pose->rotation[2] = (float)pr.q.z;
	pose->rotation[3] = (float)pr.q.w;
	pose->scale[0] = (float)pr.s.x;
	pose->scale[1] = (float)pr.s.y;
	pose->scale[2] = (float)pr.s.z;
	return 0;
}

int anm_timeline_get_kinematics(struct anm_timeline *tl,
		const struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_kinematics *out)
{
	int depth, i, idx, got_target = 0;
	const struct anm_node **chain;
	double wmat[16], wder[16];
	struct prs target;

	if(!tl || !node || !out) {
		return -1;
	}
	if(side != -1 && side != 1) {
		return -1;
	}
	/* Attribution check: the back-pointer is maintained by create/destroy
	 * for every node of the borrowed subtree.
	 */
	if(node->anm_timeline != tl) {
		return -1;
	}

	depth = 0;
	{
		const struct anm_node *n;
		for(n = node; n; n = n->parent) {
			depth++;
		}
	}

	chain = malloc((size_t)depth * sizeof(*chain));
	if(!chain) {
		return -1;	/* out untouched */
	}

	/* Collect the chain from the tree root down to the queried node. */
	idx = depth;
	{
		const struct anm_node *n;
		for(n = node; n; n = n->parent) {
			chain[--idx] = n;
		}
	}

	m4_identity(wmat);
	m4_zero(wder);
	prs_set_identity(&target);

	for(i = 0; i < depth; i++) {
		const struct anm_node *n = chain[i];
		struct prs pr;
		double lmat[16], lder[16];

		if(n->anm_timeline == tl) {
			if(eval_timeline_node(tl, n, time, side, &pr) != 0) {
				free(chain);
				return -1;
			}
		} else {
			/* ancestor above the borrowed root: ordinary legacy state */
			eval_legacy_node(n, time, side, &pr);
		}

		compose_local(&pr, n->pivot, lmat, lder);
		product_apply(wmat, wder, lmat, lder);

		if(n == node) {
			target = pr;
			got_target = 1;
		}
	}

	free(chain);

	if(!got_target) {
		return -1;	/* impossible after the attribution check */
	}

	/* Parent-frame angular velocity from q_dot = 0.5 * (omega,0) * q:
	 * omega = 2 * vector(q_dot * q^{-1}).
	 */
	{
		q4d qi = q_inverse(&target.q);
		q4d qw = q_mul(&target.dq, &qi);
		out->angular_velocity[0] = (float)(2.0 * qw.x);
		out->angular_velocity[1] = (float)(2.0 * qw.y);
		out->angular_velocity[2] = (float)(2.0 * qw.z);
	}

	out->position[0] = (float)target.p.x;
	out->position[1] = (float)target.p.y;
	out->position[2] = (float)target.p.z;

	out->rotation[0] = (float)target.q.x;
	out->rotation[1] = (float)target.q.y;
	out->rotation[2] = (float)target.q.z;
	out->rotation[3] = (float)target.q.w;

	out->scale[0] = (float)target.s.x;
	out->scale[1] = (float)target.s.y;
	out->scale[2] = (float)target.s.z;

	out->linear_velocity[0] = (float)target.dp.x;
	out->linear_velocity[1] = (float)target.dp.y;
	out->linear_velocity[2] = (float)target.dp.z;

	out->scale_velocity[0] = (float)target.ds.x;
	out->scale_velocity[1] = (float)target.ds.y;
	out->scale_velocity[2] = (float)target.ds.z;

	for(i = 0; i < 16; i++) {
		out->world[i] = (float)wmat[i];
		out->world_derivative[i] = (float)wder[i];
	}

	return 0;
}
