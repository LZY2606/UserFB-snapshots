Source slice: the complete math/render core and in-memory reference fixtures are
included; platform examples and model assets are excluded. Build with the supplied
task_support/run.sh entry.

# Pingo

[![CI Build and Test](https://github.com/fededevi/pingo/workflows/CI%20Build%20and%20Test/badge.svg)](https://github.com/fededevi/pingo/actions)

A small software 3D renderer in C. No GPU, no dynamic allocation and no
dependencies beyond `libm`, so it runs anywhere from a desktop window to a
microcontroller or a terminal. The libraries claim no memory of their own —
all of it is the buffers and meshes you hand them.

![Example](/public/viking.png)

## How it works

Pingo rasterizes triangles into a plain pixel buffer. It never owns that buffer:
a **backend** supplies it, and Pingo only fills it in.

One frame of `renderer_render()`:

1. Clear the depth buffer (and the framebuffer, if `clear` is set).
2. Ask the backend for the framebuffer and depth buffer, and call `beforeRender`.
3. Walk the scene graph from `root_renderable` with an identity transform.
4. Call `afterRender`, which is where the backend presents the pixels.

The scene graph is built from one interface — a struct whose first member is a
render function pointer:

```c
typedef struct {
    int (*render)(void *this, Mat4 transform, Renderer *renderer);
} Renderable;
```

Anything embedding a `Renderable` as its first field is drawable, which is how C
gets polymorphism here:

- **`Entity`** — a transform, a visibility flag, and child entities. Composing
  these is what makes the graph a tree; each node concatenates its transform and
  recurses.
- **`Object`** — a `Mesh` plus a `Material`. This is what actually reaches the
  rasterizer.
- **`Sprite`** — a `Texture` drawn straight through the given transform,
  bypassing the camera.

The camera lives on the `Renderer` as `camera_projection` and `camera_view`.
Backface culling, frustum culling and early-Z are toggles on the same struct
(`renderer_enable_*`), all on by default.

## Libraries

Three libraries. Each is built by its own directory, which also holds that
library's tests:

| Library | Contents |
|---------|----------|
| `pingo_math` | `Vec2/3/4`, `Mat3/4`, fixed-size and allocation-free |
| `pingo_render` | Renderer, rasterizer, scene graph, texture, depth buffer |
| `pingo_assets` | Generated mesh tables (viking, cube, teapot) |

`pingo_render` links `pingo_math`, and `pingo_assets` uses the `Mesh` type from
`pingo_render`, so linking the renderer alone brings the maths with it.

The renderer's tests draw into memory at 64x48 and compare the result against
committed PPM references, so they run on every platform - including the
cross-compiled ones, where no window backend exists. Regenerate the references
after a deliberate change by running the test executable with
`--write-references`.

## Backends

A backend is five function pointers — `init`, `beforeRender`, `afterRender`,
`getFrameBuffer`, `getZetaBuffer`. Port Pingo somewhere new by implementing
those and handing the struct to `renderer_init()`.

| Example | Output | Needs |
|---------|--------|-------|
| `linux_window` | X11 window | libX11 |
| `linux_framebuffer` | `/dev/fb0` directly | — |
| `terminal` | ASCII art in the terminal (any platform) | — |
| `render_to_image` | JPEG file | libjpeg |
| `win_window` | Win32 GDI window | Windows |

Every one of them links the same `main.c`; only the backend library differs.

## Wave material (footprint-filtered 3D ripples)

`render/wave_field.h/.c` implements a continuous ripple field and
`render/wave_material.h/.c` binds it to a `Material`. The feature is **off by
default**: `material_init()` leaves the wave binding empty, and materials
without a bound field shade exactly as before, so the four committed
reference images are unchanged. `bash task_support/run.sh target` builds the
whole production closure, `tests/wave_field.c` (filter / bounds / material
groups) and `examples/wave_material.c`, then runs the original four scenes.

### The field

A field is a finite sum of atoms

```
f(x) = SUM_i a_i * exp(-0.5 (x-mu_i)^T C_i^-1 (x-mu_i))
                 * cos(k_i . (x-mu_i) + phi_i)
```

with a local center `mu`, a symmetric positive definite covariance `C`, a
frequency vector `k` in radians per local length unit, a signed amplitude
`a` and a phase `phi`. `wave_field_create()` validates finiteness and the
symmetric positive definiteness of every `C` and **copies** the atoms, so
the caller's array can be rewritten or freed afterwards. The field is
read-only after creation: queries take a `const WaveField *` and never write
a current footprint or accumulator into the body, so several materials and
renderers may share one field concurrently from the same frame.

### Local coordinates and per-fragment footprints

The field lives in **Object-local coordinates**, not UV space and not screen
space. For every covered triangle fragment the renderer reconstructs the
object-local position `P` with the same perspective-correct quotient used for
texture coordinates (the integer screen triangle, barycentric weights and
sample position of `object_render` are reused unchanged), and differentiates
that same quotient against the integer screen steps to get `Px`, `Py`. The
pixel footprint covariance is

```
Sigma = (Px Px^T + Py Py^T) / 12
```

so a far or slanted triangle gets a larger, possibly anisotropic footprint
exactly where its fragments cover more local distance. Position and UV index
tables stay separate: the field is continuous across UV seams, and two
`Entity` instances sharing one `Object` each evaluate the field with their
own transform's footprint. Mirrored transforms are handled by transforming
the perturbed normal with the inverse transpose of the view×model linear
part and multiplying by `sign(det)` before normalization, matching the
winding of the actual transformed vertices.

### Filtering and error bounds

`wave_field_sample()` returns the analytic Gaussian convolution
`F = E[f(P+xi)]` and its fixed-`Sigma` gradient `G = grad_P F` for
`xi ~ N(0, Sigma)` — closed form, no point sampling, finite-difference
gradient or mip approximation. `Sigma` may be zero or rank 1/2; the
convolution never adds a diagonal jitter to make it full rank.

The atoms are stored in a median-split spatial hierarchy. A whole group may
be skipped only when conservative group bounds fit the remaining tolerance
budget; the returned `ErrorValue` and `ErrorGradient` are upper bounds on
`|F - Fexact|` and `||G - Gexact||_2` covering **all** unevaluated atoms,
computed from modulus envelopes (never from signed sums or phase
cancellation, so a high-frequency atom whose value cancels still contributes
to the gradient bound). The bounds are recomputed for every query from its
own `Sigma`, so enlarging the footprint can revive distant atoms without
reusing a fixed point-query radius. Both tolerances are non-negative absolute
budgets; with both zero the complete finite sum is evaluated and the two
error bounds are zero. `WaveSample.NodeVisits` and
`WaveSample.LeafEvaluations` report the actual hierarchy traffic; every
atom analytic value/gradient evaluation is counted, including any reached
through preparation. When a required quantity leaves the double range the
call fails with `WAVE_OVERFLOW` and the output struct is left unchanged.

The material uses the **same** query's `F` and `G` for color and bump:
`t = clamp(0.5 + gain*F, 0, 1)`, the wave color is
`(1-t)*low + t*high` multiplied per channel by the original texture color
(white when the material has no texture), and the local normal is perturbed
by `normalize(N - bump * (G - N (N.G)))`. Lighting uses the original fixed
direction `normalize(-8, 5, 5)` and the result is clamped and truncated to
bytes with the original alpha preserved. Each `Renderer` exposes
`wave_queries`, `wave_leaf_evaluations` and `wave_node_visits`, reset at the
start of every `renderer_render()`.

### Tolerance meaning

`tol_value` / `tol_gradient` (the two `WaveMaterial` tolerance fields) are
**absolute** tolerances on the skipped-term error bounds, in the same units
as `F` and `G` respectively. Smaller values force more of the hierarchy to be
evaluated; zero requests the exact full sum. They do not change the
footprint filter: `Sigma` always comes from the fragment derivatives and the
analytic convolution is exact for the supplied footprint.

### Resource ownership

- The caller owns the `WaveField`: create it with `wave_field_create()` and
  release it with `wave_field_destroy()` explicitly.
- A `Material` holds only a borrowed `WaveMaterial.field` pointer. Binding
  (`material_wave_bind()`) validates the configuration first and leaves the
  previous binding untouched when the new one is illegal; `material_wave_clear()`
  / a `NULL` config detach the wave.
- Destroy a shared field only after every material/renderer using it has been
  unbound or has finished rendering. Multiple materials and `Renderer`s may
  reference the same read-only field.

`examples/wave_material.c <output.ppm>` renders one scene with a near
fine-ripple panel and a far slanted, footprint-filtered panel through the
memory backend, writes a P6 PPM and checks that non-background pixels were
drawn.

## Build

Out-of-source builds only.

```bash
cmake --workflow --preset default   # configure, build, test
```

Binaries land together in the preset's build directory. The examples read their
texture relative to the working directory, so run them from there.

`--workflow` runs three steps in order — configure, build, then the test
suite — and stops at the first failure. There are three presets:

| Preset | Build type | What it produces |
|--------|-----------|------------------|
| `default` | `Release` | every library, example and test the host can build |
| `debug` | `Debug` | the same, unoptimized |
| `freestanding` | `Release` | the libraries alone, static, for a target with no OS |

`freestanding` is what a microcontroller build looks like, and takes its cross
compiler from `CC` and `CFLAGS`.

libX11 and libjpeg are probed at configure time and the examples needing them
skipped with a message, so any environment builds whatever it can without being
told what it has.

`cmake --install <build dir> --prefix <dir>` installs the libraries, headers and
a package config, so another project can `find_package(pingo)` and link
`pingo::pingo_render`.
