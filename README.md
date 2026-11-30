# ln

A 3D line-art renderer for Go (upstream `github.com/fogleman/ln`).

## Suggestive contours

`ln` normally renders triangle meshes as their wireframe: `(*Mesh).Paths`
returns the raw triangle edges. Suggestive contours instead place lines where
the surface bends away from the viewer, so they can run through the interior
of triangles and follow the shape of a smooth surface rather than its
triangulation.

The production entry points are:

```go
paths, err := mesh.SuggestivePaths(eye ln.Vector, minDerivative float64) (ln.Paths, error)

paths, err := scene.RenderSuggestive(
    eye, center, up ln.Vector,
    width, height, fovy, near, far, step, minDerivative float64,
) (ln.Paths, error)
```

`RenderSuggestive` takes exactly the camera parameters of `Render` followed by
`minDerivative`. When a scene is rendered this way every `*Mesh` shape
contributes its suggestive contours instead of its wireframe; all other
`Shape` values keep their ordinary `Paths()`. The existing `Render` is
unchanged and still draws the original mesh edges.

The generated world-space lines are then passed through the same occlusion
filter (`Scene.Visible`) and screen projection as `Render`.

```go
package main

import (
	"fmt"
	"os"

	"github.com/fogleman/ln/ln"
)

func main() {
	mesh := ln.NewMesh(triangles)       // a consistent triangle manifold
	scene := ln.Scene{}
	scene.Add(mesh)

	paths, err := scene.RenderSuggestive(
		ln.Vector{X: 4, Y: 3, Z: 4},   // eye
		ln.Vector{},                    // center
		ln.Vector{Z: 1},                // up
		800, 800,                       // width, height
		45,                             // fovy (degrees)
		0.1, 100,                       // near, far
		0.01,                           // step (0 to disable re-sampling)
		0,                              // minDerivative
	)
	if err != nil {
		panic(err)
	}
	fmt.Fprintln(os.Stdout, len(paths))
	paths.WriteToSVG("out.svg", 800, 800)
}
```

`cmd/suggestive/main.go` is a runnable example:

```
go run ./cmd/suggestive out.svg
```

## The algorithm

The implementation works on an **orientation-consistent triangle manifold**
(boundaries are allowed). Vertex positions are welded by exact equality only;
no distance-based welding is performed. Non-finite input, a negative or
non-finite `minDerivative`, and non-manifold connections return an error. An
error never invalidates later successful queries.

For every vertex:

1. The unit normal is the normalized sum of the oriented triangle area
   vectors of its incident faces. Vertices with a zero normal are invalid.
2. An arbitrary orthonormal tangent basis is chosen. The one-ring position
   differences and normal differences are projected into it as `p` and `q`,
   and the symmetric shape operator `S = dn/dp` is fitted by minimizing
   `sum(||S p - q||^2)`. For an outward sphere both principal curvatures are
   positive. Vertices whose fit is rank deficient are invalid.
3. For the eye `v` is the unit vector toward the eye, `w = v - n(n.v)`,
   `kr = (w.S.w)/(w.w)`. A vertex survives only when `n.v > 0` and
   `||w|| > 1e-8`.
4. On the one-ring of the surviving vertices the tangential gradient `g` of
   `kr` is fitted by least squares so that `g.p` approximates the difference
   in `kr`; `d = g.normalize(w)`. A rank-deficient gradient fit is invalid.
5. Inside each triangle `kr` and `d` are linearly interpolated from the three
   corners (all three must be valid). The zero set of `kr` is extracted and
   clipped to `d > minDerivative`, keeping the cut endpoints. A face that is
   zero everywhere is not emitted, and a zero line along a shared edge is
   emitted once.

Pieces are stitched using the original vertex and edge identity: a mesh
vertex, an interior point of a mesh edge, a derivative cut inside a triangle,
or a derivative cut on a mesh edge. A line ends at a branch; no floating-point
proximity is used to join. The result never contains non-finite values,
duplicate segments, or paths with a single point.

The eye-independent topology/geometry fit is cached on the `Mesh` and
invalidated by `Mesh.Transform`. Eye-dependent quantities are recomputed per
call and never cached, so views of a shared mesh can be interleaved. A
`Scene` rebuilds its occlusion tree when a scene mesh's geometry changes.

## Inspecting the fields

`(*Mesh).SuggestiveContourField(eye)` returns a `*SuggestiveContourField` so
differences in curvature estimation and line extraction can be diagnosed:

| Field | Contents |
| --- | --- |
| `Positions` | Welded vertex positions (current mesh coordinates) |
| `Normals` | Unit, area-weighted, outward vertex normals |
| `Kernels` | Shape operator `S = dn/dp` per vertex as a world-space `Mat3`, restricted to the tangent plane (`Kernels[i].MulVec(n) == 0`) |
| `PrincipalMin`, `PrincipalMax` | Principal curvatures of `S` |
| `K` | Radial curvature `kr` |
| `D` | Directional derivative `d` of `kr` along `normalize(w)` |
| `Valid` | Whether the vertex survived every filter (finite area, full-rank shape and gradient fits, `n.v > 0`, `||w|| > 1e-8`) |

The tangent basis is an internal implementation detail. `Kernels`, `K`, `D`
and the extracted world-space lines do not depend on its choice: a rotated
basis yields the same world lines. Positions, normals, kernels and principal
curvatures are geometry-only; `K`, `D` and `Valid` also depend on the eye.
