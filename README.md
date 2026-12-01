Inverse Kinematics Library
==========================

An implementation of the FABRIK solver. Specialized 2-bone and 1-bone solvers are also included.

[See the wiki page for details on how to use it](https://github.com/TheComet/ik/wiki)

Building
--------

You can build the project as follows using the default settings:
```sh
mkdir build && cd build
cmake ../
make -j8
make install
```

For a detailed list of all of the build options, [see the wiki page](https://github.com/TheComet/ik/wiki)
On POSIX systems, you can enable malloc()/free() wrappers with ```-DIK_MEMORY_DEBUGGING=ON``` and you can further enable memory backtraces with ```-DIK_MEMORY_BACKTRACE=ON```.

Unit tests and benchmarks are also included, those can be enabled with ```-DIK_TESTS=ON``` and ```-DIK_BENCHMARKS=ON```, respectively.

Overview
--------

IK  (Inverse kinematics)  can  be  useful  in  many  situations  ranging  from
procedural animation to small adjustments of animation. Simply put, IK is used
when you want to position the tips of a  hierarchichal  structure  at  a known
location and need to calculate all  of  the  rotations of the parent joints to
achieve this.

Here is an example of foot placement being adjusted according to inclination.

[Click to see image](https://i.imgur.com/OswlUDa.gif)

Here is another example of the paw of a dog  being  placed at a location using
IK.

![](https://cdn-standard2.discourse.org/uploads/urho3d/original/1X/a498777dc3a834d3aefd19aea937dffd27edf33c.gif)

Supported features are
  + Solving arbitrary trees (including disjoint trees) with any number of end effectors.
  + Matching target rotations as well as target positions.
  + Calculation of joint rotations, useful for skinned characters.
  + Specifying chain length for each effector.
  + Conversion between local and global space.
  + Weighted end effectors to facilitate transitioning between the solved and initial transforms.
  + Nlerp of weighted end effectors to make transitioning look more natural.
  + Logging.
  + Dumping trees to DOT format.

Features being worked on are
  + Weighted segments.
  + Joint constraints and constraint callbacks.
  + Bone skipping.
  + Mass/Spring/Damper solver.
  
All  of the code was written in C89 and has no dependencies other than  the  C
standard  library.  Memory  debugging  facilities are in place to track memory
leaks.  On  linux,  backtraces can be generated to the respective malloc() and
free() calls.

Example usage
-------------

Here is a minimal working example that probably satisfies your needs.

```cpp
#include <ik/ik.h>

int main()
{
    /* Create a solver using the FABRIK algorithm */
    struct ik_solver_t* solver = ik.solver.create(IK_FABRIK);

    /* Create a simple 3-bone structure */
    struct ik_node_t* root = solver->node->create(0);
    struct ik_node_t* child1 = solver->node->create_child(1, root);
    struct ik_node_t* child2 = solver->node->create_child(2, child1);
    struct ik_node_t* child3 = solver->node->create_child(3, child2);

    /* Set node positions in local space so they form a straight line in the Y direction*/
    child1->position = ik.vec3.vec3(0, 10, 0);
    child2->position = ik.vec3.vec3(0, 10, 0);
    child3->position = ik.vec3.vec3(0, 10, 0);

    /* Attach an effector at the end */
    struct ik_effector_t* eff = solver->effector->create();
    solver->effector->attach(eff, child3);

    /* set the target position of the effector to be somewhere within range */
    eff->target_position = ik.vec3.vec3(2, -3, 5);

    /* We want to calculate rotations as well as positions */
    solver->flags |= IK_ENABLE_TARGET_ROTATIONS;

    /* Assign our tree to the solver, rebuild data and calculate solution */
    ik.solver.set_tree(solver, root);
    ik.solver.rebuild_data(solver);
    ik.solver.solve(solver);
}
```

[See the wiki page for details on how to use it](https://github.com/TheComet/ik/wiki)

Collision-constrained IK
------------------------

`ik/collision.h` exposes an optional solver entry point that treats
inter-bone self-collision as a hard constraint in the same joint solve as the
end-effector objective. It is not FABRIK followed by a collision push-out: the
effector positions, the capsule gaps and the joint limits are all part of one
nonlinear program.

```c
#include "ik/collision.h"

/* Capsules are world-space centre lines defined by two nodes plus a radius;
 * both endpoints move with the final articulated pose. */
struct ik_collision_capsule capsules[2] = {
    { 0, 1, 0.5 },   /* torso */
    { 2, 4, 0.2 }    /* arm   */
};
struct ik_collision_pair pairs[1] = { { 0, 1 } };

/* Each joint variable is a hinge angle applied on the right of the node's
 * input local rotation: q_local = q_input * axis_angle(axis, theta). */
struct ik_collision_joint joints[2] = {
    { 2, {{0, 0, 1}}, -2.8, 2.8 },
    { 3, {{0, 0, 1}}, -2.8, 2.8 }
};

struct ik_collision_config config = {
    joints, 2, capsules, 2, pairs, 1,
    0.01,    /* lambda: weight of the sum(theta^2) regulariser */
    1e-6,    /* tolerance on every reported residual */
    200      /* max_iterations */
};

ikreal_t multipliers[1 + 2 * 2];
struct ik_collision_report report;
int rc = ik_collision_solve(solver, &config, multipliers, &report);
```

The tree must already be rebuilt. The root node and all local translations are
fixed; local rotations of nodes not listed as joints are fixed. All limits
must contain zero, and the input pose must be strictly collision free. Existing
constraints anywhere, or `IK_ENABLE_TARGET_ROTATIONS`, are rejected.

**Minimised objective.** `F(theta) = sum_e weight_e * |p_e - target_e|^2 +
lambda * sum_j theta_j^2`, where `p_e` comes from a full forward-kinematics
pass. Constraints are `g_p = d(segA, segB)^2 - (rA + rB)^2 >= 0` for each pair
(with `d` the true distance between the two closed segments) and
`lower_j <= theta_j <= upper_j`.

**Output.** Results are written back to the original nodes as local rotations,
so the pose is always a real FK pose of the skinned tree. Nothing else is
stored, so re-solving after re-importing an animation starts from that
animation pose with no hidden rebinding. `multipliers` receives
`pair_count + 2 * joint_count` values in this order: all pairs first, then the
lower/upper bound multiplier of joint 0, then of joint 1, and so on. All
multipliers are nonnegative.

**Report and termination.** `report.objective` is `F`; `max_violation` is
`max(0, max(-g))` over pairs and bounds; `stationarity` is `max |dL/dtheta|`
with `L = F - sum mu_k g_k`; `complementarity` is `max |mu_k g_k|`. The solver
returns `0` only when primal, stationarity and complementarity residuals are
all within `tolerance`, else `1` if the iteration budget ran out. On budget
exhaustion it returns the best finite, strictly feasible pose found, with a
report describing that pose; it never folds penetration into a soft penalty.
Invalid input or an initially intersecting pose returns a negative value and
leaves the tree, the multiplier array and the report untouched. Counts are
limited to 24 joints, 32 capsules and 64 pairs; no state is retained between
calls.

Run the regression tests with `bash task_support/run.sh target`, and see
`examples/collision_cpu.c` for an end-to-end sample that also transforms bind
points with the final world transforms times a non-unit inverse bind matrix.


