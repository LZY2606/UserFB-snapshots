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
- Off-screen exact area-coverage renderer with an analytic adjoint (see below)

## CoverageRenderer: exact hard-coverage area integrals + adjoint

`src/CoverageRender.h` adds `al::graphics::CoverageRenderer`, an
off-screen channel for opaque, double-sided, constant-color triangles
(shared-index homogeneous vertices, per-face RGB colors). It does not
touch the four `TriangleDrawer` algorithms, and it does not extend the
texture or lighting models.

Forward pass (`render`): faces go through the same six-plane
homogeneous `ClipSpace` clipping sequence the production triangle chain
uses (kept as whole convex polygons, so no fan diagonal ever becomes an
outer contour), then project with `x=(x/w+1)*width/2`,
`y=(1-y/w)*height/2`. Each pixel is the square `[x,x+1] x [y,y+1]`. At
every interior point the covering face with the smallest `z/w` wins
(hard occlusion, no soft coverage, no softmax); `z/w` is interpolated
affinely in screen space, so two slanted planes can swap front/back
inside a single pixel. Ties in depth go to the face with the smaller
input index, and uncovered area is filled by the background. The output
pixel is the exact area integral of that piecewise-constant visible
color map, accumulated in double - not a supersampled approximation.

Backward pass (`backward`): the analytic vector-Jacobian product of
`sum(pixelAdjoints . pixels)` with respect to all input vertex
coordinates (xyzw) and face colors. The forward pass is evaluated on a
small reverse-mode tape (C++17 standard library only, no autodiff
dependency), so gradients flow through the homogeneous clip
intersection points, the projection, the pixel clip points, polygon
boolean intersections and the equal-depth line where two faces swap
order inside a pixel. Shared vertex indices accumulate contributions
from every referencing face; color gradients use the true visible
areas. Each frame owns its record: source arrays may be destroyed,
other frames may be rendered, and `backward` may be repeated - every
call returns independent, zero-based gradients.

Where the gradient does not exist: the loss is only piecewise smooth,
so derivatives are defined away from combinatorial switches of the
forward partition - a face edge exactly on a pixel corner or on another
edge, an exact depth tie along a line, a vertex exactly on a clip
plane. Exactly degenerate zero-area regions and faces that coincide at
equal depth everywhere contribute zero coordinate gradient by
convention, and fully hidden boundaries contribute nothing.

`examples/coverage_fit.cpp` fits the contour of two intersecting color
patches to a target image with a few gradient-descent steps on this
adjoint, and `tests/coverage.cpp` checks hand-computed area integrals
and finite-difference gradients.

## Libraries Used

- [lodepng](https://github.com/lvandeve/lodepng) for PNG loading
- [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) for .OBJ parsing
- [glm](https://github.com/g-truc/glm) was previously used for matrix math but has been replaced by custom Matrix and Vector classes. However it is still distributed together with the source code.

MIT Licensed
