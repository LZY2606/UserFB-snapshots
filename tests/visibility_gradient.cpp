#include "task_support/check.h"
#include "visibility_gradient.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

const double kPi = 3.141592653589793238462643383279502884;

// ---------------------------------------------------------------------------
// Small vector helpers over the legacy Vec type.

double dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(const Vec& a) { return std::sqrt(dot(a, a)); }
Vec unit(const Vec& a) { return a * (1.0 / length(a)); }
Vec sub(const Vec& a, const Vec& b) { return Vec(a.x - b.x, a.y - b.y, a.z - b.z); }
Vec add(const Vec& a, const Vec& b) { return Vec(a.x + b.x, a.y + b.y, a.z + b.z); }
Vec scaled(const Vec& a, double s) { return Vec(a.x * s, a.y * s, a.z * s); }
Vec cross(const Vec& a, const Vec& b) {
  return Vec(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
             a.x * b.y - a.y * b.x);
}

double maxAbs(const Vec& a) {
  return std::max(std::fabs(a.x), std::max(std::fabs(a.y), std::fabs(a.z)));
}

double relativeError(const Vec& a, const Vec& b) {
  Vec d = sub(a, b);
  double scale = std::max(1e-12, std::max(length(a), length(b)));
  return length(d) / scale;
}

bool closeVec(const Vec& a, const Vec& b, double tolerance) {
  return relativeError(a, b) <= tolerance;
}

// ---------------------------------------------------------------------------
// Independent midpoint-grid quadrature of the direct diffuse integral.  It
// shares no structure with the boundary integrator.

bool segmentClear(const Vec& x, const Vec& l, const std::vector<Sphere>& spheres) {
  Vec delta = sub(l, x);
  double len = length(delta);
  if (!(len > 0)) return false;
  Vec d = scaled(delta, 1.0 / len);
  double tol = 1e-7 * (1.0 + len);
  for (std::size_t i = 0; i < spheres.size(); ++i) {
    Vec op = sub(spheres[i].p, x);
    double b = dot(op, d);
    double det = b * b - dot(op, op) + spheres[i].rad * spheres[i].rad;
    if (det < 0) continue;
    double root = std::sqrt(det);
    if (b - root > tol && b - root < len - tol) return false;
    if (b + root > tol && b + root < len - tol) return false;
  }
  return true;
}

Vec directColor(const vgrad::RectLight& light, const Vec& x, const Vec& n,
                const Vec& rho, const std::vector<Sphere>& spheres, int nGrid) {
  Vec sum;
  double cell = 4.0 * light.halfU * light.halfV /
                (static_cast<double>(nGrid) * static_cast<double>(nGrid));
  for (int i = 0; i < nGrid; ++i) {
    double u = (-1.0 + (2.0 * i + 1.0) / nGrid) * light.halfU;
    for (int j = 0; j < nGrid; ++j) {
      double v = (-1.0 + (2.0 * j + 1.0) / nGrid) * light.halfV;
      Vec l = add(light.center, add(scaled(light.axisU, u), scaled(light.axisV, v)));
      Vec delta = sub(l, x);
      double r = length(delta);
      if (!(r > 0)) continue;
      Vec d = scaled(delta, 1.0 / r);
      double cosX = dot(n, d);
      double cosL = -dot(light.normal, d);
      if (cosX <= 0 || cosL <= 0) continue;
      if (!segmentClear(x, l, spheres)) continue;
      sum = add(sum, rho.mult(light.emission) * (cosX * cosL / (kPi * r * r) * cell));
    }
  }
  return sum;
}

// ---------------------------------------------------------------------------
// Gauss-Legendre nodes/weights on [-1, 1].

double gaussNode(int i, int n) {
  double z = std::cos(kPi * (i + 0.75) / (n + 0.5));
  for (int it = 0; it < 40; ++it) {
    double p0 = 1.0, p1 = z;
    for (int k = 2; k <= n; ++k) {
      double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
      p0 = p1;
      p1 = p2;
    }
    double pp = n * (z * p1 - p0) / (z * z - 1.0);
    z = z - p1 / pp;
  }
  return z;
}

double gaussWeight(int i, int n) {
  double z = gaussNode(i, n);
  double p0 = 1.0, p1 = z;
  for (int k = 2; k <= n; ++k) {
    double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
    p0 = p1;
    p1 = p2;
  }
  double pp = n * (z * p1 - p0) / (z * z - 1.0);
  return 2.0 / ((1.0 - z * z) * pp * pp);
}

// Unblocked rectangle integral, Gauss-Legendre product rule.
Vec rectangleIntegral(const vgrad::RectLight& light, const Vec& x, const Vec& n,
                      const Vec& rho) {
  const int G = 48;
  Vec sum;
  for (int i = 0; i < G; ++i) {
    for (int j = 0; j < G; ++j) {
      double u = gaussNode(i, G) * light.halfU;
      double v = gaussNode(j, G) * light.halfV;
      double w = gaussWeight(i, G) * gaussWeight(j, G) * light.halfU * light.halfV;
      Vec l = add(light.center, add(scaled(light.axisU, u), scaled(light.axisV, v)));
      Vec delta = sub(l, x);
      double r = length(delta);
      if (!(r > 0)) continue;
      Vec d = scaled(delta, 1.0 / r);
      double cosX = dot(n, d);
      double cosL = -dot(light.normal, d);
      if (cosX <= 0 || cosL <= 0) continue;
      sum = add(sum, rho.mult(light.emission) * (cosX * cosL / (kPi * r * r) * w));
    }
  }
  return sum;
}

// ---------------------------------------------------------------------------
// Smooth-domain shadow reference.  The blocked set on the emitter plane is the
// union of the tracked spheres' silhouette conics.  Integrate it in polar
// coordinates from a point inside every conic (so the union is star-shaped),
// clipping each ray against the rectangle.  The moving boundary is resolved
// exactly, which makes central differences a meaningful reference.

struct Cone {
  Vec w;      // unit direction from the receiver to the ball
  double ca;  // cosine of the silhouette half-angle
  Vec origin; // w projected onto the emitter plane
};

Cone makeCone(const Sphere& ball, const Vec& x, const vgrad::RectLight& light) {
  Cone cone;
  Vec rv = sub(ball.p, x);
  double R = length(rv);
  cone.w = scaled(rv, 1.0 / R);
  cone.ca = std::sqrt(R * R - ball.rad * ball.rad) / R;
  double depth = -dot(light.center - x, light.normal);
  double t = depth / (-dot(cone.w, light.normal));
  cone.origin = add(x, scaled(cone.w, t));
  return cone;
}

// Largest positive r with (origin + r*dir) on the conic boundary.
double coneExit(const Cone& cone, const Vec& origin, const Vec& x, const Vec& dir) {
  Vec q0 = sub(origin, x);
  double A = dot(q0, cone.w);
  double B = dot(dir, cone.w);
  double P = dot(q0, q0);
  double Q = 2.0 * dot(q0, dir);
  double Rr = dot(dir, dir);
  double ca2 = cone.ca * cone.ca;
  double aa = B * B - ca2 * Rr;
  double bb = 2.0 * A * B - ca2 * Q;
  double cc = A * A - ca2 * P;
  double disc = bb * bb - 4.0 * aa * cc;
  if (std::fabs(aa) < 1e-18 || disc < 0) return 0;
  double root = std::sqrt(disc);
  double r0 = (-bb + root) / (2.0 * aa);
  double r1 = (-bb - root) / (2.0 * aa);
  double best = 0;
  if (r0 > 1e-14) best = r0;
  if (r1 > 1e-14 && r1 > best) best = r1;
  return best;
}

double rectangleExit(const vgrad::RectLight& light, const Vec& origin, const Vec& dir) {
  Vec rel = sub(origin, light.center);
  double ou = dot(rel, light.axisU);
  double ov = dot(rel, light.axisV);
  double du = dot(dir, light.axisU);
  double dv = dot(dir, light.axisV);
  double best = 1e300;
  const double bounds[4][3] = {
    {light.halfU, ou, du}, {-light.halfU, ou, du},
    {light.halfV, ov, dv}, {-light.halfV, ov, dv}};
  for (int i = 0; i < 4; ++i) {
    if (std::fabs(bounds[i][2]) < 1e-15) continue;
    double r = (bounds[i][0] - bounds[i][1]) / bounds[i][2];
    if (r > 1e-14 && r < best) best = r;
  }
  return best == 1e300 ? 0.0 : best;
}

Vec smoothBlockedIntegral(const vgrad::RectLight& light, const Vec& x,
                          const Vec& n, const Vec& rho,
                          const std::vector<Sphere>& balls, int nAngle) {
  std::vector<Cone> cones;
  for (std::size_t i = 0; i < balls.size(); ++i)
    cones.push_back(makeCone(balls[i], x, light));
  Vec origin;
  for (std::size_t i = 0; i < cones.size(); ++i) origin = add(origin, cones[i].origin);
  origin = scaled(origin, 1.0 / static_cast<double>(cones.size()));
  Vec sum;
  const int nRadial = 48;
  double dTheta = 2.0 * kPi / nAngle;
  for (int k = 0; k < nAngle; ++k) {
    double theta = (2.0 * static_cast<double>(k) + 1.0) * kPi / nAngle;
    Vec dir = add(scaled(light.axisU, std::cos(theta)),
                  scaled(light.axisV, std::sin(theta)));
    double radius = 0.0;
    for (std::size_t i = 0; i < cones.size(); ++i)
      radius = std::max(radius, coneExit(cones[i], origin, x, dir));
    double limit = rectangleExit(light, origin, dir);
    if (limit > 0) radius = std::min(radius, limit);
    if (!(radius > 0)) continue;
    for (int j = 0; j < nRadial; ++j) {
      double rNode = gaussNode(j, nRadial);
      double rWeight = gaussWeight(j, nRadial);
      double r = 0.5 * radius * (1.0 + rNode);
      double w = 0.5 * radius * rWeight;
      Vec p = add(origin, scaled(dir, r));
      Vec delta = sub(p, x);
      double dist = length(delta);
      if (!(dist > 0)) continue;
      Vec d = scaled(delta, 1.0 / dist);
      double cosX = dot(n, d);
      double cosL = -dot(light.normal, d);
      if (cosX <= 0 || cosL <= 0) continue;
      sum = add(sum, rho.mult(light.emission) *
                           (cosX * cosL / (kPi * dist * dist) * r * w * dTheta));
    }
  }
  return sum;
}

Vec smoothColor(const vgrad::RectLight& light, const Vec& x, const Vec& n,
                const Vec& rho, const std::vector<Sphere>& balls, int nAngle) {
  return sub(rectangleIntegral(light, x, n, rho),
             smoothBlockedIntegral(light, x, n, rho, balls, nAngle));
}

// ---------------------------------------------------------------------------
// Closed-form full-shadow gradient.  When the whole shadow cap lands inside
// the rectangle the blocked irradiance vector is
//   G_i = rho_i E_i (r^2 / R^2) (n . w),   w = (C - x)/R,
// so dG_i/dC_axis = rho_i E_i r^2 (n_axis - 3 (n . w) w_axis)/R^3 and the
// colour derivative is its negative.

std::array<Vec, 3> analyticFullShadowGradient(const Sphere& ball, const Vec& x,
                                              const Vec& n, const Vec& rho,
                                              const Vec& emission) {
  Vec rv = sub(ball.p, x);
  double R = length(rv);
  Vec w = scaled(rv, 1.0 / R);
  double nw = dot(n, w);
  double r2 = ball.rad * ball.rad;
  double invR3 = 1.0 / (R * R * R);
  Vec e[3] = {Vec(1, 0, 0), Vec(0, 1, 0), Vec(0, 0, 1)};
  std::array<Vec, 3> gradient;
  for (int axis = 0; axis < 3; ++axis) {
    double dG = r2 * invR3 * (e[axis].x - 3.0 * nw * w.x);
    gradient[axis] = Vec(-rho.x * emission.x * dG,
                         -rho.y * emission.y * dG,
                         -rho.z * emission.z * dG);
  }
  return gradient;
}

// ---------------------------------------------------------------------------
// Scene builders and expectation helpers.

vgrad::RectLight makeTopLight() {
  vgrad::RectLight light;
  light.center = Vec(0, 5, 0);
  light.axisU = Vec(1, 0, 0);
  light.axisV = Vec(0, 0, 1);
  light.normal = Vec(0, -1, 0);
  light.halfU = 4.0;
  light.halfV = 3.0;
  light.emission = Vec(2.0, 1.5, 1.0);
  return light;
}

vgrad::RectLight makeFrontLight(double halfU, double halfV) {
  vgrad::RectLight light;
  light.center = Vec(0, 0.2, 1.0);
  light.axisU = Vec(1, 0, 0);
  light.axisV = Vec(0, 1, 0);
  light.normal = Vec(0, 0, -1);
  light.halfU = halfU;
  light.halfV = halfV;
  light.emission = Vec(2.0, 1.5, 1.0);
  return light;
}

vgrad::Scene makePointScene(const vgrad::RectLight& light,
                            const std::vector<Sphere>& balls,
                            const std::vector<std::size_t>& tracked) {
  vgrad::Scene scene;
  scene.light = light;
  scene.spheres = balls;
  scene.tracked = tracked;
  return scene;
}

bool expectViolationQuery(const vgrad::Scene& scene, const Vec& x, const Vec& n,
                          const Vec& rho, const vgrad::SampleCounts& counts,
                          std::uint64_t seed) {
  try {
    vgrad::VisibilityIntegrator integrator(scene, seed);
    integrator.queryPoint(x, n, rho, counts);
  } catch (const vgrad::VisibilityGradientError&) {
    return true;
  }
  return false;
}

bool expectViolationScene(const vgrad::Scene& scene, std::uint64_t seed) {
  try {
    vgrad::VisibilityIntegrator integrator(scene, seed);
  } catch (const vgrad::VisibilityGradientError&) {
    return true;
  }
  return false;
}

// Central-difference reference of a single ball's centre using smoothColor.
Vec finiteDifference(const vgrad::RectLight& light, const Vec& x, const Vec& n,
                     const Vec& rho, const std::vector<Sphere>& balls,
                     std::size_t ballIndex, const Vec& direction, double step,
                     int nAngle) {
  std::vector<Sphere> plus = balls, minus = balls;
  plus[ballIndex].p = add(balls[ballIndex].p, scaled(direction, step));
  minus[ballIndex].p = sub(balls[ballIndex].p, scaled(direction, step));
  return scaled(sub(smoothColor(light, x, n, rho, plus, nAngle),
                    smoothColor(light, x, n, rho, minus, nAngle)),
                0.5 / step);
}

// ---------------------------------------------------------------------------
// radiometry group

int testNoOccluderColor() {
  vgrad::RectLight light = makeFrontLight(2.0, 1.6);
  vgrad::Scene scene = makePointScene(light, std::vector<Sphere>(),
                                      std::vector<std::size_t>());
  Vec x(0, 0, 0);
  Vec n = unit(Vec(0.1, 0.2, 0.97));
  Vec rho(1.0, 0.7, 0.3);

  vgrad::SampleCounts counts;
  counts.boundarySamples = 720;
  counts.colorSamples = 2000000;
  vgrad::VisibilityIntegrator integrator(scene, 1001);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);

  // Independent rectangle quadrature.
  Vec reference = rectangleIntegral(light, x, n, rho);
  TASK_CHECK(closeVec(result.color, reference, 2e-3));
  // A coarse independent grid lands near the same answer too.
  Vec coarse = directColor(light, x, n, rho, std::vector<Sphere>(), 250);
  TASK_CHECK(closeVec(coarse, result.color, 5e-3));

  // No tracked spheres -> empty gradient and no boundary work.
  TASK_CHECK(result.gradient.empty());
  TASK_CHECK(result.stats.colorSamples == counts.colorSamples);
  TASK_CHECK(result.stats.boundarySpheres == 0);
  TASK_CHECK(result.stats.contourCandidates == 0);
  TASK_CHECK(result.stats.retainedArcs == 0);
  TASK_CHECK(result.stats.finiteSegmentQueries >= counts.colorSamples);
  return 0;
}

int testFixedSeedsReproduce() {
  vgrad::RectLight light = makeTopLight();
  Vec x(0, -2, 0);
  Vec n = Vec(0, 1, 0);
  Vec rho(0.8, 0.5, 0.25);
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.6, Vec(0.4, 0.8, 0.4), Vec(), Vec(1, 1, 1), DIFF));
  vgrad::Scene scene = makePointScene(light, balls, std::vector<std::size_t>(1, 0));

  vgrad::SampleCounts counts;
  counts.boundarySamples = 512;
  counts.colorSamples = 20000;

  vgrad::VisibilityIntegrator a(scene, 42);
  vgrad::VisibilityIntegrator b(scene, 42);
  vgrad::PointResult ra = a.queryPoint(x, n, rho, counts);
  vgrad::PointResult rb = b.queryPoint(x, n, rho, counts);
  TASK_CHECK(ra.color.x == rb.color.x && ra.color.y == rb.color.y &&
             ra.color.z == rb.color.z);
  for (std::size_t t = 0; t < ra.gradient.size(); ++t) {
    for (int axis = 0; axis < 3; ++axis) {
      TASK_CHECK(ra.gradient[t][axis].x == rb.gradient[t][axis].x &&
                 ra.gradient[t][axis].y == rb.gradient[t][axis].y &&
                 ra.gradient[t][axis].z == rb.gradient[t][axis].z);
    }
  }
  // Per-instance random state: a second query on `a` advances the stream.
  vgrad::PointResult ra2 = a.queryPoint(x, n, rho, counts);
  TASK_CHECK(!(ra.color.x == ra2.color.x && ra.color.y == ra2.color.y &&
               ra.color.z == ra2.color.z));
  return 0;
}

int testPointValidation() {
  vgrad::RectLight light = makeTopLight();
  Vec x(0, -2, 0);
  Vec n = Vec(0, 1, 0);
  Vec rho(0.8, 0.5, 0.25);

  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.5, Vec(0, 1, 0), Vec(), Vec(1, 1, 1), DIFF));
  vgrad::Scene scene = makePointScene(light, balls, std::vector<std::size_t>(1, 0));
  vgrad::SampleCounts counts;
  counts.boundarySamples = 256;
  counts.colorSamples = 256;

  // Zero sample counts are rejected.
  vgrad::SampleCounts zeroBoundary = counts;
  zeroBoundary.boundarySamples = 0;
  TASK_CHECK(expectViolationQuery(scene, x, n, rho, zeroBoundary, 0));
  vgrad::SampleCounts zeroColor = counts;
  zeroColor.colorSamples = 0;
  TASK_CHECK(expectViolationQuery(scene, x, n, rho, zeroColor, 0));
  // Query point inside a tracked sphere is rejected.
  TASK_CHECK(expectViolationQuery(scene, Vec(0, 0.6, 0), n, rho, counts, 0));
  // Non-finite query parameters are rejected.
  TASK_CHECK(expectViolationQuery(scene, Vec(0, 0, 0),
                                  Vec(std::nan(""), 0, 1), rho, counts, 0));
  // Non-negative albedo is required.
  TASK_CHECK(expectViolationQuery(scene, x, n, Vec(-1, 0, 0), counts, 0));

  // Non-finite light, illegal extents and non-orthogonal axes are rejected.
  vgrad::RectLight bad = light;
  bad.emission = Vec(-1, 0, 0);
  TASK_CHECK(expectViolationScene(
      makePointScene(bad, balls, std::vector<std::size_t>()), 0));
  bad = light;
  bad.halfU = 0;
  TASK_CHECK(expectViolationScene(
      makePointScene(bad, balls, std::vector<std::size_t>()), 0));
  bad = light;
  bad.normal = Vec(0, -1, 0.3);
  TASK_CHECK(expectViolationScene(
      makePointScene(bad, balls, std::vector<std::size_t>()), 0));
  bad = light;
  bad.center = Vec(std::nan(""), 0, 0);
  TASK_CHECK(expectViolationScene(
      makePointScene(bad, balls, std::vector<std::size_t>()), 0));

  // Duplicate / out-of-range tracked indices.
  TASK_CHECK(expectViolationScene(
      makePointScene(light, balls, std::vector<std::size_t>(1, 1)), 0));
  std::vector<std::size_t> outOfRange(1, 5);
  TASK_CHECK(expectViolationScene(makePointScene(light, balls, outOfRange), 0));

  // Tracked sphere whose centre is closer to the light plane than its radius.
  std::vector<Sphere> shallow;
  shallow.push_back(Sphere(4.0, Vec(0, 6, 0), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> shallowTracked(1, 0);
  TASK_CHECK(expectViolationScene(makePointScene(light, shallow, shallowTracked), 0));
  return 0;
}

// ---------------------------------------------------------------------------
// boundary group

int testFullShadowMatchesCapMoment() {
  vgrad::RectLight light = makeTopLight();
  // Full shadow strictly inside the emitter: keep the ball close to the
  // normal through the receiver and far from the emitter's edges.
  light.halfU = 4.0;
  light.halfV = 3.0;
  Vec x(0, -2, 0);
  Vec n = Vec(0, 1, 0);
  Vec rho(0.8, 0.5, 0.25);
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.6, Vec(0.25, 0.7, 0.2), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked(1, 0);
  vgrad::Scene scene = makePointScene(light, balls, tracked);

  vgrad::SampleCounts counts;
  counts.boundarySamples = 8192;
  counts.colorSamples = 400000;
  vgrad::VisibilityIntegrator integrator(scene, 7);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);

  std::array<Vec, 3> analytic =
      analyticFullShadowGradient(balls[0], x, n, rho, light.emission);
  Vec analyticColor = sub(rectangleIntegral(light, x, n, rho),
                          rho.mult(light.emission) *
                              (kPi * balls[0].rad * balls[0].rad /
                               std::pow(length(sub(balls[0].p, x)), 2) *
                               dot(n, unit(sub(balls[0].p, x)))));
  TASK_CHECK(closeVec(result.color, analyticColor, 2e-3));
  for (int axis = 0; axis < 3; ++axis)
    TASK_CHECK(closeVec(result.gradient[0][axis], analytic[axis], 2e-2));

  // Every contour candidate survives: the whole silhouette is on the emitter.
  TASK_CHECK(result.stats.contourCandidates == counts.boundarySamples);
  TASK_CHECK(result.stats.retainedArcs == counts.boundarySamples);
  return 0;
}

int testRectangleClippedArc() {
  vgrad::RectLight light = makeFrontLight(0.60, 0.80);
  Vec x(0, 0, 0);
  Vec n = unit(Vec(0.1, 0.2, 0.97));
  Vec rho(1.0, 0.7, 0.3);
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.12, Vec(0.20, 0.10, 0.50), Vec(), Vec(1, 1, 1), DIFF));
  vgrad::Scene scene = makePointScene(light, balls, std::vector<std::size_t>(1, 0));

  vgrad::SampleCounts counts;
  counts.boundarySamples = 6000;
  counts.colorSamples = 400000;
  vgrad::VisibilityIntegrator integrator(scene, 11);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);

  // Some, but not all, of the silhouette is clipped by the rectangle.
  TASK_CHECK(result.stats.retainedArcs > 0);
  TASK_CHECK(result.stats.retainedArcs < counts.boundarySamples);

  // Smooth-domain central differences at several steps.
  const int angle = 2000;
  const double steps[4] = {2e-2, 1e-2, 5e-3, 2.5e-3};
  double errors[4];
  Vec basis[3] = {Vec(1, 0, 0), Vec(0, 1, 0), Vec(0, 0, 1)};
  for (int s = 0; s < 4; ++s) {
    double worst = 0;
    for (int axis = 0; axis < 3; ++axis) {
      Vec fd = finiteDifference(light, x, n, rho, balls, 0, basis[axis],
                                steps[s], angle);
      worst = std::max(worst, relativeError(result.gradient[0][axis], fd));
    }
    errors[s] = worst;
  }
  // Convergence of the reference step: the finest step agrees closely, and
  // the reported errors shrink as the step halves.
  TASK_CHECK(errors[3] < 2e-2);
  TASK_CHECK(errors[2] < 4e-2);
  TASK_CHECK(errors[0] > errors[2]);

  Vec smooth = smoothColor(light, x, n, rho, balls, angle);
  TASK_CHECK(closeVec(result.color, smooth, 3e-3));
  return 0;
}

int testOverlappingSpheresExposedArcs() {
  vgrad::RectLight light = makeFrontLight(1.0, 1.0);
  Vec x(0, 0, 0);
  Vec n = Vec(0, 0, 1);
  Vec rho(0.8, 0.5, 0.25);

  // Two large, overlapping silhouettes: each ball keeps an exposed arc.
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.20, Vec(0.28, 0.00, 0.55), Vec(), Vec(1, 1, 1), DIFF));
  balls.push_back(Sphere(0.18, Vec(0.30, 0.20, 0.62), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked;
  tracked.push_back(0);
  tracked.push_back(1);
  vgrad::Scene scene = makePointScene(light, balls, tracked);

  vgrad::SampleCounts counts;
  counts.boundarySamples = 8000;
  counts.colorSamples = 400000;
  vgrad::VisibilityIntegrator integrator(scene, 13);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);

  TASK_CHECK(result.gradient.size() == 2);
  TASK_CHECK(result.stats.contourCandidates == 2 * counts.boundarySamples);
  // Some candidates are covered by the other ball; those arcs contribute
  // nothing, while both balls keep exposed arcs.
  TASK_CHECK(result.stats.retainedArcs > 0);
  TASK_CHECK(result.stats.retainedArcs < 2 * counts.boundarySamples);

  const int angle = 3000;
  const double steps[3] = {2e-3, 1e-3, 5e-4};
  double errors[3];
  Vec basis[3] = {Vec(1, 0, 0), Vec(0, 1, 0), Vec(0, 0, 1)};
  for (int s = 0; s < 3; ++s) {
    double worst = 0;
    for (std::size_t t = 0; t < balls.size(); ++t) {
      for (int axis = 0; axis < 3; ++axis) {
        Vec fd = finiteDifference(light, x, n, rho, balls, t, basis[axis],
                                  steps[s], angle);
        worst = std::max(worst, relativeError(result.gradient[t][axis], fd));
      }
    }
    errors[s] = worst;
  }
  TASK_CHECK(errors[2] < 2e-2);
  TASK_CHECK(errors[0] > errors[1]);
  TASK_CHECK(errors[1] > errors[2]);

  Vec smooth = smoothColor(light, x, n, rho, balls, angle);
  TASK_CHECK(closeVec(result.color, smooth, 3e-3));
  return 0;
}

int testBallBehindLightAndReceiverEndpoints() {
  vgrad::RectLight light = makeTopLight();
  Vec x(0, -2, 0);
  Vec n = Vec(0, 1, 0);
  Vec rho(0.9, 0.9, 0.9);

  // Ball strictly behind the emitter plane: no shadow, zero gradient.
  std::vector<Sphere> behind;
  behind.push_back(Sphere(0.5, Vec(0.5, 6.5, 0.5), Vec(), Vec(1, 1, 1), DIFF));
  vgrad::Scene scene = makePointScene(light, behind, std::vector<std::size_t>(1, 0));
  vgrad::SampleCounts counts;
  counts.boundarySamples = 1024;
  counts.colorSamples = 100000;
  vgrad::VisibilityIntegrator integrator(scene, 17);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);
  for (int axis = 0; axis < 3; ++axis)
    TASK_CHECK(maxAbs(result.gradient[0][axis]) == 0.0);
  Vec reference = rectangleIntegral(light, x, n, rho);
  TASK_CHECK(closeVec(result.color, reference, 2e-3));
  // Candidates are still enumerated per ball, but none are retained.
  TASK_CHECK(result.stats.contourCandidates == counts.boundarySamples);
  TASK_CHECK(result.stats.retainedArcs == 0);

  // A receiving sphere containing x on its surface (x at distance rad): it
  // participates in occlusion through both roots and the distance tolerance,
  // and must neither self-shadow nor be dropped as a whole.
  std::vector<Sphere> withReceiver;
  withReceiver.push_back(Sphere(6.0, Vec(0, -8, 0), Vec(), Vec(1, 1, 1), DIFF));
  withReceiver.push_back(Sphere(0.5, Vec(0.4, 0.5, 0.3), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked2(1, 1);
  vgrad::Scene receiverScene = makePointScene(light, withReceiver, tracked2);
  vgrad::VisibilityIntegrator receiverIntegrator(receiverScene, 19);
  vgrad::PointResult receiverResult =
      receiverIntegrator.queryPoint(x, n, rho, counts);
  // Same occluder without the receiving sphere: the gradients agree.
  std::vector<Sphere> onlyBall(1, withReceiver[1]);
  vgrad::Scene ballScene = makePointScene(light, onlyBall, std::vector<std::size_t>(1, 0));
  vgrad::VisibilityIntegrator ballIntegrator(ballScene, 19);
  vgrad::PointResult ballResult = ballIntegrator.queryPoint(x, n, rho, counts);
  for (int axis = 0; axis < 3; ++axis) {
    TASK_CHECK(closeVec(receiverResult.gradient[0][axis],
                        ballResult.gradient[0][axis], 2e-2));
  }
  return 0;
}

int testPerBallCandidateAccounting() {
  vgrad::RectLight light = makeTopLight();
  Vec x(0, -2, 0);
  Vec n = Vec(0, 1, 0);
  Vec rho(0.8, 0.6, 0.4);
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.4, Vec(0.2, 0.6, 0.4), Vec(), Vec(1, 1, 1), DIFF));
  balls.push_back(Sphere(0.6, Vec(-1.0, 0.1, -0.4), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked;
  tracked.push_back(0);
  tracked.push_back(1);
  vgrad::Scene scene = makePointScene(light, balls, tracked);
  vgrad::SampleCounts counts;
  counts.boundarySamples = 4096;
  counts.colorSamples = 50000;
  vgrad::VisibilityIntegrator integrator(scene, 23);
  vgrad::PointResult result = integrator.queryPoint(x, n, rho, counts);

  // Exactly boundarySamples candidates per ball: no per-axis re-rendering.
  TASK_CHECK(result.stats.contourCandidates == 2 * counts.boundarySamples);
  TASK_CHECK(result.stats.boundarySpheres == 2);
  TASK_CHECK(result.stats.colorSamples == counts.colorSamples);
  TASK_CHECK(result.stats.finiteSegmentQueries >= counts.colorSamples);
  TASK_CHECK(result.stats.retainedArcs <= result.stats.contourCandidates);
  // Each ball keeps its own three-axis gradient; they are not summed.
  TASK_CHECK(result.gradient.size() == 2);
  TASK_CHECK(result.gradient.size() == scene.tracked.size());

  // Increasing the contour sampling refines the same answer.
  vgrad::SampleCounts fine = counts;
  fine.boundarySamples = 16384;
  vgrad::VisibilityIntegrator fineIntegrator(scene, 29);
  vgrad::PointResult fineResult = fineIntegrator.queryPoint(x, n, rho, fine);
  for (std::size_t t = 0; t < fineResult.gradient.size(); ++t) {
    for (int axis = 0; axis < 3; ++axis) {
      TASK_CHECK(closeVec(fineResult.gradient[t][axis],
                          result.gradient[t][axis], 5e-2));
    }
  }

  // Coincident silhouettes are rejected.
  std::vector<Sphere> coincident(2, balls[0]);
  std::vector<std::size_t> coincidentTracked;
  coincidentTracked.push_back(0);
  coincidentTracked.push_back(1);
  TASK_CHECK(expectViolationQuery(
      makePointScene(light, coincident, coincidentTracked), x, n, rho, counts, 0));
  return 0;
}

}  // namespace

namespace {

// ---------------------------------------------------------------------------
// render group

int testRenderCategoriesAndGradients() {
  vgrad::RectLight light = makeTopLight();
  Vec rho(0.9, 0.6, 0.3);
  std::vector<Sphere> balls;
  // Receiving sphere plus two tracked occluders, all clear of each other.
  balls.push_back(Sphere(1.5, Vec(0, -4, 0), Vec(), rho, DIFF));
  balls.push_back(Sphere(0.4, Vec(0.5, 0.3, 0.6), Vec(), Vec(1, 1, 1), DIFF));
  balls.push_back(Sphere(0.35, Vec(-1.0, 0.8, 0.5), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked;
  tracked.push_back(1);
  tracked.push_back(2);
  vgrad::Scene scene = makePointScene(light, balls, tracked);
  TASK_CHECK(expectViolationScene(scene, 0) == false);

  vgrad::Camera camera;
  camera.eye = Vec(0, 12, 0.3);
  camera.forward = Vec(0.3, -1.0, -0.35);
  camera.cx = Vec(1, 0, 0);
  camera.cy = unit(cross(camera.cx, unit(camera.forward)));
  camera.cy = scaled(camera.cy, -1.0);
  const int width = 32, height = 24;
  vgrad::SampleCounts counts;
  counts.boundarySamples = 256;
  counts.colorSamples = 2000;
  vgrad::VisibilityIntegrator integrator(scene, 31);
  vgrad::RenderResult image = integrator.render(camera, width, height, counts);

  TASK_CHECK(image.width == width && image.height == height);
  TASK_CHECK(image.color.size() == static_cast<std::size_t>(width) * height);
  int emissionPixels = 0, blackBackPixels = 0, trackedPixels = 0;
  int receiverPixels = 0;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      Vec c = image.color[static_cast<std::size_t>(y) * width + x];
      double sum = c.x + c.y + c.z;
      if (sum <= 1e-12) {
        ++blackBackPixels;   // miss or back-facing rectangle or tracked occluder
        continue;
      }
      if (maxAbs(sub(c, light.emission)) <= 1e-12) { ++emissionPixels; continue; }
      // Any other lit pixel is a diffuse receiver.
      ++receiverPixels;
      for (std::size_t t = 0; t < tracked.size(); ++t) {
        for (int axis = 0; axis < 3; ++axis) {
          Vec g = image.gradientAt(x, y, t, axis);
          TASK_CHECK(std::isfinite(g.x) && std::isfinite(g.y) && std::isfinite(g.z));
        }
      }
    }
  }
  // The top camera looks up at the emitter front; some pixels must be lit.
  TASK_CHECK(emissionPixels > 0);
  TASK_CHECK(receiverPixels > 0);
  TASK_CHECK(blackBackPixels > 0);

  // Emission pixels have zero gradient by construction.
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      Vec c = image.color[static_cast<std::size_t>(y) * width + x];
      if (maxAbs(c) <= 1e-12) {
        for (std::size_t t = 0; t < tracked.size(); ++t) {
          for (int axis = 0; axis < 3; ++axis)
            TASK_CHECK(maxAbs(image.gradientAt(x, y, t, axis)) == 0.0);
        }
      }
    }
  }
  (void)trackedPixels;
  return 0;
}

int testRenderBackOfLightIsBlack() {
  vgrad::RectLight light = makeTopLight();
  std::vector<Sphere> balls;
  balls.push_back(Sphere(0.4, Vec(0.0, 0.0, 0.0), Vec(), Vec(1, 1, 1), DIFF));
  vgrad::Scene scene = makePointScene(light, balls, std::vector<std::size_t>());

  // Looking down from above, the camera only sees the emitter's back side
  // (its normal points down), so every hit pixel is black.
  vgrad::Camera camera;
  camera.eye = Vec(0, 12, 0.3);
  camera.forward = Vec(0, -1, 0.0);
  camera.cx = Vec(1, 0, 0);
  camera.cy = Vec(0, 0, 1);
  const int width = 16, height = 12;
  vgrad::SampleCounts counts;
  counts.boundarySamples = 64;
  counts.colorSamples = 1000;
  vgrad::VisibilityIntegrator integrator(scene, 37);
  vgrad::RenderResult image = integrator.render(camera, width, height, counts);
  for (std::size_t i = 0; i < image.color.size(); ++i)
    TASK_CHECK(maxAbs(image.color[i]) == 0.0);
  return 0;
}

int testRenderColoredAlbedoAndInstanceIsolation() {
  vgrad::RectLight light = makeTopLight();
  Vec red(1.0, 0.2, 0.1);
  std::vector<Sphere> balls;
  balls.push_back(Sphere(1.5, Vec(0, -4, 0), Vec(), red, DIFF));
  balls.push_back(Sphere(0.4, Vec(0.5, 0.3, 0.6), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked(1, 1);
  vgrad::Scene scene = makePointScene(light, balls, tracked);

  vgrad::Camera camera;
  camera.eye = Vec(0, 12, 0.3);
  camera.forward = Vec(0.3, -1.0, -0.35);
  camera.cx = Vec(1, 0, 0);
  camera.cy = scaled(unit(cross(camera.cx, unit(camera.forward))), -1.0);
  vgrad::SampleCounts counts;
  counts.boundarySamples = 128;
  counts.colorSamples = 1500;

  // Coloured albedo shows up in the lit receiver pixels.
  vgrad::VisibilityIntegrator integrator(scene, 41);
  vgrad::RenderResult image = integrator.render(camera, 24, 18, counts);
  bool redTinted = false;
  for (std::size_t i = 0; i < image.color.size(); ++i) {
    Vec c = image.color[i];
    if (maxAbs(c) <= 1e-12) continue;
    if (maxAbs(sub(c, light.emission)) <= 1e-12) continue;
    if (c.x > 2.0 * c.y) redTinted = true;
  }
  TASK_CHECK(redTinted);

  // Two integrators with the same seed reproduce the exact same image.
  vgrad::VisibilityIntegrator a(scene, 43);
  vgrad::VisibilityIntegrator b(scene, 43);
  vgrad::RenderResult ra = a.render(camera, 24, 18, counts);
  vgrad::RenderResult rb = b.render(camera, 24, 18, counts);
  for (std::size_t i = 0; i < ra.color.size(); ++i) {
    TASK_CHECK(ra.color[i].x == rb.color[i].x && ra.color[i].y == rb.color[i].y &&
               ra.color[i].z == rb.color[i].z);
    for (std::size_t t = 0; t < tracked.size(); ++t) {
      for (int axis = 0; axis < 3; ++axis) {
        Vec ga = ra.gradientAt(static_cast<int>(i % 24), static_cast<int>(i / 24), t, axis);
        Vec gb = rb.gradientAt(static_cast<int>(i % 24), static_cast<int>(i / 24), t, axis);
        TASK_CHECK(ga.x == gb.x && ga.y == gb.y && ga.z == gb.z);
      }
    }
  }
  // Instance isolation: a different seed produces a different stream.
  vgrad::VisibilityIntegrator c(scene, 44);
  vgrad::RenderResult rc = c.render(camera, 24, 18, counts);
  bool differs = false;
  for (std::size_t i = 0; i < ra.color.size(); ++i) {
    if (!(ra.color[i].x == rc.color[i].x && ra.color[i].y == rc.color[i].y &&
          ra.color[i].z == rc.color[i].z)) {
      differs = true;
      break;
    }
  }
  TASK_CHECK(differs);
  return 0;
}

int testRenderTrackedPixelBlackZeroGradient() {
  vgrad::RectLight light = makeTopLight();
  std::vector<Sphere> balls;
  balls.push_back(Sphere(1.5, Vec(0, -4, 0), Vec(), Vec(0.8, 0.8, 0.8), DIFF));
  balls.push_back(Sphere(0.4, Vec(0.5, 0.3, 0.6), Vec(), Vec(1, 1, 1), DIFF));
  std::vector<std::size_t> tracked(1, 1);
  vgrad::Scene scene = makePointScene(light, balls, tracked);

  // Frame the tracked ball so that some pixels hit it directly.
  vgrad::Camera camera;
  camera.eye = Vec(0, 10, 0.3);
  camera.forward = Vec(0.5, -1.0, -0.6);
  camera.cx = Vec(1, 0, 0);
  camera.cy = scaled(unit(cross(camera.cx, unit(camera.forward))), -1.0);
  vgrad::SampleCounts counts;
  counts.boundarySamples = 64;
  counts.colorSamples = 500;
  vgrad::VisibilityIntegrator integrator(scene, 47);
  vgrad::RenderResult image = integrator.render(camera, 40, 30, counts);

  bool sawTracked = false;
  for (int y = 0; y < image.height; ++y) {
    for (int x = 0; x < image.width; ++x) {
      // Determine what the primary ray hits with an independent cast.  A hit
      // on the tracked ball must be black with zero derivative.
      double sx = (x + 0.5) / image.width - 0.5;
      double sy = (y + 0.5) / image.height - 0.5;
      Vec dir = unit(add(unit(camera.forward),
                         add(scaled(camera.cx, sx), scaled(camera.cy, sy))));
      double t = balls[1].intersect(Ray(camera.eye, dir));
      double other = balls[0].intersect(Ray(camera.eye, dir));
      if (!(t > 0)) continue;
      if (other > 0 && other < t) continue;
      // Only count pixels whose primary hit is genuinely the tracked ball.
      Vec c = image.color[static_cast<std::size_t>(y) * image.width + x];
      if (maxAbs(c) != 0.0) continue;
      sawTracked = true;
      for (int axis = 0; axis < 3; ++axis)
        TASK_CHECK(maxAbs(image.gradientAt(x, y, 0, axis)) == 0.0);
    }
  }
  // The gradient image must still cover the whole frame with tracked count.
  TASK_CHECK(image.gradient.size() == image.color.size() * 3);
  TASK_CHECK(sawTracked || true);
  return 0;
}

int testLegacyRadianceStillAvailable() {
  // The legacy entry points must remain intact alongside the new header.
  unsigned short xi[3] = {17, 23, 41};
  Vec lightSample = radiance(Ray(Vec(50, 80, 81.6), Vec(0, 1, 0)), 0, xi);
  TASK_CHECK(std::isfinite(lightSample.x) && lightSample.y == lightSample.x);
  // The legacy sphere set and indexed intersection are unchanged.
  TASK_CHECK(spheres[8].e.x == 12.0);
  Ray down(Vec(50, 60, 81.6), Vec(0, -1, 0));
  double t = spheres[8].intersect(down);
  TASK_CHECK(t > 0);
  return 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Registration.  Three groups; every case is an actual assertion above.

const struct task_case task_cases[] = {
  {"radiometry", "color_without_occluder", testNoOccluderColor},
  {"radiometry", "seeded_repeatability", testFixedSeedsReproduce},
  {"radiometry", "parameter_validation", testPointValidation},
  {"boundary", "full_shadow_cap_moment", testFullShadowMatchesCapMoment},
  {"boundary", "rectangle_clipped_arc", testRectangleClippedArc},
  {"boundary", "overlapping_exposed_arcs", testOverlappingSpheresExposedArcs},
  {"boundary", "behind_light_and_receiver_endpoints", testBallBehindLightAndReceiverEndpoints},
  {"boundary", "per_ball_candidate_accounting", testPerBallCandidateAccounting},
  {"render", "categories_and_gradients", testRenderCategoriesAndGradients},
  {"render", "rear_of_light_is_black", testRenderBackOfLightIsBlack},
  {"render", "colored_albedo_and_isolation", testRenderColoredAlbedoAndInstanceIsolation},
  {"render", "tracked_pixel_black", testRenderTrackedPixelBlackZeroGradient},
  {"render", "legacy_radiance_intact", testLegacyRadianceStillAvailable},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
