/*
libanim timeline sequence - CPU-only demonstration (no window/GLUT).

Build (via task_support/run.sh target, or manually):
  cc -std=c99 -I src -I . -include src/timeline.h \
     example/timeline-cpu.c .task-build/libanim.a -lm -o timeline_example

Constructs a small two-node rig with three animations and two overlapping
transition events, walks the timeline forward, then seeks BACK past the
completed transitions and checks the final endpoint pose and a bound point
through the analytic world matrix. Prints TIMELINE_DEMO_OK on success.
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "anim.h"
#include "timeline.h"

static int failures;

static void check(int cond, const char *what)
{
	if(!cond) {
		printf("TIMELINE_DEMO_FAIL %s\n", what);
		++failures;
	}
}

static int nearf(float a, float b, float eps)
{
	return isfinite(a) && isfinite(b) && fabsf(a - b) <= eps;
}

/* Rotation quaternion for an axis-angle rotation about Z (x=y=0). */
static void rz_quat(float angle, float q[4])
{
	float h = angle * 0.5f;
	q[0] = 0.0f;
	q[1] = 0.0f;
	q[2] = sinf(h);
	q[3] = cosf(h);
}

int main(void)
{
	struct anm_node *root = anm_create_node();
	struct anm_node *tip = anm_create_node();
	struct anm_timeline *tl;
	struct anm_timeline_event events[2];
	struct anm_timeline_kinematics km;
	float qexpect[4];
	float bp[3] = { 0.0f, -2.0f, 0.0f };	/* point bound to the tip node */
	float wp[3];
	int i;

	if(!root || !tip) {
		printf("TIMELINE_DEMO_FAIL node allocation\n");
		return 1;
	}

	/* The tip joint has its pivot one unit above its authored position,
	 * exercising the pivot sandwich in the world matrix.
	 */
	anm_set_pivot(tip, 0.0f, 1.0f, 0.0f);
	anm_link_node(root, tip);

	/* Three animations on every node of the rig. */
	anm_add_animation(root);	/* index 1 on root and tip */
	anm_add_animation(root);	/* index 2 on root and tip */

	/* ---- animation 0: idle (identity-ish, root at origin) ---- */
	anm_use_animation(root, 0);
	anm_set_position3f(root, 0.0f, 0.0f, 0.0f, 0);
	anm_set_rotation_axis(root, 0.0f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_position3f(tip, 0.0f, -1.0f, 0.0f, 0);
	anm_set_rotation_axis(tip, 0.0f, 0.0f, 0.0f, 1.0f, 0);

	/* ---- animation 1: wave (root rises, both rotate about Z) ---- */
	anm_use_animation(root, 1);
	anm_set_position3f(root, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(root, 0.0f, 1.0f, 0.0f, 1000);
	anm_set_rotation_axis(root, 0.2f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_rotation_axis(root, -0.2f, 0.0f, 0.0f, 1.0f, 1000);
	anm_set_position3f(tip, 0.0f, -1.0f, 0.0f, 0);
	anm_set_rotation_axis(tip, 0.6f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_rotation_axis(tip, -0.6f, 0.0f, 0.0f, 1.0f, 1000);

	/* ---- animation 2: jump (longer arc, ends at the resting pose) ---- */
	anm_use_animation(root, 2);
	anm_set_position3f(root, 0.0f, 0.0f, 0.0f, 0);
	anm_set_position3f(root, 0.0f, 2.0f, 0.0f, 1500);
	anm_set_position3f(root, 0.0f, 0.0f, 0.0f, 3000);
	anm_set_rotation_axis(root, -0.3f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_rotation_axis(root, 0.3f, 0.0f, 0.0f, 1.0f, 1500);
	anm_set_rotation_axis(root, -0.3f, 0.0f, 0.0f, 1.0f, 3000);
	anm_set_position3f(tip, 0.0f, -1.0f, 0.0f, 0);
	anm_set_rotation_axis(tip, -0.8f, 0.0f, 0.0f, 1.0f, 0);
	anm_set_rotation_axis(tip, 0.8f, 0.0f, 0.0f, 1.0f, 1500);
	anm_set_rotation_axis(tip, -0.8f, 0.0f, 0.0f, 1.0f, 3000);

	/* Leave the legacy active slot on the initial animation; the timeline
	 * owns evaluation from here on without touching legacy state.
	 */
	anm_use_animation(root, 0);

	tl = anm_timeline_create(root, 0, 0);
	check(tl != NULL, "timeline create");
	if(!tl) {
		anm_free_node_tree(root);
		return 1;
	}

	/* Two overlapping transitions: wave starts at 300ms and lasts 1200ms
	 * (ends 1500); jump starts at 1000ms and lasts 2000ms (ends 3000).
	 */
	events[0].start = 300;
	events[0].duration = 1200;
	events[0].offset = 0;
	events[0].animation = 1;
	events[1].start = 1000;
	events[1].duration = 2000;
	events[1].offset = 0;
	events[1].animation = 2;
	check(anm_timeline_replace(tl, events, 2) == 0, "replace two events");

	/* Forward sweep with kinematics output for drawing/motion use. */
	for(i = 0; i < 6; i++) {
		anm_time_t t = (anm_time_t)(200 + i * 600);
		check(anm_timeline_get_kinematics(tl, tip, t, +1, &km) == 0, "forward kinematics");
		printf("timeline-cpu t=%4ld tip pos=(%.3f,%.3f,%.3f) "
			"wvel=(%.3f,%.3f,%.3f)\n", (long)t,
			km.position[0], km.position[1], km.position[2],
			km.linear_velocity[0], km.linear_velocity[1], km.linear_velocity[2]);
	}

	/* Seek backward to the overlap region and then past both transitions. */
	check(anm_timeline_get_kinematics(tl, tip, 1200, +1, &km) == 0, "backward overlap query");
	check(anm_timeline_get_kinematics(tl, tip, 4000, +1, &km) == 0, "post-transition query");

	/* Endpoint: after t=3000 the table is fully clamped to animation 2's
	 * last keys: tip rotation Rz(-0.8), local position (0,-1,0).
	 */
	rz_quat(-0.8f, qexpect);
	check(nearf(km.rotation[0], qexpect[0], 1e-3f) &&
		nearf(km.rotation[1], qexpect[1], 1e-3f) &&
		nearf(km.rotation[2], qexpect[2], 1e-3f) &&
		nearf(km.rotation[3], qexpect[3], 1e-3f), "tip endpoint rotation");
	check(nearf(km.position[0], 0.0f, 1e-4f) &&
		nearf(km.position[1], -1.0f, 1e-4f) &&
		nearf(km.position[2], 0.0f, 1e-4f), "tip endpoint position");
	check(nearf(km.scale[0], 1.0f, 1e-4f) &&
		nearf(km.scale[1], 1.0f, 1e-4f) &&
		nearf(km.scale[2], 1.0f, 1e-4f), "tip endpoint scale");

	/* Bound point bp=(0,-2,0) in tip-local coordinates. With the pivot
	 * sandwich and the root/tip final rotations this lands at approximately
	 * (-2.6736, -1.3608, 0) in the root/world frame.
	 */
	wp[0] = km.world[0] * bp[0] + km.world[4] * bp[1] + km.world[8] * bp[2] + km.world[12];
	wp[1] = km.world[1] * bp[0] + km.world[5] * bp[1] + km.world[9] * bp[2] + km.world[13];
	wp[2] = km.world[2] * bp[0] + km.world[6] * bp[1] + km.world[10] * bp[2] + km.world[14];
	printf("timeline-cpu bound point world=(%.4f,%.4f,%.4f)\n", wp[0], wp[1], wp[2]);
	check(nearf(wp[0], -2.6736f, 2e-3f) &&
		nearf(wp[1], -1.3608f, 2e-3f) &&
		nearf(wp[2], 0.0f, 2e-3f), "bound point world position");

	/* Backward re-query at the same late time must be identical. */
	{
		struct anm_timeline_kinematics again;
		check(anm_timeline_get_kinematics(tl, tip, 4000, -1, &again) == 0, "left-side late query");
		for(i = 0; i < 16; i++) {
			check(nearf(again.world[i], km.world[i], 1e-5f), "repeat query world stable");
		}
	}

	anm_timeline_destroy(tl);
	anm_free_node_tree(root);

	if(failures) {
		printf("TIMELINE_DEMO_FAILED checks=%d\n", failures);
		return 1;
	}
	puts("TIMELINE_DEMO_OK");
	return 0;
}
