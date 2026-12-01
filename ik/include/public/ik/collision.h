/*!
 * @file collision.h
 * @brief Optional self-collision aware inverse kinematics entry point.
 *
 * The solver implemented here solves a single nonlinear program: it
 * simultaneously minimises a weighted end effector position objective plus a
 * joint regularisation term, keeps user supplied joint hinge limits, and keeps
 * an explicitly enumerated set of bone capsules from penetrating each other.
 *
 * Unlike the ordinary FABRIK path, this is *not* a positional post-process:
 * effector positions, capsule gaps and joint limits are part of the same
 * joint-space solve. Results are written back to the original nodes as local
 * rotations, so the returned pose is always a real FK pose of the input tree.
 *
 * Public contract summary (see task_support/api-contract.md for the full
 * text):
 *  - The tree must already have been rebuilt (ik.solver.rebuild()).
 *  - Every joint variable is a rotation about a local hinge axis, applied on
 *    the right of the node's current local rotation:
 *        q_local(theta) = q_input * axis_angle(axis, theta)
 *  - Root node and every local translation are fixed. Local rotations of
 *    nodes not listed in the joint list are fixed as well.
 *  - Joint limits are [lower, upper] and must contain zero. The input pose is
 *    required to be strictly collision free.
 *  - Return 0 means all residuals reported in the report are within
 *    tolerance. Return 1 means the iteration budget was exhausted; the
 *    returned pose is then the best finite, feasible pose found so far.
 *    Negative return values mean invalid input or an infeasible initial pose;
 *    in that case the tree, the multiplier array, and the report are left
 *    untouched.
 *
 * Multiplier layout: multipliers[0 .. pair_count-1] correspond to the
 * capsule pairs in config order. multipliers[pair_count + 2*j] and
 * multipliers[pair_count + 2*j + 1] are the lower and upper bound multipliers
 * of joint j respectively. All multipliers are nonnegative.
 */
#ifndef IK_COLLISION_H
#define IK_COLLISION_H

#include "ik/ik.h"
#include <stddef.h>

C_BEGIN

/*!
 * @brief A scalar joint variable: right multiplication by an axis-angle
 * rotation about a hinge axis expressed in the node's local frame.
 */
struct ik_collision_joint
{
    uint32_t node_id;
    ik_vec3_t axis;              /*!< Unit length local hinge axis. */
    ikreal_t lower;              /*!< Lower angular limit, radians. <= 0. */
    ikreal_t upper;              /*!< Upper angular limit, radians. >= 0. */
};

/*!
 * @brief A capsule defined by the final world centre line (node a)-(node b)
 * and a positive radius. The centre line is not a fixed bone: both endpoints
 * are transformed by the final articulated pose.
 */
struct ik_collision_capsule
{
    uint32_t a, b;
    ikreal_t radius;
};

/*!
 * @brief Two capsule indices that must not penetrate.
 */
struct ik_collision_pair
{
    size_t first, second;
};

struct ik_collision_config
{
    const struct ik_collision_joint*   joints;        /*!< May be NULL if count==0. */
    size_t                             joint_count;   /*!< At most 24. */
    const struct ik_collision_capsule* capsules;      /*!< May be NULL if count==0. */
    size_t                             capsule_count; /*!< At most 32. */
    const struct ik_collision_pair*    pairs;         /*!< May be NULL if count==0. */
    size_t                             pair_count;    /*!< At most 64. */
    ikreal_t                           lambda;        /*!< Finite, > 0. */
    ikreal_t                           tolerance;     /*!< Finite, > 0. */
    unsigned                           max_iterations;/*!< May be zero. */
};

/*!
 * @brief Final residuals of the constrained solve. All values are always
 * filled in, independently of why the solve stopped.
 */
struct ik_collision_report
{
    ikreal_t objective;        /*!< F = sum(w*|p-t|^2) + lambda*sum(theta^2). */
    ikreal_t max_violation;    /*!< max(0, max(-g)) over all constraints. */
    ikreal_t stationarity;     /*!< max |dL/dtheta|. */
    ikreal_t complementarity;  /*!< max |mu*g| over all constraints. */
    unsigned iterations;       /*!< Number of outer iterations actually run. */
};

/*!
 * @brief Solves the collision constrained IK problem in place.
 *
 * @param[in,out] solver A solver whose tree has already been rebuilt.
 * @param[in] config Joints, capsules, pairs and solver parameters.
 * @param[out] multipliers Receives pair_count + 2*joint_count nonnegative
 * values. May be NULL when that count is zero.
 * @param[out] report Receives the final residuals. Must be non-NULL.
 *
 * @return 0 on convergence, 1 if the iteration budget was exhausted, negative
 * on invalid input or an already colliding / infeasible initial pose.
 */
IK_PUBLIC_API int
ik_collision_solve(struct ik_solver_t* solver,
                   const struct ik_collision_config* config,
                   ikreal_t* multipliers,
                   struct ik_collision_report* report);

C_END

#endif /* IK_COLLISION_H */
