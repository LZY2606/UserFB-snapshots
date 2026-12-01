*This project is minimally maintained.*

# Libtess2

Version 1.0.3

This is refactored version of the original libtess which comes with the GLU
reference implementation. The code is good quality polygon tesselator and
triangulator. The original code comes with rather horrible interface and its'
performance suffers from lots of small memory allocations. The main point of the
refactoring has been the interface and memory allocation scheme.

A lot of the GLU tesselator documentation applies to Libtess2 too (apart from
the API), check out The OpenGL Programming Guide (the "Red Book"), Chapter 11:
Tessellators and Quadrics.

Simple bucketed memory allocator (see Graphics Gems III for reference) was added
which speeds up the code by order of magnitude (tests showed 15 to 50 times
improvement depending on data). The API allows the user to pass his own
allocator to the library. It is possible to configure the library so that the
library runs on predefined chunk of memory.

The API was changed to loosely resemble the OpenGL vertex array API. The
processed data can be accessed via getter functions. The code is able to output
contours, polygons and connected polygons. The output of the tesselator can be
also used as input for new run. I.e. the user may first want to calculate an
union all the input contours and the triangulate them.

The code is released under SGI FREE SOFTWARE LICENSE B Version 2.0.
https://directory.fsf.org/wiki/License:SGIFreeBv2

[Premake](https://premake.github.io/docs/Using-Premake/) can be used to generate
Makefiles or project definition files in various configurations, which it puts
in a `Build/` subdirectory in the checkout. The project/directory structure is:

*   `libtess2`
    -   `Source/` contains the source files and internal headers.
    -   `Include/` contains the header files in the public API.
*   `example`
    -   `Example/` contains a GUI example app.
    -   `Bin/` contains binary assets for the example app.
    -   `Contrib/` contains dependencies for the example app.
*   There is a separate Bazel build, to support testing.
    -   `Tests/` contains the tests.

Mikko Mononen memon@inside.org

## Layered boolean entry (`tessAddContourLayer` / `tessTesselateLayers`)

The plain `tessAddContour()` + `tessTesselate()` path treats every contour as
one set with a single winding rule and produces no per-element layer data.
The layered entry cuts **all** contours of up to 8 material layers in a single
run of the existing half-edge mesh and line sweep: each half-edge carries an
independent directed winding delta per layer and each sweep region accumulates
a per-layer winding count. Geometry is never re-run per layer and no second
clipping library is involved.

```c
void tessAddContourLayer(TESStesselator* tess, int layer, int size,
                         const void* pointer, int stride, int count);
int  tessTesselateLayers(TESStesselator* tess, int layerCount,
                         const int* rules, const unsigned char* accept,
                         int elementType, int polySize, int vertexSize,
                         const TESSreal* normal);
const unsigned int* tessGetElementLayerMasks(TESStesselator* tess);
```

* `layer` is in `0..7`; `layerCount` is in `1..8`. Every layer tag collected
  since the last successful tessellation (plain `tessAddContour()` is layer 0)
  must be smaller than `layerCount`.
* `rules` has `layerCount` entries, each one of the five existing
  `TessWindingRule` values. For every arrangement region, bit `i` of its mask
  is set exactly when `rules[i]` accepts layer `i`'s directed winding number.
  Coincident or oppositely directed edges of different layers keep separate
  counters, so cross-layer reverse coincidence never cancels layer identity;
  `TESS_REVERSE_CONTOURS` still reverses every layer's winding.
* `accept` has `1 << layerCount` entries; `accept[mask] == 0` discards the
  region and a non-zero value keeps it. `accept[0]` must be 0. The
  intersection / union / difference of layer occupancies is expressed purely
  through this table (e.g. `accept[3] = 1` selects only the overlap of layers
  0 and 1).
* For `TESS_POLYGONS` and `TESS_CONNECTED_POLYGONS`,
  `tessGetElementLayerMasks()` returns `tessGetElementCount()` `unsigned int`
  values, one per output element, in the same element order. Every polygon
  keeps one constant mask; convex face merging and the optional CDT edge flip
  never merge or flip across an edge whose two faces carry different masks, so
  material interfaces between adjacent, jointly drawn regions are preserved.
  Connectivity arrays keep the old layout and may still cross material
  interfaces.
* `TESS_BOUNDARY_CONTOURS` outputs only the overall outer/inner boundaries of
  the accepted union (internal material lines are removed); its mask query is
  empty (`NULL`). The mask query is also empty before the first layered
  tessellation, after a failed call, after the plain `tessTesselate()` entry,
  and for a successful zero-element result.
* Invalid configuration (bad layer count/rule/element type/poly size, null
  tables, `accept[0] != 0`, or a used layer `>= layerCount`) returns 0 and sets
  `TESS_STATUS_INVALID_INPUT`; all query results are cleared. An object that
  failed can still be deleted with `tessDeleteTess()`. Output storage is
  allocated through the supplied `TESSalloc`; allocation failure is reported
  via `TESS_STATUS_OUT_OF_MEMORY` without exposing partial arrays, and the
  object remains safe to delete. A successful run releases the previous mesh
  and result arrays; reusing the object collects a fresh contour set with no
  residual layer state.

Compatibility scope: the new entry is C99 and uses the same `TESSreal`
(`float`) coordinate precision and `TESS_MAX_VALID_INPUT_VALUE` (`1<<23`)
input range as the original library. Inputs are finite XY contours with the
explicit normal `(0,0,1)` (any finite normal is accepted by the shared
projection code); self-intersections, touches, collinear partial overlap,
multiple contours per layer and cross-layer reverse coincident edges are
supported by the existing sweep robustness mechanisms. The scalar
`tessAddContour()` / `tessTesselate()` API and its output layout are unchanged
and never produce layer masks. `Tests/layer_boolean.c` registers the
`layers`, `interfaces` and `lifecycle` groups for `task_support/driver.c`, and
`Example/layer_boolean.c` renders three intersecting regions as a mask-colored
P6 PPM.
