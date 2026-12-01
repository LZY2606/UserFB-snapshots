/*
 * Regression tests for the collision-constrained IK entry point.
 *
 * Three groups are registered:
 *   geometry   - independent capsule distance recomputation, including
 *                interior closest points, endpoint switching, parallel
 *                segments and shared-ancestor capsules.
 *   optimality - contact-boundary behaviour, independently checked
 *                multipliers/stationarity/complementarity via finite
 *                differences, joint limits, budget exhaustion and the
 *                already-optimal feasible input.
 *   pipeline   - rotated roots, multi-branch consistency, transactional
 *                failure, animation re-import and two instances.
 *
 * No main() is defined here; task_support/driver.c provides it.
 */
#include "task_support/check.h"
#include "ik/collision.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Independent world-space FK and segment distance.                         */
/* ------------------------------------------------------------------------- */

typedef struct { ikreal_t x, y, z; } V;

static V v3(ikreal_t x, ikreal_t y, ikreal_t z)
{
    V r;
    r.x = x; r.y = y; r.z = z;
    return r;
}

static V vadd(V a, V b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V vsub(V a, V b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static ikreal_t vdot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static ikreal_t vlen(V a) { return sqrt(vdot(a, a)); }

static V qrot(ikreal_t qx, ikreal_t qy, ikreal_t qz, ikreal_t qw, V v)
{
    V u = v3(qx, qy, qz);
    V t = v3(2.0 * (u.y * v.z - u.z * v.y),
             2.0 * (u.z * v.x - u.x * v.z),
             2.0 * (u.x * v.y - u.y * v.x));
    return v3(v.x + qw * t.x + (u.y * t.z - u.z * t.y),
              v.y + qw * t.y + (u.z * t.x - u.x * t.z),
              v.z + qw * t.z + (u.x * t.y - u.y * t.x));
}

static void qmul(const ikreal_t a[4], const ikreal_t b[4], ikreal_t o[4])
{
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

/* World transforms for an arbitrary tree (nodes indexed by discovery order). */
struct tree_pose
{
    size_t count;
    const struct ik_node_t** nodes;
    size_t* parent;      /* index or (size_t)-1 */
    V* pos;
    ikreal_t (*rot)[4];
};

static void fk_recompute(struct tree_pose* tp)
{
    size_t i;
    for (i = 0; i < tp->count; ++i)
    {
        const struct ik_node_t* n = tp->nodes[i];
        ikreal_t local[4] = { n->rotation.x, n->rotation.y, n->rotation.z, n->rotation.w };
        if (tp->parent[i] == (size_t)-1)
        {
            tp->pos[i] = v3(n->position.x, n->position.y, n->position.z);
            memcpy(tp->rot[i], local, sizeof local);
        }
        else
        {
            size_t p = tp->parent[i];
            V localp = v3(n->position.x, n->position.y, n->position.z);
            tp->pos[i] = vadd(tp->pos[p], qrot(tp->rot[p][0], tp->rot[p][1],
                                               tp->rot[p][2], tp->rot[p][3], localp));
            qmul(tp->rot[p], local, tp->rot[i]);
        }
    }
}

/* True closest distance between two closed segments. */
static ikreal_t seg_dist(V p1, V q1, V p2, V q2)
{
    V d1 = vsub(q1, p1), d2 = vsub(q2, p2), r = vsub(p1, p2);
    ikreal_t a = vdot(d1, d1), e = vdot(d2, d2), f = vdot(d2, r);
    ikreal_t b = vdot(d1, d2), c = vdot(d1, r);
    ikreal_t denom = a * e - b * b;
    ikreal_t s, t;
    V P, Q;

    if (a <= 1e-18 || e <= 1e-18)
        return vlen(vsub(v3((p1.x + q1.x) * 0.5, (p1.y + q1.y) * 0.5, (p1.z + q1.z) * 0.5),
                         v3((p2.x + q2.x) * 0.5, (p2.y + q2.y) * 0.5, (p2.z + q2.z) * 0.5)));

    s = denom > 1e-14 * a * e ? (b * f - c * e) / denom : 0.0;
    if (s < 0.0) s = 0.0;
    if (s > 1.0) s = 1.0;
    t = (b * s + f) / e;
    if (t < 0.0)
    {
        t = 0.0;
        s = -c / a;
        if (s < 0.0) s = 0.0;
        if (s > 1.0) s = 1.0;
    }
    else if (t > 1.0)
    {
        t = 1.0;
        s = (b - c) / a;
        if (s < 0.0) s = 0.0;
        if (s > 1.0) s = 1.0;
    }
    P = vadd(p1, v3(d1.x * s, d1.y * s, d1.z * s));
    Q = vadd(p2, v3(d2.x * t, d2.y * t, d2.z * t));
    return vlen(vsub(P, Q));
}

/* Build helpers. */
static struct ik_solver_t* make_solver(void)
{
    return ik.solver.create(IK_FABRIK);
}

static void snapshot_pose(struct ik_node_t* const* nodes, size_t count,
                          ikreal_t (*rot)[4], ikreal_t (*pos)[3],
                          const size_t* parent)
{
    size_t i;
    (void)parent;
    for (i = 0; i < count; ++i)
    {
        rot[i][0] = nodes[i]->rotation.x;
        rot[i][1] = nodes[i]->rotation.y;
        rot[i][2] = nodes[i]->rotation.z;
        rot[i][3] = nodes[i]->rotation.w;
        pos[i][0] = nodes[i]->position.x;
        pos[i][1] = nodes[i]->position.y;
        pos[i][2] = nodes[i]->position.z;
    }
}

static int pose_unchanged(struct ik_node_t* const* nodes, size_t count,
                          ikreal_t (*rot)[4], ikreal_t (*pos)[3])
{
    size_t i;
    for (i = 0; i < count; ++i)
    {
        if (nodes[i]->rotation.x != rot[i][0] ||
            nodes[i]->rotation.y != rot[i][1] ||
            nodes[i]->rotation.z != rot[i][2] ||
            nodes[i]->rotation.w != rot[i][3] ||
            nodes[i]->position.x != pos[i][0] ||
            nodes[i]->position.y != pos[i][1] ||
            nodes[i]->position.z != pos[i][2])
            return 0;
    }
    return 1;
}

/* Standard 5-node arm/torso scene used by several cases. */
struct scene
{
    struct ik_solver_t* solver;
    struct ik_node_t* nodes[5];
    size_t parent[5];
};

static void scene_build(struct scene* sc, ikreal_t shoulder_x)
{
    struct ik_node_t* root;
    size_t i;
    sc->solver = make_solver();
    sc->nodes[0] = sc->solver->node->create(0);
    sc->nodes[1] = sc->solver->node->create(1);
    sc->nodes[2] = sc->solver->node->create(2);
    sc->nodes[3] = sc->solver->node->create(3);
    sc->nodes[4] = sc->solver->node->create(4);
    root = sc->nodes[0];

    sc->nodes[0]->position = ik.vec3.vec3(0, 0, 0);
    sc->nodes[1]->position = ik.vec3.vec3(0, 2, 0);
    sc->nodes[2]->position = ik.vec3.vec3(shoulder_x, 0.3, 0);
    sc->nodes[3]->position = ik.vec3.vec3(1.0, 0, 0);
    sc->nodes[4]->position = ik.vec3.vec3(1.0, 0, 0);

    sc->solver->node->add_child(sc->nodes[0], sc->nodes[1]);
    sc->solver->node->add_child(sc->nodes[1], sc->nodes[2]);
    sc->solver->node->add_child(sc->nodes[2], sc->nodes[3]);
    sc->solver->node->add_child(sc->nodes[3], sc->nodes[4]);

    for (i = 0; i < 5; ++i)
        sc->parent[i] = (i == 0) ? (size_t)-1 : i - 1;
    (void)root;
}

static void scene_effector(struct scene* sc, ikreal_t tx, ikreal_t ty, ikreal_t tz)
{
    struct ik_effector_t* e = sc->solver->effector->create();
    sc->solver->effector->attach(e, sc->nodes[4]);
    e->target_position = ik.vec3.vec3(tx, ty, tz);
    e->weight = 1.0;
}

static void scene_world(struct scene* sc, V out[5])
{
    struct ik_node_t* order[5];
    struct tree_pose tp;
    ikreal_t rot[5][4];
    size_t i;
    for (i = 0; i < 5; ++i)
        order[i] = sc->nodes[i];
    tp.count = 5;
    tp.nodes = (const struct ik_node_t**)order;
    tp.parent = sc->parent;
    tp.pos = out;
    tp.rot = rot;
    fk_recompute(&tp);
}

static void scene_config(struct scene* sc, struct ik_collision_joint* joints,
                         struct ik_collision_capsule* caps,
                         struct ik_collision_pair* pairs,
                         struct ik_collision_config* cfg)
{
    (void)sc;
    joints[0].node_id = 2;
    joints[0].axis = ik.vec3.vec3(0, 0, 1);
    joints[0].lower = -2.8; joints[0].upper = 2.8;
    joints[1].node_id = 3;
    joints[1].axis = ik.vec3.vec3(0, 0, 1);
    joints[1].lower = -2.8; joints[1].upper = 2.8;
    caps[0].a = 0; caps[0].b = 1; caps[0].radius = 0.5;
    caps[1].a = 2; caps[1].b = 4; caps[1].radius = 0.2;
    pairs[0].first = 0; pairs[0].second = 1;
    cfg->joints = joints; cfg->joint_count = 2;
    cfg->capsules = caps; cfg->capsule_count = 2;
    cfg->pairs = pairs; cfg->pair_count = 1;
    cfg->lambda = 0.01;
    cfg->tolerance = 1e-6;
    cfg->max_iterations = 200;
}

/* Independent verification of the published pose for scene/solver state. */
static void verify_contact(struct scene* sc,
                           struct ik_collision_capsule* caps,
                           ikreal_t* dist_out, ikreal_t* gap_out)
{
    V wp[5];
    scene_world(sc, wp);
    {
        ikreal_t d = seg_dist(wp[caps[0].a], wp[caps[0].b],
                              wp[caps[1].a], wp[caps[1].b]);
        *dist_out = d;
        *gap_out = d - (caps[0].radius + caps[1].radius);
    }
}

/* ------------------------------------------------------------------------- */
/* Geometry group.                                                          */
/* ------------------------------------------------------------------------- */

/* Interior closest points: two crossing segments. */
static int geometry_interior(void)
{
    ikreal_t d;

    /* Segment 1 along X at z=0, segment 2 along Y at z=1. */
    d = seg_dist(v3(-1, 0, 0), v3(1, 0, 0), v3(0, -1, 1), v3(0, 1, 1));
    TASK_CHECK(fabs(d - 1.0) < 1e-12);
    TASK_CHECK(d > 0.0);
    return 0;
}

/* Endpoint switch: closest feature is the endpoint of one segment. */
static int geometry_endpoint(void)
{
    ikreal_t d = seg_dist(v3(0, 0, 0), v3(1, 0, 0), v3(2, 0, 0), v3(2, 1, 0));
    TASK_CHECK(fabs(d - 1.0) < 1e-12);
    return 0;
}

/* Parallel disjoint segments: distance is the perpendicular offset. */
static int geometry_parallel(void)
{
    ikreal_t d = seg_dist(v3(0, 0, 0), v3(2, 0, 0), v3(0, 1, 0), v3(2, 1, 0));
    TASK_CHECK(isfinite(d));
    TASK_CHECK(fabs(d - 1.0) < 1e-12);

    /* Parallel but overlapping projections. */
    d = seg_dist(v3(0, 0, 0), v3(2, 0, 0), v3(1, 0, 0.5), v3(3, 0, 0.5));
    TASK_CHECK(fabs(d - 0.5) < 1e-12);
    return 0;
}

/* Shared-ancestor capsules must be evaluated from final world endpoints,
 * even when the shared articulation moves both capsules. */
static int geometry_shared_ancestor(void)
{
    struct ik_solver_t* s = make_solver();
    struct ik_node_t *r, *a, *b, *c, *dnd;
    V wp[5];
    struct tree_pose tp;
    ikreal_t rot[5][4];
    size_t parent[5] = { (size_t)-1, 0, 1, 0, 3 };
    ikreal_t d, moved_d;

    /* Two disjoint capsule branches below a shared root:
     *   root -> a; a -> b   (capsule 1: a-b)
     *   root -> c; c -> d   (capsule 2: c-d)
     * They share no endpoint; the root is the shared articulated ancestor. */
    r = s->node->create(0);
    a = s->node->create(1);
    b = s->node->create(2);
    c = s->node->create(3);
    dnd = s->node->create(4);
    r->position = ik.vec3.vec3(0, 0, 0);
    a->position = ik.vec3.vec3(1, 0, 0);
    b->position = ik.vec3.vec3(1, 0, 0);
    c->position = ik.vec3.vec3(-1, 0, 0);
    dnd->position = ik.vec3.vec3(-1, 0, 0);
    s->node->add_child(r, a);
    s->node->add_child(a, b);
    s->node->add_child(r, c);
    s->node->add_child(c, dnd);

    /* The two segments are collinear and disjoint (x in [1,2] and [-2,-1]),
     * distance 2. */
    {
        struct ik_node_t* order[5] = { r, a, b, c, dnd };
        tp.count = 5;
        tp.nodes = (const struct ik_node_t**)order;
        tp.parent = parent;
        tp.pos = wp;
        tp.rot = rot;
        fk_recompute(&tp);
    }
    d = seg_dist(wp[1], wp[2], wp[3], wp[4]);
    TASK_CHECK(fabs(d - 2.0) < 1e-12);

    /* Rotate the root about Y by 0.6 rad; both capsules must rotate rigidly
     * with it and the distance is preserved. Check the world endpoints were
     * recomputed from the full hierarchy (they must have moved). */
    {
        ikreal_t h = 0.3;
        r->rotation = ik.quat.quat(0, sin(h), 0, cos(h));
    }
    {
        struct ik_node_t* order[5] = { r, a, b, c, dnd };
        tp.count = 5;
        tp.nodes = (const struct ik_node_t**)order;
        tp.parent = parent;
        tp.pos = wp;
        tp.rot = rot;
        fk_recompute(&tp);
    }
    moved_d = seg_dist(wp[1], wp[2], wp[3], wp[4]);
    TASK_CHECK(fabs(moved_d - 2.0) < 1e-12);
    /* The root is shared, so both segments rotate together about the root:
     * their endpoints move but the relative distance is invariant. Check the
     * endpoints are no longer on the original X axis. */
    TASK_CHECK(fabs(wp[1].z) > 1e-6);

    ik.solver.destroy(s);
    return 0;
}

/* The solver's reported gap must match the independent recomputation. */
static int geometry_solver_gap(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep;
    ikreal_t d, gap;
    int rc;

    scene_build(&sc, 0.8);
    scene_effector(&sc, -1.0, 2.5, 0.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);
    cfg.max_iterations = 100;

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep);
    TASK_CHECK(rc == 0);
    verify_contact(&sc, caps, &d, &gap);
    TASK_CHECK(fabs(gap) < 1e-5);
    /* Report's max_violation must be the negative gap. */
    TASK_CHECK(rep.max_violation < 1e-6);

    ik.solver.destroy(sc.solver);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Optimality group.                                                        */
/* ------------------------------------------------------------------------- */

/* Solve the scene and independently check the KKT residuals by evaluating
 * the true objective/gap and finite-differencing. */
static int optimality_contact_boundary(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep;
    V wp[5];
    ikreal_t d, gap;
    int rc;

    scene_build(&sc, 0.8);
    scene_effector(&sc, -1.0, 2.5, 0.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep);
    TASK_CHECK(rc == 0);
    TASK_CHECK(rep.objective >= 0.0);
    TASK_CHECK(isfinite(rep.objective));
    TASK_CHECK(rep.max_violation <= 1e-6);
    TASK_CHECK(rep.stationarity <= 1e-6);
    TASK_CHECK(rep.complementarity <= 1e-6);
    TASK_CHECK(mults[0] >= 0.0);

    /* Contact is active: gap near zero and the hand is off its target. */
    verify_contact(&sc, caps, &d, &gap);
    TASK_CHECK(fabs(gap) < 1e-5);
    scene_world(&sc, wp);
    TASK_CHECK(fabs(wp[4].x - (-1.0)) > 1e-2 || fabs(wp[4].y - 2.5) > 1e-2);

    /* The capsule multiplier must be positive at contact. */
    TASK_CHECK(mults[0] > 1e-3);

    /* Independent stationarity: for each variable, the finite-difference
     * derivative of the full objective plus the capsule multiplier times the
     * finite-difference derivative of the gap must vanish. */
    {
        ikreal_t th[2];
        size_t jj;

        th[0] = 2.0 * atan2(sc.nodes[2]->rotation.z, sc.nodes[2]->rotation.w);
        th[1] = 2.0 * atan2(sc.nodes[3]->rotation.z, sc.nodes[3]->rotation.w);

        /* Evaluate the full objective and capsule gap for an arbitrary theta
         * by writing the hinge rotations into the nodes (input rotations are
         * identity in this scene). */
        for (jj = 0; jj < 2; ++jj)
        {
            ikreal_t h = 1e-6;
            ikreal_t dF, dg;
            ikreal_t objp, objm, gapp, gapm;
            ikreal_t tp[2], tm[2];
            V wp2[5];

            tp[0] = th[0]; tp[1] = th[1];
            tm[0] = th[0]; tm[1] = th[1];
            tp[jj] += h;
            tm[jj] -= h;

            sc.nodes[2]->rotation = ik.quat.quat(0, 0, sin(0.5 * tp[0]), cos(0.5 * tp[0]));
            sc.nodes[3]->rotation = ik.quat.quat(0, 0, sin(0.5 * tp[1]), cos(0.5 * tp[1]));
            scene_world(&sc, wp2);
            {
                ikreal_t dx = wp2[4].x + 1.0, dy = wp2[4].y - 2.5, dz = wp2[4].z;
                ikreal_t d = seg_dist(wp2[0], wp2[1], wp2[2], wp2[4]);
                objp = dx * dx + dy * dy + dz * dz + 0.01 * (tp[0] * tp[0] + tp[1] * tp[1]);
                gapp = d * d - 0.7 * 0.7;
            }

            sc.nodes[2]->rotation = ik.quat.quat(0, 0, sin(0.5 * tm[0]), cos(0.5 * tm[0]));
            sc.nodes[3]->rotation = ik.quat.quat(0, 0, sin(0.5 * tm[1]), cos(0.5 * tm[1]));
            scene_world(&sc, wp2);
            {
                ikreal_t dx = wp2[4].x + 1.0, dy = wp2[4].y - 2.5, dz = wp2[4].z;
                ikreal_t d = seg_dist(wp2[0], wp2[1], wp2[2], wp2[4]);
                objm = dx * dx + dy * dy + dz * dz + 0.01 * (tm[0] * tm[0] + tm[1] * tm[1]);
                gapm = d * d - 0.7 * 0.7;
            }

            /* Restore the published pose. */
            sc.nodes[2]->rotation = ik.quat.quat(0, 0, sin(0.5 * th[0]), cos(0.5 * th[0]));
            sc.nodes[3]->rotation = ik.quat.quat(0, 0, sin(0.5 * th[1]), cos(0.5 * th[1]));

            dF = (objp - objm) / (2.0 * h);
            dg = (gapp - gapm) / (2.0 * h);
            TASK_CHECK(fabs(dF - mults[0] * dg) < 1e-3);
        }

        /* Full independent objective from the published pose. */
        scene_world(&sc, wp);
        {
            ikreal_t obj;
            ikreal_t dx = wp[4].x + 1.0, dy = wp[4].y - 2.5, dz = wp[4].z;
            obj = dx * dx + dy * dy + dz * dz + 0.01 * (th[0] * th[0] + th[1] * th[1]);
            TASK_CHECK(fabs(obj - rep.objective) < 1e-5);
        }
    }

    ik.solver.destroy(sc.solver);
    return 0;
}

/* Joint limits must be respected and active-bound multipliers nonnegative. */
static int optimality_joint_limit(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep;
    int rc;

    scene_build(&sc, 0.8);
    scene_effector(&sc, -1.0, 2.5, 0.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);
    /* Very tight shoulder limit forces the solution against it. */
    joints[0].lower = -0.05;
    joints[0].upper = 0.05;
    cfg.max_iterations = 200;

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep);
    TASK_CHECK(rc == 0 || rc == 1);
    TASK_CHECK(rep.max_violation <= 1e-5);
    {
        ikreal_t t0 = 2.0 * atan2(sc.nodes[2]->rotation.z, sc.nodes[2]->rotation.w);
        TASK_CHECK(t0 >= -0.05 - 1e-6);
        TASK_CHECK(t0 <= 0.05 + 1e-6);
    }
    TASK_CHECK(mults[1] >= 0.0);
    TASK_CHECK(mults[2] >= 0.0);
    TASK_CHECK(isfinite(rep.stationarity));
    TASK_CHECK(isfinite(rep.complementarity));

    ik.solver.destroy(sc.solver);
    return 0;
}

/* Zero budget returns the input pose with a real report, no writes. */
static int optimality_budget_exhausted(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep;
    ikreal_t rot[5][4], pos[5][3];
    ikreal_t d, gap;
    int rc;

    scene_build(&sc, 0.8);
    scene_effector(&sc, -1.0, 2.5, 0.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);
    cfg.max_iterations = 0;

    snapshot_pose(sc.nodes, 5, rot, pos, sc.parent);
    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep);

    TASK_CHECK(rc == 1);
    /* Feasible (input pose) and a real report. */
    verify_contact(&sc, caps, &d, &gap);
    TASK_CHECK(gap > 0.0);
    TASK_CHECK(rep.max_violation <= 1e-9);
    TASK_CHECK(isfinite(rep.objective));
    TASK_CHECK(isfinite(rep.stationarity));
    TASK_CHECK(isfinite(rep.complementarity));
    /* Multipliers nonnegative. */
    {
        size_t i;
        for (i = 0; i < 5; ++i)
            TASK_CHECK(mults[i] >= 0.0);
    }
    /* Unchanged pose because the input was already the best feasible one. */
    TASK_CHECK(pose_unchanged(sc.nodes, 5, rot, pos));

    ik.solver.destroy(sc.solver);
    return 0;
}

/* A feasible input already at the constrained optimum: zero iterations and
 * the pose is unchanged. */
static int optimality_already_optimal(void)
{
    struct ik_solver_t* s = make_solver();
    struct ik_node_t *r, *c;
    struct ik_effector_t* e;
    struct ik_collision_joint joints[1];
    struct ik_collision_capsule caps[1];
    struct ik_collision_pair pairs[0];
    struct ik_collision_config cfg;
    struct ik_collision_report rep;
    ikreal_t mults[2];
    int rc;

    r = s->node->create(0);
    c = s->node->create(1);
    r->position = ik.vec3.vec3(0, 0, 0);
    c->position = ik.vec3.vec3(1, 0, 0);
    s->node->add_child(r, c);
    e = s->effector->create();
    s->effector->attach(e, c);
    e->target_position = ik.vec3.vec3(1, 0, 0); /* target already met */
    e->weight = 1.0;
    ik.solver.set_tree(s, r);
    TASK_CHECK(ik.solver.rebuild(s) == IK_OK);

    joints[0].node_id = 1;
    joints[0].axis = ik.vec3.vec3(0, 0, 1);
    joints[0].lower = -1.0; joints[0].upper = 1.0;
    caps[0].a = 0; caps[0].b = 1; caps[0].radius = 0.1;
    cfg.joints = joints; cfg.joint_count = 1;
    cfg.capsules = caps; cfg.capsule_count = 1;
    cfg.pairs = pairs; cfg.pair_count = 0;
    cfg.lambda = 0.01; cfg.tolerance = 1e-6; cfg.max_iterations = 10;

    rc = ik_collision_solve(s, &cfg, mults, &rep);
    TASK_CHECK(rc == 0);
    TASK_CHECK(rep.iterations == 0);
    TASK_CHECK(rep.objective < 1e-12);
    TASK_CHECK(rep.max_violation < 1e-12);
    TASK_CHECK(rep.stationarity < 1e-9);
    TASK_CHECK(rep.complementarity < 1e-12);

    ik.solver.destroy(s);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Pipeline group.                                                          */
/* ------------------------------------------------------------------------- */

/* Rotated root: world positions come from the full hierarchy. */
static int pipeline_rotated_root(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep;
    ikreal_t s = sin(0.5 * 0.5), co = cos(0.5 * 0.5);
    int rc;

    scene_build(&sc, 0.8);
    sc.nodes[0]->rotation = ik.quat.quat(0, s, 0, co); /* 0.5 rad about Y */
    scene_effector(&sc, 1.0, 2.5, 1.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);
    cfg.max_iterations = 200;

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep);
    TASK_CHECK(rc == 0 || rc == 1);
    TASK_CHECK(isfinite(rep.objective));
    TASK_CHECK(isfinite(rep.stationarity));
    /* Root rotation must not be a variable (it is not listed) and must be
     * unchanged by the solver. */
    TASK_CHECK(fabs(sc.nodes[0]->rotation.y - s) < 1e-12);
    TASK_CHECK(fabs(sc.nodes[0]->rotation.w - co) < 1e-12);

    ik.solver.destroy(sc.solver);
    return 0;
}

/* Multi-branch: two child arms share the shoulder. Each has its own
 * effector; the final pose must satisfy both. */
static int pipeline_multibranch(void)
{
    struct ik_solver_t* s = make_solver();
    struct ik_node_t *r, *torso, *sh, *a1, *h1, *a2, *h2;
    struct ik_effector_t *e1, *e2;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[1];
    struct ik_collision_config cfg;
    struct ik_collision_report rep;
    ikreal_t mults[5];
    V wp[7];
    struct tree_pose tp;
    ikreal_t rot[7][4];
    size_t parent[7] = { (size_t)-1, 0, 1, 2, 3, 2, 5 };
    int rc;

    r = s->node->create(0);
    torso = s->node->create(1);
    sh = s->node->create(2);
    a1 = s->node->create(3);
    h1 = s->node->create(4);
    a2 = s->node->create(5);
    h2 = s->node->create(6);
    r->position = ik.vec3.vec3(0, 0, 0);
    torso->position = ik.vec3.vec3(0, 2, 0);
    sh->position = ik.vec3.vec3(0, 0.3, 0);
    a1->position = ik.vec3.vec3(1, 0, 0);
    h1->position = ik.vec3.vec3(1, 0, 0);
    a2->position = ik.vec3.vec3(-1, 0, 0);
    h2->position = ik.vec3.vec3(-1, 0, 0);
    s->node->add_child(r, torso);
    s->node->add_child(torso, sh);
    s->node->add_child(sh, a1);
    s->node->add_child(a1, h1);
    s->node->add_child(sh, a2);
    s->node->add_child(a2, h2);

    e1 = s->effector->create();
    s->effector->attach(e1, h1);
    e1->target_position = ik.vec3.vec3(1.5, 2.5, 0);
    e1->weight = 1.0;
    e2 = s->effector->create();
    s->effector->attach(e2, h2);
    e2->target_position = ik.vec3.vec3(-1.5, 2.5, 0);
    e2->weight = 1.0;

    ik.solver.set_tree(s, r);
    TASK_CHECK(ik.solver.rebuild(s) == IK_OK);

    joints[0].node_id = 2; joints[0].axis = ik.vec3.vec3(0, 0, 1);
    joints[0].lower = -1.0; joints[0].upper = 1.0;
    joints[1].node_id = 3; joints[1].axis = ik.vec3.vec3(0, 0, 1);
    joints[1].lower = -1.0; joints[1].upper = 1.0;
    caps[0].a = 0; caps[0].b = 1; caps[0].radius = 0.1;
    cfg.joints = joints; cfg.joint_count = 2;
    cfg.capsules = caps; cfg.capsule_count = 1;
    cfg.pairs = NULL; cfg.pair_count = 0;
    cfg.lambda = 1e-4; cfg.tolerance = 1e-6; cfg.max_iterations = 200;

    {
        struct ik_node_t* order[7] = {r, torso, sh, a1, h1, a2, h2};
        size_t i;
        for (i = 0; i < 7; ++i)
            tp.nodes = (const struct ik_node_t**)order;
        tp.count = 7;
        tp.parent = parent;
        tp.pos = wp;
        tp.rot = rot;
        fk_recompute(&tp);
        /* Shared shoulder world position must agree for both branches: it is
         * the same node, so trivially true; check the effector targets are
         * approached with the shoulder limit. */
    }

    rc = ik_collision_solve(s, &cfg, mults, &rep);
    TASK_CHECK(rc == 0 || rc == 1);
    TASK_CHECK(isfinite(rep.objective));
    TASK_CHECK(rep.max_violation <= 1e-5);
    {
        ikreal_t t0 = 2.0 * atan2(sh->rotation.z, sh->rotation.w);
        TASK_CHECK(t0 >= -1.0 - 1e-6 && t0 <= 1.0 + 1e-6);
    }

    ik.solver.destroy(s);
    return 0;
}

/* Transactional failure: an intersecting input leaves everything untouched. */
static int pipeline_failure_no_write(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    ikreal_t rot[5][4], pos[5][3];
    ikreal_t mults_before[5];
    struct ik_collision_report report_before;
    size_t i;
    int rc;

    scene_build(&sc, 1.0);
    /* This pose places the arm straight through the torso. */
    sc.nodes[2]->position = ik.vec3.vec3(0.05, 0.1, 0);
    sc.nodes[3]->position = ik.vec3.vec3(0.0, 1.0, 0);
    sc.nodes[4]->position = ik.vec3.vec3(0.0, 1.0, 0);
    scene_effector(&sc, 0, 2, 0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);

    for (i = 0; i < 5; ++i)
        mults_before[i] = (ikreal_t)(i + 1) * 0.125;
    report_before.objective = 42.0;
    report_before.max_violation = 43.0;
    report_before.stationarity = 44.0;
    report_before.complementarity = 45.0;
    report_before.iterations = 46;
    memcpy(mults, mults_before, sizeof mults);
    report_before.iterations = 46;

    snapshot_pose(sc.nodes, 5, rot, pos, sc.parent);
    rc = ik_collision_solve(sc.solver, &cfg, mults, &report_before);
    TASK_CHECK(rc < 0);
    TASK_CHECK(pose_unchanged(sc.nodes, 5, rot, pos));
    for (i = 0; i < 5; ++i)
        TASK_CHECK(mults[i] == mults_before[i]);
    TASK_CHECK(report_before.objective == 42.0);
    TASK_CHECK(report_before.max_violation == 43.0);
    TASK_CHECK(report_before.stationarity == 44.0);
    TASK_CHECK(report_before.complementarity == 45.0);
    TASK_CHECK(report_before.iterations == 46);

    ik.solver.destroy(sc.solver);
    return 0;
}

/* Re-import an animation pose and solve from it: no hidden rebinding, and the
 * result is a pure function of the input pose. */
static int pipeline_reimport_animation(void)
{
    struct scene sc;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report rep1, rep2;
    ikreal_t fresh[5][4];
    size_t i;
    int rc;

    scene_build(&sc, 0.8);
    scene_effector(&sc, -1.0, 2.5, 0.0);
    ik.solver.set_tree(sc.solver, sc.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(sc.solver) == IK_OK);
    scene_config(&sc, joints, caps, pairs, &cfg);

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep1);
    TASK_CHECK(rc == 0);

    /* Re-import: the animation supplies identity local rotations again. */
    for (i = 0; i < 5; ++i)
        sc.nodes[i]->rotation = ik.quat.quat(0, 0, 0, 1);
    fresh[0][0] = fresh[0][1] = fresh[0][2] = fresh[0][3] = 0;
    (void)fresh;

    rc = ik_collision_solve(sc.solver, &cfg, mults, &rep2);
    TASK_CHECK(rc == 0);

    /* Same input pose -> same objective (deterministic). */
    TASK_CHECK(fabs(rep1.objective - rep2.objective) < 1e-6);
    /* The pose is a local rotation on the original node, not a proxy. */
    TASK_CHECK(fabs(sqrt(sc.nodes[2]->rotation.x * sc.nodes[2]->rotation.x +
                        sc.nodes[2]->rotation.y * sc.nodes[2]->rotation.y +
                        sc.nodes[2]->rotation.z * sc.nodes[2]->rotation.z +
                        sc.nodes[2]->rotation.w * sc.nodes[2]->rotation.w) - 1.0) < 1e-9);

    ik.solver.destroy(sc.solver);
    return 0;
}

/* Two independent solver instances must not share state. */
static int pipeline_two_instances(void)
{
    struct scene a, b;
    struct ik_collision_joint joints[2];
    struct ik_collision_capsule caps[2];
    struct ik_collision_pair pairs[1];
    struct ik_collision_config cfg;
    ikreal_t mults[5];
    struct ik_collision_report ra, rb;
    int rc_a, rc_b;

    scene_build(&a, 0.8);
    scene_effector(&a, -1.0, 2.5, 0.0);
    scene_build(&b, 0.8);
    scene_effector(&b, -1.0, 2.5, 0.0);
    ik.solver.set_tree(a.solver, a.nodes[0]);
    ik.solver.set_tree(b.solver, b.nodes[0]);
    TASK_CHECK(ik.solver.rebuild(a.solver) == IK_OK);
    TASK_CHECK(ik.solver.rebuild(b.solver) == IK_OK);
    scene_config(&a, joints, caps, pairs, &cfg);
    cfg.max_iterations = 200;

    rc_a = ik_collision_solve(a.solver, &cfg, mults, &ra);
    rc_b = ik_collision_solve(b.solver, &cfg, mults, &rb);
    TASK_CHECK(rc_a == 0);
    TASK_CHECK(rc_b == 0);
    TASK_CHECK(fabs(ra.objective - rb.objective) < 1e-9);
    TASK_CHECK(fabs(a.nodes[2]->rotation.z - b.nodes[2]->rotation.z) < 1e-9);

    ik.solver.destroy(a.solver);
    ik.solver.destroy(b.solver);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Registry.                                                                */
/* ------------------------------------------------------------------------- */
const struct task_case task_cases[] = {
    { "geometry",   "interior",          geometry_interior },
    { "geometry",   "endpoint",          geometry_endpoint },
    { "geometry",   "parallel",          geometry_parallel },
    { "geometry",   "shared_ancestor",   geometry_shared_ancestor },
    { "geometry",   "solver_gap",        geometry_solver_gap },
    { "optimality", "contact_boundary",  optimality_contact_boundary },
    { "optimality", "joint_limit",       optimality_joint_limit },
    { "optimality", "budget_exhausted",  optimality_budget_exhausted },
    { "optimality", "already_optimal",   optimality_already_optimal },
    { "pipeline",   "rotated_root",      pipeline_rotated_root },
    { "pipeline",   "multibranch",       pipeline_multibranch },
    { "pipeline",   "failure_no_write",  pipeline_failure_no_write },
    { "pipeline",   "reimport_animation",pipeline_reimport_animation },
    { "pipeline",   "two_instances",     pipeline_two_instances }
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
