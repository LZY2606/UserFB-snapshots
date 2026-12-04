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

/* Timeline: an independent, arbitrarily seekable sequence of animation
 * transitions layered on top of a node subtree, without touching the legacy
 * monotonically-played active-animation/transition interface of anim.h.
 */
#ifndef LIBANIM_TIMELINE_H_
#define LIBANIM_TIMELINE_H_

#include <stddef.h>
#include "anim.h"

/* Maximum number of events a single timeline may hold. */
#define ANM_TIMELINE_MAX_EVENTS	256

/* Side selector for anm_timeline_get_kinematics. At an event boundary or a
 * keyframe discontinuity, -1 requests the left-hand limit and +1 the
 * right-hand limit. The legacy getters always use the right-hand limit.
 */
#define ANM_SIDE_LEFT	(-1)
#define ANM_SIDE_RIGHT	1

/* A single transition event. At absolute time "start" the timeline begins a
 * blend of "duration" milliseconds from whatever the accumulated source
 * expression is at that point, toward the animation "animation", sampled at
 * absolute time t - "offset". duration 0 is a hard cut.
 */
struct anm_timeline_event {
	anm_time_t start;
	anm_time_t duration;
	anm_time_t offset;
	int animation;
};

/* Instantaneous kinematic state of one node. position/rotation/scale are the
 * local PRS (rotation as a unit quaternion x,y,z,w). All "*_velocity" members
 * are derivatives with respect to time, in units per second; angular_velocity
 * is expressed in the parent frame and satisfies q_dot = 0.5*(omega,0)*q.
 * "world" is the full hierarchy matrix and "world_derivative" its time
 * derivative, in the same column-major 16-float layout as cgmath.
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

#ifdef __cplusplus
extern "C" {
#endif

/* Create a timeline that borrows root and every descendant. The initial
 * expression of every node is its "initial_animation" sampled at
 * t - initial_offset. Returns NULL on allocation failure or if the subtree is
 * not eligible (already attached, missing an animation, or carrying a legacy
 * high-level transition).
 */
struct anm_timeline *anm_timeline_create(struct anm_node *root,
		int initial_animation, anm_time_t initial_offset);

/* Replace the whole event table with a private copy of "events". count 0
 * clears the table. The input array is never retained, so later caller edits
 * cannot affect the timeline. An invalid table or allocation failure leaves
 * the previously installed table and any cached state untouched and returns
 * -1; success returns 0.
 */
int anm_timeline_replace(struct anm_timeline *tl,
		const struct anm_timeline_event *events, size_t count);

/* Detach the timeline, restoring every borrowed node's legacy playback state
 * exactly, and free it. Safe to call with NULL.
 */
void anm_timeline_destroy(struct anm_timeline *tl);

/* Sample the kinematic state of "node" (which must belong to this timeline's
 * subtree) at absolute time "time", taking the -1/+1 side limit at
 * discontinuities. Returns 0 on success. On an invalid side or a node that is
 * not part of the subtree, returns -1 and leaves *out unchanged.
 */
int anm_timeline_get_kinematics(struct anm_timeline *tl,
		const struct anm_node *node, anm_time_t time, int side,
		struct anm_timeline_kinematics *out);

#ifdef __cplusplus
}
#endif

#endif	/* LIBANIM_TIMELINE_H_ */
