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
Timeline sequence API
---------------------

An anm_timeline is an independent, arbitrarily seekable sequence of
animation transitions attached to a fixed anm_node subtree. Unlike the
legacy two-slot anm_transition state machine (which only keeps two
animation slots and advances its internal state while queried), a
timeline stores a copied, strictly ordered table of transition events
and evaluates the whole layered expression from absolute time on every
query. Nothing is replayed and no pose is frozen: every source layer is
re-sampled at the query time, so interrupted source actions and their
own blends keep evolving with absolute time and are mixed into the new
action.

The timeline does not modify the legacy active-animation slots, offsets,
mix weights or keyframe curves while attached. The legacy PRS/matrix
getters on the attached subtree are redirected to the same timeline
result (right limit, matching the original getter convention); destroying
the timeline detaches the subtree and restores the original legacy
behavior and state.

All times are anm_time_t values in milliseconds. Velocities in
anm_timeline_kinematics are expressed per second.
*/
#ifndef ANM_TIMELINE_H_
#define ANM_TIMELINE_H_

#include <stddef.h>
#include "track.h"	/* for anm_time_t */

#ifdef __cplusplus
extern "C" {
#endif

struct anm_node;

/* Opaque timeline sequence. */
struct anm_timeline;

/* One transition event in a timeline table.
 *
 * start:      absolute timeline time (ms) at which the transition begins.
 *             Event starts must be strictly increasing within a table.
 * duration:   blend length (ms); 0 means an instantaneous hard cut at start.
 * offset:     time offset (ms) applied to the target animation: the event
 *             animation is sampled at (query_time - offset).
 * animation:  index of the target anm_animation, valid on every attached node.
 */
struct anm_timeline_event {
	anm_time_t start;
	anm_time_t duration;
	anm_time_t offset;
	int animation;
};

/* Instantaneous kinematics of one attached node at a queried time.
 *
 * position/rotation/scale are the node's local PRS (rotation is x,y,z,w).
 * The velocities are time derivatives with respect to seconds:
 *  - linear_velocity and scale_velocity differentiate the local PRS values.
 *  - angular_velocity is expressed in the parent coordinate frame and is
 *    related to the local rotation quaternion by q_dot = 0.5 * (omega,0) * q.
 * world is the full column-major OpenGL-style 4x4 world matrix (same
 * convention as anm_get_matrix), and world_derivative is its analytic
 * time derivative (per second), obtained by the product rule through the
 * pivot and the non-uniform scale parent chain.
 */
struct anm_timeline_kinematics {
	float position[3];
	float rotation[4];
	float scale[3];
	float linear_velocity[3];
	float angular_velocity[3];
	float scale_velocity[3];
	float world[16];
	float world_derivative[16];
};

/* Local PRS pose consumed by the legacy anim.c getters while attached. */
struct anm_timeline_pose {
	float position[3];
	float rotation[4];
	float scale[3];
};

/* Create a timeline owning root and every descendant of root.
 * initial_animation is the F0 source animation index, sampled at
 * (time - initial_offset). Returns NULL on invalid arguments, occupancy
 * conflict, an armed legacy high-level transition, or unsupported track
 * configuration. The node tree and its keyframes must outlive the timeline
 * and stay unmodified in topology and animation data.
 */
struct anm_timeline *anm_timeline_create(struct anm_node *root,
		int initial_animation, anm_time_t initial_offset);

/* Replace the whole event table with a copied copy of events[0..count-1].
 * At most 256 events; count == 0 clears the sequence (events may be NULL).
 * Validates the table and all referenced animations on every attached
 * node before touching the old table; on failure the previous table and
 * all cached results remain valid. Returns 0 on success, -1 on failure.
 */
int anm_timeline_replace(struct anm_timeline *tl,
		const struct anm_timeline_event *events, size_t count);

/* Destroy a timeline and detach its subtree. Safe to call with NULL. */
void anm_timeline_destroy(struct anm_timeline *tl);

/* Evaluate the kinematics of node (which must belong to tl) at time.
 * side selects the one-sided limit at exact knots: -1 for the left
 * limit, +1 for the right limit (the same side convention used by the
 * legacy getters, i.e. +1). Invalid side, a non-attributed node, NULL
 * arguments or allocation failure return -1 and leave *out untouched.
 * Returns 0 on success and fills every field of *out.
 */
int anm_timeline_get_kinematics(struct anm_timeline *tl,
		const struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_kinematics *out);

/* Integration hook used by the legacy PRS getters in anim.c.
 * Returns 0 and fills *pose when node is owned by a timeline (evaluated
 * with the right limit); returns -1 when the node is not attached so the
 * caller keeps its original legacy evaluation path.
 */
int anm_timeline_eval_pose(struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_pose *pose);

#ifdef __cplusplus
}
#endif

#endif	/* ANM_TIMELINE_H_ */
