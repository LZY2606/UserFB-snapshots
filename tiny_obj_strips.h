// tiny_obj_strips.h
//
// Strip output adapter for tinyobjloader.
//
// The demo renderer consumes indexed triangle strips with primitive restart
// (a restart index of UINT32_MAX ends a strip). Given the already-triangulated
// shapes and attrib arrays produced by tinyobj::ObjReader, this adapter:
//
//   * builds a render vertex table where only an identical
//     (position, texcoord, normal) triple is a single vertex. A missing
//     attribute (-1) is a distinct identity, so joining corners that lack a
//     texcoord or a normal never merges them with corners that have one.
//   * never lets a strip cross a shape or a material boundary;
//   * extends a strip only across an edge shared by exactly two compatible
//     triangles within the same shape. An edge shared by three or more faces
//     (counted by position index) is deliberately broken;
//   * preserves the winding of the source triangles, emitting restart indices
//     between strips;
//   * reports, for every triangle actually drawn, its source shape and the
//     zero-based index of the original OBJ `f` record it came from.
//
// The ordering is deterministic for a fixed input.

#ifndef TINY_OBJ_STRIPS_H_
#define TINY_OBJ_STRIPS_H_

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "tiny_obj_loader.h"

namespace tinyobj {

/// The primitive restart index that terminates a strip.
constexpr uint32_t kStripRestart = std::numeric_limits<uint32_t>::max();

/// Result of build_strips().
struct StripMesh {
  /// Index buffer with primitive restart markers. Each run of three or more
  /// indices separated by kStripRestart is one triangle strip.
  std::vector<uint32_t> indices;

  /// Render vertex table referenced by `indices`.
  std::vector<index_t> vertices;

  /// For each triangle actually drawn, its source shape index and the
  /// zero-based index of the original `f` record within that shape. Entries
  /// appear in the order the triangles are drawn.
  std::vector<std::pair<uint32_t, uint32_t>> source_faces;

  void clear() {
    indices.clear();
    vertices.clear();
    source_faces.clear();
  }
};

/// Build triangle strips from already-triangulated shapes.
///
/// A render vertex is the index_t triple (position, texcoord, normal). The -1
/// sentinel for a missing attribute is part of the identity, so a corner
/// without a texcoord or normal never merges with a corner that has one.
///
/// The zero-based `f` record provenance defaults to the per-shape face index
/// when mesh.source_face_ids is absent or too short.
///
/// Returns false without modifying `out` on:
///   * any face that is not a triangle (input was not triangulated);
///   * a face whose corner repeats or contains a zero-area triangle;
///   * a vertex/normal/texcoord index that cannot be expressed as the
///     corresponding array index (negative or out of range).
///
/// On failure `out` is left untouched.
bool build_strips(const attrib_t &attrib, const std::vector<shape_t> &shapes,
                  StripMesh &out);

/// Same as the three-argument overload, additionally describing the first
/// problem found in `*err` (shape/face/corner location included).
bool build_strips(const attrib_t &attrib, const std::vector<shape_t> &shapes,
                  StripMesh &out, std::string *err);

}  // namespace tinyobj

#endif  // TINY_OBJ_STRIPS_H_
