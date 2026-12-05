# polymesh

A C++17 easy-to-use high-performance half-edge data structure with strong functional features.

```cpp
#include <polymesh/pm.hh>
#include <typed-geometry/tg.hh> // some math library

// declare mesh with single attribute
pm::Mesh m;
auto pos = pm::vertex_attribute<tg::pos3>(m);

// load from file
pm::load("/path/to/mesh.ext", m, pos);

// single iteration smoothing
auto smoothed_pos = pm::vertex_attribute<tg::pos3>(m);
for (auto v : m.vertices())
    smoothed_pos[v] = v.adjacent_vertices().avg(pos);
```

## Documentation

for now the sphinx documentation must be built manually:

```
cd docs
pip3 install -r requirements.txt
doxygen
make html
open _build/html/index.html
```

TODO: link to hosted version


## Features

- high-performance half-edge data structure
- external `vector<T>`-like attributes
- highly readable code via smart handles
- encourages functional programming via smart ranges
- many built-in geometry processing algorithms


## Installation

Install `polymesh` by running:

    install project


## Requirements and Dependencies

- C++17
- CMake 3.8+
- msvc, gcc, or clang

The following math libraries are supported as optional dependencies:

- `typed-geometry` (recommended)
- `glm`
- `Eigen`

TODO: links


## Contribute

* Issue Tracker: github.com/TODO/issues
* Source Code: github.com/TODO

If you are having issues, please let us know.

TODO: link to contribution guide


## License

The project is licensed under the MIT license.


## Grid atlas session (`pm::grid_atlas_session`)

`src/polymesh/algorithms/grid_atlas.hh/.cc` turns a consistently oriented,
manifold triangle surface with per-corner UVs and halfedge chart transitions
into a complete integer-grid quad atlas plus a crease-preserving render mesh.
The cross-chart quotient / clipping machinery lives in
`src/polymesh/detail/grid_quotient.hh/.cc`.

```cpp
#include <polymesh/algorithms/grid_atlas.hh>

pm::Mesh mesh;
auto position   = mesh.vertices().make_attribute<std::array<double, 3>>();
auto uv         = mesh.halfedges().make_attribute<std::array<double, 2>>();
auto transition = mesh.halfedges().make_attribute<std::array<int, 3>>();
// transition[h] = {r, tx, ty}: maps h.opposite().face() UVs into h.face()
// by R_r * uv + (tx, ty), R_r being a counter-clockwise r*90 degree rotation.
// Corner UVs belong to h.vertex_to(); boundary transitions are ignored and
// the two directions of an interior edge must be exact inverses.

pm::grid_atlas_session session(mesh, position, uv, transition,
                               /*fragment_budget=*/1'000'000);
auto result = session.result(); // shared_ptr<const pm::grid_atlas_result>
session.quad_count();             // number of complete unit grid cells
session.partition_build_count();   // 1 after construction; never grows on edits

// Position-only refresh along the cached barycentric sources (no re-clipping,
// no re-stitching). Slot ids are construction-time source vertex slots; the
// last value wins for repeated slots. Degenerate edits throw
// std::invalid_argument and keep the previous result alive.
session.update_positions({{0, {0.0, 0.0, 0.25}}});
```

`grid_atlas_result` owns two independent native `pm::Mesh` objects:

* **`quad_mesh`** — one quad face per complete unit grid cell of the
  connection quotient. `quad_positions` is a
  `vertex_attribute<std::array<double,3>>` indexed by the quad mesh vertex
  slots (quotient grid nodes; periodic seams share nodes, while distinct
  quotient edges with the same endpoint pair are rejected because the native
  half-edge model cannot represent parallel edges). `quad_fragments[q]` lists
  the original source-face fragments of quad `q` with their area in the
  cell's local coordinates (the areas sum to 1); `quad_corner_sources[q][k]`
  retains, for each quad corner in face-ring order, the source face slot and
  the three-component barycentric source used for `quad_positions`.
* **`render_mesh`** — the clipped fragments re-triangulated (fan per convex
  fragment), so every polyline produced by the original source triangle
  edges (grid-line crossings and interior creases included) is preserved; it
  is never just two triangles per quad. `render_positions` holds the refined
  3D points; `render_uv` is a per-halfedge `std::array<double,2>` attribute
  interpolated in the owning source face's UV frame; `render_normals` is the
  oriented unit geometric normal of the owning source face (recomputed on
  every position update); `render_quad` is a `face_attribute<std::size_t>`
  mapping each render face to its quad id. Cross-fragment shared edges share
  geometric vertices; identity comes from the topology/transition quotient,
  never from spatial coincidence, so coincident but disconnected layers stay
  separate.

The session snapshots all inputs, so releasing or `compactify()`-ing the
source mesh afterwards does not affect results. Each successful
`update_positions` publishes a fresh result; previously returned
`shared_ptr`s stay immutable. Both meshes pass `Mesh::assert_consistency()`,
`render_mesh` can be further edge-split, and the attributes survive the
existing `pm::obj_writer` / `pm::obj_reader` round trip.
`examples/grid_atlas.cpp` builds a surface with a rotated/translated chart
seam, updates positions and writes the `render_mesh` OBJ to `argv[1]`.

Validation failures (non-finite values, bad slots, inverse-transition or
vertex-holonomy mismatches, incomplete/self-glued cells, native
representability conflicts, a single face crossing more than 4096 grid
cells, or fragment-budget overflow) throw `std::invalid_argument` before any
result is published.

Regression coverage is in `checks/test_grid_atlas.cpp` (groups `quotient`,
`surface`, `updates`, registered through `task_support/check.h` and the
`task_cases` / `task_case_count` table). Run the full gate with:

```bash
bash task_support/run.sh baseline   # original mesh/attribute/OBJ behavior
bash task_support/run.sh target     # production sources + example OBJ +
                                    # api_consumer + the three regression groups
```
