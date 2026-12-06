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


# Contour-tree index (`createContourIndex`)

`isosurface.createContourIndex(dims, values[, bounds])` builds a **contour-tree
index once** and answers many threshold/branch queries without re-polygonizing
the whole volume.  It is implemented in `lib/contour-index.js` on top of the
same six-tetrahedron subdivision and oriented cut primitives
(`lib/tetra-topology.js`) that the legacy `marchingTetrahedra` entry uses; the
field is the piecewise-linear field interpolated on that tetrahedral complex —
it is **not** a trilinear field, Surface Nets or an edge-graph approximation.

```javascript
var isosurface = require("isosurface");

// values: x-fastest Float64Array/Array, index = x + nx*(y + ny*z),
// length nx*ny*nz; all finite, pairwise distinct, |v| <= 1e6, gap >= 1e-4.
var index = isosurface.createContourIndex([4, 4, 4], values, [[0, 0, 0], [4, 4, 4]]);

var tree = index.tree();
// tree.nodes: [{ id, vertex, value }]  -- id/vertex is the original sample index
// tree.arcs:  [{ id, low, high }]      -- low/high reference node ids, ordered by
//                                          (low value, high value), ids from 0

var mesh = index.slice(3.75);            // every arc active at this level
var mesh2 = index.slice(3.75, [0, 2]);  // only the selected tree arcs
var stats = index.stats();
// stats: { sampleCount, tetrahedronCount, queryTetrahedra, emittedCells,
//          queryTetrahedronIds }
```

## Topology model

The build sweeps the tetrahedral 1-skeleton twice with union-find to obtain the
**join tree** (ascending sublevel merges) and the **split tree** (descending
superlevel merges), then synthesizes the **augmented contour tree** by
interleaved leaf peeling.  Ordinary degree-2 sample nodes are suppressed for
`tree()`; the returned nodes are exactly the samples where components are born,
die, merge or split (boundary critical events included; the domain is the full
rectangular box).  Each returned arc is a monotone branch between two retained
nodes and is numbered by its low endpoint value then high endpoint value.  At
every non-sample level, each connected isosurface component (closed cavities
and open surfaces touching the box boundary alike) corresponds to exactly one
arc crossing that level.

Construction also records, for every tetrahedron, the value intervals during
which its cut patch belongs to each arc, so `slice` enumerates only the
crossing tetrahedra of the requested arcs.  Query-time work is reflected in
`stats.queryTetrahedronIds` (sorted unique tetra ids actually read) and
`stats.queryTetrahedra` / `stats.emittedCells`; `stats()` itself has no side
effects.

## `slice(level[, arcIds])`

* `level` must be finite and different from every sample value (a `RangeError`
  is thrown otherwise, as for unknown/inactive arc ids or a non-array `arcIds`).
  Invalid arguments never change the index or the last successful stats.
* Omitting `arcIds` slices all arcs active at `level`; `[]` returns an empty
  mesh and zeroed stats; duplicate ids are deduplicated; listed arcs must exist
  and be active at `level`.
* Returns owned snapshot arrays:
  * `positions`: `[x, y, z]` vertices in the library coordinate convention
    `lo + (hi-lo) * gridIndex / dims` (the denominator is `dims`, matching the
    legacy entries);
  * `cells`: triangles (`3`) or quadrilaterals (`4`) using the shared
    Marching-Tetrahedra cut order and winding;
  * `positionEdges`: one canonical `[lowSampleId, highSampleId]` global tetra
    edge per position — intersections are shared by edge identity, never by
    floating-point position welding;
  * `cellArcs`: the contour arc owning each cell;
  * `cellTetrahedra`: `cellId * 6 + tetraListIndex`, where `cellId` is the
    x-fastest dense cubic-cell number.

All returned arrays are fresh snapshots; mutating them (or the input arrays
after construction) cannot write through to the index or later results.

`example/contour-index.js [output.obj]` builds a branching field, selects the
two branches meeting at a saddle and writes an OBJ with `v` records and
arc-grouped `f` records.  The bundled test suite is `test/contour-index.js`
(CommonJS `cases` consumed by `task_support/runner.js`; topology, geometry and
selection groups) and is exercised by `bash task_support/run.sh target`.


# Credits
(c) 2012-2014 Mikola Lysenko.  MIT License