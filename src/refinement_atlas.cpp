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

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

#include "csg_tree.h"
#include "impl.h"
#include "parallel.h"
#include "utils.h"

namespace {
using namespace manifold;

// ---------------------------------------------------------------------------
// Root surface evaluation.
//
// The formulas below are the same ones InterpTri (src/smoothing.cpp) applies
// during an ordinary Refine: they are copied verbatim in logic so root
// patches are evaluated on the original smooth surface instead of an
// approximation re-fitted to refined triangles.
// ---------------------------------------------------------------------------

vec3 OrthogonalToAtlas(vec3 in, vec3 altIn, vec3 ref) {
  vec3 out = in - la::dot(in, ref) * ref;
  if (la::dot(out, out) < Quality::GetRelativePrecision() * la::dot(in, in)) {
    out = altIn - la::dot(altIn, ref) * ref;
  }
  return SafeNormalize(out);
}

struct PatchInterp {
  static vec4 Homogeneous(vec4 v) {
    v.x *= v.w;
    v.y *= v.w;
    v.z *= v.w;
    return v;
  }

  static vec4 Homogeneous(vec3 v) { return vec4(v, 1.0); }

  static vec3 HNormalize(vec4 v) {
    return v.w == 0 ? vec3(v) : (vec3(v) / v.w);
  }

  static vec4 Bezier(vec3 point, vec4 tangent) {
    return Homogeneous(vec4(point, 0) + tangent);
  }

  static mat4x2 CubicBezier2Linear(vec4 p0, vec4 p1, vec4 p2, vec4 p3,
                                   double x) {
    mat4x2 out;
    vec4 p12 = la::lerp(p1, p2, x);
    out[0] = la::lerp(la::lerp(p0, p1, x), p12, x);
    out[1] = la::lerp(p12, la::lerp(p2, p3, x), x);
    return out;
  }

  static vec3 BezierPoint(mat4x2 points, double x) {
    return HNormalize(la::lerp(points[0], points[1], x));
  }

  static vec3 BezierTangent(mat4x2 points) {
    return SafeNormalize(HNormalize(points[1]) - HNormalize(points[0]));
  }

  static vec3 RotateFromTo(vec3 v, quat start, quat end) {
    return la::qrot(end, la::qrot(la::qconj(start), v));
  }

  static quat Slerp(const quat& x, const quat& y, double a, bool longWay) {
    quat z = y;
    double cosTheta = la::dot(x, y);

    if ((cosTheta < 0) != longWay) {
      z = -y;
      cosTheta = -cosTheta;
    }

    if (std::abs(cosTheta) > 1.0 - std::numeric_limits<double>::epsilon()) {
      return la::lerp(x, z, a);
    } else {
      double angle = math::acos(cosTheta);
      return (math::sin((1.0 - a) * angle) * x + math::sin(a * angle) * z) /
             math::sin(angle);
    }
  }

  static mat4x2 Bezier2Bezier(const mat3x2& corners, const mat4x2& tangentsX,
                              const mat4x2& tangentsY, double x,
                              const vec3& anchor) {
    const mat4x2 bez = CubicBezier2Linear(
        Homogeneous(corners[0]), Bezier(corners[0], tangentsX[0]),
        Bezier(corners[1], tangentsX[1]), Homogeneous(corners[1]), x);
    const vec3 end = BezierPoint(bez, x);
    const vec3 tangent = BezierTangent(bez);

    const mat3x2 nTangentsX(SafeNormalize(vec3(tangentsX[0])),
                            -SafeNormalize(vec3(tangentsX[1])));
    const mat3x2 biTangents = {
        OrthogonalToAtlas(vec3(tangentsY[0]), (anchor - corners[0]),
                          nTangentsX[0]),
        OrthogonalToAtlas(vec3(tangentsY[1]), (anchor - corners[1]),
                          nTangentsX[1])};

    const quat q0 = la::rotation_quat(mat3(
        nTangentsX[0], biTangents[0], la::cross(nTangentsX[0], biTangents[0])));
    const quat q1 = la::rotation_quat(mat3(
        nTangentsX[1], biTangents[1], la::cross(nTangentsX[1], biTangents[1])));
    const vec3 edge = corners[1] - corners[0];
    const bool longWay =
        la::dot(nTangentsX[0], edge) + la::dot(nTangentsX[1], edge) < 0;
    const quat qTmp = Slerp(q0, q1, x, longWay);
    const quat q = la::qmul(la::rotation_quat(la::qxdir(qTmp), tangent), qTmp);

    const vec3 delta = la::lerp(RotateFromTo(vec3(tangentsY[0]), q0, q),
                                RotateFromTo(vec3(tangentsY[1]), q1, q), x);
    const double deltaW = la::lerp(tangentsY[0].w, tangentsY[1].w, x);

    return {Homogeneous(end), vec4(delta, deltaW)};
  }

  static vec3 Bezier2D(const mat3x4& corners, const mat4& tangentsX,
                       const mat4& tangentsY, double x, double y,
                       const vec3& centroid) {
    mat4x2 bez0 =
        Bezier2Bezier({corners[0], corners[1]}, {tangentsX[0], tangentsX[1]},
                      {tangentsY[0], tangentsY[1]}, x, centroid);
    mat4x2 bez1 =
        Bezier2Bezier({corners[2], corners[3]}, {tangentsX[2], tangentsX[3]},
                      {tangentsY[2], tangentsY[3]}, 1 - x, centroid);

    const mat4x2 bez =
        CubicBezier2Linear(bez0[0], Bezier(vec3(bez0[0]), bez0[1]),
                           Bezier(vec3(bez1[0]), bez1[1]), bez1[0], y);
    return BezierPoint(bez, y);
  }
};

}  // namespace

namespace manifold {

// An owned root patch: everything needed to re-evaluate the original surface
// without referencing any later mesh. Tri patches use 3 corners, quad patches
// 4. Tangent arrays mirror the InterpTri layout captured at atlas creation.
struct RefinementPatch {
  int sourceFace;
  bool quad;
  bool smooth;
  vec3 corners[4] = {vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0)};
  // Triangle patch tangents: right of each corner edge, then left (paired).
  vec4 tangentR[3] = {vec4(0.0), vec4(0.0), vec4(0.0)};
  vec4 tangentL[3] = {vec4(0.0), vec4(0.0), vec4(0.0)};
  // Quad patch tangents in the four-corner frame.
  vec4 tangentX[4] = {vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0)};
  vec4 tangentY[4] = {vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0)};

  // Evaluate the original smooth (or linear, when untangented) patch at the
  // given root parameters: barycentric (u, v, w, 0) for a triangle, or the 2D
  // embedding (x, y, 0, 0) for a quad.
  vec3 EvaluateRoot(vec4 param) const {
    if (!quad) {
      const vec4 uvw(param.x, param.y, param.z, 0.0);
      for (const int i : {0, 1, 2}) {
        if (uvw[i] == 1.0) return corners[i];
      }
      if (!smooth) {
        mat3 triPos(corners[0], corners[1], corners[2]);
        return triPos * vec3(uvw);
      }

      const mat4x3 tangentR = {this->tangentR[0], this->tangentR[1],
                               this->tangentR[2]};
      const mat4x3 tangentL = {this->tangentL[0], this->tangentL[1],
                               this->tangentL[2]};
      const mat3x4 cornerMat = {corners[0], corners[1], corners[2], vec3(0.0)};
      const vec3 centroid = mat3(cornerMat) * vec3(1.0 / 3);

      vec4 posH(0.0);
      for (const int i : {0, 1, 2}) {
        const int j = Next3(i);
        const int k = Prev3(i);
        const double x = uvw[k] / (1 - uvw[i]);

        const mat4x2 bez = PatchInterp::Bezier2Bezier(
            {cornerMat[j], cornerMat[k]},
            {tangentR[j], tangentL[k]}, {tangentL[j], tangentR[k]}, x,
            centroid);

        const mat4x2 bez1 = PatchInterp::CubicBezier2Linear(
            bez[0], PatchInterp::Bezier(vec3(bez[0]), bez[1]),
            PatchInterp::Bezier(cornerMat[i],
                                la::lerp(tangentR[i], tangentL[i], x)),
            PatchInterp::Homogeneous(cornerMat[i]), uvw[i]);
        const vec3 p = PatchInterp::BezierPoint(bez1, uvw[i]);
        posH += PatchInterp::Homogeneous(vec4(p, uvw[j] * uvw[k]));
      }
      vec3 pos = PatchInterp::HNormalize(posH);
      if (la::any(!la::isfinite(pos))) pos = corners[0];
      return pos;
    }

    // Quad patch: recover one preimage (u0..u3) of the (x, y) embedding; the
    // InterpTri quad formula only depends on x and y.
    const double x = param.x;
    const double y = param.y;
    const vec4 uvw(std::clamp(1.0 - x - y, -1.0, 2.0), x, 0.0, y);
    for (const int i : {0, 1, 2, 3}) {
      if (uvw[i] == 1.0) return corners[i];
    }
    if (!smooth) {
      // Bilinear interpolation over the four quad corners.
      const vec3 bottom = la::lerp(corners[0], corners[1], x);
      const vec3 top = la::lerp(corners[3], corners[2], x);
      return la::lerp(bottom, top, y);
    }

    const mat4 tangentsX = {tangentX[0], tangentX[1], tangentX[2], tangentX[3]};
    const mat4 tangentsY = {tangentY[0], tangentY[1], tangentY[2], tangentY[3]};
    const mat3x4 cornerMat(corners[0], corners[1], corners[2], corners[3]);
    const vec3 centroid = cornerMat * vec4(0.25);
    const vec3 pX = PatchInterp::Bezier2D(cornerMat, tangentsX, tangentsY, x, y,
                                          centroid);
    const vec3 pY = PatchInterp::Bezier2D(
        {corners[1], corners[2], corners[3], corners[0]},
        {tangentsY[1], tangentsY[2], tangentsY[3], tangentsY[0]},
        {tangentsX[1], tangentsX[2], tangentsX[3], tangentsX[0]}, y, 1 - x,
        centroid);
    vec4 posH(0.0);
    posH += PatchInterp::Homogeneous(vec4(pX, x * (1 - x)));
    posH += PatchInterp::Homogeneous(vec4(pY, y * (1 - y)));
    vec3 pos = PatchInterp::HNormalize(posH);
    if (la::any(!la::isfinite(pos))) pos = corners[0];
    return pos;
  }
};

struct RefinementAtlas {
  // Immutable across forks: patches are never modified after creation; the
  // frame accumulates affine transforms on a forked, detached copy.
  std::vector<RefinementPatch> patches;
  // Per current-mesh corner (halfedge order, length 3 * NumTri): the patch
  // index and the composed root parameters for that corner.
  std::vector<int> cornerPatch;
  std::vector<vec4> cornerParam;
  // Accumulated reversible affine transform: current position =
  // frame * rootSurface(rootParam). Identity at atlas creation.
  mat3x4 frame = la::identity;

  size_t SourceFaceCount() const {
    std::vector<int> ids;
    ids.reserve(patches.size());
    for (const RefinementPatch& patch : patches) ids.push_back(patch.sourceFace);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids.size();
  }
};

namespace {

// Quad corner root parameters for local corner i.
vec4 QuadCornerParam(int i) {
  constexpr vec2 xy[4] = {vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
                          vec2(0.0, 1.0)};
  return vec4(xy[i], 0.0, 0.0);
}

vec4 TriCornerParam(int i) {
  vec4 out(0.0);
  out[i] = 1.0;
  return out;
}

}  // namespace

void Manifold::Impl::ClearRefinementAtlas() { refinementAtlas_.reset(); }

void Manifold::Impl::ReorderRefinementFaces(const Vec<int>& faceNew2Old) {
  if (!refinementAtlas_) return;
  RefinementAtlas& atlas = *refinementAtlas_;
  const size_t numTri = faceNew2Old.size();
  if (atlas.cornerPatch.size() != 3 * numTri) return;
  std::vector<int> oldPatch = atlas.cornerPatch;
  std::vector<vec4> oldParam = atlas.cornerParam;
  atlas.cornerPatch.resize(3 * numTri);
  atlas.cornerParam.resize(3 * numTri);
  for (size_t newFace = 0; newFace < numTri; ++newFace) {
    const size_t oldFace = faceNew2Old[newFace];
    for (int i = 0; i < 3; ++i) {
      atlas.cornerPatch[3 * newFace + i] = oldPatch[3 * oldFace + i];
      atlas.cornerParam[3 * newFace + i] = oldParam[3 * oldFace + i];
    }
  }
}

void Manifold::Impl::TransformRefinementAtlas(const mat3x4& transform,
                                              bool invert) {
  if (!refinementAtlas_) return;
  // Detach from any sibling fork before mutating shared atlas state.
  refinementAtlas_ =
      std::make_shared<RefinementAtlas>(*refinementAtlas_);
  RefinementAtlas& atlas = *refinementAtlas_;
  atlas.frame = transform * Mat4(atlas.frame);
  if (invert) {
    // FlipTris reverses each face's corner slots (slot i <- old slot 2 - i);
    // lineage follows the winding change together with the geometry.
    const size_t numTri = atlas.cornerPatch.size() / 3;
    std::vector<int> patch;
    std::vector<vec4> param;
    patch.reserve(atlas.cornerPatch.size());
    param.reserve(atlas.cornerParam.size());
    for (size_t tri = 0; tri < numTri; ++tri) {
      for (int i = 0; i < 3; ++i) {
        const size_t src = 3 * tri + (2 - i);
        patch.push_back(atlas.cornerPatch[src]);
        param.push_back(atlas.cornerParam[src]);
      }
    }
    atlas.cornerPatch.swap(patch);
    atlas.cornerParam.swap(param);
  }
}

void Manifold::Impl::RefinePreservingSurface(int n,
                                             ExecutionContext::Impl* ctx) {
  if (n < 1 || n > 16)
    throw std::invalid_argument(
        "RefinePreservingSurface: n must be between 1 and 16");
  if (IsEmpty()) return;
  // With an atlas already established, n == 1 is a true no-op: the geometry,
  // properties and lineage are all left untouched.
  if (refinementAtlas_ && n == 1) return;

  if (!refinementAtlas_) {
    // First call: snapshot the current geometry and tangents as owned root
    // patches, then establish the per-corner lineage for the current mesh.
    auto atlas = std::make_shared<RefinementAtlas>();
    const int numTri = NumTri();
    const bool smooth = halfedgeTangent_.size() == halfedge_.size();

    std::vector<int> triToPatch(numTri, -1);
    std::vector<std::array<int, 4>> patchCornerVerts;
    patchCornerVerts.reserve(numTri);

    for (int tri = 0; tri < numTri; ++tri) {
      const ivec4 he = GetHalfedges(tri);
      if (he[0] < 0) continue;  // upper triangle of a marked quad
      const bool quad = he[3] >= 0;
      const int nCorner = quad ? 4 : 3;

      RefinementPatch patch;
      patch.sourceFace = tri;  // quads carry the lower triangle index
      patch.quad = quad;
      patch.smooth = smooth;
      std::array<int, 4> cornerVerts = {-1, -1, -1, -1};
      for (int i = 0; i < nCorner; ++i) {
        const int vert = halfedge_.Start(he[i]);
        cornerVerts[i] = vert;
        patch.corners[i] = vertPos_[vert];
      }

      if (smooth && !quad) {
        for (const int i : {0, 1, 2}) {
          patch.tangentR[i] = halfedgeTangent_[he[i]];
        }
        patch.tangentL[0] = halfedgeTangent_[halfedge_.Pair(he[2])];
        patch.tangentL[1] = halfedgeTangent_[halfedge_.Pair(he[0])];
        patch.tangentL[2] = halfedgeTangent_[halfedge_.Pair(he[1])];
      } else if (smooth) {
        patch.tangentX[0] = halfedgeTangent_[he[0]];
        patch.tangentX[1] = halfedgeTangent_[halfedge_.Pair(he[0])];
        patch.tangentX[2] = halfedgeTangent_[he[2]];
        patch.tangentX[3] = halfedgeTangent_[halfedge_.Pair(he[2])];
        patch.tangentY[0] = halfedgeTangent_[halfedge_.Pair(he[3])];
        patch.tangentY[1] = halfedgeTangent_[he[1]];
        patch.tangentY[2] = halfedgeTangent_[halfedge_.Pair(he[1])];
        patch.tangentY[3] = halfedgeTangent_[he[3]];
      }

      triToPatch[tri] = static_cast<int>(atlas->patches.size());
      patchCornerVerts.push_back(cornerVerts);
      atlas->patches.push_back(std::move(patch));
    }

    // Build the per-halfedge lineage of the current mesh. Frame halfedges are
    // direct; quad interior diagonals and the upper quad triangles resolve via
    // their start vertex among the patch corners.
    atlas->cornerPatch.resize(halfedge_.size());
    atlas->cornerParam.resize(halfedge_.size());
    for (int h = 0; h < static_cast<int>(halfedge_.size()); ++h) {
      const int tri = h / 3;
      int patchIdx = triToPatch[tri];
      ivec4 he(-1);
      if (patchIdx >= 0) he = GetHalfedges(tri);
      if (patchIdx < 0) {
        // Upper triangle of a marked quad: find the lower entry triangle.
        const int neighbor = GetNeighbor(tri);
        const int pair = halfedge_.Pair(3 * tri + neighbor);
        const int lowerTri = pair / 3;
        patchIdx = triToPatch[lowerTri];
        he = GetHalfedges(lowerTri);
      }
      const RefinementPatch& patch = atlas->patches[patchIdx];
      const int nCorner = patch.quad ? 4 : 3;
      int local = -1;
      for (int i = 0; i < nCorner; ++i) {
        if (he[i] == h) {
          local = i;
          break;
        }
      }
      if (local < 0) {
        // Interior diagonal halfedge: match the start vertex to a patch corner.
        const int vert = halfedge_.Start(h);
        const std::array<int, 4>& cornerVerts = patchCornerVerts[patchIdx];
        for (int i = 0; i < nCorner; ++i) {
          if (cornerVerts[i] == vert) {
            local = i;
            break;
          }
        }
      }
      DEBUG_ASSERT(local >= 0, logicErr,
                   "Refinement atlas: unassigned root corner");
      atlas->cornerPatch[h] = patchIdx;
      atlas->cornerParam[h] =
          patch.quad ? QuadCornerParam(local) : TriCornerParam(local);
    }

    refinementAtlas_ = std::move(atlas);
    if (n == 1) return;  // sources established, geometry unchanged
  }

  // Refine the current triangle mesh with the shared edge subdivision, while
  // tracing every new corner back to its parent face and local weights.
  RefinementAtlas& oldAtlas = *refinementAtlas_;
  const size_t numOldHalfedge = oldAtlas.cornerPatch.size();
  // Snapshot the parent face frame halfedges BEFORE Subdivide replaces the
  // halfedge structure; tracking indices refer to these pre-pass faces.
  std::vector<ivec4> parentHalfedges(numOldHalfedge / 3);
  for (int tri = 0; tri < static_cast<int>(parentHalfedges.size()); ++tri) {
    parentHalfedges[tri] = GetHalfedges(tri);
  }

  SubdivideTracking tracking;
  Vec<Barycentric> vertBary =
      Subdivide([n](vec3, vec4, vec4) { return n - 1; }, false, &tracking);

  if (status_ != Error::NoError) {
    // Subdivide rejected the result (e.g. ResultTooLarge): the error path owns
    // no atlas.
    refinementAtlas_.reset();
    return;
  }
  if (vertBary.size() == 0) return;

  // The mesh-level tangents belonged to the pre-subdivision halfedges; the
  // root patches above own their own tangent snapshots, so drop the stale
  // (now mis-sized) mesh tangents rather than re-fitting any to new triangles.
  halfedgeTangent_.clear();

  auto newAtlas = std::make_shared<RefinementAtlas>();
  newAtlas->patches = oldAtlas.patches;  // immutable root patches are reused
  newAtlas->frame = oldAtlas.frame;
  const size_t numCorner = tracking.cornerFace.size();
  newAtlas->cornerPatch.resize(numCorner);
  newAtlas->cornerParam.resize(numCorner);

  for (size_t c = 0; c < numCorner; ++c) {
    const int face = tracking.cornerFace[c];
    const vec4 bary = tracking.cornerBary[c];
    const ivec4 he = parentHalfedges[face];
    const int nCorner = he[3] >= 0 ? 4 : 3;

    int patchIdx = -1;
    vec4 rootParam(0.0);
    for (int j = 0; j < nCorner; ++j) {
      const int parentHalfedge = he[j];
      const int parentPatch = oldAtlas.cornerPatch[parentHalfedge];
      const vec4 parentParam = oldAtlas.cornerParam[parentHalfedge];
      if (j == 0) patchIdx = parentPatch;
      DEBUG_ASSERT(parentPatch == patchIdx, logicErr,
                   "Refinement atlas: mixed root patches within one face");
      rootParam += bary[j] * parentParam;
    }
    newAtlas->cornerPatch[c] = patchIdx;
    newAtlas->cornerParam[c] = rootParam;
  }

  // Evaluate every geometric vertex once on its root patch (evaluate first,
  // then apply the accumulated affine frame). Corners sharing a geometric
  // vertex keep their own patch identity and parameters even across a seam.
  const int numVert = static_cast<int>(vertPos_.size());
  std::vector<int> cornerOfVert(numVert, -1);
  for (size_t c = 0; c < numCorner; ++c) {
    const int vert = halfedge_.Start(static_cast<int>(c));
    if (cornerOfVert[vert] < 0) cornerOfVert[vert] = static_cast<int>(c);
  }
  for (int vert = 0; vert < numVert; ++vert) {
    const int c = cornerOfVert[vert];
    if (c < 0) continue;
    const RefinementPatch& patch =
        newAtlas->patches[newAtlas->cornerPatch[c]];
    const vec3 root = patch.EvaluateRoot(newAtlas->cornerParam[c]);
    vertPos_[vert] = newAtlas->frame * vec4(root, 1.0);
  }

  // Replace the shared atlas with this fork's composed one before sorting,
  // which reorders the per-face lineage alongside the halfedges.
  refinementAtlas_ = std::move(newAtlas);

  SetFaceAndVertNormals();
  CalculateBBox();
  SortGeometry(ctx);
  meshRelation_.originalID = -1;
}

std::vector<RefinementCorner> Manifold::Impl::GetRefinementCorners() const {
  std::vector<RefinementCorner> out;
  if (!refinementAtlas_) return out;
  const RefinementAtlas& atlas = *refinementAtlas_;
  const size_t numTri = NumTri();
  const size_t expected = 3 * numTri;
  DEBUG_ASSERT(atlas.cornerPatch.size() == expected, logicErr,
               "Refinement atlas corner map out of sync with mesh faces");

  // GetMeshGL64() reorders faces by triRef (unless this is an original); emit
  // the map in that same order so entry 3*tri+i corresponds exactly to the
  // triVerts corner the caller receives. This mirrors GetMeshGLImpl().
  std::vector<int> triNew2Old(numTri);
  std::iota(triNew2Old.begin(), triNew2Old.end(), 0);
  const bool isOriginal = meshRelation_.originalID >= 0;
  const VecView<const TriRef> triRef = meshRelation_.triRef;
  if (!isOriginal && triRef.size() == numTri) {
    std::stable_sort(triNew2Old.begin(), triNew2Old.end(),
                     [triRef](int a, int b) {
                       return triRef[a].originalID == triRef[b].originalID
                                  ? triRef[a].meshID < triRef[b].meshID
                                  : triRef[a].originalID <
                                        triRef[b].originalID;
                     });
  }

  out.reserve(expected);
  for (const int oldTri : triNew2Old) {
    for (int i = 0; i < 3; ++i) {
      const size_t c = 3 * static_cast<size_t>(oldTri) + i;
      const RefinementPatch& patch = atlas.patches[atlas.cornerPatch[c]];
      RefinementCorner corner;
      corner.sourceFace = patch.sourceFace;
      corner.quad = patch.quad;
      corner.coordinates = atlas.cornerParam[c];
      for (int k = 0; k < 4; ++k) {
        DEBUG_ASSERT(std::isfinite(corner.coordinates[k]), logicErr,
                     "Refinement atlas: non-finite root parameter");
      }
      out.push_back(corner);
    }
  }
  return out;
}

size_t Manifold::Impl::RefinementSourceFaceCount() const {
  return refinementAtlas_ ? refinementAtlas_->SourceFaceCount() : 0;
}

}  // namespace manifold

// ---------------------------------------------------------------------------
// Public Manifold entry points.
// ---------------------------------------------------------------------------
namespace manifold {

Manifold Manifold::RefinePreservingSurface(int n) const {
  if (n < 1 || n > 16) throw std::invalid_argument(
      "RefinePreservingSurface: n must be between 1 and 16");
  auto ctx = AtomicLoadShared(&ctx_);
  auto leafImpl = GetCsgLeafNode(ctx.get()).GetImpl();
  if (leafImpl->status_ != Error::NoError)
    return PropagateStatus(leafImpl->status_);
  auto pImpl = std::make_shared<Impl>(*leafImpl);
  pImpl->RefinePreservingSurface(n, ctx.get());
  return Manifold(std::make_shared<CsgLeafNode>(pImpl));
}

size_t Manifold::RefinementSourceFaceCount() const {
  return GetCsgLeafNode().GetImpl()->RefinementSourceFaceCount();
}

std::vector<RefinementCorner> Manifold::GetRefinementCorners() const {
  return GetCsgLeafNode().GetImpl()->GetRefinementCorners();
}

}  // namespace manifold
