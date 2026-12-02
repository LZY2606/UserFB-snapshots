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

// Checks for RefinePreservingSurface / the refinement atlas. Registered with
// the task driver in three groups (composition, lineage, boundaries); this
// file defines no main().

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "manifold/manifold.h"
#include "manifold/refinement_atlas.h"
#include "task_support/check.h"
#include "task_support/finite.h"

using namespace manifold;

namespace {

constexpr double kTol = 1e-9;

void CheckFinite3(vec3 v, const char* field) {
  task_finite(v.x, field);
  task_finite(v.y, field);
  task_finite(v.z, field);
}

void CheckFinite4(vec4 v, const char* field) {
  for (int k = 0; k < 4; ++k) task_finite(v[k], field);
}

vec3 MeshVert(const MeshGL64& mesh, uint64_t idx) {
  return vec3(mesh.vertProperties[idx * mesh.numProp],
              mesh.vertProperties[idx * mesh.numProp + 1],
              mesh.vertProperties[idx * mesh.numProp + 2]);
}

double NearestDistance(const std::vector<vec3>& points, vec3 p) {
  double best = std::numeric_limits<double>::infinity();
  for (vec3 q : points) best = std::min(best, la::length(q - p));
  return best;
}

// Every output corner must line up with the actual GetMeshGL64() triVerts
// corner order and carry finite, in-range root parameters.
int CheckMapAligned(const Manifold& m) {
  MeshGL64 mesh = m.GetMeshGL64();
  std::vector<RefinementCorner> map = m.GetRefinementCorners();
  TASK_CHECK(map.size() == size_t(3 * mesh.NumTri()));
  TASK_CHECK(map.size() == 3 * m.NumTri());
  for (size_t i = 0; i < map.size(); ++i) {
    TASK_CHECK(map[i].sourceFace >= 0);
    CheckFinite4(map[i].coordinates, "corner coordinate");
    vec3 pos = MeshVert(mesh, mesh.triVerts[i]);
    CheckFinite3(pos, "corner position");
    if (map[i].quad) {
      TASK_CHECK(map[i].coordinates.z == 0.0);
      TASK_CHECK(map[i].coordinates.w == 0.0);
      TASK_CHECK(map[i].coordinates.x >= -kTol &&
                 map[i].coordinates.x <= 1.0 + kTol);
      TASK_CHECK(map[i].coordinates.y >= -kTol &&
                 map[i].coordinates.y <= 1.0 + kTol);
    } else {
      double sum = 0;
      for (int k = 0; k < 3; ++k) {
        TASK_CHECK(map[i].coordinates[k] >= -kTol &&
                   map[i].coordinates[k] <= 1.0 + kTol);
        sum += map[i].coordinates[k];
      }
      TASK_CHECK(map[i].coordinates.w == 0.0);
      task_close(sum, 1.0, 1e-12, "tri barycentric sum");
    }
  }
  return 0;
}

std::vector<vec3> VertexSet(const MeshGL64& mesh) {
  std::vector<vec3> out;
  for (uint64_t v = 0; v < mesh.NumVert(); ++v) out.push_back(MeshVert(mesh, v));
  return out;
}

// Independent reference for a faceted (linear) root mesh: evaluate each
// refined corner directly from the original triangle's three positions using
// the barycentric root parameters reported by the atlas.
int LinearTriangleReference() {
  Manifold root = Manifold::Cube(vec3(1.0), true);  // no tangents: linear
  TASK_CHECK(root.Status() == Manifold::Error::NoError);
  MeshGL64 rootMesh = root.GetMeshGL64();
  TASK_CHECK(root.RefinementSourceFaceCount() == 0);

  // n == 1 establishes sources without touching geometry.
  Manifold seeded = root.RefinePreservingSurface(1);
  TASK_CHECK(seeded.RefinementSourceFaceCount() == root.NumTri());
  MeshGL64 seededMesh = seeded.GetMeshGL64();
  TASK_CHECK(seededMesh.vertProperties == rootMesh.vertProperties);
  TASK_CHECK(seededMesh.triVerts == rootMesh.triVerts);

  // Two further rounds; every corner is checked against an independent
  // barycentric evaluation of the original linear triangle.
  Manifold refined =
      seeded.RefinePreservingSurface(2).RefinePreservingSurface(2);
  MeshGL64 mesh = refined.GetMeshGL64();
  std::vector<RefinementCorner> map = refined.GetRefinementCorners();
  TASK_CHECK(map.size() == 3 * refined.NumTri());
  TASK_CHECK(refined.RefinementSourceFaceCount() == root.NumTri());
  for (size_t i = 0; i < map.size(); ++i) {
    TASK_CHECK(!map[i].quad);
    const uint64_t src = static_cast<uint64_t>(map[i].sourceFace);
    vec3 c[3];
    for (int k = 0; k < 3; ++k)
      c[k] = MeshVert(rootMesh, rootMesh.triVerts[3 * src + k]);
    vec3 expected = map[i].coordinates.x * c[0] +
                    map[i].coordinates.y * c[1] +
                    map[i].coordinates.z * c[2];
    vec3 actual = MeshVert(mesh, mesh.triVerts[i]);
    for (int k = 0; k < 3; ++k)
      task_close(actual[k], expected[k], kTol, "linear root evaluation");
  }
  return 0;
}

// Smooth triangle patches: repeated rounds must keep producing points on the
// original smooth surface used by the legacy single-pass Refine.
int SmoothTriangleSurface() {
  Manifold root = Manifold::Tetrahedron()
                      .CalculateNormals(0, 180)
                      .SmoothByNormals();
  // Two rounds of two splits == four splits per original edge.
  Manifold composed = root.RefinePreservingSurface(2)
                          .RefinePreservingSurface(2);
  Manifold singlePass = root.Refine(4);  // independent legacy formula path
  TASK_CHECK(composed.NumTri() == singlePass.NumTri());
  std::vector<vec3> expected = VertexSet(singlePass.GetMeshGL64());
  MeshGL64 actual = composed.GetMeshGL64();
  for (uint64_t v = 0; v < actual.NumVert(); ++v) {
    TASK_CHECK(NearestDistance(expected, MeshVert(actual, v)) <= kTol);
  }
  TASK_CHECK(CheckMapAligned(composed) == 0);
  return 0;
}

// Interior-marked quad patches mixed with triangle patches.
int QuadPatches() {
  // A 30-degree sharp threshold leaves each planar cube face smooth, so
  // SmoothByNormals marks the two triangles of every face as an interior quad.
  Manifold root =
      Manifold::Cube(vec3(1.0), true).CalculateNormals(0, 30.0).SmoothByNormals();
  Manifold seeded = root.RefinePreservingSurface(1);
  std::vector<RefinementCorner> seedMap = seeded.GetRefinementCorners();
  int quadCorners = 0;
  std::vector<int> quadSources;
  for (const RefinementCorner& c : seedMap) {
    if (c.quad) {
      ++quadCorners;
      quadSources.push_back(c.sourceFace);
    }
  }
  TASK_CHECK(quadCorners > 0);  // planar cube faces get marked as quads
  // The two triangles of one quad share one (lower) source face number.
  std::sort(quadSources.begin(), quadSources.end());
  quadSources.erase(std::unique(quadSources.begin(), quadSources.end()),
                    quadSources.end());
  TASK_CHECK(!quadSources.empty());

  Manifold refined = seeded.RefinePreservingSurface(3);
  TASK_CHECK(CheckMapAligned(refined) == 0);
  // Quad refinement must match the legacy quad-aware subdivision surface.
  Manifold legacy = root.Refine(3);
  std::vector<vec3> expected = VertexSet(legacy.GetMeshGL64());
  MeshGL64 actual = refined.GetMeshGL64();
  TASK_CHECK(actual.NumTri() == legacy.NumTri());
  for (uint64_t v = 0; v < actual.NumVert(); ++v) {
    TASK_CHECK(NearestDistance(expected, MeshVert(actual, v)) <= kTol);
  }
  // Source count is the distinct root patch count and never grows.
  TASK_CHECK(refined.RefinementSourceFaceCount() ==
             seeded.RefinementSourceFaceCount());
  return 0;
}

// Sharp edges keep a real two-sided property seam; shared geometric points do
// not collapse the patch identities or the differing property rows.
int SharpEdgePropertySeam() {
  Manifold root =
      Manifold::Cube(vec3(1.0), true).CalculateNormals(0, 20.0).SmoothByNormals();
  Manifold refined = root.RefinePreservingSurface(2).RefinePreservingSurface(1);
  MeshGL64 mesh = refined.GetMeshGL64();
  TASK_CHECK(!mesh.mergeFromVert.empty());  // duplicated seam property verts

  // A merged pair must carry distinct normals on the two sides of the seam.
  bool foundDistinct = false;
  for (size_t k = 0; k < mesh.mergeFromVert.size(); ++k) {
    vec3 a = MeshVert(mesh, mesh.mergeFromVert[k]);
    vec3 b = MeshVert(mesh, mesh.mergeToVert[k]);
    TASK_CHECK(la::length(a - b) <= kTol);  // same geometric point
    vec3 na(mesh.vertProperties[mesh.mergeFromVert[k] * mesh.numProp + 3],
            mesh.vertProperties[mesh.mergeFromVert[k] * mesh.numProp + 4],
            mesh.vertProperties[mesh.mergeFromVert[k] * mesh.numProp + 5]);
    vec3 nb(mesh.vertProperties[mesh.mergeToVert[k] * mesh.numProp + 3],
            mesh.vertProperties[mesh.mergeToVert[k] * mesh.numProp + 4],
            mesh.vertProperties[mesh.mergeToVert[k] * mesh.numProp + 5]);
    if (la::length(na - nb) > 1e-6) foundDistinct = true;
  }
  TASK_CHECK(foundDistinct);

  // Corners at one geometric position can name different root patches (one per
  // adjacent face): identity is per corner, not averaged per point.
  std::vector<RefinementCorner> map = refined.GetRefinementCorners();
  bool distinctPatches = false;
  for (size_t i = 0; i < map.size() && !distinctPatches; ++i) {
    vec3 pi = MeshVert(mesh, mesh.triVerts[i]);
    for (size_t j = i + 1; j < map.size(); ++j) {
      vec3 pj = MeshVert(mesh, mesh.triVerts[j]);
      if (la::length(pi - pj) <= kTol &&
          map[i].sourceFace != map[j].sourceFace) {
        distinctPatches = true;
        break;
      }
    }
  }
  TASK_CHECK(distinctPatches);
  return 0;
}

// Forks with interleaved affine transforms: evaluate the original patch first,
// then transform; branches must not pollute each other or the parent.
int ForksAndTransforms() {
  Manifold root = Manifold::Tetrahedron()
                      .CalculateNormals(0, 180)
                      .SmoothByNormals()
                      .RefinePreservingSurface(2);
  const size_t sources = root.RefinementSourceFaceCount();

  Manifold branchA = root.Translate(vec3(1.0, -2.0, 0.5))
                         .Rotate(12.0, 34.0, -57.0)
                         .Scale(vec3(2.0, 0.5, 3.0))
                         .RefinePreservingSurface(2);
  // Counterpart pipeline: finish refining first, apply the same transforms in
  // the same order afterwards. The vertex sets must coincide
  // (evaluate-then-transform).
  Manifold counterpart = root.RefinePreservingSurface(2)
                             .Translate(vec3(1.0, -2.0, 0.5))
                             .Rotate(12.0, 34.0, -57.0)
                             .Scale(vec3(2.0, 0.5, 3.0));
  TASK_CHECK(branchA.RefinementSourceFaceCount() == sources);
  std::vector<vec3> expected = VertexSet(counterpart.GetMeshGL64());
  MeshGL64 actual = branchA.GetMeshGL64();
  TASK_CHECK(actual.NumTri() == counterpart.NumTri());
  for (uint64_t v = 0; v < actual.NumVert(); ++v) {
    TASK_CHECK(NearestDistance(expected, MeshVert(actual, v)) <= kTol);
  }

  // Mirror reverses winding; lineage count and the reflected point set survive.
  Manifold mirrored = root.Mirror(vec3(1.0, 0.0, 0.0))
                          .RefinePreservingSurface(2);
  Manifold mirrorRef = root.RefinePreservingSurface(2)
                           .Mirror(vec3(1.0, 0.0, 0.0));
  TASK_CHECK(mirrored.RefinementSourceFaceCount() == sources);
  TASK_CHECK(mirrored.NumTri() == mirrorRef.NumTri());
  std::vector<vec3> mirrorPts = VertexSet(mirrorRef.GetMeshGL64());
  MeshGL64 mirrorMesh = mirrored.GetMeshGL64();
  for (uint64_t v = 0; v < mirrorMesh.NumVert(); ++v) {
    TASK_CHECK(NearestDistance(mirrorPts, MeshVert(mirrorMesh, v)) <= kTol);
  }

  // The parent and a pre-fork snapshot are untouched by the branches.
  TASK_CHECK(root.RefinementSourceFaceCount() == sources);
  std::vector<RefinementCorner> snapshot = root.GetRefinementCorners();
  TASK_CHECK(!snapshot.empty());
  Manifold untouched = root.RefinePreservingSurface(1);
  TASK_CHECK(untouched.GetRefinementCorners() == snapshot);
  return 0;
}

// n outside [1, 16] throws and leaves the input unchanged.
int BadArguments() {
  Manifold root = Manifold::Cube(vec3(1.0), true)
                      .RefinePreservingSurface(2);
  const size_t numTri = root.NumTri();
  const size_t sources = root.RefinementSourceFaceCount();
  for (const int bad : {0, -1, 17, 100}) {
    bool threw = false;
    try {
      (void)root.RefinePreservingSurface(bad);
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    TASK_CHECK(threw);
  }
  TASK_CHECK(root.NumTri() == numTri);
  TASK_CHECK(root.RefinementSourceFaceCount() == sources);

  // Empty meshes are valid and simply hold no atlas.
  Manifold empty;
  TASK_CHECK(empty.Status() == Manifold::Error::NoError);
  Manifold emptyRefined = empty.RefinePreservingSurface(3);
  TASK_CHECK(emptyRefined.IsEmpty());
  TASK_CHECK(emptyRefined.RefinementSourceFaceCount() == 0);
  TASK_CHECK(emptyRefined.GetRefinementCorners().empty());

  // An error source keeps its error and never builds an atlas.
  MeshGL64 bad;
  bad.numProp = 3;
  bad.vertProperties = {0, 0, 0};
  bad.triVerts = {0, 0, 0};
  Manifold invalid(bad);
  TASK_CHECK(invalid.Status() != Manifold::Error::NoError);
  Manifold invalidOut = invalid.RefinePreservingSurface(2);
  TASK_CHECK(invalidOut.Status() == invalid.Status());
  TASK_CHECK(invalidOut.RefinementSourceFaceCount() == 0);
  return 0;
}

// All documented terminal entries drop the atlas, including ones that leave
// the geometry alone; afterwards it can be re-established, and earlier
// snapshots stay valid.
int TerminalBoundaries() {
  Manifold root = Manifold::Tetrahedron()
                      .CalculateNormals(0, 180)
                      .SmoothByNormals()
                      .RefinePreservingSurface(2);
  std::vector<RefinementCorner> snapshot = root.GetRefinementCorners();
  const size_t sources = root.RefinementSourceFaceCount();
  TASK_CHECK(sources > 0);

  // Legacy Refine family, including the geometric no-op Refine(1).
  TASK_CHECK(root.Refine(1).RefinementSourceFaceCount() == 0);
  TASK_CHECK(root.Refine(2).GetRefinementCorners().empty());
  TASK_CHECK(root.RefineToLength(10.0).RefinementSourceFaceCount() == 0);
  TASK_CHECK(root.RefineToTolerance(0.5).RefinementSourceFaceCount() == 0);

  // Non-affine warps, including an identity warp that changes nothing.
  TASK_CHECK(root.Warp([](vec3&) {}).RefinementSourceFaceCount() == 0);
  TASK_CHECK(root.WarpBatch([](VecView<vec3>) {})
                  .RefinementSourceFaceCount() == 0);

  // Simplify and SmoothByNormals terminate even when geometry is untouched.
  TASK_CHECK(root.Simplify(0.0).RefinementSourceFaceCount() == 0);
  TASK_CHECK(root.SmoothByNormals().RefinementSourceFaceCount() == 0);

  // Boolean terminates, including a union with a disjoint solid.
  Manifold distant = Manifold::Cube(vec3(0.2), true).Translate(vec3(5, 5, 5));
  TASK_CHECK((root + distant).RefinementSourceFaceCount() == 0);
  TASK_CHECK(Manifold::BatchBoolean({root, distant}, OpType::Add)
                  .RefinementSourceFaceCount() == 0);

  // A GetMeshGL64 round trip never restores the lineage.
  Manifold rebuilt(root.GetMeshGL64());
  TASK_CHECK(rebuilt.RefinementSourceFaceCount() == 0);

  // Re-establishing on a terminal result starts a fresh atlas, and the old
  // snapshot remains a valid independent value.
  Manifold reSeeded = root.Refine(1).RefinePreservingSurface(1);
  TASK_CHECK(reSeeded.RefinementSourceFaceCount() > 0);
  TASK_CHECK(reSeeded.NumTri() == root.NumTri());
  TASK_CHECK(root.GetRefinementCorners() == snapshot);
  TASK_CHECK(root.RefinementSourceFaceCount() == sources);
  return 0;
}

// Two branches interleaved with terminal ops: a terminated branch cannot strip
// the atlas held by its sibling or the parent.
int InterleavedBranches() {
  Manifold root = Manifold::Cube(vec3(1.0), true)
                      .CalculateNormals(0, 180)
                      .SmoothByNormals()
                      .RefinePreservingSurface(2);
  const size_t sources = root.RefinementSourceFaceCount();

  Manifold kept = root.Translate(vec3(0.25, 0, 0))
                      .RefinePreservingSurface(2);
  Manifold terminated = root.Warp([](vec3&) {});
  Manifold forkedAgain =
      kept.Scale(vec3(1.0, 2.0, 1.0)).RefinePreservingSurface(1);

  TASK_CHECK(terminated.RefinementSourceFaceCount() == 0);
  TASK_CHECK(kept.RefinementSourceFaceCount() == sources);
  TASK_CHECK(forkedAgain.RefinementSourceFaceCount() == sources);
  TASK_CHECK(root.RefinementSourceFaceCount() == sources);
  TASK_CHECK(CheckMapAligned(forkedAgain) == 0);
  return 0;
}

// Reads the OBJ produced by examples/refinement_atlas.cpp and checks face
// counts, index bounds and that its positions match an independently rebuilt
// run of the example's exported branch sampled on the root patches.
int ExampleObjLineage() {
  std::ifstream file(".task-build/example.obj");
  TASK_CHECK(file.good());
  std::vector<vec3> positions;
  std::vector<std::array<uint64_t, 3>> faces;
  std::string line;
  while (std::getline(file, line)) {
    std::istringstream ss(line);
    std::string tag;
    ss >> tag;
    if (tag == "v") {
      double x, y, z;
      ss >> x >> y >> z;
      task_finite(x, "obj v");
      task_finite(y, "obj v");
      task_finite(z, "obj v");
      positions.push_back(vec3(x, y, z));
    } else if (tag == "f") {
      std::array<uint64_t, 3> face{};
      ss >> face[0] >> face[1] >> face[2];
      faces.push_back(face);
    }
  }
  TASK_CHECK(!positions.empty());
  TASK_CHECK(!faces.empty());

  // Independently rebuild the exported branch of the example.
  Manifold cube = Manifold::Cube(vec3(1.0), true);
  Manifold sphere =
      Manifold::Sphere(0.35, 16).Translate(vec3(1.6, 0.0, 0.0));
  Manifold model =
      (cube + sphere).CalculateNormals(0, 30.0).SmoothByNormals();
  Manifold refined = model.RefinePreservingSurface(3)
                         .RefinePreservingSurface(2)
                         .RefinePreservingSurface(2);
  Manifold branchA = refined.Scale(vec3(2.0, 1.0, 1.5))
                         .Rotate(0.0, 35.0, 0.0)
                         .RefinePreservingSurface(2);
  TASK_CHECK(branchA.RefinementSourceFaceCount() > 0);
  MeshGL64 expected = branchA.GetMeshGL64();
  TASK_CHECK(faces.size() == expected.NumTri());

  std::vector<vec3> expectedPts = VertexSet(expected);
  for (vec3 p : positions) {
    TASK_CHECK(NearestDistance(expectedPts, p) <= kTol);
  }
  for (const auto& face : faces) {
    for (uint64_t idx : face) TASK_CHECK(idx >= 1 && idx <= positions.size());
  }
  return 0;
}

// CalculateNormals / SetProperties keep the geometric atlas while properties
// keep following their existing behavior.
int PropertyOpsKeepAtlas() {
  Manifold root = Manifold::Tetrahedron()
                      .CalculateNormals(0, 180)
                      .SmoothByNormals()
                      .RefinePreservingSurface(2)
                      .RefinePreservingSurface(1);
  const size_t sources = root.RefinementSourceFaceCount();
  std::vector<RefinementCorner> before = root.GetRefinementCorners();
  TASK_CHECK(sources > 0);

  Manifold renormalized = root.CalculateNormals(0, 30.0);
  TASK_CHECK(renormalized.RefinementSourceFaceCount() == sources);
  TASK_CHECK(renormalized.GetRefinementCorners() == before);
  TASK_CHECK(renormalized.NumTri() == root.NumTri());

  // Replace the property channels; geometry and lineage are untouched.
  Manifold repropped = root.SetProperties(
      1, [](double* newProp, vec3 position, const double*) {
        newProp[0] = position.x + 2.0 * position.y;
      });
  TASK_CHECK(repropped.RefinementSourceFaceCount() == sources);
  TASK_CHECK(repropped.GetRefinementCorners() == before);
  TASK_CHECK(repropped.NumProp() == 1);
  MeshGL64 mesh = repropped.GetMeshGL64();
  for (uint64_t v = 0; v < mesh.NumVert(); ++v) {
    vec3 p = MeshVert(mesh, v);
    task_close(mesh.vertProperties[v * mesh.numProp + 3],
               p.x + 2.0 * p.y, kTol, "set property value");
  }

  // Further refinement still evaluates the original patches.
  Manifold again = renormalized.RefinePreservingSurface(2);
  TASK_CHECK(again.RefinementSourceFaceCount() == sources);
  TASK_CHECK(CheckMapAligned(again) == 0);
  return 0;
}

}  // namespace

// driver.c is compiled as C++ (see task_support/CMakeLists.txt), so these use
// C++ linkage to match the extern declarations in task_support/check.h.
const struct task_case task_cases[] = {
    {"composition", "linear_triangle_reference", LinearTriangleReference},
    {"composition", "smooth_triangle_surface", SmoothTriangleSurface},
    {"composition", "quad_patches", QuadPatches},
    {"composition", "sharp_edge_property_seam", SharpEdgePropertySeam},
    {"composition", "forks_and_transforms", ForksAndTransforms},
    {"composition", "property_ops_keep_atlas", PropertyOpsKeepAtlas},
    {"composition", "bad_arguments", BadArguments},
    {"lineage", "map_alignment_rounds",
     []() -> int {
       Manifold m = Manifold::Sphere(1, 12)
                        .CalculateNormals(0, 180)
                        .SmoothByNormals()
                        .RefinePreservingSurface(2)
                        .RefinePreservingSurface(2)
                        .RefinePreservingSurface(1);
       TASK_CHECK(CheckMapAligned(m) == 0);
       TASK_CHECK(m.RefinementSourceFaceCount() > 0);
       return 0;
     }},
    {"lineage", "example_obj", ExampleObjLineage},
    {"boundaries", "terminal_entries", TerminalBoundaries},
    {"boundaries", "interleaved_branches", InterleavedBranches},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
