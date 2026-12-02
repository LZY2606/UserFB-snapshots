Provide C++17 types in namespace SA in SkeletalAnimation/Balance.h, using fixed GLM and standard library:
```cpp
struct BalanceJoint { unsigned bone; glm::dvec3 axis; double lower,upper,stiffness; };
struct BalanceMass { unsigned bone; glm::dvec3 local; double mass; };
struct BalanceContact { unsigned bone; glm::dvec3 local,anchor,normal,tangentU,tangentV; double friction; };
struct BalanceConfig {
 std::vector<BalanceJoint> joints; std::vector<BalanceMass> masses;
 std::vector<BalanceContact> contacts;
 glm::dmat4 objectToWorld;
 glm::dvec3 gravity;
 double forceWeight,tolerance; unsigned maxIterations;
};
struct BalanceResult {
 std::vector<double> angles;
 std::vector<glm::dvec3> forces;
 std::vector<double> equalityMultipliers,inequalityMultipliers;
 glm::dvec3 worldCenterOfMass;
 double objective,equalityInf,violationInf,stationarityInf,complementarityInf;
 unsigned iterations;
};
```
Add public `bool UpdateBalanced(double seconds,const BalanceConfig&,BalanceResult&);` to SkeletalModel. Forward declarations in SkeletalModel.h are sufficient; define implementation in Balance.cpp. No persistent configuration is required. Share existing production channel selection/TR interpolation, FK and CPU skinning between old and new entry (do not copy a second player).

seconds finite 0..30, sampled at fmod(seconds*TicksPerSecond,Duration). On success set the ordinary animation time to this sampled time, so Update(0) restores its uncorrected animation; failure preserves previous time, all FinalTransformation and visible mesh buffers, and all result fields. Do not copy pointer-owning SkeletalModel by default copy. Core NodeTransform, OffsetMatrix, topology, vertex/normal data and keys remain unchanged. Single mesh only, bone0 unique root, all bones reachable and acyclic, children arrays may refer to any order. Unique bone/channel names, valid finite rigid bind/globalInverse/offset matrices and unit animation quaternions. Missing channels use bind local TR. Valid single-key channels time0; multi-key strict times from0 to positive Duration, positive finite TicksPerSecond; sample and shortest-arc SLERP semantics remain those of the fixed dependency. Nonnegative finite skin weights sum1 per vertex; normal and vertex buffers valid. No scale. Limits contain zero, axes unit, stiffness and forceWeight positive; joints unique, any bone including root may be an angular variable. New API angles are radians, regardless of legacy GLM degree conventions. All other scalars/vectors finite, tolerance positive, gravity nonzero, masses strictly positive, at least1 mass and1 contact. <=16 joints,32 masses,8 contacts. Contact friction strictly positive; normal,tangentU,tangentV orthonormal with cross(tangentU,tangentV)=normal. objectToWorld finite rigid. maxIterations may be zero; an already stationary input may succeed then, otherwise return false. false includes invalid or nonconverged, not a claim of proven physical infeasibility.

Sample animation local q_i,t_i. Correct q_i'=q_i*Exp(axis_i*theta_i), unchanged translation, theta0 for nonvariables. Propagate G_i; model M_i=globalInverse*G_i, world W_i=objectToWorld*M_i. Mass c_k=W_b*local, total mass M, center=sum(m*c)/M. Contact actual p_j=W_b*local, force f_j in world. Hard equalities in this exact order: p_j-anchor_j (xyz for each contact), sum(f_j)+M*gravity (xyz), sum(anchor_j cross f_j)+sum(c_k cross (m_k*gravity)) (xyz, moment about world origin). Hard g>=0 inequalities in this order: each joint theta-lower,upper-theta; each contact fn,friction*fn-fu,friction*fn+fu,friction*fn-fv,friction*fn+fv, where fn=normal dot f,fu=tangentU dot f,fv=tangentV dot f. Thus force is unilateral with a four-sided friction pyramid, no independent contact torques. Fixed anchors constrain the same actual FK as the moment equation. Unknown vector z=(all theta,all contact force xyz). F=sum(stiffness*theta²)+forceWeight*sum(|f|²). L=F+lambda dot h-mu dot g. Result multiplier lengths=3*contact_count+6 and2*joint_count+5*contact_count, mu>=0. equalityInf=max|h|; violationInf=max(0,max(-g)); stationarityInf=max|dL/dz|; complementarityInf=max|mu*g|. All finite and <=tolerance for success. Any local KKT solution accepted, no global guarantee. All reported constraints/cost are recomputed after pose quantization to the float matrices consumed by production skinning; tests use tolerances compatible with this. angles and force solves may use double.

Publish FinalTransformation=M_i*OffsetMatrix, run real TransformVertices; objectToWorld is for constraints/report and does not multiply stored model-space vertices. A no-joint root at identity, one unit mass at origin, one contact at origin with normal(0,1,0),u(1,0,0),v(0,0,-1),friction1,gravity(0,-10,0),forceWeight1 has unique force(0,10,0), center0, cost100, inequality multipliers0; equality multipliers force block(0,-20,0), the others may be any finite values consistent with stationarity. The fixed caller checks this normal case and actual palette/skin. Multi-joint tests must independently reconstruct all constraints and finite-difference KKT, not just test this degenerate case. Failure and maxIterations handling require explicit test cases with feasible nonstationary inputs. Nonlinear solver may use restoration/trust region/line search; no prescribed algorithm.
