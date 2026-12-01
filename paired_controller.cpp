#include <cstdlib>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <queue>
#include <string>
#include <vector>

#include "paired_controller.h"

namespace paired {

// ---------------------------------------------------------------------------
// Small geometry helpers
// ---------------------------------------------------------------------------

bool finite_vec3(const vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite_quat(const quat& q)
{
    return std::isfinite(q.w) && std::isfinite(q.x) &&
           std::isfinite(q.y) && std::isfinite(q.z);
}

const char* status_name(Status s)
{
    switch (s)
    {
    case Status::Ok:                return "ok";
    case Status::BadConfig:          return "bad_config";
    case Status::BadContactPoint:    return "bad_contact_point";
    case Status::BadBendDirection:  return "bad_bend_direction";
    case Status::BadLibrary:          return "bad_library";
    case Status::BadSkeleton:         return "bad_skeleton";
    case Status::BadPlayer:          return "bad_player";
    case Status::BranchMismatch:      return "branch_mismatch";
    case Status::HandNotAtContact:    return "hand_not_at_contact";
    case Status::NotActivated:        return "not_activated";
    case Status::NoPair:              return "no_pair";
    case Status::CommitFailed:        return "commit_failed";
    }
    return "unknown";
}

vec3 paired_project_perp(const vec3& d, const vec3& t)
{
    return d - t * dot(d, t);
}

float paired_bend_projection_ratio(const vec3& bend, const vec3& t)
{
    float bl = length(bend);
    if (bl <= 1e-12f) return 0.0f;
    return length(paired_project_perp(bend, t)) / bl;
}

bool paired_reachable(float l1, float l2, float distance, float eps)
{
    float low  = fabsf(l1 - l2) + eps;
    float high = l1 + l2 - eps;
    return distance >= low && distance <= high;
}

bool paired_chain_lengths(const database& db, const ArmChain& arm,
                          float& l1, float& l2, std::string* err)
{
    auto fail = [&](const char* msg) -> bool {
        if (err) *err = msg;
        return false;
    };

    int n = db.nbones();
    if (n <= 0) return fail("database has no bones");
    if (arm.shoulder < 0 || arm.shoulder >= n ||
        arm.elbow    < 0 || arm.elbow    >= n ||
        arm.wrist    < 0 || arm.wrist    >= n)
        return fail("arm bone index out of range");
    if (arm.shoulder == arm.elbow || arm.shoulder == arm.wrist || arm.elbow == arm.wrist)
        return fail("arm bone indices must be distinct");
    if (db.bone_parents.size != n)
        return fail("bone_parents size mismatch");
    if (db.bone_parents(arm.elbow) != arm.shoulder)
        return fail("elbow parent must be the shoulder (direct chain)");
    if (db.bone_parents(arm.wrist) != arm.elbow)
        return fail("wrist parent must be the elbow (direct chain)");

    int nf = db.nframes();
    if (nf <= 0) return fail("database has no frames");

    float l10 = 0.0f, l20 = 0.0f;
    for (int f = 0; f < nf; ++f)
    {
        if (!finite_vec3(db.bone_positions(f, arm.elbow)) ||
            !finite_vec3(db.bone_positions(f, arm.wrist)))
            return fail("non-finite arm bone local position");

        float a = length(db.bone_positions(f, arm.elbow)); // shoulder->elbow
        float b = length(db.bone_positions(f, arm.wrist)); // elbow->wrist
        if (!(a > 1e-6f) || !(b > 1e-6f))
            return fail("arm bone length must be positive");

        if (f == 0) { l10 = a; l20 = b; }
        else
        {
            // Bone lengths are fixed across the library (joint scales are 1).
            if (fabsf(a - l10) > 1e-4f || fabsf(b - l20) > 1e-4f)
                return fail("arm bone lengths vary across frames");
        }
    }

    l1 = l10;
    l2 = l20;
    return true;
}

void paired_candidate_wrist_geometry(
    const database& db, const ArmChain& arm, int frame,
    const vec3& root_pos, const quat& root_rot,
    vec3& h, vec3& v)
{
    vec3 wrist_pos, wrist_vel;
    quat wrist_rot;
    vec3 wrist_angvel;

    forward_kinematics_velocity(
        wrist_pos, wrist_vel, wrist_rot, wrist_angvel,
        db.bone_positions(frame),
        db.bone_velocities(frame),
        db.bone_rotations(frame),
        db.bone_angular_velocities(frame),
        db.bone_parents,
        arm.wrist);

    vec3 db_root_pos = db.bone_positions(frame, 0);
    quat db_root_rot = db.bone_rotations(frame, 0);

    // Rigid alignment of the candidate root onto the character's current
    // world root placement.
    h = root_pos + quat_mul_vec3(root_rot,
            quat_inv_mul_vec3(db_root_rot, wrist_pos - db_root_pos));
    v = quat_mul_vec3(root_rot, quat_inv_mul_vec3(db_root_rot, wrist_vel));
}

// A candidate frame is usable only when it has the following tick inside the
// same range (it must not cross range_stop).
static bool frame_has_next_tick(const database& db, int frame)
{
    for (int r = 0; r < db.nranges(); ++r)
    {
        int s = db.range_starts(r);
        int e = db.range_stops(r);
        if (frame >= s && frame + 1 < e)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Shared pose measurement + IK lock tail (used by preview, commit and setup)
// ---------------------------------------------------------------------------

namespace {

struct PoseMeasure
{
    bool completed = false;
    vec3 shoulder = vec3();
    vec3 elbow    = vec3();
    vec3 wrist    = vec3();
    vec3 t        = vec3(0, 0, 1);
    vec3 pole     = vec3();

    float distance   = 0.0f;
    float reach_low  = 0.0f;
    float reach_high = 0.0f;
    float bend_ratio = 0.0f;
    float eproj_len  = 0.0f;
    float branch_dist = FLT_MAX;
    float wrist_err  = FLT_MAX;

    bool reachable = false;
    bool bend_ok   = false;
    bool branch_ok = false;
    bool contact_ok = false;
};

PoseMeasure measure_pose(
    const slice1d<vec3>& local_pos,
    const slice1d<quat>& local_rot,
    const slice1d<int>& parents,
    const ArmChain& arm,
    float l1, float l2,
    const vec3& target, const vec3& bend,
    const Config& cfg)
{
    PoseMeasure m;

    int n = parents.size;
    array1d<vec3> gp(n);
    array1d<quat> gr(n);
    forward_kinematics_full(gp, gr, local_pos, local_rot, parents);

    m.shoulder = gp(arm.shoulder);
    m.elbow    = gp(arm.elbow);
    m.wrist    = gp(arm.wrist);

    vec3 rel = target - m.shoulder;
    m.distance = length(rel);
    if (!(m.distance > 1e-9f) || !finite_vec3(target) || !finite_vec3(bend))
        return m;

    m.t = rel / m.distance;
    m.reach_low  = fabsf(l1 - l2) + cfg.reach_eps;
    m.reach_high = l1 + l2 - cfg.reach_eps;
    m.reachable  = paired_reachable(l1, l2, m.distance, cfg.reach_eps);

    float bend_len = length(bend);
    vec3 bend_perp = paired_project_perp(bend, m.t);
    float bend_perp_len = length(bend_perp);
    m.bend_ratio = bend_len > 1e-12f ? bend_perp_len / bend_len : 0.0f;
    m.bend_ok = bend_len > 1e-8f && m.bend_ratio >= cfg.bend_eps;
    if (bend_perp_len > 1e-12f)
        m.pole = bend_perp / bend_perp_len;

    vec3 elbow_perp = paired_project_perp(m.elbow - m.shoulder, m.t);
    m.eproj_len = length(elbow_perp);
    if (m.eproj_len > 1e-9f && length(m.pole) > 1e-9f)
        m.branch_dist = length(normalize(elbow_perp) - m.pole);
    m.branch_ok = m.eproj_len > 1e-5f && m.branch_dist <= cfg.branch_eps;

    m.wrist_err = length(m.wrist - target);
    m.contact_ok = m.wrist_err <= cfg.contact_eps;

    m.completed = true;
    return m;
}

// The single IK + verification tail.  Mutates the shoulder/elbow LOCAL
// rotations through the supplied views (works for Player arrays and database
// frame rows alike).  No root position and no bone scale is touched.
ArmStepInfo ik_lock_and_verify(
    slice1d<vec3> local_pos,
    slice1d<quat> local_rot,
    const slice1d<int> parents,
    const ArmChain& arm,
    float l1, float l2,
    const vec3& contact, const vec3& bend,
    const Config& cfg)
{
    ArmStepInfo info;
    info.upper_arm_length = l1;
    info.fore_arm_length  = l2;

    PoseMeasure pre = measure_pose(local_pos, local_rot, parents, arm,
                                   l1, l2, contact, bend, cfg);
    info.shoulder_distance = pre.distance;
    info.reach_low  = pre.reach_low;
    info.reach_high = pre.reach_high;
    info.bend_ratio = pre.bend_ratio;
    info.shoulder_world = pre.shoulder;
    info.elbow_world    = pre.elbow;
    info.wrist_world    = pre.wrist;
    info.pole_world     = pre.pole;

    if (!pre.completed)
    {
        info.reject = Status::BadPlayer;
        return info;
    }
    if (!pre.reachable)
    {
        info.reject = Status::NoPair;
        return info;
    }
    if (!pre.bend_ok)
    {
        info.reject = Status::BadBendDirection;
        return info;
    }

    int n = parents.size;
    array1d<vec3> gp(n);
    array1d<quat> gr(n);
    forward_kinematics_full(gp, gr, local_pos, local_rot, parents);

    vec3 a = gp(arm.shoulder);
    vec3 b = gp(arm.elbow);
    vec3 c = gp(arm.wrist);

    if (length(b - a) < 1e-9f || length(c - b) < 1e-9f || length(c - a) < 1e-9f)
    {
        info.reject = Status::BadSkeleton;
        return info;
    }

    int shoulder_parent = parents(arm.shoulder);
    quat parent_global_rot = shoulder_parent >= 0 ? gr(shoulder_parent) : quat();

    quat shoulder_local_rot;
    quat elbow_local_rot;
    ik_two_bone(
        shoulder_local_rot, elbow_local_rot,
        a, b, c, contact, pre.pole,
        gr(arm.shoulder), gr(arm.elbow), parent_global_rot,
        0.0f);

    // Only the two chain joint rotations are solved; roots/positions/lengths
    // are never modified.
    local_rot(arm.shoulder) = shoulder_local_rot;
    local_rot(arm.elbow)    = elbow_local_rot;

    PoseMeasure post = measure_pose(local_pos, local_rot, parents, arm,
                                    l1, l2, contact, bend, cfg);
    info.contact_error = post.wrist_err;
    info.branch_dist   = post.branch_dist;
    info.bend_ratio    = post.bend_ratio;
    info.shoulder_world = post.shoulder;
    info.elbow_world    = post.elbow;
    info.wrist_world    = post.wrist;
    info.pole_world     = post.pole;

    bool branch_kept = post.eproj_len > 1e-5f &&
                       post.branch_dist <= cfg.branch_keep_eps;
    info.feasible = post.completed && post.reachable && post.bend_ok &&
                    post.contact_ok && branch_kept;
    if (!info.feasible)
    {
        if (!post.contact_ok) info.reject = Status::NoPair;
        else if (!branch_kept) info.reject = Status::BranchMismatch;
        else info.reject = Status::NoPair;
    }
    else
    {
        info.reject = Status::Ok;
    }
    return info;
}

void box_expand(Box3& box, const vec3& p)
{
    if (box.empty)
    {
        box.mn = box.mx = p;
        box.empty = false;
    }
    else
    {
        box.mn.x = minf(box.mn.x, p.x); box.mn.y = minf(box.mn.y, p.y); box.mn.z = minf(box.mn.z, p.z);
        box.mx.x = maxf(box.mx.x, p.x); box.mx.y = maxf(box.mx.y, p.y); box.mx.z = maxf(box.mx.z, p.z);
    }
}

float box_pair_distance_sq(const Box3& a, const Box3& b)
{
    if (a.empty || b.empty) return FLT_MAX;
    float gx = maxf(0.0f, maxf(a.mn.x - b.mx.x, b.mn.x - a.mx.x));
    float gy = maxf(0.0f, maxf(a.mn.y - b.mx.y, b.mn.y - a.mx.y));
    float gz = maxf(0.0f, maxf(a.mn.z - b.mx.z, b.mn.z - a.mx.z));
    return gx * gx + gy * gy + gz * gz;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Shared public arm step
// ---------------------------------------------------------------------------

bool paired_lock_wrist(
    Player& p, const database& db, const ArmChain& arm,
    const vec3& target, const vec3& bend_world,
    const Config& cfg, ArmStepInfo& info)
{
    float l1 = 0.0f, l2 = 0.0f;
    if (!paired_chain_lengths(db, arm, l1, l2))
    {
        info = ArmStepInfo();
        info.reject = Status::BadSkeleton;
        return false;
    }
    info = ik_lock_and_verify(p.pos, p.rot, db.bone_parents, arm,
                              l1, l2, target, bend_world, cfg);
    p.valid = true;
    return info.feasible;
}

bool paired_run_arm_step(
    Player& p, const database& db, const ArmChain& arm,
    int match_frame, int next_frame,
    const vec3& contact, const vec3& bend_world,
    const Config& cfg, ArmStepInfo& info)
{
    float l1 = 0.0f, l2 = 0.0f;
    if (!paired_chain_lengths(db, arm, l1, l2))
    {
        info = ArmStepInfo();
        info.reject = Status::BadSkeleton;
        return false;
    }

    int nf = db.nframes();
    if (match_frame < 0 || match_frame >= nf ||
        next_frame != match_frame + 1 || next_frame >= nf ||
        !frame_has_next_tick(db, match_frame))
    {
        info = ArmStepInfo();
        info.reject = Status::BadLibrary;
        return false;
    }

    // Zero-time initialization reproduces the already published pose exactly;
    // the caller-provided pose is already contact constrained on the right
    // branch, so no solve or mutation is performed.
    if (!(cfg.dt > 0.0f))
    {
        PoseMeasure m = measure_pose(p.pos, p.rot, db.bone_parents, arm,
                                      l1, l2, contact, bend_world, cfg);
        info = ArmStepInfo();
        info.upper_arm_length = l1;
        info.fore_arm_length  = l2;
        info.shoulder_distance = m.distance;
        info.reach_low  = m.reach_low;
        info.reach_high = m.reach_high;
        info.bend_ratio = m.bend_ratio;
        info.branch_dist = m.branch_dist;
        info.contact_error = m.wrist_err;
        info.shoulder_world = m.shoulder;
        info.elbow_world    = m.elbow;
        info.wrist_world    = m.wrist;
        info.pole_world     = m.pole;
        bool branch_kept = m.eproj_len > 1e-5f &&
                           m.branch_dist <= cfg.branch_keep_eps;
        info.feasible = m.completed && m.reachable && m.bend_ok &&
                        m.contact_ok && branch_kept;
        info.reject = info.feasible ? Status::Ok : Status::NoPair;
        p.match_frame = match_frame;
        p.next_frame  = next_frame;
        p.valid = true;
        return info.feasible;
    }

    // Fresh transition initialized from the last actually published
    // (post-IK) pose and velocity.  Offsets start clean so the transition
    // residual is exactly published-minus-destination and the first update
    // is the same inertialization used by formal playback.
    p.off_pos.zero();
    p.off_vel.zero();
    p.off_angvel.zero();
    p.off_rot.set(quat());

    inertialize_pose_transition(
        p.off_pos, p.off_vel, p.off_rot, p.off_angvel,
        p.anchor_src_pos, p.anchor_src_rot,
        p.anchor_dst_pos, p.anchor_dst_rot,
        p.pos(0), p.vel(0), p.rot(0), p.angvel(0),
        p.pos, p.vel, p.rot, p.angvel,
        db.bone_positions(match_frame),
        db.bone_velocities(match_frame),
        db.bone_rotations(match_frame),
        db.bone_angular_velocities(match_frame));

    // One tick at the common dt, feeding the candidate's next frame.
    inertialize_pose_update(
        p.pos, p.vel, p.rot, p.angvel,
        p.off_pos, p.off_vel, p.off_rot, p.off_angvel,
        db.bone_positions(next_frame),
        db.bone_velocities(next_frame),
        db.bone_rotations(next_frame),
        db.bone_angular_velocities(next_frame),
        p.anchor_src_pos, p.anchor_src_rot,
        p.anchor_dst_pos, p.anchor_dst_rot,
        cfg.halflife, cfg.dt);

    // After inertialization: lock the wrist to the shared contact with the
    // fixed branch, then verify with real FK.  This is the exact same tail
    // used by the formal commit.
    info = ik_lock_and_verify(p.pos, p.rot, db.bone_parents, arm,
                              l1, l2, contact, bend_world, cfg);

    p.match_frame = match_frame;
    p.next_frame  = next_frame;
    p.valid = true;
    return info.feasible;
}

// ---------------------------------------------------------------------------
// Controller construction / configuration
// ---------------------------------------------------------------------------

Controller::Controller()
{
    // Default contact setup is replaced by the caller via set_contact.
}

void Controller::set_config(const Config& cfg) { cfg_ = cfg; }

void Controller::set_contact(const Contact& contact) { contact_ = contact; }

void Controller::set_character(int slot, const CharacterSpec& spec)
{
    if (slot < 0 || slot > 1) return;
    ch_[slot].spec = spec;
}

const CharacterSpec& Controller::character(int slot) const
{
    return ch_[slot < 0 ? 0 : (slot > 1 ? 1 : slot)].spec;
}

void Controller::set_player(int slot, const Player& player)
{
    if (slot < 0 || slot > 1) return;
    ch_[slot].player = player;
    ch_[slot].has_player = true;
}

Player& Controller::player(int slot)
{
    return ch_[slot < 0 ? 0 : (slot > 1 ? 1 : slot)].player;
}

const Player& Controller::player(int slot) const
{
    return ch_[slot < 0 ? 0 : (slot > 1 ? 1 : slot)].player;
}

bool Controller::has_player(int slot) const
{
    int s = slot < 0 ? 0 : (slot > 1 ? 1 : slot);
    return ch_[s].has_player;
}

Player Controller::make_player_from_frame(int slot, int frame) const
{
    int s = slot < 0 ? 0 : (slot > 1 ? 1 : slot);
    const CharacterSpec& spec = ch_[s].spec;
    const database& db = *spec.db;

    Player p;
    p.nbones = db.nbones();
    p.pos    = db.bone_positions(frame);
    p.vel    = db.bone_velocities(frame);
    p.rot    = db.bone_rotations(frame);
    p.angvel = db.bone_angular_velocities(frame);

    p.off_pos.resize(p.nbones);    p.off_pos.zero();
    p.off_vel.resize(p.nbones);    p.off_vel.zero();
    p.off_angvel.resize(p.nbones); p.off_angvel.zero();
    p.off_rot.resize(p.nbones);     p.off_rot.set(quat());

    // Install the fixed world root placement as bone 0 so player FK globals
    // are already in shared world coordinates.  The declared placement is
    // fixed during the activity; clip root velocity is not carried.
    p.pos(0)    = spec.root_position;
    p.rot(0)    = spec.root_rotation;
    p.vel(0)    = vec3();
    p.angvel(0) = vec3();

    p.match_frame = frame;
    p.next_frame  = frame;
    p.valid = true;
    return p;
}

// ---------------------------------------------------------------------------
// Activation validation
// ---------------------------------------------------------------------------

Status Controller::activate(std::string* err)
{
    auto fail = [&](Status st, const std::string& msg) -> Status {
        last_error_ = msg;
        if (err) *err = msg;
        activated_ = false;
        return st;
    };

    if (!(cfg_.dt >= 0.0f) || !std::isfinite(cfg_.dt))
        return fail(Status::BadConfig, "dt must be finite and non-negative");
    if (!(cfg_.halflife > 0.0f) || !std::isfinite(cfg_.halflife))
        return fail(Status::BadConfig, "halflife must be finite and positive");
    if (!(cfg_.lambda >= 0.0f) || !std::isfinite(cfg_.lambda) ||
        !(cfg_.mu >= 0.0f) || !std::isfinite(cfg_.mu))
        return fail(Status::BadConfig, "lambda and mu must be finite and non-negative");
    if (!(cfg_.reach_eps > 0.0f) || !(cfg_.contact_eps > 0.0f) ||
        !(cfg_.bend_eps > 0.0f) || !(cfg_.branch_eps > 0.0f))
        return fail(Status::BadConfig, "tolerance epsilons must be positive");

    if (!finite_vec3(contact_.point))
        return fail(Status::BadContactPoint, "contact point must be finite");
    if (!finite_vec3(contact_.bend_a) || !finite_vec3(contact_.bend_b))
        return fail(Status::BadBendDirection, "bend directions must be finite");
    if (length(contact_.bend_a) <= 1e-8f || length(contact_.bend_b) <= 1e-8f)
        return fail(Status::BadBendDirection, "bend directions must be non-zero");

    for (int s = 0; s < 2; ++s)
    {
        const CharacterSpec& spec = ch_[s].spec;
        const char* tag = (s == 0 ? "A" : "B");

        if (!spec.db)
            return fail(Status::BadLibrary, std::string("character ") + tag + " has no database");
        const database& db = *spec.db;

        if (db.nframes() <= 0 || db.nbones() <= 0)
            return fail(Status::BadLibrary, std::string("database ") + tag + " is empty");
        if (db.bone_positions.rows != db.nframes() ||
            db.bone_positions.cols != db.nbones() ||
            db.bone_rotations.rows != db.nframes() ||
            db.bone_rotations.cols != db.nbones())
            return fail(Status::BadLibrary, std::string("database ") + tag + " bone arrays malformed");
        if (db.bone_parents.size != db.nbones())
            return fail(Status::BadLibrary, std::string("database ") + tag + " parents size mismatch");
        if (db.nfeatures() <= 0)
            return fail(Status::BadLibrary, std::string("database ") + tag + " has no features");
        if (db.features.rows != db.nframes() || db.features.cols != db.nfeatures())
            return fail(Status::BadLibrary, std::string("database ") + tag + " feature matrix malformed");
        if (db.features_offset.size != db.nfeatures() ||
            db.features_scale.size != db.nfeatures())
            return fail(Status::BadLibrary, std::string("database ") + tag + " feature offset/scale size mismatch");
        for (int k = 0; k < db.nfeatures(); ++k)
        {
            float sc = db.features_scale(k);
            if (!std::isfinite(sc) || sc <= 0.0f)
                return fail(Status::BadLibrary, std::string("database ") + tag +
                            " has zero/non-finite features_scale at dim " + std::to_string(k));
            if (!std::isfinite(db.features_offset(k)))
                return fail(Status::BadLibrary, std::string("database ") + tag +
                            " has non-finite features_offset at dim " + std::to_string(k));
        }
        if (db.nranges() <= 0)
            return fail(Status::BadLibrary, std::string("database ") + tag + " has no ranges");
        for (int r = 0; r < db.nranges(); ++r)
        {
            int st = db.range_starts(r), en = db.range_stops(r);
            if (st < 0 || en > db.nframes() || st >= en)
                return fail(Status::BadLibrary, std::string("database ") + tag + " has illegal range");
        }

        float l1 = 0.0f, l2 = 0.0f;
        std::string chain_err;
        if (!paired_chain_lengths(db, spec.arm, l1, l2, &chain_err))
            return fail(Status::BadSkeleton, std::string("character ") + tag + ": " + chain_err);

        if (!ch_[s].has_player || !ch_[s].player.valid)
            return fail(Status::BadPlayer, std::string("character ") + tag + " has no valid player state");
        const Player& p = ch_[s].player;
        if (p.nbones != db.nbones() ||
            p.pos.size != db.nbones() || p.rot.size != db.nbones() ||
            p.vel.size != db.nbones() || p.angvel.size != db.nbones() ||
            p.off_pos.size != db.nbones() || p.off_rot.size != db.nbones())
            return fail(Status::BadPlayer, std::string("character ") + tag + " player sizing mismatch");

        // The player root is the declared world root placement.
        if (length(p.pos(0) - spec.root_position) > 1e-4f)
            return fail(Status::BadPlayer, std::string("character ") + tag +
                        " player root position does not match world root placement");
        if (quat_angle_between(p.rot(0), spec.root_rotation) > 1e-3f)
            return fail(Status::BadPlayer, std::string("character ") + tag +
                        " player root rotation does not match world root placement");

        const vec3& bend = (s == 0 ? contact_.bend_a : contact_.bend_b);
        PoseMeasure m = measure_pose(p.pos, p.rot, db.bone_parents, spec.arm,
                                     l1, l2, contact_.point, bend, cfg_);
        if (!m.completed)
            return fail(Status::BadPlayer, std::string("character ") + tag + " pose FK failed");
        if (m.wrist_err > cfg_.contact_eps)
            return fail(Status::HandNotAtContact, std::string("character ") + tag +
                        " initial hand is not at the shared contact (error=" +
                        std::to_string(m.wrist_err) + ")");
        if (m.bend_ratio < cfg_.bend_eps)
            return fail(Status::BadBendDirection, std::string("character ") + tag +
                        " bend projection ratio " + std::to_string(m.bend_ratio) +
                        " below " + std::to_string(cfg_.bend_eps));
        if (m.eproj_len <= 1e-5f)
            return fail(Status::BranchMismatch, std::string("character ") + tag +
                        " initial elbow in-plane projection is zero");
        if (m.branch_dist > cfg_.branch_eps)
            return fail(Status::BranchMismatch, std::string("character ") + tag +
                        " initial elbow branch distance " + std::to_string(m.branch_dist) +
                        " exceeds " + std::to_string(cfg_.branch_eps));
    }

    activated_ = true;
    last_error_.clear();
    return Status::Ok;
}

// ---------------------------------------------------------------------------
// Search context (normalized queries, candidate geometry, block bounds)
// ---------------------------------------------------------------------------

void Controller::reset_search_context()
{
    prepared_ = false;
    qn_[0].resize(0); qn_[1].resize(0);
    candidate_[0].resize(0); candidate_[1].resize(0);
    candidate_frames_[0].clear(); candidate_frames_[1].clear();
    geom_h_[0].resize(0); geom_h_[1].resize(0);
    geom_v_[0].resize(0); geom_v_[1].resize(0);
    h_lr_[0].clear(); h_lr_[1].clear();
    v_lr_[0].clear(); v_lr_[1].clear();
    h_sm_[0].clear(); h_sm_[1].clear();
    v_sm_[0].clear(); v_sm_[1].clear();
    n_lr_[0] = n_lr_[1] = n_sm_[0] = n_sm_[1] = 0;
}

Status Controller::build_search_context(std::string* err)
{
    (void)err; // context construction currently cannot fail after validation
    for (int s = 0; s < 2; ++s)
    {
        database& db = *ch_[s].spec.db;
        int nf = db.nframes();

        if (db.bound_sm_min.rows == 0 || db.bound_lr_min.rows == 0)
            database_build_bounds(db);

        candidate_[s].resize(nf);
        candidate_[s].set(0);
        candidate_frames_[s].clear();
        for (int f = 0; f < nf; ++f)
        {
            if (frame_has_next_tick(db, f))
            {
                candidate_[s](f) = 1;
                candidate_frames_[s].push_back(f);
            }
        }

        geom_h_[s].resize(nf);
        geom_v_[s].resize(nf);
        for (int f : candidate_frames_[s])
        {
            paired_candidate_wrist_geometry(
                db, ch_[s].spec.arm, f,
                ch_[s].spec.root_position, ch_[s].spec.root_rotation,
                geom_h_[s](f), geom_v_[s](f));
        }

        n_lr_[s] = (nf + BOUND_LR_SIZE - 1) / BOUND_LR_SIZE;
        n_sm_[s] = (nf + BOUND_SM_SIZE - 1) / BOUND_SM_SIZE;
        h_lr_[s].assign(n_lr_[s], Box3());
        v_lr_[s].assign(n_lr_[s], Box3());
        h_sm_[s].assign(n_sm_[s], Box3());
        v_sm_[s].assign(n_sm_[s], Box3());

        for (int f : candidate_frames_[s])
        {
            int ilr = f / BOUND_LR_SIZE;
            int ism = f / BOUND_SM_SIZE;
            box_expand(h_lr_[s][ilr], geom_h_[s](f));
            box_expand(v_lr_[s][ilr], geom_v_[s](f));
            box_expand(h_sm_[s][ism], geom_h_[s](f));
            box_expand(v_sm_[s][ism], geom_v_[s](f));
        }
    }

    prepared_ = true;
    return Status::Ok;
}

Status Controller::prepare(const slice1d<float>& query_a,
                           const slice1d<float>& query_b,
                           std::string* err)
{
    if (!activated_)
    {
        last_error_ = "activate() must succeed before search";
        if (err) *err = last_error_;
        return Status::NotActivated;
    }

    const slice1d<float> q[2] = {query_a, query_b};
    for (int s = 0; s < 2; ++s)
    {
        const database& db = *ch_[s].spec.db;
        int nf_feat = db.nfeatures();
        if (q[s].size != nf_feat)
        {
            last_error_ = std::string("query feature size mismatch for character ") +
                          (s == 0 ? "A" : "B");
            if (err) *err = last_error_;
            return Status::BadConfig;
        }
        qn_[s].resize(nf_feat);
        for (int k = 0; k < nf_feat; ++k)
        {
            float raw = q[s](k);
            if (!std::isfinite(raw))
            {
                last_error_ = "query contains non-finite values";
                if (err) *err = last_error_;
                return Status::BadConfig;
            }
            qn_[s](k) = (raw - db.features_offset(k)) / db.features_scale(k);
        }
    }

    Status st = build_search_context(err);
    if (st != Status::Ok) return st;
    return Status::Ok;
}

void Controller::compute_cost(int ia, int ib, CostParts& parts) const
{
    const database& dbA = *ch_[0].spec.db;
    const database& dbB = *ch_[1].spec.db;

    parts = CostParts();
    int nfA = dbA.nfeatures();
    for (int k = 0; k < nfA; ++k)
    {
        float d = qn_[0](k) - dbA.features(ia, k);
        parts.feat_a += d * d;
    }
    int nfB = dbB.nfeatures();
    for (int k = 0; k < nfB; ++k)
    {
        float d = qn_[1](k) - dbB.features(ib, k);
        parts.feat_b += d * d;
    }

    parts.h_a = geom_h_[0](ia);
    parts.h_b = geom_h_[1](ib);
    parts.v_a = geom_v_[0](ia);
    parts.v_b = geom_v_[1](ib);

    vec3 dh = parts.h_a - parts.h_b;
    vec3 dv = parts.v_a - parts.v_b;
    parts.pos = cfg_.lambda * dot(dh, dh);
    parts.vel = cfg_.mu     * dot(dv, dv);
    parts.total = parts.feat_a + parts.feat_b + parts.pos + parts.vel;
}

float Controller::raw_pair_cost(int ia, int ib, CostParts* parts) const
{
    CostParts p;
    compute_cost(ia, ib, p);
    if (parts) *parts = p;
    return p.total;
}

float Controller::node_lb_lr(int la, int lb) const
{
    const database& dbA = *ch_[0].spec.db;
    const database& dbB = *ch_[1].spec.db;
    float lower = 0.0f;

    int nfA = dbA.nfeatures();
    for (int k = 0; k < nfA; ++k)
    {
        float q = qn_[0](k);
        float d = q - clampf(q, dbA.bound_lr_min(la, k), dbA.bound_lr_max(la, k));
        lower += d * d;
    }
    int nfB = dbB.nfeatures();
    for (int k = 0; k < nfB; ++k)
    {
        float q = qn_[1](k);
        float d = q - clampf(q, dbB.bound_lr_min(lb, k), dbB.bound_lr_max(lb, k));
        lower += d * d;
    }

    lower += cfg_.lambda * box_pair_distance_sq(h_lr_[0][la], h_lr_[1][lb]);
    lower += cfg_.mu     * box_pair_distance_sq(v_lr_[0][la], v_lr_[1][lb]);
    return lower;
}

float Controller::node_lb_sm(int sa, int sb) const
{
    const database& dbA = *ch_[0].spec.db;
    const database& dbB = *ch_[1].spec.db;
    float lb = 0.0f;

    int nfA = dbA.nfeatures();
    for (int k = 0; k < nfA; ++k)
    {
        float q = qn_[0](k);
        float d = q - clampf(q, dbA.bound_sm_min(sa, k), dbA.bound_sm_max(sa, k));
        lb += d * d;
    }
    int nfB = dbB.nfeatures();
    for (int k = 0; k < nfB; ++k)
    {
        float q = qn_[1](k);
        float d = q - clampf(q, dbB.bound_sm_min(sb, k), dbB.bound_sm_max(sb, k));
        lb += d * d;
    }

    lb += cfg_.lambda * box_pair_distance_sq(h_sm_[0][sa], h_sm_[1][sb]);
    lb += cfg_.mu     * box_pair_distance_sq(v_sm_[0][sa], v_sm_[1][sb]);
    return lb;
}

bool Controller::pair_key_better(float cost, int i, int j,
                                 float best_cost, int best_i, int best_j) const
{
    if (cost < best_cost) return true;
    if (cost > best_cost) return false;
    return (i < best_i) || (i == best_i && j < best_j);
}

// ---------------------------------------------------------------------------
// Bounded joint branch-and-bound search
// ---------------------------------------------------------------------------

Status Controller::run_bounded(Result& out)
{
    out = Result();
    stats_ = Stats();

    if (!activated_)
    {
        out.status = Status::NotActivated;
        return Status::NotActivated;
    }
    if (!prepared_)
    {
        out.status = Status::NotActivated;
        last_error_ = "prepare() before run_bounded()";
        return Status::NotActivated;
    }

    int na = (int)candidate_frames_[0].size();
    int nb = (int)candidate_frames_[1].size();
    stats_.candidate_pairs = na * nb;

    if (na == 0 || nb == 0)
    {
        out.status = Status::NoPair;
        out.stats = stats_;
        return Status::NoPair;
    }

    struct Node
    {
        float lb;
        int level; // 0 = large (LR) block pair, 1 = small (SM) block pair
        int a, b;
    };
    auto cmp = [](const Node& x, const Node& y)
    {
        if (x.lb != y.lb) return x.lb > y.lb; // min lower bound first
        if (x.level != y.level) return x.level > y.level;
        if (x.a != y.a) return x.a > y.a;
        return x.b > y.b;
    };
    std::priority_queue<Node, std::vector<Node>, decltype(cmp)> pq(cmp);

    bool have = false;
    float best_cost = FLT_MAX;
    int best_i = -1, best_j = -1;

    auto consider_leaf = [&](int i, int j)
    {
        CostParts parts;
        compute_cost(i, j, parts);
        stats_.cost_evals++;

        if (have && !pair_key_better(parts.total, i, j, best_cost, best_i, best_j))
            return; // cannot improve the incumbent; no preview needed

        stats_.pair_tests++;

        Player pa = ch_[0].player;
        Player pb = ch_[1].player;
        ArmStepInfo ia, ib;

        bool ok_a = paired_run_arm_step(
            pa, *ch_[0].spec.db, ch_[0].spec.arm,
            i, i + 1, contact_.point, contact_.bend_a, cfg_, ia);
        bool ok_b = paired_run_arm_step(
            pb, *ch_[1].spec.db, ch_[1].spec.arm,
            j, j + 1, contact_.point, contact_.bend_b, cfg_, ib);

        if (ok_a && ok_b && ia.feasible && ib.feasible)
        {
            stats_.feasible_pairs++;
            if (!have || pair_key_better(parts.total, i, j, best_cost, best_i, best_j))
            {
                have = true;
                best_cost = parts.total;
                best_i = i;
                best_j = j;

                out.found = true;
                out.status = Status::Ok;
                out.ia = i;
                out.ib = j;
                out.cost = parts.total;
                out.parts = parts;
                out.next_a = pa;
                out.next_b = pb;
                out.info_a = ia;
                out.info_b = ib;
            }
        }
    };

    // Top level: every LR block pair gets a reliable joint lower bound.
    for (int la = 0; la < n_lr_[0]; ++la)
    {
        for (int lb = 0; lb < n_lr_[1]; ++lb)
        {
            float lbv = node_lb_lr(la, lb);
            stats_.node_visits++;
            if (!std::isfinite(lbv)) continue; // block with no candidates
            if (have && lbv > best_cost + cfg_.prune_margin) continue;
            pq.push(Node{lbv, 0, la, lb});
        }
    }

    while (!pq.empty())
    {
        Node nd = pq.top();
        pq.pop();

        // Best-first order means every remaining node has LB >= nd.lb.
        if (have && nd.lb > best_cost + cfg_.prune_margin)
            break;

        if (nd.level == 0)
        {
            int sa0 = nd.a * (BOUND_LR_SIZE / BOUND_SM_SIZE);
            int sa1 = std::min(n_sm_[0], sa0 + (BOUND_LR_SIZE / BOUND_SM_SIZE));
            int sb0 = nd.b * (BOUND_LR_SIZE / BOUND_SM_SIZE);
            int sb1 = std::min(n_sm_[1], sb0 + (BOUND_LR_SIZE / BOUND_SM_SIZE));

            for (int sa = sa0; sa < sa1; ++sa)
            {
                for (int sb = sb0; sb < sb1; ++sb)
                {
                    float lbv = node_lb_sm(sa, sb);
                    stats_.node_visits++;
                    if (!std::isfinite(lbv)) continue;
                    if (have && lbv > best_cost + cfg_.prune_margin) continue;
                    pq.push(Node{lbv, 1, sa, sb});
                }
            }
        }
        else
        {
            int i0 = nd.a * BOUND_SM_SIZE;
            int i1 = std::min(ch_[0].spec.db->nframes(), i0 + BOUND_SM_SIZE);
            int j0 = nd.b * BOUND_SM_SIZE;
            int j1 = std::min(ch_[1].spec.db->nframes(), j0 + BOUND_SM_SIZE);

            for (int i = i0; i < i1; ++i)
            {
                if (!candidate_[0](i)) continue;
                for (int j = j0; j < j1; ++j)
                {
                    if (!candidate_[1](j)) continue;
                    consider_leaf(i, j);
                }
            }
        }
    }

    out.stats = stats_;
    if (!have)
    {
        out.found = false;
        out.status = Status::NoPair;
        return Status::NoPair;
    }
    out.status = Status::Ok;
    return Status::Ok;
}

Status Controller::search(const slice1d<float>& query_a,
                          const slice1d<float>& query_b,
                          Result& out)
{
    Status st = prepare(query_a, query_b);
    if (st != Status::Ok)
    {
        out = Result();
        out.status = st;
        return st;
    }
    return run_bounded(out);
}

// ---------------------------------------------------------------------------
// Exhaustive-oracle primitive: exact cost + full shared preview for one pair
// ---------------------------------------------------------------------------

bool Controller::evaluate_pair(int ia, int ib,
                                float& cost, CostParts& parts,
                                ArmStepInfo& info_a, ArmStepInfo& info_b,
                                Player& next_a, Player& next_b) const
{
    if (!prepared_) return false;
    if (ia < 0 || ia >= ch_[0].spec.db->nframes() ||
        ib < 0 || ib >= ch_[1].spec.db->nframes())
        return false;

    compute_cost(ia, ib, parts);
    cost = parts.total;

    next_a = ch_[0].player;
    next_b = ch_[1].player;

    bool ok_a = paired_run_arm_step(
        next_a, *ch_[0].spec.db, ch_[0].spec.arm,
        ia, ia + 1, contact_.point, contact_.bend_a, cfg_, info_a);
    bool ok_b = paired_run_arm_step(
        next_b, *ch_[1].spec.db, ch_[1].spec.arm,
        ib, ib + 1, contact_.point, contact_.bend_b, cfg_, info_b);

    return ok_a && ok_b && info_a.feasible && info_b.feasible;
}

// ---------------------------------------------------------------------------
// Atomic commit + output
// ---------------------------------------------------------------------------

Status Controller::commit(Result& result, FrameOutput* out)
{
    if (!activated_)
    {
        result.status = Status::NotActivated;
        return Status::NotActivated;
    }
    if (!result.found)
    {
        result.status = Status::NoPair;
        return Status::NoPair;
    }

    const CharacterSpec& specA = ch_[0].spec;
    const CharacterSpec& specB = ch_[1].spec;
    if (!specA.db || !specB.db)
        return Status::BadLibrary;
    if (result.ia < 0 || result.ia + 1 >= specA.db->nframes() ||
        result.ib < 0 || result.ib + 1 >= specB.db->nframes() ||
        !frame_has_next_tick(*specA.db, result.ia) ||
        !frame_has_next_tick(*specB.db, result.ib))
    {
        result.status = Status::BadLibrary;
        return Status::BadLibrary;
    }

    // Re-run the identical shared pipeline on the live states into locals
    // first; only install once both arms succeed, so the pair switches
    // atomically with no observable one-character-first state.
    Player new_a = ch_[0].player;
    Player new_b = ch_[1].player;
    ArmStepInfo info_a, info_b;

    bool ok_a = paired_run_arm_step(
        new_a, *specA.db, specA.arm,
        result.ia, result.ia + 1,
        contact_.point, contact_.bend_a, cfg_, info_a);
    bool ok_b = paired_run_arm_step(
        new_b, *specB.db, specB.arm,
        result.ib, result.ib + 1,
        contact_.point, contact_.bend_b, cfg_, info_b);

    if (!ok_a || !ok_b || !info_a.feasible || !info_b.feasible)
    {
        // Formal re-run disagrees with the preview (should be impossible for
        // deterministic inputs): keep both current states untouched.
        result.status = Status::CommitFailed;
        result.info_a = info_a;
        result.info_b = info_b;
        return Status::CommitFailed;
    }

    ch_[0].player = new_a;
    ch_[1].player = new_b;

    result.next_a = ch_[0].player;
    result.next_b = ch_[1].player;
    result.info_a = info_a;
    result.info_b = info_b;
    result.status = Status::Ok;

    if (out)
    {
        Status rs = render(*out);
        if (rs != Status::Ok) return rs;
    }
    return Status::Ok;
}

Status Controller::render(FrameOutput& out) const
{
    const Player& pa = ch_[0].player;
    const Player& pb = ch_[1].player;
    const database& dbA = *ch_[0].spec.db;
    const database& dbB = *ch_[1].spec.db;

    out.global_pos_a.resize(pa.nbones);
    out.global_rot_a.resize(pa.nbones);
    forward_kinematics_full(out.global_pos_a, out.global_rot_a,
                            pa.pos, pa.rot, dbA.bone_parents);
    out.wrist_a = out.global_pos_a(ch_[0].spec.arm.wrist);

    out.global_pos_b.resize(pb.nbones);
    out.global_rot_b.resize(pb.nbones);
    forward_kinematics_full(out.global_pos_b, out.global_rot_b,
                            pb.pos, pb.rot, dbB.bone_parents);
    out.wrist_b = out.global_pos_b(ch_[1].spec.arm.wrist);

    out.hand_separation = length(out.wrist_a - out.wrist_b);

    const ::character* skinA = ch_[0].spec.skin;
    if (skinA && skinA->positions.size > 0)
    {
        out.skin_a.resize(skinA->positions.size);
        linear_blend_skinning_positions(
            out.skin_a, skinA->positions,
            skinA->bone_weights, skinA->bone_indices,
            skinA->bone_rest_positions, skinA->bone_rest_rotations,
            out.global_pos_a, out.global_rot_a);
    }
    else
    {
        out.skin_a.resize(0);
    }

    const ::character* skinB = ch_[1].spec.skin;
    if (skinB && skinB->positions.size > 0)
    {
        out.skin_b.resize(skinB->positions.size);
        linear_blend_skinning_positions(
            out.skin_b, skinB->positions,
            skinB->bone_weights, skinB->bone_indices,
            skinB->bone_rest_positions, skinB->bone_rest_rotations,
            out.global_pos_b, out.global_rot_b);
    }
    else
    {
        out.skin_b.resize(0);
    }

    return Status::Ok;
}

} // namespace paired
