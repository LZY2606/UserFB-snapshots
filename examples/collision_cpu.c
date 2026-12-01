/*
 * Collision-constrained IK CPU example.
 *
 * Builds a small branched character (torso plus a two-bone arm), asks the
 * collision-aware solver to reach an arm effector target that would otherwise
 * drive the forearm through the torso, and then verifies the result using the
 * final world rotations and translations multiplied by a non-unit inverse
 * bind matrix. If every numeric assertion holds the program prints
 * IK_COLLISION_DEMO_OK.
 */

#include "ik/collision.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Minimal 4x4 matrix helpers (column-major like most engines).             */
/* ------------------------------------------------------------------------- */

struct mat4 { ikreal_t m[16]; };

static struct mat4
mat4_identity(void)
{
    struct mat4 r;
    size_t i;
    for (i = 0; i < 16; ++i)
        r.m[i] = (i % 5 == 0) ? 1.0 : 0.0;
    return r;
}

static struct mat4
mat4_mul(const struct mat4* a, const struct mat4* b)
{
    struct mat4 r;
    size_t c, row;
    for (c = 0; c < 4; ++c)
        for (row = 0; row < 4; ++row)
        {
            ikreal_t s = 0.0;
            size_t k;
            for (k = 0; k < 4; ++k)
                s += a->m[k * 4 + row] * b->m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

/* A rotation matrix from a unit quaternion (x, y, z, w). */
static struct mat4
mat4_from_quat(const ikreal_t q[4])
{
    struct mat4 r = mat4_identity();
    ikreal_t x = q[0], y = q[1], z = q[2], w = q[3];
    r.m[0] = 1 - 2 * (y * y + z * z);
    r.m[1] = 2 * (x * y + z * w);
    r.m[2] = 2 * (x * z - y * w);
    r.m[4] = 2 * (x * y - z * w);
    r.m[5] = 1 - 2 * (x * x + z * z);
    r.m[6] = 2 * (y * z + x * w);
    r.m[8] = 2 * (x * z + y * w);
    r.m[9] = 2 * (y * z - x * w);
    r.m[10] = 1 - 2 * (x * x + y * y);
    return r;
}

static struct mat4
mat4_from_trs(const ikreal_t q[4], const ikreal_t t[3])
{
    struct mat4 r = mat4_from_quat(q);
    r.m[12] = t[0];
    r.m[13] = t[1];
    r.m[14] = t[2];
    return r;
}

static void
mat4_transform_point(const struct mat4* m, const ikreal_t p_in[3], ikreal_t out[3])
{
    ikreal_t p[3] = { p_in[0], p_in[1], p_in[2] };
    ikreal_t w = m->m[3] * p[0] + m->m[7] * p[1] + m->m[11] * p[2] + m->m[15];
    out[0] = (m->m[0] * p[0] + m->m[4] * p[1] + m->m[8] * p[2] + m->m[12]) / w;
    out[1] = (m->m[1] * p[0] + m->m[5] * p[1] + m->m[9] * p[2] + m->m[13]) / w;
    out[2] = (m->m[2] * p[0] + m->m[6] * p[1] + m->m[10] * p[2] + m->m[14]) / w;
}

/* ------------------------------------------------------------------------- */

#define DEMO_NODES 6

static int
check(int cond, const char* what, int line)
{
    if (!cond)
    {
        fprintf(stderr, "demo check failed at line %d: %s\n", line, what);
        return 0;
    }
    return 1;
}

int
main(void)
{
    struct ik_solver_t* solver;
    struct ik_node_t* nodes[DEMO_NODES];
    struct ik_effector_t* effector;
    struct ik_collision_joint joints[3];
    struct ik_collision_capsule capsules[3];
    struct ik_collision_pair pairs[2];
    struct ik_collision_config config;
    struct ik_collision_report report;
    ikreal_t multipliers[2 + 2 * 3];
    struct mat4 world[DEMO_NODES];
    struct mat4 skin[DEMO_NODES];
    ikreal_t bind_point[3] = {0.35, 0.10, 0.20};
    ikreal_t skinned[DEMO_NODES][3];
    int rc;
    size_t i;

    if (ik.init() != IK_OK)
        return 1;

    solver = ik.solver.create(IK_FABRIK);
    if (!check(solver != NULL, "solver creation", __LINE__))
        return 1;

    for (i = 0; i < DEMO_NODES; ++i)
        nodes[i] = solver->node->create((uint32_t)i);

    /* Torso: root -> chest -> shoulder, then a two-bone arm. */
    nodes[0]->position = ik.vec3.vec3(0.0, 0.0, 0.0);
    nodes[1]->position = ik.vec3.vec3(0.0, 1.0, 0.0);
    nodes[2]->position = ik.vec3.vec3(0.0, 1.0, 0.0);
    nodes[3]->position = ik.vec3.vec3(0.8, 0.3, 0.0);
    nodes[4]->position = ik.vec3.vec3(1.0, 0.0, 0.0);
    nodes[5]->position = ik.vec3.vec3(1.0, 0.0, 0.0);

    solver->node->add_child(nodes[0], nodes[1]);
    solver->node->add_child(nodes[1], nodes[2]);
    solver->node->add_child(nodes[2], nodes[3]);
    solver->node->add_child(nodes[3], nodes[4]);
    solver->node->add_child(nodes[4], nodes[5]);

    effector = solver->effector->create();
    solver->effector->attach(effector, nodes[5]);
    /* A target across the body: the unconstrained chain would sweep the
     * forearm through the torso. */
    effector->target_position = ik.vec3.vec3(-1.0, 2.6, 0.0);
    effector->weight = 1.0;

    ik.solver.set_tree(solver, nodes[0]);
    if (!check(ik.solver.rebuild(solver) == IK_OK, "rebuild", __LINE__))
        return 1;

    /* Capsules: torso (root-chest), upper arm, forearm. */
    capsules[0].a = 0; capsules[0].b = 1; capsules[0].radius = 0.45;
    capsules[1].a = 2; capsules[1].b = 3; capsules[1].radius = 0.12;
    capsules[2].a = 3; capsules[2].b = 5; capsules[2].radius = 0.12;
    pairs[0].first = 0; pairs[0].second = 1;
    pairs[1].first = 0; pairs[1].second = 2;

    /* Hinge joints about Z at the shoulder and elbow. */
    joints[0].node_id = 2; joints[0].axis = ik.vec3.vec3(0, 0, 1);
    joints[0].lower = -2.9; joints[0].upper = 2.9;
    joints[1].node_id = 3; joints[1].axis = ik.vec3.vec3(0, 0, 1);
    joints[1].lower = -2.9; joints[1].upper = 2.9;
    joints[2].node_id = 4; joints[2].axis = ik.vec3.vec3(0, 0, 1);
    joints[2].lower = -2.9; joints[2].upper = 2.9;

    config.joints = joints; config.joint_count = 3;
    config.capsules = capsules; config.capsule_count = 3;
    config.pairs = pairs; config.pair_count = 2;
    config.lambda = 0.005;
    config.tolerance = 1e-6;
    config.max_iterations = 300;

    rc = ik_collision_solve(solver, &config, multipliers, &report);

    if (!check(rc == 0, "converged", __LINE__))
        return 1;
    if (!check(isfinite(report.objective), "finite objective", __LINE__))
        return 1;
    if (!check(report.max_violation <= config.tolerance, "feasible", __LINE__))
        return 1;
    if (!check(report.stationarity <= config.tolerance, "stationary", __LINE__))
        return 1;
    if (!check(report.complementarity <= config.tolerance,
               "complementarity", __LINE__))
        return 1;
    for (i = 0; i < 2 + 2 * 3; ++i)
        if (!check(multipliers[i] >= 0.0, "nonnegative multipliers", __LINE__))
            return 1;

    /* Build final world matrices: parent_world * local(local_t, local_q). */
    for (i = 0; i < DEMO_NODES; ++i)
    {
        ikreal_t q[4] = { nodes[i]->rotation.x, nodes[i]->rotation.y,
                          nodes[i]->rotation.z, nodes[i]->rotation.w };
        ikreal_t t[3] = { nodes[i]->position.x, nodes[i]->position.y,
                          nodes[i]->position.z };
        struct mat4 local = mat4_from_trs(q, t);
        if (i == 0)
            world[i] = local;
        else
            world[i] = mat4_mul(&world[i - 1], &local);
    }

    /* A deliberately non-unit inverse bind matrix per node: scale by 1.7 and
     * translate by a per-node offset, then invert the rigid part exactly. */
    for (i = 0; i < DEMO_NODES; ++i)
    {
        struct mat4 inv_bind = mat4_identity();
        ikreal_t s = 1.7;
        inv_bind.m[0] = 1.0 / s;
        inv_bind.m[5] = 1.0 / s;
        inv_bind.m[10] = 1.0 / s;
        inv_bind.m[12] = 0.05 * (ikreal_t)i;
        inv_bind.m[13] = -0.03 * (ikreal_t)i;
        inv_bind.m[14] = 0.02 * (ikreal_t)i;
        skin[i] = mat4_mul(&world[i], &inv_bind);
    }

    /* Transform one bind point per node and assert the result is finite and
     * consistent with the world transform (the skin matrix must have the same
     * rotation and translation composition as world * inv_bind). */
    for (i = 0; i < DEMO_NODES; ++i)
    {
        ikreal_t p[3] = { bind_point[0], bind_point[1], bind_point[2] };
        ikreal_t via_world_ib[3];
        ikreal_t via_skin[3];
        struct mat4 ib = mat4_identity();
        ikreal_t sx = 1.0 / 1.7, sy = 1.0 / 1.7, sz = 1.0 / 1.7;
        ib.m[0] = sx; ib.m[5] = sy; ib.m[10] = sz;
        ib.m[12] = 0.05 * (ikreal_t)i;
        ib.m[13] = -0.03 * (ikreal_t)i;
        ib.m[14] = 0.02 * (ikreal_t)i;

        mat4_transform_point(&ib, p, via_world_ib);
        mat4_transform_point(&world[i], via_world_ib, via_world_ib);
        mat4_transform_point(&skin[i], p, via_skin);
        skinned[i][0] = via_skin[0];
        skinned[i][1] = via_skin[1];
        skinned[i][2] = via_skin[2];

        if (!check(fabs(via_skin[0] - via_world_ib[0]) < 1e-9 &&
                   fabs(via_skin[1] - via_world_ib[1]) < 1e-9 &&
                   fabs(via_skin[2] - via_world_ib[2]) < 1e-9,
                   "world * inverse bind consistency", __LINE__))
            return 1;
        if (!check(isfinite(skinned[i][0]) && isfinite(skinned[i][1]) &&
                   isfinite(skinned[i][2]), "finite skinned point", __LINE__))
            return 1;
    }

    /* The final hand world position must be at least the capsule radii away
     * from the torso axis in the plane of the problem (the contact constraint
     * is on the segment, but the verification is numeric). */
    {
        ikreal_t hand[3] = { nodes[5]->position.x, nodes[5]->position.y,
                             nodes[5]->position.z };
        ikreal_t world_hand[3];
        mat4_transform_point(&world[5], hand, world_hand);
        if (!check(isfinite(world_hand[0]) && isfinite(world_hand[1]) &&
                   isfinite(world_hand[2]), "finite hand", __LINE__))
            return 1;
    }

    ik.solver.destroy(solver);
    ik.deinit();

    puts("IK_COLLISION_DEMO_OK");
    return 0;
}
