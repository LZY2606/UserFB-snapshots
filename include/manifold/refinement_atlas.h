// Copyright 2026 The Manifold Authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once
#include <vector>

#include "manifold/common.h"

namespace manifold {

/**
 * @ingroup Core
 * @brief The parametric origin of one refined triangle corner, traced back to
 * a single original surface patch owned by the refinement atlas.
 *
 * A corner is one slot of the per-triangle corner array, i.e. one entry per
 * element of `MeshGL64::triVerts`. The original patch is either a triangle
 * patch (`quad == false`) or an interior quad patch (`quad == true`), named by
 * the triangle index it had in the `GetMeshGL64()` triangulation at the moment
 * the atlas was established. For a quad patch this is the lower of the two
 * triangle indices that share the quad's interior edge.
 *
 * - Triangle patch: `coordinates` holds the barycentric weights (u, v, w, 0)
 *   relative to the three corners of that original triangle, in the corner
 *   order of the named triangle.
 * - Quad patch: `coordinates` holds the 2D parametric embedding (x, y, 0, 0),
 *   measured along the boundary of the quad in the orientation defined by the
 *   named triangle. The four quad corners map to (0, 0), (1, 0), (1, 1) and
 *   (0, 1).
 *
 * Every refinement round composes into these root parameters, so positions are
 * always evaluated on the original smooth patches rather than re-fitted to the
 * current triangles.
 */
struct RefinementCorner {
  /// Triangle index of the root patch in the GetMeshGL64() triangulation from
  /// which the atlas was established. For a quad patch this is the lower of the
  /// two triangle indices joined by the quad's interior edge.
  int sourceFace;
  /// True when the root patch is an interior-marked quad, false for a triangle
  /// patch.
  bool quad;
  /// Root parameters: barycentric (u, v, w, 0) for a triangle patch, or the 2D
  /// embedding (x, y, 0, 0) for a quad patch.
  vec4 coordinates;

  bool operator==(const RefinementCorner& other) const {
    return sourceFace == other.sourceFace && quad == other.quad &&
           coordinates == other.coordinates;
  }
  bool operator!=(const RefinementCorner& other) const {
    return !(*this == other);
  }
};
/** @} */

}  // namespace manifold
