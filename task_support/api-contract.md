Public C11 declarations required in ik/collision.h (include ik/ik.h and stddef.h; C linkage for C++):

```c
struct ik_collision_joint { uint32_t node_id; ik_vec3_t axis; ikreal_t lower, upper; };
struct ik_collision_capsule { uint32_t a, b; ikreal_t radius; };
struct ik_collision_pair { size_t first, second; };
struct ik_collision_config {
 const struct ik_collision_joint *joints; size_t joint_count;
 const struct ik_collision_capsule *capsules; size_t capsule_count;
 const struct ik_collision_pair *pairs; size_t pair_count;
 ikreal_t lambda, tolerance; unsigned max_iterations;
};
struct ik_collision_report {
 ikreal_t objective, max_violation, stationarity, complementarity;
 unsigned iterations;
};
int ik_collision_solve(struct ik_solver_t *solver,
 const struct ik_collision_config *config,
 ikreal_t *multipliers, struct ik_collision_report *report);
```

`0` means converged, `1` iteration budget exhausted, negative means invalid input. Returned 0/1 publish finite feasible local pose, multipliers and report; negative changes none. multiplier storage size = pair_count+2*joint_count: pair order, then joint lower/upper interleaved. No buffers are retained. Zero counts allow null pointers. `max_iterations` may be zero. lambda and tolerance are finite positive; axes unit; root cannot be a variable; node IDs unique in tree, joints unique. Capsule endpoints distinct nodes with positive current segment length; pair indices distinct and in range, exact duplicate unordered pairs invalid. Segment lengths may change with intervening articulated joints; capsule geometry always uses final world endpoints. Caps on zero-length straight-line configurations must be rejected transactionally, including during trial steps. Unit local quaternions and finite translations only, no scale. All effectors have finite positions and weights in [0,1]; zero-weight effectors are omitted. Ordinary IK's blended `_actual_target` is not this objective. Existing constraints anywhere or IK_ENABLE_TARGET_ROTATIONS flag must be rejected. Empty joints/capsules/pairs are valid; require a nonempty rebuilt tree. Counts <=24/32/64 respectively. Input has theta=0, all limits contain zero; all pairs require squared distance-R² >0. Strict feasibility is checked before writing. A budget result can always return the initial feasible pose.

Let F=sum(w*|p-t|²)+lambda*sum(theta²), constraints g>=0: pairs d(segmentA,segmentB)²-(rA+rB)², bounds theta-lower and upper-theta. L=F-sum(mu*g), mu>=0. max_violation=max(0,max(-g)); stationarity=max|dL/dtheta|; complementarity=max|mu*g| (max over empty set=0). F and these three residuals must all be finite, multipliers nonnegative. Return 0 only if primal, stationarity and complementarity <=tolerance; no angular variables means stationarity=0. With no variables and one matching effector F=0, all residuals zero and iterations=0. Report final values independently of exit reason. No monotonic F requirement is imposed during constrained iterations, but best feasible accepted pose is returned on budget exhaustion. Tests use nondegenerate contact solutions away from coincident segment axes; disjoint parallel segments must remain finite. Local nonlinear stationary solutions only; no global optimum guarantee.
