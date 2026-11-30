Vector-core export: SVG and TXT output are included. The optional PNG adapter
and its gg dependency are excluded from this source slice.

# `ln` The 3D Line Art Engine

`ln` is a vector-based 3D renderer written in Go. It is used to produce 2D
vector graphics (think SVGs) depicting 3D scenes.

*The output of an OpenGL pipeline is a rastered image. The output of `ln` is
a set of 2D vector paths.*

![Examples](http://i.imgur.com/HY2Fg2t.png)

## Motivation

I created this so I could plot 3D drawings with my
[Makeblock XY Plotter](http://www.makeblock.cc/xy-plotter-robot-kit/).

Here's one of my drawings from the plotter...

![Example](http://i.imgur.com/NbgpUhQ.jpg)

## Styled Ink Rendering and Crossing Knock-Out

`Render`, `RenderWithMatrix` and `Paths` keep producing plain unstyled
polylines. For drawings that carry stroke styles, the scene additionally
exposes `RenderInk` and `RenderInkWithMatrix`, which return `InkSegments`:

```go
type InkStyle struct {
    ID      uint64   // unique, non-zero ID assigned by the caller
    Width   float64  // pixel stroke width, must be > 0
    Gap     float64  // extra white margin around a nearer crossing, >= 0
    DashOn  float64  // both zero => solid; otherwise both must be > 0
    DashOff float64
    Phase   float64  // dash grid shift, may be negative
}

type InkStyleFunc func(shapeIndex, pathIndex int) (InkStyle, error)

segments, err := scene.RenderInk(eye, center, up, width, height,
    fovy, near, far, step, styleFunc)
```

`RenderInk` builds the same `LookAt`/`Perspective` matrix as `Render` and
delegates to `RenderInkWithMatrix`. The callback is keyed by the top-level
shape slot and the path slot inside that shape's `Paths`. Every style is
resolved and validated before geometry is produced, so an error (including a
duplicate or zero ID, an invalid width/gap/dash, or a callback error) returns
no partial results.

Each returned `InkSegment` carries its `ID`, pixel-coordinate polyline,
`Width`, `Gap`, and `StartS`/`EndS` accumulated along the **complete source
path**. `s` is pixel arc length measured after perspective division and the
viewport transform; parts removed by occlusion, frustum clipping or dashing
still consume length, while zero-length edges consume none. Solid ink covers
the whole `s` domain. Dashed ink is present where
`mod(s+Phase, DashOn+DashOff)` lies in `[0, DashOn)`: the grid is global to
the source path, so polyline refinement, viewport detours, occlusion and
clipping never restart the phase.

The pipeline preserves the original solid-occlusion sampling: with
`step > 0` the paths are `Chop(step)`-ed by world length, `Scene.Visible` is
called on each pair of adjacent samples, and only an edge whose two endpoints
are both visible survives; with `step == 0` the original adjacent points are
tested the same way. No continuous occlusion solver is added. Surviving edges
then undergo continuous clipping against the six homogeneous frustum planes
(`-w <= x,y,z <= w`), retaining the source parameter at every cut rather than
just checking whether both projected endpoints lie inside the clip box.

### Frozen candidate set

All clipped, occlusion-filtered and dash-expanded ink pieces are frozen into
one candidate set before any crossing is resolved. For two candidates A and B
with different IDs, a point `p` on B is erased from B's centerline when its
clamped nearest point `q` on A's screen segment satisfies

```
distance(p, q) < WidthA/2 + GapA + WidthB/2
```

and the NDC depth of `q` (linearly interpolated along A's screen segment) is
strictly smaller than that of `p`. If the absolute depth difference is at
most `1e-10`, the smaller ID wins instead. Round end caps follow the same
clamped-nearest-point definition, so dash gaps produce no capsule. Segments
sharing an ID never erase each other, which keeps polyline joints intact.
Coverage and the depth inequality are solved jointly as piecewise analytic
intervals — no fixed-step sampling guesses the gaps — so near-parallel lines
that swap depth inside one overlapping capsule region are truncated exactly
at the switch. Candidates that are themselves deleted remain in the frozen
set and still participate in every other comparison, so results never depend
on submission order. Each target segment loses the union of all qualifying
intervals; surviving pieces are joined only when they stay `s`-continuous on
the same source path.

`InkSegments` can be serialized with `ToSVG`/`WriteToSVG`. Every fragment
keeps its own width with round line caps and joins, and no
`stroke-dasharray` is emitted because the dash geometry has already been
expanded into real ink. See `examples/ink` for a solid crossing, a dashed
gap crossing and a depth-swap crossing.

## Installation

	go get github.com/fogleman/ln/ln

## Features

- Primitives
	- Sphere
	- Cube
	- Triangle
	- Cylinder
	- 3D Functions
- Triangle Meshes
	- OBJ & STL
- Vector-based "Texturing"
- CSG (Constructive Solid Geometry) Operations
	- Intersection
	- Difference
	- Union
- Output to PNG or SVG

## How it Works

To understand how `ln` works, it's useful to start with the `Shape` interface:

```go
type Shape interface {
	Paths() Paths
	Intersect(Ray) Hit
	Contains(Vector, float64) bool
	BoundingBox() Box
	Compile()
}
```

Each shape must provide some `Paths` which are 3D polylines on the surface
of the solid. Ultimately anything drawn in the final image is based on these
paths. These paths can be anything. For a sphere they could be lat/lng grid
lines, a triangulated-looking surface, dots on the surface, etc. This is what
we call vector-based texturing. Each built-in `Shape` ships with a default
`Paths` function (e.g. a `Cube` simply draws the outline of a cube) but you
can easily provide your own.

Each shape must also provide an `Intersect` method that lets the engine test
for ray-solid intersection. This is how the engine knows what is visible to the
camera and what is hidden.

All of the `Paths` are chopped up to some granularity and each point is tested
by shooting a ray toward the camera. If there is no intersection, that point is
visible. If there is an intersection, it is hidden and will not be rendered.

The visible points are then transformed into 2D space using transformation
matrices. The result can then be rendered as PNG or SVG.

The `Contains` method is only needed for CSG (Constructive Solid Geometry)
operations.

## Hello World: A Single Cube

### The Code

```go
package main

import "github.com/fogleman/ln/ln"

func main() {
	// create a scene and add a single cube
	scene := ln.Scene{}
	scene.Add(ln.NewCube(ln.Vector{-1, -1, -1}, ln.Vector{1, 1, 1}))

	// define camera parameters
	eye := ln.Vector{4, 3, 2}    // camera position
	center := ln.Vector{0, 0, 0} // camera looks at
	up := ln.Vector{0, 0, 1}     // up direction

	// define rendering parameters
	width := 1024.0  // rendered width
	height := 1024.0 // rendered height
	fovy := 50.0     // vertical field of view, degrees
	znear := 0.1     // near z plane
	zfar := 10.0     // far z plane
	step := 0.01     // how finely to chop the paths for visibility testing

	// compute 2D paths that depict the 3D scene
	paths := scene.Render(eye, center, up, width, height, fovy, znear, zfar, step)

	// render the paths in an image
	paths.WriteToPNG("out.png", width, height)

	// save the paths as an svg
	paths.WriteToSVG("out.svg", width, height)
}
```

### The Output

![Cube](http://i.imgur.com/d2dGrOJ.png)

## Custom Texturing

Suppose we want to draw cubes with vertical stripes on their sides, as
shown in the skyscrapers example above. We can just define a new type
and override the `Paths()` function.

```go
type StripedCube struct {
	ln.Cube
	Stripes int
}

func (c *StripedCube) Paths() ln.Paths {
	var paths ln.Paths
	x1, y1, z1 := c.Min.X, c.Min.Y, c.Min.Z
	x2, y2, z2 := c.Max.X, c.Max.Y, c.Max.Z
	for i := 0; i <= c.Stripes; i++ {
		p := float64(i) / float64(c.Stripes)
		x := x1 + (x2-x1)*p
		y := y1 + (y2-y1)*p
		paths = append(paths, ln.Path{{x, y1, z1}, {x, y1, z2}})
		paths = append(paths, ln.Path{{x, y2, z1}, {x, y2, z2}})
		paths = append(paths, ln.Path{{x1, y, z1}, {x1, y, z2}})
		paths = append(paths, ln.Path{{x2, y, z1}, {x2, y, z2}})
	}
	return paths
}
```

Now `StripedCube` instances can be added to the scene.

## Constructive Solid Geometry (CSG)

You can easily construct complex solids using Intersection, Difference, Union.

```go
shape := ln.NewDifference(
	ln.NewIntersection(
		ln.NewSphere(ln.Vector{}, 1),
		ln.NewCube(ln.Vector{-0.8, -0.8, -0.8}, ln.Vector{0.8, 0.8, 0.8}),
	),
	ln.NewCylinder(0.4, -2, 2),
	ln.NewTransformedShape(ln.NewCylinder(0.4, -2, 2), ln.Rotate(ln.Vector{1, 0, 0}, ln.Radians(90))),
	ln.NewTransformedShape(ln.NewCylinder(0.4, -2, 2), ln.Rotate(ln.Vector{0, 1, 0}, ln.Radians(90))),
)
```

This is `(Sphere & Cube) - (Cylinder | Cylinder | Cylinder)`.

Unfortunately, it's difficult to compute the joint formed at the boundaries of these combined shapes, so sufficient texturing is needed on the original solids for a decent result.

![Example](http://i.imgur.com/gk8UtVK.gif)
