# Projected visibility session

`wrap/visibility/projected_visibility.h` (template VCG binding) and
`wrap/visibility/projected_visibility.cpp` (the non-template planar topology
engine) implement a persistent orthographic projection visibility session.

## What it builds

For one viewing frame, the engine maintains the **planar arrangement** of all
non-degenerate projected source triangles.  The plane is partitioned into
cells, each a maximal connected region on which the ordered set of covering
faces is constant.  Every cell records:

- its full covering stack, ordered near to far (smaller depth first), with
  coplanar ties resolved by source face index;
- its boundary as real halfedges — exactly two reverse halfedges per segment,
  an outer counter-clockwise ring and clockwise hole rings;
- a stable id; ids are monotonic and never reused.

Depth changes between two faces are represented by the intersection of their
affine depth planes with the projection plane, so depth swaps inside an
overlap are captured as real boundaries rather than sampled points.  Faces
that project to a line or a point contribute no area; back-facing triangles
still occlude.

## Session lifecycle

```cpp
vcg::tri::ProjectionFrame frame;          // origin + unit, orthogonal, RH axes
vcg::tri::ProjectedVisibility<VMesh> session(mesh, frame);

session.update(mesh, {face_index, ...});  // local, incremental
const auto &overlay = session.overlay(); // committed snapshot
```

- Construction commits version 1; every successful update increments the
  version, including an empty notification (which reads no source faces).
- An update reads only the notified faces and the active faces whose old or
  new projection has a positive-area intersection with a notified projection;
  candidates come from a cached spatial index and a cached face→halfedge
  reverse relation, never from a full source scan.  The actual read set is
  reported in `overlay().stats().faces_read`.
- Hiding (`IsD`) a top face reveals the layer below; restoring it returns the
  complete stack.  Container size and connectivity are fixed; only positions,
  wedge attributes and the delete flag change.
- Bad indices, non-finite values and other invalid input throw
  `std::invalid_argument` before any committed state changes, so the session,
  its version and all ids remain valid and the caller can retry.

## Export

`export_mesh(out, face_source, corner_bary)` emits one triangle per cell
triangulation, each sourced from the cell's nearest (`stack[0]`) face.  The
cell triangulation preserves holes (a bridged-polygon ear clipper), adds only
internal diagonals, and never crosses a source face boundary.  Positions and
wedge UVs are reconstructed from per-corner barycentric coordinates; normals
are produced by the real `UpdateNormal` VCG path.  Output vertices are held
per source face, so layers are never welded together.

## Overlay queries

`vertices()`, `halfedges()` and `cells()` return references to the actual
session maps; `cell_count()`, `covered_area()` and `stats()`
(`full_rebuilds`, `pair_tests`, `cell_splits`, `cell_merges`, `faces_read`)
describe the committed work.  `full_rebuilds` is non-zero only at
construction.

## Example and tests

- `examples/projected_visibility.cpp` hides and restores an occluding face and
  writes `before.obj`, `hidden.obj`, `restored.obj` and `cells.json`.
- `tests/projected_visibility.cpp` registers the `arrangement`, `updates` and
  `export` groups through `task_support/check.h`.

Build and run everything with `task_support/run.sh target`; the unchanged
production query path is exercised by `task_support/run.sh baseline`.
