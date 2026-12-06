#pragma once

#include "animation.h"
#include "character.h"

#include <vector>

// Paired Motion-Matching controller for two characters that share one
// world-space hand contact.  The implementation reuses the database
// representation, feature normalisation, inertialisation, forward
// kinematics, two-bone IK and linear blend skinning helpers from the
// existing headers.

enum paired_status
{
    PAIRED_OK = 0,
    PAIRED_NO_PAIR = 1,
    PAIRED_INVALID = 2,
};

// A player state holds a database-space pose (root included) plus the
// inertializer offsets.  The world root placement of a character is fixed
// and only applied at output time.
struct paired_state
{
    bool valid;
    int frame;

    array1d<vec3> positions;
    array1d<vec3> velocities;
    array1d<quat> rotations;
    array1d<vec3> angular_velocities;

    array1d<vec3> offset_positions;
    array1d<vec3> offset_velocities;
    array1d<quat> offset_rotations;
    array1d<vec3> offset_angular_velocities;

    vec3 transition_src_position;
    quat transition_src_rotation;
    vec3 transition_dst_position;
    quat transition_dst_rotation;

    // Set when the published state was produced by contact-constrained
    // playback (used for diagnostics).
    bool contact_constrained;
};

struct paired_character
{
    const database* db;

    int bone_shoulder;
    int bone_elbow;
    int bone_wrist;

    vec3 placement_position;
    quat placement_rotation;

    array1d<float> query;       // raw (un-normalised) feature vector
    bool query_valid;

    paired_state state;

    // Precomputed candidate data used by the joint search.  Wrist
    // position/velocity relative to the owning root, in root space.
    array1d<vec3> cand_wrist_rel_position;
    array1d<vec3> cand_wrist_rel_velocity;
    array1d<vec3> cand_shoulder_rel_position;
    array1d<vec3> cand_elbow_rel_position;
    float arm_length_upper;
    float arm_length_fore;
    array1d<unsigned char> cand_valid;

    // Block bounds in root space (16 and 64 frame blocks).
    int nblocks_sm;
    int nblocks_lr;
    array1d<vec3> sm_rel_position_min;
    array1d<vec3> sm_rel_position_max;
    array1d<vec3> sm_rel_velocity_min;
    array1d<vec3> sm_rel_velocity_max;
    array1d<vec3> lr_rel_position_min;
    array1d<vec3> lr_rel_position_max;
    array1d<vec3> lr_rel_velocity_min;
    array1d<vec3> lr_rel_velocity_max;
    array2d<float> sm_feat_min;
    array2d<float> sm_feat_max;
    array2d<float> lr_feat_min;
    array2d<float> lr_feat_max;
    array1d<unsigned char> sm_valid;
    array1d<unsigned char> lr_valid;
};

struct paired_controller
{
    paired_character characters[2];

    bool contact_active;
    vec3 contact_point;
    vec3 bend_direction[2];      // fixed world-space bend direction
    vec3 initial_branch[2];      // normalised same-plane elbow projection

    float lambda;
    float mu;
    float dt;
    float halflife;
};

struct paired_search_result
{
    int status;
    int index_a;
    int index_b;
    float cost;

    int node_visits;
    int pair_tests;

    paired_state next_a;
    paired_state next_b;
};

bool paired_controller_init(
    paired_controller& controller,
    const database& db_a,
    const database& db_b,
    int shoulder_a, int elbow_a, int wrist_a,
    int shoulder_b, int elbow_b, int wrist_b,
    vec3 placement_position_a, quat placement_rotation_a,
    vec3 placement_position_b, quat placement_rotation_b,
    float lambda, float mu, float dt, float halflife);

bool paired_set_query(
    paired_controller& controller,
    int ch,
    const slice1d<float> query);

// Directly load a database frame into a character's published state.  This
// resets the inertializer offsets so the next tick starts from that frame.
bool paired_set_state_frame(
    paired_controller& controller,
    int ch,
    int frame);

bool paired_activate_contact(
    paired_controller& controller,
    vec3 point,
    vec3 bend_direction_a,
    vec3 bend_direction_b,
    const slice1d<vec3> global_positions_a,
    const slice1d<quat> global_rotations_a,
    const slice1d<vec3> global_positions_b,
    const slice1d<quat> global_rotations_b);

paired_search_result paired_search(const paired_controller& controller);

bool paired_commit(paired_controller& controller,
                   const paired_search_result& result);

void paired_output_pose(
    const paired_controller& controller,
    int ch,
    slice1d<vec3> global_bone_positions,
    slice1d<quat> global_bone_rotations);

void paired_output_vertices(
    const paired_controller& controller,
    int ch,
    const character& skin,
    slice1d<vec3> global_bone_positions,
    slice1d<quat> global_bone_rotations,
    slice1d<vec3> vertices);

float paired_contact_error(
    const paired_controller& controller,
    int ch);

// Perform exactly one transition tick (given dt, which may be zero) from the
// current published states to the candidate database frames.  When contact
// is active the wrists are IK-locked to the shared point.  Returns whether
// the resulting pair is contact-feasible; `next_a`/`next_b` always hold the
// previewed states.  This is the routine used by the joint search and by
// zero-time / continuity tests.
bool paired_preview_step(
    const paired_controller& controller,
    int frame_a,
    int frame_b,
    float dt,
    paired_state& next_a,
    paired_state& next_b,
    float& cost_out);
