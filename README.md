# Andrew Lim's C++ 3D Software Rasterizer

Personal 3D playground program for me to test and learn 3D rendering. Source code made public in case somebody finds it helpful.
Though it is a still a very much work in progress.

You will need a C++ 11 compiler. Currently I'm developing with [Embarcadero Dev-C++](https://github.com/Embarcadero/Dev-Cpp)

All rendering is done first on a custom [ImageData](src/ImageData.h) object which holds a one-dimensional array of bytes (of type uint8_t).
Then the bytes are transferred/blitted to the native screen format. In this case, I'm testing with Win32 GDI where the bytes are
displayed with [SetDIBitsToDevice](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-setdibitstodevice).

[Download Latest Release Here](https://github.com/andrew-lim/sw3dcpp/releases/).

## Off-screen wave optics preview

`al::graphics::WaveStack` (src/WaveStack.h) propagates a sampled complex
field between thin phase screens, so the off-screen preview can show
diffraction after a slit and how a second phase plate changes the
interference fringes. It does not open a window and uses only C++17 and the
standard library.

- **Length units.** `n`, `pitch`, `wavelength`, and every `step()` distance
  share one arbitrary length unit. `pitch` is the spacing between adjacent
  field samples, so the physical grid is `n * pitch` wide. `pitch` and
  `wavelength` must be finite and positive.
- **Periodic boundaries.** Propagation is the discrete angular spectrum with
  periodic edges. The discrete Fourier frequencies are read in FFT order and
  mapped to `[-n/2, n/2)`, i.e. `fx = kx / (n * pitch)` and
  `fy = ky / (n * pitch)`. Whatever leaves one edge of the grid re-enters at
  the opposite edge; there is no absorbing border.
- **Screen order.** Each `step(distance, masks)` first propagates freely by
  `distance`, then multiplies by the transmission of that layer. Screens are
  therefore ordered in time: reversing two screens changes the result. When
  several facets in one layer cover a pixel, the facet with the smallest
  input index owns it; later facets are ignored for that pixel. A facet with
  transmission `0` still owns its coverage. Triangles use the same
  screen-space coverage rule as `TriangleDrawer::BARYCENTRIC` (pixel centres,
  `w = 1`, `z = 0`, coordinates allowed to run off the image).

`WaveStack::field()` returns the complex field in `y*n+x` order and
`intensity()` returns its squared magnitude; neither is clamped to `[0, 1]`.
`modulate(ImageData&)` is only the final display step: it multiplies the RGB
bytes of a same-sized image by the current intensity, rounds and saturates at
255, and leaves alpha untouched. It never writes back into the complex field.

The screen capture is attached to the renderer's own barycentric fragment
submission (`TriangleDrawer::fragmentCapture`), so mask coverage is exactly
the renderer's coverage. Normal colour, depth, and texture paths behave as
before. The complex transmission bypasses the 8-bit pixel path entirely.

Run `examples/wave.cpp` to produce `aperture.ppm` and `propagated.ppm`:

```
c++ -std=c++17 -I. examples/wave.cpp src/WaveStack.cpp src/TriangleDrawer.cpp \
    src/LineDrawer.cpp src/Graphics3D.cpp src/Triangle.cpp src/ClipSpace.cpp \
    src/ImageData.cpp -o wave && ./wave .
```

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

## Libraries Used

- [lodepng](https://github.com/lvandeve/lodepng) for PNG loading
- [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) for .OBJ parsing
- [glm](https://github.com/g-truc/glm) was previously used for matrix math but has been replaced by custom Matrix and Vector classes. However it is still distributed together with the source code.

MIT Licensed
