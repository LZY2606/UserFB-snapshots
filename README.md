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

## Layered (multi-material) fill

In addition to the single-set `tessTesselate()`, the library can tessellate
several independent contour *layers* in one pass and label every output face
with the set of layers that occupy it. This is intended for offline vector
material baking where the intersections, unions and differences of the
contour sets decide which parts get painted.

Each layer keeps its own directed winding number. The arrangement of all
contours is built by a single sweep (the existing half-edge mesh and sweep
line), so the geometry is not recomputed once per layer and no extra clipping
library is involved.

* `tessAddContourLayer(tess, layer, size, pointer, stride, count)` adds a
  contour to layer `layer` (0..7). Contours added with the ordinary
  `tessAddContour()` belong to layer 0. Per-layer winding is tracked
  independently: coincident contours from different layers with opposite
  orientation neutralize each other only in the aggregate winding used by the
  sweep geometry, never in their per-layer identity. `TESS_REVERSE_CONTOURS`
  reverses every layer's winding as before.
* `tessTesselateLayers(tess, layerCount, rules, accept, elementType, polySize,
  vertexSize, normal)` runs the layered fill.
  - `layerCount` is 1..8; every contour added must use a smaller layer index.
  - `rules[layerCount]` gives one of the five existing winding rules per
    layer. Bit `i` of a region's mask is set when layer `i`'s winding number
    passes `rules[i]`.
  - `accept[1 << layerCount]` selects regions: a region is kept only when
    `accept[mask]` is non-zero. `accept[0]` must be zero. This table expresses
    intersection (keep the all-layers mask), union (keep every non-zero mask)
    and difference (keep the masks of one set minus another).
  - The layered entry only accepts finite XY contours and the explicit normal
    `(0,0,1)`. Invalid configuration returns 0 with
    `TESS_STATUS_INVALID_INPUT` and clears the query results; a failed object
    remains safe to delete.
* `tessGetElementLayerMasks(tess)` returns one occupancy mask per output
  element (length `tessGetElementCount()`) for `TESS_POLYGONS` and
  `TESS_CONNECTED_POLYGONS`. Every polygon carries a single uniform mask.

### Material interfaces

Two adjacent kept regions whose layer sets differ are separated by a material
interface. The interface is preserved by every output stage: convex face
merging (`polySize > 3`) never joins faces with different masks, and the
optional Constrained Delaunay pass never flips an interface edge. Polygon
adjacency still crosses an interface, so neighbour links remain bidirectional.
`TESS_BOUNDARY_CONTOURS` outputs only the outer and interior boundaries of the
whole kept region; it does not trace internal material lines and its mask
query is empty.

The mask array is owned by the tesselator and is invalidated by the next
tessellation or by `tessDeleteTess()`. The query is empty initially, after a
failure, after boundary contours, and after the scalar `tessTesselate()` entry
(which still treats all contours as one set and never produces masks). A
successful tessellation with an empty accepted region reports an element count
of zero.

See `Example/layer_boolean.c` for a small program that colours three
overlapping layers by their masks into a P6 PPM image.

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
