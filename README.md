# eely - Skeletal animation library

eely is a skeletal animation library written in C++.

It aims to provide engine-agnostic skeletal animation functionality as well as tools needed to import, view, modify, and debug animation-related data, such as skeletons, clips, animation graphs, etc.

It also serves as an educational project and a place where different implementations and features can be experimented with and benchmarked.

## Functionality

The current version includes:
* Importing skeletons and animation clips from FBX files
* Clip compression. This can be done either using [ACL](https://github.com/nfrechette/acl) library or with eely's fixed size compression that is optimized for forward playback
* Playing clips
* Layering animations with different masks
* Animation graphs. Graphs describe the logic of how a final pose is calculated and consist of nodes that perform different operations such as playing a single clip, combining clips, blending poses with different weights, running state machines, and others

### Event clock for state machines

The runtime state machine advances time on an explicit event clock instead of applying one `dt` to the whole graph. A `play(dt, params, pose)` call is split into exact segments at phase breakpoints and transition boundaries, so the result no longer depends on how the timeline is chunked into calls (one advance and arbitrary splits agree within the `1e-4` pose scale; no fixed-step approximation is used).

The rules implemented for the forward-playback path are:

* A phase condition triggers at the real moment the state phase first reaches its breakpoint inside the traversed interval. Several edges satisfying at the same moment are selected in the original array order.
* The source pose is sampled at that event moment and frozen (the existing frozen-fade save/restore/blend definition is kept). The destination action starts at phase zero and keeps playing for the time consumed by the transition.
* When a transition ends, the destination state keeps the phase/time it accumulated; the remaining `dt` continues and is used to check the destination's outgoing edges. Breakpoints the destination already crossed while transitioning are checked immediately at transition end, starting the next transition on the current pose (the clock never jumps back to a past breakpoint to capture a source).
* At the beginning of every `play` call the current phase is checked first, so a parameter that only satisfies a transition later starts it on the current pose. Parameters are fixed for the duration of one `play` call.
* A single call can cross multiple states, transitions and state-machine cycles. Zero-duration transitions are hard cuts; zero-duration edges are guaranteed not to form cycles.
* The first `play` is the existing initialization and does not consume `dt`; afterwards `dt == 0` re-evaluates the current clock without advancing time.

Supported scope of the new clock: the graph root is a state machine; each state pose is a clip or a plain tree of blend/sum nodes; `dt` is a finite non-negative value; transitions are non-reversible. The legacy synchronized graph path, plain clip/blend/sum playback, the cooked asset format and shared cooked projects (multiple players stay independent) remain compatible.

`examples/event_time.cpp` is a windowless demo that cooks a three-state action chain with non-commutative parent/child rotations and compares one advance against unequal step sequences; it prints `EVENT_TIME_DEMO_OK` on success. `tests/event_time.cpp` registers `boundaries`, `chains` and `pipeline` cases through `task_support/check.h` (no `main`). Run the whole task verification with:

```sh
bash task_support/run.sh target
```

It rebuilds every core production translation unit, runs the fixed production consumer, the event-time test harness and the example, and keeps the normal state-path regression.

Work in progress:
* Inverse kinematics with joint constraints

## Examples

All examples use Mixamo resources for importing animation clips and skeletons. For simplicity, all resources are imported and cooked when an application starts (this includes importing FBX files and building animation graphs). Another way would be to cook resources offline and then load eely's project file.

Examples that use animation graphs also can visualize them, to show their structure and runtime state.

### Playing clip

This example shows how to play a single clip imported from an FBX file.

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/00_clip/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/00_clip/capture.gif" width=70%>
</a>
</details>

### Blending

This example shows how to blend multiple animations based on provided parameters.

There are 5 clips in total: walking, jogging, running, crouch walking and crouch running. Their blending is controlled by two parameters: movement speed [1.0 = walking, 2.0 = jogging, 3.0 = running] and crouching [0.0 = standing, 1.0 = crouching]. These parameters are controlled by the app and are fed into an animation graph.

This example also demonstrates phase synchronization between blended movement clips to avoid foot sliding.

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/01_blend/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/01_blend/capture.gif" width=70%>
</a>
</details>

### Additive animations

This example shows how to apply additive animation on top of another pose.

There are 5 clips in total: walking, jogging, running, looking at -45 degrees (additive), and looking at +45 degrees (additive). The result pose is controlled by two parameters: movement speed [1.0 = walking, 2.0 = jogging, 3.0 = running] and look angle [in degrees, from -45.0 to +45.0].

Additive clips are precomputed and use skeleton masks to layer out every joint except the upper-body joints.

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/02_additive/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/02_additive/capture.gif" width=70%>
</a>
</details>

### Simple state machine

This example shows how to make a simple state machine within an animation graph.

There are two states, each playing a single clip: idle and taunt. Taunt is played on request and then the state machine moves back to idle.

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/03_state_machine_simple/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/03_state_machine_simple/capture.gif" width=70%>
</a>
</details>

### Complex state machine

This example shows a bigger state machine that includes nested state machines, more transitions with more complex conditions for them, as well as states that choose a random clip on each iteration.

There are 4 states in the state machine:
* Idle - single clip
* Blocking with a shield - this state runs a nested state machine underneath:
  * Begin blocking - raise a shield, single clip
  * Idle blocking - idle with a shield raised, single clip
* Slashing with a sword - there are two slashing animations, the state chooses one of them at random on each iteration
* Casting a spell - there are two casting animations, the state chooses one of them at random on each iteration

The animation graph is controlled by a single parameter: current character state. This parameter is then used by state transitions.

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/04_state_machine_complex/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/04_state_machine_complex/capture.gif" width=70%>
</a>
</details>

### Inverse kinematics

This example app has two modes:
* IK mode - work in progress
* Constraints mode - joint limits are visualized and can be played with by rotating joints and seeing both constrained and unconstrained version

<details>
<summary>GIF</summary>
<a href="https://github.com/skiriushichev/eely/blob/master/examples/05_ik/capture.gif">
<img src="https://github.com/skiriushichev/eely/blob/master/examples/05_ik/capture.gif" width=70%>
</a>
</details>

## Building

Requirements:
* Windows
* CMake 3.23+
* FBX SDK

Just open the CMake project in Visual Studio or generate via `cmake -G`.

## License

See [LICENSE](https://github.com/skiriushichev/eely/blob/master/LICENSE)