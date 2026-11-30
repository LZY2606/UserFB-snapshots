#pragma once
#include "task_support/legacy.hpp"   // smallpt Vec / Ray / Sphere, reused unchanged
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace vgrad {

// A finite rectangular emitter.  The emitting side is the side its normal
// points to; emission is constant, linear RGB radiance.
struct RectLight {
  Vec center;      // centre of the rectangle
  Vec axisU;       // unit, orthogonal to axisV and normal
  Vec axisV;       // unit, orthogonal to axisU and normal
  Vec normal;      // unit, points towards the receiving side
  double halfU;    // positive half extent along axisU
  double halfV;    // positive half extent along axisV
  Vec emission;    // non-negative RGB radiance
  RectLight()
    : halfU(0), halfV(0) {}
};

// Pinhole-style camera used by render().  A pixel ray is
//   normalize(forward + cx*((px+0.5)/width-0.5) + cy*((py+0.5)/height-0.5))
// fired from eye.
struct Camera {
  Vec eye;
  Vec forward;
  Vec cx;
  Vec cy;
  Camera() {}
};

// All spheres take part in occlusion.  Indices in `tracked` are the spheres
// whose centre is differentiated.  Occluders may overlap each other; they must
// not touch the receiving surface.  The other spheres are diffuse receivers
// when a camera ray hits them (their material colour is the albedo).
struct Scene {
  RectLight light;
  std::vector<Sphere> spheres;
  std::vector<std::size_t> tracked;
  Scene() {}
};

struct SampleCounts {
  unsigned boundarySamples;  // contour candidates per tracked sphere, per query
  unsigned colorSamples;     // uniform rectangle area samples, per query
  SampleCounts() : boundarySamples(0), colorSamples(0) {}
};

// Counters for one integration (they are never accumulated across units).
struct IntegratorStats {
  unsigned long long boundarySpheres;       // spheres whose contour was sampled
  unsigned long long contourCandidates;     // boundarySamples * boundarySpheres
  unsigned long long retainedArcs;          // candidates that survived all filters
  unsigned long long finiteSegmentQueries;  // segment-versus-sphere visibility tests
  unsigned long long colorSamples;          // uniform area samples actually drawn
  IntegratorStats()
    : boundarySpheres(0), contourCandidates(0), retainedArcs(0),
      finiteSegmentQueries(0), colorSamples(0) {}
};

// Query at a fixed receiving point x with unit normal n and albedo rho.
// gradient[t][axis] is the RGB derivative with respect to the centre of
// tracked sphere t, axis 0=x, 1=y, 2=z.  The colour lives only in `color`.
struct PointResult {
  Vec color;
  std::vector<std::array<Vec, 3> > gradient;
  IntegratorStats stats;
  PointResult() : color() {}
};

// Small linear-RGB image.  colour is width*height pixels.  gradient holds,
// for every pixel, trackedCount * 3 RGB derivatives in the same order as the
// scene's `tracked` list.  gradientAt() indexes it.
struct RenderResult {
  int width;
  int height;
  std::vector<Vec> color;
  std::vector<Vec> gradient;
  IntegratorStats stats;
  std::size_t gradientStride_;
  RenderResult() : width(0), height(0), gradientStride_(0) {}
  std::size_t gradientStride() const { return gradientStride_; }
  Vec gradientAt(int x, int y, std::size_t trackedIndex, int axis) const;
};

// Thrown for malformed geometry, illegal sample counts, non-finite values and
// unsupported coincident contours.
class VisibilityGradientError : public std::runtime_error {
 public:
  explicit VisibilityGradientError(const std::string& what)
    : std::runtime_error(what) {}
};

class VisibilityIntegrator {
 public:
  // Scene is copied and validated; the random state belongs to the instance.
  VisibilityIntegrator(const Scene& scene, std::uint64_t seed);

  // Direct diffuse light at a fixed receiving point.  No indirect recursion.
  // Consumes colorSamples random numbers for the rectangle estimate and
  // boundarySamples contour candidates per tracked sphere for the gradients.
  PointResult queryPoint(const Vec& x, const Vec& normal, const Vec& albedo,
                         const SampleCounts& counts);

  // Real camera rays.  The nearest sphere and the rectangle are compared;
  // rectangle front gives emission, rectangle back or a miss gives black,
  // a hit on a tracked occluder gives black with zero gradient.  Other spheres
  // are diffuse receivers.  Only the centre of each tracked sphere moves for
  // the derivatives; the primary hit (position, normal, material and primary
  // ray visibility) is held fixed.
  RenderResult render(const Camera& camera, int width, int height,
                      const SampleCounts& counts);

 private:
  Scene scene_;
  std::uint64_t seed_;
  std::uint64_t rngState_;
  double uniform01();
};

}  // namespace vgrad
