# surface_component

`surface_component` extracts a single connected sheet of an isosurface, seeded
from one known sign-changing lattice edge.  Unlike the original Surface Nets
implementation, which produces one vertex per active cell, two disjoint pieces
inside the same cell remain separate here.

## Discrete surface model

For a regular grid of `sx × sy × sz` cells with sample points including the
upper boundary, the surface is defined as follows.

* Every sign-changing lattice edge contributes exactly one intersection: the
  linear root of the scalar samples at its two endpoints.
* Every cell face is a bilinear patch.  Its four corners are ordered `s00`,
  `s10`, `s11`, `s01`, where `u`/`v` run along the two face axes in increasing
  axis order.  The pairing of the four edge crossings is decided by the
  normalized discriminant

  ```
  Q = (s00*s11 - s10*s01) / (m*m),   m = max|s|,  s = sample - isovalue.
  ```

  With `Q > 0` the corners `s00`/`s11` remain connected and the contour arcs
  cut off `s10` and `s01`; with `Q < 0` the opposite pair stays connected.
  `|Q| <= 1e-12` is reported as an exception naming the face.  The ordering
  uses global corner coordinates, so both cells sharing a face compute the
  same pairing and the same face arc.
* Six face arcs close into disjoint cycles per cell.  Each cycle bounds an
  independent disk.  A disk is triangulated as a fan around the mean of its
  distinct edge roots; the loop fan has one center per (cell, loop), while
  every lattice-edge root is a single global vertex index shared by all
  incident disks.
* Triangles are oriented from the negative side toward the positive side.
  On open domain boundaries no cap is generated.

The traversal state is a (cell, loop) pair.  A face arc belongs to exactly
one loop, so crossing a face follows only that loop's arc into the matching
neighbour loop; two loops in the same cell are never merged even though they
share the cell.

## API

```cpp
#include "surface_component.h"

component_result_t surface_component(
    std::function<float(float x, float y, float z)> const& implicit_function,
    regular_grid_t const& grid,
    grid_edge_t const& seed_edge,
    float isovalue     = 0.f,
    std::size_t max_cells = 1'000'000u);
```

`grid_edge_t` holds the smaller endpoint's global integer coordinates
`x/y/z` and `axis` (0/1/2 for +x/+y/+z).  The seed must lie inside the domain
(`0 <= coord`, with the direction coordinate at most `cells-1`) and its two
samples must have opposite signs.  Samples use the world position
`origin + index*spacing`.

`component_result_t` contains:

* `mesh` — `common::igl_triangle_mesh` (`V`, `F`).
* `patches` — one entry per visited cell-local disk: cell coordinates and the
  twelve-bit crossing mask in the original `edges[12]` numbering.
* `decoded_cells` — number of distinct cells decoded in this call.
* `callback_calls` — actual number of scalar callback invocations.

Samples are evaluated lazily through a per-lattice-point cache: a point is
read at most once, the initial seed edge only reads its two endpoints, and no
cell outside the component is decoded.  A call never scans the whole domain,
builds all components first, or extracts the full mesh and groups it.
`max_cells` is a hard budget on distinct decoded cells; exceeding it throws
without returning a partial mesh.  Results are per-call and independent of
previous calls or failures.

Invalid inputs throw with the offending coordinates in the message: out-of-domain
or non-sign-changing seed, non-positive/non-finite spacing, fewer than one cell
per axis, non-finite isovalue or samples, samples equal to the isovalue, and
zero/non-positive `max_cells`.

## Example

`examples/component.cpp <out.obj>` writes the branch around lattice point
(1,1,1) of the two-island example: a 4×4×4 unit-cell grid at the origin with
value −1 at (1,1,1) and (2,2,2) and +3 elsewhere.  The sheets share the cell
(1,1,1) but not a vertex.

## Build and tests

```sh
bash task_support/run.sh baseline   # original sphere extraction
bash task_support/run.sh target     # four test groups + OBJ example + baseline
```

Tests live in `tests/component_target.cpp` and register the `topology`,
`selection`, `lazy`, and `compat` groups via `task_support/check.h`.
Everything uses C++17 and the vendored Eigen headers only.
