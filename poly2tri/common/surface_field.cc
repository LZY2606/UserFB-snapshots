/*
 * Poly2Tri Copyright (c) 2009-2018, Poly2Tri Contributors
 * https://github.com/jhasse/poly2tri
 *
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 * * Neither the name of Poly2Tri nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without specific
 *   prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "surface_field.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_map>
#include <vector>

namespace p2t {

namespace {

// Full cubic barycentric basis: monomials b0^i b1^j b2^k with i+j+k == 3.
const int kCubicExp[10][3] = {
  {3, 0, 0}, {0, 3, 0}, {0, 0, 3},
  {2, 1, 0}, {2, 0, 1}, {1, 2, 0},
  {0, 2, 1}, {1, 0, 2}, {0, 1, 2},
  {1, 1, 1}
};

double MonomialValue(const int e[3], const double b[3])
{
  double r = 1.0;
  for (int v = 0; v < 3; ++v) {
    for (int k = 0; k < e[v]; ++k) {
      r *= b[v];
    }
  }
  return r;
}

// World-space gradient of a barycentric monomial at barycentric point b.
// g[v] is the (constant) world gradient of barycentric coordinate b[v].
void MonomialGradient(const int e[3], const double b[3], const Point g[3],
                      double& gx, double& gy)
{
  gx = 0.0;
  gy = 0.0;
  for (int v = 0; v < 3; ++v) {
    if (e[v] == 0) {
      continue;
    }
    double factor = static_cast<double>(e[v]);
    for (int i = 0; i < 3; ++i) {
      const int power = e[i] - (i == v ? 1 : 0);
      for (int k = 0; k < power; ++k) {
        factor *= b[i];
      }
    }
    gx += factor * g[v].x;
    gy += factor * g[v].y;
  }
}

// Barycentric coordinate system of one triangle, with constant world
// gradients of the three coordinates.
struct BarySystem {
  Point p[3];
  double inv_two_area;
  Point grad[3];

  void Init(const Point& a, const Point& b, const Point& c)
  {
    p[0] = a;
    p[1] = b;
    p[2] = c;
    const double two_area =
        (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    inv_two_area = 1.0 / two_area;
    grad[0].x = b.y - c.y;
    grad[0].y = c.x - b.x;
    grad[1].x = c.y - a.y;
    grad[1].y = a.x - c.x;
    grad[2].x = a.y - b.y;
    grad[2].y = b.x - a.x;
    for (int v = 0; v < 3; ++v) {
      grad[v].x *= inv_two_area;
      grad[v].y *= inv_two_area;
    }
  }

  void Coordinates(double x, double y, double b[3]) const
  {
    // Signed areas of the three sub-triangles, divided by the parent area.
    const double cbx = p[2].x - p[1].x;
    const double cby = p[2].y - p[1].y;
    const double acx = p[0].x - p[2].x;
    const double acy = p[0].y - p[2].y;
    const double bax = p[1].x - p[0].x;
    const double bay = p[1].y - p[0].y;
    b[0] = (cbx * (y - p[1].y) - cby * (x - p[1].x)) * inv_two_area;
    b[1] = (acx * (y - p[2].y) - acy * (x - p[2].x)) * inv_two_area;
    b[2] = (bax * (y - p[0].y) - bay * (x - p[0].x)) * inv_two_area;
  }
};

// Gaussian elimination with partial pivoting on a row-major n x n system.
bool SolveDense(double* A, double* rhs, int n)
{
  for (int col = 0; col < n; ++col) {
    int pivot = col;
    double best = std::fabs(A[col * n + col]);
    for (int row = col + 1; row < n; ++row) {
      const double cand = std::fabs(A[row * n + col]);
      if (cand > best) {
        best = cand;
        pivot = row;
      }
    }
    if (best < 1e-30) {
      return false;
    }
    if (pivot != col) {
      for (int k = 0; k < n; ++k) {
        std::swap(A[col * n + k], A[pivot * n + k]);
      }
      std::swap(rhs[col], rhs[pivot]);
    }
    for (int row = 0; row < n; ++row) {
      if (row == col) {
        continue;
      }
      const double f = A[row * n + col] / A[col * n + col];
      if (f == 0.0) {
        continue;
      }
      for (int k = col; k < n; ++k) {
        A[row * n + k] -= f * A[col * n + k];
      }
      rhs[row] -= f * rhs[col];
    }
  }
  for (int i = 0; i < n; ++i) {
    rhs[i] /= A[i * n + i];
  }
  return true;
}

// Factorization of the ten Hermite conditions defining one sub-triangle
// cubic. The split-point (sub vertex q2) jet is kept symbolic: the actual
// coefficients are
//   base + s.value * dval + s.dx * ddx + s.dy * ddy.
struct SubFactor {
  double base[10];
  double dval[10];
  double ddx[10];
  double ddy[10];
};

// Build the constraint matrix of a sub-triangle cubic: vertex values,
// vertex world gradients and one normal derivative at the midpoint of the
// q0-q1 edge.
void ConstraintMatrix(const Point& q0, const Point& q1, const Point& q2,
                      const Point& nrm, double A[10 * 10])
{
  BarySystem bs;
  bs.Init(q0, q1, q2);
  for (int m = 0; m < 10; ++m) {
    for (int v = 0; v < 3; ++v) {
      double b[3] = {0.0, 0.0, 0.0};
      b[v] = 1.0;
      A[v * 10 + m] = MonomialValue(kCubicExp[m], b);
    }
    for (int v = 0; v < 3; ++v) {
      double b[3] = {0.0, 0.0, 0.0};
      b[v] = 1.0;
      double gx, gy;
      MonomialGradient(kCubicExp[m], b, bs.grad, gx, gy);
      A[(3 + 2 * v) * 10 + m] = gx;
      A[(4 + 2 * v) * 10 + m] = gy;
    }
    double bm[3] = {0.5, 0.5, 0.0};
    double gx, gy;
    MonomialGradient(kCubicExp[m], bm, bs.grad, gx, gy);
    A[9 * 10 + m] = gx * nrm.x + gy * nrm.y;
  }
}

// Gauss-Jordan solve of A * X = B, where A is n x n and B holds nrhs
// right-hand sides laid out row-major as n x nrhs. On success B holds X.
bool GaussJordan(double* A, double* B, int n, int nrhs)
{
  for (int col = 0; col < n; ++col) {
    int pivot = col;
    double best = std::fabs(A[col * n + col]);
    for (int row = col + 1; row < n; ++row) {
      const double cand = std::fabs(A[row * n + col]);
      if (cand > best) {
        best = cand;
        pivot = row;
      }
    }
    if (best < 1e-30) {
      return false;
    }
    if (pivot != col) {
      for (int k = 0; k < n; ++k) {
        std::swap(A[col * n + k], A[pivot * n + k]);
      }
      for (int k = 0; k < nrhs; ++k) {
        std::swap(B[col * nrhs + k], B[pivot * nrhs + k]);
      }
    }
    const double piv = A[col * n + col];
    for (int k = 0; k < n; ++k) {
      A[col * n + k] /= piv;
    }
    for (int k = 0; k < nrhs; ++k) {
      B[col * nrhs + k] /= piv;
    }
    for (int row = 0; row < n; ++row) {
      if (row == col) {
        continue;
      }
      const double f = A[row * n + col];
      if (f == 0.0) {
        continue;
      }
      for (int k = 0; k < n; ++k) {
        A[row * n + k] -= f * A[col * n + k];
      }
      for (int k = 0; k < nrhs; ++k) {
        B[row * nrhs + k] -= f * B[col * nrhs + k];
      }
    }
  }
  return true;
}

// Factor one sub-triangle. The q2 (split point) value/gradient rows of the
// right-hand side are set to zero; their inverse-matrix columns are returned
// separately so the split jet can be solved for afterwards.
bool FactorSubCubic(const Point& q0, const Point& q1, const Point& q2,
                    const SurfaceJet& j0, const SurfaceJet& j1,
                    const Point& nrm, double normal_derivative,
                    SubFactor& out)
{
  double A[10 * 10];
  ConstraintMatrix(q0, q1, q2, nrm, A);

  // Augmented right-hand sides: base constraints with a zero split jet,
  // followed by unit vectors for the three q2 constraint rows
  // (value = row 2, dx = row 7, dy = row 8).
  double B[10 * 4] = {0.0};
  B[0 * 4 + 0] = j0.value;
  B[1 * 4 + 0] = j1.value;
  B[3 * 4 + 0] = j0.dx;
  B[4 * 4 + 0] = j0.dy;
  B[5 * 4 + 0] = j1.dx;
  B[6 * 4 + 0] = j1.dy;
  B[9 * 4 + 0] = normal_derivative;
  B[2 * 4 + 1] = 1.0;
  B[7 * 4 + 2] = 1.0;
  B[8 * 4 + 3] = 1.0;

  if (!GaussJordan(A, B, 10, 4)) {
    return false;
  }
  for (int i = 0; i < 10; ++i) {
    out.base[i] = B[i * 4 + 0];
    out.dval[i] = B[i * 4 + 1];
    out.ddx[i] = B[i * 4 + 2];
    out.ddy[i] = B[i * 4 + 3];
  }
  return true;
}

// Gradient of one sub-triangle cubic dotted with a world normal, evaluated
// at barycentric point b.
double SubNormalContribution(const double coef[10], const BarySystem& bs,
                             const double b[3], const Point& nrm)
{
  double gx = 0.0;
  double gy = 0.0;
  for (int m = 0; m < 10; ++m) {
    double mgx, mgy;
    MonomialGradient(kCubicExp[m], b, bs.grad, mgx, mgy);
    gx += coef[m] * mgx;
    gy += coef[m] * mgy;
  }
  return gx * nrm.x + gy * nrm.y;
}

struct EdgeTarget {
  Point normal;      // unit right normal of the directed parent edge
  double derivative; // target normal derivative at the edge midpoint
};

bool Close(double a, double b)
{
  const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
  return std::fabs(a - b) <= 1e-9 * scale;
}

} // namespace

bool SurfaceField::build(const std::vector<SurfaceFace>& faces,
                         std::size_t& badFace, int& badEdge)
{
  badFace = static_cast<std::size_t>(-1);
  badEdge = -1;
  if (faces.empty()) {
    return false;
  }

  std::unordered_map<Triangle*, std::size_t> face_index;
  face_index.reserve(faces.size() * 2);
  for (std::size_t i = 0; i < faces.size(); ++i) {
    if (faces[i].triangle == nullptr) {
      badFace = i;
      return false;
    }
    face_index[faces[i].triangle] = i;
  }

  std::vector<EdgeTarget> targets(faces.size() * 3);

  // Compatibility pass: shared edge endpoint data and per-face edge targets.
  for (std::size_t f = 0; f < faces.size(); ++f) {
    Triangle* tri = faces[f].triangle;
    for (int e = 0; e < 3; ++e) {
      const Point* u = tri->GetPoint((e + 1) % 3);
      const Point* v = tri->GetPoint((e + 2) % 3);
      const SurfaceJet& ju = faces[f].corners[(e + 1) % 3];
      const SurfaceJet& jv = faces[f].corners[(e + 2) % 3];

      Point normal;
      const double elen = std::hypot(v->x - u->x, v->y - u->y);
      normal.x = (v->y - u->y) / elen;
      normal.y = (u->x - v->x) / elen;

      EdgeTarget& target = targets[f * 3 + e];
      target.normal = normal;

      Triangle* neighbor = tri->GetNeighbor(e);
      auto it = neighbor == nullptr ? face_index.end()
                                    : face_index.find(neighbor);
      if (it == face_index.end()) {
        // Mesh boundary: keep this face's own edge normal derivative.
        target.derivative =
            normal.x * 0.5 * (ju.dx + jv.dx) +
            normal.y * 0.5 * (ju.dy + jv.dy);
      } else {
        const std::size_t g = it->second;
        int e2 = -1;
        for (int k = 0; k < 3; ++k) {
          if (faces[g].triangle->GetNeighbor(k) == tri) {
            e2 = k;
            break;
          }
        }
        if (e2 < 0) {
          badFace = f;
          badEdge = e;
          return false;
        }
        const int gu = faces[g].triangle->Index(u);
        const int gv = faces[g].triangle->Index(v);
        if (gu < 0 || gv < 0) {
          badFace = f;
          badEdge = e;
          return false;
        }
        const SurfaceJet& ku = faces[g].corners[gu];
        const SurfaceJet& kv = faces[g].corners[gv];

        // Values must always connect along the shared edge.
        if (!Close(ju.value, ku.value) || !Close(jv.value, kv.value)) {
          badFace = f;
          badEdge = e;
          return false;
        }

        const bool crease =
            tri->constrained_edge[e] ||
            faces[g].triangle->constrained_edge[e2];
        Point tangent;
        tangent.x = (v->x - u->x) / elen;
        tangent.y = (v->y - u->y) / elen;

        if (crease) {
          // Only the tangential derivative has to agree; each side keeps
          // its own normal derivative.
          const double tu = ju.dx * tangent.x + ju.dy * tangent.y;
          const double tv = jv.dx * tangent.x + jv.dy * tangent.y;
          const double ku_t = ku.dx * tangent.x + ku.dy * tangent.y;
          const double kv_t = kv.dx * tangent.x + kv.dy * tangent.y;
          if (!Close(tu, ku_t) || !Close(tv, kv_t)) {
            badFace = f;
            badEdge = e;
            return false;
          }
          target.derivative =
              normal.x * 0.5 * (ju.dx + jv.dx) +
              normal.y * 0.5 * (ju.dy + jv.dy);
        } else {
          // Smooth edge: full endpoint gradients must be shared.
          if (!Close(ju.dx, ku.dx) || !Close(ju.dy, ku.dy) ||
              !Close(jv.dx, kv.dx) || !Close(jv.dy, kv.dy)) {
            badFace = f;
            badEdge = e;
            return false;
          }
          const double mid_gx = 0.25 * (ju.dx + jv.dx + ku.dx + kv.dx);
          const double mid_gy = 0.25 * (ju.dy + jv.dy + ku.dy + kv.dy);
          target.derivative = normal.x * mid_gx + normal.y * mid_gy;
        }
      }
    }
  }

  // Construction pass: a Clough-Tocher macro element per triangle. Each
  // sub-triangle cubic is linear in the unknown centroid jet; the three
  // interior C1 continuity conditions give a 3x3 system for that jet.
  std::vector<FaceData> built;
  built.reserve(faces.size());
  for (std::size_t f = 0; f < faces.size(); ++f) {
    Triangle* tri = faces[f].triangle;
    const Point* p[3] = {tri->GetPoint(0), tri->GetPoint(1),
                         tri->GetPoint(2)};
    const double two_area =
        (p[1]->x - p[0]->x) * (p[2]->y - p[0]->y) -
        (p[1]->y - p[0]->y) * (p[2]->x - p[0]->x);
    if (std::fabs(two_area) <= 1e-30) {
      badFace = f;
      return false;
    }

    const SurfaceJet jets[3] = {faces[f].corners[0], faces[f].corners[1],
                                faces[f].corners[2]};
    Point centroid;
    centroid.x = (p[0]->x + p[1]->x + p[2]->x) / 3.0;
    centroid.y = (p[0]->y + p[1]->y + p[2]->y) / 3.0;

    SubFactor factor[3];
    BarySystem bsys[3];
    for (int k = 0; k < 3; ++k) {
      const Point& qa = *p[(k + 1) % 3];
      const Point& qb = *p[(k + 2) % 3];
      const SurfaceJet& ja = jets[(k + 1) % 3];
      const SurfaceJet& jb = jets[(k + 2) % 3];
      if (!FactorSubCubic(qa, qb, centroid, ja, jb,
                          targets[f * 3 + k].normal,
                          targets[f * 3 + k].derivative, factor[k])) {
        badFace = f;
        return false;
      }
      bsys[k].Init(qa, qb, centroid);
    }

    double residual[3] = {0.0, 0.0, 0.0};
    double jacobian[3 * 3] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0,
                              0.0, 0.0, 0.0};
    for (int j = 0; j < 3; ++j) {
      // Interior edge centroid -> p[j], shared by sub-triangles ta and tb.
      const int ta = (j + 2) % 3;
      const int tb = (j + 1) % 3;
      double ba[3] = {0.0, 0.0, 0.0};
      double bb[3] = {0.0, 0.0, 0.0};
      ba[0] = 0.5; // p[j] is q0 of ta
      ba[2] = 0.5;
      bb[1] = 0.5; // p[j] is q1 of tb
      bb[2] = 0.5;

      const double dx = p[j]->x - centroid.x;
      const double dy = p[j]->y - centroid.y;
      const double len = std::sqrt(dx * dx + dy * dy);
      Point nrm; // right normal of centroid -> p[j]
      nrm.x = dy / len;
      nrm.y = -dx / len;

      residual[j] = SubNormalContribution(factor[ta].base, bsys[ta], ba,
                                          nrm) -
                    SubNormalContribution(factor[tb].base, bsys[tb], bb,
                                          nrm);
      const double* dcomp[3] = {factor[ta].dval, factor[ta].ddx,
                                factor[ta].ddy};
      const double* ecomp[3] = {factor[tb].dval, factor[tb].ddx,
                                factor[tb].ddy};
      for (int comp = 0; comp < 3; ++comp) {
        jacobian[j * 3 + comp] =
            SubNormalContribution(dcomp[comp], bsys[ta], ba, nrm) -
            SubNormalContribution(ecomp[comp], bsys[tb], bb, nrm);
      }
    }

    double rhs[3] = {-residual[0], -residual[1], -residual[2]};
    if (!SolveDense(jacobian, rhs, 3)) {
      badFace = f;
      return false;
    }
    const SurfaceJet split = {rhs[0], rhs[1], rhs[2]};

    FaceData fd;
    fd.triangle = tri;
    fd.centroid = centroid;
    for (int k = 0; k < 3; ++k) {
      for (int m = 0; m < 10; ++m) {
        fd.patch[k].c[m] = factor[k].base[m] +
                           split.value * factor[k].dval[m] +
                           split.dx * factor[k].ddx[m] +
                           split.dy * factor[k].ddy[m];
      }
    }
    built.push_back(fd);
  }

  faces_.swap(built);
  ready_ = true;
  badFace = static_cast<std::size_t>(-1);
  badEdge = -1;
  return true;
}

bool SurfaceField::sample(std::size_t face, double x, double y,
                          SurfaceJet& out) const
{
  if (!ready_ || face >= faces_.size()) {
    return false;
  }
  const FaceData& fd = faces_[face];
  const Point* p[3] = {fd.triangle->GetPoint(0), fd.triangle->GetPoint(1),
                       fd.triangle->GetPoint(2)};
  BarySystem parent;
  parent.Init(*p[0], *p[1], *p[2]);

  double lambda[3];
  parent.Coordinates(x, y, lambda);

  double coord_scale = 1.0;
  for (int v = 0; v < 3; ++v) {
    coord_scale = std::max(
        coord_scale, std::max(std::fabs(p[v]->x), std::fabs(p[v]->y)));
  }
  const double eps = 1e-10 * coord_scale;
  for (int v = 0; v < 3; ++v) {
    if (lambda[v] < -eps) {
      return false;
    }
    if (lambda[v] < 0.0) {
      lambda[v] = 0.0;
    }
  }

  // The sub-triangle opposite parent corner k covers the region where
  // lambda[k] is the smallest coordinate.
  int k = 0;
  if (lambda[1] < lambda[k]) {
    k = 1;
  }
  if (lambda[2] < lambda[k]) {
    k = 2;
  }

  Point q[3] = {*p[(k + 1) % 3], *p[(k + 2) % 3], fd.centroid};
  BarySystem sub;
  sub.Init(q[0], q[1], q[2]);
  // P[k] = 3*centroid - q[0] - q[1], hence
  // X = (lambda[k+1]-lambda[k]) q0 + (lambda[k+2]-lambda[k]) q1
  //     + 3 lambda[k] centroid.
  double b[3];
  b[0] = lambda[(k + 1) % 3] - lambda[k];
  b[1] = lambda[(k + 2) % 3] - lambda[k];
  b[2] = 3.0 * lambda[k];

  double value = 0.0;
  double gx = 0.0;
  double gy = 0.0;
  for (int m = 0; m < 10; ++m) {
    value += fd.patch[k].c[m] * MonomialValue(kCubicExp[m], b);
    double mgx, mgy;
    MonomialGradient(kCubicExp[m], b, sub.grad, mgx, mgy);
    gx += fd.patch[k].c[m] * mgx;
    gy += fd.patch[k].c[m] * mgy;
  }
  out.value = value;
  out.dx = gx;
  out.dy = gy;
  return true;
}

} // namespace p2t
