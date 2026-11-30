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

#pragma once

#include "dll_symbol.h"
#include "shapes.h"

#include <cstddef>
#include <vector>

namespace p2t {

/// Value and world-space XY gradient of the scalar field at a point.
struct P2T_DLL_SYMBOL SurfaceJet {
  double value;
  double dx;
  double dy;
};

/// One input triangle: the CDT triangle together with a value/gradient jet
/// for each corner. Corner order follows Triangle::GetPoint, i.e.
/// corners[i] belongs to triangle->GetPoint(i).
struct P2T_DLL_SYMBOL SurfaceFace {
  Triangle* triangle;
  SurfaceJet corners[3];
};

/// Piecewise quadratic, C1-conforming scalar field over a CDT triangle mesh.
///
/// Each triangle carries a quadratic polynomial written in barycentric
/// coordinates. Its six coefficients are fixed exactly by the three corner
/// jets (value + world gradient), so every input corner value and gradient is
/// reproduced by the built field and any affine scalar field is kept
/// unchanged.
///
/// A quadratic's gradient is affine, hence on a straight edge it is fully
/// determined by its two endpoint jets. On an unconstrained shared edge the
/// two sides must therefore carry identical corner jets; build() verifies
/// this, and the two face interpolations then share both their edge trace and
/// their full world gradient along the whole edge. A constrained edge acts as
/// a crease: the two sides keep their own normal derivatives, while the edge
/// trace (endpoint values and tangential derivatives) must still agree.
/// Incompatible shared-edge data makes build() fail and report the offending
/// face and edge without discarding a field that was built earlier.
class P2T_DLL_SYMBOL SurfaceField {
public:
  SurfaceField();

  /// Build the field from per-triangle corner jets.
  ///
  /// On an incompatible shared edge the build fails and reports the input
  /// face index in badFace and the offending local edge (0..2) in badEdge.
  /// A previously built field is left untouched in that case, so its sample()
  /// entries remain usable. Returns true on success.
  bool build(const std::vector<SurfaceFace>& faces, std::size_t& badFace, int& badEdge);

  /// Evaluate value and world gradient of face `face` at world position
  /// (x, y). The point may lie on a triangle edge. Returns false if the
  /// field is empty, the face index is unknown or the triangle is degenerate.
  bool sample(std::size_t face, double x, double y, SurfaceJet& jet) const;

  /// Number of successfully built faces.
  std::size_t size() const { return faces_.size(); }

private:
  /// Per-triangle quadratic in barycentric coordinates:
  ///   f(L) = sum_i c_i L_i + sum_i g_i L_i L_{i+1}
  /// with indices taken modulo 3.
  struct Patch {
    double c[3]; ///< vertex value coefficients
    double g[3]; ///< edge mixed-term coefficients (g_i multiplies L_i L_{i+1})
  };

  std::vector<Patch> faces_;
  std::vector<Triangle*> triangles_;
};

} // namespace p2t
