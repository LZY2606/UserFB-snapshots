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

#pragma once

#include "dll_symbol.h"
#include "shapes.h"

#include <cstddef>
#include <vector>

namespace p2t {

/// Value and world-space XY gradient of the scalar field at one location.
struct P2T_DLL_SYMBOL SurfaceJet {
  double value;
  double dx;
  double dy;
};

/// One input triangle: the CDT triangle plus a value/gradient jet at each
/// corner. The corner order follows Triangle::GetPoint, i.e. corners[i] is
/// the jet at triangle->GetPoint(i).
struct P2T_DLL_SYMBOL SurfaceFace {
  Triangle* triangle;
  SurfaceJet corners[3];
};

/// Piecewise cubic Clough-Tocher style scalar field over a CDT mesh.
///
/// Every triangle is split at its centroid into three micro-triangles, each
/// carrying a cubic Hermite patch. The corner jets supplied in the
/// SurfaceFace input are reproduced exactly (value and gradient), and any
/// affine scalar field is reproduced unchanged.
///
/// Across a shared (non-constrained) edge the two adjacent patches share the
/// edge endpoint data and use a common edge normal derivative, so both the
/// value and the full world gradient are continuous across the edge.
///
/// Across a constrained edge (a crease polyline, or the mesh boundary) the
/// edge values and the tangential derivative still match, but the two sides
/// keep their own normal derivatives.
class P2T_DLL_SYMBOL SurfaceField {
public:
  /// Build the field from per-face corner jets. On a shared edge the endpoint
  /// values (and, for smooth edges, the endpoint gradients) of the two faces
  /// must be compatible; otherwise the build fails without replacing any
  /// previously built field: badFace receives the input index of one of the
  /// offending faces and badEdge the edge index (0..2) on that face.
  /// Returns true when the whole field is compatible.
  bool build(const std::vector<SurfaceFace>& faces, std::size_t& badFace,
             int& badEdge);

  /// Evaluate the field at world coordinates (x, y) using the patch of input
  /// face @p face (sampling on its edges is allowed). The returned jet holds
  /// the value and world XY gradient. Returns false when no field has been
  /// built, the face index is out of range, or the point is outside the
  /// triangle. A field built by a failed build() call remains usable.
  bool sample(std::size_t face, double x, double y, SurfaceJet& out) const;

private:
  /// Coefficients of one full cubic micro-patch in barycentric coordinates
  /// (b0, b1, b2) of its micro-triangle, over the ten cubic monomials
  /// b0^i b1^j b2^k, i + j + k == 3.
  struct Patch {
    double c[10];
  };

  struct FaceData {
    Triangle* triangle;
    Point centroid;
    /// Micro-patch opposite corner 0, 1, 2 respectively; patch k spans
    /// corner (k+1)%3, corner (k+2)%3 and the centroid.
    Patch patch[3];
  };

  std::vector<FaceData> faces_;
  bool ready_ = false;
};

} // namespace p2t
