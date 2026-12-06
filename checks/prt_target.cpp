// PRT target checks. Registers the transport / edits / integration groups
// consumed by task_support/driver.c. This file defines no main.

#include "task_support/check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "Render/Software/PrtTransferSoft.h"
#include "checks/fixture.hpp"

using namespace SoftGL;

namespace {

constexpr double PI = 3.14159265358979323846;

bool nearEq(double a, double b, double absTol = 1e-8, double relTol = 1e-8) {
  double d = std::abs(a - b);
  return d <= absTol + relTol * std::max(std::abs(a), std::abs(b));
}

bool nearEqVec(const glm::dvec3 &a, const glm::dvec3 &b, double absTol = 1e-8,
               double relTol = 1e-8) {
  return nearEq(a.x, b.x, absTol, relTol) && nearEq(a.y, b.y, absTol, relTol) &&
         nearEq(a.z, b.z, absTol, relTol);
}

// Test-local dense Gaussian solver (independent of the implementation LU).
bool denseSolve(std::vector<double> a, std::vector<double> b, std::vector<double> &x, int n) {
  for (int col = 0; col < n; ++col) {
    int piv = col;
    double best = std::abs(a[static_cast<size_t>(col) * n + col]);
    for (int row = col + 1; row < n; ++row) {
      double v = std::abs(a[static_cast<size_t>(row) * n + col]);
      if (v > best) {
        best = v;
        piv = row;
      }
    }
    if (best < 1e-14) return false;
    if (piv != col) {
      for (int j = 0; j < n; ++j) std::swap(a[static_cast<size_t>(col) * n + j],
                                           a[static_cast<size_t>(piv) * n + j]);
      std::swap(b[col], b[piv]);
    }
    double diag = a[static_cast<size_t>(col) * n + col];
    for (int row = col + 1; row < n; ++row) {
      double f = a[static_cast<size_t>(row) * n + col] / diag;
      if (f == 0.0) continue;
      for (int j = col; j < n; ++j) {
        a[static_cast<size_t>(row) * n + j] -= f * a[static_cast<size_t>(col) * n + j];
      }
      b[row] -= f * b[col];
    }
  }
  x.assign(n, 0.0);
  for (int i = n - 1; i >= 0; --i) {
    double s = b[i];
    for (int j = i + 1; j < n; ++j) s -= a[static_cast<size_t>(i) * n + j] * x[j];
    x[i] = s / a[static_cast<size_t>(i) * n + i];
  }
  return true;
}

// ---------------------------------------------------------------------------
// Independent hemisphere ray reference (double, explicit ray-triangle).
// ---------------------------------------------------------------------------

struct RMesh {
  std::vector<glm::dvec3> pos;
  std::vector<glm::dvec3> nrm;
  std::vector<glm::dvec3> alb;
  std::vector<std::array<size_t, 3>> faces;
};

struct RSample {
  int x, y;
  double du, dv, w;
};

struct RView {
  glm::dvec3 f, r, u;
  std::vector<RSample> samples;
};

void refSh(const glm::dvec3 &d, double sh[9]) {
  double x = d.x, y = d.y, z = d.z;
  sh[0] = 0.28209479177387814;
  sh[1] = 0.4886025119029199 * y;
  sh[2] = 0.4886025119029199 * z;
  sh[3] = 0.4886025119029199 * x;
  sh[4] = 1.0925484305920792 * x * y;
  sh[5] = 1.0925484305920792 * y * z;
  sh[6] = 0.31539156525252005 * (3.0 * z * z - 1.0);
  sh[7] = 1.0925484305920792 * x * z;
  sh[8] = 0.5462742152960396 * (x * x - y * y);
}

std::vector<RView> refViews(const RMesh &m, size_t i, unsigned R) {
  glm::dvec3 n = glm::normalize(m.nrm[i]);
  glm::dvec3 aux = (std::abs(n.y) < 0.9) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
  glm::dvec3 t = glm::normalize(glm::cross(aux, n));
  glm::dvec3 b = glm::cross(n, t);
  double Rd = static_cast<double>(R);
  std::vector<RView> views(5);
  views[0].f = n; views[0].r = t; views[0].u = b;
  for (int y = 0; y < (int)R; ++y)
    for (int x = 0; x < (int)R; ++x) {
      double u = (2 * x + 1) / Rd - 1.0;
      double v = (2 * y + 1) / Rd - 1.0;
      double w = 4.0 / (Rd * Rd * PI * std::pow(1 + u * u + v * v, 2));
      views[0].samples.push_back({x, y, u, v, w});
    }
  const glm::dvec3 sides[4] = {t, -t, b, -b};
  for (int v = 0; v < 4; ++v) {
    views[v + 1].f = sides[v];
    views[v + 1].r = glm::cross(n, sides[v]);
    views[v + 1].u = n;
    for (int y = (int)R / 2; y < (int)R; ++y) {
      double z = (2 * y + 1) / Rd - 1.0;
      for (int x = 0; x < (int)R; ++x) {
        double u = (2 * x + 1) / Rd - 1.0;
        double w = 4.0 * z / (Rd * Rd * PI * std::pow(1 + u * u + z * z, 2));
        views[v + 1].samples.push_back({x, y, u, z, w});
      }
    }
  }
  return views;
}

bool rayTri(const glm::dvec3 &o, const glm::dvec3 &d, const glm::dvec3 &a,
            const glm::dvec3 &b, const glm::dvec3 &c, double &t,
            double &wa, double &wb, double &wc) {
  const double eps = 1e-12;
  glm::dvec3 e1 = b - a, e2 = c - a;
  glm::dvec3 h = glm::cross(d, e2);
  double det = glm::dot(e1, h);
  if (std::abs(det) < eps) return false;
  double invDet = 1.0 / det;
  glm::dvec3 s = o - a;
  double u = glm::dot(s, h) * invDet;
  if (u < -1e-8 || u > 1 + 1e-8) return false;
  glm::dvec3 q = glm::cross(s, e1);
  double vv = glm::dot(d, q) * invDet;
  if (vv < -1e-8 || u + vv > 1 + 1e-8) return false;
  t = glm::dot(e2, q) * invDet;
  if (t <= 1e-9) return false;
  wa = 1.0 - u - vv;
  wb = u;
  wc = vv;
  return true;
}

bool faceContains(const std::array<size_t, 3> &f, size_t v) {
  return f[0] == v || f[1] == v || f[2] == v;
}

struct RefBake {
  std::vector<double> G;  // N*N
  std::vector<double> B;  // N*9
};

RefBake referenceBake(const RMesh &m, unsigned R, double offset) {
  size_t n = m.pos.size();
  RefBake out;
  out.G.assign(n * n, 0.0);
  out.B.assign(n * 9, 0.0);
  // The grid weights are intrinsic to R (the axes only rotate the grid), so
  // the joint five-view normalization sum is computed once.
  double wSum = 0.0;
  for (const RView &v : refViews(m, 0, R))
    for (const RSample &s : v.samples) wSum += s.w;
  for (size_t i = 0; i < n; ++i) {
    glm::dvec3 nrm = glm::normalize(m.nrm[i]);
    glm::dvec3 origin = m.pos[i] + offset * nrm;
    std::vector<RView> views = refViews(m, i, R);
    for (int vi = 0; vi < 5; ++vi) {
      const RView &view = views[vi];
      for (const RSample &s : view.samples) {
        double w = s.w / wSum;
        glm::dvec3 d0 = view.f + s.du * view.r + s.dv * view.u;
        glm::dvec3 dir = glm::normalize(d0);
        double sh[9];
        refSh(dir, sh);

        bool found = false;
        size_t bestFace = 0;
        double bestT = std::numeric_limits<double>::infinity();
        double bw[3] = {0, 0, 0};
        for (size_t fi = 0; fi < m.faces.size(); ++fi) {
          const auto &f = m.faces[fi];
          if (faceContains(f, i)) continue;
          double t, wa, wb, wc;
          if (!rayTri(origin, dir, m.pos[f[0]], m.pos[f[1]], m.pos[f[2]], t, wa, wb, wc))
            continue;
          // Nearest hit; face index breaks exact projected-depth ties.
          if (!found || t < bestT - 1e-10 ||
              (std::abs(t - bestT) <= 1e-10 && fi < bestFace)) {
            found = true;
            bestFace = fi;
            bestT = t;
            bw[0] = wa; bw[1] = wb; bw[2] = wc;
          }
        }
        if (!found) {
          for (int k = 0; k < 9; ++k) out.B[i * 9 + k] += w * sh[k];
          continue;
        }
        const auto &f = m.faces[bestFace];
        // Contract winding convention: front side is the side the stored
        // corner order's normal points to; a ray travels against it.
        glm::dvec3 nf = glm::normalize(glm::cross(m.pos[f[1]] - m.pos[f[0]],
                                                 m.pos[f[2]] - m.pos[f[0]]));
        if (glm::dot(dir, nf) < 0.0) {
          out.G[i * n + f[0]] += w * bw[0];
          out.G[i * n + f[1]] += w * bw[1];
          out.G[i * n + f[2]] += w * bw[2];
        }
        // Back nearest hit is absorbed: no G and no sky contribution.
      }
    }
  }
  return out;
}

PrtMeshSoft toPrt(const RMesh &m) {
  PrtMeshSoft pm;
  pm.vertices.resize(m.pos.size());
  for (size_t i = 0; i < m.pos.size(); ++i) {
    pm.vertices[i].position = m.pos[i];
    pm.vertices[i].normal = m.nrm[i];
    pm.vertices[i].albedo = m.alb[i];
  }
  pm.faces = m.faces;
  return pm;
}

// Concave octant corner: floor (normal +Y), back wall z=0 (+Z), side wall
// x=0 (+X), plus the shared corner vertex. Connected G graph so edits
// propagate across faces.
RMesh cornerMesh(double albedoFloor = 0.55, glm::dvec3 wallZ = {0.70, 0.50, 0.40},
                 glm::dvec3 wallX = {0.40, 0.50, 0.70}) {
  RMesh m;
  auto addV = [&](glm::dvec3 p, glm::dvec3 n, glm::dvec3 a) {
    m.pos.push_back(p); m.nrm.push_back(n); m.alb.push_back(a);
    return m.pos.size() - 1;
  };
  size_t c = addV({0, 0, 0}, glm::normalize(glm::dvec3(1, 1, 1)), {0.6, 0.6, 0.6});
  // Floor quad y=0, winding normal +Y: (c, v2, v1) and (c, v3, v2).
  size_t f1 = addV({2, 0, 0}, {0, 1, 0}, {albedoFloor, albedoFloor, albedoFloor});
  size_t f2 = addV({2, 0, 2}, {0, 1, 0}, {albedoFloor, albedoFloor, albedoFloor});
  size_t f3 = addV({0, 0, 2}, {0, 1, 0}, {albedoFloor, albedoFloor, albedoFloor});
  m.faces.push_back({c, f2, f1});
  m.faces.push_back({c, f3, f2});
  // Back wall z=0, normal +Z: (c, w1, w2) and (c, w2, w3).
  size_t wz1 = addV({2, 0, 0}, {0, 0, 1}, wallZ);
  size_t wz2 = addV({2, 2, 0}, {0, 0, 1}, wallZ);
  size_t wz3 = addV({0, 2, 0}, {0, 0, 1}, wallZ);
  m.faces.push_back({c, wz1, wz2});
  m.faces.push_back({c, wz2, wz3});
  // Side wall x=0, normal +X: (c, x2, x1) and (c, x3, x2).
  size_t wx1 = addV({0, 0, 2}, {1, 0, 0}, wallX);
  size_t wx2 = addV({0, 2, 2}, {1, 0, 0}, wallX);
  size_t wx3 = addV({0, 2, 0}, {1, 0, 0}, wallX);
  m.faces.push_back({c, wx2, wx1});
  m.faces.push_back({c, wx3, wx2});
  return m;
}

// The fixed api_consumer-style single excluded triangle.
RMesh apiMesh(double albedo = 0.5) {
  RMesh m;
  m.pos = {{-.5, -.5, .5}, {.5, -.5, .5}, {0, .5, .5}};
  m.nrm = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
  m.alb = {{albedo, albedo, albedo}, {albedo, albedo, albedo}, {albedo, albedo, albedo}};
  m.faces = {{{0, 1, 2}}};
  return m;
}

// Two stacked sheets along +Z from a +Z receiver: a near back-face sheet
// at z=1.2 (winding normal +Z, along the ray -> ray hits its back side and
// is absorbed) and a front-wound sheet at z=2.4 (normal -Z) behind it,
// which must be blocked by the near sheet. Used for back-absorption /
// occlusion.
RMesh occlusionMesh() {
  RMesh m;
  // Receiver triangle A at z=0, normal +Z (its only face is self-excluded).
  m.pos = {{-0.4, -0.4, 0}, {0.4, -0.4, 0}, {0, 0.4, 0}};
  m.nrm = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
  m.alb = {{0.5, 0.5, 0.5}, {0.5, 0.5, 0.5}, {0.5, 0.5, 0.5}};
  m.faces = {{{0, 1, 2}}};
  // Near absorbing sheet at z=1.2, wound normal +Z (back side to +Z rays).
  size_t b0 = m.pos.size();
  m.pos.push_back({-0.5, -0.5, 1.2}); m.nrm.push_back({0, 0, 1}); m.alb.push_back({0.8, 0.2, 0.2});
  size_t b1 = m.pos.size();
  m.pos.push_back({0.5, -0.5, 1.2}); m.nrm.push_back({0, 0, 1}); m.alb.push_back({0.8, 0.2, 0.2});
  size_t b2 = m.pos.size();
  m.pos.push_back({0, 0.5, 1.2}); m.nrm.push_back({0, 0, 1}); m.alb.push_back({0.8, 0.2, 0.2});
  m.faces.push_back({b0, b1, b2});
  // Far front sheet at z=2.4, reverse wound -> normal -Z (front to rays).
  size_t f0 = m.pos.size();
  m.pos.push_back({-0.5, -0.5, 2.4}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.2, 0.4, 0.8});
  size_t f1 = m.pos.size();
  m.pos.push_back({0.5, -0.5, 2.4}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.2, 0.4, 0.8});
  size_t f2 = m.pos.size();
  m.pos.push_back({0, 0.5, 2.4}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.2, 0.4, 0.8});
  m.faces.push_back({f0, f2, f1});
  return m;
}

// Huge wall that extends well outside the R x R 90-degree views, forcing
// real frustum clipping in the renderer while sampled rays still hit it.
// Wound with normal -Z so the +Z-hemisphere receivers see its front side.
RMesh clipMesh() {
  RMesh m = apiMesh(0.5);
  // Big sheet at z=1.0 spanning [-30,30] x [-30,30], normal -Z.
  size_t a = m.pos.size();
  m.pos.push_back({-30, -30, 1.0}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.6, 0.6, 0.6});
  size_t b = m.pos.size();
  m.pos.push_back({30, -30, 1.0}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.6, 0.6, 0.6});
  size_t c = m.pos.size();
  m.pos.push_back({30, 30, 1.0}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.6, 0.6, 0.6});
  size_t d = m.pos.size();
  m.pos.push_back({-30, 30, 1.0}); m.nrm.push_back({0, 0, -1}); m.alb.push_back({0.6, 0.6, 0.6});
  m.faces.push_back({a, c, b});
  m.faces.push_back({a, d, c});
  return m;
}

// Dense reference coefficients for a given (possibly edited) albedo table.
std::vector<std::array<glm::dvec3, 9>> denseCoeffs(const PrtTransferSoft &p, const RMesh &m) {
  size_t n = m.pos.size();
  std::vector<std::array<glm::dvec3, 9>> T(n);
  for (int c = 0; c < 3; ++c) {
    std::vector<double> A(n * n);
    for (size_t i = 0; i < n; ++i) {
      A[i * n + i] = 1.0;
      double rho = c == 0 ? m.alb[i].x : (c == 1 ? m.alb[i].y : m.alb[i].z);
      for (size_t j = 0; j < n; ++j) A[i * n + j] -= rho * p.coupling(i, j);
    }
    for (int k = 0; k < 9; ++k) {
      std::vector<double> rhs(n);
      for (size_t i = 0; i < n; ++i) {
        double rho = c == 0 ? m.alb[i].x : (c == 1 ? m.alb[i].y : m.alb[i].z);
        rhs[i] = rho * p.sky(i)[k];
      }
      std::vector<double> x;
      bool ok = denseSolve(A, rhs, x, (int)n);
      if (!ok) throw std::runtime_error("test dense solve failed");
      for (size_t i = 0; i < n; ++i) T[i][k][c] = x[i];
    }
  }
  return T;
}

double transportResidual(const PrtTransferSoft &p, const RMesh &m) {
  size_t n = m.pos.size();
  double worst = 0.0;
  for (int c = 0; c < 3; ++c)
    for (size_t i = 0; i < n; ++i)
      for (int k = 0; k < 9; ++k) {
        double t = p.coefficients(i)[k][c];
        double rho = c == 0 ? m.alb[i].x : (c == 1 ? m.alb[i].y : m.alb[i].z);
        double gt = 0.0;
        for (size_t j = 0; j < n; ++j) gt += p.coupling(i, j) * p.coefficients(j)[k][c];
        worst = std::max(worst, std::abs(t - rho * (p.sky(i)[k] + gt)));
      }
  return worst;
}

}  // namespace

// ===========================================================================
// transport group
// ===========================================================================

static int case_transport_ray_reference() {
  fixture::Target target;
  RMesh rm = cornerMesh();
  PrtMeshSoft pm = toPrt(rm);
  PrtBakeSettings settings;
  settings.resolution = 8;
  settings.offset = 0.001;
  settings.farDistance = 20.0;

  auto p = PrtTransferSoft::bake(target.r, pm, settings);
  TASK_CHECK(p != nullptr);
  TASK_CHECK(p->vertexCount() == rm.pos.size());
  PrtStatsSoft st = p->stats();
  TASK_CHECK(st.captured_views == 5 * rm.pos.size());
  TASK_CHECK(st.full_factorizations == 3);
  TASK_CHECK(st.update_rank == 0);

  RefBake ref = referenceBake(rm, 8, settings.offset);
  size_t n = rm.pos.size();
  double maxG = 0.0, maxB = 0.0;
  size_t gNonZero = 0;
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      double got = p->coupling(i, j);
      maxG = std::max(maxG, std::abs(got - ref.G[i * n + j]));
      if (got > 1e-6) ++gNonZero;
      TASK_CHECK(got >= -1e-12);
    }
    auto sky = p->sky(i);
    for (int k = 0; k < 9; ++k) {
      maxB = std::max(maxB, std::abs(sky[k] - ref.B[i * 9 + k]));
    }
    // Row energy: G row sum plus normalized background weight <= 1.
    double rowSum = 0.0;
    for (size_t j = 0; j < n; ++j) rowSum += p->coupling(i, j);
    double sky0 = p->sky(i)[0];
    TASK_CHECK(rowSum + sky0 / 0.28209479177387814 <= 1.0 + 1e-9);
  }
  // Contract capture/reference tolerance.
  TASK_CHECK(maxG <= 2e-4);
  TASK_CHECK(maxB <= 2e-4);
  TASK_CHECK(gNonZero > 10);

  // Dense solver agreement on the nine coefficients.
  std::vector<std::array<glm::dvec3, 9>> refT = denseCoeffs(*p, rm);
  double maxT = 0.0;
  for (size_t i = 0; i < n; ++i)
    for (int k = 0; k < 9; ++k)
      for (int c = 0; c < 3; ++c)
        maxT = std::max(maxT, std::abs(p->coefficients(i)[k][c] - refT[i][k][c]));
  TASK_CHECK(maxT <= 1e-8 + 1e-8 * 1.0);
  TASK_CHECK(transportResidual(*p, rm) <= 1e-9);

  // Signed SH coefficients must actually occur and be preserved.
  bool hasNegativeBand = false;
  for (size_t i = 0; i < n; ++i)
    for (int k = 1; k < 9; ++k)
      for (int c = 0; c < 3; ++c)
        if (p->coefficients(i)[k][c] < -1e-6) hasNegativeBand = true;
  TASK_CHECK(hasNegativeBand);

  // evaluate is the linear SH combination, no clamping.
  std::array<glm::dvec3, 9> env{};
  env[2] = glm::dvec3(0.7, -0.3, 0.2);
  for (size_t i = 0; i < n; ++i) {
    glm::dvec3 expected(0, 0, 0);
    for (int k = 0; k < 9; ++k) expected += p->coefficients(i)[k] * env[k];
    TASK_CHECK(nearEqVec(p->evaluate(i, env), expected, 1e-12, 1e-12));
  }
  return 0;
}

static int case_transport_occlusion_backface_clip() {
  // Back-face absorption + front face behind blocked.
  {
    fixture::Target target;
    RMesh rm = occlusionMesh();
    PrtBakeSettings settings;
    settings.resolution = 8;
    settings.farDistance = 20.0;
    auto p = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
    TASK_CHECK(p != nullptr);
    RefBake ref = referenceBake(rm, 8, settings.offset);
    size_t n = rm.pos.size();
    double maxG = 0.0, maxB = 0.0;
    for (size_t i = 0; i < n; ++i)
      for (size_t j = 0; j < n; ++j)
        maxG = std::max(maxG, std::abs(p->coupling(i, j) - ref.G[i * n + j]));
    for (size_t i = 0; i < n; ++i)
      for (int k = 0; k < 9; ++k)
        maxB = std::max(maxB, std::abs(p->sky(i)[k] - ref.B[i * 9 + k]));
    TASK_CHECK(maxG <= 2e-4);
    TASK_CHECK(maxB <= 2e-4);
    // Receiver 0..2 (the front triangle) must not couple to the far front
    // sheet vertices 5,6,7? indices: receiver verts 0-2; near back sheet
    // 3,4,5; far front sheet 6,7,8. Back sheet is absorbed -> no G to 3..5;
    // far sheet is blocked -> no G to 6..8 either.
    for (size_t i = 0; i < 3; ++i) {
      double toNear = p->coupling(i, 3) + p->coupling(i, 4) + p->coupling(i, 5);
      double toFar = p->coupling(i, 6) + p->coupling(i, 7) + p->coupling(i, 8);
      TASK_CHECK(toNear < 1e-9);
      TASK_CHECK(toFar < 1e-9);
      // Absorbed weights are not moved to sky: B0 stays below the full-sky
      // constant c0 for these receivers.
      TASK_CHECK(p->sky(i)[0] < 0.28209479177387814 - 1e-4);
    }
  }

  // Real clipping: oversized wall beyond the 90-degree views.
  {
    fixture::Target target;
    RMesh rm = clipMesh();
    PrtBakeSettings settings;
    settings.resolution = 8;
    settings.farDistance = 200.0;  // covers the +/-30 wall vertex spacing
    auto p = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
    TASK_CHECK(p != nullptr);
    RefBake ref = referenceBake(rm, 8, settings.offset);
    size_t n = rm.pos.size();
    double maxG = 0.0, maxB = 0.0;
    for (size_t i = 0; i < n; ++i)
      for (size_t j = 0; j < n; ++j)
        maxG = std::max(maxG, std::abs(p->coupling(i, j) - ref.G[i * n + j]));
    for (size_t i = 0; i < n; ++i)
      for (int k = 0; k < 9; ++k)
        maxB = std::max(maxB, std::abs(p->sky(i)[k] - ref.B[i * 9 + k]));
    TASK_CHECK(maxG <= 2e-4);
    TASK_CHECK(maxB <= 2e-4);
    TASK_CHECK(transportResidual(*p, rm) <= 1e-9);
  }
  return 0;
}

static int case_transport_validation() {
  fixture::Target target;
  RMesh good = cornerMesh();
  PrtBakeSettings base;
  base.resolution = 8;
  base.farDistance = 20.0;

  auto expectThrow = [&](PrtMeshSoft &pm, PrtBakeSettings &st) -> bool {
    try {
      auto p = PrtTransferSoft::bake(target.r, pm, st);
      (void)p;
    } catch (const std::invalid_argument &) {
      return true;
    } catch (...) {
      return false;
    }
    return false;
  };

  PrtMeshSoft pm = toPrt(good);
  PrtBakeSettings st = base;
  st.resolution = 5;
  TASK_CHECK(expectThrow(pm, st));  // odd R
  st = base; st.resolution = 2;
  TASK_CHECK(expectThrow(pm, st));  // small R
  st = base; st.resolution = 128;
  TASK_CHECK(expectThrow(pm, st));  // large R
  st = base; st.offset = 0.0;
  TASK_CHECK(expectThrow(pm, st));  // zero offset
  st = base; st.offset = -0.01;
  TASK_CHECK(expectThrow(pm, st));  // negative offset
  st = base; st.farDistance = 0.5;
  TASK_CHECK(expectThrow(pm, st));  // far too small
  st = base; st.farDistance = std::numeric_limits<double>::quiet_NaN();
  TASK_CHECK(expectThrow(pm, st));  // nan far

  PrtMeshSoft bad = pm;
  bad.vertices[0].position.x = std::numeric_limits<double>::quiet_NaN();
  st = base;
  TASK_CHECK(expectThrow(bad, st));  // nan position

  bad = pm;
  bad.vertices[0].normal = {0, 0, 0};
  TASK_CHECK(expectThrow(bad, st));  // zero normal

  bad = pm;
  bad.vertices[0].albedo = {1.0, 0.5, 0.5};
  TASK_CHECK(expectThrow(bad, st));  // albedo > 0.8

  bad = pm;
  bad.vertices[0].albedo = {-0.1, 0.5, 0.5};
  TASK_CHECK(expectThrow(bad, st));  // negative albedo

  bad = pm;
  bad.faces[0][0] = 999;
  TASK_CHECK(expectThrow(bad, st));  // face oob

  bad = pm;
  bad.faces[0] = {0, 0, 1};
  TASK_CHECK(expectThrow(bad, st));  // repeated corner

  bad = pm;
  bad.faces[0] = {0, 1, 0};
  TASK_CHECK(expectThrow(bad, st));  // repeated corner (degenerate)

  // Empty mesh.
  PrtMeshSoft empty;
  st = base;
  TASK_CHECK(expectThrow(empty, st));  // empty vertices

  // A failed bake must not leave the renderer unusable: caller shader still draws.
  target.triangle(0.25f);
  RGBA px = target.pixel(8, 6);
  TASK_CHECK(px.r == 255 && px.g == 0 && px.b == 0);
  return 0;
}

// ===========================================================================
// edits group
// ===========================================================================

static int case_edit_dense_single_and_stats() {
  fixture::Target target;
  RMesh rm = cornerMesh();
  PrtBakeSettings settings;
  settings.resolution = 8;
  settings.farDistance = 20.0;
  auto p = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
  TASK_CHECK(p->stats().full_factorizations == 3);

  // Edit one vertex: index 5 is the warm back-wall top corner (wz2).
  size_t edited = 5;
  glm::dvec3 newRho(0.8, 0.1, 0.1);
  auto q = p->editAlbedos({{edited, newRho}});
  TASK_CHECK(q != nullptr);
  PrtStatsSoft qs = q->stats();
  TASK_CHECK(qs.captured_views == 0);
  TASK_CHECK(qs.full_factorizations == 0);
  TASK_CHECK(qs.update_rank == 1);
  // Bake resource stats untouched.
  TASK_CHECK(p->stats().captured_views == 5 * rm.pos.size());
  TASK_CHECK(p->stats().full_factorizations == 3);
  TASK_CHECK(p->stats().update_rank == 0);

  RMesh editedMesh = rm;
  editedMesh.alb[edited] = newRho;
  std::vector<std::array<glm::dvec3, 9>> refT = denseCoeffs(*q, editedMesh);
  double maxT = 0.0;
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      for (int c = 0; c < 3; ++c)
        maxT = std::max(maxT, std::abs(q->coefficients(i)[k][c] - refT[i][k][c]));
  TASK_CHECK(maxT <= 1e-8 + 1e-8);
  TASK_CHECK(transportResidual(*q, editedMesh) <= 1e-9);

  // Old resource unchanged and still solves its original albedo.
  std::vector<std::array<glm::dvec3, 9>> oldT = denseCoeffs(*p, rm);
  double oldDrift = 0.0;
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      oldDrift = std::max(oldDrift, glm::length(p->coefficients(i)[k] - oldT[i][k]));
  TASK_CHECK(oldDrift <= 1e-8);

  // Multi-bounce propagation: many non-edited vertices must change.
  size_t changedRows = 0;
  for (size_t i = 0; i < rm.pos.size(); ++i) {
    double d = 0.0;
    for (int k = 0; k < 9; ++k) d += glm::length(q->coefficients(i)[k] - p->coefficients(i)[k]);
    if (d > 1e-7) ++changedRows;
  }
  TASK_CHECK(changedRows >= rm.pos.size() - 1);

  // evaluate linearity against direct coefficient combination.
  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(3.544907701811032);
  env[6] = glm::dvec3(0.25, -0.1, 0.05);
  for (size_t i = 0; i < rm.pos.size(); ++i) {
    glm::dvec3 e = q->evaluate(i, env);
    glm::dvec3 expected(0, 0, 0);
    for (int k = 0; k < 9; ++k) expected += q->coefficients(i)[k] * env[k];
    TASK_CHECK(nearEqVec(e, expected, 1e-12, 1e-12));
  }
  return 0;
}

static int case_edit_batch_validation_atomicity() {
  fixture::Target target;
  RMesh rm = cornerMesh();
  PrtBakeSettings settings;
  settings.resolution = 6;
  settings.farDistance = 20.0;
  auto p = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
  TASK_CHECK(p != nullptr);

  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(1.0 / 0.28209479177387814);
  glm::dvec3 before = p->evaluate(3, env);
  auto snapCoeff = p->coefficients(4);

  auto checkInvalid = [&](const std::vector<std::pair<size_t, glm::dvec3>> &batch) -> bool {
    try {
      auto q = p->editAlbedos(batch);
      (void)q;
    } catch (const std::invalid_argument &) {
      return true;
    } catch (...) {
      return false;
    }
    return false;
  };

  std::vector<std::pair<size_t, glm::dvec3>> badBatch;
  badBatch = {{0, {0.5, 0.5, 0.5}}, {1, {0.5, 0.5, 0.5}}, {2, {0.5, 0.5, 0.5}},
              {3, {0.5, 0.5, 0.5}}, {4, {0.5, 0.5, 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // 5 vertices
  badBatch = {{0, {0.5, 0.5, 0.5}}, {0, {0.6, 0.6, 0.6}}};
  TASK_CHECK(checkInvalid(badBatch));  // duplicate
  badBatch = {{999, {0.5, 0.5, 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // out of range
  badBatch = {{0, {1.0, 0.5, 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // over range
  badBatch = {{0, {-0.01, 0.5, 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // negative
  badBatch = {{0, {std::numeric_limits<double>::quiet_NaN(), 0.5, 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // NaN
  badBatch = {{0, {0.5, std::numeric_limits<double>::infinity(), 0.5}}};
  TASK_CHECK(checkInvalid(badBatch));  // infinity

  // Failed batches must not pollute the old resource.
  TASK_CHECK(nearEqVec(p->evaluate(3, env), before, 1e-14, 1e-14));
  TASK_CHECK(nearEqVec(p->coefficients(4)[0], snapCoeff[0], 1e-14, 1e-14));
  TASK_CHECK(p->stats().full_factorizations == 3);

  // A valid batch after invalid ones still works and reports real rank.
  auto q = p->editAlbedos({{2, {0.1, 0.2, 0.3}}, {5, {0.7, 0.7, 0.7}}});
  TASK_CHECK(q != nullptr);
  TASK_CHECK(q->stats().update_rank == 2);
  TASK_CHECK(q->stats().captured_views == 0);
  TASK_CHECK(q->stats().full_factorizations == 0);

  RMesh edited = rm;
  edited.alb[2] = {0.1, 0.2, 0.3};
  edited.alb[5] = {0.7, 0.7, 0.7};
  std::vector<std::array<glm::dvec3, 9>> refT = denseCoeffs(*q, edited);
  double maxT = 0.0;
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      for (int c = 0; c < 3; ++c)
        maxT = std::max(maxT, std::abs(q->coefficients(i)[k][c] - refT[i][k][c]));
  TASK_CHECK(maxT <= 1e-8 + 1e-8);
  TASK_CHECK(transportResidual(*q, edited) <= 1e-9);

  // Empty batch is legal and yields an independent equal resource, rank 0.
  auto e = p->editAlbedos({});
  TASK_CHECK(e != nullptr);
  TASK_CHECK(e->stats().update_rank == 0);
  TASK_CHECK(e->stats().captured_views == 0);
  TASK_CHECK(e->stats().full_factorizations == 0);
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      TASK_CHECK(nearEqVec(e->coefficients(i)[k], p->coefficients(i)[k], 1e-14, 1e-14));

  // No-op values relative to the current resource are not an effective rank.
  auto noop = q->editAlbedos({{2, edited.alb[2]}});
  TASK_CHECK(noop->stats().update_rank == 0);
  for (size_t i = 0; i < rm.pos.size(); ++i)
    TASK_CHECK(nearEqVec(noop->coefficients(i)[0], q->coefficients(i)[0], 1e-14, 1e-14));
  return 0;
}

static int case_edit_chain_lowrank() {
  fixture::Target target;
  RMesh rm = cornerMesh();
  PrtBakeSettings settings;
  settings.resolution = 8;
  settings.farDistance = 20.0;
  auto p0 = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
  TASK_CHECK(p0->stats().captured_views == 5 * rm.pos.size());

  // Batch 1: two vertices.
  RMesh m1 = rm;
  m1.alb[1] = {0.8, 0.2, 0.2};
  m1.alb[6] = {0.2, 0.2, 0.8};
  auto p1 = p0->editAlbedos({{1, m1.alb[1]}, {6, m1.alb[6]}});
  TASK_CHECK(p1->stats().update_rank == 2);
  TASK_CHECK(p1->stats().full_factorizations == 0);

  // Batch 2: one new vertex plus re-edit of a vertex from batch 1.
  RMesh m2 = m1;
  m2.alb[1] = {0.1, 0.8, 0.1};  // re-edit v1
  m2.alb[8] = {0.8, 0.8, 0.1};  // new v8
  auto p2 = p1->editAlbedos({{1, m2.alb[1]}, {8, m2.alb[8]}});
  TASK_CHECK(p2->stats().update_rank == 2);
  TASK_CHECK(p2->stats().captured_views == 0);
  TASK_CHECK(p2->stats().full_factorizations == 0);

  // Batch 3: single edit to zero albedo.
  RMesh m3 = m2;
  m3.alb[3] = {0.0, 0.0, 0.0};
  auto p3 = p2->editAlbedos({{3, {0, 0, 0}}});
  TASK_CHECK(p3->stats().update_rank == 1);

  // Each chained result must match its own cumulative dense solve.
  auto checkAgainst = [&](const std::shared_ptr<const PrtTransferSoft> &p, const RMesh &m) -> bool {
    std::vector<std::array<glm::dvec3, 9>> refT = denseCoeffs(*p, m);
    double maxT = 0.0;
    for (size_t i = 0; i < rm.pos.size(); ++i)
      for (int k = 0; k < 9; ++k)
        for (int c = 0; c < 3; ++c)
          maxT = std::max(maxT, std::abs(p->coefficients(i)[k][c] - refT[i][k][c]));
    return maxT <= 1e-8 + 1e-8 && transportResidual(*p, m) <= 1e-9;
  };
  TASK_CHECK(checkAgainst(p1, m1));
  TASK_CHECK(checkAgainst(p2, m2));
  TASK_CHECK(checkAgainst(p3, m3));

  // Zero-albedo vertex has (numerically) exactly zero outgoing coefficients.
  for (int k = 0; k < 9; ++k) TASK_CHECK(glm::length(p3->coefficients(3)[k]) <= 1e-12);

  // Old snapshots are immutable after later edits.
  std::vector<std::array<glm::dvec3, 9>> ref0 = denseCoeffs(*p0, rm);
  double drift0 = 0.0;
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      drift0 = std::max(drift0, glm::length(p0->coefficients(i)[k] - ref0[i][k]));
  TASK_CHECK(drift0 <= 1e-9);
  std::vector<std::array<glm::dvec3, 9>> ref1 = denseCoeffs(*p1, m1);
  double drift1 = 0.0;
  for (size_t i = 0; i < rm.pos.size(); ++i)
    for (int k = 0; k < 9; ++k)
      drift1 = std::max(drift1, glm::length(p1->coefficients(i)[k] - ref1[i][k]));
  TASK_CHECK(drift1 <= 1e-9);

  // Continuous edits do not accumulate obvious drift: final residual tight.
  TASK_CHECK(transportResidual(*p3, m3) < 1e-10);
  return 0;
}

// ===========================================================================
// integration group
// ===========================================================================

static int case_integration_draw_bytes_and_restore() {
  fixture::Target target(17, 13);
  RMesh rm = apiMesh(0.5);
  PrtBakeSettings settings;
  settings.resolution = 4;
  settings.farDistance = 10.0;
  auto p = PrtTransferSoft::bake(target.r, toPrt(rm), settings);
  TASK_CHECK(p != nullptr);

  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(3.544907701811032);  // 1 / SH0 -> response 0.5

  // Background blue from the Target clear is untouched by bake.
  RGBA bg = target.pixel(0, 0);
  TASK_CHECK(bg.r == 0 && bg.g == 0 && bg.b == 255);
  TASK_CHECK(std::abs(target.z(8, 6) - 1.0f) < 1e-6f);

  p->draw(target.r, glm::mat4(1.0f), env);
  RGBA px = target.pixel(8, 6);
  TASK_CHECK(std::abs(int(px.r) - 127) <= 2);
  TASK_CHECK(std::abs(int(px.g) - 127) <= 2);
  TASK_CHECK(std::abs(int(px.b) - 127) <= 2);
  RGBA bgAfter = target.pixel(0, 0);
  TASK_CHECK(bgAfter.r == 0 && bgAfter.g == 0 && bgAfter.b == 255);

  // Caller's own shader/VAO/program path still works exactly after PRT draw.
  target.triangle(0.25f);
  RGBA red = target.pixel(8, 6);
  TASK_CHECK(red.r == 255 && red.g == 0 && red.b == 0);
  TASK_CHECK(std::abs(target.z(8, 6) - 0.25f) < 1e-6f);

  // A farther caller triangle must not overwrite the nearer PRT result when
  // drawn before the PRT draw; and PRT must not clear existing attachments.
  fixture::Target target2(17, 13);
  target2.triangle(0.25f);  // red near marker at center
  RGBA marked = target2.pixel(8, 6);
  TASK_CHECK(marked.r == 255 && marked.g == 0 && marked.b == 0);
  auto p2 = PrtTransferSoft::bake(target2.r, toPrt(apiMesh(0.5)), settings);
  p2->draw(target2.r, glm::mat4(1.0f), env);  // PRT depth 0.5 > 0.25 -> occluded
  RGBA kept = target2.pixel(8, 6);
  TASK_CHECK(kept.r == 255 && kept.g == 0 && kept.b == 0);
  TASK_CHECK(std::abs(target2.z(8, 6) - 0.25f) < 1e-6f);
  RGBA corner = target2.pixel(0, 0);
  TASK_CHECK(corner.r == 0 && corner.g == 0 && corner.b == 255);
  return 0;
}

static int case_integration_interleaved_resources() {
  fixture::Target target(17, 13);
  PrtBakeSettings settings;
  settings.resolution = 4;
  settings.farDistance = 10.0;
  auto p = PrtTransferSoft::bake(target.r, toPrt(apiMesh(0.5)), settings);
  // Edit corner v0 (screen bottom-left of the triangle). Center barycentric
  // weights are (0.25, 0.25, 0.5), so center color becomes 0.4375.
  auto q = p->editAlbedos({{0, glm::dvec3(0.25)}});
  TASK_CHECK(q->stats().update_rank == 1);

  std::array<glm::dvec3, 9> env{};
  env[0] = glm::dvec3(3.544907701811032);

  // Re-clear the caller attachments between same-geometry draws so the
  // strict LESS depth test does not make equal-depth resources skip.
  auto clearTarget = [&](fixture::Target &t) {
    ClearStates c;
    c.colorFlag = true;
    c.depthFlag = true;
    c.clearColor = {0, 0, 1, 1};
    c.clearDepth = 1.0f;
    auto fboRef = t.fbo;
    t.r.beginRenderPass(fboRef, c);
    t.r.setViewPort(0, 0, 17, 13);
  };
  auto centerByte = [&](fixture::Target &t,
                        const std::shared_ptr<const PrtTransferSoft> &res) {
    res->draw(t.r, glm::mat4(1.0f), env);
    return t.pixel(8, 6);
  };

  clearTarget(target);
  RGBA a = centerByte(target, p);
  TASK_CHECK(std::abs(int(a.r) - 127) <= 3);
  clearTarget(target);
  RGBA b = centerByte(target, q);
  TASK_CHECK(std::abs(int(b.r) - 111) <= 4);
  TASK_CHECK(b.g == b.r && b.b == b.r);  // grey edit stays grey
  clearTarget(target);
  RGBA a2 = centerByte(target, p);       // old resource again, no cross state
  TASK_CHECK(std::abs(int(a2.r) - 127) <= 3);

  // Binding restoration: caller fixture shader draws exact red afterwards.
  target.triangle(0.2f);
  RGBA red = target.pixel(8, 6);
  TASK_CHECK(red.r == 255 && red.g == 0 && red.b == 0);

  // Interleave across two renderers/resources to confirm no renderer held
  // PRT state leaks between contexts.
  fixture::Target other(17, 13);
  auto pOther = PrtTransferSoft::bake(other.r, toPrt(apiMesh(0.5)), settings);
  RGBA o = centerByte(other, pOther);
  TASK_CHECK(std::abs(int(o.r) - 127) <= 3);
  other.triangle(0.2f);
  RGBA oRed = other.pixel(8, 6);
  TASK_CHECK(oRed.r == 255 && oRed.g == 0 && oRed.b == 0);

  clearTarget(target);
  RGBA qAgain = centerByte(target, q);
  TASK_CHECK(std::abs(int(qAgain.r) - 111) <= 4);
  // Caller path still works after the last PRT draw on this renderer.
  target.triangle(0.2f);
  RGBA red2 = target.pixel(8, 6);
  TASK_CHECK(red2.r == 255 && red2.g == 0 && red2.b == 0);
  return 0;
}

static int case_integration_signed_sh_clamp() {
  fixture::Target target(17, 13);
  PrtBakeSettings settings;
  settings.resolution = 8;
  settings.farDistance = 10.0;
  // Single self-excluded triangle: all receivers see the full background
  // grid; band 6 (3z^2-1) carries a positive signed transfer.
  auto p = PrtTransferSoft::bake(target.r, toPrt(apiMesh(0.5)), settings);
  TASK_CHECK(p->coefficients(0)[6][0] > 1e-4);

  std::array<glm::dvec3, 9> negEnv{};
  negEnv[6] = glm::dvec3(-10.0);  // response strongly negative
  p->draw(target.r, glm::mat4(1.0f), negEnv);
  RGBA black = target.pixel(8, 6);
  TASK_CHECK(black.r == 0 && black.g == 0 && black.b == 0);

  std::array<glm::dvec3, 9> posEnv{};
  posEnv[6] = glm::dvec3(10.0);
  // Clear depth/color so the equal-depth redraw is not rejected by LESS.
  ClearStates clearPos;
  clearPos.colorFlag = true;
  clearPos.depthFlag = true;
  clearPos.clearColor = {0, 0, 1, 1};
  clearPos.clearDepth = 1.0f;
  auto fboRef = target.fbo;
  target.r.beginRenderPass(fboRef, clearPos);
  target.r.setViewPort(0, 0, 17, 13);
  p->draw(target.r, glm::mat4(1.0f), posEnv);
  RGBA bright = target.pixel(8, 6);
  TASK_CHECK(bright.r > 150 && bright.g > 150 && bright.b > 150);

  // Non-finite worldToClip is rejected before touching renderer state.
  bool threwNan = false;
  try {
    glm::mat4 bad(1.0f);
    bad[0][0] = std::numeric_limits<float>::quiet_NaN();
    std::array<glm::dvec3, 9> e{};
    p->draw(target.r, bad, e);
  } catch (const std::invalid_argument &) {
    threwNan = true;
  }
  TASK_CHECK(threwNan);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"transport", "ray_reference_corner", case_transport_ray_reference},
    {"transport", "occlusion_backface_clip", case_transport_occlusion_backface_clip},
    {"transport", "validation", case_transport_validation},
    {"edits", "dense_single_stats", case_edit_dense_single_and_stats},
    {"edits", "batch_validation_atomicity", case_edit_batch_validation_atomicity},
    {"edits", "chain_lowrank", case_edit_chain_lowrank},
    {"integration", "draw_bytes_restore", case_integration_draw_bytes_and_restore},
    {"integration", "interleaved_resources", case_integration_interleaved_resources},
    {"integration", "signed_sh_clamp", case_integration_signed_sh_clamp},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
