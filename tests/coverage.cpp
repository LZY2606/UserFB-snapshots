// Tests for al::graphics::CoverageRenderer (src/CoverageRender.h).
// Registered through task_cases/task_case_count; task_support/driver.c
// provides main(). No main() here.
#include "src/CoverageRender.h"
#include "task_support/check.h"
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

using namespace al::graphics;

namespace {

bool pixelEq(const std::array<double,3>& p, double r, double g, double b,
             double tol = 1e-8)
{
  return std::fabs(p[0]-r) <= tol &&
         std::fabs(p[1]-g) <= tol &&
         std::fabs(p[2]-b) <= tol;
}

std::vector<std::array<double,3>> makeAdj(size_t n)
{
  std::vector<std::array<double,3>> adj(n);
  for (size_t i=0; i<n; ++i) {
    for (int c=0; c<3; ++c) {
      adj[i][c] = 0.35 + 0.2*std::sin(0.7*(double)i + 1.3*c)
                       + 0.05*std::cos(1.9*(double)i);
    }
  }
  return adj;
}

double lossOf(const std::vector<std::array<double,3>>& pixels,
              const std::vector<std::array<double,3>>& adj)
{
  double s = 0.0;
  for (size_t i=0; i<pixels.size(); ++i) {
    for (int c=0; c<3; ++c) {
      s += pixels[i][c]*adj[i][c];
    }
  }
  return s;
}

// Analytic backward() vs two-step central finite differences of
// sum(adjoints . pixels). Tolerance: 2e-5 absolute + 2e-5 relative.
int fdCheck(const CoverageRenderer& r,
            std::vector<std::array<double,4>> vertices,
            std::vector<CoverageFace> faces,
            const std::vector<std::array<double,3>>& adj)
{
  CoverageRenderer::Frame frame = r.render(vertices, faces);
  CoverageGradient g = r.backward(frame, adj);
  const double hs[2] = {1e-4, 2e-5};
  for (size_t v=0; v<vertices.size(); ++v) {
    for (int k=0; k<4; ++k) {
      for (int hi=0; hi<2; ++hi) {
        const double h = hs[hi];
        const double orig = vertices[v][k];
        vertices[v][k] = orig + h;
        const double lp = lossOf(r.render(vertices, faces).pixels, adj);
        vertices[v][k] = orig - h;
        const double lm = lossOf(r.render(vertices, faces).pixels, adj);
        vertices[v][k] = orig;
        const double fd = (lp - lm)/(2*h);
        const double an = g.vertices[v][k];
        TASK_CHECK(std::fabs(fd-an) <= 2e-5 + 2e-5*std::fabs(an));
      }
    }
  }
  for (size_t f=0; f<faces.size(); ++f) {
    for (int k=0; k<3; ++k) {
      for (int hi=0; hi<2; ++hi) {
        const double h = hs[hi];
        const double orig = faces[f].color[k];
        faces[f].color[k] = orig + h;
        const double lp = lossOf(r.render(vertices, faces).pixels, adj);
        faces[f].color[k] = orig - h;
        const double lm = lossOf(r.render(vertices, faces).pixels, adj);
        faces[f].color[k] = orig;
        const double fd = (lp - lm)/(2*h);
        const double an = g.colors[f][k];
        TASK_CHECK(std::fabs(fd-an) <= 2e-5 + 2e-5*std::fabs(an));
      }
    }
  }
  return 0;
}

template <class F>
bool throwsInvalid(F f)
{
  try {
    f();
  }
  catch (const std::invalid_argument&) {
    return true;
  }
  catch (...) {
    return false;
  }
  return false;
}

// ---------------------------------------------------------- integral

// A thin sub-pixel sliver of one pixel: exact covered area 1/8.
int case_integral_subpixel_sliver()
{
  CoverageRenderer r(2, 2, {{0.1, 0.2, 0.3}});
  std::vector<std::array<double,4>> v = {
    {-1.0, 1.0, 0.0, 1.0},   // screen (0, 0)
    {-0.75, 1.0, 0.0, 1.0},  // screen (0.25, 0)
    {-1.0, 0.0, 0.0, 1.0},   // screen (0, 1)
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{1.0, 0.0, 0.0}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  // Covered area of pixel (0,0) is 0.5*0.25*1 = 0.125.
  TASK_CHECK(pixelEq(frame.pixels[0],
                     0.125 + 0.875*0.1, 0.875*0.2, 0.875*0.3));
  TASK_CHECK(pixelEq(frame.pixels[1], 0.1, 0.2, 0.3));
  TASK_CHECK(pixelEq(frame.pixels[2], 0.1, 0.2, 0.3));
  TASK_CHECK(pixelEq(frame.pixels[3], 0.1, 0.2, 0.3));
  return 0;
}

// Homogeneous w != 1 vertices project to a half-image triangle.
int case_integral_homogeneous_w()
{
  CoverageRenderer r(2, 2, {{0.2, 0.4, 0.6}});
  std::vector<std::array<double,4>> v = {
    {-2.0, 2.0, 0.0, 2.0}, // screen (0,0)
    { 1.0, 1.0, 0.0, 1.0}, // screen (2,0)
    {-1.0,-1.0, 0.0, 1.0}, // screen (0,2)
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.9, 0.8, 0.7}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  TASK_CHECK(pixelEq(frame.pixels[0], 0.9, 0.8, 0.7));       // fully covered
  TASK_CHECK(pixelEq(frame.pixels[1], 0.55, 0.6, 0.65));     // half covered
  TASK_CHECK(pixelEq(frame.pixels[2], 0.55, 0.6, 0.65));     // half covered
  TASK_CHECK(pixelEq(frame.pixels[3], 0.2, 0.4, 0.6));       // empty
  return 0;
}

// Two slanted planes swap front/back order along a line that crosses
// the single pixel at x = 0.75: blue wins 3/4, red wins 1/4.
int case_integral_depth_swap_in_pixel()
{
  CoverageRenderer r(1, 1, {{0.0, 0.0, 0.0}});
  std::vector<std::array<double,4>> v = {
    {-3.0,-3.0, 0.35, 1.0}, {6.0,-3.0,-0.55, 1.0}, {-3.0, 6.0, 0.35, 1.0},
    {-3.0,-3.0,-0.35, 1.0}, {6.0,-3.0, 0.55, 1.0}, {-3.0, 6.0,-0.35, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{1.0, 0.0, 0.0}}},
    CoverageFace{{{3,4,5}}, {{0.0, 0.0, 1.0}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 1);
  TASK_CHECK(pixelEq(frame.pixels[0], 0.25, 0.0, 0.75));
  return 0;
}

// Three stacked opaque layers; each wins exactly one third of the pixel.
int case_integral_three_layer_occlusion()
{
  CoverageRenderer r(1, 1, {{0.0, 0.0, 0.0}});
  const double t = 1.0/3.0;
  std::vector<std::array<double,4>> v = {
    {-3.0,-3.0, 0.5, 1.0}, {6.0,-3.0, 0.5, 1.0}, {-3.0, 6.0, 0.5, 1.0},
    { t, 3.0, 0.0, 1.0}, { t,-3.0, 0.0, 1.0}, {-4.0, 0.0, 0.0, 1.0},
    {-t, 3.0,-0.5, 1.0}, {-t,-3.0,-0.5, 1.0}, {-4.0, 0.0,-0.5, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{1.0, 0.0, 0.0}}},
    CoverageFace{{{3,4,5}}, {{0.0, 1.0, 0.0}}},
    CoverageFace{{{6,7,8}}, {{0.0, 0.0, 1.0}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 1);
  TASK_CHECK(pixelEq(frame.pixels[0], t, t, t));
  return 0;
}

// Same scene with every face's winding reversed: identical result.
int case_integral_reversed_winding()
{
  CoverageRenderer r(1, 1, {{0.0, 0.0, 0.0}});
  const double t = 1.0/3.0;
  std::vector<std::array<double,4>> v = {
    {-3.0,-3.0, 0.5, 1.0}, {6.0,-3.0, 0.5, 1.0}, {-3.0, 6.0, 0.5, 1.0},
    { t, 3.0, 0.0, 1.0}, { t,-3.0, 0.0, 1.0}, {-4.0, 0.0, 0.0, 1.0},
    {-t, 3.0,-0.5, 1.0}, {-t,-3.0,-0.5, 1.0}, {-4.0, 0.0,-0.5, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{2,1,0}}, {{1.0, 0.0, 0.0}}},
    CoverageFace{{{5,4,3}}, {{0.0, 1.0, 0.0}}},
    CoverageFace{{{8,7,6}}, {{0.0, 0.0, 1.0}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 1);
  TASK_CHECK(pixelEq(frame.pixels[0], t, t, t));
  return 0;
}

// One triangle crossing the near plane (z/w < -1) and the left plane
// (x/w < -1). Hand-computed clipped areas per pixel: 5/6, 1/3, 1/12, 0.
int case_integral_near_side_clip()
{
  const std::array<double,3> bg{{0.05, 0.05, 0.05}};
  CoverageRenderer r(2, 2, bg);
  std::vector<std::array<double,4>> v = {
    {-2.0, 1.0,-2.0, 1.0},
    { 1.0, 1.0, 0.0, 1.0},
    {-2.0,-1.0, 0.0, 1.0},
  };
  const std::array<double,3> c{{0.8, 0.4, 0.2}};
  std::vector<CoverageFace> f = { CoverageFace{{{0,1,2}}, c} };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  const double areas[4] = {5.0/6.0, 1.0/3.0, 1.0/12.0, 0.0};
  for (int p=0; p<4; ++p) {
    for (int k=0; k<3; ++k) {
      TASK_CHECK(std::fabs(frame.pixels[p][k]
                 - (bg[k] + areas[p]*(c[k]-bg[k]))) <= 1e-8);
    }
  }
  return 0;
}

// Exactly equal depths: the face with the smaller input index wins.
int case_integral_depth_tie_index()
{
  CoverageRenderer r(1, 1, {{0.0, 0.0, 0.0}});
  std::vector<std::array<double,4>> v = {
    { 0.0, 3.0, 0.0, 1.0}, { 0.0,-3.0, 0.0, 1.0}, {-6.0, 0.0, 0.0, 1.0},
    {-3.0,-3.0, 0.0, 1.0}, { 6.0,-3.0, 0.0, 1.0}, {-3.0, 6.0, 0.0, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{1.0, 0.0, 0.0}}}, // covers left half, z=0
    CoverageFace{{{3,4,5}}, {{0.0, 0.0, 1.0}}}  // covers everything, z=0
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 1);
  TASK_CHECK(pixelEq(frame.pixels[0], 0.5, 0.0, 0.5));
  return 0;
}

// A triangle covering the whole image reproduces its color exactly.
int case_integral_full_cover()
{
  CoverageRenderer r(2, 2, {{0.7, 0.1, 0.1}});
  std::vector<std::array<double,4>> v = {
    {-3.0,-3.0, 0.2, 1.0}, {6.0,-3.0, 0.2, 1.0}, {-3.0, 6.0, 0.2, 1.0}
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.3, 0.6, 0.9}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  for (int p=0; p<4; ++p) {
    TASK_CHECK(pixelEq(frame.pixels[p], 0.3, 0.6, 0.9, 1e-12));
  }
  return 0;
}

// ---------------------------------------------------------- boundary

// Single triangle, branch-stable position: xyzw and color gradients.
int case_boundary_single_triangle()
{
  CoverageRenderer r(4, 4, {{0.15, 0.25, 0.35}});
  std::vector<std::array<double,4>> v = {
    {-0.83, 0.91, 0.1, 1.0},
    { 0.77, 0.43, 0.1, 1.0},
    {-0.21,-0.87, 0.1, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.8, 0.3, 0.5}}}
  };
  return fdCheck(r, v, f, makeAdj(16));
}

// A fully hidden face contributes exactly zero gradient; a partially
// occluded face and the occluder are finite-difference checked.
int case_boundary_hidden_and_partial()
{
  CoverageRenderer r(2, 2, {{0.1, 0.1, 0.2}});
  std::vector<std::array<double,4>> v = {
    { 0.15, 3.0,-0.2, 1.0}, { 0.15,-3.0,-0.2, 1.0}, {-6.0, 0.0,-0.2, 1.0},
    {-0.8,-0.5, 0.4, 1.0}, {-0.2,-0.5, 0.4, 1.0}, {-0.5, 0.5, 0.4, 1.0},
    {-0.3,-0.6, 0.4, 1.0}, { 0.6,-0.4, 0.4, 1.0}, { 0.1, 0.7, 0.4, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.9, 0.2, 0.2}}}, // front, covers x <= 0.15
    CoverageFace{{{3,4,5}}, {{0.2, 0.9, 0.2}}}, // fully hidden behind it
    CoverageFace{{{6,7,8}}, {{0.2, 0.2, 0.9}}}  // partially visible
  };
  const std::vector<std::array<double,3>> adj = makeAdj(4);
  CoverageRenderer::Frame frame = r.render(v, f);
  CoverageGradient g = r.backward(frame, adj);
  TASK_CHECK(g.vertices.size() == 9 && g.colors.size() == 3);
  // The fully hidden face 1: every boundary is hidden -> exactly zero.
  for (int k=0; k<4; ++k) {
    for (int vtx=3; vtx<6; ++vtx) {
      TASK_CHECK(g.vertices[vtx][k] == 0.0);
    }
  }
  for (int k=0; k<3; ++k) {
    TASK_CHECK(g.colors[1][k] == 0.0);
  }
  // The occluder and the partially visible face: FD-check their
  // vertices (skip the hidden vertices 3..5) and all face colors.
  const double hs[2] = {1e-4, 2e-5};
  for (size_t vtx=0; vtx<v.size(); ++vtx) {
    if (vtx >= 3 && vtx < 6) {
      continue;
    }
    for (int k=0; k<4; ++k) {
      for (int hi=0; hi<2; ++hi) {
        const double h = hs[hi];
        const double orig = v[vtx][k];
        v[vtx][k] = orig + h;
        const double lp = lossOf(r.render(v, f).pixels, adj);
        v[vtx][k] = orig - h;
        const double lm = lossOf(r.render(v, f).pixels, adj);
        v[vtx][k] = orig;
        const double fd = (lp - lm)/(2*h);
        const double an = g.vertices[vtx][k];
        TASK_CHECK(std::fabs(fd-an) <= 2e-5 + 2e-5*std::fabs(an));
      }
    }
  }
  for (size_t fi=0; fi<f.size(); ++fi) {
    for (int k=0; k<3; ++k) {
      for (int hi=0; hi<2; ++hi) {
        const double h = hs[hi];
        const double orig = f[fi].color[k];
        f[fi].color[k] = orig + h;
        const double lp = lossOf(r.render(v, f).pixels, adj);
        f[fi].color[k] = orig - h;
        const double lm = lossOf(r.render(v, f).pixels, adj);
        f[fi].color[k] = orig;
        const double fd = (lp - lm)/(2*h);
        const double an = g.colors[fi][k];
        TASK_CHECK(std::fabs(fd-an) <= 2e-5 + 2e-5*std::fabs(an));
      }
    }
  }
  return 0;
}

// Two triangles of one quad share two vertices; gradients must reduce
// onto the shared indices.
int case_boundary_shared_indices()
{
  CoverageRenderer r(4, 4, {{0.2, 0.2, 0.2}});
  std::vector<std::array<double,4>> v = {
    {-0.7,-0.7, 0.0, 1.0},
    { 0.6,-0.53, 0.0, 1.0},
    { 0.53, 0.6, 0.0, 1.0},
    {-0.6, 0.47, 0.0, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.9, 0.3, 0.3}}},
    CoverageFace{{{0,2,3}}, {{0.3, 0.9, 0.3}}}
  };
  return fdCheck(r, v, f, makeAdj(16));
}

// A triangle clipped by the near, left and bottom planes: gradients
// flow through the homogeneous clip intersection points.
int case_boundary_clip_intersection()
{
  CoverageRenderer r(4, 4, {{0.05, 0.15, 0.25}});
  std::vector<std::array<double,4>> v = {
    {-2.3, 0.7,-2.0, 1.0},
    { 0.8, 0.9, 0.0, 1.0},
    {-0.9,-1.4, 0.0, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.7, 0.6, 0.4}}}
  };
  return fdCheck(r, v, f, makeAdj(16));
}

// Two slanted planes swap order inside the pixel; the gradient of the
// equal-depth line motion is finite-difference checked.
int case_boundary_depth_swap_line()
{
  CoverageRenderer r(1, 1, {{0.0, 0.0, 0.0}});
  std::vector<std::array<double,4>> v = {
    {-3.0,-3.0, 0.35, 1.0}, {6.0,-3.0,-0.55, 1.0}, {-3.0, 6.0, 0.35, 1.0},
    {-3.0,-3.0,-0.35, 1.0}, {6.0,-3.0, 0.55, 1.0}, {-3.0, 6.0,-0.35, 1.0},
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{0.9, 0.1, 0.1}}},
    CoverageFace{{{3,4,5}}, {{0.1, 0.1, 0.9}}}
  };
  std::vector<std::array<double,3>> adj(1, {{0.7, -0.2, 0.4}});
  return fdCheck(r, v, f, adj);
}

// ---------------------------------------------------------- snapshot

// Frames own their records: destroying the source arrays, rendering
// other frames and repeating backward() must not change old results.
int case_snapshot_frame_independence()
{
  CoverageRenderer r(3, 2, {{0.2, 0.1, 0.4}});
  const std::vector<std::array<double,3>> adj = makeAdj(6);
  std::vector<std::array<double,4>> v1 = {
    {-0.9, 0.8, 0.1, 1.0}, {0.7, 0.6, 0.1, 1.0}, {-0.2,-0.9, 0.1, 1.0},
    {-0.4, 0.3,-0.1, 1.0}, {0.9, 0.2,-0.1, 1.0}, { 0.1,-0.5,-0.1, 1.0},
  };
  std::vector<CoverageFace> f1 = {
    CoverageFace{{{0,1,2}}, {{0.8, 0.2, 0.2}}},
    CoverageFace{{{3,4,5}}, {{0.2, 0.8, 0.2}}}
  };
  CoverageRenderer::Frame frame1 = r.render(v1, f1);
  const std::vector<std::array<double,3>> pixels1 = frame1.pixels;
  const CoverageGradient g1 = r.backward(frame1, adj);
  v1.clear();
  f1.clear();

  // Another scene, another frame on the same renderer.
  std::vector<std::array<double,4>> v2 = {
    {-0.5, 0.5, 0.0, 1.0}, {0.5, 0.5, 0.0, 1.0}, {0.0,-0.5, 0.0, 1.0}
  };
  std::vector<CoverageFace> f2 = {
    CoverageFace{{{0,1,2}}, {{0.3, 0.3, 0.9}}}
  };
  CoverageRenderer::Frame frame2 = r.render(v2, f2);
  TASK_CHECK(frame2.pixels.size() == 6);

  TASK_CHECK(frame1.pixels == pixels1);
  const CoverageGradient g2 = r.backward(frame1, adj);
  TASK_CHECK(g2.vertices == g1.vertices);
  TASK_CHECK(g2.colors == g1.colors);

  // Mutating a returned gradient must not affect later calls.
  CoverageGradient g3 = g2;
  g3.vertices[0][0] = 1e9;
  g3.colors[0][0] = -1e9;
  const CoverageGradient g4 = r.backward(frame1, adj);
  TASK_CHECK(g4.vertices == g1.vertices);
  TASK_CHECK(g4.colors == g1.colors);

  // Zero adjoints give exactly zero gradients (zero-based results).
  const CoverageGradient gz =
    r.backward(frame1, std::vector<std::array<double,3>>(6, {{0,0,0}}));
  for (size_t i=0; i<gz.vertices.size(); ++i) {
    for (int k=0; k<4; ++k) {
      TASK_CHECK(gz.vertices[i][k] == 0.0);
    }
  }
  for (size_t i=0; i<gz.colors.size(); ++i) {
    for (int k=0; k<3; ++k) {
      TASK_CHECK(gz.colors[i][k] == 0.0);
    }
  }
  return 0;
}

// Empty scenes are legal and integrate to the background.
int case_snapshot_empty_scene()
{
  CoverageRenderer r(2, 2, {{0.2, 0.3, 0.4}});
  std::vector<std::array<double,4>> v = {{0.0, 0.0, 0.0, 1.0}};
  std::vector<CoverageFace> f;
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  for (int p=0; p<4; ++p) {
    TASK_CHECK(pixelEq(frame.pixels[p], 0.2, 0.3, 0.4, 0.0));
  }
  CoverageGradient g = r.backward(frame, makeAdj(4));
  TASK_CHECK(g.vertices.size() == 1);
  TASK_CHECK(g.colors.empty());
  for (int k=0; k<4; ++k) {
    TASK_CHECK(g.vertices[0][k] == 0.0);
  }
  CoverageRenderer::Frame frame2 =
    r.render(std::vector<std::array<double,4>>(), std::vector<CoverageFace>());
  TASK_CHECK(frame2.pixels.size() == 4);
  CoverageGradient g2 = r.backward(frame2, makeAdj(4));
  TASK_CHECK(g2.vertices.empty());
  TASK_CHECK(g2.colors.empty());
  return 0;
}

// Illegal inputs throw std::invalid_argument.
int case_snapshot_invalid_arguments()
{
  const std::array<double,3> bg{{0.1, 0.2, 0.3}};
  TASK_CHECK(throwsInvalid([]{ CoverageRenderer r(0, 2, {{0.1,0.2,0.3}}); }));
  TASK_CHECK(throwsInvalid([]{ CoverageRenderer r(2, 0, {{0.1,0.2,0.3}}); }));
  TASK_CHECK(throwsInvalid([]{ CoverageRenderer r(2, 2, {{1.5,0.0,0.0}}); }));
  TASK_CHECK(throwsInvalid([]{ CoverageRenderer r(2, 2, {{-0.1,0.0,0.0}}); }));
  TASK_CHECK(throwsInvalid([]{
    CoverageRenderer r(2, 2, {{std::nan(""),0.0,0.0}}); }));

  CoverageRenderer r(2, 2, bg);
  std::vector<std::array<double,4>> goodV = {
    {-0.5, 0.5, 0.0, 1.0}, {0.5, 0.5, 0.0, 1.0}, {0.0,-0.5, 0.0, 1.0}
  };
  std::vector<CoverageFace> goodF = {
    CoverageFace{{{0,1,2}}, {{0.5, 0.5, 0.5}}}
  };
  TASK_CHECK(throwsInvalid([&]{
    std::vector<std::array<double,4>> v = goodV; v[1][3] = 0.0;
    r.render(v, goodF); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<std::array<double,4>> v = goodV; v[1][3] = -1.0;
    r.render(v, goodF); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<std::array<double,4>> v = goodV; v[0][0] = std::nan("");
    r.render(v, goodF); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<std::array<double,4>> v = goodV;
    v[0][2] = std::numeric_limits<double>::infinity();
    r.render(v, goodF); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<CoverageFace> f = goodF; f[0].color[1] = 1.5;
    r.render(goodV, f); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<CoverageFace> f = goodF; f[0].color[0] = -0.25;
    r.render(goodV, f); }));
  TASK_CHECK(throwsInvalid([&]{
    std::vector<CoverageFace> f = goodF; f[0].indices[2] = 3;
    r.render(goodV, f); }));

  CoverageRenderer::Frame frame = r.render(goodV, goodF);
  TASK_CHECK(throwsInvalid([&]{
    r.backward(frame, makeAdj(3)); })); // wrong adjoint count
  TASK_CHECK(throwsInvalid([&]{
    std::vector<std::array<double,3>> adj = makeAdj(4);
    adj[2][1] = std::nan("");
    r.backward(frame, adj); }));
  return 0;
}

// Pixels are row-major RGB triples over [0,width) x [0,height).
int case_snapshot_pixel_layout()
{
  CoverageRenderer r(2, 2, {{0.0, 0.0, 0.0}});
  std::vector<std::array<double,4>> v = {
    {0.3, 0.3, 0.0, 1.0}, // screen (1.3, 0.7)
    {0.7, 0.3, 0.0, 1.0}, // screen (1.7, 0.7)
    {0.5, 0.7, 0.0, 1.0}, // screen (1.5, 0.3)
  };
  std::vector<CoverageFace> f = {
    CoverageFace{{{0,1,2}}, {{1.0, 0.0, 0.0}}}
  };
  CoverageRenderer::Frame frame = r.render(v, f);
  TASK_CHECK(frame.pixels.size() == 4);
  // Triangle area is 0.5*0.4*0.4 = 0.08, fully inside pixel (1,0).
  TASK_CHECK(pixelEq(frame.pixels[0], 0.0, 0.0, 0.0));
  TASK_CHECK(pixelEq(frame.pixels[1], 0.08, 0.0, 0.0));
  TASK_CHECK(pixelEq(frame.pixels[2], 0.0, 0.0, 0.0));
  TASK_CHECK(pixelEq(frame.pixels[3], 0.0, 0.0, 0.0));
  return 0;
}

} // anonymous namespace

const struct task_case task_cases[] = {
  {"integral", "subpixel_sliver",       case_integral_subpixel_sliver},
  {"integral", "homogeneous_w",         case_integral_homogeneous_w},
  {"integral", "depth_swap_in_pixel",   case_integral_depth_swap_in_pixel},
  {"integral", "three_layer_occlusion", case_integral_three_layer_occlusion},
  {"integral", "reversed_winding",      case_integral_reversed_winding},
  {"integral", "near_side_clip",        case_integral_near_side_clip},
  {"integral", "depth_tie_index",       case_integral_depth_tie_index},
  {"integral", "full_cover",            case_integral_full_cover},
  {"boundary", "single_triangle",       case_boundary_single_triangle},
  {"boundary", "hidden_and_partial",    case_boundary_hidden_and_partial},
  {"boundary", "shared_indices",        case_boundary_shared_indices},
  {"boundary", "clip_intersection",     case_boundary_clip_intersection},
  {"boundary", "depth_swap_line",       case_boundary_depth_swap_line},
  {"snapshot", "frame_independence",    case_snapshot_frame_independence},
  {"snapshot", "empty_scene",           case_snapshot_empty_scene},
  {"snapshot", "invalid_arguments",     case_snapshot_invalid_arguments},
  {"snapshot", "pixel_layout",          case_snapshot_pixel_layout},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
