# Deep transmissive shadow map for the CPU rasterizer

This repository is the small CPU rasterizer (`rasterizer/`) plus a new
**deep shadow map** module: `rasterizer/deep_shadow.h` /
`rasterizer/deep_shadow.cpp`. It turns closed, oriented, double-precision
triangle-mesh instances with per-instance extinction coefficients into a
per-light-pixel compressed transmission curve, and plugs that curve into the
real `Program` fragment-shader path of `Renderer`.

The build is C++20 with the standard library only; no window, GPU or external
geometry library is required.

## Run the acceptance script

```bash
bash task_support/run.sh target
```

This builds and runs:

1. `checks/deep_shadow.cpp` (with `task_support/driver.c`) — the `events`,
   `compression` and `rendering` TASK_CHECK groups (17 cases, thousands of
   assertions), ending with `TARGET_COMPLETE cases=17`;
2. `examples/deep_shadow.cpp` — the in-memory overlap demo, which writes
   `<outdir>/deep_shadow.ppm` (the script passes `.task-build/demo`);
3. the original production baseline (`task_support/baseline.cpp`).

`bash task_support/run.sh baseline` runs only the old baseline path.

The example prints one light pixel's raw event count, candidate node count
before compression, retained knot count after compression and the certified
full-interval error bound, together with representative transmissions for:
empty background, one shell of instance A, the overlap of A's two shells
(same instance → one medium layer), and the overlap of instances A and B
(extinction coefficients add).

## Coordinate and unit conventions

All new geometry, matrix and curve interfaces use `double`
(`deep_shadow::DVec3`, `DVec4`, `DMat4`, `DRect`, `Mesh`, `Instance`,
`LightSetup`, `Profile`, `Compression`, `DeepShadowMap`). The existing
`Renderer` pipeline remains float; only the new shadow core and the
shader-facing query values are double (the example/checks carry light
coordinates in a `DVec4` varying).

* **Light space.** The light is orthographic. `LightSetup::lightView` is a
  rigid body transform (rotation + translation, determinant +1) mapping
  world points into light-view coordinates. Light rays travel along
  light-view **+Z**, so the optical path length differential is exactly
  `ds = dZ`; light-view Z is the **depth unit**.
* **XY mapping / pixels.** The caller supplies `LightSetup::rect`
  (`minX,minY,maxX,maxY` in light-view XY units) and the grid
  `width × height` in pixels. Pixel `(px, py)` center is

  ```
  lx = rect.minX + (px + 0.5) / width  * (rect.maxX - rect.minX)
  ly = rect.minY + (py + 0.5) / height * (rect.maxY - rect.minY)
  ```

  i.e. pixel centers sit at integer+0.5 in pixel coordinates. `py` grows
  with light +Y (the PPM writer flips rows so +Y is drawn at the top).
* **Extinction coefficient (`sigma`).** Each `Instance` has one
  non-negative `sigma` in units of **inverse light-Z length** (`1/length`).
  For a ray, the active total extinction on an interval is

  ```
  S(z) = sum_{instance i: winding_i(z) != 0} sigma_i
  ```

  Overlapping shells of the **same** instance contribute that instance's
  `sigma` only once (occupancy is `winding != 0`, not a shell count);
  **different** instances' `sigma` values add.
* **Optical depth and transmission.** With finite `near < far`,

  ```
  tau(z) = integral_{near}^{z} S(s) ds,   T(z) = exp(-tau(z))
  ```

  for `z in [near, far]`. `T(near) = 1`; `T(z) = 1` for `z < near`;
  `T(z) = T(far)` for `z > far`. Media crossing `near` is accumulated from
  `near` onward using the winding carried in from events before `near`, so a
  boundary in front of `near` is never missed.

## How the map is built

1. **Assembly.** Every instance mesh is indexed-assembled into triangles and
   transformed by `lightView * placement` (column-vector convention). The
   placement is a reversible affine matrix; a negative-determinant placement
   (mirror) flips the transformed winding, so each crossing's enter/leave
   sign is corrected by `sign(det(lightView * placement))` and always
   follows the placed solid's true outward side.
2. **Coverage rasterization (no ray/triangle intersector).** Each triangle is
   scanned over its integer pixel bounding box exactly like the Renderer's
   triangle path; the pixel-center test uses double barycentric coordinates
   and a half-open (top/left) edge convention. A pixel center exactly on a
   shared edge is owned by exactly one of the two incident triangles, so a
   shared edge produces one event. Projected edge-on triangles (zero XY
   area) contribute no transverse crossing.
3. **Events and winding.** Each covered triangle emits the true light-view Z
   of its boundary at the pixel center plus a signed `+1` (enter) / `-1`
   (leave) contribution for that instance. Events at the same depth are
   grouped; per-instance winding is swept from before `near`, giving the
   piecewise-constant active extinction profile.
4. **Compression.** Candidate knots are `near`, `far` and every distinct
   internal event depth. The true optical depth at candidates is the
   piecewise-linear `tau`; the compressed curve keeps a subsequence of
   candidates with their **true** `tau` values and linearly interpolates
   `tau` between retained knots, evaluating `T = exp(-tau)`.

   For a candidate span `[i,j]`, admissibility is the exact maximum of
   `|T_true(z) - T_comp(z)|` over every elementary exponential segment the
   chord crosses. On one elementary segment both curves are exponentials of
   linear `tau`; the maximum over the closed segment is at an endpoint or at
   the unique interior stationary point `tau_true - tau_comp = log(s/m)`
   (handled separately for zero slopes). No fixed sampling and no
   tau-only approximation is used.

   The compression keeps both endpoints, uses the **minimum** number of
   knots found by a DAG shortest path over admissible spans, and among all
   minimum-knot solutions selects the lexicographically smallest retained
   candidate-index sequence. Each pixel reports `originalEventCount`,
   `knotZ.size()` and `errorBound` (the analytic full-interval maximum of the
   chosen curve; guaranteed `<= tolerance` for the accepted compression).
5. **Ownership.** `DeepShadowMap::build` copies all compressed curves (and
   diagnostics) into the map; the source `Instance`/`Mesh` data can be
   destroyed afterwards and queries still work. Query methods
   (`transmission`, `opticalDepth`, `sampleBilinear`) touch only the
   compressed curves.

## Shader integration / bilinear reconstruction

A receiver point is transformed into light-view double coordinates and
passed as a varying. In the fragment shader:

```cpp
double T = shadowMap->sampleBilinear(lightX, lightY, receiverLightZ);
out.rgb = receiverRGB * T;
```

`sampleBilinear` converts `(lx,ly)` to pixel-center coordinates
(`u = (lx-minX)/rectWidth*width`, grid coordinate `u-0.5`), locates the four
adjacent light pixels, queries **each pixel's own compressed curve at the
same receiver `z`**, clamps neighbor indices at the map border and clamps
each `T` to `[0,1]`, then blends the four **transmittances** with bilinear
weights. Knot positions are never blended and optical depths are never
averaged. The example and `checks/deep_shadow.cpp` exercise this through a
real `Renderer::draw` into both the normal RGBA8 framebuffer and a
double-precision color target.

## Public API sketch

```cpp
namespace deep_shadow {
struct DVec3 { double x,y,z; };
struct DVec4 { double x,y,z,w; };
struct DMat4 { double m[4][4]; /* row-major; identity/translation/scale/rotationAxis/lookAlong */ };
struct DRect { double minX,minY,maxX,maxY; };
struct Mesh { std::vector<DVec3> vertices; std::vector<int> triangles; };
struct Instance { Mesh mesh; double sigma; DMat4 placement; };
struct LightSetup { DMat4 lightView; DRect rect; int width,height; double nearZ,farZ; };

class DeepShadowMap {
public:
    static std::optional<DeepShadowMap> build(
        const LightSetup& light, const std::vector<Instance>& instances,
        double tolerance, std::string* error = nullptr); // tolerance in (0,1)
    double transmission(int px, int py, double z) const;
    double opticalDepth(int px, int py, double z) const;
    double sampleBilinear(double lx, double ly, double z) const;
    const PixelCurve& curve(int px, int py) const; // knotZ/knotTau/statistics/events
};

// Compression core (also used by the exhaustive checks):
Profile makeProfile(double near, double far,
                     const std::vector<EventRecord>& events,
                     const std::vector<double>& sigmas);
double segmentMaxError(const Profile&, int i, int j);
Compression compressProfile(const Profile&, double tolerance);
}
```

Invalid parameters (tolerance outside `(0,1)`, `near >= far`, non-finite
values, non-positive grid size or degenerate rectangle, negative/non-finite
`sigma`, non-invertible placement, out-of-range indices or degenerate
triangles) make `build` return `std::nullopt` before any map is published.
