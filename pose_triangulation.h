#ifndef POSE_TRIANGULATION_H_
#define POSE_TRIANGULATION_H_

// Offline shared triangulation for pose-deforming OBJ polygons.
//
// The renderer interpolates vertex positions across several animation frames
// while every frame keeps the same OBJ vertex numbering.  TinyObjLoader's
// built-in triangulation looks at the current contour only, so a concave
// corner changing side between exported frames can make two frames pick
// different internal diagonals.  This module adds an offline option on top
// of a polygon-preserving load (`tinyobj::ObjReaderConfig::triangulate =
// false`): given that load and two or more frames of vertex positions, it
// finds ONE triangulation topology (one set of corner-to-corner diagonals)
// that is geometrically valid in every frame and carries the original
// position/texcoord/normal index triples, material id and smoothing group
// of every polygon corner into the emitted triangles.
//
// The per-face optimization is an exact bottleneck DP over the interval
// decomposition of the polygon: among all triangulations feasible in every
// frame it maximizes the minimum normalized triangle area
//     min over frames f and triangles t of
//         area(t in frame f) / area(original polygon in frame f)
// (normalized by the original face area of that frame).  Ties are broken
// deterministically by the lexicographically smallest sequence of diagonals
// sorted by their original corner numbers (each diagonal canonicalized as
// (min(corner), max(corner)) and the list sorted lexicographically).
//
// Validity of a candidate triangle in a frame is decided in 3D against the
// frame's own polygon area vector (Newell sum of cross products), which is
// equivalent to choosing a projection direction independently for every
// frame while keeping the directed order of the original corners:
//   * the triangle area must be non-zero;
//   * its oriented area vector must agree with the polygon's own winding
//     (no flipped triangle).
// For a combinatorial triangulation of a simple polygon whose emitted
// triangles all keep the cyclic corner order, these two conditions on every
// triangle are necessary and sufficient for the straight-line realization
// to cover the whole polygon exactly once (no overlap, no gap).

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "tiny_obj_loader.h"

namespace pose_tri {

// One deformed vertex frame.  Flat xyz array with three `double` values per
// OBJ vertex, indexed exactly like `tinyobj::attrib_t::vertices`
// (`frame[3 * vertex_index + c]`).  All frames and the polygon-preserving
// load share the same vertex numbering.
using PoseFrame = std::vector<double>;

// Tunables for the geometric validity tests.
struct PoseTriOptions {
  // A triangle is treated as zero-area in a frame when its cross-product
  // magnitude is <= area_epsilon_rel * |polygon area vector| (the polygon
  // area vector has magnitude 2 * face area).
  double area_epsilon_rel = 1e-12;

  // Absolute floor (in squared-area / cross-product units) for the same
  // zero-area test, mainly for coordinates near the origin.
  double area_epsilon_abs = 1e-24;
};

// One emitted triangle.  `corner[0..2]` are slots in the original polygon
// corner list (the `index_t` block of the source face, in OBJ face order),
// always stored in the original directed cyclic order.  `index[0..2]` are
// the exact per-corner index triples copied from the loaded mesh
// (vertex_index / texcoord_index / normal_index; -1 when absent).
struct PoseTriangle {
  int corner[3] = {-1, -1, -1};
  tinyobj::index_t index[3];
};

// The shared triangulation found for one original polygon face.
struct PoseFaceSolution {
  int shape_index = -1;       // 0-based index in ObjReader::GetShapes()
  int face_index = -1;        // 0-based ordinal of the polygon in shape.mesh
  int corner_count = 0;       // original polygon vertex count n (>= 3)
  int material_id = -1;       // copied from shape.mesh.material_ids[face]
  unsigned int smoothing_group = 0;  // copied from smoothing_group_ids[face]

  // Exactly corner_count - 2 triangles, each carrying the source corner
  // index triples.
  std::vector<PoseTriangle> triangles;

  // The n-3 shared diagonals as canonical (small corner, large corner)
  // pairs, sorted lexicographically -- the deterministic tie-break key.
  std::vector<std::pair<int, int>> diagonals;

  // The attained objective value: max over shared triangulations of the
  // minimum normalized triangle area across all frames and triangles.
  double bottleneck = 0.0;
};

// Result of a whole-reader build.  When `ok` is true `faces` contains one
// solution per polygon face in (shape, face) order.  When no common
// triangulation exists (or the input is unusable), `ok` is false and
// `shape_index` / `face_index` identify the first offending polygon
// (-1 when the failure is argument-level, e.g. fewer than two frames).
struct PoseReport {
  bool ok = false;
  int shape_index = -1;
  int face_index = -1;
  std::string shape_name;
  std::string error;
  std::vector<PoseFaceSolution> faces;
};

// Convert the loader's vertex array (float or double depending on
// TINYOBJLOADER_USE_DOUBLE) into a double-precision PoseFrame.
PoseFrame MakeFrameFromAttrib(const tinyobj::attrib_t &attrib);

// Run the shared triangulation solver over every polygon face of `reader`.
// The reader and all frames are only read; no input is modified.  On success
// `report->ok` is true and `report->faces` is fully populated.  On failure
// `report->ok` is false and the offending shape/face numbers are reported.
// Returns `report->ok`.
bool BuildSharedPoseTriangulation(const tinyobj::ObjReader &reader,
                                  const std::vector<PoseFrame> &frames,
                                  PoseReport *report,
                                  const PoseTriOptions &options = PoseTriOptions());

// Build a deep copy of `reader.GetShapes()` in which every polygon face is
// replaced by its shared triangles.  Each new triangle gets num_face_vertices
// == 3 and the source face's material id and smoothing group on every
// emitted triangle; the corner position/texcoord/normal index triples are
// carried one-to-one.  Other shape data (names, lines, points) is copied.
// Only call with a successful `report` produced by
// BuildSharedPoseTriangulation for the same reader/frames.
std::vector<tinyobj::shape_t> BuildTriangulatedShapes(
    const tinyobj::ObjReader &reader, const PoseReport &report);

// One-shot convenience: solves and, only on success, assigns
// `*out_shapes` via BuildTriangulatedShapes.  On failure `*out_shapes` is
// left completely untouched (the caller's existing output stays as it was)
// and `report` carries the shape/face numbers.  Returns true on success.
bool ApplySharedPoseTriangulation(const tinyobj::ObjReader &reader,
                                 const std::vector<PoseFrame> &frames,
                                 std::vector<tinyobj::shape_t> *out_shapes,
                                 PoseReport *report,
                                 const PoseTriOptions &options = PoseTriOptions());

// Independent invariant check for a built report against every frame:
// per-frame independent projection (dominant plane axis of that frame's
// polygon normal) with directed-order preservation, non-zero areas,
// orientation agreement, exact area coverage and pairwise interior
// non-overlap.  Returns true only when every face satisfies every invariant
// in every frame.  When `detail` is non-null it receives the first failure
// description.
bool ValidatePoseSolution(const tinyobj::ObjReader &reader,
                          const std::vector<PoseFrame> &frames,
                          const PoseReport &report,
                          const PoseTriOptions &options = PoseTriOptions(),
                          std::string *detail = nullptr);

}  // namespace pose_tri

#endif  // POSE_TRIANGULATION_H_
