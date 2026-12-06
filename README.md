libanim
=======

About
-----
Libanim is a C animation library, which can be used as a generic framework to
add keyframe interpolation tracks for any single-valued or 3-vector parameters,
or at a slightly higher level as a hierarchical PRS (position/rotation/scaling)
animation node framework for 3D graphics programs.

Version 2 of libanim dropped the dependency to libvmath, and instead carries a
copy of gph-cmath (https://github.com/jtsiomb/gph-cmath) internally. The API
has been reworked to avoid forcing a dependency to any math library to the user
program, relying on floats and float pointers instead, which can be aliased to
any kind contiguous `x,y,z` vector and `x,y,z,w` quaternion, or simple arrays
of floats. Matrix arguments are expected to be arrays of 16 contiguous floats,
in OpenGL-compatible order.

Programs written for earlier versions of libanim, and using the high-level PRS
interface in `anim.h` are not source-compatible, nor binary-compatible with
libanim 2. Though in practice the API changes are minor, and porting should be
straightforward. Programs using only the low-level keyframe tracks in `track.h`
are unaffected by these changes.

License
-------
Copyright (C) 2012-2024 John Tsiombikas <nuclear@member.fsf.org>

This program is free software. You may use, modify, and redistribute it under
the terms of the GNU Lesser General Public License v3 or (at your option), any
later version published by the Free Software Foundation. See COPYING and
COPYING.LESSER for details.

Usage
-----
libanim has two levels you can use: the low level keyframe tracks API in
`track.h`, and the high level animation node system in `anim.h`.

### Track interface
`track.h` is all about the basic "set keyframe", "evaluate at time t",
"interpolation/extrapolation" operations, and it works on single valued
keyframe tracks, just time/value pairs. The idea is that to
animate a position, you'd have a higher level abstraction which sets keyframes
to three tracks (xyz), and evaluate those three tracks to figure out the
position at time t. 

#### Quaternions
The above works great for position and scale, but rotation quaternions need
special interpolation (slerp). This used to be handled by the higher level
interface initially, but since the node animation interface is not always
appropriate for all projects, and it's useful to be able to use the low level
interface only, version 2.0 adds `anm_get_quat` which takes 4 tracks, treats
them as representing a rotation quaternion over time, and interpolates
accordingly using slerp.

### Animation node interface
Initially this was supposed to be "the" API for this library, but over time it
became apparent that it contains abstractions which the application *might*
want to handle by itself, and have them integrated with the rest of its scene
management. So it doesn't necessarilly fit into every application.

This interface is centered around the `anm_node` structure. `anm_node`
represents a hierarchical transformation node which can be part of a 3D object.
Calling `anm_set_position`, `anm_set_rotation` and so on, automatically sets
keyframes to the "default animation" used by that node (you can have multiple
animations and switch/blend between them). And then you can just call
`anm_get_matrix` for a specific time, which will evaluate all 10 tracks for
that time, combine position/rotation/scaling, and give you back a matrix. The
matrix will be cached, so if you call multiple times for the same time, it
won't have to be re-evaluated. If it's a child node, it will recurse up,
evaluate its parent, and combine that matrix too. There is also a
`anm_get_node_matrix` function, if you don't want to take hierarchy into
account.

The animation node interface is pretty useful for a wide range of applications,
but if it doesn't fit your design, just ignore it altogether and use the low
level track API directly (`track.h`).

### Independent transition sequences (`timeline.h`)

The legacy high-level `anm_transition()` interface keeps only two animation
slots and advances its own state while it is queried: once a transition has
run past its end the active slot is switched and the old source can no longer
be re-queried. That makes it awkward for a scrubbed timeline with repeated,
possibly overlapping interruptions.

The optional `timeline.h` API adds an independent, arbitrarily seekable
**transition sequence** for a fixed node subtree. It is implemented in
`src/timeline.c`, uses only C99, the standard library and the bundled
cgmath, and needs no GLUT or other dependency.

```c
struct anm_timeline *tl = anm_timeline_create(root, initial_animation,
                                              initial_offset);
struct anm_timeline_event ev[] = {
    { /*start*/ 200, /*duration*/ 1000, /*offset*/ 0, /*animation*/ 1 },
    { 900, 1500, 0, 2 }
};
anm_timeline_replace(tl, ev, 2);          /* copies and replaces the table */

struct anm_timeline_kinematics km;
anm_timeline_get_kinematics(tl, node, 500, +1, &km);
anm_timeline_destroy(tl);                  /* NULL is safe */
```

* `anm_timeline_create(root, initial_animation, initial_offset)` borrows
  `root` and every descendant (never siblings or ancestors outside the
  subtree). `initial_animation` is the F0 source, sampled at
  `time - initial_offset`. It returns `NULL` if `root` is `NULL`, any node is
  already owned by another timeline, a node lacks the initial animation, a
  legacy high-level auto-transition (`anm_transition`) is armed on any
  attached node, or a referenced track uses an unsupported mode/layout.
* `anm_timeline_replace()` copies the event array (at most 256 events;
  `count == 0` clears the sequence, `events` may be `NULL` then) and
  atomically replaces the old table after fully validating it. On any
  validation or allocation failure the previous table and evaluation
  caches remain usable; later mutation of the caller's array never affects
  the sequence. Events must have strictly increasing `start`,
  `0 <= duration <= 10^9`, and `|start|`, `|offset|` (and the create
  `initial_offset`) must not exceed `10^9` milliseconds. Every event
  animation index must be valid and supported on **all** attached nodes.
* `anm_timeline_get_kinematics()` fills local `position[3]`,
  `rotation[4]` (x,y,z,w), `scale[3]`, per-second
  `linear_velocity[3]`, `angular_velocity[3]` (parent frame, satisfying
  `q_dot = 0.5*(omega,0)*q`), `scale_velocity[3]`, the full column-major
  `world[16]` matrix and its analytic `world_derivative[16]`. `side` is
  `-1`/`+1` and selects the left/right limit at exact keyframe, weight and
  transition knots; the legacy getters always use the right limit (`+1`).
  Invalid `side`, a node that does not belong to the timeline, `NULL`
  arguments or allocation failure return `-1` and leave `*out` unchanged.

Evaluation is a pure fold over the copied table:

```
F0(t) = PRS(initial_animation @ t - initial_offset)
Fi(t) = blend(Fi-1(t), animation[event.i].PRS @ t - event.offset,
              w_i(t) = clamp((t - start_i) / duration_i, 0, 1))
```

Position and scale are linearly blended; rotation is blended layer by
layer with shortest-arc slerp (never a weighted sum of quaternion
components). A zero `duration` is an instant hard cut at `start`. Every
source layer is re-sampled at the absolute query time, so an interrupted
source is **not** frozen and is not replayed: its own keyframes and blends
keep evolving with absolute time and are mixed into the new action. The
motion output differentiates both active slerp endpoints, every layer's old
expression and the weight analytically (no finite differences or
pre-baked poses), then propagates the local derivatives through the pivot
sandwich and the non-uniform-scale parent chain with the matrix product
rule. Event/attachment storage is `O(events + nodes)`; keyframes are not
copied and no blend history tree is expanded.

While a timeline is attached, `anm_get_node_position/rotation/scaling()`,
`anm_get_node_matrix()`, `anm_get_matrix()`/`anm_get_inv_matrix()` and
`anm_eval()` on the borrowed subtree all consume the same timeline result
(the matrix caches are invalidated on create/replace/destroy). The timeline
never calls the legacy active-animation/offset/transition mutators, so the
legacy slots, offsets, mix weight and keyframe curves are untouched;
`anm_timeline_destroy()` detaches the subtree and the original monotone
playback path is fully restored (including cached matrices). Two disjoint
subtrees may each host their own timeline and do not affect each other.
The node tree, topology and animation key data must stay alive and
unmodified for the lifetime of the timeline (the intended use is a static
rig whose sequences are replaced at runtime).

Supported track subset for timeline-referenced animations: scalar position
and scale tracks with `ANM_INTERP_LINEAR` and `ANM_EXTRAP_CLAMP`; rotation
as four tracks whose key times are synchronized across x/y/z/w (or all four
empty, in which case the track default constants are used); unit
quaternions and positive scales. Other interpolators/extrapolators and
desynchronized rotation key layouts are rejected at create/replace. Only
single-threaded use is supported, matching the default non-thread-safe
build of libanim.

The CPU-only example `example/timeline-cpu.c` builds a three-animation rig
with two overlapping transitions, sweeps forward, seeks backward past
completion and checks the final endpoint and a bound point; it prints
`TIMELINE_DEMO_OK` on success. The task checks live in `tests/timeline.c`
(registered through `task_cases`/`task_case_count` and driven by
`task_support/driver.c`).

#### ABI impact of the timeline addition

* New public header `src/timeline.h` and new production translation unit
  `src/timeline.c` (automatically picked up by `src/*.c` builds such as
  `task_support/build.sh` and the wildcard `Makefile.in`).
* `struct anm_node` in `src/anim.h` gains one pointer field,
  `struct anm_timeline *anm_timeline`, so the size/layout of
  `struct anm_node` changes. All applications and tests must be recompiled
  against the updated headers and relinked with the new library; there is
  no source-level change to the existing animation API.
* `anm_init_node()` now initializes `blend_dur` to `-1` (no armed
  transition) instead of leaving it zero; this only removes a
  division-by-zero ambiguity for nodes that were never configured with
  `anm_use_animation()`/`anm_transition()` and does not change documented
  behavior.
* When no timeline is attached (`anm_timeline` is `NULL` for every node),
  all legacy code paths behave exactly as before.

Build
-----
To build and install libanim on UNIX, run the usual:

    ./configure
    make
    make install

See `./configure --help` for a complete list of build-time options.

To cross-compile for windows with mingw-w64, try the following incantation:

    ./configure --prefix=/usr/i686-w64-mingw32
    make CC=i686-w64-mingw32-gcc AR=i686-w64-mingw32-ar sys=mingw
    make install sys=mingw
