// checks/paired.cpp — paired motion-matching verification suite.
//
// Registers the "search", "contact" and "skinning" groups with task_support
// driver (task_support/driver.c).  This file deliberately defines no main().
//
// Every numeric reference for hand/vertex positions below is computed with an
// independent 4x4 matrix chain (not the library's forward_kinematics).

#include "task_support/check.h"
#include "paired_controller.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace paired;

// ---------------------------------------------------------------------------
// Independent 4x4 matrix chain reference
// ---------------------------------------------------------------------------

struct M4
{
    float a[16];
};

static M4 m4_from_xform(quat q, vec3 p)
{
    vec3 c0 = quat_mul_vec3(q, vec3(1.0f, 0.0f, 0.0f));
    vec3 c1 = quat_mul_vec3(q, vec3(0.0f, 1.0f, 0.0f));
    vec3 c2 = quat_mul_vec3(q, vec3(0.0f, 0.0f, 1.0f));
    M4 m;
    m.a[0] = c0.x; m.a[1] = c1.x; m.a[2] = c2.x; m.a[3]  = p.x;
    m.a[4] = c0.y; m.a[5] = c1.y; m.a[6] = c2.y; m.a[7]  = p.y;
    m.a[8] = c0.z; m.a[9] = c1.z; m.a[10] = c2.z; m.a[11] = p.z;
    m.a[12] = 0.0f; m.a[13] = 0.0f; m.a[14] = 0.0f; m.a[15] = 1.0f;
    return m;
}

static vec3 m4_transform(const M4& m, vec3 v)
{
    return vec3(
        m.a[0] * v.x + m.a[1] * v.y + m.a[2] * v.z + m.a[3],
        m.a[4] * v.x + m.a[5] * v.y + m.a[6] * v.z + m.a[7],
        m.a[8] * v.x + m.a[9] * v.y + m.a[10] * v.z + m.a[11]);
}

static M4 m4_mul(const M4& A, const M4& B)
{
    M4 C;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += A.a[r * 4 + k] * B.a[k * 4 + c];
            C.a[r * 4 + c] = s;
        }
    return C;
}

// Inverse of an affine transform with an orthonormal (unit-quat) rotation.
static M4 m4_inverse_affine(const M4& m)
{
    M4 Rt;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) Rt.a[r * 4 + c] = m.a[c * 4 + r];
    Rt.a[3] = Rt.a[7] = Rt.a[11] = 0.0f;
    Rt.a[12] = Rt.a[13] = Rt.a[14] = 0.0f;
    Rt.a[15] = 1.0f;
    vec3 p(m.a[3], m.a[7], m.a[11]);
    vec3 rp = m4_transform(Rt, p);
    Rt.a[3] = -rp.x; Rt.a[7] = -rp.y; Rt.a[11] = -rp.z;
    return Rt;
}

static std::vector<M4> reference_chain(const array1d<vec3>& pos,
                                       const array1d<quat>& rot,
                                       const array1d<int>& parents)
{
    int n = pos.size;
    std::vector<M4> g(n);
    for (int i = 0; i < n; ++i)
    {
        M4 local = m4_from_xform(rot(i), pos(i));
        if (parents(i) < 0) g[i] = local;
        else g[i] = m4_mul(g[parents(i)], local);
    }
    return g;
}

// ---------------------------------------------------------------------------
// Shared handshake fixtures (two deliberately different skeletons)
// ---------------------------------------------------------------------------

static const vec3 kContact  = vec3(0.0f, 1.0f, 0.0f);
static const vec3 kBendA    = vec3(0.0f, 0.0f, 1.0f);   // world bend for A
static const vec3 kBendB    = vec3(0.0f, 0.0f, -1.0f);  // mirrored for B
static const vec3 kRootA    = vec3(-0.55f, 0.0f, 0.0f);
static const vec3 kRootB    = vec3(0.55f, 0.0f, 0.0f);
static const quat kRootBRot = quat_from_angle_axis(PIf, vec3(0.0f, 1.0f, 0.0f));
static const vec3 kGoodCanonical = vec3(0.55f, 1.0f, 0.0f); // maps to kContact

struct Topo
{
    int nbones;
    ArmChain arm;
    float l1, l2;
};

static Topo topo_a() { return Topo{5, ArmChain{2, 3, 4}, 0.34f, 0.30f}; }
static Topo topo_b() { return Topo{7, ArmChain{3, 4, 5}, 0.42f, 0.36f}; }

static Contact handshake_contact()
{
    Contact c;
    c.point = kContact;
    c.bend_a = kBendA;
    c.bend_b = kBendB;
    c.active = true;
    return c;
}

// Fill a database with one of the two skeleton topologies and constant bone
// offsets/parents.  All rotation/velocity rows start identity/zero.
static void init_handshake_db(database& db, int nframes, const Topo& t)
{
    db.bone_positions.resize(nframes, t.nbones);
    db.bone_rotations.resize(nframes, t.nbones);
    db.bone_velocities.resize(nframes, t.nbones);
    db.bone_angular_velocities.resize(nframes, t.nbones);
    db.bone_positions.set(vec3());
    db.bone_rotations.set(quat());
    db.bone_velocities.set(vec3());
    db.bone_angular_velocities.set(vec3());

    db.bone_parents.resize(t.nbones);
    for (int b = 0; b < t.nbones; ++b) db.bone_parents(b) = -1;

    if (t.nbones == 5)
    {
        db.bone_parents(1) = 0;
        db.bone_parents(2) = 1;
        db.bone_parents(3) = 2;
        db.bone_parents(4) = 3;
        for (int f = 0; f < nframes; ++f)
        {
            db.bone_positions(f, 1) = vec3(0.0f, 1.00f, 0.0f);
            db.bone_positions(f, 2) = vec3(0.0f, 0.20f, 0.0f);
            db.bone_positions(f, 3) = vec3(0.0f, -t.l1, 0.0f);
            db.bone_positions(f, 4) = vec3(0.0f, -t.l2, 0.0f);
        }
    }
    else
    {
        db.bone_parents(1) = 0;
        db.bone_parents(2) = 1;
        db.bone_parents(3) = 2;
        db.bone_parents(4) = 3;
        db.bone_parents(5) = 4;
        db.bone_parents(6) = 2;
        for (int f = 0; f < nframes; ++f)
        {
            db.bone_positions(f, 1) = vec3(0.0f, 0.90f, 0.0f);
            db.bone_positions(f, 2) = vec3(0.0f, 0.15f, 0.0f);
            db.bone_positions(f, 3) = vec3(0.0f, 0.15f, 0.0f);
            db.bone_positions(f, 4) = vec3(0.0f, -t.l1, 0.0f);
            db.bone_positions(f, 5) = vec3(0.0f, -t.l2, 0.0f);
            db.bone_positions(f, 6) = vec3(0.0f, 0.12f, 0.0f);
        }
    }
}

enum PoseKind { POSE_GOOD, POSE_FLIP, POSE_WRONG, POSE_CUSTOM };

// Author one database frame by solving the shared two-bone IK once in
// canonical database space and writing the resulting local rotations back.
static bool author_frame(database& db, int f, const Topo& t, PoseKind kind,
                         const Config& cfg, vec3 custom_target = kGoodCanonical,
                         vec3 custom_bend = kBendA)
{
    vec3 target = kGoodCanonical;
    vec3 bend = kBendA;
    if (kind == POSE_FLIP) { bend = vec3(0.0f, 0.0f, -1.0f); }
    if (kind == POSE_WRONG) { target = vec3(0.20f, 0.60f, 0.0f); }
    if (kind == POSE_CUSTOM) { target = custom_target; bend = custom_bend; }

    Player p;
    p.nbones = t.nbones;
    p.pos = db.bone_positions(f);
    p.rot = db.bone_rotations(f);
    p.vel = db.bone_velocities(f);
    p.angvel = db.bone_angular_velocities(f);
    p.off_pos.resize(t.nbones);    p.off_pos.zero();
    p.off_vel.resize(t.nbones);    p.off_vel.zero();
    p.off_angvel.resize(t.nbones); p.off_angvel.zero();
    p.off_rot.resize(t.nbones);    p.off_rot.set(quat());

    ArmStepInfo info;
    bool ok = paired_lock_wrist(p, db, t.arm, target, bend, cfg, info);
    for (int b = 0; b < t.nbones; ++b) db.bone_rotations(f, b) = p.rot(b);
    if (!ok)
    {
        static int s_diag = 0;
        if (s_diag < 10)
        {
            std::printf("  [author] db@%p f=%d kind=%d fail %s err=%.2e branch=%.2e ratio=%.3f d=%.4f\n",
                        (void*)&db, f, (int)kind, status_name(info.reject),
                        info.contact_error, info.branch_dist, info.bend_ratio, info.shoulder_distance);
            ++s_diag;
        }
    }
    return ok;
}

static void set_features_raw(database& db, int nf, int D,
                             const std::vector<std::array<float, 4>>& raw,
                             float offset, float scale)
{
    db.features.resize(nf, D);
    db.features_offset.resize(D);
    db.features_scale.resize(D);
    for (int k = 0; k < D; ++k)
    {
        db.features_offset(k) = offset;
        db.features_scale(k) = scale;
    }
    for (int f = 0; f < nf; ++f)
        for (int k = 0; k < D; ++k)
            db.features(f, k) = (raw[f][k] - offset) / scale;
    database_build_bounds(db);
}

static void set_ranges(database& db, const std::vector<std::pair<int, int>>& ranges)
{
    db.range_starts.resize((int)ranges.size());
    db.range_stops.resize((int)ranges.size());
    for (size_t r = 0; r < ranges.size(); ++r)
    {
        db.range_starts((int)r) = ranges[r].first;
        db.range_stops((int)r) = ranges[r].second;
    }
}

static bool frame_eligible(const database& db, int f)
{
    for (int r = 0; r < db.nranges(); ++r)
        if (f >= db.range_starts(r) && f + 1 < db.range_stops(r))
            return true;
    return false;
}

static void configure_rig(Controller& ctl, const Config& cfg, const Contact& ct,
                          database* dA, database* dB, const Topo& tA, const Topo& tB,
                          int initA, int initB,
                          const character* skinA = nullptr,
                          const character* skinB = nullptr)
{
    ctl.set_config(cfg);
    ctl.set_contact(ct);

    CharacterSpec sa;
    sa.db = dA; sa.arm = tA.arm;
    sa.root_position = kRootA; sa.root_rotation = quat(); sa.skin = skinA;
    CharacterSpec sb;
    sb.db = dB; sb.arm = tB.arm;
    sb.root_position = kRootB; sb.root_rotation = kRootBRot; sb.skin = skinB;

    ctl.set_character(0, sa);
    ctl.set_character(1, sb);
    ctl.set_player(0, ctl.make_player_from_frame(0, initA));
    ctl.set_player(1, ctl.make_player_from_frame(1, initB));
}

static bool same_pose(const Player& a, const Player& b)
{
    if (a.nbones != b.nbones) return false;
    if (a.pos.size != b.pos.size || a.rot.size != b.rot.size ||
        a.vel.size != b.vel.size || a.angvel.size != b.angvel.size) return false;
    for (int i = 0; i < a.nbones; ++i)
    {
        if (a.pos(i).x != b.pos(i).x || a.pos(i).y != b.pos(i).y || a.pos(i).z != b.pos(i).z)
            return false;
        if (a.rot(i).w != b.rot(i).w || a.rot(i).x != b.rot(i).x ||
            a.rot(i).y != b.rot(i).y || a.rot(i).z != b.rot(i).z)
            return false;
    }
    return true;
}

// Exhaustive oracle over every eligible pair using the SAME shared preview
// pipeline (the implementation mandates one reachability/branch/degeneracy
// path for search and commit).  Returns the lexicographically tie-broken
// best feasible pair.
struct OracleBest
{
    bool found = false;
    int i = -1, j = -1;
    float cost = FLT_MAX;
    int feasible = 0;
};

static OracleBest exhaustive_oracle(Controller& ctl, const database& dA, const database& dB)
{
    OracleBest ob;
    int nfA = dA.nframes(), nfB = dB.nframes();
    for (int i = 0; i < nfA; ++i)
    {
        if (!frame_eligible(dA, i)) continue;
        for (int j = 0; j < nfB; ++j)
        {
            if (!frame_eligible(dB, j)) continue;
            float cost;
            CostParts parts;
            ArmStepInfo ia, ib;
            Player na, nb;
            bool feasible = ctl.evaluate_pair(i, j, cost, parts, ia, ib, na, nb);
            if (feasible)
            {
                ++ob.feasible;
                if (!ob.found || cost < ob.cost ||
                    (cost == ob.cost && (i < ob.i || (i == ob.i && j < ob.j))))
                {
                    ob.found = true; ob.i = i; ob.j = j; ob.cost = cost;
                }
            }
        }
    }
    return ob;
}

// Build a small skinned mesh bound to the arm skeleton (single-bone and
// 50/50 two-bone vertices).  Rest transforms come from the bind frame FK.
static void build_test_skin(character& skin, const database& db, const Topo& t)
{
    array1d<vec3> gp(db.nbones());
    array1d<quat> gr(db.nbones());
    forward_kinematics_full(gp, gr, db.bone_positions(0), db.bone_rotations(0), db.bone_parents);
    skin.bone_rest_positions = gp;
    skin.bone_rest_rotations = gr;

    const int V = 10;
    skin.positions.resize(V);
    skin.triangles.resize(0);
    skin.bone_weights.resize(V, 2);
    skin.bone_indices.resize(V, 2);

    vec3 sh = gp(t.arm.shoulder), el = gp(t.arm.elbow), wr = gp(t.arm.wrist);
    vec3 z(0.0f, 0.0f, 1.0f);
    vec3 pts[V] = {
        sh + vec3(0, 0, 0.06f), sh - vec3(0, 0, 0.06f),
        el + z * 0.05f,         el - z * 0.05f,
        wr + z * 0.05f,         wr - z * 0.05f,
        (el + wr) * 0.5f + vec3(0.05f, 0, 0), (el + wr) * 0.5f - vec3(0.05f, 0, 0),
        sh + vec3(0.05f, 0, 0), sh - vec3(0.05f, 0, 0)
    };
    int bind[V] = {
        t.arm.shoulder, t.arm.shoulder,
        t.arm.elbow, t.arm.elbow,
        t.arm.wrist, t.arm.wrist,
        t.arm.elbow, t.arm.elbow,
        t.arm.shoulder, t.arm.shoulder
    };
    for (int v = 0; v < V; ++v)
    {
        skin.positions(v) = pts[v];
        skin.bone_indices(v, 0) = 0;
        skin.bone_indices(v, 1) = 0;
        skin.bone_weights(v, 0) = 0.0f;
        skin.bone_weights(v, 1) = 0.0f;
        if (v == 6)
        {
            skin.bone_indices(v, 0) = (unsigned short)t.arm.elbow;
            skin.bone_weights(v, 0) = 0.5f;
            skin.bone_indices(v, 1) = (unsigned short)t.arm.wrist;
            skin.bone_weights(v, 1) = 0.5f;
        }
        else
        {
            skin.bone_indices(v, 0) = (unsigned short)bind[v];
            skin.bone_weights(v, 0) = 1.0f;
        }
    }
}

// ---------------------------------------------------------------------------
// search group
// ---------------------------------------------------------------------------

static int case_legacy_database_search(void)
{
    database db;
    db.bone_positions.resize(128, 3);
    db.features.resize(128, 1);
    db.features_offset.resize(1);
    db.features_scale.resize(1);
    db.features_offset(0) = 0.0f;
    db.features_scale(0) = 1.0f;
    db.range_starts.resize(1);
    db.range_stops.resize(1);
    db.range_starts(0) = 0;
    db.range_stops(0) = 128;
    for (int i = 0; i < 128; ++i) db.features(i, 0) = float(i);
    database_build_bounds(db);

    array1d<float> q(1);
    q(0) = 47.3f;
    int index = -1;
    float cost = FLT_MAX;
    database_search(index, cost, db, q, 0.0f, 0, 0);

    std::printf("SEARCH legacy database_search index=%d cost=%.6f\n", index, cost);
    TASK_CHECK(index == 47);
    TASK_CHECK(std::fabs(cost - 0.09f) < 1e-4f);
    return 0;
}

// Rich small fixture: the globally cheapest raw pair is the opposite-branch
// FLIP cluster (infeasible in the real preview); duplicate GOOD frames test
// the (i,j) tie rule; two ranges exercise the range-stop / next-tick tail.
static int case_joint_oracle_tie_tail_unreachable(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.01f; // responsive one-tick transition for the flip test
    cfg.lambda = 1.0f;
    cfg.mu = 1.0f;

    Topo tA = topo_a(), tB = topo_b();
    const int nf = 10;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);

    // type sequence per frame (identical layout in both libraries)
    PoseKind seq[nf] = {
        POSE_FLIP, POSE_FLIP, POSE_WRONG, POSE_GOOD, POSE_GOOD,
        POSE_GOOD, POSE_GOOD, POSE_CUSTOM, POSE_GOOD, POSE_GOOD
    };
    for (int f = 0; f < nf; ++f)
    {
        // Setup authoring is best-effort: the search preview + oracle apply
        // the shared feasibility gate to the real transition result.
        (void)author_frame(dA, f, tA, seq[f], cfg);
        (void)author_frame(dB, f, tB, seq[f], cfg);
    }
    set_ranges(dA, {{0, 6}, {6, 10}});
    set_ranges(dB, {{0, 6}, {6, 10}});

    // Raw feature codes; normalized with offset=5 scale=2.  Query is the
    // FLIP code (0) so the FLIP frames are the raw feature nearest neighbours.
    std::vector<std::array<float, 4>> raw(nf);
    for (int f = 0; f < nf; ++f)
    {
        float code = (seq[f] == POSE_FLIP) ? 0.0f
                  : (seq[f] == POSE_WRONG) ? 20.0f : 10.0f;
        raw[f] = {code, code, code, code};
    }
    set_features_raw(dA, nf, 4, raw, 5.0f, 2.0f);
    set_features_raw(dB, nf, 4, raw, 5.0f, 2.0f);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 3, 3);
    std::string err;
    TASK_CHECK(ctl.activate(&err) == Status::Ok);

    array1d<float> q(4);
    q.set(0.0f); // raw FLIP query

    Result r;
    Status st = ctl.search(q, q, r);
    std::printf("SEARCH oracle-fixture bb=(%d,%d) cost=%.5f pt=%d nv=%d ce=%d feas=%d cand=%d\n",
                r.ia, r.ib, r.cost, r.stats.pair_tests, r.stats.node_visits,
                r.stats.cost_evals, r.stats.feasible_pairs, r.stats.candidate_pairs);
    TASK_CHECK(st == Status::Ok && r.found);
    TASK_CHECK(r.ia == 3 && r.ib == 3);   // lex-smallest feasible GOOD tie
    TASK_CHECK(std::fabs(r.cost - 200.0f) < 1e-2f);
    TASK_CHECK(r.stats.candidate_pairs == 64); // 8 eligible frames each

    OracleBest ob = exhaustive_oracle(ctl, dA, dB);
    std::printf("SEARCH oracle best=(%d,%d) cost=%.5f feasible=%d\n", ob.i, ob.j, ob.cost, ob.feasible);
    TASK_CHECK(ob.found);
    TASK_CHECK(ob.i == r.ia && ob.j == r.ib);
    TASK_CHECK(std::fabs(ob.cost - r.cost) < 1e-3f);
    TASK_CHECK(ob.feasible >= 16); // the clean GOOD x GOOD block alone is 4x4

    // The globally cheapest raw pair (FLIP,FLIP) must be rejected by the
    // real transition preview even though its feature/H cost is ~zero.
    {
        float cost; CostParts parts; ArmStepInfo ea, eb; Player na, nb;
        bool ok = ctl.evaluate_pair(0, 0, cost, parts, ea, eb, na, nb);
        std::printf("SEARCH raw-min (0,0) evaluate=%d cost=%.5f A:%s/err=%.1e/br=%.2e B:%s/err=%.1e/br=%.2e\n",
                    ok, cost, status_name(ea.reject), ea.contact_error, ea.branch_dist,
                    status_name(eb.reject), eb.contact_error, eb.branch_dist);
        TASK_CHECK(!ok);
        TASK_CHECK(cost < 1.0f); // genuinely the lowest raw-cost region
    }

    // Independent single-character nearest neighbours both pick FLIP frame 0.
    {
        int ia = -1, ib = -1;
        float ca = FLT_MAX, cb = FLT_MAX;
        database_search(ia, ca, dA, q, 0.0f, 0, 0);
        database_search(ib, cb, dB, q, 0.0f, 0, 0);
        std::printf("SEARCH independent NN A=%d(%.3f) B=%d(%.3f)\n", ia, ca, ib, cb);
        TASK_CHECK(ia == 0 && ib == 0);
    }

    // Range tails: stop-1 frames (5 and 9) can never be selected; the last
    // eligible frames (4 and 8) carry a next tick inside their range.
    TASK_CHECK(r.ia != 5 && r.ia != 9 && r.ib != 5 && r.ib != 9);
    TASK_CHECK(frame_eligible(dA, 4) && frame_eligible(dA, 8));
    TASK_CHECK(!frame_eligible(dA, 5) && !frame_eligible(dA, 9));
    return 0;
}

// Coupling case: each database's own feature nearest neighbour is a pose whose
// aligned wrist is far from the other character's; a slightly worse feature
// match with matched wrist positions wins the JOINT cost.  This is exactly
// the two-independent-NN-then-patch failure mode the joint search forbids.
static int case_joint_coupling_beats_independent(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    cfg.lambda = 1.0f;
    cfg.mu = 0.0f; // isolate the position coupling
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 4;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);

    // 0: feature query target + wrong (mismatched) wrist; 1..3: GOOD matched.
    TASK_CHECK(author_frame(dA, 0, tA, POSE_WRONG, cfg));
    TASK_CHECK(author_frame(dB, 0, tB, POSE_WRONG, cfg));
    for (int f = 1; f < nf; ++f)
    {
        TASK_CHECK(author_frame(dA, f, tA, POSE_GOOD, cfg));
        TASK_CHECK(author_frame(dB, f, tB, POSE_GOOD, cfg));
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});

    // D=1 normalized features (offset 0, scale 1): frame0 = 0 (the query),
    // GOOD frames = 0.1.  Query raw = 0.
    std::vector<std::array<float, 4>> raw(nf, {{0.1f, 0, 0, 0}});
    raw[0] = {0.0f, 0, 0, 0};
    set_features_raw(dA, nf, 1, raw, 0.0f, 1.0f);
    set_features_raw(dB, nf, 1, raw, 0.0f, 1.0f);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 1, 1);
    TASK_CHECK(ctl.activate() == Status::Ok);

    array1d<float> q(1);
    q(0) = 0.0f;
    Result r;
    TASK_CHECK(ctl.search(q, q, r) == Status::Ok && r.found);

    float c00 = ctl.raw_pair_cost(0, 0);
    float c11 = ctl.raw_pair_cost(1, 1);
    int ia = -1, ib = -1;
    float ca = FLT_MAX, cb = FLT_MAX;
    database_search(ia, ca, dA, q, 0.0f, 0, 0);
    database_search(ib, cb, dB, q, 0.0f, 0, 0);

    std::printf("SEARCH coupling bb=(%d,%d) cost=%.5f c(0,0)=%.5f c(1,1)=%.5f indep=(%d,%d)\n",
                r.ia, r.ib, r.cost, c00, c11, ia, ib);
    TASK_CHECK(ia == 0 && ib == 0);          // independent NN picks the wrong-H pair
    TASK_CHECK(c00 > 0.40f);                  // wrist alignment mismatch dominates
    TASK_CHECK(c11 < 0.05f);                 // matched wrists + tiny feature penalty
    TASK_CHECK(r.ia == 1 && r.ib == 1);       // joint optimum is the coupled pair
    TASK_CHECK(r.cost < c00 - 0.1f);
    return 0;
}

// Medium clustered library: the bounded branch-and-bound result must equal a
// full exhaustive pair-by-pair preview (pruning never loses a feasible
// sub-optimal candidate).
static int case_pruning_matches_exhaustive_medium(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 64;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);

    for (int f = 0; f < nf; ++f)
    {
        int cl = f / 16;
        PoseKind pt = (cl == 2) ? POSE_GOOD : POSE_CUSTOM;
        vec3 near = kGoodCanonical + vec3(0.05f * std::sinf(float(f)), 0.0f,
                                           0.05f * std::cosf(float(f)));
        (void)author_frame(dA, f, tA, pt, cfg, near);
        (void)author_frame(dB, f, tB, pt, cfg, near);
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});

    std::vector<std::array<float, 4>> raw(nf);
    for (int f = 0; f < nf; ++f)
    {
        float code = float((f / 16) * 10);
        raw[f] = {code, code, code, code};
    }
    set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
    set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 32, 32);
    TASK_CHECK(ctl.activate() == Status::Ok);

    array1d<float> q(4);
    q.set(20.0f); // unique cluster 2 centroid
    Result r;
    TASK_CHECK(ctl.search(q, q, r) == Status::Ok && r.found);

    OracleBest ob = exhaustive_oracle(ctl, dA, dB);
    std::printf("SEARCH medium bb=(%d,%d) cost=%.6f pt=%d nv=%d ce=%d | oracle=(%d,%d) cost=%.6f feas=%d\n",
                r.ia, r.ib, r.cost, r.stats.pair_tests, r.stats.node_visits,
                r.stats.cost_evals, ob.i, ob.j, ob.cost, ob.feasible);
    TASK_CHECK(ob.found);
    TASK_CHECK(r.ia == ob.i && r.ib == ob.j);
    TASK_CHECK(std::fabs(r.cost - ob.cost) < 1e-4f);
    TASK_CHECK(r.stats.pair_tests <= r.stats.candidate_pairs);
    return 0;
}

// The required 2048-frame x 2048-frame clustered budget test.  A unique near
// cluster is both the feature nearest cluster and reachable; the search must
// not walk the Cartesian product (pair_tests < total/32) and its answer must
// match an independent exhaustive raw-cost scan.
static int case_large_clustered_budget(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    cfg.lambda = 1.0f;
    cfg.mu = 1.0f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 2048;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);

    for (int f = 0; f < nf; ++f)
    {
        int k = f / 64; // 32 clusters of 64 (LR-block aligned)
        if (k == 7)
        {
            (void)author_frame(dA, f, tA, POSE_GOOD, cfg);
            (void)author_frame(dB, f, tB, POSE_GOOD, cfg);
        }
        else
        {
            float d = 0.20f + 0.0012f * float(k);
            float ang = float(k) * 0.7f;
            vec3 dir = normalize(vec3(std::cosf(ang), -0.55f, 0.35f * std::sinf(ang)));
            vec3 tgt = vec3(0.0f, 1.2f, 0.0f) + dir * d;
            (void)author_frame(dA, f, tA, POSE_CUSTOM, cfg, tgt);
            (void)author_frame(dB, f, tB, POSE_CUSTOM, cfg, tgt);
        }
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});

    const int D = 4;
    dA.features.resize(nf, D); dA.features_offset.resize(D); dA.features_scale.resize(D);
    dB.features.resize(nf, D); dB.features_offset.resize(D); dB.features_scale.resize(D);
    for (int k = 0; k < D; ++k)
    {
        dA.features_offset(k) = 0.0f; dA.features_scale(k) = 1.0f;
        dB.features_offset(k) = 0.0f; dB.features_scale(k) = 1.0f;
    }
    for (int f = 0; f < nf; ++f)
    {
        float c = float(f / 64) * 15.0f;
        for (int dim = 0; dim < D; ++dim)
        {
            float noise = 0.01f * std::sinf(float(f) * 1.7f + float(dim) * 2.3f);
            dA.features(f, dim) = c + noise;
            dB.features(f, dim) = c + noise;
        }
    }
    database_build_bounds(dA);
    database_build_bounds(dB);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 448, 448);
    TASK_CHECK(ctl.activate() == Status::Ok);

    array1d<float> q(D);
    q.set(105.0f); // cluster 7 centroid (7*15)
    Result r;
    TASK_CHECK(ctl.search(q, q, r) == Status::Ok && r.found);

    const long long total_pairs = 2047LL * 2047LL; // last frame has no next tick
    const int budget = (int)(total_pairs / 32);
    std::printf("SEARCH large bb=(%d,%d) cost=%.6f pair_tests=%d budget=%d node_visits=%d ce=%d\n",
                r.ia, r.ib, r.cost, r.stats.pair_tests, budget,
                r.stats.node_visits, r.stats.cost_evals);
    TASK_CHECK(r.stats.pair_tests < budget);
    TASK_CHECK(r.stats.node_visits < 5000);
    TASK_CHECK(r.ia >= 448 && r.ia < 512 && r.ib >= 448 && r.ib < 512);
    TASK_CHECK(r.info_a.contact_error <= 2e-4f);
    TASK_CHECK(r.info_b.contact_error <= 2e-4f);

    // Independent exhaustive raw-cost scan (no preview) over the product.
    float best = FLT_MAX;
    int bi = -1, bj = -1;
    for (int i = 0; i < nf - 1; ++i)
        for (int j = 0; j < nf - 1; ++j)
        {
            float c = ctl.raw_pair_cost(i, j);
            if (c < best || (c == best && (i < bi || (i == bi && j < bj))))
            { best = c; bi = i; bj = j; }
        }
    std::printf("SEARCH large raw-scan best=(%d,%d) cost=%.6f bb_match=%d\n",
                bi, bj, best, (r.ia == bi && r.ib == bj));
    TASK_CHECK(r.ia == bi && r.ib == bj);
    TASK_CHECK(std::fabs(r.cost - best) < 1e-3f);
    return 0;
}

// ---------------------------------------------------------------------------
// contact group
// ---------------------------------------------------------------------------

// Build a valid GOOD-pose library with constant unit features for the
// activation rejection cases.  Returns false if frame authoring failed.
static bool build_valid_fixture(database& d, const Topo& t, int nf, const Config& cfg)
{
    init_handshake_db(d, nf, t);
    for (int f = 0; f < nf; ++f)
        if (!author_frame(d, f, t, POSE_GOOD, cfg)) return false;
    set_ranges(d, {{0, nf}});
    std::vector<std::array<float, 4>> raw(nf);
    for (auto& r : raw) r = {1.0f, 1.0f, 1.0f, 1.0f};
    set_features_raw(d, nf, 4, raw, 0.0f, 1.0f);
    return true;
}

static int case_activation_rejects_bad_inputs(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 6;

    // --- valid baseline activates ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::Ok);
        TASK_CHECK(ctl.activated());
    }

    // --- bad config: negative lambda / zero halflife / negative dt ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        Controller ctl;
        Config bad = cfg; bad.lambda = -1.0f;
        configure_rig(ctl, bad, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BadConfig);
    }
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        Controller ctl;
        Config bad = cfg; bad.halflife = 0.0f;
        configure_rig(ctl, bad, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BadConfig);
    }
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        Controller ctl;
        Config bad = cfg; bad.dt = -0.1f;
        configure_rig(ctl, bad, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BadConfig);
    }

    // --- zero feature scale rejected ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        dA.features_scale(0) = 0.0f;
        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BadLibrary);
    }

    // --- illegal arm skeleton (elbow parent changed) rejected ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        dA.bone_parents(tA.arm.elbow) = 0;
        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BadSkeleton);
    }

    // --- degenerate bend direction (almost parallel to shoulder->anchor) ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        Contact ct = handshake_contact();
        // Shoulder A world is kRootA + (0,1.2,0); t = normalize(C - shoulder).
        vec3 shoulderA = kRootA + vec3(0.0f, 1.2f, 0.0f);
        vec3 t = normalize(kContact - shoulderA);
        ct.bend_a = t * 1.0f + vec3(1.0e-5f, 0.0f, 0.0f); // projection ratio ~1e-5
        Controller ctl;
        configure_rig(ctl, cfg, ct, &dA, &dB, tA, tB, 0, 0);
        Player before = ctl.player(0);
        Status st = ctl.activate();
        TASK_CHECK(st == Status::BadBendDirection);
        TASK_CHECK(!ctl.activated());
        TASK_CHECK(same_pose(ctl.player(0), before)); // state preserved
    }

    // --- branch mismatch: A initial pose authored on the opposite branch ---
    {
        database dA, dB;
        init_handshake_db(dA, nf, tA);
        init_handshake_db(dB, nf, tB);
        for (int f = 0; f < nf; ++f)
        {
            TASK_CHECK(author_frame(dA, f, tA, POSE_FLIP, cfg)); // elbow on -z
            TASK_CHECK(author_frame(dB, f, tB, POSE_GOOD, cfg));
        }
        set_ranges(dA, {{0, nf}});
        set_ranges(dB, {{0, nf}});
        std::vector<std::array<float, 4>> raw(nf);
        for (auto& r : raw) r = {1.0f, 1.0f, 1.0f, 1.0f};
        set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
        set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);
        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::BranchMismatch);
    }

    // --- caller pose whose hand is not at the contact ---
    {
        database dA, dB;
        TASK_CHECK(build_valid_fixture(dA, tA, nf, cfg));
        TASK_CHECK(build_valid_fixture(dB, tB, nf, cfg));
        // Frame 0 of A is re-authored to a target 0.045 away from contact.
        vec3 off_target = kGoodCanonical + vec3(0.0f, 0.02f, 0.04f);
        (void)author_frame(dA, 0, tA, POSE_CUSTOM, cfg, off_target);
        database_build_bounds(dA);
        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::HandNotAtContact);
    }

    std::printf("CONTACT activation rejection suite completed\n");
    return 0;
}

static int case_search_repeat_does_not_mutate(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 12;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);
    for (int f = 0; f < nf; ++f)
    {
        TASK_CHECK(author_frame(dA, f, tA, POSE_GOOD, cfg));
        TASK_CHECK(author_frame(dB, f, tB, POSE_GOOD, cfg));
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});
    std::vector<std::array<float, 4>> raw(nf);
    for (int f = 0; f < nf; ++f) raw[f] = {float(f), float(f), float(f), float(f)};
    set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
    set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
    TASK_CHECK(ctl.activate() == Status::Ok);

    Player snapA = ctl.player(0);
    Player snapB = ctl.player(1);
    array1d<float> q(4);
    q.set(5.0f);

    Result r1, r2, r3;
    TASK_CHECK(ctl.search(q, q, r1) == Status::Ok && r1.found);
    TASK_CHECK(same_pose(ctl.player(0), snapA));
    TASK_CHECK(same_pose(ctl.player(1), snapB));
    TASK_CHECK(ctl.search(q, q, r2) == Status::Ok && r2.found);
    TASK_CHECK(same_pose(ctl.player(0), snapA));
    TASK_CHECK(same_pose(ctl.player(1), snapB));
    TASK_CHECK(ctl.search(q, q, r3) == Status::Ok && r3.found);
    TASK_CHECK(same_pose(ctl.player(0), snapA));
    TASK_CHECK(same_pose(ctl.player(1), snapB));

    TASK_CHECK(r2.ia == r1.ia && r2.ib == r1.ib);
    TASK_CHECK(r3.ia == r1.ia && r3.ib == r1.ib);
    TASK_CHECK(r2.cost == r1.cost && r3.cost == r1.cost);
    std::printf("CONTACT repeat-search stable pair=(%d,%d) cost=%.4f pt=%d\n",
                r1.ia, r1.ib, r1.cost, r1.stats.pair_tests);
    return 0;
}

static int case_sync_commit_both(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 12;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);
    TASK_CHECK(author_frame(dA, 0, tA, POSE_GOOD, cfg));
    TASK_CHECK(author_frame(dB, 0, tB, POSE_GOOD, cfg));
    for (int f = 1; f < nf; ++f)
    {
        vec3 tgt = kGoodCanonical + vec3(0.04f * std::sinf(float(f) * 0.7f),
                                          0.01f * std::cosf(float(f)),
                                          0.04f * std::cosf(float(f) * 0.7f));
        (void)author_frame(dA, f, tA, POSE_CUSTOM, cfg, tgt);
        (void)author_frame(dB, f, tB, POSE_CUSTOM, cfg, tgt);
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});
    // Features are the authored wrist canonical position + phase so the
    // query at frame 6 targets a visibly different motion frame.
    dA.features.resize(nf, 4); dA.features_offset.resize(4); dA.features_scale.resize(4);
    dB.features.resize(nf, 4); dB.features_offset.resize(4); dB.features_scale.resize(4);
    for (int k = 0; k < 4; ++k) { dA.features_offset(k) = 0; dA.features_scale(k) = 1;
                                   dB.features_offset(k) = 0; dB.features_scale(k) = 1; }
    for (int f = 0; f < nf; ++f)
    {
        vec3 wA; quat rA;
        forward_kinematics(wA, rA, dA.bone_positions(f), dA.bone_rotations(f), dA.bone_parents, tA.arm.wrist);
        vec3 wB; quat rB;
        forward_kinematics(wB, rB, dB.bone_positions(f), dB.bone_rotations(f), dB.bone_parents, tB.arm.wrist);
        dA.features(f, 0) = wA.x; dA.features(f, 1) = wA.y; dA.features(f, 2) = wA.z; dA.features(f, 3) = float(f);
        dB.features(f, 0) = wB.x; dB.features(f, 1) = wB.y; dB.features(f, 2) = wB.z; dB.features(f, 3) = float(f);
    }
    database_build_bounds(dA);
    database_build_bounds(dB);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
    TASK_CHECK(ctl.activate() == Status::Ok);

    Player beforeA = ctl.player(0);
    Player beforeB = ctl.player(1);

    array1d<float> qA(4), qB(4);
    for (int k = 0; k < 4; ++k) { qA(k) = dA.features(6, k); qB(k) = dB.features(6, k); }
    Result r;
    TASK_CHECK(ctl.search(qA, qB, r) == Status::Ok && r.found);

    FrameOutput out;
    Status cs = ctl.commit(r, &out);
    TASK_CHECK(cs == Status::Ok);

    // Both players switched to the SAME pair in one atomic commit.
    TASK_CHECK(ctl.player(0).match_frame == r.ia);
    TASK_CHECK(ctl.player(1).match_frame == r.ib);
    TASK_CHECK(!same_pose(ctl.player(0), beforeA) || !same_pose(ctl.player(1), beforeB));

    // Independent matrix-chain hand positions must sit on the shared contact.
    std::vector<M4> gA = reference_chain(ctl.player(0).pos, ctl.player(0).rot, dA.bone_parents);
    std::vector<M4> gB = reference_chain(ctl.player(1).pos, ctl.player(1).rot, dB.bone_parents);
    vec3 wA = m4_transform(gA[tA.arm.wrist], vec3());
    vec3 wB = m4_transform(gB[tB.arm.wrist], vec3());
    float errA = length(wA - kContact);
    float errB = length(wB - kContact);
    std::printf("CONTACT sync commit pair=(%d,%d) chainErrA=%.2e chainErrB=%.2e sep=%.2e\n",
                r.ia, r.ib, errA, errB, out.hand_separation);
    TASK_CHECK(errA <= 2e-4f);
    TASK_CHECK(errB <= 2e-4f);
    TASK_CHECK(length(out.wrist_a - wA) < 1e-5f);
    TASK_CHECK(length(out.wrist_b - wB) < 1e-5f);
    TASK_CHECK(out.hand_separation <= 4e-4f);
    TASK_CHECK(out.global_pos_a.size == tA.nbones && out.global_pos_b.size == tB.nbones);

    // Committing a no-pair result must not move either state.
    Result empty;
    Player snapA = ctl.player(0);
    Player snapB = ctl.player(1);
    TASK_CHECK(ctl.commit(empty) == Status::NoPair);
    TASK_CHECK(same_pose(ctl.player(0), snapA));
    TASK_CHECK(same_pose(ctl.player(1), snapB));
    return 0;
}

static int case_no_pair(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.01f; // responsive transition, as in the flip rejection fixture
    Topo tA = topo_a(), tB = topo_b();

    // --- Case A: the only ranged frames are opposite-branch FLIP poses.  The
    //     caller-provided activation pose (frame 0, outside the range) is a
    //     clean GOOD pose, so activation succeeds; every candidate preview
    //     loses the specified bend branch / IK tolerance -> no_pair. ---
    {
        const int nf = 4;
        database dA, dB;
        init_handshake_db(dA, nf, tA);
        init_handshake_db(dB, nf, tB);
        // frame 0: clean GOOD used only as the caller activation pose.
        TASK_CHECK(author_frame(dA, 0, tA, POSE_GOOD, cfg));
        TASK_CHECK(author_frame(dB, 0, tB, POSE_GOOD, cfg));
        // frames 1..3: opposite-branch flip motion; range covers 1..3 so the
        // eligible candidates are 1 and 2 (frame 3 is the range stop-1 tail).
        for (int f = 1; f < nf; ++f)
        {
            (void)author_frame(dA, f, tA, POSE_FLIP, cfg);
            (void)author_frame(dB, f, tB, POSE_FLIP, cfg);
        }
        set_ranges(dA, {{1, nf}});
        set_ranges(dB, {{1, nf}});
        std::vector<std::array<float, 4>> raw(nf);
        for (auto& r : raw) r = {1.0f, 1.0f, 1.0f, 1.0f};
        set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
        set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);

        Controller ctl;
        configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        Status act = ctl.activate();
        std::printf("CONTACT no-pair flip activation=%s\n", status_name(act));
        TASK_CHECK(act == Status::Ok);

        Player snapA = ctl.player(0);
        Player snapB = ctl.player(1);
        array1d<float> q(4); q.set(1.0f);
        Result r;
        Status st = ctl.search(q, q, r);
        std::printf("CONTACT no-pair flip search=%s found=%d cand=%d pt=%d\n",
                    status_name(st), r.found, r.stats.candidate_pairs, r.stats.pair_tests);
        TASK_CHECK(st == Status::NoPair);
        TASK_CHECK(!r.found);
        TASK_CHECK(r.stats.candidate_pairs == 4); // 2 eligible frames per library
        TASK_CHECK(same_pose(ctl.player(0), snapA));
        TASK_CHECK(same_pose(ctl.player(1), snapB));
        TASK_CHECK(ctl.commit(r) == Status::NoPair);
        TASK_CHECK(same_pose(ctl.player(0), snapA));
        TASK_CHECK(same_pose(ctl.player(1), snapB));
    }

    // --- Case B: libraries whose ranges have no next tick at all. ---
    {
        Config cfg2;
        cfg2.dt = 1.0f / 60.0f;
        cfg2.halflife = 0.1f;
        const int nf = 1;
        database dA, dB;
        init_handshake_db(dA, nf, tA);
        init_handshake_db(dB, nf, tB);
        TASK_CHECK(author_frame(dA, 0, tA, POSE_GOOD, cfg2));
        TASK_CHECK(author_frame(dB, 0, tB, POSE_GOOD, cfg2));
        set_ranges(dA, {{0, 1}});
        set_ranges(dB, {{0, 1}});
        std::vector<std::array<float, 4>> raw(1, {{1, 1, 1, 1}});
        set_features_raw(dA, 1, 4, raw, 0.0f, 1.0f);
        set_features_raw(dB, 1, 4, raw, 0.0f, 1.0f);
        Controller ctl;
        configure_rig(ctl, cfg2, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
        TASK_CHECK(ctl.activate() == Status::Ok);
        array1d<float> q(4); q.set(1.0f);
        Result r;
        TASK_CHECK(ctl.search(q, q, r) == Status::NoPair);
        TASK_CHECK(r.stats.candidate_pairs == 0);
    }
    return 0;
}

static int case_zero_time_init(void)
{
    Config cfg;
    cfg.dt = 0.0f; // zero-time transition initialization
    cfg.halflife = 0.1f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 6;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);
    for (int f = 0; f < nf; ++f)
    {
        TASK_CHECK(author_frame(dA, f, tA, POSE_GOOD, cfg));
        TASK_CHECK(author_frame(dB, f, tB, POSE_GOOD, cfg));
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});
    std::vector<std::array<float, 4>> raw(nf);
    for (auto& r : raw) r = {1.0f, 1.0f, 1.0f, 1.0f};
    set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
    set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
    TASK_CHECK(ctl.activate() == Status::Ok);

    Player beforeA = ctl.player(0);
    Player beforeB = ctl.player(1);
    std::vector<M4> chainBeforeA = reference_chain(beforeA.pos, beforeA.rot, dA.bone_parents);
    vec3 elbowBeforeA = m4_transform(chainBeforeA[tA.arm.elbow], vec3());

    array1d<float> q(4); q.set(1.0f);
    Result r;
    TASK_CHECK(ctl.search(q, q, r) == Status::Ok && r.found);

    // The returned next states must reproduce the existing poses exactly.
    TASK_CHECK(same_pose(r.next_a, beforeA));
    TASK_CHECK(same_pose(r.next_b, beforeB));

    FrameOutput out;
    TASK_CHECK(ctl.commit(r, &out) == Status::Ok);
    TASK_CHECK(same_pose(ctl.player(0), beforeA));
    TASK_CHECK(same_pose(ctl.player(1), beforeB));

    std::vector<M4> chainAfterA = reference_chain(ctl.player(0).pos, ctl.player(0).rot, dA.bone_parents);
    vec3 elbowAfterA = m4_transform(chainAfterA[tA.arm.elbow], vec3());
    vec3 wristAfterA = m4_transform(chainAfterA[tA.arm.wrist], vec3());
    std::printf("CONTACT dt=0 init elbowDelta=%.2e wristErr=%.2e\n",
                length(elbowAfterA - elbowBeforeA), length(wristAfterA - kContact));
    TASK_CHECK(length(elbowAfterA - elbowBeforeA) < 1e-6f); // same elbow branch
    TASK_CHECK(length(wristAfterA - kContact) <= 2e-4f);
    return 0;
}

static int case_continuous_multi_frame(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.08f;
    cfg.lambda = 1.0f;
    cfg.mu = 1.0f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 24;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);

    // Frame 0 is the exact contact pose; later frames carry a slow, bounded
    // handshake motion plus subtle spine animation so the loop advances.
    TASK_CHECK(author_frame(dA, 0, tA, POSE_GOOD, cfg));
    TASK_CHECK(author_frame(dB, 0, tB, POSE_GOOD, cfg));
    for (int f = 1; f < nf; ++f)
    {
        float ph = float(f) * 0.55f;
        vec3 tgt = kGoodCanonical + vec3(0.035f * std::sinf(ph),
                                          0.015f * std::cosf(ph * 1.3f),
                                          0.035f * std::cosf(ph));
        (void)author_frame(dA, f, tA, POSE_CUSTOM, cfg, tgt);
        (void)author_frame(dB, f, tB, POSE_CUSTOM, cfg, tgt);
        // subtle spine sway (bone 1 is the first spine joint in both rigs)
        quat sway = quat_from_angle_axis(0.05f * std::sinf(ph * 0.7f), vec3(0, 0, 1));
        dA.bone_rotations(f, 1) = sway;
        dB.bone_rotations(f, 1) = sway; // canonical db space (root placement lives in the player)
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});

    // Features: canonical wrist position (3) + phase (1), identity norm.
    dA.features.resize(nf, 4); dA.features_offset.resize(4); dA.features_scale.resize(4);
    dB.features.resize(nf, 4); dB.features_offset.resize(4); dB.features_scale.resize(4);
    for (int k = 0; k < 4; ++k)
    {
        dA.features_offset(k) = 0; dA.features_scale(k) = 1;
        dB.features_offset(k) = 0; dB.features_scale(k) = 1;
    }
    for (int f = 0; f < nf; ++f)
    {
        vec3 wA; quat qA;
        forward_kinematics(wA, qA, dA.bone_positions(f), dA.bone_rotations(f), dA.bone_parents, tA.arm.wrist);
        vec3 wB; quat qB;
        forward_kinematics(wB, qB, dB.bone_positions(f), dB.bone_rotations(f), dB.bone_parents, tB.arm.wrist);
        dA.features(f, 0) = wA.x; dA.features(f, 1) = wA.y; dA.features(f, 2) = wA.z; dA.features(f, 3) = float(f);
        dB.features(f, 0) = wB.x; dB.features(f, 1) = wB.y; dB.features(f, 2) = wB.z; dB.features(f, 3) = float(f);
    }
    database_build_bounds(dA);
    database_build_bounds(dB);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0);
    TASK_CHECK(ctl.activate() == Status::Ok);

    float maxChainErr = 0.0f;
    float maxSep = 0.0f;
    float maxBranch = 0.0f;
    int framesOk = 0;
    quat spineInit = ctl.player(0).rot(1);
    for (int f = 0; f < 16; ++f)
    {
        array1d<float> qA(4), qB(4);
        for (int k = 0; k < 4; ++k) { qA(k) = dA.features(f, k); qB(k) = dB.features(f, k); }
        Result r;
        Status st = ctl.search(qA, qB, r);
        TASK_CHECK(st == Status::Ok && r.found);
        FrameOutput out;
        TASK_CHECK(ctl.commit(r, &out) == Status::Ok);

        std::vector<M4> gA = reference_chain(ctl.player(0).pos, ctl.player(0).rot, dA.bone_parents);
        std::vector<M4> gB = reference_chain(ctl.player(1).pos, ctl.player(1).rot, dB.bone_parents);
        vec3 wA = m4_transform(gA[tA.arm.wrist], vec3());
        vec3 wB = m4_transform(gB[tB.arm.wrist], vec3());
        maxChainErr = maxf(maxChainErr, length(wA - kContact));
        maxChainErr = maxf(maxChainErr, length(wB - kContact));
        maxSep = maxf(maxSep, out.hand_separation);
        maxBranch = maxf(maxBranch, r.info_a.branch_dist);
        maxBranch = maxf(maxBranch, r.info_b.branch_dist);
        ++framesOk;
    }
    float spineMoved = quat_angle_between(spineInit, ctl.player(0).rot(1));
    std::printf("CONTACT continuous frames=%d maxChainErr=%.2e maxSep=%.2e maxBranch=%.2e spineMoved=%.4f\n",
                framesOk, maxChainErr, maxSep, maxBranch, spineMoved);
    TASK_CHECK(framesOk == 16);
    TASK_CHECK(maxChainErr <= 2e-4f);
    TASK_CHECK(maxSep <= 4e-4f);
    TASK_CHECK(maxBranch <= cfg.branch_keep_eps);
    TASK_CHECK(spineMoved > 1.0e-3f); // playback state advances across frames
    return 0;
}

// ---------------------------------------------------------------------------
// skinning group: two different skeletons, weighted skin vs matrix chain
// ---------------------------------------------------------------------------

static int case_skinning_two_skeletons(void)
{
    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.08f;
    Topo tA = topo_a(), tB = topo_b();
    const int nf = 8;
    database dA, dB;
    init_handshake_db(dA, nf, tA);
    init_handshake_db(dB, nf, tB);
    TASK_CHECK(author_frame(dA, 0, tA, POSE_GOOD, cfg));
    TASK_CHECK(author_frame(dB, 0, tB, POSE_GOOD, cfg));
    for (int f = 1; f < nf; ++f)
    {
        vec3 tgt = kGoodCanonical + vec3(0.03f * std::sinf(float(f)), 0.0f,
                                          0.03f * std::cosf(float(f)));
        (void)author_frame(dA, f, tA, POSE_CUSTOM, cfg, tgt);
        (void)author_frame(dB, f, tB, POSE_CUSTOM, cfg, tgt);
    }
    set_ranges(dA, {{0, nf}});
    set_ranges(dB, {{0, nf}});
    std::vector<std::array<float, 4>> raw(nf);
    for (int f = 0; f < nf; ++f) raw[f] = {float(f), float(f), float(f), float(f)};
    set_features_raw(dA, nf, 4, raw, 0.0f, 1.0f);
    set_features_raw(dB, nf, 4, raw, 0.0f, 1.0f);

    character skinA, skinB;
    build_test_skin(skinA, dA, tA);
    build_test_skin(skinB, dB, tB);

    Controller ctl;
    configure_rig(ctl, cfg, handshake_contact(), &dA, &dB, tA, tB, 0, 0, &skinA, &skinB);
    TASK_CHECK(ctl.activate() == Status::Ok);

    float maxSkinErrA = 0.0f, maxSkinErrB = 0.0f;
    float maxWristErr = 0.0f;
    for (int f = 0; f < 4; ++f)
    {
        array1d<float> q(4); q.set(float(f));
        Result r;
        TASK_CHECK(ctl.search(q, q, r) == Status::Ok && r.found);
        FrameOutput out;
        TASK_CHECK(ctl.commit(r, &out) == Status::Ok);
        TASK_CHECK(out.skin_a.size == skinA.positions.size);
        TASK_CHECK(out.skin_b.size == skinB.positions.size);

        std::vector<M4> gA = reference_chain(ctl.player(0).pos, ctl.player(0).rot, dA.bone_parents);
        std::vector<M4> gB = reference_chain(ctl.player(1).pos, ctl.player(1).rot, dB.bone_parents);
        vec3 wA = m4_transform(gA[tA.arm.wrist], vec3());
        vec3 wB = m4_transform(gB[tB.arm.wrist], vec3());
        maxWristErr = maxf(maxWristErr, length(wA - kContact));
        maxWristErr = maxf(maxWristErr, length(wB - kContact));

        for (int v = 0; v < skinA.positions.size; ++v)
        {
            vec3 ref;
            for (int j = 0; j < skinA.bone_indices.cols; ++j)
            {
                float w = skinA.bone_weights(v, j);
                if (w <= 0.0f) continue;
                int b = skinA.bone_indices(v, j);
                M4 rest = m4_from_xform(skinA.bone_rest_rotations(b), skinA.bone_rest_positions(b));
                vec3 local = m4_transform(m4_inverse_affine(rest), skinA.positions(v));
                vec3 world = m4_transform(gA[b], local);
                ref = ref + world * w;
            }
            maxSkinErrA = maxf(maxSkinErrA, length(ref - out.skin_a(v)));
            TASK_CHECK(std::isfinite(out.skin_a(v).x) && std::isfinite(out.skin_a(v).y) &&
                       std::isfinite(out.skin_a(v).z));
        }
        for (int v = 0; v < skinB.positions.size; ++v)
        {
            vec3 ref;
            for (int j = 0; j < skinB.bone_indices.cols; ++j)
            {
                float w = skinB.bone_weights(v, j);
                if (w <= 0.0f) continue;
                int b = skinB.bone_indices(v, j);
                M4 rest = m4_from_xform(skinB.bone_rest_rotations(b), skinB.bone_rest_positions(b));
                vec3 local = m4_transform(m4_inverse_affine(rest), skinB.positions(v));
                vec3 world = m4_transform(gB[b], local);
                ref = ref + world * w;
            }
            maxSkinErrB = maxf(maxSkinErrB, length(ref - out.skin_b(v)));
            TASK_CHECK(std::isfinite(out.skin_b(v).x) && std::isfinite(out.skin_b(v).y) &&
                       std::isfinite(out.skin_b(v).z));
        }
    }
    std::printf("SKINNING two skeletons maxSkinErr A=%.3e B=%.3e maxWristErr=%.2e\n",
                maxSkinErrA, maxSkinErrB, maxWristErr);
    TASK_CHECK(maxSkinErrA < 1e-4f);
    TASK_CHECK(maxSkinErrB < 1e-4f);
    TASK_CHECK(maxWristErr <= 2e-4f);

    // The two skeletons really are different (bone counts and arm chain ids).
    TASK_CHECK(tA.nbones == 5 && tB.nbones == 7);
    TASK_CHECK(tA.arm.shoulder == 2 && tB.arm.shoulder == 3);
    TASK_CHECK(tA.l1 != tB.l1 || tA.l2 != tB.l2);
    return 0;
}

// ---------------------------------------------------------------------------
// Registry consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"search",   "legacy_database_search_still_works",        case_legacy_database_search},
    {"search",   "joint_oracle_tie_tail_unreachable",         case_joint_oracle_tie_tail_unreachable},
    {"search",   "joint_coupling_beats_independent",         case_joint_coupling_beats_independent},
    {"search",   "pruning_matches_exhaustive_medium",        case_pruning_matches_exhaustive_medium},
    {"search",   "large_clustered_pruning_budget",           case_large_clustered_budget},
    {"contact",  "activation_rejects_bad_inputs",            case_activation_rejects_bad_inputs},
    {"contact",  "repeat_search_does_not_mutate_state",      case_search_repeat_does_not_mutate},
    {"contact",  "sync_commit_switches_both_characters",     case_sync_commit_both},
    {"contact",  "no_pair_leaves_state_untouched",           case_no_pair},
    {"contact",  "zero_time_init_reproduces_pose",           case_zero_time_init},
    {"contact",  "continuous_multi_frame_contact",           case_continuous_multi_frame},
    {"skinning", "two_different_skeletons_matrix_chain",     case_skinning_two_skeletons}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
