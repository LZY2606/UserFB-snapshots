isosurface
==========

Isosurface polygonizer algorithms in JavaScript.  For more details, see the following blog posts:

* [What is a solid?](http://0fps.wordpress.com/2012/08/29/what-is-a-solid/)
* Smooth voxel terrain [Part 1](http://0fps.wordpress.com/2012/07/10/smooth-voxel-terrain-part-1/) [Part 2](http://0fps.wordpress.com/2012/07/12/smooth-voxel-terrain-part-2/)

[Or try out a live demo](http://mikolalysenko.github.com/Isosurface/)

# Example

```javascript
var isosurface = require("isosurface")

var mesh = isosurface.surfaceNets([64,64,64], function(x,y,z) {
  return x*x + y*y + z*z - 100
}, [[-11,-11,-11], [11,11,11]])

console.log(mesh)
```


# Install

```
npm install isosurface
```
    
# API

```javascript
var isosurface = require("isosurface")
```

#### `isosurface.surfaceNets(dims, potential[, bounds])`
Extracts an isosurface from `potential` using surface nets with resolution given by `dims`.

Params:
* `dims`: A 3D vector of integers representing the resolution of the isosurface
* `potential(x,y,z)`: A scalar valued potential function taking 3 coordinates as arguments returning a scalar.
* `bounds`: A pair of 3D vectors `[lo, hi]` giving bounds on the potential to sample.  If not specified, default is `[[0,0,0], dims]`.

Returns: A mesh object with the following members:
* `positions`: The coordinates of the vertices of the mesh
* `cells`: The faces of the mesh.

#### `isosurface..marchingCubes(dims, potential[, bounds])`

Same as above, except uses marching cubes instead of surface nets to extract the isosurface.

#### `isosurface.marchingTetrahedra(dims, potential[, bounds])`

Same as above, except uses marching tetrahedra instead of surface nets to extract the isosurface.


# Contour index

`createContourIndex(dims, values, bounds)` builds a **contour tree index once**
and answers many `slice(level, arcIds)` queries without re-polygonizing the
whole volume or touching branches that were not selected.  It is exported
from `index.js` and implemented in `lib/contour-index.js`; the cube/tetrahedron
partition and the oriented cut table are shared with the legacy
`marchingTetrahedra` entry via `lib/tetrahedra.js`.

The indexed field is the piecewise-linear interpolation of the supplied
samples on the **existing six-tetrahedra-per-cube complex** (the same
`tetra_list` split used by `marchingTetrahedra`).  It is not a trilinear
field, a Surface Nets result, or an edge-graph approximation.

```javascript
var isosurface = require("isosurface");

// dims: [nx, ny, nz], every axis >= 2 sample points.
// values: x-fastest Array or Float64Array, index
//         x + nx*(y + ny*z), length nx*ny*nz.
// All values are finite and pairwise distinct, |v| <= 1e6 and the smallest
// pairwise gap is >= 1e-4.  The input is copied.
var index = isosurface.createContourIndex(
  [5, 4, 4],
  values,
  [[0, 0, 0], [5, 4, 4]]   // optional; defaults to [[0,0,0], dims]
);

var tree = index.tree();
// tree.nodes: [{ id, vertex, value }], id/vertex are the original x-fastest
//              sample index; only birth/death/merge/split nodes are kept
//              (ordinary degree-two nodes are suppressed).
// tree.arcs:  [{ id, low, high }], low/high reference node ids; arcs are
//              numbered from 0 sorted by (value[low], value[high]).

var mesh = index.slice(11.5);              // all arcs active at this level
var mesh = index.slice(11.5, [0, 1]);     // only selected active arcs
var empty = index.slice(11.5, []);         // empty selection -> empty mesh

var stats = index.stats();
// { sampleCount, tetrahedronCount, queryTetrahedra, emittedCells,
//   queryTetrahedronIds }
```

## Coordinate convention

Coordinates follow the legacy entries: sample lattice coordinate `k` on an
axis with `dims[i]` samples maps to

```
position[i] = bounds[0][i] + (bounds[1][i] - bounds[0][i]) * k / dims[i]
```

note the divisor is `dims[i]` (the sample count), exactly as in the original
libraries.  The domain is the full rectangular grid complex including the
critical events on its boundary; periodic domains and carved-out volumes are
not supported.

## Topology model

Sweeping the level through the sorted sample values tracks the connected
components of the level sets on the tetrahedral complex.  The construction
builds the ascending join tree and descending split tree over the
tetrahedron-edge graph (union-find sweeps) and synthesizes the augmented
contour tree by matching component lineages across consecutive rule
intervals; contracting the ordinary degree-two chains yields the pruned
`nodes`/`arcs` returned by `tree()`.  Every tetrahedron slice patch is
attributed to the tree arc whose lineage it belongs to, and each arc stores
the sorted list of tetrahedron ids that a query may need.

For every level that is not equal to a sample value, each connected contour
component (closed cavity surface *or* open surface reaching the domain
boundary) corresponds to exactly one arc whose value interval spans the
level.  `slice(level, arcIds)` enumerates only the attributed tetrahedra of
the selected arcs, evaluates the same oriented triangle/quad cut cases as
`marchingTetrahedra`, and shares intersection points by the **global
tetrahedron edge identity** `[minSampleId, maxSampleId]`
(`positionEdges[i]` parallels `positions[i]`); vertices are never welded by
floating-point position.

The returned mesh is an owned snapshot:

```javascript
{
  positions:        [[x, y, z], ...],   // one entry per shared edge crossing
  cells:            [[v, ...], ...],    // triangles (3) or quads (4), legacy winding
  positionEdges:    [[lo, hi], ...],    // global ascending sample pair per position
  cellArcs:         [arcId, ...],        // tree arc per cell
  cellTetrahedra:   [tetraId, ...]       // cubeId*6 + tetra_list index per cell
}
```

Tetrahedron ids number cubic cells x-fastest over the `(dims-1)^3` cell
grid (`cubeId = cx + (nx-1)*(cy + (ny-1)*cz)`) and multiply by six plus the
`tetra_list` sub-index.

`stats()` reports the build scales (`sampleCount`, `tetrahedronCount`) and
the working set of the **most recent successful `slice`**:
`queryTetrahedra` distinct tetrahedra actually read, `emittedCells` output
faces, and the sorted unique `queryTetrahedronIds` (length equal to
`queryTetrahedra`).  Construction and an empty selection leave the query
counters at zero with an empty id array.  Invalid `level`/`arcIds` arguments
throw `RangeError` without changing the index or the last successful
statistics.  All returned arrays (including `tree()` and `stats()`) are
fresh copies; mutating them or re-querying cannot write through to the
index or to earlier results.

## Example and tests

```bash
node example/contour-index.js .task-build/components.obj
node task_support/runner.js          # runs test/contour-index.js (3 groups)
bash task_support/run.sh target      # full target gate + legacy entries
```

`test/contour-index.js` exports `{ cases }` with `topology`, `geometry` and
`selection` groups.  Small grids are checked against an independent
tetra-face-adjacency / per-threshold slice-connectivity reference, covering
two minima merging at a saddle, sign reversal (merge/split mirror), a
nested inner-cavity pair, boundary branches, a three-way fork, axis
permutation, shared edge identity and winding against the legacy entry,
per-arc working-set isolation, snapshots and invalid-argument recovery.


# Credits
(c) 2012-2014 Mikola Lysenko.  MIT License