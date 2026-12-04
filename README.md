# micro-gl calligraphic nib stroke

This repository adds a calligraphic nib-stroke entry point to micro-gl. The ink
of one stroke is the **union of the ellipses swept by a continuously moving
elliptical nib**: every instant contributes a full filled ellipse, including
the two end ellipses, and the whole stroke is their union.

## Public API

Header: `include/microgl/nib_stroke.h`

```cpp
namespace microgl {

struct NibKnot {            // all fields are double
    double x, y;            // ellipse center in user space
    double a, b;            // semi axes (user units), range [0.25, 128]
    double angle;           // unwrapped rotation in radians
};

struct NibMesh {
    std::vector<vertex2<double>> vertices;          // owned device vertices
    std::vector<unsigned>        indices;           // non-overlapping triangles
    std::vector<std::vector<vertex2<double>>> rings;// oriented closed boundary
    double epsilon;
    double boundary_deviation; // measured, verifiable achieved precision
    bool empty() const;
    std::size_t ring_count() const;
    bool contains(double x, double y) const;        // exact mesh membership
};

NibMesh tessellate_nib_stroke(const NibKnot *knots, unsigned count,
                              const matrix_3x3<double> &transform,
                              double epsilon);
}
```

Between two consecutive knots all five quantities are linearly interpolated by
`t in [0,1]`. `angle` is the **unwrapped** angle: an interpolation from `0` to
`2*pi` performs a real full turn (no shortest-angle path). An empty input draws
nothing. A single knot draws one filled ellipse.

### Parameters and limits

| Parameter | Constraint |
| --- | --- |
| knot count | `0..32` (0 draws nothing) |
| `a`, `b` | `[0.25, 128]` |
| per-segment `angle` change | at most `8*pi` |
| transformed coordinate magnitude | at most `4096` |
| `epsilon` (device space) | `[1/1024, 1/8]`, strictly positive |
| `transform` | finite, affine, invertible |

All inputs must be finite. Any illegal argument throws `std::invalid_argument`
before any result is produced.

### Precision model

`epsilon` is measured in **device space** against the true transformed union.
For every point farther than `epsilon` from the true boundary the inside/
outside classification of the mesh is exact, and every boundary vertex lies in
the `epsilon` neighborhood of the true boundary. Rotation, non-uniform scaling,
shear and mirroring are all handled at this device-space scale (the adaptive
subdivision and polygonization run after the affine transform), not by limiting
user-space chord error. `NibMesh::boundary_deviation` reports the measured
maximum ring-vertex distance against an independent, denser reference, so the
achieved precision can be verified from the returned mesh.

Internally the stroke is adaptively sampled in time (the sample count is driven
by the geometric change and `epsilon`), each device ellipse is polygonized,
consecutive samples are joined into convex hull pieces, and a planar
arrangement with winding-number propagation produces the exact union as
non-overlapping triangles plus oriented boundary rings (outer rings
counter-clockwise, hole rings clockwise). No circular-pen stroke and no
fixed-count stamping is used.

## Canvas entry point

`canvas::drawNibStroke` rasterizes the same union with a regular **8x8
sub-sample grid per pixel** against the exact mesh:

```cpp
template <typename BlendMode = blendmode::Normal,
          typename PorterDuff = porterduff::FastSourceOverOnOpaque,
          typename number = float, typename Sampler>
void canvas::drawNibStroke(const Sampler &sampler,
                           const NibKnot *knots, unsigned knot_count,
                           const matrix_3x3<number> &transform,
                           double epsilon, opacity_t opacity,
                           number left, number top,
                           number right, number bottom);
```

* The sampling rectangle `(left, top, right, bottom)` must have positive width
  and height. A covered device sub-sample `p` is inverse-transformed to a user
  point `p'` and sampled at normalized coordinates
  `((p'.x-left)/(right-left), (p'.y-top)/(bottom-top))`, using the sampler's
  fixed-point coordinate convention.
* Every covered sub-sample is sampled once; transparent sources are
  pre-multiplied before averaging; `opacity` is applied a single time and the
  result is composited over the existing pixel. Overlapping triangles, stamps or
  paths therefore never deepen the ink inside one call, while drawing the stroke
  twice composites it twice.
* Defaults are `Normal` + `FastSourceOverOnOpaque`; the existing
  `blendmode::Multiply` is also supported. The demonstrated canvas uses
  `RGB888_PACKED_32`. The device `clipRect` is honored and geometry outside the
  canvas never changes sampler coordinates.

## Build and run

Everything is C++17 header-only code from this repository.

### Tests

```bash
bash task_support/run.sh target
```

This builds and runs the new registered cases in `task_tests/nib_cases.cpp`
(groups `sweep`, `union`, `canvas`) and also runs the original stroke baseline.

### Example (PPM)

```bash
c++ -std=c++17 -O2 -Iinclude examples/nib_stroke.cpp -o nib_stroke
./nib_stroke nib_stroke.ppm
```

The example draws an opaque curved gradient stroke and a translucent
multi-turn nib, then writes a 200x120 binary PPM.
