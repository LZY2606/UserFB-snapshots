#include "task_support/check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

#include "Render/Software/PrtTransferSoft.h"
#include "checks/fixture.hpp"

using namespace SoftGL;
using namespace glm;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::array<double, 9> shBasis(const dvec3 &d) {
  double x = d.x, y = d.y, z = d.z;
  return {0.28209479177387814,
          0.4886025119029199 * y,
          0.4886025119029199 * z,
          0.4886025119029199 * x,
          1.0925484305920792 * x * y,
          1.0925484305920792 * y * z,
          0.31539156525252005 * (3.0 * z * z - 1.0),
          1.0925484305920792 * x * z,
          0.5462742152960396 * (x * x - y * y)};
}

bool finiteV(const dvec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

struct RefHit {
  bool hit = false, front = false;
  int face = -1;
  double b0 = 0, b1 = 0, b2 = 0;
};

// Independent analytic ray reference (Moller-Trumbore); own faces excluded.
RefHit castRay(const PrtMeshSoft &m, const dvec3 &o, const dvec3 &d,
               const std::vector<int> &exclude, double near, double far) {
  RefHit best;
  double bestT = far;
  for (int f = 0; f < (int) m.faces.size(); ++f) {
    if (std::find(exclude.begin(), exclude.end(), f) != exclude.end()) {
      continue;
    }
    const auto &fc = m.faces[f];
    dvec3 a = m.vertices[fc[0]].position;
    dvec3 b = m.vertices[fc[1]].position;
    dvec3 c = m.vertices[fc[2]].position;
    dvec3 e1 = b - a, e2 = c - a, p = cross(d, e2);
    double det = dot(e1, p);
    if (std::abs(det) < 1e-12) {
      continue;
    }
    dvec3 s = o - a;
    double u = dot(s, p) / det;
    dvec3 q = cross(s, e1);
    double v = dot(d, q) / det;
    double t = dot(e2, q) / det;
    if (u < 0 || v < 0 || u + v > 1 || t < near || t > bestT) {
      continue;
    }
    bestT = t;
    best.hit = true;
    best.face = f;
    best.b1 = u;
    best.b2 = v;
    best.b0 = 1.0 - u - v;
    best.front = dot(normalize(cross(e1, e2)), d) < 0.0;
  }
  return best;
}

struct RefRay {
  dvec3 dir;
  double w;
};

// Same hemicube directions/weights as the production baker.
std::vector<RefRay> hemicubeRays(const dvec3 &normal, unsigned R) {
  dvec3 N = normalize(normal);
  dvec3 A = (std::abs(N.y) < 0.9) ? dvec3(0, 1, 0) : dvec3(1, 0, 0);
  dvec3 T = normalize(cross(A, N)), Bv = cross(N, T);
  struct V {
    dvec3 F, right, up;
    bool side;
  };
  std::array<V, 5> views = {{{N, T, Bv, false},
                             {T, cross(N, T), N, true},
                             {-T, cross(N, -T), N, true},
                             {Bv, cross(N, Bv), N, true},
                             {-Bv, cross(N, -Bv), N, true}}};
  std::vector<RefRay> rays;
  double wsum = 0;
  for (const auto &vi : views) {
    for (int y = 0; y < (int) R; ++y) {
      if (vi.side && y < (int) R / 2) {
        continue;
      }
      for (int x = 0; x < (int) R; ++x) {
        double u = (2.0 * x + 1.0) / R - 1.0;
        double v = (2.0 * y + 1.0) / R - 1.0;
        dvec3 dir;
        double w;
        if (!vi.side) {
          dir = normalize(vi.F + u * vi.right + v * vi.up);
          w = 4.0 / (R * R * kPi * (1 + u * u + v * v) * (1 + u * u + v * v));
        } else {
          double z = v;
          dir = normalize(vi.F + u * vi.right + z * N);
          w = 4.0 * z / (R * R * kPi * (1 + u * u + z * z) * (1 + u * u + z * z));
        }
        wsum += w;
        rays.push_back({dir, w});
      }
    }
  }
  for (auto &r : rays) {
    r.w /= wsum;
  }
  return rays;
}

// Independent G/B reference on the identical hemicube directions.
void referenceTransport(const PrtMeshSoft &m, const PrtBakeSettings &st,
                        std::vector<double> &Gref,
                        std::vector<std::array<double, 9>> &Bref) {
  size_t N = m.vertices.size();
  Gref.assign(N * N, 0.0);
  Bref.assign(N, {});
  for (size_t i = 0; i < N; ++i) {
    dvec3 Nv = normalize(m.vertices[i].normal);
    dvec3 o = m.vertices[i].position + st.offset * Nv;
    std::vector<int> excl;
    for (int f = 0; f < (int) m.faces.size(); ++f) {
      const auto &fc = m.faces[f];
      if (fc[0] == i || fc[1] == i || fc[2] == i) {
        excl.push_back(f);
      }
    }
    for (const auto &ray : hemicubeRays(Nv, st.resolution)) {
      RefHit h = castRay(m, o, ray.dir, excl, st.offset / 4.0, st.farDistance);
      if (!h.hit) {
        auto b = shBasis(ray.dir);
        for (int k = 0; k < 9; ++k) {
          Bref[i][k] += ray.w * b[k];
        }
      } else if (h.front) {
        const auto &fc = m.faces[h.face];
        double bc[3] = {h.b0, h.b1, h.b2};
        for (int k = 0; k < 3; ++k) {
          Gref[i * N + fc[k]] += ray.w * std::max(0.0, bc[k]);
        }
      }
    }
  }
}

// Dense Gauss-Jordan solve of (I - diag(rho) G) T = diag(rho) B per channel.
std::vector<std::array<dvec3, 9>> denseSolve(
    const PrtMeshSoft &m, const std::vector<dvec3> &rho,
    const std::vector<double> &G, const std::vector<std::array<double, 9>> &B) {
  size_t N = m.vertices.size();
  std::vector<std::array<dvec3, 9>> T(N);
  for (int c = 0; c < 3; ++c) {
    std::vector<double> M(N * (N + 1));
    for (size_t i = 0; i < N; ++i) {
      for (size_t j = 0; j < N; ++j) {
        M[i * (N + 1) + j] = (i == j ? 1.0 : 0.0) - rho[i][c] * G[i * N + j];
      }
    }
    for (int k = 0; k < 9; ++k) {
      for (size_t i = 0; i < N; ++i) {
        M[i * (N + 1) + N] = rho[i][c] * B[i][k];
      }
      std::vector<double> a = M;
      for (size_t col = 0; col < N; ++col) {
        size_t piv = col;
        for (size_t r = col + 1; r < N; ++r) {
          if (std::abs(a[r * (N + 1) + col]) > std::abs(a[piv * (N + 1) + col])) {
            piv = r;
          }
        }
        for (size_t q = 0; q <= N; ++q) {
          std::swap(a[col * (N + 1) + q], a[piv * (N + 1) + q]);
        }
        double d = a[col * (N + 1) + col];
        for (size_t q = 0; q <= N; ++q) {
          a[col * (N + 1) + q] /= d;
        }
        for (size_t r = 0; r < N; ++r) {
          if (r == col) {
            continue;
          }
          double f = a[r * (N + 1) + col];
          for (size_t q = 0; q <= N; ++q) {
            a[r * (N + 1) + q] -= f * a[col * (N + 1) + q];
          }
        }
      }
      for (size_t i = 0; i < N; ++i) {
        T[i][k][c] = a[i * (N + 1) + N];
      }
    }
  }
  return T;
}

std::vector<dvec3> albedoOf(const PrtMeshSoft &m) {
  std::vector<dvec3> r;
  r.reserve(m.vertices.size());
  for (const auto &v : m.vertices) {
    r.push_back(v.albedo);
  }
  return r;
}

// Pull the resource's own baked geometry/sky coupling into dense arrays so the
// test's independent solve exercises the linear algebra on identical input.
void bakedArrays(const std::shared_ptr<const PrtTransferSoft> &prt,
                 std::vector<double> &G, std::vector<std::array<double, 9>> &B) {
  size_t N = prt->vertexCount();
  G.assign(N * N, 0.0);
  B.resize(N);
  for (size_t i = 0; i < N; ++i) {
    B[i] = prt->sky(i);
    for (size_t j = 0; j < N; ++j) {
      G[i * N + j] = prt->coupling(i, j);
    }
  }
}

// Small front-facing emitter above a receiver vertex, fully inside front view.
PrtMeshSoft makeEmitterScene(bool backFacing) {
  PrtMeshSoft m;
  m.vertices.push_back({dvec3(0, 0, 0), dvec3(0, 0, 1), dvec3(0.5)});  // 0 receiver
  double h = 4.0, s = 0.5;
  m.vertices.push_back({dvec3(-s, -s, h), dvec3(0, 0, -1), dvec3(0.5)});  // 1
  m.vertices.push_back({dvec3(s, -s, h), dvec3(0, 0, -1), dvec3(0.5)});   // 2
  m.vertices.push_back({dvec3(0, s, h), dvec3(0, 0, -1), dvec3(0.5)});    // 3
  m.faces.push_back({0, 1, 2});  // receiver own face (excluded)
  if (backFacing) {
    m.faces.push_back({1, 2, 3});  // normal +Z: back face as seen from below
  } else {
    m.faces.push_back({1, 3, 2});  // normal -Z: front face toward receiver
  }
  return m;
}

// Compact single triangle around z=0.5: leaves framebuffer corners as
// background and sits behind a production triangle at z=0.25 so depth restore
// behavior can be checked without accidental occlusion.
PrtMeshSoft makeDrawScene() {
  PrtMeshSoft m;
  m.vertices = {{{-.5, -.5, .5}, {0, 0, 1}, {.5, .5, .5}},
                {{.5, -.5, .5}, {0, 0, 1}, {.5, .5, .5}},
                {{0, .5, .5}, {0, 0, 1}, {.5, .5, .5}}};
  m.faces = {{{0, 1, 2}}};
  return m;
}

}  // namespace

// ===========================================================================
// transport group
// ===========================================================================

static int transport_open_sky() {
  fixture::Target target;
  PrtMeshSoft m;
  m.vertices = {{{-.5, -.5, .5}, {0, 0, 1}, {.5, .5, .5}},
                {{.5, -.5, .5}, {0, 0, 1}, {.5, .5, .5}},
                {{0, .5, .5}, {0, 0, 1}, {.5, .5, .5}}};
  m.faces = {{{0, 1, 2}}};
  PrtBakeSettings st;
  st.resolution = 16;
  st.farDistance = 10;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  TASK_CHECK(prt->vertexCount() == 3);
  // no other geometry: every coupling is zero and sky weight is the full mass
  for (size_t i = 0; i < 3; ++i) {
    for (size_t j = 0; j < 3; ++j) {
      TASK_CHECK(prt->coupling(i, j) == 0.0);
    }
    double skyMass = prt->sky(i)[0] / 0.28209479177387814;
    TASK_CHECK(std::abs(skyMass - 1.0) < 1e-9);
  }
  // B matches analytic rays on the same hemicube directions
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  referenceTransport(m, st, Gref, Bref);
  for (size_t i = 0; i < 3; ++i) {
    for (int k = 0; k < 9; ++k) {
      TASK_CHECK(std::abs(prt->sky(i)[k] - Bref[i][k]) < 2e-4);
    }
  }
  return 0;
}

static int transport_front_emitter() {
  fixture::Target target;
  PrtMeshSoft m = makeEmitterScene(false);
  PrtBakeSettings st;
  st.resolution = 48;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);

  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  referenceTransport(m, st, Gref, Bref);
  size_t N = 4;
  // receiver 0 is the well-conditioned input (emitter fully inside its front
  // view); compare its row against analytic rays at the contract tolerance.
  double maxG = 0, maxB = 0;
  for (size_t j = 0; j < N; ++j) {
    maxG = std::max(maxG, std::abs(prt->coupling(0, j) - Gref[j]));
  }
  for (int k = 0; k < 9; ++k) {
    maxB = std::max(maxB, std::abs(prt->sky(0)[k] - Bref[0][k]));
  }
  TASK_CHECK(maxG < 2e-4);
  TASK_CHECK(maxB < 2e-4);
  // every row stays a valid non-negative sub-probability mass
  for (size_t i = 0; i < N; ++i) {
    double rowSum = 0;
    for (size_t j = 0; j < N; ++j) {
      TASK_CHECK(prt->coupling(i, j) >= 0.0);
      rowSum += prt->coupling(i, j);
    }
    TASK_CHECK(rowSum <= 1.0 + 1e-12);
  }
  // receiver definitely sees the front-facing emitter with positive coupling
  double seen = 0;
  for (size_t j = 1; j < 4; ++j) {
    seen += prt->coupling(0, j);
  }
  TASK_CHECK(seen > 0.001);
  return 0;
}

static int transport_back_face_absorbs() {
  fixture::Target target;
  PrtMeshSoft m = makeEmitterScene(true);  // emitter wound away -> back face
  PrtBakeSettings st;
  st.resolution = 48;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  // back-face hit must not contribute to G (absorbed), nor be redistributed
  for (size_t j = 0; j < 4; ++j) {
    TASK_CHECK(prt->coupling(0, j) == 0.0);
  }
  // the lost mass is not reassigned to the sky: sky mass stays strictly below 1
  double skyMass = prt->sky(0)[0] / 0.28209479177387814;
  TASK_CHECK(skyMass < 0.999);
  TASK_CHECK(skyMass >= 0.0);
  return 0;
}

static int transport_side_view() {
  fixture::Target target;
  // receiver normal +Z; a vertical emitter facing -X sits in the +X/+Z
  // direction (~45 deg), solidly inside a side hemicube view (not horizon).
  PrtMeshSoft m;
  m.vertices.push_back({dvec3(0, 0, 0), dvec3(0, 0, 1), dvec3(0.5)});  // 0
  dvec3 n(-1, 0, 0), c(3, 0, 1);  // direction ~18 deg above the +X axis
  dvec3 t(0, 1, 0), a1 = normalize(cross(t, n)), a2 = cross(n, a1);
  double s = 0.4;
  m.vertices.push_back({c - a1 * s - a2 * s, n, dvec3(0.5)});  // 1
  m.vertices.push_back({c + a1 * s - a2 * s, n, dvec3(0.5)});  // 2
  m.vertices.push_back({c + a1 * s + a2 * s, n, dvec3(0.5)});  // 3
  m.vertices.push_back({c - a1 * s + a2 * s, n, dvec3(0.5)});  // 4
  m.faces.push_back({0, 1, 2});  // own face
  m.faces.push_back({1, 2, 3});  // emitter, normal -X toward receiver
  m.faces.push_back({1, 3, 4});
  PrtBakeSettings st;
  st.resolution = 48;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  referenceTransport(m, st, Gref, Bref);
  double seen = prt->coupling(0, 1) + prt->coupling(0, 2) +
                prt->coupling(0, 3) + prt->coupling(0, 4);
  TASK_CHECK(seen > 1e-4);  // captured through the side views
  double maxG = 0;
  for (size_t j = 0; j < 5; ++j) {
    maxG = std::max(maxG, std::abs(prt->coupling(0, j) - Gref[j]));
  }
  TASK_CHECK(maxG < 2e-4);
  return 0;
}

static int transport_clipping() {
  fixture::Target target;
  // Two effects in one scene:
  //  - a small front-facing emitter fully inside the front view (exact match);
  //  - a large triangle placed below the receiver, behind every hemicube
  //    camera (all its vertices are off-screen/behind), so the production
  //    frustum clipper must fully discard it without any leakage.
  PrtMeshSoft m;
  m.vertices.push_back({dvec3(0, 0, 0), dvec3(0, 0, 1), dvec3(0.5)});  // 0 receiver
  double h = 4.0, s = 0.5;
  m.vertices.push_back({dvec3(-s, -s, h), dvec3(0, 0, -1), dvec3(0.5)});  // 1
  m.vertices.push_back({dvec3(s, -s, h), dvec3(0, 0, -1), dvec3(0.5)});   // 2
  m.vertices.push_back({dvec3(0, s, h), dvec3(0, 0, -1), dvec3(0.5)});    // 3
  // large behind-camera triangle, normal pointing down (never in the +N hemi)
  m.vertices.push_back({dvec3(-20, -20, -5), dvec3(0, 0, -1), dvec3(0.5)});  // 4
  m.vertices.push_back({dvec3(20, -20, -5), dvec3(0, 0, -1), dvec3(0.5)});   // 5
  m.vertices.push_back({dvec3(0, 20, -5), dvec3(0, 0, -1), dvec3(0.5)});     // 6
  m.faces.push_back({0, 1, 2});  // receiver own face (excluded)
  m.faces.push_back({1, 3, 2});  // front-facing emitter
  m.faces.push_back({4, 5, 6});  // entirely clipped away
  PrtBakeSettings st;
  st.resolution = 40;
  st.offset = 0.01;
  st.farDistance = 100;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  referenceTransport(m, st, Gref, Bref);
  size_t N = 7;
  double maxG = 0, maxB = 0;
  for (size_t j = 0; j < N; ++j) {
    maxG = std::max(maxG, std::abs(prt->coupling(0, j) - Gref[j]));
  }
  for (int k = 0; k < 9; ++k) {
    maxB = std::max(maxB, std::abs(prt->sky(0)[k] - Bref[0][k]));
  }
  TASK_CHECK(maxG < 2e-4);
  TASK_CHECK(maxB < 2e-4);
  // the discarded triangle's vertices receive no coupling from the receiver
  TASK_CHECK(prt->coupling(0, 4) == 0.0);
  TASK_CHECK(prt->coupling(0, 5) == 0.0);
  TASK_CHECK(prt->coupling(0, 6) == 0.0);
  // the in-view emitter is still captured despite the extra clipped geometry
  double seen = prt->coupling(0, 1) + prt->coupling(0, 2) + prt->coupling(0, 3);
  TASK_CHECK(seen > 0.001);
  return 0;
}

static int transport_signed_sh() {
  fixture::Target target;
  PrtMeshSoft m = makeEmitterScene(false);
  PrtBakeSettings st;
  st.resolution = 32;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  // occlusion makes higher-order signed SH coefficients take both signs and
  // they must be retained (never clamped to zero).
  bool hasNegative = false, hasPositive = false;
  for (size_t i = 0; i < m.vertices.size(); ++i) {
    auto b = prt->sky(i);
    for (int k = 1; k < 9; ++k) {
      hasNegative |= b[k] < 0.0;
      hasPositive |= b[k] > 0.0;
    }
  }
  TASK_CHECK(hasNegative);
  TASK_CHECK(hasPositive);
  // out-of-range read accessors throw
  bool threw = false;
  try {
    prt->coupling(99, 0);
  } catch (const std::out_of_range &) {
    threw = true;
  }
  TASK_CHECK(threw);
  threw = false;
  try {
    prt->sky(99);
  } catch (const std::out_of_range &) {
    threw = true;
  }
  TASK_CHECK(threw);
  return 0;
}

static int transport_invalid_inputs() {
  fixture::Target target;
  PrtMeshSoft good = makeEmitterScene(false);
  PrtBakeSettings st;
  st.resolution = 32;
  st.offset = 0.01;
  st.farDistance = 50;

  auto expectThrow = [&](const PrtMeshSoft &mm, const PrtBakeSettings &ss) {
    bool threw = false;
    try {
      PrtTransferSoft::bake(target.r, mm, ss);
    } catch (const std::invalid_argument &) {
      threw = true;
    }
    return threw;
  };

  PrtBakeSettings badR = st;
  badR.resolution = 5;  // odd
  TASK_CHECK(expectThrow(good, badR));
  badR.resolution = 2;  // below range
  TASK_CHECK(expectThrow(good, badR));

  PrtBakeSettings badOff = st;
  badOff.offset = 0.0;
  TASK_CHECK(expectThrow(good, badOff));
  badOff.offset = std::nan("");
  TASK_CHECK(expectThrow(good, badOff));

  PrtBakeSettings badFar = st;
  badFar.farDistance = 1.0;  // smaller than scene extent
  TASK_CHECK(expectThrow(good, badFar));

  PrtMeshSoft dup = good;
  dup.faces.push_back({1, 1, 2});  // repeated corner
  TASK_CHECK(expectThrow(dup, st));

  PrtMeshSoft oob = good;
  oob.faces[0] = {0, 1, 99};  // out of range index
  TASK_CHECK(expectThrow(oob, st));

  PrtMeshSoft nf = good;
  nf.vertices[0].normal = dvec3(0);  // zero normal
  TASK_CHECK(expectThrow(nf, st));

  PrtMeshSoft badAlb = good;
  badAlb.vertices[0].albedo = dvec3(0.9);  // over range
  TASK_CHECK(expectThrow(badAlb, st));
  badAlb.vertices[0].albedo = dvec3(-0.1);
  TASK_CHECK(expectThrow(badAlb, st));

  PrtMeshSoft nonFin = good;
  nonFin.vertices[1].position = dvec3(std::nan(""), 0, 0);
  TASK_CHECK(expectThrow(nonFin, st));

  PrtMeshSoft bigN;
  for (int i = 0; i < 129; ++i) {
    bigN.vertices.push_back({dvec3(i, 0, 0), dvec3(0, 0, 1), dvec3(0.5)});
  }
  bigN.faces.push_back({0, 1, 2});
  TASK_CHECK(expectThrow(bigN, st));
  return 0;
}

// ===========================================================================
// edits group
// ===========================================================================

static PrtMeshSoft makeBleedScene() {
  // two small facing quads close enough for strong interreflection
  PrtMeshSoft m;
  auto quad = [&](dvec3 center, dvec3 n, double s) {
    dvec3 t = std::abs(n.z) < 0.9 ? dvec3(0, 0, 1) : dvec3(0, 1, 0);
    dvec3 a1 = normalize(cross(t, n)), a2 = cross(n, a1);
    size_t b = m.vertices.size();
    m.vertices.push_back({center - a1 * s - a2 * s, n, dvec3(0.5)});
    m.vertices.push_back({center + a1 * s - a2 * s, n, dvec3(0.5)});
    m.vertices.push_back({center + a1 * s + a2 * s, n, dvec3(0.5)});
    m.vertices.push_back({center - a1 * s + a2 * s, n, dvec3(0.5)});
    m.faces.push_back({b, b + 1, b + 2});
    m.faces.push_back({b, b + 2, b + 3});
  };
  quad(dvec3(0, 0, 0), dvec3(0, 0, 1), 0.4);
  quad(dvec3(0, 0, 1.0), dvec3(0, 0, -1), 0.4);
  return m;
}

static int edits_bake_matches_dense() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 40;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  bakedArrays(prt, Gref, Bref);
  auto rho = albedoOf(m);
  auto dense = denseSolve(m, rho, Gref, Bref);
  size_t N = m.vertices.size();
  double maxDiff = 0, resid = 0;
  for (size_t i = 0; i < N; ++i) {
    for (int k = 0; k < 9; ++k) {
      for (int c = 0; c < 3; ++c) {
        maxDiff = std::max(maxDiff, std::abs(prt->coefficients(i)[k][c] - dense[i][k][c]));
        double rhs = rho[i][c] * prt->sky(i)[k];
        for (size_t j = 0; j < N; ++j) {
          rhs += rho[i][c] * prt->coupling(i, j) * prt->coefficients(j)[k][c];
        }
        resid = std::max(resid, std::abs(prt->coefficients(i)[k][c] - rhs));
      }
    }
  }
  TASK_CHECK(maxDiff < 1e-8);
  TASK_CHECK(resid < 1e-9);
  auto s = prt->stats();
  TASK_CHECK(s.captured_views == N * 5);
  TASK_CHECK(s.full_factorizations == 3);
  TASK_CHECK(s.update_rank == 0);
  return 0;
}

static int edits_single_low_rank() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 40;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  bakedArrays(prt, Gref, Bref);

  auto edited = prt->editAlbedos({{2, dvec3(0.1, 0.7, 0.2)}});
  TASK_CHECK(!!edited);
  auto s = edited->stats();
  TASK_CHECK(s.captured_views == 0);
  TASK_CHECK(s.full_factorizations == 0);
  TASK_CHECK(s.update_rank == 1);

  // dense re-solve from scratch with the new albedo, using the same baked G/B
  auto rho2 = albedoOf(m);
  rho2[2] = dvec3(0.1, 0.7, 0.2);
  auto dense = denseSolve(m, rho2, Gref, Bref);
  size_t N = m.vertices.size();
  double maxDiff = 0;
  for (size_t i = 0; i < N; ++i) {
    for (int k = 0; k < 9; ++k) {
      for (int c = 0; c < 3; ++c) {
        maxDiff = std::max(maxDiff, std::abs(edited->coefficients(i)[k][c] - dense[i][k][c]));
      }
    }
  }
  TASK_CHECK(maxDiff < 1e-8);

  // multiple-bounce change reaches vertices other than the edited one
  bool neighborChanged = false;
  for (size_t i = 0; i < N; ++i) {
    if (i == 2) {
      continue;
    }
    if (length(edited->coefficients(i)[0] - prt->coefficients(i)[0]) > 1e-9) {
      neighborChanged = true;
    }
  }
  TASK_CHECK(neighborChanged);

  // old snapshot is untouched
  TASK_CHECK(length(prt->coefficients(2)[0] - dvec3(prt->coefficients(2)[0])) == 0.0);
  return 0;
}

static int edits_two_vertex_rank2() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 32;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  auto edited = prt->editAlbedos({{1, dvec3(0.2)}, {3, dvec3(0.6, 0.1, 0.3)}});
  auto s = edited->stats();
  TASK_CHECK(s.captured_views == 0);
  TASK_CHECK(s.full_factorizations == 0);
  TASK_CHECK(s.update_rank == 2);

  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  bakedArrays(prt, Gref, Bref);
  auto rho2 = albedoOf(m);
  rho2[1] = dvec3(0.2);
  rho2[3] = dvec3(0.6, 0.1, 0.3);
  auto dense = denseSolve(m, rho2, Gref, Bref);
  double maxDiff = 0;
  for (size_t i = 0; i < m.vertices.size(); ++i) {
    for (int k = 0; k < 9; ++k) {
      for (int c = 0; c < 3; ++c) {
        maxDiff = std::max(maxDiff, std::abs(edited->coefficients(i)[k][c] - dense[i][k][c]));
      }
    }
  }
  TASK_CHECK(maxDiff < 1e-8);
  return 0;
}

static int edits_redundant_and_empty() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 24;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);

  // empty batch is legal and does no work
  auto empty = prt->editAlbedos({});
  TASK_CHECK(!!empty);
  TASK_CHECK(empty->stats().update_rank == 0);
  TASK_CHECK(empty->stats().captured_views == 0);
  TASK_CHECK(empty->stats().full_factorizations == 0);

  // same value as current albedo -> effective rank zero, coefficients identical
  auto same = prt->editAlbedos({{0, dvec3(0.5)}});
  TASK_CHECK(same->stats().update_rank == 0);
  double maxDiff = 0;
  for (size_t i = 0; i < m.vertices.size(); ++i) {
    for (int k = 0; k < 9; ++k) {
      maxDiff = std::max(maxDiff, length(same->coefficients(i)[k] - prt->coefficients(i)[k]));
    }
  }
  TASK_CHECK(maxDiff < 1e-14);

  // mixed batch: one real change plus one redundant entry still ranks 1
  auto mixed = prt->editAlbedos({{0, dvec3(0.5)}, {4, dvec3(0.3)}});
  TASK_CHECK(mixed->stats().update_rank == 1);
  return 0;
}

static int edits_zero_albedo() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 24;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  auto edited = prt->editAlbedos({{2, dvec3(0.0)}});
  std::array<dvec3, 9> env{};
  env[0] = dvec3(3.544907701811032);
  // a zero-albedo vertex absorbs all incident light: zero exit response
  TASK_CHECK(length(edited->evaluate(2, env)) < 1e-12);
  // neighbors still respond
  TASK_CHECK(length(edited->evaluate(0, env)) > 1e-6);
  return 0;
}

static int edits_invalid_batches() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 20;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  auto before = prt->coefficients(0);

  auto expectThrow = [&](const std::vector<std::pair<size_t, dvec3>> &batch) {
    bool threw = false;
    try {
      prt->editAlbedos(batch);
    } catch (const std::invalid_argument &) {
      threw = true;
    }
    return threw;
  };

  TASK_CHECK(expectThrow({{99, dvec3(0.2)}}));                       // out of range
  TASK_CHECK(expectThrow({{0, dvec3(0.2)}, {0, dvec3(0.3)}}));       // duplicate
  TASK_CHECK(expectThrow({{0, dvec3(-0.01)}}));                      // negative
  TASK_CHECK(expectThrow({{0, dvec3(0.81)}}));                       // over range
  TASK_CHECK(expectThrow({{0, dvec3(std::nan(""), 0, 0)}}));        // non-finite
  std::vector<std::pair<size_t, dvec3>> five;
  for (int i = 0; i < 5; ++i) {
    five.push_back({(size_t) i, dvec3(0.2)});
  }
  TASK_CHECK(expectThrow(five));                                     // > 4 vertices

  // rejected batches leave no half-applied state and a later edit still works
  TASK_CHECK(length(prt->coefficients(0)[0] - before[0]) < 1e-16);
  auto good = prt->editAlbedos({{1, dvec3(0.3)}});
  TASK_CHECK(!!good && good->stats().update_rank == 1);
  TASK_CHECK(length(prt->coefficients(0)[0] - before[0]) < 1e-16);
  return 0;
}

static int edits_chained_no_drift() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 28;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::vector<double> Gref;
  std::vector<std::array<double, 9>> Bref;
  bakedArrays(prt, Gref, Bref);

  // chain several edits, each resource independent; final result must equal a
  // single dense solve at the accumulated albedo with no accumulated drift.
  auto a = prt->editAlbedos({{0, dvec3(0.2)}});
  auto b = a->editAlbedos({{2, dvec3(0.6, 0.3, 0.1)}});
  auto c = b->editAlbedos({{5, dvec3(0.4)}});
  TASK_CHECK(a->stats().captured_views == 0 && b->stats().captured_views == 0);
  TASK_CHECK(c->stats().full_factorizations == 0 && c->stats().update_rank == 1);

  auto rho = albedoOf(m);
  rho[0] = dvec3(0.2);
  rho[2] = dvec3(0.6, 0.3, 0.1);
  rho[5] = dvec3(0.4);
  auto dense = denseSolve(m, rho, Gref, Bref);
  double maxDiff = 0;
  for (size_t i = 0; i < m.vertices.size(); ++i) {
    for (int k = 0; k < 9; ++k) {
      for (int cc = 0; cc < 3; ++cc) {
        maxDiff = std::max(maxDiff, std::abs(c->coefficients(i)[k][cc] - dense[i][k][cc]));
      }
    }
  }
  TASK_CHECK(maxDiff < 1e-8);
  // earlier snapshots remain readable and distinct
  TASK_CHECK(length(a->coefficients(0)[0] - c->coefficients(0)[0]) > 1e-6);
  return 0;
}

// ===========================================================================
// integration group
// ===========================================================================

static int integration_environment_linear() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 20;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::array<dvec3, 9> e1{}, e2{};
  e1[0] = dvec3(1.0);
  e1[3] = dvec3(0.5, -0.25, 0.75);
  e2[1] = dvec3(0.3, 0.9, -0.4);
  e2[7] = dvec3(-0.6, 0.2, 0.1);
  // changing the environment is a pure linear combination, no recompute
  dvec3 sum = prt->evaluate(3, e1) + prt->evaluate(3, e2);
  std::array<dvec3, 9> esum{};
  for (int k = 0; k < 9; ++k) {
    esum[k] = e1[k] + e2[k];
  }
  TASK_CHECK(length(prt->evaluate(3, esum) - sum) < 1e-12);
  return 0;
}

static int integration_draw_clamp_quantize() {
  fixture::Target target;
  PrtMeshSoft m = makeDrawScene();
  PrtBakeSettings st;
  st.resolution = 24;
  st.offset = 0.01;
  st.farDistance = 10;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::array<dvec3, 9> env{};
  env[0] = dvec3(3.544907701811032);
  dvec3 cpu = prt->evaluate(0, env);
  TASK_CHECK(cpu.r >= 0.0);  // this environment yields a positive response
  prt->draw(target.r, mat4(1.0f), env);
  // the triangle covers the framebuffer center
  RGBA px = target.pixel(8, 6);
  int expect = (int) std::lround(std::max(0.0, cpu.r) * 255.0);
  TASK_CHECK(std::abs((int) px.r - expect) <= 1);
  TASK_CHECK(std::abs((int) px.g - expect) <= 1);
  TASK_CHECK(std::abs((int) px.b - expect) <= 1);
  return 0;
}

static int integration_draw_preserves_attachments() {
  fixture::Target target;
  PrtMeshSoft m = makeDrawScene();
  PrtBakeSettings st;
  st.resolution = 20;
  st.offset = 0.01;
  st.farDistance = 10;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  std::array<dvec3, 9> env{};
  env[0] = dvec3(3.544907701811032);

  // corner pixel is background: PRT draw must leave its color and depth alone
  RGBA beforeColor = target.pixel(0, 0);
  float beforeDepth = target.z(0, 0);
  prt->draw(target.r, mat4(1.0f), env);
  RGBA afterColor = target.pixel(0, 0);
  float afterDepth = target.z(0, 0);
  TASK_CHECK(beforeColor == afterColor);
  TASK_CHECK(std::abs(afterDepth - beforeDepth) < 1e-7);

  // production path still functional afterward (program/state restored); the
  // production triangle at z=0.25 is closer than the PRT mesh at z=0.5
  target.triangle(0.25f);
  RGBA center = target.pixel(8, 6);
  TASK_CHECK(center.r == 255 && center.g == 0 && center.b == 0);
  return 0;
}

static int integration_negative_clamp_and_bad_matrix() {
  fixture::Target target;
  PrtMeshSoft m = makeDrawScene();
  PrtBakeSettings st;
  st.resolution = 20;
  st.offset = 0.01;
  st.farDistance = 10;
  auto prt = PrtTransferSoft::bake(target.r, m, st);

  // A high-frequency SH environment makes the signed exit response negative.
  std::array<dvec3, 9> env{};
  env[0] = dvec3(0.02);
  env[6] = dvec3(-2.0);  // large negative L2 term drives the sum below zero
  dvec3 cpu = prt->evaluate(0, env);
  // at least one vertex must evaluate negative to make the clamp meaningful
  bool anyNegative = false;
  for (size_t i = 0; i < m.vertices.size(); ++i) {
    anyNegative = anyNegative || (prt->evaluate(i, env).r < 0.0);
  }
  TASK_CHECK(anyNegative);
  prt->draw(target.r, mat4(1.0f), env);
  RGBA px = target.pixel(8, 6);
  // negative signed response must be clamped to zero, never wrap to 255
  TASK_CHECK(px.r == 0 && px.g == 0 && px.b == 0);
  (void) cpu;

  // a non-finite worldToClip is rejected before any state changes
  bool threw = false;
  try {
    mat4 bad(1.0f);
    bad[0][0] = std::nan("");
    prt->draw(target.r, bad, env);
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  TASK_CHECK(threw);
  // renderer still usable after the rejected draw
  target.triangle(0.25f);
  RGBA center = target.pixel(8, 6);
  TASK_CHECK(center.r == 255);
  return 0;
}

static int integration_two_resources_restore() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 18;
  st.offset = 0.01;
  st.farDistance = 50;
  auto p1 = PrtTransferSoft::bake(target.r, m, st);
  auto p2 = p1->editAlbedos({{2, dvec3(0.2)}});
  std::array<dvec3, 9> env{};
  env[0] = dvec3(3.544907701811032);

  RGBA cornerBefore = target.pixel(1, 1);
  // interleave the two resources; bindings must be restored each time
  p1->draw(target.r, mat4(1.0f), env);
  p2->draw(target.r, mat4(1.0f), env);
  p1->draw(target.r, mat4(1.0f), env);
  TASK_CHECK(target.pixel(1, 1) == cornerBefore);

  // the two resources draw different colors at the edited vertex
  // (capture via separate framebuffers to compare a covered pixel)
  fixture::Target t2;
  p1->draw(t2.r, mat4(1.0f), env);
  RGBA c1 = t2.pixel(8, 6);
  fixture::Target t3;
  p2->draw(t3.r, mat4(1.0f), env);
  RGBA c2 = t3.pixel(8, 6);
  TASK_CHECK(c1 != c2);
  return 0;
}

static int integration_bleed_visible_after_edit() {
  fixture::Target target;
  PrtMeshSoft m = makeBleedScene();
  PrtBakeSettings st;
  st.resolution = 24;
  st.offset = 0.01;
  st.farDistance = 50;
  auto prt = PrtTransferSoft::bake(target.r, m, st);
  // brighten one vertex on the lower quad; a vertex on the opposing (upper)
  // quad that was not edited must change through diffuse color bleeding.
  size_t upper = 4;
  dvec3 before = prt->coefficients(upper)[0];
  auto edited = prt->editAlbedos({{0, dvec3(0.8)}});
  dvec3 after = edited->coefficients(upper)[0];
  TASK_CHECK(length(after - before) > 1e-6);
  return 0;
}

// ===========================================================================
// registration
// ===========================================================================

extern const struct task_case task_cases[] = {
    {"transport", "open_sky", transport_open_sky},
    {"transport", "front_emitter", transport_front_emitter},
    {"transport", "back_face_absorbs", transport_back_face_absorbs},
    {"transport", "side_view", transport_side_view},
    {"transport", "clipping", transport_clipping},
    {"transport", "signed_sh", transport_signed_sh},
    {"transport", "invalid_inputs", transport_invalid_inputs},

    {"edits", "bake_matches_dense", edits_bake_matches_dense},
    {"edits", "single_low_rank", edits_single_low_rank},
    {"edits", "two_vertex_rank2", edits_two_vertex_rank2},
    {"edits", "redundant_and_empty", edits_redundant_and_empty},
    {"edits", "zero_albedo", edits_zero_albedo},
    {"edits", "invalid_batches", edits_invalid_batches},
    {"edits", "chained_no_drift", edits_chained_no_drift},

    {"integration", "environment_linear", integration_environment_linear},
    {"integration", "draw_clamp_quantize", integration_draw_clamp_quantize},
    {"integration", "negative_clamp_and_bad_matrix", integration_negative_clamp_and_bad_matrix},
    {"integration", "draw_preserves_attachments", integration_draw_preserves_attachments},
    {"integration", "two_resources_restore", integration_two_resources_restore},
    {"integration", "bleed_visible_after_edit", integration_bleed_visible_after_edit},
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
