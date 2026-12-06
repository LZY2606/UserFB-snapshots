# Paired Motion Matching

This repository contains a small Motion Matching baseline plus a paired
controller that keeps two characters holding a shared hand contact while
their motions are searched and played back together.

The new code lives in `paired_controller.h` / `paired_controller.cpp`.
The existing single-character `database_search` remains available and
unchanged in behaviour.

## Units

* Positions and bone lengths are in metres (the same units as the motion
  database).  Velocities are metres per second.
* Rotations are unit quaternions in `(w, x, y, z)` order.
* Time is in seconds.  `dt = 1/60` for the default playback; a zero `dt`
  initialises a transition from the existing pose without advancing.
* Feature normalisation uses `(feature - features_offset) / features_scale`,
  per feature dimension and per database.  A zero or non-finite scale makes
  the database invalid.
* Contact tolerances:
  * reach annulus: `[|upper - fore| + 1e-4, upper + fore - 1e-4]`
  * bend-direction projection ratio: at least `1e-4`
  * initial elbow branch agreement: normalised projection distance at most
    `2e-4`
  * IK/FK contact error: at most `2e-4`
* The bend direction must be finite and non-zero.

## Contact state

`paired_activate_contact` takes one shared world contact point, a fixed
world bend direction per arm, and the two characters' current global poses.
For each arm it:

1. requires a direct shoulder -> elbow -> wrist parent chain,
2. checks the shoulder-to-point distance lies in the reachable annulus,
3. projects the supplied bend direction onto the plane perpendicular to
   the shoulder-to-point vector and requires the projection ratio to be at
   least `1e-4`,
4. computes the initial elbow's same-plane projection and requires the
   normalised projections to agree within `2e-4`,
5. requires both hands to already be at the point within `2e-4`.

If any check fails the call returns false and the controller is untouched.
On success the two poses are imported into the controller's database-local
representation and the contact is active; the point stays fixed for the
duration of the contact.

## Joint search

Each character has its own database, query feature vector, published player
state and world root placement, with its own shoulder/elbow/wrist bone
indices.  Skeletons may differ.  Joint candidates are frame pairs `(i, j)`
with one frame from each database; both must have a next tick inside the
same range (so the last frame of a range is never a candidate).

The reported objective is

```
||FA(i) - qA||^2 + ||FB(j) - qB||^2
+ lambda * ||HA(i) - HB(j)||^2
+ mu     * ||VA(i) - VB(j)||^2
```

where `FA`, `FB` are normalised database features, `qA`, `qB` are normalised
queries, and `HA`, `HB` / `VA`, `VB` are the wrist world positions / world
velocities obtained from velocity forward kinematics after aligning each
candidate's root to that character's current world root.  Ties are broken
by ascending `(i, j)`.

A pair is feasible only if a real transition preview succeeds.  The preview
runs the same inertialisation and the same two-bone IK as committed playback,
then verifies with forward kinematics that both wrists reach the shared
point and that both arms remain within their reachable annulus with the
specified bend branch and an independent FK contact error at most `2e-4`.
A previewed pair is exactly the pair that a commit publishes.  Search never
changes either player state.

The acceleration structure is a Cartesian block hierarchy: 64-frame blocks,
then 16-frame blocks, then individual frames.  Each block stores normalised
feature extents and conservative wrist position/velocity boxes (root-space
boxes transformed conservatively into world space under the current root).
The block lower bound covers the full objective, so only pairs whose bound
cannot beat the best feasible cost are descended into; a full transition
preview runs only inside a leaf, and leaves are ordered by exact cost.
`paired_search_result` reports `node_visits` (block-pair bounds evaluated),
`pair_tests` (full transition previews executed) and the winning `cost`.
The search never enumerates the full Cartesian product; with two 2048-frame
clustered libraries `pair_tests` stays far below `1/32` of the total frame
pair count.

## Playback

`paired_commit` publishes both next states in one call; an invalid or
`no_pair` result publishes neither.  Each search step advances exactly one
`dt` from the published state (which already includes the previous IK
correction) with the same inertialisation as the single-character path, then
locks both wrists to the shared point with two-bone IK.  The IK solution
never translates the root or changes bone lengths.  At `dt = 0` the tick
reproduces the existing pose; if that pose already satisfies the contact,
the elbow branch is left exactly as it was.  The FK contact error after
playback is at most `2e-4`.

`paired_output_pose` and `paired_output_vertices` produce the real
forward-kinematic pose and linear-blend-skinned vertices after applying each
character's world root placement.  When no contact is active the single
character path (`database_search` plus the normal playback loop) can be used
directly.

## Checks and example

* `checks/paired.cpp` registers `search`, `contact` and `skinning` groups
  using `task_support/check.h` and `TASK_CHECK`.  It uses only C++17 and the
  standard library.  Reference wrist positions come from an independent
  matrix chain.
* `examples/paired.cpp` builds a small synthetic library, drives two
  characters through a handshake, writes a multi-frame `paired.svg` (skeleton
  and skinned outlines per frame) to the directory given on the command line
  and prints `PAIRED_EXAMPLE frames=... max_hand_distance=...`.
* `bash task_support/run.sh target` compiles and runs the checks, the example
  and the existing production baseline; the baseline prints
  `BASELINE_OK`.
