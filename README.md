# Introduction

[![build](https://github.com/pmp-library/pmp-library/workflows/build/badge.svg)](https://github.com/pmp-library/pmp-library/actions?query=workflow%3Abuild)
[![Coverage Status](https://coveralls.io/repos/github/pmp-library/pmp-library/badge.svg?branch=master)](https://coveralls.io/github/pmp-library/pmp-library?branch=main)
[![Latest Release](https://img.shields.io/github/v/release/pmp-library/pmp-library?sort=semver)](https://github.com/pmp-library/pmp-library/releases/latest)
[![DOI](https://zenodo.org/badge/105374301.svg)](https://zenodo.org/doi/10.5281/zenodo.10866531)

The Polygon Mesh Processing Library is a modern C++ open-source library for processing and visualizing polygon surface meshes. Its main features are:

- An efficient and easy-to-use mesh data structure
- Standard algorithms such as decimation, remeshing, subdivision, or smoothing
- Ready-to-use viewers
- Seamless cross-compilation to JavaScript ([demo](https://www.pmp-library.org/demos/mpview.html))

## Get Started

Clone the repository:

```sh
git clone https://github.com/pmp-library/pmp-library.git
```

Configure and build:

```sh
cd pmp-library && mkdir build && cd build && cmake .. && make
```

Run the mesh processing app:

```sh
./mpview ../data/off/bunny.off
```

Build your own tool:

```cpp
#include <pmp/surface_mesh.h>
#include <pmp/io/io.h>

int main()
{
    pmp::SurfaceMesh mesh;
    pmp::read(mesh,"input.obj");
    // .. do awesome things with your mesh
    pmp::write(mesh,"output.obj");
}
```

## Intrinsic edge-flip transfer

`pmp::IntrinsicTransfer` (see
`src/pmp/algorithms/intrinsic_transfer.h`) supports editing a triangle
surface through intrinsic edge flips while keeping a continuous piecewise
linear scalar field consistent with the original surface.

The session owns a deep copy of the input mesh, including all custom
properties. Its **intrinsic metric** is defined by the initial 3D edge
lengths: every edge stores an intrinsic length that is independent of the
frozen 3D vertex positions. On `flip()` the two triangles adjacent to an
interior edge are unfolded into a common plane. When the unfolded
quadrilateral is non-degenerate and strictly convex, the diagonal is
flipped and the new edge is assigned the distance between the two opposite
vertices measured in that unfolding — never their 3D chord length.

The **source field** is a continuous piecewise linear function defined once
by the initial triangles and a vector of per-vertex values. `project()`
solves the consistent (full) mass-matrix L2 projection

```
M_current * u = b
```

on the current intrinsic triangulation. `M` is built from the current linear
hat functions and `b` pairs them with the source field. All areas and
integrals use intrinsic triangles, and the right-hand side is integrated
exactly for piecewise linear integrands on the common refinement of the old
and new triangulations — there is no mass lumping, nearest-point lookup,
nodal copy, or fixed resampling. Because the source always refers to the
initial surface, repeated projections do not accumulate diffusion, flipping
an edge back restores the original field, constants are preserved, and each
connected component conserves its integral independently.

```cpp
#include <pmp/algorithms/intrinsic_transfer.h>

pmp::IntrinsicTransfer session(mesh);          // deep-copies mesh and metric

if (session.flip(edge))                        // intrinsic edge flip
{
    double len = session.edge_length(edge);   // unfolded diagonal length
}

// values indexed by the initial vertex handles
std::vector<double> values(mesh.vertices_size(), 0.0);
// ... fill values at the living vertices ...
std::vector<double> projected = session.project(values);
```

Input/output arrays use the initial `vertices_size()` layout: deleted vertex
slots read back as zero and isolated living vertices keep their input value.

## Read the Docs

The [user guide](https://www.pmp-library.org/guide.html) contains all you need to get started using PMP, including a [tutorial](https://www.pmp-library.org/tutorial.html) covering mesh processing basics.

## Contribute

Contributions to PMP are welcome! There are many ways you can help: Report any [issues](https://github.com/pmp-library/pmp-library/issues) you find, help to improve the documentation, join our [discussions](https://github.com/pmp-library/pmp-library/discussions) forum, or [contribute](https://www.pmp-library.org/contributing.html) new code.

## Acknowledge

If you are using PMP for research projects, please acknowledge its use by referencing

```tex
@software{pmp23,
  author = {Sieger, Daniel and Botsch, Mario},
  title = {{The Polygon Mesh Processing Library}},
  year = {2023},
  month = aug,
  version = {3.0.0},
  doi = {10.5281/zenodo.10866532},
  url = {https://github.com/pmp-library/pmp-library}
}
```

We acknowledge that PMP evolved from our previous work on [Surface_mesh](http://dx.doi.org/10.1007/978-3-642-24734-7_29) and [OpenMesh](https://pub.uni-bielefeld.de/record/1961694).

## License

PMP is provided under a [MIT license](https://github.com/pmp-library/pmp-library/blob/master/LICENSE.txt), allowing for both open-source and commercial usage.
