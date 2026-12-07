# CPU Software Rasterizer

A software-rasterizer in C++, that I wrote to get a basic understanding of the OpenGL graphics pipeline.

![alt](img/banner.png)
l.t.r. ["Sad toaster"](https://skfb.ly/on9Dn) by tasha.lime, ["Coatlicue"](https://sketchfab.com/3d-models/coatlicue-dd61c5e8c8734d9399d57c2ad04ec226) by aptass, ["Gameboy Cartridge"](https://sketchfab.com/3d-models/gameboy-cartridge-7c0160c8097a43e0a5e146bf4d7e01a1) by Karolina D, ["Demon Skull"](https://sketchfab.com/3d-models/demon-skull-0cb0efd8bd8a405f89ce5f757ecf6e8d) by Auxiar Molkhun

## Features

- C++ implementation
  - [x] generic vertex and fragment attributes
  - [x] programmable vertex and fragment shader (functors)
  - [x] generic framebuffer targets (for "offscreen" rendering) 
  - [x] small math library (2D, 3D, 4D vectors and 2x2, 3x3, 4x4 matrices)
  - [x] .obj and .mat loading
  - [x] GLFW/OpenGL viewer (uploads framebuffer each frame)
- Rasterizer
  - [x] perspective-correct attribute interpolation
  - [x] z-buffering
  - [x] texture sampler filter (nearest, linear)
  - [x] texture sampler wrapping (repeat, edge) 
  - [x] face culling
  - [x] custom framebuffer
  - [x] line rendering (wireframe rendering)
  - [x] mip map generation
  - [ ] mip map level computation
  - [ ] anisotropic filtering
  - [ ] cubemap
- Examples
  - [x] minimal examples
    - [x] colored triangle
    - [x] index buffer
    - [x] texture and sampler
    - [x] custom framebuffer
    - [x] glfw/gl viewer
    - [x] model loading
  - [x] Blinn-Phong illumination
  - [x] Cel Shading with depth buffer edge detection
  - [x] Normal Mapping
  - [x] Shadow Mapping
  - [X] Screen Space Ambient Occlusion
  - [X] Physically-based rendering + offline pre-integration    

## Examples

### Minimal setup (colored triangle)

Similar to traditional Graphic APIs we define the input and output of the shader stages, i.e. the data passing through the rasterization pipeline.

All members from `Varying` contained in the `VARYING(...)` macro are interpolated per fragment by the rasterizer.
Note, that it is mandatory to have a `Vec4 position` interpolated attribute.
```cpp
/* vertex data -> input to draw call (via Buffer) */
struct Vertex
{
    Vec3 pos;
    Vec3 color;
};

/*
 * Output of vertex stage, Input to fragment stage
 * -> position is mandatory
 * -> members to interpolate are declared by VARYING macro (member need scalar multiplication, and addition)
*/
struct Varying
{
    Vec4 position;
    Vec3 color;

    VARYING(position, color);
};

/* uniform struct accessable from both "shaders" */
struct Uniforms {};
```
Vertex and fragment shaders are written as function objects which need to be set accordingly with `onVertex` and `onFragment` (currently no default shader).
```cpp
Program<Vertex, Varying, Uniforms> program;
program.onVertex([](const Uniforms& uniform, const Vertex& in, Varying& out)
{
    out.position = Vec4(in.pos, 1.0f);
    out.color = in.color;
});

program.onFragment([](const Uniforms& uniform, const Varying& in, Vec4& out)
{
    out = Vec4(in.color, 1.0f);
});
```

Mesh data is provided to the renderer with a `Buffer` object.

```cpp
Buffer<Vertex> buffer;
buffer.primitive = ePrimitive::TRIANGLES;
buffer.vertices = { { {-0.5, -0.5, 0.5}, {1.0, 0.0, 0.0} },
                    { { 0.5, -0.5, 0.5}, {0.0, 1.0, 0.0} },
                    { { 0.0,  0.5, 0.5}, {0.0, 0.0, 1.0} } };

```
An instance of `Renderer` contains a default framebuffer with a color and depth target.

After clearing the framebuffer, a draw call can be submitted with the previously defined shader program and vertex buffer.

<img src="img/00_triangle.png" align="right" height=250px>

```cpp
/* rasterizer with framebuffer size */
Renderer rasterizer(480, 480);

/* clear framebuffer */
rasterizer.framebuffer().clear(Vec4(0, 0, 0, 1));

/* submit draw call */
rasterizer.draw(program, buffer);

/* save framebuffer as .png */
rasterizer.framebuffer().color().save("00_triangle.png");

```
## Glint microfacet preview

Approximating a glossy surface by pre-blurring the micro-facets hides the
view-dependent sparkle. The `glint` component instead keeps the finite
micro-facets as an explicit asset and filters them by a per-fragment UV
footprint, so a moving camera produces real glints while zooming out widens
the footprint and smooths them out.

### `glint::Distribution` (`rasterizer/glint.h`)

```cpp
struct Facet { std::array<double,2> uv, slope; double weight; };

glint::Distribution distribution(facets);   // copies and owns the input

auto r = distribution.query(uv, {cxx, cxy, cyy}, slope, roughness, tolerance);
// r.density, r.error, r.node_visits, r.facet_tests
```

* `Facet`s are finite anchors: a UV position, a slope-space position and a
  positive weight.
* The density is the finite mixture

  ```
  a_i     = weight_i * exp(-0.5 (uv - uv_i)^T cov^-1 (uv - uv_i))
  b_i     = exp(-|slope - slope_i|^2 / (2 roughness^2)) / (2 pi roughness^2)
  density = sum_i a_i b_i / sum_i a_i
  ```

  evaluated in double with a log-scaled accumulation, so a common factor below
  the double exponent never turns a non-empty asset into an empty one. The
  normals are never averaged before the kernel is applied.
* The constructor builds a joint UV/slope hierarchy once. `query` refines it
  adaptively with rigorous node bounds, so it neither scans every facet nor
  rebuilds a tree per query and does not use a fixed cut-off radius.
  `error` is an absolute upper bound on the final normalized density error and
  is always `<= tolerance`. `node_visits` / `facet_tests` report the actual
  number of node visits and single-facet evaluations (including those spent
  proving the bound).
* An empty asset returns an all-zero result. Non-finite input, non-positive
  weights/roughness/tolerance or a non-positive-definite covariance throw
  `std::invalid_argument`; a density outside the `double` range throws
  `std::overflow_error`.

### Derivative callback

`Program` gained `onFragmentDifferential`, which receives the original
uniforms, the interpolated varying, its screen-space derivatives `dx` and `dy`,
and the original output reference:

```cpp
program.onFragmentDifferential([](const Uniforms& u, const Varying& in,
                                  const Varying& dx, const Varying& dy, Vec4& out)
{
    // dx.uv / dy.uv are the true perspective-quotient derivatives
});
```

The ordinary `onFragment` callback keeps working. When both are installed the
differential entry takes priority. Triangles use the real derivative of the
perspective-corrected barycentrics; line primitives report zero `dx`/`dy`.
Neighbouring-fragment depth or attributes are never differenced.

### `glint::shade` (`rasterizer/glint_material.h`)

```cpp
struct Sample {
    std::array<double,2> uv, duvdx, duvdy;
    std::array<double,3> view, light, f0, radiance; // orthonormal TBN
    double sigma, roughness, tolerance;
};

std::array<double,3> rgb = glint::shade(distribution, sample);
```

The fragment shader reads the current UV and the current TBN, then forms
`J = [duvdx duvdy]` and `cov = J J^T / 12 + sigma^2 I`. `view` and `light` are
finite unit directions in the fragment's orthonormal TBN; the normalized
half-vector is `h`. If `h.z <= 0` or either direction is on the geometric
back side, the contribution is zero. Otherwise the material queries the slope
`(-h.x/h.z, -h.y/h.z)` and evaluates `D = density / h.z^4` with a Schlick
Fresnel, unit masking `G = 1`, and `radiance * F * D / (4 * NdotV)`. `NdotL`
is used only for the hemisphere test and is not multiplied in again. `f0` is
per-RGB in `[0,1]`; the light colour may exceed 1.

The material writes HDR values: use a floating-point framebuffer such as
`Framebuffer<Vec4, Depth>` to keep them, while the default `RGBA8` target
quantises exactly as before. Changing the camera, texture scale or the
distribution between draws produces new footprints and densities; nothing is
cached from a previous frame.

### Example

`examples/glint.cpp` renders a fixed in-memory asset at two texture scales into
`narrow.ppm` and `wide.ppm` (both 64x64 P6) and prints the finite peak and mean
of each image:

```
example <output-directory>
```

## Results

Model Loading and Texture Mapping ("Sad toaster" [Link](https://skfb.ly/on9Dn) by tasha.lime.)
![alt](img/example_model.jpg)

Blinn-Phong Illumination with diffuse, normal and ambient occlusion map ("Demon Skull" [Link](https://sketchfab.com/3d-models/demon-skull-0cb0efd8bd8a405f89ce5f757ecf6e8d) by Auxiar Molkhun)
![alt](img/example_ao_map.png)

Physically-based rendering with pre-integrated irradiance and radiance maps ("Bilora Bella 46 Camera" [Link](https://sketchfab.com/3d-models/dae-bilora-bella-46-camera-game-ready-asset-eeb9d9f0627f4783b5d16a8732f0d1a4) by [Martijn Vaes](https://sketchfab.com/MartijnVaes) licensed under [CC-BY-4.0](http://creativecommons.org/licenses/by/4.0/))
![alt](img/example_pbr.png)

Cel-Shading with post-process edge detection on the depth buffer ("Bird" [Link](https://sketchfab.com/3d-models/bird-e63479b07d8c4ae6a69b34247d572299)
 by [Václav Pleticha](https://sketchfab.com/klidas8) licensed under [CC-BY-4.0](http://creativecommons.org/licenses/by/4.0/))
![alt](img/example_cel_shading.png)

Shadow Mapping (based on "low poly house" [Link](https://sketchfab.com/3d-models/low-poly-house-02635c7c191848699e88085c2ab27538) by [cofitelle](https://sketchfab.com/cofitelle) licensed under CC-BY-4.0 [CC-BY-4.0](http://creativecommons.org/licenses/by/4.0/))
![alt](img/example_shadow_mapping.png)

Screen-space ambient occlussion ("Pokemon FireRed - Player's Room" [Link](https://sketchfab.com/3d-models/pokemon-firered-players-room-b23b6b253207463c97db2a7092adff74) by [Wesai](https://sketchfab.com/Wesai) licensed under [CC-BY-4.0](http://creativecommons.org/licenses/by/4.0/))
![alt](img/example_ssao.png)

## :books: Useful Resources
[Tiny Renderer](https://github.com/ssloy/tinyrenderer/wiki/Lesson-0:-getting-started)   
[Scratchpixel Lesson](https://www.scratchapixel.com/lessons/3d-basic-rendering/rasterization-practical-implementation/overview-rasterization-algorithm.html)
[Rasterator](https://github.com/diharaw/Rasterator)   
[SRPBR](https://github.com/niepp/srpbr)   
[Stack Overflow Perspective Interpolation](https://stackoverflow.com/questions/24441631/how-exactly-does-opengl-do-perspectively-correct-linear-interpolation)   
[learnopengl Tutorials](https://learnopengl.com/PBR/Lighting)   
[IBL Blogpost by Bruno Opsenica](https://bruop.github.io/ibl/)