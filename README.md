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

### Timeline: seekable transition sequences
The high level `anm_transition` interface only keeps two animation slots and
assumes monotonically increasing time, so once a transition has played past its
end you cannot query it again. `timeline.h` adds an independent transition
*sequence* layered on top of a node subtree, without changing any of the
existing playback interfaces.

A timeline is created with `anm_timeline_create(root, initial_animation,
initial_offset)` and borrows `root` and every descendant. For every attached
node the initial expression is the initial animation sampled at
`t - initial_offset`. You then install an event table with
`anm_timeline_replace`; each event starts a blend at an absolute time from the
accumulated source expression toward another animation (sampled at
`t - offset`). Events may overlap: when a transition is interrupted, its source
is not frozen — every earlier action and blend keeps evolving with absolute
time and is re-sampled at the query instant, so arbitrary forward, reverse and
repeated queries all return the same answer for a given time.

Blending is linear for translation and scale and shortest-arc slerp for
rotation (never a weighted sum of flattened quaternions). Only scalar
LINEAR/CLAMP tracks and four synchronized, unit-quaternion rotation tracks with
positive scale are currently supported; empty tracks evaluate to their default
constant, and unsupported interpolators, extrapolators, key layouts, relative
slerp angles (>= 2.8 rad), non-unit quaternions or non-positive scale make
`anm_timeline_create` fail. Events are capped at 256, their starts must be
strictly increasing, and all absolute times stay within +/-1e9 milliseconds.

`anm_timeline_get_kinematics` returns, for any owned node and either side limit
(`ANM_SIDE_LEFT`/`ANM_SIDE_RIGHT`) at a discontinuity, the local PRS, the per
second linear/angular/scale velocities (angular velocity is in the parent frame
and satisfies `q_dot = 0.5*(omega,0)*q`), and the world matrix together with its
analytic time derivative. All velocities are derived analytically through the
slerp endpoints, blend weights and the pivot / non-uniform-scale parent chain —
no finite differences or pre-baked samples are used. While a timeline is
attached the existing `anm_get_node_*`, matrix and `anm_eval` calls consume the
same timeline result; reads never mutate the legacy playback state, and
`anm_timeline_destroy` restores every node's prior active slots, offsets, mix
and blend curve exactly. Two disjoint subtrees may each own their own timeline.
Only the single-threaded configuration is supported.

#### Lifetime and ABI
The timeline is an additive module: new files `src/timeline.h`, `src/timeline.c`
(plus the private `src/timeline_internal.h`). The public `anm_node` and track
structures are untouched, no legacy function signature changes, and the
pre-existing monotonic playback API behaves identically when no timeline is
attached. The only in-tree change to existing code is that the node
position/rotation/scaling getters consult an attached timeline first, so an
application that never creates one sees no behavioral change. New code links
the same library; there is no new dependency beyond the C99 standard library and
the bundled cgmath. A headless, window-free demonstration lives in
`example/timeline-cpu.c`.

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
