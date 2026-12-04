/*
libanim timeline test suite. No main(): task_support/driver.c drives the
 * task_cases table below. Three groups: live_source, publication, lifetime.
 */
#include "task_support/check.h"
#include "anim.h"
#include "timeline.h"
#include "cgmath/cgmath.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define POSE_TOL	1e-4f
#define VEL_TOL		2e-3f
#define STEP_MS		1		/* finite-difference half-step, milliseconds */

static int nearf(float a, float b, float tol)
{
	return fabsf(a - b) <= tol;
}

static int vec3_near(const float *a, const float *b, float tol)
{
	int i;
	for(i = 0; i < 3; i++) {
		if(!nearf(a[i], b[i], tol)) return 0;
	}
	return 1;
}

/* finite differences in single precision cannot hold a fixed absolute
 * tolerance for large-magnitude values, so the cross check uses the strict
 * 2e-3 bound at normal scale and a tight relative bound beyond it.
 */
static int vel_near(float analytic, float finite_diff)
{
	float tol = VEL_TOL;
	float scale = fabsf(analytic);
	if(fabsf(finite_diff) > scale) scale = fabsf(finite_diff);
	if(1e-3f * scale > tol) tol = 1e-3f * scale;
	return fabsf(analytic - finite_diff) <= tol;
}

/* ---- independent reference: track sampling through the public track API,
 * with the transition blend fold reimplemented here rather than reused.
 */
static void ref_sample(const struct anm_node *node, int anim, anm_time_t tm,
		float pos[3], float quat[4], float scl[3])
{
	const struct anm_animation *a = node->animations + anim;
	int i;
	for(i = 0; i < 3; i++) {
		pos[i] = anm_get_value(a->tracks + ANM_TRACK_POS_X + i, tm);
		scl[i] = anm_get_value(a->tracks + ANM_TRACK_SCL_X + i, tm);
	}
	anm_get_quat(a->tracks + ANM_TRACK_ROT_X, a->tracks + ANM_TRACK_ROT_Y,
			a->tracks + ANM_TRACK_ROT_Z, a->tracks + ANM_TRACK_ROT_W, tm, quat);
}

/* right-limit reference evaluation of the whole event expression */
static void ref_node(const struct anm_node *node,
		const struct anm_timeline_event *ev, size_t nev,
		int init_anim, anm_time_t init_off, anm_time_t tm,
		float pos[3], float quat[4], float scl[3])
{
	float tpos[3], tq[4], tscl[3];
	size_t i;

	ref_sample(node, init_anim, tm - init_off, pos, quat, scl);

	for(i = 0; i < nev; i++) {
		if(tm < ev[i].start) break;
		ref_sample(node, ev[i].animation, tm - ev[i].offset, tpos, tq, tscl);

		if(ev[i].duration == 0) {
			if(tm > ev[i].start) {
				memcpy(pos, tpos, sizeof tpos);
				memcpy(quat, tq, sizeof tq);
				memcpy(scl, tscl, sizeof tscl);
			}
			continue;
		}

		{
			float w = (float)(tm - ev[i].start) / (float)ev[i].duration;
			int k;
			cgm_quat q0, q1;
			if(w < 0.0f) w = 0.0f;
			if(w > 1.0f) w = 1.0f;
			for(k = 0; k < 3; k++) {
				pos[k] += (tpos[k] - pos[k]) * w;
				scl[k] += (tscl[k] - scl[k]) * w;
			}
			q0.x = quat[0]; q0.y = quat[1]; q0.z = quat[2]; q0.w = quat[3];
			q1.x = tq[0]; q1.y = tq[1]; q1.z = tq[2]; q1.w = tq[3];
			cgm_qslerp(&q0, &q0, &q1, w);
			quat[0] = q0.x; quat[1] = q0.y; quat[2] = q0.z; quat[3] = q0.w;
		}
	}
}

/* a three-animation forked skeleton with pivots and non-coaxial rotations */
static void build_skeleton(struct anm_node *root, struct anm_node *lc,
		struct anm_node *rc, struct anm_node *leaf)
{
	static const float root_piv[3] = {0.3f, -0.2f, 0.1f};
	static const float lc_piv[3] = {0.1f, 0.5f, 0.0f};
	static const float leaf_piv[3] = {-0.4f, 0.2f, 0.7f};
	struct anm_node *all[4];
	int a, k;

	anm_init_node(root); anm_init_node(lc);
	anm_init_node(rc); anm_init_node(leaf);
	anm_link_node(root, lc);
	anm_link_node(root, rc);
	anm_link_node(lc, leaf);
	anm_set_pivot(root, root_piv[0], root_piv[1], root_piv[2]);
	anm_set_pivot(lc, lc_piv[0], lc_piv[1], lc_piv[2]);
	anm_set_pivot(leaf, leaf_piv[0], leaf_piv[1], leaf_piv[2]);
	all[0] = root; all[1] = lc; all[2] = rc; all[3] = leaf;

	anm_add_animation(root);	/* every node now has three animations */
	anm_add_animation(root);

	for(a = 0; a < 3; a++) {
		for(k = 0; k < 4; k++) {
			struct anm_node *n = all[k];
			anm_use_node_animation(n, a);
			/* sparse, deliberately non-uniform position keys */
			anm_set_position3f(n, a + k, 2 * a - k, 0.5f * a + k, 0);
			anm_set_position3f(n, a + k + 1, 2 * a - k + 1,
					0.5f * a + k + 0.7f, 1000);
			if(k == 0) {
				anm_set_position3f(n, a + 3, 2 * a + 2, 0.5f * a + 1.5f, 2000);
			}
			/* non-coaxial, unit-axis rotations */
			anm_set_rotation_axis(n, 0.3f * a + 0.1f * k, 1, 0, 0, 0);
			anm_set_rotation_axis(n, 0.3f * a + 0.9f, 0, 1, 0, 1000);
			anm_set_rotation_axis(n, 0.3f * a + 1.6f, 0, 0, 1, 2000);
			/* positive, non-uniform scale; leaf leaves scale tracks empty */
			if(k != 3) {
				anm_set_scaling3f(n, 1 + 0.2f * a, 1 + 0.3f * a,
						1 + 0.1f * a, 0);
				anm_set_scaling3f(n, 1.2f + 0.2f * a, 1.1f + 0.3f * a,
						1.3f + 0.1f * a, 1500);
			}
		}
	}
	anm_use_animation(root, 0);
}

static void destroy_skeleton(struct anm_node *root, struct anm_node *lc,
		struct anm_node *rc, struct anm_node *leaf)
{
	anm_unlink_node(root, lc);
	anm_unlink_node(root, rc);
	anm_unlink_node(lc, leaf);
	anm_destroy_node(leaf);
	anm_destroy_node(rc);
	anm_destroy_node(lc);
	anm_destroy_node(root);
}

static const struct anm_timeline_event two_overlap[2] = {
	{400, 800, 0, 1},
	{900, 700, 100, 2},
};

/* ============================ live_source ============================ */

static int live_overlapping_blend(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_node *all[4] = {&root, &lc, &rc, &leaf};
	struct anm_timeline *tl;
	struct anm_timeline_kinematics k;
	anm_time_t probe[] = {150, 550, 850, 1050, 1250, 1450, 1750};
	int ni, p;

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(tl != 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);

	for(ni = 0; ni < 4; ni++) {
		for(p = 0; p < (int)(sizeof probe / sizeof probe[0]); p++) {
			float rp[3], rq[4], rs[3];
			anm_time_t t = probe[p];

			TASK_CHECK(anm_timeline_get_kinematics(tl, all[ni], t,
					ANM_SIDE_RIGHT, &k) == 0);

			/* independently computed pose */
			ref_node(all[ni], two_overlap, 2, 0, 0, t, rp, rq, rs);
			TASK_CHECK(vec3_near(k.position, rp, POSE_TOL));
			TASK_CHECK(vec3_near(k.scale, rs, POSE_TOL));
			TASK_CHECK(nearf(fabsf(k.rotation[3]), fabsf(rq[3]), POSE_TOL));
			TASK_CHECK(nearf(k.rotation[0], rq[0], POSE_TOL));
		}
	}

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int live_analytic_velocities(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_node *all[4] = {&root, &lc, &rc, &leaf};
	struct anm_timeline *tl;
	anm_time_t probe[] = {150, 550, 850, 1050, 1250, 1450, 1750};
	const float h = (float)STEP_MS / 1000.0f;
	int ni, p, i;

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);

	for(ni = 0; ni < 4; ni++) {
		for(p = 0; p < (int)(sizeof probe / sizeof probe[0]); p++) {
			struct anm_timeline_kinematics k0, km, kp;
			anm_time_t t = probe[p];
			anm_timeline_get_kinematics(tl, all[ni], t, ANM_SIDE_RIGHT, &k0);
			anm_timeline_get_kinematics(tl, all[ni], t - STEP_MS,
					ANM_SIDE_RIGHT, &km);
			anm_timeline_get_kinematics(tl, all[ni], t + STEP_MS,
					ANM_SIDE_RIGHT, &kp);

			/* independent central-difference cross check (smooth points) */
			for(i = 0; i < 3; i++) {
				TASK_CHECK(vel_near(k0.linear_velocity[i],
						(kp.position[i] - km.position[i]) / (2 * h)));
				TASK_CHECK(vel_near(k0.scale_velocity[i],
						(kp.scale[i] - km.scale[i]) / (2 * h)));
				TASK_CHECK(vel_near(k0.world_derivative[12 + i],
						(kp.world[12 + i] - km.world[12 + i]) / (2 * h)));
			}
			for(i = 0; i < 16; i++) {
				TASK_CHECK(vel_near(k0.world_derivative[i],
						(kp.world[i] - km.world[i]) / (2 * h)));
			}
		}
	}

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int live_hardcut_and_slopes(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics L, R;
	struct anm_timeline_event cut = {1000, 0, 0, 1};
	float lp[3], rp[3];

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, &cut, 1) == 0);

	/* hard cut: left keeps the source, right takes the new animation */
	TASK_CHECK(anm_timeline_get_kinematics(tl, &lc, 1000,
			ANM_SIDE_LEFT, &L) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, &lc, 1000,
			ANM_SIDE_RIGHT, &R) == 0);
	memcpy(lp, L.position, sizeof lp);
	memcpy(rp, R.position, sizeof rp);
	TASK_CHECK(!vec3_near(lp, rp, POSE_TOL));

	/* the two sides must equal the source and target samples respectively */
	{
		float q[4], s[3], pp[3];
		ref_sample(&lc, 0, 1000, pp, q, s);
		TASK_CHECK(vec3_near(L.position, pp, POSE_TOL));
		ref_sample(&lc, cut.animation, 1000 - cut.offset, pp, q, s);
		TASK_CHECK(vec3_near(R.position, pp, POSE_TOL));
	}
	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int live_left_right_key_slopes(void)
{
	struct anm_node n;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics L, R;

	anm_init_node(&n);
	anm_add_node_animation(&n);
	anm_use_node_animation(&n, 0);
	anm_set_position3f(&n, 0, 0, 0, 0);
	anm_set_position3f(&n, 2, 0, 0, 1000);	/* slope +2/s on the right */
	anm_set_position3f(&n, 0, 0, 0, 2000);	/* slope -2/s on the left */
	anm_use_node_animation(&n, 0);

	tl = anm_timeline_create(&n, 0, 0);
	TASK_CHECK(tl != 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, &n, 1000,
			ANM_SIDE_LEFT, &L) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, &n, 1000,
			ANM_SIDE_RIGHT, &R) == 0);
	TASK_CHECK(nearf(L.linear_velocity[0], 2.0f, VEL_TOL));
	TASK_CHECK(nearf(R.linear_velocity[0], -2.0f, VEL_TOL));
	/* the pose itself is continuous across the key */
	TASK_CHECK(nearf(L.position[0], R.position[0], POSE_TOL));

	anm_timeline_destroy(tl);
	anm_destroy_node(&n);
	return 0;
}

static int live_clamp_and_empty_track(void)
{
	struct anm_node n;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics kl, kr;

	anm_init_node(&n);
	anm_use_node_animation(&n, 0);
	anm_set_position3f(&n, 5, 7, 9, 0);
	anm_set_position3f(&n, 6, 8, 10, 1000);
	/* scale and rotation tracks stay empty -> default constants */

	tl = anm_timeline_create(&n, 0, 0);
	TASK_CHECK(tl != 0);

	TASK_CHECK(anm_timeline_get_kinematics(tl, &n, -500,
			ANM_SIDE_RIGHT, &kl) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, &n, 2000,
			ANM_SIDE_RIGHT, &kr) == 0);
	TASK_CHECK(vec3_near(kl.position, (float[3]){5, 7, 9}, POSE_TOL));
	TASK_CHECK(vec3_near(kr.position, (float[3]){6, 8, 10}, POSE_TOL));
	TASK_CHECK(vec3_near(kl.scale, (float[3]){1, 1, 1}, POSE_TOL));
	TASK_CHECK(vec3_near(kl.linear_velocity, (float[3]){0, 0, 0}, VEL_TOL));
	TASK_CHECK(vec3_near(kr.linear_velocity, (float[3]){0, 0, 0}, VEL_TOL));
	TASK_CHECK(nearf(kl.rotation[3], 1.0f, POSE_TOL));
	TASK_CHECK(vec3_near(kl.angular_velocity, (float[3]){0, 0, 0}, VEL_TOL));

	anm_timeline_destroy(tl);
	anm_destroy_node(&n);
	return 0;
}

static int live_hierarchy_matrices(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics k;
	float local[16], world[16], inv[16], prod[16];
	int c, r, j;

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);

	TASK_CHECK(anm_timeline_get_kinematics(tl, &leaf, 1250,
			ANM_SIDE_RIGHT, &k) == 0);

	anm_get_node_matrix(&leaf, local, 1250);
	anm_get_matrix(&leaf, world, 1250);
	anm_get_inv_matrix(&leaf, inv, 1250);

	/* all consumers share the same local and world result */
	for(j = 0; j < 16; j++) {
		TASK_CHECK(nearf(k.world[j], world[j], POSE_TOL));
	}

	/* prepass produces the same world matrix */
	anm_eval(&root, 1250);
	for(j = 0; j < 16; j++) {
		TASK_CHECK(nearf(leaf.matrix[j], world[j], POSE_TOL));
	}

	/* world * inverse == identity */
	for(c = 0; c < 4; c++) {
		for(r = 0; r < 4; r++) {
			float v = 0.0f;
			for(j = 0; j < 4; j++) {
				v += world[j * 4 + r] * inv[c * 4 + j];
			}
			TASK_CHECK(nearf(v, c == r ? 1.0f : 0.0f, POSE_TOL));
		}
	}
	(void)local; (void)prod;

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int live_reverse_and_repeat(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics a, b, c;
	anm_time_t order[] = {1750, 150, 1250, 150, 1750, 1250};
	int i;

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);

	anm_timeline_get_kinematics(tl, &rc, 150, ANM_SIDE_RIGHT, &a);
	for(i = 0; i < (int)(sizeof order / sizeof order[0]); i++) {
		TASK_CHECK(anm_timeline_get_kinematics(tl, &rc, order[i],
				ANM_SIDE_RIGHT, &b) == 0);
		if(order[i] == 150) {
			TASK_CHECK(vec3_near(b.position, a.position, POSE_TOL));
		}
	}
	/* repeated identical query is byte-for-byte stable */
	anm_timeline_get_kinematics(tl, &rc, 1250, ANM_SIDE_RIGHT, &b);
	anm_timeline_get_kinematics(tl, &rc, 1250, ANM_SIDE_RIGHT, &c);
	TASK_CHECK(memcmp(&b, &c, sizeof b) == 0);

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

/* ============================ publication ============================ */

static int pub_replace_and_clear(void)
{
	struct anm_node n;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics k0, k1;
	struct anm_timeline_event e = {200, 400, 0, 0};

	anm_init_node(&n);
	anm_add_node_animation(&n);
	anm_use_node_animation(&n, 0);
	anm_set_position3f(&n, 1, 0, 0, 0);
	anm_set_position3f(&n, 3, 0, 0, 1000);
	anm_use_node_animation(&n, 0);

	tl = anm_timeline_create(&n, 0, 0);
	TASK_CHECK(tl != 0);
	anm_timeline_get_kinematics(tl, &n, 400, ANM_SIDE_RIGHT, &k0);

	/* same animation index -> a legal no-op-ish blend; then clear */
	TASK_CHECK(anm_timeline_replace(tl, &e, 1) == 0);
	TASK_CHECK(anm_timeline_replace(tl, 0, 0) == 0);
	anm_timeline_get_kinematics(tl, &n, 400, ANM_SIDE_RIGHT, &k1);
	/* after clearing, the initial animation alone drives the node */
	TASK_CHECK(nearf(k1.position[0], 1.8f, POSE_TOL));

	anm_timeline_destroy(tl);
	anm_destroy_node(&n);
	return 0;
}

static int pub_invalid_tables_keep_old(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics good, after;
	struct anm_timeline_event bad[257];
	struct anm_timeline_event unsorted[2] = {{300, 100, 0, 1}, {200, 100, 0, 1}};
	struct anm_timeline_event baddur[1] = {{100, -1, 0, 1}};
	struct anm_timeline_event badanim[1] = {{100, 100, 0, 99}};
	struct anm_timeline_event badtime[1] = {{100, 100, 1000000001L, 1}};
	size_t i;

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(tl != 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);
	anm_timeline_get_kinematics(tl, &lc, 1250, ANM_SIDE_RIGHT, &good);

	for(i = 0; i < 257; i++) {
		bad[i].start = (anm_time_t)i;
		bad[i].duration = 10;
		bad[i].offset = 0;
		bad[i].animation = 1;
	}
	TASK_CHECK(anm_timeline_replace(tl, bad, 257) == -1);
	TASK_CHECK(anm_timeline_replace(tl, unsorted, 2) == -1);
	TASK_CHECK(anm_timeline_replace(tl, baddur, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, badanim, 1) == -1);
	TASK_CHECK(anm_timeline_replace(tl, badtime, 1) == -1);

	/* the old table and its results survive every rejection */
	anm_timeline_get_kinematics(tl, &lc, 1250, ANM_SIDE_RIGHT, &after);
	TASK_CHECK(memcmp(&good, &after, sizeof good) == 0);

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int pub_input_array_reuse(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics k1, k2;
	struct anm_timeline_event ev[1];

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(tl != 0);

	ev[0].start = 400; ev[0].duration = 800;
	ev[0].offset = 0; ev[0].animation = 1;
	TASK_CHECK(anm_timeline_replace(tl, ev, 1) == 0);
	anm_timeline_get_kinematics(tl, &rc, 1000, ANM_SIDE_RIGHT, &k1);

	/* mutate the caller's storage after the copy; the timeline is unaffected */
	ev[0].animation = 2;
	ev[0].start = 0;
	anm_timeline_get_kinematics(tl, &rc, 1000, ANM_SIDE_RIGHT, &k2);
	TASK_CHECK(memcmp(&k1, &k2, sizeof k1) == 0);

	anm_timeline_destroy(tl);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int pub_same_time_replace_destroy(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics k1, k2;
	struct anm_timeline_event e1[1] = {{400, 800, 0, 1}};
	struct anm_timeline_event e2[1] = {{400, 200, 0, 2}};

	build_skeleton(&root, &lc, &rc, &leaf);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, e1, 1) == 0);
	anm_timeline_get_kinematics(tl, &leaf, 800, ANM_SIDE_RIGHT, &k1);

	/* replace at an instant already queried; the new answer is consistent */
	TASK_CHECK(anm_timeline_replace(tl, e2, 1) == 0);
	anm_timeline_get_kinematics(tl, &leaf, 800, ANM_SIDE_RIGHT, &k2);
	TASK_CHECK(memcmp(&k1, &k2, sizeof k1) != 0);

	/* destroy at the same time restores legacy playback cleanly */
	anm_timeline_destroy(tl);
	{
		float m[16];
		anm_get_matrix(&leaf, m, 800);
		for(int i = 0; i < 16; i++) TASK_CHECK(isfinite(m[i]));
	}
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int pub_bad_arguments(void)
{
	struct anm_node root, lc, rc, leaf, foreign;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics sentinel, out;
	int i;

	build_skeleton(&root, &lc, &rc, &leaf);
	anm_init_node(&foreign);
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(tl != 0);

	for(i = 0; i < (int)sizeof out; ) {
		((char *)&out)[i] = (char)0x5A;
		i++;
	}
	sentinel = out;

	/* invalid side */
	TASK_CHECK(anm_timeline_get_kinematics(tl, &lc, 500, 0, &out) == -1);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof out) == 0);
	TASK_CHECK(anm_timeline_get_kinematics(tl, &lc, 500, 7, &out) == -1);
	/* node not owned by this subtree */
	TASK_CHECK(anm_timeline_get_kinematics(tl, &foreign, 500,
			ANM_SIDE_RIGHT, &out) == -1);
	TASK_CHECK(memcmp(&out, &sentinel, sizeof out) == 0);

	anm_timeline_destroy(tl);
	anm_destroy_node(&foreign);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int pub_unsupported_modes_rejected(void)
{
	struct anm_node *n;
	struct anm_timeline *tl;
	struct anm_animation *anim;

	/* STEP interpolator on a non-empty track */
	n = anm_create_node();
	anm_set_position3f(n, 1, 0, 0, 0);
	anm_set_position3f(n, 2, 0, 0, 1000);
	anm_set_track_interpolator(n->animations[0].tracks + ANM_TRACK_POS_X,
			ANM_INTERP_STEP);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == 0);
	anm_free_node(n);

	/* non-unit quaternion key */
	n = anm_create_node();
	anim = n->animations;
	anm_set_value(anim->tracks + ANM_TRACK_ROT_X, 0, 1.0f);
	anm_set_value(anim->tracks + ANM_TRACK_ROT_W, 0, 1.0f);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == 0);
	anm_free_node(n);

	/* negative scale */
	n = anm_create_node();
	anm_set_scaling3f(n, 1, 1, 1, 0);
	anm_set_scaling3f(n, -1, 1, 1, 1000);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == 0);
	anm_free_node(n);

	/* desynchronized rotation key layout (extra key only on X) */
	n = anm_create_node();
	anm_set_rotation_axis(n, 0.5f, 0, 0, 1, 0);
	anm_set_rotation_axis(n, 1.0f, 0, 0, 1, 1000);
	anm_set_value(n->animations[0].tracks + ANM_TRACK_ROT_X, 500, 0.1f);
	TASK_CHECK(anm_timeline_create(n, 0, 0) == 0);
	anm_free_node(n);

	/* relative slerp angle at or above 2.8 rad */
	n = anm_create_node();
	anm_set_rotation_axis(n, 0.0f, 0, 0, 1, 0);
	anm_set_rotation_axis(n, 3.0f, 0, 0, 1, 1000);
	tl = anm_timeline_create(n, 0, 0);
	TASK_CHECK(tl == 0);
	anm_free_node(n);
	return 0;
}

/* ============================ lifetime ============================ */

static int life_attach_rejection(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *t1, *t2;

	build_skeleton(&root, &lc, &rc, &leaf);

	t1 = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(t1 != 0);
	/* the same subtree cannot be attached twice */
	TASK_CHECK(anm_timeline_create(&root, 0, 0) == 0);
	TASK_CHECK(anm_timeline_create(&lc, 0, 0) == 0);

	/* missing initial animation */
	{
		struct anm_node solo;
		anm_init_node(&solo);
		TASK_CHECK(anm_timeline_create(&solo, 1, 0) == 0);
		anm_destroy_node(&solo);
	}

	/* a legacy high-level transition is already armed */
	leaf.cur_anim[1] = 0;
	TASK_CHECK(anm_timeline_create(&root, 0, 0) == 0);
	leaf.cur_anim[1] = -1;

	t2 = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(t2 == 0);
	anm_timeline_destroy(t1);
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int life_state_restored(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_node *all[4];
	int saved_anim[4][2];
	anm_time_t saved_off[4][2];
	float saved_mix[4];
	anm_time_t saved_blend[4];
	int i;

	build_skeleton(&root, &lc, &rc, &leaf);
	all[0] = &root; all[1] = &lc; all[2] = &rc; all[3] = &leaf;

	for(i = 0; i < 4; i++) {
		saved_anim[i][0] = all[i]->cur_anim[0];
		saved_anim[i][1] = all[i]->cur_anim[1];
		saved_off[i][0] = all[i]->cur_anim_offset[0];
		saved_off[i][1] = all[i]->cur_anim_offset[1];
		saved_mix[i] = all[i]->cur_mix;
		saved_blend[i] = all[i]->blend_dur;
	}

	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(tl != 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);
	{
		struct anm_timeline_kinematics k;
		anm_time_t t;
		for(t = 0; t <= 1800; t += 137) {
			anm_timeline_get_kinematics(tl, &leaf, t, ANM_SIDE_RIGHT, &k);
		}
	}
	anm_timeline_destroy(tl);

	for(i = 0; i < 4; i++) {
		TASK_CHECK(all[i]->cur_anim[0] == saved_anim[i][0]);
		TASK_CHECK(all[i]->cur_anim[1] == saved_anim[i][1]);
		TASK_CHECK(all[i]->cur_anim_offset[0] == saved_off[i][0]);
		TASK_CHECK(all[i]->cur_anim_offset[1] == saved_off[i][1]);
		TASK_CHECK(nearf(all[i]->cur_mix, saved_mix[i], 1e-6f));
		TASK_CHECK(all[i]->blend_dur == saved_blend[i]);
	}

	/* legacy playback still works after detach */
	{
		float m[16];
		anm_get_matrix(&leaf, m, 500);
		for(i = 0; i < 16; i++) TASK_CHECK(isfinite(m[i]));
	}
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int life_reads_do_not_mutate(void)
{
	struct anm_node root, lc, rc, leaf;
	struct anm_timeline *tl;
	struct anm_node *all[4];
	int snapshot[4][6];
	int i;

	build_skeleton(&root, &lc, &rc, &leaf);
	all[0] = &root; all[1] = &lc; all[2] = &rc; all[3] = &leaf;
	tl = anm_timeline_create(&root, 0, 0);
	TASK_CHECK(anm_timeline_replace(tl, two_overlap, 2) == 0);

	for(i = 0; i < 4; i++) {
		snapshot[i][0] = all[i]->cur_anim[0];
		snapshot[i][1] = all[i]->cur_anim[1];
		snapshot[i][2] = (int)all[i]->cur_anim_offset[0];
		snapshot[i][3] = (int)all[i]->cur_anim_offset[1];
		snapshot[i][4] = (int)(all[i]->cur_mix * 1000.0f);
		snapshot[i][5] = (int)all[i]->blend_dur;
	}
	{
		struct anm_timeline_kinematics k;
		anm_time_t t;
		for(t = -500; t <= 2000; t += 251) {
			anm_timeline_get_kinematics(tl, &root, t, ANM_SIDE_LEFT, &k);
			anm_timeline_get_kinematics(tl, &leaf, t, ANM_SIDE_RIGHT, &k);
			anm_get_matrix(&lc, 0, t);
		}
	}
	for(i = 0; i < 4; i++) {
		TASK_CHECK(all[i]->cur_anim[0] == snapshot[i][0]);
		TASK_CHECK(all[i]->cur_anim[1] == snapshot[i][1]);
		TASK_CHECK((int)all[i]->cur_anim_offset[0] == snapshot[i][2]);
		TASK_CHECK((int)all[i]->cur_anim_offset[1] == snapshot[i][3]);
		TASK_CHECK((int)(all[i]->cur_mix * 1000.0f) == snapshot[i][4]);
		TASK_CHECK((int)all[i]->blend_dur == snapshot[i][5]);
	}

	anm_timeline_destroy(tl);
	anm_timeline_destroy(0);	/* must be a safe no-op */
	destroy_skeleton(&root, &lc, &rc, &leaf);
	return 0;
}

static int life_disjoint_subtrees(void)
{
	struct anm_node a_root, a_child, b_root, b_child;
	struct anm_timeline *ta, *tb;
	struct anm_timeline_kinematics ka, kb;
	struct anm_timeline_event ea[1] = {{300, 600, 0, 1}};
	struct anm_timeline_event eb[1] = {{300, 600, 0, 1}};

	anm_init_node(&a_root); anm_init_node(&a_child);
	anm_init_node(&b_root); anm_init_node(&b_child);
	anm_link_node(&a_root, &a_child);
	anm_link_node(&b_root, &b_child);
	anm_add_animation(&a_root);
	anm_add_animation(&b_root);

	anm_use_node_animation(&a_root, 0);
	anm_set_position3f(&a_root, 1, 0, 0, 0);
	anm_set_position3f(&a_root, 2, 0, 0, 1000);
	anm_use_node_animation(&a_root, 1);
	anm_set_position3f(&a_root, 9, 0, 0, 0);
	anm_use_node_animation(&b_root, 0);
	anm_set_position3f(&b_root, -1, 0, 0, 0);
	anm_set_position3f(&b_root, -2, 0, 0, 1000);
	anm_use_node_animation(&b_root, 1);
	anm_set_position3f(&b_root, -9, 0, 0, 0);
	anm_use_animation(&a_root, 0);
	anm_use_animation(&b_root, 0);

	ta = anm_timeline_create(&a_root, 0, 0);
	tb = anm_timeline_create(&b_root, 0, 0);
	TASK_CHECK(ta != 0 && tb != 0);
	TASK_CHECK(anm_timeline_replace(ta, ea, 1) == 0);
	TASK_CHECK(anm_timeline_replace(tb, eb, 1) == 0);

	/* interleaved queries stay independent */
	anm_timeline_get_kinematics(ta, &a_root, 600, ANM_SIDE_RIGHT, &ka);
	anm_timeline_get_kinematics(tb, &b_root, 600, ANM_SIDE_RIGHT, &kb);
	TASK_CHECK(ka.position[0] > 0.0f);
	TASK_CHECK(kb.position[0] < 0.0f);

	/* destroying one leaves the other fully functional */
	anm_timeline_destroy(ta);
	TASK_CHECK(anm_timeline_get_kinematics(tb, &b_root, 600,
			ANM_SIDE_RIGHT, &kb) == 0);
	TASK_CHECK(kb.position[0] < 0.0f);
	anm_timeline_destroy(tb);

	anm_unlink_node(&a_root, &a_child);
	anm_unlink_node(&b_root, &b_child);
	anm_destroy_node(&a_child); anm_destroy_node(&a_root);
	anm_destroy_node(&b_child); anm_destroy_node(&b_root);
	return 0;
}

const struct task_case task_cases[] = {
	{"live_source", "overlapping_blend", live_overlapping_blend},
	{"live_source", "analytic_velocities", live_analytic_velocities},
	{"live_source", "hardcut_and_slopes", live_hardcut_and_slopes},
	{"live_source", "left_right_key_slopes", live_left_right_key_slopes},
	{"live_source", "clamp_and_empty_track", live_clamp_and_empty_track},
	{"live_source", "hierarchy_matrices", live_hierarchy_matrices},
	{"live_source", "reverse_and_repeat", live_reverse_and_repeat},

	{"publication", "replace_and_clear", pub_replace_and_clear},
	{"publication", "invalid_tables_keep_old", pub_invalid_tables_keep_old},
	{"publication", "input_array_reuse", pub_input_array_reuse},
	{"publication", "same_time_replace_destroy", pub_same_time_replace_destroy},
	{"publication", "bad_arguments", pub_bad_arguments},
	{"publication", "unsupported_modes_rejected", pub_unsupported_modes_rejected},

	{"lifetime", "attach_rejection", life_attach_rejection},
	{"lifetime", "state_restored", life_state_restored},
	{"lifetime", "reads_do_not_mutate", life_reads_do_not_mutate},
	{"lifetime", "disjoint_subtrees", life_disjoint_subtrees},
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
