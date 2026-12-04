/*
 * Headless timeline demo: no window, no GLUT. Builds a two-node skeleton with
 * three animations, installs two overlapping transitions, plays through to
 * completion, then seeks backwards and checks the end pose and a bind point.
 */
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

#include "anim.h"
#include "timeline.h"

static void require(int ok, const char *what)
{
	if(!ok) {
		fprintf(stderr, "TIMELINE_DEMO_FAILED: %s\n", what);
		exit(1);
	}
}

static int closef(float a, float b)
{
	return fabsf(a - b) < 1e-4f;
}

int main(void)
{
	struct anm_node root, tip;
	struct anm_timeline *tl;
	struct anm_timeline_kinematics km;
	struct anm_timeline_event events[2];
	float world[16];
	int a;

	anm_init_node(&root);
	anm_init_node(&tip);
	anm_link_node(&root, &tip);
	anm_add_animation(&root);	/* every node now carries three animations */
	anm_add_animation(&root);

	/* three animations; position only, linear keys, rest stays at default */
	for(a = 0; a < 3; a++) {
		anm_use_node_animation(&root, a);
		anm_set_position3f(&root, (float)a, 0, 0, 0);
		anm_set_position3f(&root, (float)a + 10, 0, 0, 2000);

		anm_use_node_animation(&tip, a);
		anm_set_position3f(&tip, 0, 2.0f * a, 0, 0);
		anm_set_position3f(&tip, 0, 2.0f * a + 4, 0, 2000);
	}
	anm_use_animation(&root, 0);

	tl = anm_timeline_create(&root, 0, 0);
	require(tl != 0, "create");

	/* two overlapping transitions: the first (200..800) is interrupted by
	 * the second (600..1200), so the source of the second keeps evolving.
	 */
	events[0].start = 200; events[0].duration = 600;
	events[0].offset = 0; events[0].animation = 1;
	events[1].start = 600; events[1].duration = 600;
	events[1].offset = 0; events[1].animation = 2;
	require(anm_timeline_replace(tl, events, 2) == 0, "replace");

	/* play forward through completion; after 1200 the result is animation 2 */
	require(anm_timeline_get_kinematics(tl, &root, 1200,
			ANM_SIDE_RIGHT, &km) == 0, "end kinematics");
	require(closef(km.position[0], 8.0f), "end root pose");

	anm_get_matrix(&tip, world, 1200);
	/* bind point: tip world translation, no rotation/scale/pivot in this rig */
	require(closef(world[12], 8.0f) && closef(world[13], 6.4f),
			"end bind point");

	/* reverse seek after completion returns the interrupted mid-blend state,
	 * recomputed from scratch rather than replayed from the later time.
	 */
	require(anm_timeline_get_kinematics(tl, &tip, 400,
			ANM_SIDE_RIGHT, &km) == 0, "reverse kinematics");
	require(closef(km.world[12], 7.0f / 3.0f), "reverse bind x");
	require(closef(km.world[13], 22.0f / 15.0f), "reverse bind y");

	anm_timeline_destroy(tl);
	anm_unlink_node(&root, &tip);
	anm_destroy_node(&tip);
	anm_destroy_node(&root);

	puts("TIMELINE_DEMO_OK");
	return 0;
}
