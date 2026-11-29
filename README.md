# openNURBS

[![Discourse users](https://img.shields.io/discourse/https/discourse.mcneel.com/users.svg)](https://discourse.mcneel.com/c/opennurbs)

The openNURBS Initiative provides CAD, CAM, CAE, and computer graphics software developers the tools to accurately transfer 3D geometry between applications.

The openNURBS Toolkit consists of C++ source code for a library that will read and write openNURBS 3D model files (_.3dm_). More than 400 software development teams and applications, including [_Rhinoceros®_](https://rhino3d.com), exchange 3D models using the openNURBS file format. Additionally, the Toolkit provides NURBS evaluation tools and elementary geometric and 3D view manipulation tools as well as including source code for several example programs.

For more information, see ["What is openNURBS?"](https://developer.rhino3d.com/guides/opennurbs/what-is-opennurbs).

## Getting started

1. Clone this repository.
2. Open opennurbs_public.sln, select the platform and configuration, and rebuild all.
3. Create your C++ project that will use opennurbs.
4. In your project's stdafx.h, put the following lines:

    ```cpp
    // defining OPENNURBS_PUBLIC_INSTALL_DIR enables automatic linking using pragmas
    #define OPENNURBS_PUBLIC_INSTALL_DIR "<MY_INSTALLPATH>"
    // uncomment the next line if you want to use opennurbs as a DLL
    //#define OPENNURBS_IMPORTS
    #include "<MY_INSTALLPATH>/opennurbs_public.h"
    ```
    Replace `<MY_INSTALLPATH>` with the full path where you installed opennurbs using forward slashes as directory separators.

Please see ["Getting started"](https://developer.rhino3d.com/guides/opennurbs/getting-started/) for more information about openNURBS including supported compilers, build instructions, and a description of the examples.

There's also a collection of [example 3dm files](example_files/) available for testing.

## Multi-shell solid orientation

`opennurbs_shell_orient.h` / `.cpp` and `opennurbs_shell_integrals.h` /
`.cpp` add a solid-modeling entry point for breps made of several closed,
mutually non-intersecting NURBS shells whose face orientations may be
locally scrambled:

```cpp
ON_ShellOrientationReport report;
bool ok = ON_OrientBrepShells(brep, tolerance, max_depth, report, log);
```

The pipeline first restores one consistent orientation per shell from
the real trim/edge pairings, then makes every shell geometrically
outward-facing using an adaptively integrated signed volume, builds the
containment forest with generalized winding-number integrals evaluated
directly on the rational surfaces, and finally turns even-depth shells
outward and odd-depth (cavity wall) shells toward their geometric
interior. `ON_EvaluateShellFace` exposes the shared, `m_bRev`-aware face
evaluation (position and unnormalized `Su x Sv`) used by every integral.

### Input restrictions

- A non-empty, compact, valid manifold brep: every edge has exactly two
  trims, every vertex link is a single closed loop, and the shells are
  orientable closed surfaces with no boundary.
- Every face is a full rectangular face (`FaceIsSurface`) backed by an
  `ON_NurbsSurface`: degrees 1–3 on both axes, clamped, non-periodic,
  no singular sides, strictly positive finite weights whose ratio is at
  most `1e4`, and interior knot multiplicity no greater than the degree.
  Parameter domains may be arbitrary (non-unit, non-uniform knots).
- The shells are embedded independently and never intersect or touch.
  This disjoint embedding is an input guarantee, not something the call
  detects; self-intersection is not checked. The minimum gap between
  distinct shells is at least `1e-3` of the model bounding-box diagonal,
  coordinates are within ±100, and each shell's volume magnitude is at
  least `1e-8` of its bounding-box diagonal cubed.
- Shells need not be convex and their bounding boxes may overlap.
  Bounding boxes are used only to rule containment out, never to assert
  it; inclusion always comes from the convergent surface integrals.
- `tolerance` must be finite and in `[1e-10, 1e-4]`; `max_depth` must be
  in `[1, 20]`. Integration starts from each non-empty knot-span
  rectangle (never a fixed whole-face sampling grid) and refines on
  error. Exhausting the subdomain budget, encountering a non-finite
  value, or being unable to distinguish winding 0 from 1 makes the call
  return `false`.

### Cavity convention and side effects

The result is a single solid whose material lies inside even-depth
shells and outside odd-depth shells. Outer roots have depth 0 and face
outward; a cavity wall has depth 1 and faces its geometric interior; a
solid nested inside that cavity has depth 2 and faces outward again, and
so on. On success `IsSolid()` is true and `SolidOrientation()` is +1,
describing the material's outward boundary rather than requiring every
component to point geometrically outward.

Geometry, parameterization, and all edge/trim/loop/vertex indices and
tolerances are preserved. Only face orientation changes; `FlipFace`
keeps the analysis/render/preview display meshes (corner winding and
normals) and the solid-orientation cache consistent, and faces sharing a
surface keep that geometry unchanged. A failed call leaves the brep and
the previous report untouched; a successful call is idempotent and can
be run again after a `.3dm` write/read cycle.

The `examples/shell_orient.cpp` program builds nested, locally
scrambled shells, calls the entry point, writes a `.3dm`, reads it back,
and re-orients the result. It takes the output `.3dm` path as its only
argument.

## Questions?

For technical support, please head over to [Discourse](https://discourse.mcneel.com/category/opennurbs).
