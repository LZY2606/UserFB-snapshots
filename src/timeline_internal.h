/*
libanim - hierarchical keyframe animation library
Internal interface between the timeline implementation and the legacy node
getters in anim.c. Not part of the public API.
*/
#ifndef LIBANIM_TIMELINE_INTERNAL_H_
#define LIBANIM_TIMELINE_INTERNAL_H_

#include "anim.h"

/* returns non-zero if the node currently belongs to an attached timeline */
int anm_timeline_node_attached(const struct anm_node *node);

/* timeline-backed local PRS, right-hand limit (the legacy getter convention) */
void anm_timeline_node_position(const struct anm_node *node, anm_time_t tm,
		float *pos);
void anm_timeline_node_rotation(const struct anm_node *node, anm_time_t tm,
		float *quat);
void anm_timeline_node_scaling(const struct anm_node *node, anm_time_t tm,
		float *scale);

/* drop every cached matrix in a subtree (defined in anim.c) */
void anm_invalidate_node_cache(struct anm_node *root);

#endif
