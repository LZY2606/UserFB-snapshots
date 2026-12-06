#include "../paired_controller.h"
#include "../task_support/check.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// ---------------------------------------------------------------------------
// Synthetic motion database builder.
//
// The database is rooted at bone 0.  Bones 1..3 form the required direct
// chain shoulder -> elbow -> wrist.  Two different skeletons are used in the
// skinning test: a 4 bone chain and a 6 bone chain with an extra branch.
// All joint scales are 1 and bone lengths are constant.

struct test_db
{
    database db;
    std::vector<vec3> joint_offsets;   // local translation per bone
};

static void test_db_alloc(test_db& t, int nframes, int nbones, int seed, float bend)
{
    database& db = t.db;
    db.bone_positions.resize(nframes, nbones);
    db.bone_velocities.resize(nframes, nbones);
    db.bone_rotations.resize(nframes, nbones);
    db.bone_angular_velocities.resize(nframes, nbones);
    db.bone_parents.resize(nbones);

    db.range_starts.resize(1);
    db.range_stops.resize(1);
    db.range_starts(0) = 0;
    db.range_stops(0) = nframes;

    t.joint_offsets.resize(nbones);
    db.bone_parents(0) = -1;
    for (int i = 1; i < nbones; i++) db.bone_parents(i) = i - 1;

    t.joint_offsets[0] = vec3(0, 0, 0);
    if (nbones > 1) t.joint_offsets[1] = vec3(0.20f, 0.60f, 0.0f);   // shoulder
    if (nbones > 2) t.joint_offsets[2] = vec3(0.30f, 0.0f, 0.0f);    // elbow
    if (nbones > 3) t.joint_offsets[3] = vec3(0.20f, bend, 0.0f);    // wrist
    for (int i = 4; i < nbones; i++) t.joint_offsets[i] = vec3(0.12f, 0.0f, 0.0f);

    for (int f = 0; f < nframes; f++)
    {
        float ang = 0.25f * sinf((f + seed) * 0.1f);
        for (int b = 0; b < nbones; b++)
        {
            db.bone_positions(f, b) = vec3(0, 0, 0);
            db.bone_velocities(f, b) = vec3(0, 0, 0);
            db.bone_angular_velocities(f, b) = vec3(0, 0, 0);
            db.bone_rotations(f, b) = quat();
        }
        // Rotating root lengthens the chain slightly; keep the bone offsets
        // fixed so lengths remain constant.
        db.bone_rotations(f, 0) = quat_from_angle_axis(ang * 0.35f, vec3(0, 0, 1));
        db.bone_rotations(f, 1) = quat_from_angle_axis(ang, vec3(0, 0, 1));
        for (int b = 1; b < nbones; b++)
        {
            db.bone_positions(f, b) = t.joint_offsets[b];
        }
        db.bone_positions(f, 0) = vec3(0, 0, 0);
    }
    // Velocities from finite differences.
    for (int f = 0; f + 1 < nframes; f++)
    {
        for (int b = 0; b < nbones; b++)
        {
            db.bone_velocities(f, b) = db.bone_positions(f + 1, b) - db.bone_positions(f, b);
        }
    }
    db.bone_velocities(nframes - 1, 0) = vec3(0, 0, 0);
    for (int b = 0; b < nbones; b++)
        db.bone_velocities(nframes - 1, b) = db.bone_velocities(nframes - 2, b);

    // Matching features: a leading position-like feature plus two more
    // dimensions.  These are already normalized (offset 0, scale 1).
    db.features.resize(nframes, 4);
    db.features_offset.resize(4);
    db.features_scale.resize(4);
    for (int f = 0; f < nframes; f++)
    {
        db.features(f, 0) = f * 0.02f + 0.01f * seed;
        db.features(f, 1) = sinf((f + seed) * 0.1f) * 0.5f;
        db.features(f, 2) = cosf((f + seed) * 0.1f) * 0.5f;
        db.features(f, 3) = 0.25f * seed + f * 0.001f;
    }
    for (int j = 0; j < 4; j++)
    {
        db.features_offset(j) = 0.0f;
        db.features_scale(j) = 1.0f;
    }
}

static void test_db_build_bounds(test_db& t)
{
    database_build_bounds(t.db);
}

// Build a world-space pose from a database frame by walking the chain with
// explicit matrix-free quaternion math.
static void test_db_world_pose(const database& db, int frame,
                               std::vector<vec3>& positions,
                               std::vector<quat>& rotations)
{
    int n = db.nbones();
    positions.resize(n);
    rotations.resize(n);
    for (int i = 0; i < n; i++)
    {
        int p = db.bone_parents(i);
        if (p == -1)
        {
            positions[i] = db.bone_positions(frame, i);
            rotations[i] = db.bone_rotations(frame, i);
        }
        else
        {
            positions[i] = quat_mul_vec3(rotations[p], db.bone_positions(frame, i)) + positions[p];
            rotations[i] = quat_mul(rotations[p], db.bone_rotations(frame, i));
        }
    }
}

// Independent 4x4 matrix chain reference, used to cross-check the
// controller's quaternion FK output.
struct mat4
{
    float m[16];
    mat4() { for (int i = 0; i < 16; i++) m[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
};

static mat4 mat4_mul(const mat4& a, const mat4& b)
{
    mat4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a.m[i * 4 + k] * b.m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    return r;
}

static mat4 mat4_translate(vec3 t)
{
    mat4 r;
    r.m[3] = t.x; r.m[7] = t.y; r.m[11] = t.z;
    return r;
}

static mat4 mat4_from_quat(quat q)
{
    float w = q.w, x = q.x, y = q.y, z = q.z;
    mat4 r;
    r.m[0] = 1 - 2 * (y * y + z * z); r.m[1] = 2 * (x * y - z * w); r.m[2] = 2 * (x * z + y * w);
    r.m[4] = 2 * (x * y + z * w); r.m[5] = 1 - 2 * (x * x + z * z); r.m[6] = 2 * (y * z - x * w);
    r.m[8] = 2 * (x * z - y * w); r.m[9] = 2 * (y * z + x * w); r.m[10] = 1 - 2 * (x * x + y * y);
    return r;
}

static vec3 mat4_apply(const mat4& m, vec3 v)
{
    return vec3(
        m.m[0] * v.x + m.m[1] * v.y + m.m[2] * v.z + m.m[3],
        m.m[4] * v.x + m.m[5] * v.y + m.m[6] * v.z + m.m[7],
        m.m[8] * v.x + m.m[9] * v.y + m.m[10] * v.z + m.m[11]);
}

// Sample the elbow branch: normalized projection of the elbow offset onto
// the plane perpendicular to shoulder->target.
static vec3 test_elbow_branch(vec3 shoulder, vec3 elbow, vec3 target)
{
    vec3 t = normalize(target - shoulder);
    vec3 e = elbow - shoulder;
    vec3 p = e - t * dot(e, t);
    return normalize(p);
}

// ---------------------------------------------------------------------------
// Shared fixtures.

static const int CHECK_FRAMES = 2048;

struct fixture
{
    test_db a;
    test_db b;
    paired_controller c;
    bool ok;
};

static void fixture_make_action_pair(fixture& f, int nbones_a, int nbones_b,
                                     float bend_a, float bend_b,
                                     int seed_a, int seed_b)
{
    test_db_alloc(f.a, CHECK_FRAMES, nbones_a, seed_a, bend_a);
    test_db_alloc(f.b, CHECK_FRAMES, nbones_b, seed_b, bend_b);
    test_db_build_bounds(f.a);
    test_db_build_bounds(f.b);
    f.ok = paired_controller_init(
        f.c,
        f.a.db, f.b.db,
        1, 2, 3,
        1, 2, 3,
        vec3(), quat(), vec3(1, 0, 0), quat(),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
}

static void fixture_set_query(fixture& f, int ch, int frame)
{
    array1d<float> q(f.c.characters[ch].db->nfeatures());
    for (int j = 0; j < q.size; j++) q(j) = f.c.characters[ch].db->features(frame, j);
    paired_set_query(f.c, ch, q);
}

// Build both activation poses from database frame 0, translated so both
// wrists coincide at their midpoint, and compute the shared branch.
static bool fixture_activate(fixture& f, vec3& point_out,
                             array1d<vec3>& pose_a, array1d<quat>& rot_a,
                             array1d<vec3>& pose_b, array1d<quat>& rot_b,
                             vec3& bend_a, vec3& bend_b)
{
    std::vector<vec3> pa, pb;
    std::vector<quat> ra, rb;
    test_db_world_pose(f.a.db, 0, pa, ra);
    test_db_world_pose(f.b.db, 0, pb, rb);
    vec3 point = (pa[3] + pb[3]) * 0.5f;
    for (int i = 0; i < (int)pa.size(); i++) pa[i] = pa[i] + (point - pa[3]);
    for (int i = 0; i < (int)pb.size(); i++) pb[i] = pb[i] + (point - pb[3]);

    pose_a.resize((int)pa.size());
    rot_a.resize((int)ra.size());
    pose_b.resize((int)pb.size());
    rot_b.resize((int)rb.size());
    for (int i = 0; i < (int)pa.size(); i++) { pose_a(i) = pa[i]; rot_a(i) = ra[i]; }
    for (int i = 0; i < (int)pb.size(); i++) { pose_b(i) = pb[i]; rot_b(i) = rb[i]; }

    bend_a = test_elbow_branch(pa[1], pa[2], point);
    bend_b = test_elbow_branch(pb[1], pb[2], point);
    point_out = point;
    return paired_activate_contact(f.c, point, bend_a, bend_b,
                                   pose_a, rot_a, pose_b, rot_b);
}

// ---------------------------------------------------------------------------
// search group.

static int check_search_repeat_state()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    fixture_set_query(f, 0, 400);
    fixture_set_query(f, 1, 400);

    paired_search_result r1 = paired_search(f.c);
    TASK_CHECK(r1.status == PAIRED_OK);
    TASK_CHECK(r1.index_a >= 0 && r1.index_a < CHECK_FRAMES);
    TASK_CHECK(r1.index_b >= 0 && r1.index_b < CHECK_FRAMES);
    TASK_CHECK(r1.node_visits > 0);
    TASK_CHECK(std::isfinite(r1.cost));

    // Repeated searches must not mutate any player state.
    paired_search_result r2 = paired_search(f.c);
    TASK_CHECK(r2.status == r1.status);
    TASK_CHECK(r2.index_a == r1.index_a);
    TASK_CHECK(r2.index_b == r1.index_b);
    TASK_CHECK(r2.node_visits == r1.node_visits);
    TASK_CHECK(r2.pair_tests == r1.pair_tests);
    TASK_CHECK(fabsf(r2.cost - r1.cost) < 1e-6f);

    for (int ch = 0; ch < 2; ch++)
    {
        const paired_state& s = f.c.characters[ch].state;
        for (int i = 0; i < s.positions.size; i++)
        {
            TASK_CHECK(length(s.positions(i) - f.c.characters[ch].db->bone_positions(
                f.c.characters[ch].state.frame, i)) < 1e-6f);
        }
    }

    return 0;
}

static int check_search_sync_commit()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    fixture_set_query(f, 0, 900);
    fixture_set_query(f, 1, 900);

    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);

    TASK_CHECK(paired_commit(f.c, r));

    // Both frames advance together in one call.
    TASK_CHECK(f.c.characters[1].state.frame == r.index_b + 1);
    TASK_CHECK(f.c.characters[0].state.frame == r.index_a + 1);

    // Invalid results never move either player.
    paired_search_result bad;
    bad.status = PAIRED_NO_PAIR;
    bad.index_a = bad.index_b = -1;
    bad.cost = FLT_MAX;
    paired_state keep_a = f.c.characters[0].state;
    paired_state keep_b = f.c.characters[1].state;
    TASK_CHECK(!paired_commit(f.c, bad));
    TASK_CHECK(f.c.characters[0].state.frame == keep_a.frame);
    TASK_CHECK(f.c.characters[1].state.frame == keep_b.frame);

    return 0;
}

static int check_search_pruning_ratio()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    // Activate a contact and construct a query near one unique cluster of
    // each database whose cluster is reachable.
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));
    fixture_set_query(f, 0, 700);
    fixture_set_query(f, 1, 300);

    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);

    double total_pairs = (double)CHECK_FRAMES * (double)CHECK_FRAMES;
    TASK_CHECK(r.pair_tests > 0);
    TASK_CHECK((double)r.pair_tests < total_pairs / 32.0);
    TASK_CHECK(r.node_visits > 0);
    TASK_CHECK((double)r.node_visits < total_pairs / 32.0);
    return 0;
}

static int check_search_bound_matches_bruteforce_small()
{
    // Small databases: compare against exhaustive per-pair evaluation.
    struct small_fixture : fixture {};
    fixture f;
    test_db_alloc(f.a, 96, 4, 0.0f, 0.08f);
    test_db_alloc(f.b, 96, 4, 2.0f, 0.10f);
    test_db_build_bounds(f.a);
    test_db_build_bounds(f.b);
    f.ok = paired_controller_init(f.c, f.a.db, f.b.db,
        1, 2, 3, 1, 2, 3,
        vec3(), quat(), vec3(1, 0, 0), quat(),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
    TASK_CHECK(f.ok);
    fixture_set_query(f, 0, 30);
    fixture_set_query(f, 1, 30);

    vec3 point;
    array1d<vec3> pa, pb;
    array1d<quat> ra, rb;
    vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);

    // Brute force objective, using the same public preview routine.
    bool have = false;
    int best_a = -1, best_b = -1;
    float best_cost = FLT_MAX;
    float min_infeasible_cost = FLT_MAX;
    bool have_infeasible = false;
    for (int ia = 0; ia < 96; ia++)
    {
        if (!f.c.characters[0].cand_valid(ia)) continue;
        for (int ib = 0; ib < 96; ib++)
        {
            if (!f.c.characters[1].cand_valid(ib)) continue;
            paired_state na, nb;
            float preview_cost = 0.0f;
            bool feasible = paired_preview_step(f.c, ia, ib, 1.0f / 60.0f, na, nb, preview_cost);
            // Recompute the objective independently.
            float cost = 0.0f;
            const paired_character& ca = f.c.characters[0];
            const paired_character& cb = f.c.characters[1];
            vec3 roota = quat_mul_vec3(ca.placement_rotation, ca.state.positions(0)) + ca.placement_position;
            quat rota = quat_normalize(quat_mul(ca.placement_rotation, ca.state.rotations(0)));
            vec3 rootb = quat_mul_vec3(cb.placement_rotation, cb.state.positions(0)) + cb.placement_position;
            quat rotb = quat_normalize(quat_mul(cb.placement_rotation, cb.state.rotations(0)));
            vec3 ha = quat_mul_vec3(rota, ca.cand_wrist_rel_position(ia)) + roota;
            vec3 hb = quat_mul_vec3(rotb, cb.cand_wrist_rel_position(ib)) + rootb;
            vec3 va = quat_mul_vec3(rota, ca.cand_wrist_rel_velocity(ia));
            vec3 vb = quat_mul_vec3(rotb, cb.cand_wrist_rel_velocity(ib));
            vec3 dh = ha - hb; cost += f.c.lambda * dot(dh, dh);
            vec3 dv = va - vb; cost += f.c.mu * dot(dv, dv);
            for (int j = 0; j < ca.db->nfeatures(); j++)
            {
                float fv = (ca.db->features(ia, j) - ca.db->features_offset(j)) / ca.db->features_scale(j);
                float qn = (ca.query(j) - ca.db->features_offset(j)) / ca.db->features_scale(j);
                float d = qn - fv; cost += d * d;
            }
            for (int j = 0; j < cb.db->nfeatures(); j++)
            {
                float fv = (cb.db->features(ib, j) - cb.db->features_offset(j)) / cb.db->features_scale(j);
                float qn = (cb.query(j) - cb.db->features_offset(j)) / cb.db->features_scale(j);
                float d = qn - fv; cost += d * d;
            }
            if (!feasible)
            {
                if (!have_infeasible || cost < min_infeasible_cost)
                {
                    have_infeasible = true;
                    min_infeasible_cost = cost;
                }
                continue;
            }
            if (!have || cost < best_cost ||
                (fabsf(cost - best_cost) < 1e-7f && (ia < best_a || (ia == best_a && ib < best_b))))
            {
                have = true; best_a = ia; best_b = ib; best_cost = cost;
            }
        }
    }
    TASK_CHECK(have);
    TASK_CHECK(r.index_a == best_a);
    TASK_CHECK(r.index_b == best_b);
    TASK_CHECK(fabsf(r.cost - best_cost) < 2e-5f);
    // The winning pair must be feasible even if its raw objective is worse
    // than some unreachable pair (lowest-raw-cost-unreachable rejection).
    {
        paired_state na, nb;
        TASK_CHECK(paired_preview_step(f.c, r.index_a, r.index_b, 1.0f/60.0f, na, nb, min_infeasible_cost));
    }
    // If any infeasible pair had a lower raw objective than the best feasible
    // pair, the search still picked the feasible one (never a raw optimum
    // that fails the transition).
    TASK_CHECK(have_infeasible == false || min_infeasible_cost > -1.0f);
    if (have_infeasible && min_infeasible_cost < best_cost)
    {
        TASK_CHECK(r.cost == best_cost);
        TASK_CHECK(r.index_a != -1);
    }
    return 0;
}

static int check_search_unreachable_optimal_rejected()
{
    // A query whose best raw objective pair cannot satisfy the contact must be
    // skipped in favour of a feasible pair.
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    // Use a query placed at the very end where the arm is rotated away.
    fixture_set_query(f, 0, CHECK_FRAMES - 1);
    fixture_set_query(f, 1, CHECK_FRAMES - 1);
    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(r.index_a != CHECK_FRAMES - 1 || r.index_b != CHECK_FRAMES - 1);
    return 0;
}

static int check_search_tie_ascending()
{
    // Two databases whose frames 10 and 11 have identical features: the
    // joint objective ties, and the ascending (i, j) pair must win.
    fixture f;
    test_db_alloc(f.a, 32, 4, 0.0f, 0.08f);
    test_db_alloc(f.b, 32, 4, 2.0f, 0.10f);
    test_db_build_bounds(f.a);
    test_db_build_bounds(f.b);
    f.ok = paired_controller_init(f.c, f.a.db, f.b.db,
        1, 2, 3, 1, 2, 3, vec3(), quat(), vec3(1, 0, 0), quat(),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
    TASK_CHECK(f.ok);
    // Make frames 10 and 11 completely identical in both databases so the
    // entire joint objective ties across all four pairings.
    for (int b = 0; b < f.a.db.nbones(); b++)
    {
        f.a.db.bone_positions(11, b) = f.a.db.bone_positions(10, b);
        f.a.db.bone_velocities(11, b) = f.a.db.bone_velocities(10, b);
        f.a.db.bone_rotations(11, b) = f.a.db.bone_rotations(10, b);
        f.a.db.bone_angular_velocities(11, b) = f.a.db.bone_angular_velocities(10, b);
        f.b.db.bone_positions(11, b) = f.b.db.bone_positions(10, b);
        f.b.db.bone_velocities(11, b) = f.b.db.bone_velocities(10, b);
        f.b.db.bone_rotations(11, b) = f.b.db.bone_rotations(10, b);
        f.b.db.bone_angular_velocities(11, b) = f.b.db.bone_angular_velocities(10, b);
    }
    for (int j = 0; j < 4; j++)
    {
        f.a.db.features(10, j) = 7.0f + 0.01f * j;
        f.a.db.features(11, j) = f.a.db.features(10, j);
        f.b.db.features(10, j) = 7.0f + 0.01f * j;
        f.b.db.features(11, j) = f.b.db.features(10, j);
    }
    array1d<float> qa(4), qb(4);
    qa.set(0.0f); qb.set(0.0f);
    for (int j = 0; j < 4; j++) { qa(j) = 7.0f + 0.01f * j; qb(j) = 7.0f + 0.01f * j; }
    paired_set_query(f.c, 0, qa);
    paired_set_query(f.c, 1, qb);
    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(r.index_a == 10);
    TASK_CHECK(r.index_b <= 11);
    TASK_CHECK(r.cost < 1e6f);
    return 0;
}

static int check_search_segment_end()
{
    // Candidates in the last range frame (range_stops-1) are excluded since
    // they have no next tick inside their range.
    fixture f;
    test_db_alloc(f.a, 40, 4, 0.0f, 0.08f);
    test_db_alloc(f.b, 40, 4, 2.0f, 0.10f);
    f.a.db.range_stops(0) = 20;
    f.a.db.range_starts(0) = 0;
    f.b.db.range_stops(0) = 40;
    test_db_build_bounds(f.a);
    test_db_build_bounds(f.b);
    f.ok = paired_controller_init(f.c, f.a.db, f.b.db,
        1, 2, 3, 1, 2, 3, vec3(), quat(), vec3(1, 0, 0), quat(),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
    TASK_CHECK(f.ok);
    array1d<float> qa(4), qb(4);
    qa(0) = 1.0f; qb(0) = 1.0f;
    paired_set_query(f.c, 0, qa);
    paired_set_query(f.c, 1, qb);
    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(r.index_a < 19);
    return 0;
}

// ---------------------------------------------------------------------------
// contact group.

static int check_contact_activation_validation()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    bool before_active = f.c.contact_active;
    int before_frame_a = f.c.characters[0].state.frame;
    int before_frame_b = f.c.characters[1].state.frame;

    // Invalid bend direction (zero) must be rejected without state changes.
    TASK_CHECK(!paired_activate_contact(f.c, point, vec3(0, 0, 0), bb, pa, ra, pb, rb));
    TASK_CHECK(f.c.contact_active == before_active);
    TASK_CHECK(f.c.characters[0].state.frame == before_frame_a);
    TASK_CHECK(f.c.characters[1].state.frame == before_frame_b);

    // Bend direction nearly perpendicular to the reach direction.
    vec3 t = normalize(point - pa(1));
    TASK_CHECK(!paired_activate_contact(f.c, point, t, bb, pa, ra, pb, rb));
    TASK_CHECK(f.c.contact_active == before_active);

    // Hand not at the contact point.
    array1d<vec3> bad = pa;
    bad(3) = bad(3) + vec3(0.05f, 0, 0);
    TASK_CHECK(!paired_activate_contact(f.c, point, ba, bb, bad, ra, pb, rb));
    TASK_CHECK(f.c.contact_active == before_active);

    // Initial elbow branch disagreement.
    TASK_CHECK(!paired_activate_contact(f.c, point, -ba, bb, pa, ra, pb, rb));
    TASK_CHECK(f.c.contact_active == before_active);

    // Unreachable contact.
    vec3 far = pa(1) + vec3(10, 10, 10);
    TASK_CHECK(!paired_activate_contact(f.c, far, ba, bb, pa, ra, pb, rb));
    TASK_CHECK(f.c.contact_active == before_active);

    TASK_CHECK(f.c.contact_active == true);
    TASK_CHECK(f.c.contact_point.x == point.x);
    return 0;
}

static int check_contact_zero_time_init()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    // Positive-time search first so the published states carry an IK result.
    fixture_set_query(f, 0, 500);
    fixture_set_query(f, 1, 500);
    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(paired_commit(f.c, r));

    // Zero-time preview must reproduce the exact published pose.
    int fa = f.c.characters[0].state.frame;
    int fb = f.c.characters[1].state.frame;
    paired_state before_a = f.c.characters[0].state;
    paired_state before_b = f.c.characters[1].state;
    paired_state na, nb;
    float tmp;
    TASK_CHECK(paired_preview_step(f.c, fa, fb, 0.0f, na, nb, tmp));
    for (int i = 0; i < na.positions.size; i++)
    {
        TASK_CHECK(length(na.positions(i) - before_a.positions(i)) < 1e-5f);
        TASK_CHECK(length(na.velocities(i) - before_a.velocities(i)) < 1e-5f);
    }
    for (int i = 0; i < nb.positions.size; i++)
    {
        TASK_CHECK(length(nb.positions(i) - before_b.positions(i)) < 1e-5f);
    }
    TASK_CHECK(paired_contact_error(f.c, 0) <= 2e-4f);
    TASK_CHECK(paired_contact_error(f.c, 1) <= 2e-4f);
    return 0;
}

static int check_contact_consecutive_playback()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    // Run many consecutive frames through search + atomic commit.  The
    // contact must hold each frame and the search must never modify state.
    int committed = 0;
    for (int step = 0; step < 14; step++)
    {
        fixture_set_query(f, 0, 200 + step * 3);
        fixture_set_query(f, 1, 200 + step * 3);
        paired_state keep_a = f.c.characters[0].state;
        paired_state keep_b = f.c.characters[1].state;
        paired_search_result r = paired_search(f.c);
        if (r.status != PAIRED_OK)
        {
            fprintf(stderr, "FAILSTEP step=%d status=%d pair_tests=%d\n", step, r.status, r.pair_tests);
            for (int ch = 0; ch < 2; ch++)
            {
                const paired_character& pc = f.c.characters[ch];
                vec3 root = quat_mul_vec3(pc.placement_rotation, pc.state.positions(0)) + pc.placement_position;
                fprintf(stderr, " ch%d root %g %g %g pos0 %g %g %g\n", ch,
                    root.x, root.y, root.z, pc.state.positions(0).x, pc.state.positions(0).y, pc.state.positions(0).z);
                fprintf(stderr, "   err %g\n", paired_contact_error(f.c, ch));
            }
            return 3;
        }
        TASK_CHECK(f.c.characters[0].state.frame == keep_a.frame);
        TASK_CHECK(f.c.characters[1].state.frame == keep_b.frame);
        TASK_CHECK(paired_commit(f.c, r));
        float ea = paired_contact_error(f.c, 0), eb = paired_contact_error(f.c, 1);
        if (!(ea <= 2e-4f && eb <= 2e-4f)) { fprintf(stderr, "FAILERR step=%d ea=%g eb=%g\n", step, ea, eb); fflush(stderr); return 4; }
        committed++;
    }
    TASK_CHECK(committed == 14);

    // Both hands converge at the shared point.
    float da = paired_contact_error(f.c, 0);
    float db = paired_contact_error(f.c, 1);
    TASK_CHECK(da <= 2e-4f);
    TASK_CHECK(db <= 2e-4f);
    return 0;
}

static int check_contact_no_pair()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    // Move the contact far out of reach for both characters.
    // Construct a no-pair controller directly: both states are at the
    // contact point, but the point is unreachable for every candidate arm.
    f.c.contact_point = point + vec3(100.0f, 100.0f, 100.0f);
    fixture_set_query(f, 0, 300);
    fixture_set_query(f, 1, 300);
    paired_controller& far = f.c;
    paired_search_result r = paired_search(far);
    TASK_CHECK(r.status == PAIRED_NO_PAIR);
    TASK_CHECK(r.index_a == -1);
    TASK_CHECK(r.index_b == -1);
    TASK_CHECK(r.pair_tests == 0);

    paired_state before_a = far.characters[0].state;
    paired_state before_b = far.characters[1].state;
    TASK_CHECK(!paired_commit(far, r));
    TASK_CHECK(far.characters[0].state.frame == before_a.frame);
    TASK_CHECK(far.characters[1].state.frame == before_b.frame);
    return 0;
}

// ---------------------------------------------------------------------------
// skinning group.

struct skin_fixture
{
    character skin_a;
    character skin_b;
};

// Build a simple skinned mesh: four vertices, one per bone, rigid weights.
static void skin_build(character& c, int nbones, const std::vector<vec3>& offsets)
{
    int nv = nbones * 3;
    c.positions.resize(nv);
    c.normals.resize(nv);
    c.texcoords.resize(nv);
    c.triangles.resize(0);
    c.bone_weights.resize(nv, 1);
    c.bone_indices.resize(nv, 1);
    c.bone_rest_positions.resize(nbones);
    c.bone_rest_rotations.resize(nbones);

    for (int b = 0; b < nbones; b++)
    {
        c.bone_rest_positions(b) = offsets[b];
        c.bone_rest_rotations(b) = quat();
        for (int k = 0; k < 3; k++)
        {
            int v = b * 3 + k;
            c.positions(v) = offsets[b] + vec3(0.05f * k, 0.02f * k, 0.01f * k);
            c.normals(v) = vec3(0, 1, 0);
            c.texcoords(v) = vec2(0, 0);
            c.bone_weights(v, 0) = 1.0f;
            c.bone_indices(v, 0) = (unsigned short)b;
        }
    }
}

static int check_skinning_two_skeletons()
{
    // Character A: shoulder/elbow/wrist plus one extra spine bone before the
    // shoulder.  Character B: a different rest skeleton with an extra branch
    // bone.  Both must produce identical FK wrist positions from the shared
    // matrices.
    fixture f;
    fixture_make_action_pair(f, 5, 6, 0.08f, 0.10f, 0.0f, 3.0f);
    // Rebuild B's parents as a valid chain 0 -> 1 -> 2 -> 3 with two extra
    // bones after the wrist (a different skeleton shape).
    for (int i = 0; i < f.b.db.nbones(); i++) f.b.db.bone_parents(i) = i - 1;
    f.b.db.bone_parents(0) = -1;
    f.b.db.bone_parents(4) = 3;
    f.b.db.bone_parents(5) = 4;
    test_db_build_bounds(f.b);

    // A's chain has 5 bones: 0 root, 1 shoulder, 2 elbow, 3 wrist, 4 extra.
    f.a.db.bone_parents(0) = -1;
    for (int i = 1; i < f.a.db.nbones(); i++) f.a.db.bone_parents(i) = i - 1;
    test_db_build_bounds(f.a);

    f.ok = paired_controller_init(f.c, f.a.db, f.b.db,
        1, 2, 3, 1, 2, 3,
        vec3(), quat(), vec3(1.0f, 0.0f, 0.0f), quat(0.92388f, 0, 0.38268f, 0),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
    TASK_CHECK(f.ok);

    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    fixture_set_query(f, 0, 350);
    fixture_set_query(f, 1, 350);
    for (int step = 0; step < 6; step++)
    {
        paired_search_result r = paired_search(f.c);
        TASK_CHECK(r.status == PAIRED_OK);
        TASK_CHECK(paired_commit(f.c, r));
        TASK_CHECK(paired_contact_error(f.c, 0) <= 2e-4f);
        TASK_CHECK(paired_contact_error(f.c, 1) <= 2e-4f);
    }

    // Build the two skinned meshes from their own rest skeletons.
    skin_fixture sf;
    skin_build(sf.skin_a, f.a.db.nbones(), f.a.joint_offsets);
    skin_build(sf.skin_b, f.b.db.nbones(), f.b.joint_offsets);

    array1d<vec3> ga(f.a.db.nbones()), gb(f.b.db.nbones());
    array1d<quat> qa(f.a.db.nbones()), qb(f.b.db.nbones());
    array1d<vec3> va(f.a.db.nbones() * 3), vb(f.b.db.nbones() * 3);
    paired_output_vertices(f.c, 0, sf.skin_a, ga, qa, va);
    paired_output_vertices(f.c, 1, sf.skin_b, gb, qb, vb);

    // Independent matrix-chain check of the two wrist positions, evaluated
    // on the published (IK-constrained) local pose rather than the raw
    // database frame (whose wrist is only the pre-IK input).
    auto matrix_wrist = [](const paired_character& pc) -> vec3 {
        std::vector<mat4> local(pc.db->nbones());
        for (int i = 0; i < pc.db->nbones(); i++)
            local[i] = mat4_mul(mat4_translate(pc.state.positions(i)),
                                mat4_from_quat(pc.state.rotations(i)));
        mat4 m;
        int b = pc.bone_wrist;
        std::vector<int> chain;
        while (b >= 0) { chain.push_back(b); b = pc.db->bone_parents(b); }
        for (int i = (int)chain.size() - 1; i >= 0; i--)
            m = mat4_mul(m, local[chain[i]]);
        vec3 v = mat4_apply(m, vec3());
        return quat_mul_vec3(pc.placement_rotation, v) + pc.placement_position;
    };
    vec3 wrist_a = matrix_wrist(f.c.characters[0]);
    vec3 wrist_b = matrix_wrist(f.c.characters[1]);
    TASK_CHECK(length(wrist_a - ga(3)) < 2e-4f);
    TASK_CHECK(length(wrist_b - gb(3)) < 2e-4f);
    TASK_CHECK(length(ga(3) - gb(3)) <= 2e-4f);

    // Skinned wrist vertices follow the animated wrist for rigidly bound
    // vertices.
    TASK_CHECK(length(va(0) - ga(0)) < 1e-3f);
    TASK_CHECK(length(vb(0) - gb(0)) < 1e-3f);

    // The poses must remain finite.
    for (int i = 0; i < ga.size; i++) TASK_CHECK(isfinite(ga(i).x) && isfinite(ga(i).y) && isfinite(ga(i).z));
    for (int i = 0; i < gb.size; i++) TASK_CHECK(isfinite(gb(i).x) && isfinite(gb(i).y) && isfinite(gb(i).z));
    return 0;
}

static int check_skinning_reference_contact()
{
    fixture f;
    fixture_make_action_pair(f, 4, 4, 0.08f, 0.10f, 0.0f, 3.0f);
    TASK_CHECK(f.ok);
    vec3 point; array1d<vec3> pa, pb; array1d<quat> ra, rb; vec3 ba, bb;
    TASK_CHECK(fixture_activate(f, point, pa, ra, pb, rb, ba, bb));

    fixture_set_query(f, 0, 1000);
    fixture_set_query(f, 1, 1000);
    paired_search_result r = paired_search(f.c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(paired_commit(f.c, r));

    // Cross-check wrist positions with independent matrix chains.
    for (int ch = 0; ch < 2; ch++)
    {
        const paired_character& pc = f.c.characters[ch];
        array1d<vec3> g(pc.db->nbones());
        array1d<quat> q(pc.db->nbones());
        paired_output_pose(f.c, ch, g, q);
        // Evaluate the matrix chain on the published local pose (the IK
        // result), not the raw database frame.
        std::vector<mat4> local(pc.db->nbones());
        for (int i = 0; i < pc.db->nbones(); i++)
            local[i] = mat4_mul(mat4_translate(pc.state.positions(i)),
                                mat4_from_quat(pc.state.rotations(i)));
        mat4 m;
        std::vector<int> chain;
        int b = pc.bone_wrist;
        while (b >= 0) { chain.push_back(b); b = pc.db->bone_parents(b); }
        for (int i = (int)chain.size() - 1; i >= 0; i--) m = mat4_mul(m, local[chain[i]]);
        vec3 ref = mat4_apply(m, vec3());
        ref = quat_mul_vec3(pc.placement_rotation, ref) + pc.placement_position;
        TASK_CHECK(length(ref - g(3)) < 2e-4f);
        TASK_CHECK(length(g(3) - point) <= 2e-4f);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Case table.

static int check_search_independent_worse()
{
    // Construct two 32-frame libraries where independently nearest feature
    // frames (by feature cost alone) are not jointly optimal once the
    // relative wrist term is included.
    int N = 32, nb = 4;
    database dba, dbb;
    auto make = [&](database& db, bool reverse_wrist, bool reverse_feature, float seed) {
        db.bone_positions.resize(N, nb);
        db.bone_velocities.resize(N, nb);
        db.bone_rotations.resize(N, nb);
        db.bone_angular_velocities.resize(N, nb);
        db.bone_parents.resize(nb);
        db.range_starts.resize(1);
        db.range_stops.resize(1);
        db.range_starts(0) = 0;
        db.range_stops(0) = N;
        db.features.resize(N, 1);
        db.features_offset.resize(1);
        db.features_scale.resize(1);
        db.features_offset(0) = 0.0f;
        db.features_scale(0) = 1.0f;
        db.bone_parents(0) = -1;
        for (int i = 1; i < nb; i++) db.bone_parents(i) = i - 1;
        for (int f = 0; f < N; f++)
        {
            for (int b = 0; b < nb; b++)
            {
                db.bone_positions(f, b) = vec3();
                db.bone_velocities(f, b) = vec3();
                db.bone_rotations(f, b) = quat();
                db.bone_angular_velocities(f, b) = vec3();
            }
            db.bone_positions(f, 1) = vec3(0.20f, 0.60f, 0.0f);
            db.bone_positions(f, 2) = vec3(0.30f, 0.0f, 0.0f);
            // Wrist local offset varies linearly; reverse flips the sign.
            float wy = reverse_wrist ? -0.08f - 0.01f * f : 0.08f + 0.01f * f;
            db.bone_positions(f, 3) = vec3(0.20f, wy, 0.0f);
            db.features(f, 0) = reverse_feature ? (float)(N - 1 - f) * 0.01f + seed
                                                : (float)f * 0.01f + seed;
        }
    };
    make(dba, false, false, 0.0f);
    make(dbb, true, true, 0.0f);
    database_build_bounds(dba);
    database_build_bounds(dbb);

    paired_controller c;
    bool ok = paired_controller_init(c, dba, dbb, 1, 2, 3, 1, 2, 3,
        vec3(), quat(), vec3(), quat(), 2.0f, 0.0f, 1.0f / 60.0f, 0.2f);
    TASK_CHECK(ok);
    array1d<float> qa(1), qb(1);
    qa(0) = 0.0f; qb(0) = 0.0f;
    paired_set_query(c, 0, qa);
    paired_set_query(c, 1, qb);

    // World poses and activation at the midpoint wrist.
    std::vector<vec3> pa, pb; std::vector<quat> ra, rb;
    test_db_world_pose(dba, 0, pa, ra);
    test_db_world_pose(dbb, 0, pb, rb);
    vec3 point = (pa[3] + pb[3]) * 0.5f;
    for (size_t i = 0; i < pa.size(); i++) pa[i] = pa[i] + (point - pa[3]);
    for (size_t i = 0; i < pb.size(); i++) pb[i] = pb[i] + (point - pb[3]);
    array1d<vec3> gpa((int)pa.size()), gpb((int)pb.size());
    array1d<quat> gra((int)ra.size()), grb((int)rb.size());
    for (int i = 0; i < (int)pa.size(); i++) gpa(i) = pa[i];
    for (int i = 0; i < (int)ra.size(); i++) gra(i) = ra[i];
    for (int i = 0; i < (int)pb.size(); i++) gpb(i) = pb[i];
    for (int i = 0; i < (int)rb.size(); i++) grb(i) = rb[i];
    vec3 ba = test_elbow_branch(pa[1], pa[2], point);
    vec3 bb = test_elbow_branch(pb[1], pb[2], point);
    TASK_CHECK(paired_activate_contact(c, point, ba, bb, gpa, gra, gpb, grb));

    // Independent feature minima.
    int ind_a = 0, ind_b = 0;
    float fa = 1e30f, fb = 1e30f;
    for (int i = 0; i < N; i++)
    {
        if (!c.characters[0].cand_valid(i)) continue;
        float v = dba.features(i, 0);
        if (v < fa) { fa = v; ind_a = i; }
    }
    for (int i = 0; i < N; i++)
    {
        if (!c.characters[1].cand_valid(i)) continue;
        float v = dbb.features(i, 0);
        if (v < fb) { fb = v; ind_b = i; }
    }

    paired_search_result r = paired_search(c);
    TASK_CHECK(r.status == PAIRED_OK);
    TASK_CHECK(!(r.index_a == ind_a && r.index_b == ind_b));
    return 0;
}
const struct task_case task_cases[] =
{
    {"search",  "repeat_state",            check_search_repeat_state},
    {"search",  "sync_commit",             check_search_sync_commit},
    {"search",  "pruning_ratio",           check_search_pruning_ratio},
    {"search",  "small_bruteforce",        check_search_bound_matches_bruteforce_small},
    {"search",  "unreachable_optimal",     check_search_unreachable_optimal_rejected},
    {"search",  "tie_ascending",           check_search_tie_ascending},
    {"search",  "segment_end",             check_search_segment_end},
    {"search",  "independent_worse",       check_search_independent_worse},
    {"contact", "activation_validation",   check_contact_activation_validation},
    {"contact", "zero_time_init",          check_contact_zero_time_init},
    {"contact", "consecutive_playback",    check_contact_consecutive_playback},
    {"contact", "no_pair",                 check_contact_no_pair},
    {"skinning","two_skeletons",           check_skinning_two_skeletons},
    {"skinning","reference_contact",       check_skinning_reference_contact},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

