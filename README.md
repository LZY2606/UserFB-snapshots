# Andrew Lim's C++ 3D Software Rasterizer

Personal 3D playground program for me to test and learn 3D rendering. Source code made public in case somebody finds it helpful.
Though it is a still a very much work in progress.

You will need a C++ 11 compiler. Currently I'm developing with [Embarcadero Dev-C++](https://github.com/Embarcadero/Dev-Cpp)

All rendering is done first on a custom [ImageData](src/ImageData.h) object which holds a one-dimensional array of bytes (of type uint8_t).
Then the bytes are transferred/blitted to the native screen format. In this case, I'm testing with Win32 GDI where the bytes are
displayed with [SetDIBitsToDevice](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-setdibitstodevice).

[Download Latest Release Here](https://github.com/andrew-lim/sw3dcpp/releases/).

## Screenshots
<table style="padding:10px">
  <tr>
    <td width="50%"><img src="screenshots/screenshot01.png"/></td>
    <td width="50%"><img src="screenshots/screenshot02.png"/></td>
  </tr>
  <tr>
    <td width="50%"><img src="screenshots/screenshot03.png"/></td>
    <td width="50%"><img src="screenshots/screenshot04.png"/></td>
  </tr>
</table>

## Videos

[YouTube Playlist](https://www.youtube.com/watch?v=YPubnjG4eH8&list=PL4Pn9mFG1hxREHDD_Zxq7BTCi5jRkjrjr&ab_channel=AndrewLim)

## Features

- 4 triangle rendering algorithms: standard scanline, barycentric, and 2 optimized barycentric variants
- Displays a simple textured cube at the start
- Loading .OBJ and .MTL files with BMP/PNG support. Sample models can be loaded from the Debug menu
- Solid, Affine and Nearest Neighbour Perspective-Correct Texture Mapping
- Clipping by near plane only, or clipping by all 6 planes
- Z Buffer
- Flat and Smooth/Gourand Lighting

## Retained mode and local redraw

[RetainedRenderer](src/RetainedRenderer.h) keeps a scene of named objects and
repaints only the 8x8 tiles affected by a change, instead of redrawing the
whole canvas or erasing whole objects (which would also wipe whatever lies
behind them). Objects are copied on `set()`, including their texture, so the
caller can reuse or free the originals. The actual triangle filling still
goes through the existing `TriangleDrawer` paths.

```cpp
#include "RetainedRenderer.h"
using namespace al::graphics;

// Fixed-size canvas, one rasterization algorithm, one background color.
RetainedRenderer renderer(320, 240, TriangleDrawer::BARYCENTRIC_O1,
                          ImageData::makePixel(0, 0, 0, 255));

// A solid, unlit material. Pass an ImageData* as the last argument to make
// the material own a texture snapshot (DRAW_PERSPECTIVE / DRAW_AFFINE).
Material material(TriangleDrawer::DRAW_SOLID,
                  TriangleDrawer::LIGHTS_STYLE_NONE,
                  Vector3f(1.0f, 0.0f, 1.0f), 0 /* no texture */);

std::vector<Triangle> triangles;
triangles.push_back(Triangle(10, 10, 0, 10, 60, 0, 70, 10, 0,
                             ImageData::makePixel(220, 20, 20, 255)));

// Publish (or replace) object 7. New ids draw after existing ones; replacing
// an id keeps its draw order. Triangles and the material are copied.
renderer.set(7, triangles, material);
renderer.flush();                       // first flush initializes the canvas

renderer.set(7, movedTriangles, material); // move the object
renderer.erase(3);                          // or delete one
renderer.flush();   // only the union of old and new coverage is repainted

const ImageData& image = renderer.image();  // read-only color buffer
const ZBuffer& depth  = renderer.depth();   // read-only depth buffer
RenderStats stats     = renderer.stats();   // last flush: dirty_tiles,
                                            // candidate_visits, raster_calls
renderer.flush();   // no pending changes: zero raster work, bytes untouched
```

`TriangleDrawer` also has an optional, half-open scissor rectangle
`[x0,x1) x [y0,y1]`, disabled by default. All four fill paths and their
direct entry points honor it; outside the rectangle no color/depth is read
or written and no material is sampled, while coordinate sampling and
interpolation steps stay unchanged.

```cpp
TriangleDrawer drawer(&depthBuffer);
drawer.setScissor(16, 32, 8, 24);   // clip every triangle to this rectangle
drawer.clearScissor();              // back to drawing the whole canvas
```

## Libraries Used

- [lodepng](https://github.com/lvandeve/lodepng) for PNG loading
- [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) for .OBJ parsing
- [glm](https://github.com/g-truc/glm) was previously used for matrix math but has been replaced by custom Matrix and Vector classes. However it is still distributed together with the source code.

MIT Licensed
