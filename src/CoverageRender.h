#ifndef ANDREW_LIM_GRAPHICS_COVERAGE_RENDER_H
#define ANDREW_LIM_GRAPHICS_COVERAGE_RENDER_H

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace al { namespace graphics {

/*
A single opaque, double-sided, constant-color triangle for
CoverageRenderer. Indices refer into the shared vertex array passed to
render(); color is an RGB triple with components in [0,1].
*/
struct CoverageFace
{
  std::array<size_t, 3> indices;
  std::array<double, 3> color;
};

/*
Analytic gradients of sum(pixelAdjoints . pixels) with respect to the
inputs of CoverageRenderer::render(). vertices holds one xyzw quad per
input vertex (shared indices accumulate contributions from every face
that references them); colors holds one RGB triple per input face.
*/
struct CoverageGradient
{
  std::vector<std::array<double, 4>> vertices;
  std::vector<std::array<double, 3>> colors;
};

/*
Off-screen renderer that computes the exact area integral of the
visible surface over each pixel square [x,x+1] x [y,y+1].

Forward pass: input vertices are homogeneous clip-space coordinates.
Each face is clipped against the six homogeneous clip planes (same
ClipSpace plane sequence the production TriangleDrawer chain uses),
projected with x=(x/w+1)*width/2, y=(1-y/w)*height/2, and depth is
z/w interpolated affinely in screen space. For every point of a pixel
square the covering face with the smallest z/w wins (ties go to the
face with the smaller index in the input array); uncovered area is
filled with the background color. The output pixel is the exact
piecewise-constant visible-color area integral, kept in double.

backward() computes the analytic vector-Jacobian product of
sum(pixelAdjoints . pixels) with respect to the input vertices and
colors, including the motion of clip-space intersection points,
projection, pixel clip points and the equal-depth line where two faces
swap visibility inside a pixel. Fully hidden boundaries contribute no
gradient. Exactly degenerate zero-area regions and faces that coincide
at equal depth everywhere contribute zero coordinate gradient by
convention. Gradients are only required away from combinatorial
switches of the forward partition.
*/
class CoverageRenderer
{
public:
  struct Frame
  {
    // width*height RGB triples, row-major, each in [0,1].
    std::vector<std::array<double, 3>> pixels;
    // Owning record (computation tape + fragment bookkeeping) used by
    // backward(). Independent of the source arrays, of other frames
    // and of earlier backward() calls.
    struct Record;
    std::shared_ptr<Record> record;
  };

  // background components must be finite and in [0,1].
  // Throws std::invalid_argument on zero dimensions or bad background.
  CoverageRenderer(unsigned width, unsigned height,
                   std::array<double, 3> background);

  unsigned width() const { return width_; }
  unsigned height() const { return height_; }

  // vertices: homogeneous xyzw coordinates, finite with w > 0.
  // faces: indices into vertices, colors in [0,1].
  // Empty scenes are allowed. Throws std::invalid_argument on
  // illegal input.
  Frame render(const std::vector<std::array<double, 4>>& vertices,
               const std::vector<CoverageFace>& faces) const;

  // pixelAdjoints: one RGB triple per pixel (width*height entries).
  // Returns fresh, zero-initialized gradients; never accumulates into
  // previous results. Throws std::invalid_argument on illegal input.
  CoverageGradient
  backward(const Frame& frame,
           const std::vector<std::array<double, 3>>& pixelAdjoints) const;

private:
  unsigned width_;
  unsigned height_;
  std::array<double, 3> background_;
};

} // namespace al
} // namespace graphics

#endif
