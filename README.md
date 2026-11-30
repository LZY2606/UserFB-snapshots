# Isosurface extraction

This package extracts triangle meshes from the level set of a scalar
callback sampled on a regular voxel grid. It contains:

- the original Surface Nets entries in `surface_nets` (unchanged), and
- a new component-targeted extractor `surface_component`, which returns the
  single connected surface patch passing through a known crossing grid edge
  instead of averaging everything inside a cell onto one vertex.

Everything builds with C++17 and the bundled Eigen in `vendor/eigen`. No
windowing system and no downloaded libigl are required.

## Build and test

```sh
bash task_support/run.sh baseline   # original Surface Nets sphere extraction
bash task_support/run.sh target     # the four new test groups, the OBJ
                                    # example, then the baseline sphere again
```

The target run registers four groups (`topology`, `selection`, `lazy`,
`compat`) through `task_support/check.h`; every assertion is a real numerical
or topological `TASK_CHECK`. It also builds `examples/component.cpp` and
writes `v`/`f` records to an OBJ file.

## Grid and types

`isosurface::regular_grid_t` describes the domain:

- `x, y, z` — world origin,
- `dx, dy, dz` — finite positive cell spacing,
- `sx, sy, sz` — cell counts, each at least one.

Sample points include the upper boundary, so point indices run from
`(0, 0, 0)` to `(sx, sy, sz)`. The world position of integer point
`(i, j, k)` is `origin + (i, j, k) * spacing`.

The mesh type is `common::igl_triangle_mesh`, holding an Eigen `V`
(`N x 3` doubles) and `F` (`M x 3` ints). The original `surface_nets`
overloads are kept as they were:

```cpp
surface_nets(fn, grid, isovalue);
par_surface_nets(fn, grid, isovalue);
surface_nets(fn, grid, hint, isovalue, bfs_queue_limit);
```

## The discrete surface model used by `surface_component`

The surface is defined purely from grid samples relative to the isovalue;
no sample is allowed to equal the isovalue.

1. **Edge crossings.** Every grid edge whose two endpoints have opposite
   signs carries exactly one intersection, placed at the linear root
   `t = (isovalue - s_low) / (s_high - s_low)` along the edge.
2. **Face arcs.** On each cell face the crossings are joined into arcs.
   - Two crossings connect directly.
   - Four crossings are paired from the bilinear face field. With `u, v`
     taken along the positive directions of the two non-fixed axes, the
     corners in order are `s00, s10, s11, s01` (each `s` is the sample
     minus the isovalue). With `m = max|s|` the normalized discriminant is
     `Q = (s00*s11 - s10*s01) / (m*m)`. When `Q > 0` the saddle is negative
     and the two corners with the saddle's sign (`s10, s01`) stay connected;
     when `Q < 0` the positive corners (`s00, s11`) stay connected.
     `|Q| <= 1e-12` is ambiguous and throws an exception naming the face.
   - Shared faces use one global corner order, so the two cells on either
     side always see the same arc; each side never picks its own diagonal.
3. **Cell loops and disks.** The face arcs of a cell form disjoint closed
   loops over its crossing edges. A cell may contain more than one loop;
   each loop spans one independent disk. Disks in the same cell are not
   merged.
4. **Triangle fans.** Each loop is triangulated as a fan. Its center is the
   mean position of the distinct edge-intersection points on that loop,
   stored independently per cell and loop. Intersections on the same global
   grid edge share one vertex index across cells; centers never do.
5. **Orientation and boundaries.** Triangles point from the negative side
   toward the positive side. Faces that reach an open domain boundary simply
   end there; no caps are added.

This loop/disk definition — not the cell — is the connectivity unit used
while tracing.

## API

```cpp
#include "surface_component.h"

isosurface::surface_component_result_t isosurface::surface_component(
    std::function<float(float, float, float)> const& fn,
    isosurface::regular_grid_t const& grid,
    isosurface::grid_edge_t const& seed,   // lower endpoint (x,y,z) + axis
    float isovalue = 0.f,
    std::size_t max_cells = 1'048'576u);
```

A `grid_edge_t` is the global integer coordinate `(x, y, z)` of the edge's
lower endpoint plus `axis` in `{0, 1, 2}`; the upper endpoint is one sample
step along that axis. The seed must lie inside the sample domain and its
endpoints must have opposite signs.

The result contains:

- `mesh` — the connected patch through the seed,
- `patch_cells` — every reached cell `(i, j, k)` with its 12-bit crossing
  edge mask (`cell_mask`, bit `e` set for crossing edge `e`, using the
  original `edges[12]` numbering),
- `decoded_cell_count` — number of distinct cells decoded,
- `callback_count` — number of distinct scalar callback invocations.

### Lazy tracing and budgets

Sampling is cached per global grid point and each point is read at most
once. The trace starts at the seed loop and crosses between cells only
through the face arc that belongs to the current loop, so two disconnected
disks sharing a cell can never be bridged. No whole-volume scan, full patch
enumeration, or complete-mesh-then-group step is performed; only the eight
corners of cells the selected patch actually reaches are ever sampled.

`max_cells` is a strictly positive limit on distinct decoded cells. If the
patch needs more, the call throws `std::runtime_error` and returns no
partial mesh (it never falls back to a full-domain extraction). Invalid
arguments — bad grid, out-of-domain or non-straddling seed, non-finite
isovalue/sample, a sample equal to the isovalue, or an ambiguous saddle —
throw `std::invalid_argument`; the message identifies the offending
coordinates or face. Each query owns its own output arrays, so call order
and a previous failure do not affect later results.

## Reference example

For a 4x4x4 unit grid where samples `(1,1,1)` and `(2,2,2)` are `-1` and all
other points are `+3`, cell `(1,1,1)` contains two disconnected disks.

- seeding the x edge with lower endpoint `(0,1,1)` extracts only the disk
  component around `(1,1,1)`;
- seeding the x edge with lower endpoint `(1,2,2)` extracts only the
  component around `(2,2,2)`.

Each output is a closed, consistently oriented mesh, and the two never
bridge through their shared cell. `examples/component.cpp` builds the first
component and writes it as an OBJ given an output path:

```sh
.task-build/component path/to/output.obj
```
