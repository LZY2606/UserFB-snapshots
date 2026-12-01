# tinynurbs

[![Build Status](https://travis-ci.com/pradeep-pyro/tinynurbs.svg?branch=master)](https://travis-ci.com/pradeep-pyro/tinynurbs)

This is a lightweight header-only C++14 library for Non-Uniform Rational B-Spline curves and surfaces. The API is simple to use and the code is readable while being efficient.

Some of the main features include:

- Supports non-rational and rational curves and surfaces of any order
- Evaluate point and derivatives of any order
- Knot insertion, splitting without affecting the original shape
- Wavefront OBJ format I/O

The library is under development.

## Dependencies

- [glm] (version 0.9.9 where PR #584 is merged is required since tinynurbs uses the `glm::vec<dim, T>` type)
- C++14 compliant compiler

## Usage

The entire API consists of free functions named `curve*` and `surface*` which accept a `Curve` / `RationalCurve` and `Surface` / `RationalSurface` object, respectively.
Some example usage is given below.

Create a non-rational planar curve:
```cpp
tinynurbs::Curve<float> crv; // Planar curve using float32
crv.control_points = {glm::vec3(-1, 0, 0), // std::vector of 3D points
                      glm::vec3(0, 1, 0),
                      glm::vec3(1, 0, 0)
                     };
crv.knots = {0, 0, 0, 1, 1, 1}; // std::vector of floats
crv.degree = 2;
```

Check if created curve is valid:
```cpp
if (!tinynurbs::curveIsValid(crv)) {
    // check if degree, knots and control points are configured as per
    // #knots == #control points + degree + 1
}
```

Evaluate point and tangent on curve:
```cpp
glm::vec3 pt = tinynurbs::curvePoint(crv, 0.f);
// Outputs a point [-1, 0]
glm::vec3 tgt = tinynurbs::curveTangent(crv, 0.5f);
// Outputs a vector [1, 0]
```

Insert a single knot at u=0.25 and double knot at u=0.75:
```cpp
crv = tinynurbs::curveKnotInsert(crv, 0.25);
crv = tinynurbs::curveKnotInsert(crv, 0.75, 2);
```
Left: original curve, Right: after knot insertion

![curve knotinsert](curve-knot-insert.png)

Write the curve to an OBJ file:
```cpp
tinynurbs::curveSaveOBJ("output_curve.obj", crv);
```
creates a file with the following contents:
```
v -1 0 0 1
v -0.75 0.5 0 1
v 0 1.25 0 1
v 0.5 0.75 0 1
v 0.75 0.5 0 1
v 1 0 0 1
cstype bspline
deg 2
curv 0 1 1 2 3 4 5 6
parm u 0 0 0 0.25 0.75 0.75 1 1 1
end
```

Create a rational surface shaped like a hemisphere:

```cpp
tinynurbs::RationalSurface<float> srf;
srf.degree_u = 3;
srf.degree_v = 3;
srf.knots_u = {0, 0, 0, 0, 1, 1, 1, 1};
srf.knots_v = {0, 0, 0, 0, 1, 1, 1, 1};

// 2D array of control points using tinynurbs::array2<T> container
// Example from geometrictools.com/Documentation/NURBSCircleSphere.pdf
srf.control_points = {4, 4, 
                      {glm::vec3(0, 0, 1), glm::vec3(0, 0, 1), glm::vec3(0, 0, 1), glm::vec3(0, 0, 1),
                       glm::vec3(2, 0, 1), glm::vec3(2, 4, 1),  glm::vec3(-2, 4, 1),  glm::vec3(-2, 0, 1),
                       glm::vec3(2, 0, -1), glm::vec3(2, 4, -1), glm::vec3(-2, 4, -1), glm::vec3(-2, 0, -1),
                       glm::vec3(0, 0, -1), glm::vec3(0, 0, -1), glm::vec3(0, 0, -1), glm::vec3(0, 0, -1)
                      }
                     };
srf.weights = {4, 4,
               {1,       1.f/3.f, 1.f/3.f, 1,
               1.f/3.f, 1.f/9.f, 1.f/9.f, 1.f/3.f,
               1.f/3.f, 1.f/9.f, 1.f/9.f, 1.f/3.f,
               1,       1.f/3.f, 1.f/3.f, 1
               }
              };
```

Split the surface into two along v=0.25:
```cpp
tinynurbs::RationalSurface<float> left, right;
std::tie(left, right) = tinynurbs::surfaceSplitV(srf, 0.25);
```
Left: original surface, Right: after splitting

![split surface](split-surface.png)

Write the surface to an OBJ file:
```cpp
tinynurbs::surfaceSaveOBJ("output_surface.obj", srf);
```
creates a file with the following contents:
```
v 0 0 1 1
v 2 0 1 0.333333
v 2 0 -1 0.333333
v 0 0 -1 1
v 0 0 1 0.333333
v 2 4 1 0.111111
v 2 4 -1 0.111111
v 0 0 -1 0.333333
v 0 0 1 0.333333
v -2 4 1 0.111111
v -2 4 -1 0.111111
v 0 0 -1 0.333333
v 0 0 1 1
v -2 0 1 0.333333
v -2 0 -1 0.333333
v 0 0 -1 1
cstype rat bspline
deg 3 3
surf 0 1 0 1 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
parm u 0 0 0 0 1 1 1 1
parm v 0 0 0 0 1 1 1 1
end
```

## Developing (flattening) a ruled strip

`tinynurbs::DevelopedStrip` (header `core/develop.h`, compiled sources
`src/develop.cpp` and `src/develop_mesh.cpp`) isometrically develops a
developable rational ruled strip onto the plane and carries guide curves
(traces) drawn on the strip over with the map.

### Supported input

A `RationalSurface3d` that is:

- V degree 1 with exactly two control point columns, the two columns of every
  row sharing one positive weight, so each ruling is linear in V;
- U degree 1, 2 or 3 with clamped knot vectors, non-uniform knots and
  non-unit parameter domains are allowed;
- regular and developable: nonzero rulings, nondegenerate surface normals and
  at least C1 continuity across internal knots.

U/V are the original knot parameters; they are never interpreted as arc
length. Non-developable (twisted) strips, zero-length or singular rulings,
derivative jumps across knots and illegal structures are rejected with
`std::runtime_error` rather than producing a misleading flattening.
Developability and regularity are certified over every non-zero U knot
interval: internal knots are elevated to full multiplicity, the exact
projective developability polynomial
`det(A^w, D^w, (A^w)', (D^w)')` is formed in Bernstein form, and regularity is
confirmed with recursively subdivided interval enclosures. No triangulation or
analytic primitive (cylinder/cone) template is used.

### Construction and evaluation

```cpp
tinynurbs::DevelopOptions opt; // metric_tolerance=1e-7, chord_tolerance=1e-5,
                               // work_limit=200000
tinynurbs::DevelopedStrip strip(surface, /*closed_u=*/true, opt);

tinynurbs::FlatPoint fp = strip.evaluate(u, v);
// fp.point          : planar XY point
// fp.derivative_u/v : planar partials wrt the ORIGINAL U/V parameters
```

The planar rigid motion is fixed by placing the lower-left corner
`(u_min, v_min)` at the origin, the V growth direction on +X and the component
of the U tangent perpendicular to the ruling on +Y. The developed map keeps
the first fundamental form: the squared lengths and dot product of the two
planar partials equal the surface E, G and F. The directrix ODE
(`phi'` ruling angle, `q'` directrix velocity) is integrated with adaptive
step-doubling RK4; a segment is accepted only when both the integration error
and the cubic-Hermite reconstruction error (value and slope, including the
cubic-derivative extrema) are within `metric_tolerance`.

### Errors and the work budget

- `metric_tolerance` (relative, denominator `max(1, |value|)`) bounds
  developability/regularity certification, the integration error and the
  construction-time E/F/G verification.
- `chord_tolerance` (relative to `max(1, chord length)`) bounds the deviation
  of each flattened trace chord from the true developed mapping at the
  segment midpoint and two quarter points.
- `work_limit` is a hard budget counting real rational evaluations and
  subdivision steps; exceeding it throws `std::runtime_error`.
- Invalid structure or options throw `std::invalid_argument`; non-developable,
  degenerate, undecidable or over-budget cases throw `std::runtime_error`.

### Periodic strips and traces

With `closed_u = true` the two U edges must match in position and first
derivative; the strip is still cut at the minimum U, and `evaluate` keeps
distinct identities for the minimum and maximum seam values (they coincide in
3D but are separate planar points). `mapTraces` accepts U values in any
integer period, splits segments exactly at knot lines and periodic cuts, and
records both cut sides. `mapGrid` maps an increasing U/V grid (which must
contain all knot lines and domain boundaries) to a triangle strip with
independent cut-side vertices.

## Primary Reference

- "The NURBS Book," Les Piegl and Wayne Tiller, Springer-Verlag, 1995.

[glm]: https://github.com/g-truc/glm
