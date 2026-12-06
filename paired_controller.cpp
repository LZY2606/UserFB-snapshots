#include "paired_controller.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

// Tolerance values shared by validation, preview and playback.
static const double PAIRED_EPS = 1e-4;
static const double PAIRED_CONTACT_EPS = 2e-4;
static const float  PAIRED_SKIP_IK_EPS = 1e-5f;

static int imin2(int a, int b) { return a < b ? a : b; }

//----------------------------------------------------------------------
// Small helpers

static bool paired_finite(float v)
{
    return std::isfinite(v);
}

static bool paired_finite(vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

static bool paired_finite(quat q)
{
    return std::isfinite(q.w) && std::isfinite(q.x) &&
           std::isfinite(q.y) && std::isfinite(q.z);
}

static float paired_clampf(float x, float lo, float hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

// Bone-index validity.
static bool paired_valid_bone(int bone, int nbones)
{
    return bone >= 0 && bone < nbones;
}

// The three bones must form a direct parent chain shoulder -> elbow -> wrist.
static bool paired_valid_chain(const database& db, int shoulder, int elbow, int wrist)
{
    if (!paired_valid_bone(shoulder, db.nbones()) ||
        !paired_valid_bone(elbow, db.nbones()) ||
        !paired_valid_bone(wrist, db.nbones()))
    {
        return false;
    }
    if (db.bone_parents(elbow) != shoulder) return false;
    if (db.bone_parents(wrist) != elbow) return false;
    if (db.bone_parents(shoulder) == wrist) return false;
    return true;
}

// Pose arrays have to match the database skeleton.
static bool paired_valid_state(const paired_state& s, int nbones)
{
    if (!s.valid) return false;
    if (s.positions.size != nbones || s.velocities.size != nbones ||
        s.rotations.size != nbones || s.angular_velocities.size != nbones ||
        s.offset_positions.size != nbones || s.offset_velocities.size != nbones ||
        s.offset_rotations.size != nbones || s.offset_angular_velocities.size != nbones)
    {
        return false;
    }
    return true;
}

static void paired_state_alloc(paired_state& s, int nbones)
{
    s.positions.resize(nbones);
    s.velocities.resize(nbones);
    s.rotations.resize(nbones);
    s.angular_velocities.resize(nbones);
    s.offset_positions.resize(nbones);
    s.offset_velocities.resize(nbones);
    s.offset_rotations.resize(nbones);
    s.offset_angular_velocities.resize(nbones);
}

static void paired_state_copy(paired_state& dst, const paired_state& src)
{
    dst.valid = src.valid;
    dst.frame = src.frame;
    dst.contact_constrained = src.contact_constrained;

    dst.positions = src.positions;
    dst.velocities = src.velocities;
    dst.rotations = src.rotations;
    dst.angular_velocities = src.angular_velocities;

    dst.offset_positions = src.offset_positions;
    dst.offset_velocities = src.offset_velocities;
    dst.offset_rotations = src.offset_rotations;
    dst.offset_angular_velocities = src.offset_angular_velocities;

    dst.transition_src_position = src.transition_src_position;
    dst.transition_src_rotation = src.transition_src_rotation;
    dst.transition_dst_position = src.transition_dst_position;
    dst.transition_dst_rotation = src.transition_dst_rotation;
}

static void paired_state_load_frame(paired_state& s, const database& db, int frame)
{
    int nbones = db.nbones();
    paired_state_alloc(s, nbones);
    s.valid = true;
    s.frame = frame;
    s.contact_constrained = false;

    for (int i = 0; i < nbones; i++)
    {
        s.positions(i) = db.bone_positions(frame, i);
        s.velocities(i) = db.bone_velocities(frame, i);
        s.rotations(i) = db.bone_rotations(frame, i);
        s.angular_velocities(i) = db.bone_angular_velocities(frame, i);
        s.offset_positions(i) = vec3();
        s.offset_velocities(i) = vec3();
        s.offset_rotations(i) = quat();
        s.offset_angular_velocities(i) = vec3();
    }
    s.transition_src_position = vec3();
    s.transition_src_rotation = quat();
    s.transition_dst_position = vec3();
    s.transition_dst_rotation = quat();
}

//----------------------------------------------------------------------
// Skeleton / database validation

static bool paired_validate_database(const paired_character& pc)
{
    const database& db = *pc.db;
    if (db.nframes() <= 0 || db.nbones() <= 0) return false;
    if (!paired_valid_chain(db, pc.bone_shoulder, pc.bone_elbow, pc.bone_wrist)) return false;

    if (db.features.rows != db.nframes() || db.features.cols <= 0) return false;
    if (db.features_offset.size != db.features.cols) return false;
    if (db.features_scale.size != db.features.cols) return false;

    for (int j = 0; j < db.features.cols; j++)
    {
        if (!paired_finite(db.features_offset(j))) return false;
        if (!paired_finite(db.features_scale(j))) return false;
        if (fabsf(db.features_scale(j)) < 1e-8f) return false;
    }

    if (db.range_starts.size != db.range_stops.size || db.nranges() <= 0) return false;
    for (int r = 0; r < db.nranges(); r++)
    {
        int rs = db.range_starts(r);
        int re = db.range_stops(r);
        if (rs < 0 || re <= rs || re > db.nframes()) return false;
    }

    for (int i = 0; i < db.nframes(); i++)
    {
        for (int j = 0; j < db.features.cols; j++)
        {
            if (!paired_finite(db.features(i, j))) return false;
        }
    }

    // Bone lengths of the contact chain must be positive and finite.
    vec3 shoulder, elbow, wrist;
    vec3 p0, p1, p2;
    quat q0, q1, q2;
    forward_kinematics(p0, q0, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_shoulder);
    forward_kinematics(p1, q1, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_elbow);
    forward_kinematics(p2, q2, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_wrist);
    shoulder = p0; elbow = p1; wrist = p2;
    float l1 = length(elbow - shoulder);
    float l2 = length(wrist - elbow);
    if (!paired_finite(l1) || !paired_finite(l2) || l1 <= 1e-5f || l2 <= 1e-5f) return false;

    if (!paired_finite(pc.placement_position)) return false;
    if (!paired_finite(pc.placement_rotation)) return false;
    if (quat_length(pc.placement_rotation) < 1e-5f) return false;

    return true;
}

//----------------------------------------------------------------------
// Forward kinematics on a stored state (database local space).

static void paired_local_pose_fk(
    const paired_state& s,
    const slice1d<int> parents,
    std::vector<vec3>& positions,
    std::vector<quat>& rotations)
{
    int n = parents.size;
    positions.resize(n);
    rotations.resize(n);
    for (int i = 0; i < n; i++)
    {
        int p = parents(i);
        if (p == -1)
        {
            positions[i] = s.positions(i);
            rotations[i] = s.rotations(i);
        }
        else
        {
            positions[i] = quat_mul_vec3(rotations[p], s.positions(i)) + positions[p];
            rotations[i] = quat_mul(rotations[p], s.rotations(i));
        }
    }
}

//----------------------------------------------------------------------
// Playback semantics.
//
// Each search tick transitions from the currently published pose (which
// includes any previous IK correction) to the candidate's next database
// frame and advances exactly one dt with the same inertialiser used for
// normal playback.  At dt = 0 the decayed offsets are unchanged, so the
// transition reproduces the existing pose exactly.

static void paired_tick_state(
    paired_state& out,
    const paired_state& cur,
    const database& db,
    int frame,
    float halflife,
    float dt)
{
    paired_state_alloc(out, db.nbones());
    out.valid = true;
    out.frame = frame;
    out.contact_constrained = false;

    for (int i = 0; i < db.nbones(); i++)
    {
        vec3 src_p = cur.positions(i);
        vec3 src_v = cur.velocities(i);
        quat src_r = cur.rotations(i);
        vec3 src_av = cur.angular_velocities(i);

        vec3 dst_p = db.bone_positions(frame, i);
        vec3 dst_v = db.bone_velocities(frame, i);
        quat dst_r = db.bone_rotations(frame, i);
        vec3 dst_av = db.bone_angular_velocities(frame, i);

        // Fresh inertialiser transition from the published pose to the
        // destination frame.  inertialize_transition needs zeroed offsets
        // for a clean initialisation; this matches a source animation
        // switch in the existing playback loop.
        vec3 off_p = vec3();
        vec3 off_v = vec3();
        quat off_r = quat();
        vec3 off_av = vec3();

        inertialize_transition(off_p, off_v, src_p, src_v, dst_p, dst_v);
        inertialize_transition(off_r, off_av, src_r, src_av, dst_r, dst_av);

        inertialize_update(
            out.positions(i), out.velocities(i), off_p, off_v,
            dst_p, dst_v, halflife, dt);
        inertialize_update(
            out.rotations(i), out.angular_velocities(i), off_r, off_av,
            dst_r, dst_av, halflife, dt);
    }

    out.offset_positions.zero();
    out.offset_velocities.zero();
    out.offset_rotations.set(quat());
    out.offset_angular_velocities.zero();
    out.transition_src_position = cur.positions(0);
    out.transition_src_rotation = cur.rotations(0);
    out.transition_dst_position = out.positions(0);
    out.transition_dst_rotation = out.rotations(0);
}

//----------------------------------------------------------------------
// Candidate precomputation and block bounds.

static void paired_build_candidates(paired_character& pc)
{
    const database& db = *pc.db;
    int n = db.nframes();

    pc.cand_wrist_rel_position.resize(n);
    pc.cand_wrist_rel_velocity.resize(n);
    pc.cand_shoulder_rel_position.resize(n);
    pc.cand_elbow_rel_position.resize(n);
    pc.cand_valid.resize(n);

    for (int i = 0; i < n; i++)
    {
        pc.cand_wrist_rel_position(i) = vec3();
        pc.cand_wrist_rel_velocity(i) = vec3();
        pc.cand_shoulder_rel_position(i) = vec3();
        pc.cand_elbow_rel_position(i) = vec3();
        pc.cand_valid(i) = 0;
    }

    // Bone lengths of the contact chain (constant by task requirement).
    {
        vec3 s0, e0, w0;
        quat qs, qe, qw;
        forward_kinematics(s0, qs, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_shoulder);
        forward_kinematics(e0, qe, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_elbow);
        forward_kinematics(w0, qw, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_wrist);
        pc.arm_length_upper = length(e0 - s0);
        pc.arm_length_fore = length(w0 - e0);
    }

    for (int r = 0; r < db.nranges(); r++)
    {
        int rs = db.range_starts(r);
        int re = db.range_stops(r);
        // A candidate must leave a next tick inside the same range.
        for (int i = rs; i < re - 1; i++)
        {
            vec3 wrist_pos, wrist_vel, wrist_av;
            quat wrist_rot;
            forward_kinematics_velocity(
                wrist_pos, wrist_vel, wrist_rot, wrist_av,
                db.bone_positions(i), db.bone_velocities(i),
                db.bone_rotations(i), db.bone_angular_velocities(i),
                db.bone_parents, pc.bone_wrist);

            vec3 root_pos = db.bone_positions(i, 0);
            quat root_rot = db.bone_rotations(i, 0);

            quat root_inv = quat_inv(root_rot);
            pc.cand_wrist_rel_position(i) =
                quat_mul_vec3(root_inv, wrist_pos - root_pos);
            pc.cand_wrist_rel_velocity(i) =
                quat_mul_vec3(root_inv, wrist_vel);

            // Shoulder and elbow positions relative to the root.
            vec3 shoulder_pos, elbow_pos;
            quat shoulder_rot, elbow_rot;
            forward_kinematics(shoulder_pos, shoulder_rot,
                db.bone_positions(i), db.bone_rotations(i), db.bone_parents, pc.bone_shoulder);
            forward_kinematics(elbow_pos, elbow_rot,
                db.bone_positions(i), db.bone_rotations(i), db.bone_parents, pc.bone_elbow);
            pc.cand_shoulder_rel_position(i) = quat_mul_vec3(root_inv, shoulder_pos - root_pos);
            pc.cand_elbow_rel_position(i) = quat_mul_vec3(root_inv, elbow_pos - root_pos);

            pc.cand_valid(i) = 1;
        }
    }

    // Block bounds (16 and 64 frames).
    pc.nblocks_sm = (n + BOUND_SM_SIZE - 1) / BOUND_SM_SIZE;
    pc.nblocks_lr = (n + BOUND_LR_SIZE - 1) / BOUND_LR_SIZE;

    pc.sm_rel_position_min.resize(pc.nblocks_sm); pc.sm_rel_position_max.resize(pc.nblocks_sm);
    pc.sm_rel_velocity_min.resize(pc.nblocks_sm); pc.sm_rel_velocity_max.resize(pc.nblocks_sm);
    pc.sm_valid.resize(pc.nblocks_sm);
    pc.lr_valid.resize(pc.nblocks_lr);

    for (int b = 0; b < pc.nblocks_sm; b++)
    {
        pc.sm_rel_position_min(b) = vec3(+FLT_MAX, +FLT_MAX, +FLT_MAX);
        pc.sm_rel_position_max(b) = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        pc.sm_rel_velocity_min(b) = vec3(+FLT_MAX, +FLT_MAX, +FLT_MAX);
        pc.sm_rel_velocity_max(b) = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        pc.sm_valid(b) = 0;
        for (int i = b * BOUND_SM_SIZE; i < imin2(n, (b + 1) * BOUND_SM_SIZE); i++)
        {
            if (!pc.cand_valid(i)) continue;
            pc.sm_valid(b) = 1;
            vec3 p = pc.cand_wrist_rel_position(i);
            vec3 v = pc.cand_wrist_rel_velocity(i);
            pc.sm_rel_position_min(b) = vec3(
                minf(pc.sm_rel_position_min(b).x, p.x),
                minf(pc.sm_rel_position_min(b).y, p.y),
                minf(pc.sm_rel_position_min(b).z, p.z));
            pc.sm_rel_position_max(b) = vec3(
                maxf(pc.sm_rel_position_max(b).x, p.x),
                maxf(pc.sm_rel_position_max(b).y, p.y),
                maxf(pc.sm_rel_position_max(b).z, p.z));
            pc.sm_rel_velocity_min(b) = vec3(
                minf(pc.sm_rel_velocity_min(b).x, v.x),
                minf(pc.sm_rel_velocity_min(b).y, v.y),
                minf(pc.sm_rel_velocity_min(b).z, v.z));
            pc.sm_rel_velocity_max(b) = vec3(
                maxf(pc.sm_rel_velocity_max(b).x, v.x),
                maxf(pc.sm_rel_velocity_max(b).y, v.y),
                maxf(pc.sm_rel_velocity_max(b).z, v.z));
        }
    }

    int nf = db.nfeatures();
    pc.sm_feat_min.resize(pc.nblocks_sm, nf);
    pc.sm_feat_max.resize(pc.nblocks_sm, nf);
    pc.lr_feat_min.resize(pc.nblocks_lr, nf);
    pc.lr_feat_max.resize(pc.nblocks_lr, nf);
    pc.sm_feat_min.set(+FLT_MAX);
    pc.sm_feat_max.set(-FLT_MAX);
    pc.lr_feat_min.set(+FLT_MAX);
    pc.lr_feat_max.set(-FLT_MAX);

    for (int b = 0; b < pc.nblocks_sm; b++)
    {
        for (int i = b * BOUND_SM_SIZE; i < imin2(n, (b + 1) * BOUND_SM_SIZE); i++)
        {
            if (!pc.cand_valid(i)) continue;
            for (int j = 0; j < nf; j++)
            {
                float fv = (db.features(i, j) - db.features_offset(j)) / db.features_scale(j);
                pc.sm_feat_min(b, j) = minf(pc.sm_feat_min(b, j), fv);
                pc.sm_feat_max(b, j) = maxf(pc.sm_feat_max(b, j), fv);
            }
        }
    }

    pc.lr_rel_position_min.resize(pc.nblocks_lr);
    pc.lr_rel_position_max.resize(pc.nblocks_lr);
    pc.lr_rel_velocity_min.resize(pc.nblocks_lr);
    pc.lr_rel_velocity_max.resize(pc.nblocks_lr);

    for (int b = 0; b < pc.nblocks_lr; b++)
    {
        pc.lr_valid(b) = 0;
        pc.lr_rel_position_min(b) = vec3(+FLT_MAX, +FLT_MAX, +FLT_MAX);
        pc.lr_rel_position_max(b) = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        pc.lr_rel_velocity_min(b) = vec3(+FLT_MAX, +FLT_MAX, +FLT_MAX);
        pc.lr_rel_velocity_max(b) = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (int i = b * BOUND_LR_SIZE; i < imin2(n, (b + 1) * BOUND_LR_SIZE); i++)
        {
            if (!pc.cand_valid(i)) continue;
            pc.lr_valid(b) = 1;
            vec3 p = pc.cand_wrist_rel_position(i);
            vec3 v = pc.cand_wrist_rel_velocity(i);
            pc.lr_rel_position_min(b) = vec3(
                minf(pc.lr_rel_position_min(b).x, p.x),
                minf(pc.lr_rel_position_min(b).y, p.y),
                minf(pc.lr_rel_position_min(b).z, p.z));
            pc.lr_rel_position_max(b) = vec3(
                maxf(pc.lr_rel_position_max(b).x, p.x),
                maxf(pc.lr_rel_position_max(b).y, p.y),
                maxf(pc.lr_rel_position_max(b).z, p.z));
            pc.lr_rel_velocity_min(b) = vec3(
                minf(pc.lr_rel_velocity_min(b).x, v.x),
                minf(pc.lr_rel_velocity_min(b).y, v.y),
                minf(pc.lr_rel_velocity_min(b).z, v.z));
            pc.lr_rel_velocity_max(b) = vec3(
                maxf(pc.lr_rel_velocity_max(b).x, v.x),
                maxf(pc.lr_rel_velocity_max(b).y, v.y),
                maxf(pc.lr_rel_velocity_max(b).z, v.z));
            for (int j = 0; j < nf; j++)
            {
                float fv = (db.features(i, j) - db.features_offset(j)) / db.features_scale(j);
                pc.lr_feat_min(b, j) = minf(pc.lr_feat_min(b, j), fv);
                pc.lr_feat_max(b, j) = maxf(pc.lr_feat_max(b, j), fv);
            }
        }
    }
}

// Lower bound on ||H_a - H_b||^2 for two root-space wrist boxes after
// aligning both roots to their characters' current world roots.
static float paired_box_distance(
    const vec3 a_min, const vec3 a_max,
    const vec3 b_min, const vec3 b_max)
{
    float d2 = 0.0f;
    float lo[3] = {a_min.x, a_min.y, a_min.z};
    float hi[3] = {a_max.x, a_max.y, a_max.z};
    float clo[3] = {b_min.x, b_min.y, b_min.z};
    float chi[3] = {b_max.x, b_max.y, b_max.z};
    for (int k = 0; k < 3; k++)
    {
        float gap = 0.0f;
        if (hi[k] < clo[k]) gap = clo[k] - hi[k];
        else if (chi[k] < lo[k]) gap = lo[k] - chi[k];
        d2 += gap * gap;
    }
    return d2;
}

// Transform a root-space box into a conservative world-space box using the
// current world root rotation/position.
// Current world root of a character.
static void paired_world_root(
    vec3& world_pos, quat& world_rot,
    const paired_character& pc,
    const paired_state& s)
{
    world_pos = quat_mul_vec3(pc.placement_rotation, s.positions(0)) + pc.placement_position;
    world_rot = quat_normalize(quat_mul(pc.placement_rotation, s.rotations(0)));
}

//----------------------------------------------------------------------
// Contact constraint: two-bone IK + verification.
//
// The same routine is used by search previews and by atomically committed
// playback, so a previewed pair is exactly the pair that gets published.

struct paired_arm_info
{
    float l1;                   // shoulder -> elbow
    float l2;                   // elbow -> wrist
    double min_reach;
    double max_reach;
};

static bool paired_arm_info_compute(paired_arm_info& out, const database& db, const paired_character& pc)
{
    vec3 shoulder, elbow, wrist;
    quat q0, q1, q2;
    forward_kinematics(shoulder, q0, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_shoulder);
    forward_kinematics(elbow, q1, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_elbow);
    forward_kinematics(wrist, q2, db.bone_positions(0), db.bone_rotations(0), db.bone_parents, pc.bone_wrist);
    out.l1 = length(elbow - shoulder);
    out.l2 = length(wrist - elbow);
    if (!paired_finite(out.l1) || !paired_finite(out.l2)) return false;
    if (out.l1 <= 1e-5f || out.l2 <= 1e-5f) return false;
    out.min_reach = fabs((double)out.l1 - (double)out.l2) + PAIRED_EPS;
    out.max_reach = (double)out.l1 + (double)out.l2 - PAIRED_EPS;
    return out.min_reach <= out.max_reach;
}

static bool paired_project_branch(
    vec3& branch_normalized,
    const vec3 shoulder,
    const vec3 elbow,
    const vec3 target)
{
    vec3 t = target - shoulder;
    float t_len = length(t);
    if (!paired_finite(t_len) || t_len < 1e-6f) return false;
    t = t / t_len;

    vec3 e = elbow - shoulder;
    vec3 eproj = e - t * dot(e, t);
    float e_len = length(eproj);
    if (!paired_finite(e_len) || e_len < 1e-6f) return false;
    branch_normalized = eproj / e_len;
    return true;
}

// Verify a state against the shared contact after any IK.  Also computes the
// world wrist position/rotation for the caller.
static bool paired_check_contact_state(
    const paired_controller& controller,
    int ch,
    const paired_state& s,
    vec3* out_wrist_world,
    double* out_contact_error)
{
    const paired_character& pc = controller.characters[ch];
    const database& db = *pc.db;
    paired_arm_info setup;
    if (!paired_arm_info_compute(setup, db, pc)) return false;

    vec3 bend = controller.bend_direction[ch];
    float bend_len = length(bend);
    if (!paired_finite(bend) || bend_len < 1e-6f) return false;

    std::vector<vec3> positions;
    std::vector<quat> rotations;
    paired_local_pose_fk(s, db.bone_parents, positions, rotations);

    vec3 S = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_shoulder]) + pc.placement_position;
    vec3 E = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_elbow]) + pc.placement_position;
    vec3 W = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_wrist]) + pc.placement_position;
    if (!paired_finite(S) || !paired_finite(E) || !paired_finite(W)) return false;

    vec3 P = controller.contact_point;
    if (!paired_finite(P)) return false;

    double dist = (double)length(P - S);
    if (dist < setup.min_reach - 1e-9 || dist > setup.max_reach + 1e-9) return false;

    vec3 t = (P - S) / (float)dist;
    vec3 bproj = bend - t * dot(bend, t);
    double bproj_ratio = (double)length(bproj) / (double)bend_len;
    if (bproj_ratio < PAIRED_EPS) return false;

    vec3 branch;
    if (!paired_project_branch(branch, S, E, P)) return false;
    vec3 bn = bproj / length(bproj);
    if (dot(branch, bn) < 1e-4f) return false;

    // Keep the elbow bending on the branch fixed at activation.
    const vec3& ib = controller.initial_branch[ch];
    if (!paired_finite(ib) || length(ib) < 1e-5f) return false;
    if (dot(branch, ib) <= 1e-4f) return false;

    double err = (double)length(W - P);
    if (out_wrist_world) *out_wrist_world = W;
    if (out_contact_error) *out_contact_error = err;
    if (err > PAIRED_CONTACT_EPS) return false;
    return true;
}




// Solve and apply the two-bone IK for one character.  `state` is in database
// local space.  Positions and the bend direction are lifted into world space
// for the solve; only the shoulder and elbow local rotations are rewritten,
// so no root translation or bone-length change is introduced.
static bool paired_apply_ik(
    paired_state& state,
    const paired_character& pc,
    vec3 target_world,
    vec3 bend_world)
{
    const database& db = *pc.db;
    paired_arm_info setup;
    if (!paired_arm_info_compute(setup, db, pc)) return false;

    std::vector<vec3> positions;
    std::vector<quat> rotations;
    paired_local_pose_fk(state, db.bone_parents, positions, rotations);

    int parent = db.bone_parents(pc.bone_shoulder);

    vec3 shoulder = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_shoulder]) + pc.placement_position;
    vec3 elbow = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_elbow]) + pc.placement_position;
    vec3 wrist = quat_mul_vec3(pc.placement_rotation, positions[pc.bone_wrist]) + pc.placement_position;

    quat par_global = parent >= 0
        ? quat_normalize(quat_mul(pc.placement_rotation, rotations[parent]))
        : quat_normalize(pc.placement_rotation);
    quat shoulder_global = quat_normalize(quat_mul(pc.placement_rotation, rotations[pc.bone_shoulder]));
    quat elbow_global = quat_normalize(quat_mul(pc.placement_rotation, rotations[pc.bone_elbow]));

    quat shoulder_lr, elbow_lr;
    ik_two_bone(
        shoulder_lr, elbow_lr,
        shoulder, elbow, wrist,
        target_world, bend_world,
        shoulder_global, elbow_global, par_global,
        PAIRED_SKIP_IK_EPS);

    state.rotations(pc.bone_shoulder) = quat_normalize(shoulder_lr);
    state.rotations(pc.bone_elbow) = quat_normalize(elbow_lr);
    return true;
}

// Preview one search step for a (frame_a, frame_b) pair.  When contact is
// active the previewed states are IK-constrained and re-checked with real
// FK.  `cost_out` receives the feature/relative-wrist objective.
bool paired_preview_step(
    const paired_controller& controller,
    int frame_a,
    int frame_b,
    float dt,
    paired_state& next_a,
    paired_state& next_b,
    float& cost_out)
{
    const paired_character& ca = controller.characters[0];
    const paired_character& cb = controller.characters[1];

    if (!ca.query_valid || !cb.query_valid) return false;
    if (!paired_valid_state(ca.state, ca.db->nbones())) return false;
    if (!paired_valid_state(cb.state, cb.db->nbones())) return false;

    if (frame_a >= ca.db->nframes()) return false;
    if (frame_b >= cb.db->nframes()) return false;

    if (frame_a < 0 || frame_b < 0)
    {
        // The published state may not correspond to a database frame (for
        // example just after contact activation).  A zero-time step simply
        // reproduces it; positive-time steps require database candidates.
        if (dt != 0.0f) return false;
    }

    if (frame_a >= 0 && !ca.cand_valid(frame_a)) return false;
    if (frame_b >= 0 && !cb.cand_valid(frame_b)) return false;

    if (frame_a >= 0)
    {
        paired_tick_state(next_a, ca.state, *ca.db, frame_a + 1, controller.halflife, dt);
    }
    else
    {
        paired_state_copy(next_a, ca.state);
    }
    if (frame_b >= 0)
    {
        paired_tick_state(next_b, cb.state, *cb.db, frame_b + 1, controller.halflife, dt);
    }
    else
    {
        paired_state_copy(next_b, cb.state);
    }

    if (controller.contact_active)
    {
        // The stored state is the previously published pose and velocity
        // (with any IK correction already applied).  After the inertial tick,
        // lock both wrists to the shared point with two-bone IK.  At dt = 0
        // the tick reproduces the published pose exactly, so skipping IK when
        // it already satisfies the contact preserves the elbow branch.
        bool already_valid = dt == 0.0f &&
            paired_check_contact_state(controller, 0, next_a, NULL, NULL) &&
            paired_check_contact_state(controller, 1, next_b, NULL, NULL);
        if (!already_valid)
        {
            if (!paired_apply_ik(next_a, ca, controller.contact_point, controller.bend_direction[0])) return false;
            if (!paired_apply_ik(next_b, cb, controller.contact_point, controller.bend_direction[1])) return false;

            if (!paired_check_contact_state(controller, 0, next_a, NULL, NULL)) return false;
            if (!paired_check_contact_state(controller, 1, next_b, NULL, NULL)) return false;
        }
        next_a.contact_constrained = true;
        next_b.contact_constrained = true;
    }

    // Objective evaluated on the normalized-feature comparison (caller adds
    // the relative wrist terms) is handled in paired_search; here we return
    // a placeholder cost of 0 and let the search compute it.
    cost_out = 0.0f;
    return true;
}

//----------------------------------------------------------------------
// Initialisation and setup.

static bool paired_character_setup(paired_character& pc)
{
    if (!paired_validate_database(pc)) return false;
    paired_build_candidates(pc);
    if (!pc.query_valid)
    {
        pc.query.resize(pc.db->nfeatures());
        pc.query.set(0.0f);
    }
    return true;
}

bool paired_controller_init(
    paired_controller& controller,
    const database& db_a,
    const database& db_b,
    int shoulder_a, int elbow_a, int wrist_a,
    int shoulder_b, int elbow_b, int wrist_b,
    vec3 placement_position_a, quat placement_rotation_a,
    vec3 placement_position_b, quat placement_rotation_b,
    float lambda, float mu, float dt, float halflife)
{
    controller = paired_controller();

    if (!(lambda >= 0.0f) || !paired_finite(lambda)) return false;
    if (!(mu >= 0.0f) || !paired_finite(mu)) return false;
    if (!paired_finite(dt) || dt < 0.0f) return false;
    if (!paired_finite(halflife) || halflife <= 0.0f) return false;

    controller.characters[0].db = &db_a;
    controller.characters[0].bone_shoulder = shoulder_a;
    controller.characters[0].bone_elbow = elbow_a;
    controller.characters[0].bone_wrist = wrist_a;
    controller.characters[0].placement_position = placement_position_a;
    controller.characters[0].placement_rotation = quat_normalize(placement_rotation_a);
    controller.characters[0].query_valid = false;

    controller.characters[1].db = &db_b;
    controller.characters[1].bone_shoulder = shoulder_b;
    controller.characters[1].bone_elbow = elbow_b;
    controller.characters[1].bone_wrist = wrist_b;
    controller.characters[1].placement_position = placement_position_b;
    controller.characters[1].placement_rotation = quat_normalize(placement_rotation_b);
    controller.characters[1].query_valid = false;

    controller.lambda = lambda;
    controller.mu = mu;
    controller.dt = dt;
    controller.halflife = halflife;
    controller.contact_active = false;
    controller.contact_point = vec3();
    controller.bend_direction[0] = vec3();
    controller.bend_direction[1] = vec3();
    controller.initial_branch[0] = vec3();
    controller.initial_branch[1] = vec3();

    // Default queries: first frame of each database.
    for (int ch = 0; ch < 2; ch++)
    {
        paired_character& pc = controller.characters[ch];
        pc.query.resize(pc.db->nfeatures());
        for (int j = 0; j < pc.db->nfeatures(); j++)
        {
            pc.query(j) = pc.db->features(0, j);
        }
        pc.query_valid = true;
    }

    if (!paired_character_setup(controller.characters[0])) return false;
    if (!paired_character_setup(controller.characters[1])) return false;

    paired_state_load_frame(controller.characters[0].state, db_a, db_a.range_starts(0));
    paired_state_load_frame(controller.characters[1].state, db_b, db_b.range_starts(0));

    return true;
}

bool paired_set_state_frame(
    paired_controller& controller,
    int ch,
    int frame)
{
    if (ch < 0 || ch > 1) return false;
    paired_character& pc = controller.characters[ch];
    if (frame < 0 || frame >= pc.db->nframes()) return false;
    paired_state_load_frame(pc.state, *pc.db, frame);
    return true;
}

bool paired_set_query(
    paired_controller& controller,
    int ch,
    const slice1d<float> query)
{
    if (ch < 0 || ch > 1) return false;
    paired_character& pc = controller.characters[ch];
    if (query.size != pc.db->nfeatures()) return false;
    for (int j = 0; j < query.size; j++)
    {
        if (!paired_finite(query(j))) return false;
    }
    pc.query = query;
    pc.query_valid = true;
    return true;
}



//----------------------------------------------------------------------
// Joint search.
//
// Candidate block bounds form a Cartesian hierarchy: 64-frame blocks, then
// 16-frame blocks, then individual frames.  Each block stores feature
// extents (normalized) and conservative root-space wrist position/velocity
// boxes.  Since both characters align their candidate roots to the current
// world roots, transforming each root-space box into world space gives a
// valid lower bound for the relative wrist terms.  Only pairs whose bound
// is not worse than the best feasible cost are descended into, and only
// inside a leaf is the full inertial transition + IK preview executed.

static void paired_normalize_query(std::vector<float>& q, const database& db, const slice1d<float> raw)
{
    q.resize(db.nfeatures());
    for (int j = 0; j < db.nfeatures(); j++)
        q[j] = (raw(j) - db.features_offset(j)) / db.features_scale(j);
}

static float paired_feature_cost(const database& db, const float* qn, int frame)
{
    float d2 = 0.0f;
    for (int j = 0; j < db.nfeatures(); j++)
    {
        float f = (db.features(frame, j) - db.features_offset(j)) / db.features_scale(j);
        float d = qn[j] - f;
        d2 += d * d;
    }
    return d2;
}

static float paired_feature_block_bound(
    const float* qn, int nf, const float* fmin, const float* fmax)
{
    float cost = 0.0f;
    for (int j = 0; j < nf; j++)
    {
        float c = paired_clampf(qn[j], fmin[j], fmax[j]);
        float d = qn[j] - c;
        cost += d * d;
    }
    return cost;
}

// Conservative world box for a root-space box under one world root transform.
static void paired_box_world(
    vec3& wmin, vec3& wmax,
    const vec3 rmin, const vec3 rmax,
    const vec3 world_root, const quat world_rot)
{
    wmin = vec3(+FLT_MAX, +FLT_MAX, +FLT_MAX);
    wmax = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (int c = 0; c < 8; c++)
    {
        vec3 corner(
            (c & 1) ? rmax.x : rmin.x,
            (c & 2) ? rmax.y : rmin.y,
            (c & 4) ? rmax.z : rmin.z);
        vec3 w = quat_mul_vec3(world_rot, corner) + world_root;
        wmin = vec3(minf(wmin.x, w.x), minf(wmin.y, w.y), minf(wmin.z, w.z));
        wmax = vec3(maxf(wmax.x, w.x), maxf(wmax.y, w.y), maxf(wmax.z, w.z));
    }
}

struct paired_block_view
{
    bool valid;
    bool any;
    // Candidate frame interval.
    int i0, i1;
    // Root-space wrist boxes.
    vec3 pmin, pmax, vmin, vmax;
    // Normalized feature extents.
    const float* fmin;
    const float* fmax;
};

static float paired_block_pair_bound(
    const paired_controller& controller,
    const std::vector<float>& qa, const std::vector<float>& qb,
    const paired_block_view& A, const paired_block_view& B,
    const vec3 wroot_a, const quat wrot_a,
    const vec3 wroot_b, const quat wrot_b)
{
    float lb = 0.0f;
    lb += paired_feature_block_bound(qa.data(), (int)qa.size(), A.fmin, A.fmax);
    lb += paired_feature_block_bound(qb.data(), (int)qb.size(), B.fmin, B.fmax);

    vec3 a_lo, a_hi, b_lo, b_hi;
    paired_box_world(a_lo, a_hi, A.pmin, A.pmax, wroot_a, wrot_a);
    paired_box_world(b_lo, b_hi, B.pmin, B.pmax, wroot_b, wrot_b);
    lb += controller.lambda * paired_box_distance(a_lo, a_hi, b_lo, b_hi);

    vec3 av_lo, av_hi, bv_lo, bv_hi;
    paired_box_world(av_lo, av_hi, A.vmin, A.vmax, vec3(), wrot_a);
    paired_box_world(bv_lo, bv_hi, B.vmin, B.vmax, vec3(), wrot_b);
    lb += controller.mu * paired_box_distance(av_lo, av_hi, bv_lo, bv_hi);

    return lb;
}

static bool paired_pair_is_better(bool have, float cost, int ia, int ib,
                                  float best_cost, int best_ia, int best_ib)
{
    if (!have) return true;
    if (cost < best_cost) return true;
    if (cost > best_cost) return false;
    if (ia < best_ia) return true;
    if (ia > best_ia) return false;
    return ib < best_ib;
}

paired_search_result paired_search(const paired_controller& controller)
{
    paired_search_result result;
    result.status = PAIRED_NO_PAIR;
    result.index_a = -1;
    result.index_b = -1;
    result.cost = FLT_MAX;
    result.node_visits = 0;
    result.pair_tests = 0;

    const paired_character& ca = controller.characters[0];
    const paired_character& cb = controller.characters[1];

    if (!ca.query_valid || !cb.query_valid) { result.status = PAIRED_INVALID; return result; }
    if (!paired_valid_state(ca.state, ca.db->nbones())) { result.status = PAIRED_INVALID; return result; }
    if (!paired_valid_state(cb.state, cb.db->nbones())) { result.status = PAIRED_INVALID; return result; }
    if (controller.contact_active)
    {
        if (!paired_finite(controller.contact_point)) { result.status = PAIRED_INVALID; return result; }
        if (!paired_finite(controller.bend_direction[0]) || length(controller.bend_direction[0]) < 1e-6f) { result.status = PAIRED_INVALID; return result; }
        if (!paired_finite(controller.bend_direction[1]) || length(controller.bend_direction[1]) < 1e-6f) { result.status = PAIRED_INVALID; return result; }
    }

    std::vector<float> qa, qb;
    paired_normalize_query(qa, *ca.db, ca.query);
    paired_normalize_query(qb, *cb.db, cb.query);

    vec3 wroot_a, wroot_b;
    quat wrot_a, wrot_b;
    paired_world_root(wroot_a, wrot_a, ca, ca.state);
    paired_world_root(wroot_b, wrot_b, cb, cb.state);

    // ---- Build block views (64 and 16) for both characters.
    std::vector<paired_block_view> lr_a(ca.nblocks_lr), lr_b(cb.nblocks_lr);
    std::vector<paired_block_view> sm_a(ca.nblocks_sm), sm_b(cb.nblocks_sm);

    auto fill_view = [&](paired_block_view& v, const paired_character& pc,
                         bool large, int b) {
        const database& db = *pc.db;
        int bs = large ? BOUND_LR_SIZE : BOUND_SM_SIZE;
        v.i0 = b * bs;
        v.i1 = imin2(db.nframes(), (b + 1) * bs);
        v.valid = large ? pc.lr_valid(b) : pc.sm_valid(b);
        v.any = false;
        if (!v.valid) { v.fmin = NULL; v.fmax = NULL; return; }
        if (large)
        {
            v.pmin = pc.lr_rel_position_min(b); v.pmax = pc.lr_rel_position_max(b);
            v.vmin = pc.lr_rel_velocity_min(b); v.vmax = pc.lr_rel_velocity_max(b);
            v.fmin = &pc.lr_feat_min(b, 0);
            v.fmax = &pc.lr_feat_max(b, 0);
        }
        else
        {
            v.pmin = pc.sm_rel_position_min(b); v.pmax = pc.sm_rel_position_max(b);
            v.vmin = pc.sm_rel_velocity_min(b); v.vmax = pc.sm_rel_velocity_max(b);
            v.fmin = &pc.sm_feat_min(b, 0);
            v.fmax = &pc.sm_feat_max(b, 0);
        }
        v.any = true;
    };

    for (int b = 0; b < ca.nblocks_lr; b++) fill_view(lr_a[b], ca, true, b);
    for (int b = 0; b < cb.nblocks_lr; b++) fill_view(lr_b[b], cb, true, b);
    for (int b = 0; b < ca.nblocks_sm; b++) fill_view(sm_a[b], ca, false, b);
    for (int b = 0; b < cb.nblocks_sm; b++) fill_view(sm_b[b], cb, false, b);

    // ---- Enumerate large-block pairs sorted by their lower bound.
    struct Node
    {
        float lb;
        int a, b;
    };
    std::vector<Node> lr_nodes;
    lr_nodes.reserve((size_t)ca.nblocks_lr * cb.nblocks_lr);
    for (int bia = 0; bia < ca.nblocks_lr; bia++)
    {
        if (!lr_a[bia].any) continue;
        for (int bib = 0; bib < cb.nblocks_lr; bib++)
        {
            if (!lr_b[bib].any) continue;
            float lb = paired_block_pair_bound(controller, qa, qb,
                lr_a[bia], lr_b[bib], wroot_a, wrot_a, wroot_b, wrot_b);
            result.node_visits++;
            lr_nodes.push_back(Node{lb, bia, bib});
        }
    }
    std::sort(lr_nodes.begin(), lr_nodes.end(),
        [](const Node& x, const Node& y) {
            if (x.lb != y.lb) return x.lb < y.lb;
            if (x.a != y.a) return x.a < y.a;
            return x.b < y.b;
        });

    bool have = false;
    int best_ia = -1, best_ib = -1;
    float best_cost = FLT_MAX;
    int pair_tests = 0;

    int sm_per_lr = BOUND_LR_SIZE / BOUND_SM_SIZE;

    for (size_t li = 0; li < lr_nodes.size(); li++)
    {
        const Node& ln = lr_nodes[li];
        if (have && ln.lb > best_cost) break;  // sorted: everything later is worse

        // Enumerate small-block pairs within this large pair.
        std::vector<Node> sm_nodes;
        int sa0 = ln.a * sm_per_lr;
        int sa1 = imin2(ca.nblocks_sm, (ln.a + 1) * sm_per_lr);
        int sb0 = ln.b * sm_per_lr;
        int sb1 = imin2(cb.nblocks_sm, (ln.b + 1) * sm_per_lr);
        for (int sa = sa0; sa < sa1; sa++)
        {
            if (!sm_a[sa].any) continue;
            for (int sb = sb0; sb < sb1; sb++)
            {
                if (!sm_b[sb].any) continue;
                float lb = paired_block_pair_bound(controller, qa, qb,
                    sm_a[sa], sm_b[sb], wroot_a, wrot_a, wroot_b, wrot_b);
                result.node_visits++;
                sm_nodes.push_back(Node{lb, sa, sb});
            }
        }
        std::sort(sm_nodes.begin(), sm_nodes.end(),
            [](const Node& x, const Node& y) {
                if (x.lb != y.lb) return x.lb < y.lb;
                if (x.a != y.a) return x.a < y.a;
                return x.b < y.b;
            });

        for (size_t si = 0; si < sm_nodes.size(); si++)
        {
            const Node& sn = sm_nodes[si];
            if (have && sn.lb > best_cost) break;

            const paired_block_view& A = sm_a[sn.a];
            const paired_block_view& B = sm_b[sn.b];

            // Collect exact-cost pairs that pass every cheap necessary test,
            // then run the full transition preview in ascending cost order.
            // A feasible candidate is guaranteed to be found when one exists
            // (the preview itself is not skipped); ordering only tightens the
            // bound sooner.
            struct LeafPair
            {
                float cost;
                int ia, ib;
            };
            std::vector<LeafPair> leaf_pairs;
            for (int ia = A.i0; ia < A.i1; ia++)
            {
                if (!ca.cand_valid(ia)) continue;
                float cfa = paired_feature_cost(*ca.db, qa.data(), ia);
                if (have && cfa > best_cost) continue;
                vec3 ha = quat_mul_vec3(wrot_a, ca.cand_wrist_rel_position(ia)) + wroot_a;
                vec3 va = quat_mul_vec3(wrot_a, ca.cand_wrist_rel_velocity(ia));

                for (int ib = B.i0; ib < B.i1; ib++)
                {
                    if (!cb.cand_valid(ib)) continue;
                    float cost = cfa + paired_feature_cost(*cb.db, qb.data(), ib);
                    if (have && cost > best_cost) continue;

                    vec3 hb = quat_mul_vec3(wrot_b, cb.cand_wrist_rel_position(ib)) + wroot_b;
                    vec3 vb = quat_mul_vec3(wrot_b, cb.cand_wrist_rel_velocity(ib));
                    vec3 dh = ha - hb;
                    cost += controller.lambda * dot(dh, dh);
                    vec3 dv = va - vb;
                    cost += controller.mu * dot(dv, dv);
                    if (have && cost > best_cost) continue;

                    if (controller.contact_active)
                    {
                        vec3 sa = quat_mul_vec3(wrot_a, ca.cand_shoulder_rel_position(ia)) + wroot_a;
                        float dha = length(controller.contact_point - sa);
                        float l1a = ca.arm_length_upper, l2a = ca.arm_length_fore;
                        if (dha < fabsf(l1a - l2a) + 1e-4f || dha > l1a + l2a - 1e-4f) continue;
                        vec3 sb = quat_mul_vec3(wrot_b, cb.cand_shoulder_rel_position(ib)) + wroot_b;
                        float dhb = length(controller.contact_point - sb);
                        float l1b = cb.arm_length_upper, l2b = cb.arm_length_fore;
                        if (dhb < fabsf(l1b - l2b) + 1e-4f || dhb > l1b + l2b - 1e-4f) continue;

                    }
                    leaf_pairs.push_back(LeafPair{cost, ia, ib});
                }
            }

            std::sort(leaf_pairs.begin(), leaf_pairs.end(),
                [](const LeafPair& x, const LeafPair& y) {
                    if (x.cost != y.cost) return x.cost < y.cost;
                    if (x.ia != y.ia) return x.ia < y.ia;
                    return x.ib < y.ib;
                });

            for (size_t pi = 0; pi < leaf_pairs.size(); pi++)
            {
                const LeafPair& lp = leaf_pairs[pi];
                if (have && lp.cost > best_cost) break;

                if (controller.contact_active)
                {
                    paired_state na, nb;
                    float tmp;
                    pair_tests++;
                    if (!paired_preview_step(controller, lp.ia, lp.ib, controller.dt, na, nb, tmp)) continue;
                }

                if (paired_pair_is_better(have, lp.cost, lp.ia, lp.ib, best_cost, best_ia, best_ib))
                {
                    have = true;
                    best_ia = lp.ia;
                    best_ib = lp.ib;
                    best_cost = lp.cost;
                }
            }
        }
    }

    result.pair_tests = pair_tests;

    if (!have) { result.status = PAIRED_NO_PAIR; return result; }

    // Build the committed next states with identical semantics.
    paired_state na, nb;
    float tmp;
    if (!paired_preview_step(controller, best_ia, best_ib, controller.dt, na, nb, tmp))
    {
        result.status = PAIRED_NO_PAIR;
        return result;
    }


    result.status = PAIRED_OK;
    result.index_a = best_ia;
    result.index_b = best_ib;
    result.cost = best_cost;
    result.next_a = na;
    result.next_b = nb;
    return result;
}

//----------------------------------------------------------------------
// Commit and output.

bool paired_commit(paired_controller& controller, const paired_search_result& result)
{
    if (result.status != PAIRED_OK) return false;
    if (!result.next_a.valid || !result.next_b.valid) return false;
    if (!paired_valid_state(result.next_a, controller.characters[0].db->nbones())) return false;
    if (!paired_valid_state(result.next_b, controller.characters[1].db->nbones())) return false;

    // Both players switch in one step.  No partial publication is possible.
    paired_state_copy(controller.characters[0].state, result.next_a);
    paired_state_copy(controller.characters[1].state, result.next_b);
    return true;
}

void paired_output_pose(
    const paired_controller& controller,
    int ch,
    slice1d<vec3> global_bone_positions,
    slice1d<quat> global_bone_rotations)
{
    const paired_character& pc = controller.characters[ch];
    const paired_state& s = pc.state;
    int n = pc.db->nbones();
    assert(global_bone_positions.size == n && global_bone_rotations.size == n);

    std::vector<vec3> local_positions;
    std::vector<quat> local_rotations;
    paired_local_pose_fk(s, pc.db->bone_parents, local_positions, local_rotations);

    for (int i = 0; i < n; i++)
    {
        global_bone_positions(i) = quat_mul_vec3(pc.placement_rotation, local_positions[i]) + pc.placement_position;
        global_bone_rotations(i) = quat_normalize(quat_mul(pc.placement_rotation, local_rotations[i]));
    }
}

void paired_output_vertices(
    const paired_controller& controller,
    int ch,
    const character& skin,
    slice1d<vec3> global_bone_positions,
    slice1d<quat> global_bone_rotations,
    slice1d<vec3> vertices)
{
    int nbones = controller.characters[ch].db->nbones();
    assert(global_bone_positions.size == nbones);
    assert(global_bone_rotations.size == nbones);
    paired_output_pose(controller, ch, global_bone_positions, global_bone_rotations);
    linear_blend_skinning_positions(
        vertices,
        skin.positions,
        skin.bone_weights,
        skin.bone_indices,
        skin.bone_rest_positions,
        skin.bone_rest_rotations,
        global_bone_positions,
        global_bone_rotations);
}

float paired_contact_error(const paired_controller& controller, int ch)
{
    const paired_character& pc = controller.characters[ch];
    const paired_state& s = pc.state;
    std::vector<vec3> p; std::vector<quat> r;
    paired_local_pose_fk(s, pc.db->bone_parents, p, r);
    vec3 wrist = quat_mul_vec3(pc.placement_rotation, p[pc.bone_wrist]) + pc.placement_position;
    return length(wrist - controller.contact_point);
}

//----------------------------------------------------------------------
// Contact activation.

// Convert a world-space pose into a `paired_state` in database-local space.
static bool paired_import_world_pose(
    paired_state& state,
    const paired_character& pc,
    const slice1d<vec3> global_positions,
    const slice1d<quat> global_rotations)
{
    const database& db = *pc.db;
    int n = db.nbones();
    if (global_positions.size != n || global_rotations.size != n) return false;

    paired_state_alloc(state, n);
    state.valid = true;
    state.frame = -1;
    state.contact_constrained = true;

    // Convert world rotations/positions into database-local form by walking
    // the parent chain.
    std::vector<quat> world_rot_inv(n);
    for (int i = 0; i < n; i++)
    {
        if (!paired_finite(global_positions(i)) || !paired_finite(global_rotations(i))) return false;
        world_rot_inv[i] = quat_inv(quat_normalize(global_rotations(i)));
    }

    for (int i = 0; i < n; i++)
    {
        int p = db.bone_parents(i);
        if (p == -1)
        {
            state.positions(i) = quat_mul_vec3(quat_inv(pc.placement_rotation),
                global_positions(i) - pc.placement_position);
            state.rotations(i) = quat_normalize(quat_mul(quat_inv(pc.placement_rotation), global_rotations(i)));
        }
        else
        {
            quat parent_world_rot = quat_normalize(global_rotations(p));
            quat parent_world_rot_inv = quat_inv(parent_world_rot);
            state.positions(i) = quat_mul_vec3(parent_world_rot_inv,
                global_positions(i) - global_positions(p));
            state.rotations(i) = quat_normalize(quat_mul(parent_world_rot_inv, global_rotations(i)));
        }
        state.velocities(i) = vec3();
        state.angular_velocities(i) = vec3();
    }
    (void)world_rot_inv;

    state.offset_positions.zero();
    state.offset_velocities.zero();
    state.offset_rotations.set(quat());
    state.offset_angular_velocities.zero();
    state.transition_src_position = vec3();
    state.transition_src_rotation = quat();
    state.transition_dst_position = vec3();
    state.transition_dst_rotation = quat();
    return true;
}

// Validate a provided world-space pose against the contact constraints.
// Returns the normalized same-plane elbow projection on success.
static bool paired_validate_contact_pose(
    vec3& branch_out,
    const paired_character& pc,
    const slice1d<vec3> global_positions,
    const vec3 point,
    const vec3 bend)
{
    int n = pc.db->nbones();
    if (global_positions.size != n) return false;
    for (int i = 0; i < n; i++)
    {
        if (!paired_finite(global_positions(i))) return false;
    }

    paired_arm_info setup;
    if (!paired_arm_info_compute(setup, *pc.db, pc)) return false;

    vec3 S = global_positions(pc.bone_shoulder);
    vec3 E = global_positions(pc.bone_elbow);
    vec3 W = global_positions(pc.bone_wrist);
    if (!paired_finite(bend) || length(bend) < 1e-6f) return false;

    double dist = (double)length(point - S);
    if (dist < setup.min_reach - 1e-9 || dist > setup.max_reach + 1e-9) return false;

    vec3 t = (point - S) / (float)dist;
    vec3 bproj = bend - t * dot(bend, t);
    double bproj_ratio = (double)length(bproj) / (double)length(bend);
    if (bproj_ratio < PAIRED_EPS) return false;

    vec3 branch;
    if (!paired_project_branch(branch, S, E, point)) return false;
    vec3 bn = bproj / length(bproj);
    // The normalized bend-direction projection and the normalized initial
    // elbow projection must describe the same branch (distance tolerance).
    double branch_distance = (double)length(branch - bn);
    if (branch_distance > PAIRED_CONTACT_EPS) return false;

    if ((double)length(W - point) > PAIRED_CONTACT_EPS) return false;

    // Store the actual (in-plane) world bend direction so subsequent IK
    // solves keep exactly this elbow branch.
    branch_out = bn;
    return true;
}

bool paired_activate_contact(
    paired_controller& controller,
    vec3 point,
    vec3 bend_direction_a,
    vec3 bend_direction_b,
    const slice1d<vec3> global_positions_a,
    const slice1d<quat> global_rotations_a,
    const slice1d<vec3> global_positions_b,
    const slice1d<quat> global_rotations_b)
{
    // Validate everything against candidate copies; only touch the controller
    // once all checks pass.
    if (!paired_finite(point)) return false;

    vec3 branch_a, branch_b;
    if (!paired_validate_contact_pose(branch_a, controller.characters[0],
            global_positions_a, point, bend_direction_a)) return false;
    if (!paired_validate_contact_pose(branch_b, controller.characters[1],
            global_positions_b, point, bend_direction_b)) return false;

    if (controller.characters[0].state.positions.size != controller.characters[0].db->nbones()) return false;
    if (controller.characters[1].state.positions.size != controller.characters[1].db->nbones()) return false;

    paired_state sa, sb;
    if (!paired_import_world_pose(sa, controller.characters[0], global_positions_a, global_rotations_a)) return false;
    if (!paired_import_world_pose(sb, controller.characters[1], global_positions_b, global_rotations_b)) return false;

    controller.contact_active = true;
    controller.contact_point = point;
    controller.bend_direction[0] = branch_a;
    controller.bend_direction[1] = branch_b;
    controller.initial_branch[0] = branch_a;
    controller.initial_branch[1] = branch_b;

    paired_state_copy(controller.characters[0].state, sa);
    paired_state_copy(controller.characters[1].state, sb);
    return true;
}
