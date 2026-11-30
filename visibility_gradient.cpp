#include "visibility_gradient.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

const double kPi = 3.141592653589793238462643383279502884;
const double kTolerance = 1e-9;

inline Vec cross3(const Vec& a, const Vec& b) {
  return Vec(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
             a.x * b.y - a.y * b.x);
}
inline double dot3(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double len3(const Vec& a) { return std::sqrt(dot3(a, a)); }
inline Vec unit3(const Vec& a) { return a * (1.0 / len3(a)); }
inline bool finite(double v) { return std::isfinite(v); }
inline bool finiteVec(const Vec& v) { return finite(v.x) && finite(v.y) && finite(v.z); }
inline void require(bool ok, const char* message) {
  if (!ok) throw vgrad::VisibilityGradientError(message);
}
inline double tolFor(double scale) {
  return kTolerance * std::max(1.0, std::fabs(scale));
}

// Deterministic per-instance random stream (splitmix64).
struct Rng {
  std::uint64_t state;
  explicit Rng(std::uint64_t seed) : state(seed) {}
  std::uint64_t next() {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
  double uniform01() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
};

void validateLight(const vgrad::RectLight& light) {
  require(finiteVec(light.center) && finiteVec(light.axisU) &&
          finiteVec(light.axisV) && finiteVec(light.normal) &&
          finiteVec(light.emission),
          "light contains a non-finite value");
  require(finite(light.halfU) && finite(light.halfV),
          "light half extent is not finite");
  require(light.halfU > 0 && light.halfV > 0,
          "light half extents must be positive");
  require(light.emission.x >= 0 && light.emission.y >= 0 && light.emission.z >= 0,
          "light emission must be non-negative");
  require(std::fabs(len3(light.axisU) - 1.0) <= 1e-9 &&
          std::fabs(len3(light.axisV) - 1.0) <= 1e-9 &&
          std::fabs(len3(light.normal) - 1.0) <= 1e-9,
          "light axes and normal must be unit length");
  require(std::fabs(dot3(light.axisU, light.axisV)) <= 1e-9 &&
          std::fabs(dot3(light.axisU, light.normal)) <= 1e-9 &&
          std::fabs(dot3(light.axisV, light.normal)) <= 1e-9,
          "light axes and normal must be mutually orthogonal");
}

void validateCounts(const vgrad::SampleCounts& counts) {
  require(counts.boundarySamples > 0, "boundarySamples must be positive");
  require(counts.colorSamples > 0, "colorSamples must be positive");
}

void validateScene(const vgrad::Scene& scene) {
  validateLight(scene.light);
  for (std::size_t i = 0; i < scene.spheres.size(); ++i) {
    const Sphere& s = scene.spheres[i];
    require(finite(s.rad) && finiteVec(s.p) && finiteVec(s.e) && finiteVec(s.c),
            "sphere contains a non-finite value");
    require(s.rad > 0, "sphere radius must be positive");
  }
  require(scene.tracked.size() <= 4096, "too many tracked spheres");
  std::vector<bool> seen(scene.spheres.size(), false);
  for (std::size_t i = 0; i < scene.tracked.size(); ++i) {
    std::size_t index = scene.tracked[i];
    require(index < scene.spheres.size(), "tracked index out of range");
    require(!seen[index], "duplicate tracked sphere index");
    seen[index] = true;
  }
  for (std::size_t i = 0; i < scene.tracked.size(); ++i) {
    const Sphere& s = scene.spheres[scene.tracked[i]];
    double planeDistance =
        std::fabs(dot3(s.p - scene.light.center, scene.light.normal));
    require(planeDistance > s.rad,
            "tracked sphere centre must be farther from the light plane than its radius");
  }
}

// Reject points inside a tracked sphere and coincident/co-arc silhouettes.
void validateContours(const vgrad::Scene& scene, const Vec& x) {
  for (std::size_t i = 0; i < scene.tracked.size(); ++i) {
    const Sphere& s = scene.spheres[scene.tracked[i]];
    require(len3(s.p - x) > s.rad + tolFor(s.rad),
            "query point must lie strictly outside every tracked sphere");
  }
  for (std::size_t i = 0; i < scene.tracked.size(); ++i) {
    const Sphere& a = scene.spheres[scene.tracked[i]];
    double ra = len3(a.p - x);
    for (std::size_t j = i + 1; j < scene.tracked.size(); ++j) {
      const Sphere& b = scene.spheres[scene.tracked[j]];
      double rb = len3(b.p - x);
      Vec wa = unit3(a.p - x) * std::sqrt(ra * ra - a.rad * a.rad);
      Vec wb = unit3(b.p - x) * std::sqrt(rb * rb - b.rad * b.rad);
      double centreGap = len3(wa - wb);
      double radiusGap = std::fabs(a.rad - b.rad);
      double scale = std::max(std::max(ra, rb), std::max(a.rad, b.rad));
      require(centreGap > tolFor(scale) || radiusGap > tolFor(scale),
              "coincident silhouette contours are not supported");
    }
  }
}

void validatePoint(const vgrad::Scene& scene, const Vec& x, const Vec& n,
                   const Vec& rho, const vgrad::SampleCounts& counts) {
  validateCounts(counts);
  require(finiteVec(x) && finiteVec(n) && finiteVec(rho),
          "query parameters must be finite");
  require(std::fabs(len3(n) - 1.0) <= 1e-7, "receiving normal must be unit length");
  require(rho.x >= 0 && rho.y >= 0 && rho.z >= 0, "albedo must be non-negative");
  validateContours(scene, x);
}

// Query point shared by the point and camera entry points: it must be outside
// every occluder (which must not intersect the receiving surface) and must not
// create coincident silhouettes.
void validateReceiver(const vgrad::Scene& scene, const Vec& x) {
  validateContours(scene, x);
}

bool rectInside(const vgrad::RectLight& light, const Vec& p) {
  Vec rel = p - light.center;
  double u = dot3(rel, light.axisU);
  double v = dot3(rel, light.axisV);
  double tu = 1e-9 * std::max(1.0, light.halfU);
  double tv = 1e-9 * std::max(1.0, light.halfV);
  return std::fabs(u) <= light.halfU + tu && std::fabs(v) <= light.halfV + tv;
}

// Is the open segment x -> l blocked?  Every sphere participates; the tracked
// sphere whose own silhouette is being integrated is excluded.  Sphere::intersect
// supplies the positive root (smallpt semantics) and a distance tolerance
// keeps an endpoint sphere from being ignored as a whole.
bool segmentBlocked(const Vec& x, const Vec& l, std::size_t exclude,
                    const std::vector<Sphere>& spheres,
                    vgrad::IntegratorStats& stats) {
  ++stats.finiteSegmentQueries;
  Vec delta = l - x;
  double length = len3(delta);
  if (!(length > 0)) return false;
  Vec d = delta * (1.0 / length);
  double tol = kTolerance * std::max(1.0, length);
  for (std::size_t i = 0; i < spheres.size(); ++i) {
    if (i == exclude) continue;
    double t = spheres[i].intersect(Ray(x, d));
    if (t > tol && t < length - tol) return true;
  }
  return false;
}

// Uniform rectangle-area estimate of the direct diffuse colour.
Vec estimateColor(const vgrad::Scene& scene, const Vec& x, const Vec& n,
                  const Vec& rho, unsigned samples, Rng& rng,
                  vgrad::IntegratorStats& stats) {
  const vgrad::RectLight& light = scene.light;
  // Uniform area sampling: weight is the rectangle area divided by the count.
  double area = 4.0 * light.halfU * light.halfV;
  double weight = area / static_cast<double>(samples);
  Vec sum;
  for (unsigned k = 0; k < samples; ++k) {
    ++stats.colorSamples;
    double u = (2.0 * rng.uniform01() - 1.0) * light.halfU;
    double v = (2.0 * rng.uniform01() - 1.0) * light.halfV;
    Vec l = light.center + light.axisU * u + light.axisV * v;
    Vec delta = l - x;
    double distance = len3(delta);
    if (!(distance > 0)) continue;
    Vec d = delta * (1.0 / distance);
    double cosX = dot3(n, d);
    double cosL = -dot3(light.normal, d);
    if (cosX <= 0 || cosL <= 0) continue;
    if (segmentBlocked(x, l, static_cast<std::size_t>(-1), scene.spheres, stats))
      continue;
    double base = (cosX * cosL) / (kPi * distance * distance);
    sum = sum + rho.mult(light.emission) * base;
  }
  return sum * weight;
}

// Boundary integral derivative w.r.t. the centre of every tracked sphere.
void estimateGradient(const vgrad::Scene& scene, const Vec& x, const Vec& n,
                      const Vec& rho, unsigned boundarySamples,
                      vgrad::IntegratorStats& stats,
                      std::vector<std::array<Vec, 3> >& gradient) {
  const vgrad::RectLight& light = scene.light;
  const std::vector<Sphere>& spheres = scene.spheres;
  gradient.assign(scene.tracked.size(), std::array<Vec, 3>());
  // Emitter plane offset: negative depth means the front normal faces x.
  double D = dot3(light.center - x, light.normal);
  if (!(D < 0)) return;
  double depth = -D;  // positive distance from x to the emitter plane
  stats.boundarySpheres += scene.tracked.size();
  stats.contourCandidates += static_cast<unsigned long long>(boundarySamples) *
                             scene.tracked.size();
  double dPhi = 2.0 * kPi / static_cast<double>(boundarySamples);

  for (std::size_t ti = 0; ti < scene.tracked.size(); ++ti) {
    const Sphere& s = spheres[scene.tracked[ti]];
    Vec rv = s.p - x;
    double R = len3(rv);
    Vec w = rv * (1.0 / R);
    double h = std::sqrt(R * R - s.rad * s.rad);
    double ca = h / R;
    double sa = s.rad / R;

    Vec ref = (std::fabs(w.x) < 0.9) ? Vec(1, 0, 0) : Vec(0, 1, 0);
    Vec e1 = unit3(ref - w * dot3(ref, w));
    Vec e2 = cross3(w, e1);

    for (unsigned k = 0; k < boundarySamples; ++k) {
      double phi = (2.0 * static_cast<double>(k) + 1.0) * kPi /
                   static_cast<double>(boundarySamples);
      Vec radial = e1 * std::cos(phi) + e2 * std::sin(phi);
      Vec d = w * ca + radial * sa;
      double cosLight = dot3(light.normal, d);
      if (!(cosLight < 0)) continue;  // emitter must be in front of x
      double dist = depth / (-cosLight);
      // The tangent point at distance h must come before the light.
      if (!(dist > h + 1e-9 * std::max(1.0, h))) continue;
      double cosX = dot3(n, d);
      if (cosX <= 0) continue;
      Vec l = x + d * dist;
      if (!rectInside(light, l)) continue;
      if (segmentBlocked(x, l, scene.tracked[ti], spheres, stats)) continue;

      ++stats.retainedArcs;
      double cosL = -cosLight;
      Vec irradiance = rho.mult(light.emission) *
                       ((cosX * cosL) / (kPi * dist * dist));
      // dOmega = |cosL| / dist^2 dA_light, so the area factor is dist^2 / cosL.
      double areaFactor = (dist * dist / cosL) * dPhi;

      // Signed contour normal velocity.  The silhouette moves against the
      // direction of increasing centre coordinate, hence the minus sign; both
      // positive and negative contributions are kept.
      double projectR = 1.0 / R;
      double projectH = 1.0 / h;
      double dx = d.x * projectR - w.x * projectH;
      double dy = d.y * projectR - w.y * projectH;
      double dz = d.z * projectR - w.z * projectH;
      gradient[ti][0] = gradient[ti][0] - irradiance * (dx * areaFactor);
      gradient[ti][1] = gradient[ti][1] - irradiance * (dy * areaFactor);
      gradient[ti][2] = gradient[ti][2] - irradiance * (dz * areaFactor);
    }
  }
}

// Primary-ray classification.  The nearest sphere is compared with the
// rectangle; the rectangle is tested first only for front/back classification.
struct Hit {
  bool any;
  bool isLight;
  bool lightFront;
  bool isTracked;
  std::size_t sphereIndex;
  Vec point;
  Hit() : any(false), isLight(false), lightFront(false), isTracked(false),
          sphereIndex(0) {}
};

Hit primaryHit(const vgrad::Scene& scene, const Vec& eye, const Vec& dir) {
  Hit best;
  double bestT = std::numeric_limits<double>::infinity();
  double denom = dot3(dir, scene.light.normal);
  if (std::fabs(denom) > 1e-12) {
    double t = dot3(scene.light.center - eye, scene.light.normal) / denom;
    if (t > 1e-9) {
      Vec p = eye + dir * t;
      if (rectInside(scene.light, p)) {
        best.any = true;
        best.isLight = true;
        best.lightFront = denom < 0;
        best.point = p;
        bestT = t;
      }
    }
  }
  for (std::size_t i = 0; i < scene.spheres.size(); ++i) {
    double t = scene.spheres[i].intersect(Ray(eye, dir));
    if (!(t > 0) || !(t < bestT)) continue;
    bestT = t;
    best.any = true;
    best.isLight = false;
    best.sphereIndex = i;
    best.point = eye + dir * t;
    best.isTracked = false;
    for (std::size_t k = 0; k < scene.tracked.size(); ++k) {
      if (scene.tracked[k] == i) { best.isTracked = true; break; }
    }
  }
  return best;
}

vgrad::PointResult evaluatePoint(const vgrad::Scene& scene, const Vec& x,
                                 const Vec& n, const Vec& rho,
                                 const vgrad::SampleCounts& counts, Rng& rng) {
  vgrad::PointResult result;
  result.color = estimateColor(scene, x, n, rho, counts.colorSamples, rng,
                                result.stats);
  estimateGradient(scene, x, n, rho, counts.boundarySamples, result.stats,
                   result.gradient);
  return result;
}

}  // namespace

namespace vgrad {

Vec RenderResult::gradientAt(int x, int y, std::size_t trackedIndex,
                             int axis) const {
  if (x < 0 || y < 0 || x >= width || y >= height) return Vec();
  if (axis < 0 || axis > 2 || trackedIndex * 3 >= gradientStride_) return Vec();
  return gradient[(static_cast<std::size_t>(y) * width + x) * gradientStride_ +
                  trackedIndex * 3 + static_cast<std::size_t>(axis)];
}

VisibilityIntegrator::VisibilityIntegrator(const Scene& scene, std::uint64_t seed)
  : scene_(scene), seed_(seed), rngState_(seed) {
  validateScene(scene_);
}

PointResult VisibilityIntegrator::queryPoint(const Vec& x, const Vec& normal,
                                             const Vec& albedo,
                                             const SampleCounts& counts) {
  validatePoint(scene_, x, normal, albedo, counts);
  Rng rng(rngState_);
  PointResult result = evaluatePoint(scene_, x, normal, albedo, counts, rng);
  rngState_ = rng.state;
  return result;
}

RenderResult VisibilityIntegrator::render(const Camera& camera, int width,
                                          int height,
                                          const SampleCounts& counts) {
  validateCounts(counts);
  require(width > 0 && height > 0, "image dimensions must be positive");
  require(finiteVec(camera.eye) && finiteVec(camera.forward) &&
          finiteVec(camera.cx) && finiteVec(camera.cy),
          "camera parameters must be finite");
  require(len3(camera.forward) > 0, "camera forward must be non-zero");

  RenderResult result;
  result.width = width;
  result.height = height;
  std::size_t stride = scene_.tracked.size() * 3;
  result.gradientStride_ = stride;
  std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  result.color.assign(pixels, Vec());
  result.gradient.assign(pixels * stride, Vec());

  Vec forward = unit3(camera.forward);
  Rng rng(rngState_);
  for (int py = 0; py < height; ++py) {
    for (int px = 0; px < width; ++px) {
      double sx = (static_cast<double>(px) + 0.5) / static_cast<double>(width) - 0.5;
      double sy = (static_cast<double>(py) + 0.5) / static_cast<double>(height) - 0.5;
      Vec dir = unit3(forward + camera.cx * sx + camera.cy * sy);
      std::size_t pixel = static_cast<std::size_t>(py) * width + px;
      Hit hit = primaryHit(scene_, camera.eye, dir);
      if (!hit.any) continue;
      if (hit.isLight) {
        if (hit.lightFront) result.color[pixel] = scene_.light.emission;
        continue;  // a back-facing rectangle or the never-hit case is black
      }
      if (hit.isTracked) continue;  // occluder: black with zero gradient
      // Diffuse receiver.  Orient the normal towards the light side.
      Vec outward = unit3(hit.point - scene_.spheres[hit.sphereIndex].p);
      // The surface faces the incoming light side.
      if (dot3(outward, scene_.light.center - hit.point) < 0) outward = outward * -1.0;
      validateContours(scene_, hit.point);
      PointResult pr = evaluatePoint(scene_, hit.point, outward,
                                     scene_.spheres[hit.sphereIndex].c,
                                     counts, rng);
      result.color[pixel] = pr.color;
      result.stats.colorSamples += pr.stats.colorSamples;
      result.stats.boundarySpheres += pr.stats.boundarySpheres;
      result.stats.contourCandidates += pr.stats.contourCandidates;
      result.stats.retainedArcs += pr.stats.retainedArcs;
      result.stats.finiteSegmentQueries += pr.stats.finiteSegmentQueries;
      for (std::size_t t = 0; t < scene_.tracked.size(); ++t) {
        for (int a = 0; a < 3; ++a) {
          result.gradient[pixel * stride + t * 3 + static_cast<std::size_t>(a)] =
              pr.gradient[t][a];
        }
      }
    }
  }
  rngState_ = rng.state;
  return result;
}

}  // namespace vgrad
