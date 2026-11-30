# Path Tracer

Simple monte carlo path tracer in C++.

## Features
 - Mesh Rendering
 - Obj Model Import
 - Textures (PNG only at the moment)
 - Simple naive KD tree for meshes.
 - Diffuse, specular, and emission material types
 - Two-phase Markov medium (mixed random materials) in an axis-aligned box

## Two-phase Markov medium

The renderer can fill an axis-aligned box with a fog made of two randomly
mixed materials.  Instead of averaging the two extinction coefficients into a
single Beer coefficient, the conditional phase state is propagated along each
light path with a continuous-time Markov chain.

Each phase `i` has an extinction `sigma_i >= 0`, an RGB albedo in `[0,1]` and
a Henyey-Greenstein parameter `g_i` in `[-0.9,0.9]`; the phases switch at
rates `k01`, `k10` per unit world length.  Inside the box a row vector `q` of
conditional phase mass is propagated over a distance `s` as
`m = q * exp(A s)` with `A = [[-sigma0-k01, k01], [k10, -sigma1-k10]]`.
`S = sum(m)` is the collision-free survival probability and `m_i*sigma_i` is
the first-collision density of phase `i`; free paths invert the total CDF
`1 - S`.  Phase switches and the (invisible) box boundary are not scattering
events and never consume the event budget.  Rays entering the box start from
the stationary distribution `pi = (k10, k01)/(k01+k10)`; the posterior is
kept across surface reflections and discarded only when the path leaves the
box.  After a real collision the throughput is scaled by the selected phase's
albedo and the direction is sampled from that phase's HG lobe (positive `g`
scatters forward).  The path budget is a fixed number of real volume/surface
events (`maxEvents`, 1..128); no Russian roulette is used.  Diffuse surfaces
and volume events receive explicit point-light lighting (`intensity/r^2`,
`cos/pi` on surfaces, HG at volume events) with finite occluder shadow tests
and medium transmittance from the same kernel.

### Files and interface

- `src/markov_medium.h/.cpp` — `MediumPhase`, `PhaseMass`, `MarkovFlight`,
  `MarkovMedium` (`stationary`, `propagate`, `sampleFlight`).
- `src/markov_transport.h/.cpp` — `MarkovBox`, `MarkovPointLight`,
  `MarkovStats`, and the transport wired into `Scene::trace_ray`.
- `Scene::set_markov_medium(box, medium, lights, maxEvents)` validates the
  whole configuration before installing it (invalid input throws
  `std::invalid_argument` and keeps the old configuration);
  `clear_markov_medium()`, `reset_markov_stats()` and `markov_stats()`
  complete the API.  With the mode disabled — or with two zero sigmas and no
  point lights — the original colours and RNG sequence are preserved.
- `examples/markov.cpp` — renders `markov.png` and writes `markov.csv`
  (linear probe observations and phase/event counters):
  `./markov <output_dir>`.
- `task_tests/markov.cpp` — kernel / flights / transport test groups, run
  with `bash task_support/run.sh target`.
 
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

Cornell Box
