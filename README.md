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

## Multi-shell material orientation

`ON_OrientBrepShells()` (declared in `opennurbs_shell_orient.h`) restores a
consistent material orientation on a closed multi-shell BRep whose individual
face `m_bRev` flags may disagree.  It first rebuilds per-shell face coherence
from the real trim/edge pairings, points every shell geometrically outward
using an adaptive signed-volume integral over the rational surfaces, builds
the shell containment forest with generalized winding number integrals
evaluated directly on those surfaces, and finally turns odd-depth cavity
walls inward.  `ON_EvaluateShellFace()` (`opennurbs_shell_integrals.h`) is the
shared face evaluator used by every integration path.

### Input limits

The BRep must be non-empty, compact and valid, made of closed orientable
shells of full rectangular (`FaceIsSurface`) rational NURBS faces.  Every
surface has degree 1-3 in both directions, is clamped and non-periodic, has
no singular edge, interior knot multiplicity no greater than its degree,
finite positive weights with weight ratio at most 1e4, and coordinates with
absolute value at most 100.  Each edge has exactly two mated/seam trims and
each vertex link is a single closed loop.  Shells are mutually non-intersecting
and non-tangent.

`ON_OrientBrepShells()` requires a finite `tolerance` in `[1e-10, 1e-4]` and
`max_depth` in `[1, 20]`.  The adaptive surface integration starts from each
face's real knot intervals (so narrow knot spans and arbitrary parameter
domains are handled without fixed global sampling), uses nested Gauss-Legendre
rules with an explicit truncation-error estimate, and fails rather than
accepting an unconverged result when the subdomain budget is exhausted or a
winding number cannot be reliably classified as 0 (outside) or 1 (inside).
Bounding boxes are used only to rule containment out, never to assert it.

### Cavity conventions

Shells are numbered by their smallest original face index; the report gives,
per face, its shell, and per shell its nearest enclosing parent (`-1` for an
outer root), containment depth (outer roots are depth 0) and signed volume.
Even-depth shells point geometrically outward; odd-depth shells are cavity
walls pointing into their geometric interior.  On success `IsSolid()` is true
and `SolidOrientation()` is `+1`, describing the material's overall exterior
boundary rather than requiring every component to face outward.  The flip is
applied through `ON_Brep::FlipFace`, so analysis/render/preview mesh winding
and normals and the solid cache stay synchronized; geometry, parameters and
all BRep indices are untouched.  A failed call leaves the whole BRep and the
previous report unchanged, successful calls are idempotent, and the operation
can be repeated on a model read back from a `.3dm` file.

## Questions?

For technical support, please head over to [Discourse](https://discourse.mcneel.com/category/opennurbs).
