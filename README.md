# Path Tracer

Simple monte carlo path tracer in C++.

## Features
 - Mesh Rendering
 - Obj Model Import
 - Textures (PNG only at the moment)
 - Simple naive KD tree for meshes.
 - Diffuse, specular, and emission material types
 
## Compiling and Running
Requires cmake and OpenMP for multithreading.

Compile:
```
$ mkdir build
$ cd build
$ cmake ..
$ make
```
Run:
```
$ ./pathtracer <number of samples>
```
This will render the Stanford Dragon scene which is included.
Take a look at src/main.cpp to see how to create a scene and import objs.

## Sample Images
![Dabrovic Sponza](doc/example_renders/sponza.png?raw=true "Dabrovic Sponza")

Dabrovic Sponza - http://hdri.cgtechniques.com/~sponza/files/


![Stanford Dragon](doc/example_renders/dragon.png?raw=true "Stanford Dragon")

Stanford Dragon - http://graphics.stanford.edu/data/3Dscanrep


![Stanford Lucy](doc/example_renders/lucy.png?raw=true "Stanford Lucy")

Stanford Lucy  - http://graphics.stanford.edu/data/3Dscanrep

![Cornell Box](doc/example_renders/cornell.png?raw=true "Cornell Box")

## Markov two-phase fog

The renderer can place a fog made of **two randomly mixed materials** inside an
axis-aligned box.  The phase along a ray is propagated with a continuous-time
**Markov approximation** instead of averaging the two extinction coefficients
into one Beer law.  The implementation is self-contained in
`src/markov_medium.h/.cpp` (the kernel) and `src/markov_transport.h/.cpp`
(the Scene/Renderer integration); geometry still goes through
`Scene::intersect` and the original `Sphere`/`Mesh`, and `DIFF`/`SPEC`
continuation still uses `Material::get_reflected_ray`.  No second scene graph
is created.

### Model

Phase `i ∈ {0,1}` has scalar extinction `sigma_i ≥ 0`, RGB albedo
`a_i ∈ [0,1]` and Henyey–Greenstein parameter `-0.9 ≤ g_i ≤ 0.9`.  Phase
switches per unit world length at rates `k01` (0→1) and `k10` (1→0), with
`k01 + k10 > 0`.  For a conditional row phase mass `q`, advancing a distance
`s` gives the un-normalised surviving mass

```
m(s) = q · exp(A s),
A = [ [-sigma0 - k01,  k01        ],
      [  k10,          -sigma1 - k10] ]
S(s) = sum_i m_i(s)
```

The first-collision density at distance `s` in phase `i` is `m_i(s) sigma_i`
and the total CDF is `F(s) = 1 - S(s)`; the free path is obtained by inverting
`S(t) = 1 - u` (bisection + Newton polish, CDF back-substitution error
`≤ 1e-9`).  At a collision the phase is drawn from the two densities at `t`
with `v`; throughput is multiplied by **only** the selected phase albedo and
the outgoing direction is sampled from that phase's HG distribution (positive
`g` scatters forward along the incoming direction).  The matrix exponential is
evaluated in closed form from the eigenvalues with stable near-degenerate and
repeated-eigenvalue branches (absolute matrix error `≤ 1e-10`, composition
satisfies the semigroup law to round-off).  No finite-length micro-stepping,
voxelised random phase fields or independent phase re-draws are used.

Phase state rules:

* First entry into the box from outside (and a camera starting inside) uses
  the stationary distribution `pi = (k10, k01) / (k01 + k10)`.
* Crossing an invisible box boundary leaves the box and discards the phase.
* A flight that reaches an entity without collision returns the normalised
  posterior `m/S`; the surface reflection/direction change continues with that
  posterior (never reset to `pi`).
* A volume collision makes the posterior the selected phase unit vector.
* The survival decision is already encoded by the CDF inversion; the path
  weight is **not** multiplied by `S` again.

Volume collisions, real surface events and invisible box boundaries are
separate; a phase switch is never counted as scattering and never consumes a
bounce/event slot.

### Public interface

`src/markov_medium.h`:

```cpp
struct MediumPhase { double sigma; Vec albedo; double g; };
using PhaseMass = std::array<double, 2>;
struct MarkovFlight { bool collision; double distance; unsigned phase;
                      PhaseMass posterior; };   // phase == 2 on escape

class MarkovMedium {
public:
    MarkovMedium(MediumPhase phase0, MediumPhase phase1, double k01, double k10);
    PhaseMass stationary() const;                                   // pi
    PhaseMass propagate(double distance, PhaseMass mass) const;    // q exp(A s), no normalisation
    MarkovFlight sampleFlight(double maxDistance, PhaseMass q,
                              double u, double v) const;           // q sums to 1, 0<u,v<1
};
```

`propagate` accepts non-negative masses with sum `≤ 1` and never normalises.
`sampleFlight` throws `std::invalid_argument` for illegal parameters; an
escape returns `distance == maxDistance`, `phase == 2` and the normalised
`m/S` posterior (a sample landing exactly on the finite window end is an
escape).  The constructor validates every parameter and throws on invalid
values.

`src/markov_transport.h` adds:

```cpp
struct MarkovBox { Vec lo, hi; };                       // each axis strictly positive
struct MarkovPointLight { Vec position; double intensity; }; // intensity/r^2
struct MarkovStats {
    uint64_t collisions[2];                             // per-phase volume collisions
    uint64_t surfaceEvents;
    uint64_t shadowQueries;
    uint64_t posteriorUpdates;
};                                                      // all counters zero by default
```

`Scene` gains (configuration is fully validated before replacement, so a
failed `set_markov_medium` keeps the previous configuration):

```cpp
void Scene::set_markov_medium(const MarkovBox& box,
        std::shared_ptr<const MarkovMedium> medium,
        const std::vector<MarkovPointLight>& lights,
        unsigned maxEvents);                            // 1..128
void Scene::clear_markov_medium();
void Scene::reset_markov_stats();
const MarkovStats& Scene::markov_stats() const;
```

### Transport semantics in `Scene::trace_ray` / `Renderer::render`

* The ray is unit direction; the Markov flight window is the world-length
  distance to the nearer of the closest real entity (`Scene::intersect`) and
  the box exit.  Exact distance ties are resolved in favour of the surface.
* One real volume **or** surface event consumes one of `maxEvents`; there is
  no Russian roulette in Markov mode — the finite event count is the defined
  truncated integral.  The event at the budget limit is still shaded
  (direct light / EMIT) but no continuation is traced.
* `DIFF` surfaces and volume events receive explicit point-light lighting:
  `intensity / r²`, surfaces multiply the real material reflectance and
  `cos/π`, volume events multiply the normalised HG phase value.
* Each light casts a finite shadow ray to the light; any real `Scene` object
  between the shading point and the light occludes it.  The medium
  transmittance along the shadow segment is the same kernel's `S`, propagated
  from the current posterior (volume unit vector / carried `m/S`) or from `pi`
  at a box entry from outside.
* Point lights have no hit-able area and are never counted as EMIT; original
  `EMIT` materials are accumulated only when a real continuation/hit reaches
  them.  The pixel is never multiplied by a fog colour.
* Markov mode runs the render loop single-threaded; the original OpenMP
  parallel entry point is unchanged for the legacy mode.  With mode disabled
  (or with both `sigma == 0` and an empty light list) the original recursive
  tracer is used verbatim, preserving colours and the `erand48` successor
  stream.  Flight samples use `erand48` clamped to `[2^-48, 1-2^-48]`.

### Tests and example

* `task_tests/markov.cpp` defines the `kernel`, `flights` and `transport`
  case groups consumed by `task_support/driver.c` (via `TASK_CHECK` and
  `task_cases`/`task_case_count`; it defines no `main`).  It cross-checks the
  matrix exponential and the joint collision CDF/phase frequencies against an
  independent long-double scaling-and-squaring reference and quadrature,
  includes a strong-contrast demonstration that average-sigma Beer and
  per-segment `pi` reset are biased (CDF gaps ≈ 0.44/0.46), and covers on a
  real `Scene`/`Renderer`: surface posterior carry across a direction change
  (with an event recorder), multiple volume events, exact event budgets,
  unoccluded/occluded point lighting, EMIT attribution, configuration
  validation and rollback, and inert-mode legacy/RNG equivalence.
  Randomised checks state their sample size and binomial error basis in
  `NOTE` lines.
* `examples/markov.cpp <output-dir>` builds a real scene with the two-phase
  medium and point lights and drives the real `Renderer` to write
  `markov.png` (linear values clamped for the PNG) and `markov.csv` (per-pixel
  linear observations plus the recorded `volume`/`surface` phase events and
  posterior masses).

Run the whole prescribed acceptance (forces compilation of both new headers
with `-include`, links both new sources, runs the fixed API consumer, all
three test groups and the example, and finally the original production
baseline):

```
$ bash task_support/run.sh target
```

The target log must contain `GROUP kernel|flights|transport cases=... COMPLETE`
and `TARGET_COMPLETE cases=23`; the example must produce non-empty
`markov.png` and `markov.csv`.  The legacy baseline is still built/run with

```
$ bash task_support/run.sh baseline
```

The implementation and tests use only C++11 and the sources vendored in the
tree; OpenMP and a window server are not required.

Cornell Box
