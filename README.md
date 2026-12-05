# CinoLib
![MacOS](https://github.com/mlivesu/cinolib/actions/workflows/macos-build.yml/badge.svg?event=push)
![Ubuntu](https://github.com/mlivesu/cinolib/actions/workflows/ubuntu-build.yml/badge.svg?event=push)
![Linux](https://github.com/mlivesu/cinolib/actions/workflows/windows-build.yml/badge.svg?event=push)

CinoLib is a C++ library for processing polygonal and polyhedral meshes. It supports surface meshes made of triangles, quads or general polygons as well as volumetric meshes made of tetrahedra, hexahedra or general polyhedra. 

A distinctive feature of the library is that all supported meshes inherit from a unique base class that implements their common traits, permitting to deploy algorithms that operate on _abstract_ meshes that may be any of the above. This allows to implement algorithms just once and run the same code on any possible mesh, thus avoiding code duplication and reducing the debugging effort.

:boom:***CinoLib received the [Symposium on Geometry Processing Software Award](http://awards.geometryprocessing.org) in 2024***:boom:

<p align="center"><img src="cinolib_rep_image.png" width="500"></p>

## Positioning
Github hosts a whole variety of great academic libraries for mesh processing. If you do mainly geometry processing on triangle meshes, then tools like [libigl](https://libigl.github.io), [GeometryCentral](https://geometry-central.net) or [VCG](https://github.com/cnr-isti-vclab/vcglib) may be what you want. If you are interested in rendering, [Yocto/GL](https://github.com/xelatihy/yocto-gl) is extremely fast and implements many relevant algorithms. [OpenMesh](https://www.graphics.rwth-aachen.de/software/openmesh/), [CGoGN2](https://github.com/cgogn/CGoGN_2/) and [PMP](http://www.pmp-library.org) have a slightly broader scope and can handle general polygonal surfaces. For volumes, tiny portions of [libigl](https://libigl.github.io) and [GeometryCentral](https://geometry-central.net) offer rudimentary support for specific solid elements such as tetrahedra or hexahedra, but most of the library is focused on surfaces. Conversely, [OpenVolumeMesh](https://www.graphics.rwth-aachen.de/software/openvolumemesh/) and [CGoGN3](https://github.com/cgogn/CGoGN_3/) are focused on volumes and can operate on general polyhedral elements, but they do not support surface meshes. To the best of my knowledge, only [Geogram](https://github.com/BrunoLevy/geogram) has a unified data structure that can host both surface and volume elements, but it only supports hexahedra, tetrahedra, prisms and pyramids as volume cells. Differently from all these alternatives, CinoLib has a unique data structure that is designed to host any type of surface and volumetric element. If this comes handy to you, I am not aware of any existing alternative. Data structures based on combinatorial maps have the potential to offer similar capabilities, but these are not fully implemented yet ([#171](https://github.com/mlivesu/cinolib/issues/171)). Note that CinoLib trades generality for efficiency, hence all this flexibilty comes at a cost. Many optimizations that are possible when one operates on a restricted set of mesh elements cannot be applied here, especially memory-wise, where generic elements with an unpredictable number of vertices edges and faces demand the use of dynamic allocators. For this reason, in some cases CinoLib may be sligthly less efficient than the aforementioned alternatives.


## Getting started
CinoLib is header only. It does not need to be installed, all you have to do is to clone the repo with
```
git clone https://github.com/mlivesu/cinolib.git
```
and include in your C++ application the header files you need. For small projects this could already be done by instructing the compiler on where to find the library sources, e.g. with the `-I` option. For more convoluted projects it is suggested to rely on a building system such as [CMake](https://cmake.org), that can also handle optional external dependencies and compilation flags or symbols.

## Build a sample project (with CMake)
Here is an example of a toy program that reads a triangle mesh and displays it on a window
```c++
#include <cinolib/meshes/drawable_trimesh.h>
#include <cinolib/gl/glcanvas.h>

int main()
{
    using namespace cinolib;
    DrawableTrimesh<> m("bunny.obj");
    GLcanvas gui;
    gui.push(&m);
    return gui.launch();
}
```
and this is the `CMakeLists.txt` that can be used to compile it
```cmake
cmake_minimum_required(VERSION 3.2)
project(cinolib_demo)
add_executable(${PROJECT_NAME} main.cpp)
set(CINOLIB_USES_OPENGL_GLFW_IMGUI ON)
find_package(cinolib REQUIRED)
target_link_libraries(${PROJECT_NAME} cinolib)
```
Compiling should be as easy as opening a terminal in the folder containing the two files above and type
```
mkdir build
cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -Dcinolib_DIR=<absolute-path-to-cinolib>
make
```
Note that for the rendering part CinoLib uses [GLFW](https://www.glfw.org), which will be automatically installed and linked by the script `cinolib-config.cmake`, contained in the main directory of the library. The same script can automatically download and install any other external dependency, meaning that if you want to access a functionality that depends on some external library `XXX`, all you have to do is setting to `ON` a cmake variable that looks like `CINOLIB_USES_XXX`. 
Valid options are:
* `CINOLIB_USES_OPENGL_GLFW_IMGUI`, used for rendering with OpenGL
* `CINOLIB_USES_TRIANGLE`, used for polygon triangulation
* `CINOLIB_USES_TETGEN`, used for tetrahedralization
* `CINOLIB_USES_SHEWCHUK_PREDICATES`, used for exact geometric tests on input points
* `CINOLIB_USES_INDIRECT_PREDICATES`, used for exact geometric tests on implicit points
* `CINOLIB_USES_GRAPH_CUT`, used for graph clustering
* `CINOLIB_USES_BOOST`, used for 2D polygon operations (e.g. thickening, clipping, 2D booleans...)
* `CINOLIB_USES_VTK`, used just to support VTK file formats
* `CINOLIB_USES_SPECTRA`, used for matrix eigendecomposition
* `CINOLIB_USES_CGAL_GMP_MPFR`, used for rational numbers with a lazy kernel

## GUI
CinoLib is designed for researchers in computer graphics and geometry processing that need to quickly realize software prototypes that demonstate a novel algorithm or technique. In this context a simple OpenGL window and a side bar containing a few buttons and sliders are often more than enough. The library uses [ImGui](https://github.com/ocornut/imgui) for the GUI and [GLFW](https://www.glfw.org) for OpenGL rendering. Typical visual controls for the rendering of a mesh (e.g. shading, wireframe, texturing, planar slicing, ecc) are all encoded in two classes `cinolib::SurfaceMeshControls` and `cinolib::VolumeMeshControls`, that operate on surface and volume meshes respectively. To add a side bar that displays all such controls one can modify the sample progam above as follows:
```c++
#include <cinolib/meshes/drawable_trimesh.h>
#include <cinolib/gl/glcanvas.h>
#include <cinolib/gl/surface_mesh_controls.h>

int main()
{
    using namespace cinolib;
    DrawableTrimesh<> m("bunny.obj");
    GLcanvas gui;
    SurfaceMeshControls<DrawableTrimesh<>> mesh_controls(&m, &gui);
    gui.push(&m);
    gui.push(&mesh_controls);
    return gui.launch();
}
```
The canvas can host multiple mesh controls, ideally one of each mesh in the scene. Additional GUI elements that may be necessary to control the application (e.g. the parameters of your algorithm) can be added by implementing a dedicated callback:
```c++
#include <cinolib/meshes/drawable_trimesh.h>
#include <cinolib/gl/glcanvas.h>
#include <cinolib/gl/surface_mesh_controls.h>

int main()
{
    using namespace cinolib;
    DrawableTrimesh<> m("bunny.obj");
    GLcanvas gui;
    SurfaceMeshControls<DrawableTrimesh<>> mesh_controls(&m, &gui);
    gui.push(&m);
    gui.push(&mesh_controls);
    float val = 1.0, min = 0.0, max = 10.0;
    gui.callback_app_controls = [&]()
    {
        if(ImGui::Button("MyButton"))
        {
            // button clicked: do something
        }
        if(ImGui::SliderFloat("MySlider", &val, min, max))
        {
            // slider moved: do something
        }       
    };
    return gui.launch();
}
```
The full list of callbacks exposed by `GLcanvas` to interact with user events (e.g. for scene navigation, mouse picking, ecc) are:
* `callback_key_pressed(int key, int modifiers)`
* `callback_mouse_left_click(int modifiers)`
* `callback_mouse_left_click2(int modifiers)` => double click
* `callback_mouse_right_click(int modifiers)` 
* `callback_mouse_right_click2(int modifiers)` => double click
* `callback_mouse_moved(double x_pos, double y_pos)`
* `callback_mouse_scroll(double x_offset, double y_offset)`
* `callback_app_controls(void)`


## Other examples
A tutorial with detailed info on how to use the library is under developement. In the meanwhile, you can explore the [**examples**](https://github.com/mlivesu/cinolib/tree/master/examples#examples)  folder, which contains a constantly growing number of sample projects that showcase the core features of the library, and will be the backbone of the forthcoming tutorial.

## Offline multi-resolution detail editing
`cinolib::MultiresDetail` (in `cinolib/multires_detail.h`) is an offline
multi-resolution editing session for oriented, finite, non-degenerate
two-manifold triangle meshes (boundaries and multiple components are allowed).
It is built from a source `Trimesh<>` and a number of refinement levels in
`[1,3]`, owns an independent snapshot of the source, and never opens a window
or uses the GPU. Geometry only: it depends on the C++17 standard library and
the bundled Eigen. The implementation lives in `multires_detail.cpp`, while
the reusable sparse analysis machinery lives in
`detail/multires_projection.h/.cpp`; both are built as separate translation
units and are not pulled in by the header.

Each level is a real `subdivision_1_to_4` refinement of the previous one, so
the finest level has the genuine subdivided connectivity (and can be edited
further, e.g. with `edge_split`). The optional `SubdivisionParentReport`
argument of `subdivision_1_to_4` records, without altering the produced mesh,
the parent vertex/point and the parent edge endpoints of every new vertex and
the parent polygon of every output polygon, following the actual deletion and
id-swap order of the production routine.

Definitions used by the session:

* **Interpolation and rest geometry.** For level `l`, `P_l` is the midpoint
  interpolation matrix (`n_l x n_{l-1}`): one identity row per old vertex and
  two rows of weight `1/2` per edge midpoint. The rest geometry of level `l`
  is obtained by applying `P_l` to the rest geometry of level `l-1`.
* **Mass.** The fixed mass `m_{l,i}` of a vertex is one third of the sum of the
  areas of the triangles incident to it in the rest geometry of level `l`.
* **Analysis.** Given the finest geometry `H_L`, for `l = L,...,1` the session
  solves `C = argmin_C sum_i m_{l,i} ||(P_l C - H_l)_i||^2` (sparse SPD normal
  equations, factorized once at construction), sets `Q = P_l C` and
  `D = H_l - Q`, stores `D` as level-`l` detail, and passes `H_{l-1} = C`
  down. The coarse level is therefore a genuine least-squares re-solve, not a
  subset of the input vertices; `P_l^T M_l D` is zero to relative `1e-9`.
* **Local frames and anchors.** For every vertex of the predicted mesh `Q`,
  `N` is the normalized sum of the oriented twice-area vectors of its incident
  triangles. The anchor is fixed at construction: the first incident
  neighbour, by increasing vertex id, whose edge has a non-zero projection
  (`>= 1e-12` of its edge length) onto the rest tangent plane. `T` is the
  current anchor edge orthogonalized against the current `N` and normalized,
  and `B = N x T`. Details are stored as
  `(D.dot(T), D.dot(B), D.dot(N))`, so they are local and rigid-motion
  invariant.
* **Synthesis.** Starting from the coarse level, each level interpolates the
  already detailed result of the level below, recomputes `T/B/N` on that
  predicted mesh, and adds the local detail back. `set_coarse` replaces the
  coarse level and runs the same loop, keeping all details.

`analyze` and `set_coarse` are atomic (on failure the previous coarse level,
details, result and counter are preserved). Invalid sizes, levels or
non-finite values raise `std::invalid_argument`; zero-area predicted faces,
vanishing normal sums, a degenerate fixed anchor or a failed sparse solve
raise `std::runtime_error`. `factorization_count()` is the number of
numerical sparse factorizations actually performed (equal to the number of
levels after construction, and never larger). `result()` returns an immutable
`shared_ptr<const Trimesh<>>` with real connectivity, unit geometric normals
and an up-to-date bounding box, and can be saved through the ordinary OBJ
entry point. See `examples/multires_detail.cpp` for a complete two-level
workflow.

## Contributors
Marco Livesu is the creator and lead developer of the library. CinoLib has also received contributions from: Daniela Cabiddu and Tommaso Sorgente (CNR IMATI), Claudio Mancinelli and Enrico Puppo (University of Genoa), Chrystiano Araújo (UBC), Thomas Alderighi (CNR ISTI), Fabrizio Corda, Gianmarco Cherchi and Federico Meloni (University of Cagliari).

## Citing us
If you use CinoLib in your academic projects, please consider citing the library using the following 
BibTeX entry:

```bibtex
@article{cinolib,
  title   = {cinolib: a generic programming header only C++ library for processing polygonal and polyhedral meshes},
  author  = {Livesu, Marco},
  journal = {Transactions on Computational Science XXXIV},
  series  = {Lecture Notes in Computer Science},
  editor  = {Springer},
  note    = {https://github.com/mlivesu/cinolib/},
  year    = {2019},
  doi     = {10.1007/978-3-662-59958-7_4}}
```

## Acknowledgment
The software collected in CinoLib spans across a large period of time, starting from the beginning of my PhD to today. Since 2015, this work has been partly supported by various research projects, such as
* [ProMED](http://arm.mi.imati.cnr.it/imati/detail_pages.php?language=ENG&view=GEN&voice_code=PRG&fcode=WHA&ref_idk=PJ-176)
* [CHANGE](https://cordis.europa.eu/project/rcn/204834/en)
* [CAxMan](https://cordis.europa.eu/project/id/680448)
