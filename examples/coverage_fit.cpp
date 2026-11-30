// Contour fitting with CoverageRenderer's analytic backward pass.
//
// Two intersecting constant-color patches form a target image. A model
// with the same topology starts with its vertices knocked out of place
// and is fitted to the target silhouette by gradient descent on
//   loss = mean squared pixel error
// using CoverageRenderer::backward() for the exact gradients.
//
// Usage: coverage_fit OUTDIR
// Writes OUTDIR/before.ppm and OUTDIR/after.ppm (binary P6) and prints
// the initial and final loss. Exits nonzero if the loss did not drop.

#include "src/CoverageRender.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace al::graphics;

namespace {

bool savePpm(const std::string& path, unsigned w, unsigned h,
             const std::vector<std::array<double,3>>& pixels)
{
  std::ofstream out(path.c_str(), std::ios::binary);
  if (!out) {
    return false;
  }
  out << "P6\n" << w << " " << h << "\n255\n";
  for (size_t i=0; i<pixels.size(); ++i) {
    for (int c=0; c<3; ++c) {
      double v = pixels[i][c];
      v = v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
      out.put((char)std::lround(v*255.0));
    }
  }
  return out.good();
}

} // anonymous namespace

int main(int argc, char** argv)
{
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s OUTDIR\n", argv[0]);
    return 1;
  }
  const std::string outdir = argv[1];
  const unsigned W = 64, H = 64;
  const std::array<double,3> background{{0.12, 0.12, 0.14}};
  CoverageRenderer renderer(W, H, background);

  // Target: two intersecting opaque constant-color patches.
  const std::vector<std::array<double,4>> targetVerts = {
    {-0.62,-0.52,-0.2, 1.0}, { 0.55,-0.34,-0.2, 1.0}, {-0.08, 0.62,-0.2, 1.0},
    {-0.25,-0.66, 0.3, 1.0}, { 0.72, 0.08, 0.3, 1.0}, {-0.45, 0.38, 0.3, 1.0},
  };
  const std::vector<CoverageFace> faces = {
    CoverageFace{{{0,1,2}}, {{0.85, 0.25, 0.20}}}, // front red patch
    CoverageFace{{{3,4,5}}, {{0.20, 0.45, 0.90}}}, // back blue patch
  };
  const CoverageRenderer::Frame target = renderer.render(targetVerts, faces);

  // Model starts from the target geometry displaced vertex by vertex.
  std::vector<std::array<double,4>> verts = targetVerts;
  const double offsets[6][2] = {
    { 0.16,-0.10}, {-0.12, 0.14}, { 0.10, 0.12},
    {-0.14,-0.12}, { 0.12,-0.16}, {-0.10, 0.10},
  };
  for (size_t i=0; i<verts.size(); ++i) {
    verts[i][0] += offsets[i][0];
    verts[i][1] += offsets[i][1];
  }

  const size_t N = (size_t)W*H;
  const auto lossOf = [&](const CoverageRenderer::Frame& frame) {
    double s = 0.0;
    for (size_t i=0; i<N; ++i) {
      for (int c=0; c<3; ++c) {
        const double d = frame.pixels[i][c] - target.pixels[i][c];
        s += d*d;
      }
    }
    return s/N;
  };

  const CoverageRenderer::Frame before = renderer.render(verts, faces);
  const double initialLoss = lossOf(before);

  // Gradient descent on the vertex x/y coordinates using backward().
  const double step = 0.02;
  for (int iter=0; iter<200; ++iter) {
    const CoverageRenderer::Frame cur = renderer.render(verts, faces);
    std::vector<std::array<double,3>> adjoints(N);
    for (size_t i=0; i<N; ++i) {
      for (int c=0; c<3; ++c) {
        adjoints[i][c] = 2.0*(cur.pixels[i][c] - target.pixels[i][c])/N;
      }
    }
    const CoverageGradient grad = renderer.backward(cur, adjoints);
    for (size_t v=0; v<verts.size(); ++v) {
      verts[v][0] -= step*grad.vertices[v][0];
      verts[v][1] -= step*grad.vertices[v][1];
    }
  }

  const CoverageRenderer::Frame after = renderer.render(verts, faces);
  const double finalLoss = lossOf(after);
  std::printf("coverage_fit: initial loss %.8f final loss %.8f\n",
              initialLoss, finalLoss);
  if (!(finalLoss < initialLoss)) {
    std::fprintf(stderr, "coverage_fit: loss did not decrease\n");
    return 1;
  }
  if (!savePpm(outdir + "/before.ppm", W, H, before.pixels) ||
      !savePpm(outdir + "/after.ppm", W, H, after.pixels)) {
    std::fprintf(stderr, "coverage_fit: failed to write PPM files\n");
    return 1;
  }
  return 0;
}
