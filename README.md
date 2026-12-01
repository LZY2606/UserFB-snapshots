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

#### `isosurface.materialInterfaces(dims, scores[, bounds])`

Extracts the interfaces between several materials from a multi-valued score
field, reusing the marching tetrahedra grid and the same cube-to-tetrahedron
decomposition.

Params:
* `dims`: A 3D vector of integers giving the grid resolution.
* `scores(x, y, z)`: A function taking world coordinates and returning an
  array with one score per material (the material index is the zero-based
  array index).
* `bounds`: A pair of 3D vectors `[lo, hi]`. Defaults to `[[0,0,0], dims]`.

At every point the material with the highest score dominates; ties for the
highest score are resolved in favour of the smallest material index. Inside
each tetrahedron the scores are interpolated linearly from its corners. For
each material pair `(a, b)` with `a < b` the equality surface `s[a] == s[b]`
is emitted only where both `a` and `b` attain the maximum score and each
dominates a volume on one side of the surface. Materials meeting three or
more at a time share junction lines, and points shared by adjacent
tetrahedra or voxels reuse one mesh index. No shell is added on the domain
boundary and zero-area patches are dropped.

Returns `{ vertices, faces }`, where each face is
`{ indices: [i0, i1, i2], materials: [low, high] }`; the face normal points
from the `low` material region towards the `high` material region.


# Credits
(c) 2012-2014 Mikola Lysenko.  MIT License