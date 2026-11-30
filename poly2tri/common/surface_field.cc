/*
 * Poly2Tri Copyright (c) 2009-2022, Poly2Tri Contributors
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

#include <cmath>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace p2t {

namespace {

const double kRelTol = 1e-9;
const double kMinArea2 = 1e-300;

bool Close(double a, double b)
{
  return std::fabs(a - b) <= kRelTol * std::fmax(1.0, std::fmax(std::fabs(a), std::fabs(b)));
}

/// Per-triangle quadratic patch in barycentric coordinates:
///   f(L) = sum_i c_i L_i + g0 L0 L1 + g1 L1 L2 + g2 L2 L0
struct PatchCoeffs {
  double c[3];
  double g[3];
};

/// Constant barycentric basis gradients a_i = grad(L_i), together with the
/// signed doubled triangle area (positive when the triangle is CCW).
struct BaryBasis {
  double area2;
  Point a[3];
};

BaryBasis MakeBasis(const Point* p[3])
{
  BaryBasis b;
  const double d10x = p[1]->x - p[0]->x;
  const double d10y = p[1]->y - p[0]->y;
  const double d20x = p[2]->x - p[0]->x;
  const double d20y = p[2]->y - p[0]->y;
  b.area2 = d10x * d20y - d10y * d20x;
  const double inv = 1.0 / b.area2;
  b.a[0].x = (p[1]->y - p[2]->y) * inv;
  b.a[0].y = (p[2]->x - p[1]->x) * inv;
  b.a[1].x = (p[2]->y - p[0]->y) * inv;
  b.a[1].y = (p[0]->x - p[2]->x) * inv;
  b.a[2].x = (p[0]->y - p[1]->y) * inv;
  b.a[2].y = (p[1]->x - p[0]->x) * inv;
  return b;
}

/// Solve the three mixed-term coefficients so the patch reproduces the
/// gradient jet at every corner. With c_i fixed by the corner values, only
/// the two mixed terms touching vertex i survive there, giving
///   vertex 0: a1 g0 + a2 g2 = w0
///   vertex 1: a0 g0 + a2 g1 = w1
///   vertex 2: a0 g2 + a1 g1 = w2
/// where w_i = G_i - sum_j c_j a_j. Returns false for a degenerate triangle
/// or jets no quadratic can realize.
bool SolveMixedTerms(PatchCoeffs& p, const Point a[3], const SurfaceJet corners[3])
{
  Point w[3];
  for (int i = 0; i < 3; ++i) {
    const double lx = p.c[0] * a[0].x + p.c[1] * a[1].x + p.c[2] * a[2].x;
    const double ly = p.c[0] * a[0].y + p.c[1] * a[1].y + p.c[2] * a[2].y;
    w[i].x = corners[i].dx - lx;
    w[i].y = corners[i].dy - ly;
  }

  // Each row is a 2D vector equation; keep the XY component whose leading
  // coefficients carry the larger magnitude for stability. Columns are
  // g0, g1, g2 in that order.
  double A[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
  double r[3];
  if (std::fabs(a[1].x) + std::fabs(a[2].x) >=
      std::fabs(a[1].y) + std::fabs(a[2].y)) {
    A[0][0] = a[1].x; A[0][2] = a[2].x; r[0] = w[0].x; // a1 g0 + a2 g2
  } else {
    A[0][0] = a[1].y; A[0][2] = a[2].y; r[0] = w[0].y;
  }
  if (std::fabs(a[0].x) + std::fabs(a[2].x) >=
      std::fabs(a[0].y) + std::fabs(a[2].y)) {
    A[1][0] = a[0].x; A[1][1] = a[2].x; r[1] = w[1].x; // a0 g0 + a2 g1
  } else {
    A[1][0] = a[0].y; A[1][1] = a[2].y; r[1] = w[1].y;
  }
  if (std::fabs(a[1].x) + std::fabs(a[0].x) >=
      std::fabs(a[1].y) + std::fabs(a[0].y)) {
    A[2][1] = a[1].x; A[2][2] = a[0].x; r[2] = w[2].x; // a1 g1 + a0 g2
  } else {
    A[2][1] = a[1].y; A[2][2] = a[0].y; r[2] = w[2].y;
  }

  double scale = 1e-300;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      scale = std::fmax(scale, std::fabs(A[i][j]));

  // Gaussian elimination with partial pivoting.
  for (int col = 0; col < 3; ++col) {
    int pivot = col;
    for (int row = col + 1; row < 3; ++row) {
      if (std::fabs(A[row][col]) > std::fabs(A[pivot][col])) pivot = row;
    }
    if (std::fabs(A[pivot][col]) < kRelTol * scale) return false;
    if (pivot != col) {
      for (int j = 0; j < 3; ++j) std::swap(A[col][j], A[pivot][j]);
      std::swap(r[col], r[pivot]);
    }
    for (int row = col + 1; row < 3; ++row) {
      const double f = A[row][col] / A[col][col];
      for (int j = col; j < 3; ++j) A[row][j] -= f * A[col][j];
      r[row] -= f * r[col];
    }
  }
  double g[3];
  for (int i = 2; i >= 0; --i) {
    double sum = r[i];
    for (int j = i + 1; j < 3; ++j) sum -= A[i][j] * g[j];
    g[i] = sum / A[i][i];
  }
  for (int i = 0; i < 3; ++i) p.g[i] = g[i];

  // Verify both XY components of every vertex gradient constraint:
  //   g_i a_{i+1} + g_{i-1} a_{i-1} = w_i
  const int next[3] = { 1, 2, 0 };
  const int prev[3] = { 2, 0, 1 };
  for (int i = 0; i < 3; ++i) {
    const double rx = p.g[i] * a[next[i]].x + p.g[prev[i]] * a[prev[i]].x - w[i].x;
    const double ry = p.g[i] * a[next[i]].y + p.g[prev[i]] * a[prev[i]].y - w[i].y;
    const double tol = kRelTol * std::fmax(1.0, std::fmax(std::fabs(w[i].x), std::fabs(w[i].y)));
    if (std::fabs(rx) > tol || std::fabs(ry) > tol) return false;
  }
  return true;
}

} // namespace

SurfaceField::SurfaceField() = default;

bool SurfaceField::build(const std::vector<SurfaceFace>& faces, std::size_t& badFace, int& badEdge)
{
  const std::size_t n = faces.size();
  std::vector<Patch> patches(n);
  std::vector<Triangle*> triangles(n, nullptr);
  std::unordered_map<Triangle*, std::size_t> face_of;
  face_of.reserve(n * 2 + 1);

  // Shared-edge topology is derived from the geometric vertices: an edge is
  // the unordered pair of its two Point pointers. This stays correct even when
  // the triangulator leaves stale neighbour pointers on constrained boundary
  // edges; the Triangle neighbour links are checked against it afterwards.
  struct EdgeUse {
    std::size_t face;
    int edge;
  };
  std::map<std::pair<Point*, Point*>, std::vector<EdgeUse>> edge_owner;

  // Pass 1: structural validation, barycentric bases and the per-face
  // quadratic reproducing the corner jets. Everything is staged in local
  // storage until the end so a failed build leaves any previously built
  // field untouched and still usable through sample().
  for (std::size_t k = 0; k < n; ++k) {
    Triangle* tri = faces[k].triangle;
    if (tri == nullptr) {
      badFace = k;
      badEdge = -1;
      return false;
    }
    if (!face_of.emplace(tri, k).second) {
      // Same triangle supplied twice: the face list is inconsistent.
      badFace = k;
      badEdge = -1;
      return false;
    }
    triangles[k] = tri;

    const Point* pts[3] = { tri->GetPoint(0), tri->GetPoint(1), tri->GetPoint(2) };
    const BaryBasis basis = MakeBasis(pts);
    if (std::fabs(basis.area2) < kMinArea2) {
      badFace = k;
      badEdge = -1;
      return false;
    }

    PatchCoeffs coeffs;
    for (int i = 0; i < 3; ++i) {
      coeffs.c[i] = faces[k].corners[i].value;
      coeffs.g[i] = 0.0;
    }
    if (!SolveMixedTerms(coeffs, basis.a, faces[k].corners)) {
      badFace = k;
      badEdge = -1;
      return false;
    }
    for (int i = 0; i < 3; ++i) {
      patches[k].c[i] = coeffs.c[i];
      patches[k].g[i] = coeffs.g[i];
    }

    for (int e = 0; e < 3; ++e) {
      Point* pa = tri->GetPoint((e + 1) % 3);
      Point* pb = tri->GetPoint((e + 2) % 3);
      if (pa > pb) std::swap(pa, pb);
      std::vector<EdgeUse>& uses = edge_owner[std::make_pair(pa, pb)];
      if (uses.size() == 2) {
        // Three faces claim the same edge: the mesh is not a proper CDT.
        badFace = k;
        badEdge = e;
        return false;
      }
      uses.push_back(EdgeUse{ k, e });
    }
  }

  // Pass 2: shared-edge compatibility.
  //
  // A quadratic's gradient is affine, so on a straight edge it is determined
  // by its two endpoint jets; matching the full corner gradient at both
  // endpoints therefore makes the value and the whole world gradient
  // continuous along the edge. On a constrained (crease) edge the normal
  // derivative stays free per side, and only the edge trace - endpoint
  // values and tangential derivatives - has to agree.
  for (std::size_t k = 0; k < n; ++k) {
    Triangle* tri = triangles[k];
    for (int e = 0; e < 3; ++e) {
      Point* pa = tri->GetPoint((e + 1) % 3);
      Point* pb = tri->GetPoint((e + 2) % 3);
      const Point* U = pa;
      const Point* V = pb;
      Point* keyA = pa;
      Point* keyB = pb;
      if (keyA > keyB) std::swap(keyA, keyB);
      const auto owner = edge_owner.find(std::make_pair(keyA, keyB));
      if (owner == edge_owner.end()) {
        badFace = k;
        badEdge = e;
        return false; // every edge was registered in pass 1, unreachable
      }
      const std::vector<EdgeUse>& uses = owner->second;
      if (uses.size() == 1) continue; // boundary edge: nothing across it
      // Find the record belonging to the other face.
      const EdgeUse* other = nullptr;
      for (const EdgeUse& use : uses) {
        if (use.face != k) other = &use;
      }
      if (other == nullptr) {
        badFace = k;
        badEdge = e;
        return false;
      }
      const std::size_t m = other->face;
      if (m < k) continue; // shared pair already handled from the other side
      const int e2 = other->edge;
      Triangle* nbr = triangles[m];

      // The Triangle neighbour links must agree with the vertex-derived
      // topology whenever they name another input face.
      if (tri->GetNeighbor(e) != nullptr && tri->GetNeighbor(e) != nbr) {
        badFace = k;
        badEdge = e;
        return false;
      }
      if (nbr->GetNeighbor(e2) != nullptr && nbr->GetNeighbor(e2) != tri) {
        badFace = k;
        badEdge = e;
        return false;
      }

      int iBU = -1, iBV = -1;
      for (int q = 0; q < 3; ++q) {
        Point* bp = nbr->GetPoint(q);
        if (bp == U) iBU = q;
        if (bp == V) iBV = q;
      }
      if (iBU < 0 || iBV < 0) {
        // The neighbour does not actually share this edge's two vertices.
        badFace = k;
        badEdge = e;
        return false;
      }

      const SurfaceJet& jAU = faces[k].corners[(e + 1) % 3];
      const SurfaceJet& jAV = faces[k].corners[(e + 2) % 3];
      const SurfaceJet& jBU = faces[m].corners[iBU];
      const SurfaceJet& jBV = faces[m].corners[iBV];

      // The edge trace can only join if the endpoint values agree.
      if (!Close(jAU.value, jBU.value) || !Close(jAV.value, jBV.value)) {
        badFace = k;
        badEdge = e;
        return false;
      }

      if (tri->constrained_edge[e] || nbr->constrained_edge[e2]) {
        // Crease: each side keeps its own normal derivative. Tangential
        // derivatives belong to the shared edge trace and must match.
        const double tx = V->x - U->x;
        const double ty = V->y - U->y;
        const double tAU = tx * jAU.dx + ty * jAU.dy;
        const double tAV = tx * jAV.dx + ty * jAV.dy;
        const double tBU = tx * jBU.dx + ty * jBU.dy;
        const double tBV = tx * jBV.dx + ty * jBV.dy;
        if (!Close(tAU, tBU) || !Close(tAV, tBV)) {
          badFace = k;
          badEdge = e;
          return false;
        }
      } else {
        // Smooth edge: the full world gradient at both endpoints must be
        // the same data on the two sides.
        if (!Close(jAU.dx, jBU.dx) || !Close(jAU.dy, jBU.dy) ||
            !Close(jAV.dx, jBV.dx) || !Close(jAV.dy, jBV.dy)) {
          badFace = k;
          badEdge = e;
          return false;
        }
      }
    }
  }

  faces_ = std::move(patches);
  triangles_ = std::move(triangles);
  badFace = n;
  badEdge = -1;
  return true;
}

bool SurfaceField::sample(std::size_t face, double x, double y, SurfaceJet& jet) const
{
  if (face >= faces_.size() || triangles_[face] == nullptr) return false;
  Triangle* tri = triangles_[face];
  const Point* p[3] = { tri->GetPoint(0), tri->GetPoint(1), tri->GetPoint(2) };
  const BaryBasis b = MakeBasis(p);
  if (std::fabs(b.area2) < kMinArea2) return false;

  const double l0 = ((p[1]->x - x) * (p[2]->y - y) - (p[1]->y - y) * (p[2]->x - x)) / b.area2;
  const double l1 = ((p[2]->x - x) * (p[0]->y - y) - (p[2]->y - y) * (p[0]->x - x)) / b.area2;
  const double l2 = 1.0 - l0 - l1;
  const double L[3] = { l0, l1, l2 };

  const Patch& q = faces_[face];
  jet.value = q.c[0] * l0 + q.c[1] * l1 + q.c[2] * l2
              + q.g[0] * l0 * l1 + q.g[1] * l1 * l2 + q.g[2] * l2 * l0;

  jet.dx = q.c[0] * b.a[0].x + q.c[1] * b.a[1].x + q.c[2] * b.a[2].x;
  jet.dy = q.c[0] * b.a[0].y + q.c[1] * b.a[1].y + q.c[2] * b.a[2].y;
  const int next[3] = { 1, 2, 0 };
  for (int i = 0; i < 3; ++i) {
    const int j = next[i];
    jet.dx += q.g[i] * (L[j] * b.a[i].x + L[i] * b.a[j].x);
    jet.dy += q.g[i] * (L[j] * b.a[i].y + L[i] * b.a[j].y);
  }
  return true;
}

} // namespace p2t
