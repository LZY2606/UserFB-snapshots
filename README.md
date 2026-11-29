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

### Finite micro-facet glints

`rasterizer/glint.h` provides a finite mixture of micro-facets that is evaluated
as a real material instead of a pre-smoothed highlight. Each `glint::Facet`
carries a UV position, a 2D normal slope `(n_x/n_z, n_y/n_z)` and a positive
spatial weight.

```cpp
struct Facet    { std::array<double,2> uv, slope; double weight; };
struct Result   { double density, error; std::size_t node_visits, facet_tests; };

glint::Distribution distribution(std::vector<glint::Facet>{ /* ... */ });

Result r = distribution.query(uv,            /* 2D surface position            */
                              {cx, cxy, cy}, /* symmetric footprint covariance */
                              slope,         /* 2D query slope                 */
                              roughness,     /* slope bandwidth (positive)     */
                              tolerance);    /* absolute density error bound   */
```

`Distribution` copies its input and builds a joint UV/slope hierarchy **once**
in the constructor. `query` adaptively subdivides that hierarchy with per-node
upper bounds of the spatial and slope kernels, so the number of facets touched
(`facet_tests`) scales with the query footprint rather than the asset size.
`density` is the normalized finite mixture

```
a_i = weight_i * exp(-0.5 (uv-uv_i)^T cov^-1 (uv-uv_i))
b_i = exp(-|slope-slope_i|^2 / (2 roughness^2)) / (2 pi roughness^2)
density = sum(a_i b_i) / sum(a_i)
```

computed in double with a shared running maximum (no common underflow, no
normal averaging before the kernel). `error` is a guaranteed absolute bound of
the returned `density` and is `<= tolerance`; `node_visits` / `facet_tests`
report the actual work including the bounding tests. An empty asset yields an
all-zero result. Invalid input (non-finite numbers, non-positive weights /
roughness / tolerance, non-positive-definite covariance) throws
`std::invalid_argument`; results outside the `double` range throw
`std::overflow_error`.

`rasterizer/glint_material.h` puts the distribution to use through the new
framebuffer derivative entry point:

```cpp
struct Sample
{
    std::array<double,2> uv, duvdx, duvdy;
    std::array<double,3> view, light;       // orthonormal TBN frame
    std::array<double,3> f0, radiance;      // f0 in [0,1]; radiance may be HDR
    double sigma, roughness, tolerance;     // sigma: positive facet width
};

std::array<double,3> glint::shade(const glint::Distribution&, const glint::Sample&);
```

`shade` builds `cov = J J^T / 12 + sigma^2 I` from `J = [duvdx, duvdy]` for the
current fragment, forms the normalized half vector `h` of the view and light in
the tangent frame, queries the slope `(-h.x/h.z, -h.y/h.z)` and evaluates
`radiance * F * D / (4 NdotV)` with `D = density / h.z^4`, a Schlick Fresnel and
unit masking. `h.z <= 0` or a view/light below the geometric normal contributes
zero; `NdotL` is only used for that hemisphere test. Because the footprint and
density are recomputed per fragment, a moved camera, a changed texture scale or
a replaced `Distribution` never reuses stale values.

To receive the screen-space derivatives, register the new callback on the
program (the plain `onFragment` callback keeps working unchanged):

```cpp
program.onFragmentDifferential([](const Uniforms& u, const Varying& in,
                                  const Varying& dx, const Varying& dy, Vec4& out)
{
    out = /* use dx/dy as the varying derivatives across one pixel */;
});
```

The derivatives are the analytic quotients of the perspective-correct
interpolation (not differences of neighbouring fragments); line primitives
report zero `dx`/`dy`. When both callbacks are set, the differential entry
point is used. `examples/glint.cpp` renders `narrow.ppm` and `wide.ppm` from an
in-memory mesh into a float HDR target; the ordinary RGBA8 quantisation path is
untouched.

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