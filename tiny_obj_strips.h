#ifndef TINY_OBJ_STRIPS_H_
#define TINY_OBJ_STRIPS_H_

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "tiny_obj_loader.h"

namespace tinyobj {

// Primitive restart index. Every occurrence in StripMesh::indices explicitly
// ends the current triangle strip; the following entries start a new one.
// It is therefore not a valid vertex table index.
const uint32_t kStripRestartIndex = UINT32_MAX;

// Renderable mesh expressed as restart-delimited triangle strips.
struct StripMesh {
  // Strip indices into `vertices`. kStripRestartIndex separates strips;
  // there is no leading or trailing restart marker.
  std::vector<uint32_t> indices;

  // Deduplicated render vertices, one per distinct
  // (position, texcoord, normal) triple. A -1 attribute index is an identity
  // of its own, so corners missing textures/normals are never merged with
  // attributed corners sharing the same position.
  std::vector<index_t> vertices;

  // One entry per actually drawn triangle, in draw order. Each pair is
  // (source shape index, zero-based id of the original OBJ `f` record inside
  // that shape). Every triangle produced by triangulating one n-gon carries
  // the same face id.
  std::vector<std::pair<uint32_t, uint32_t> > source_faces;
};

// Build restart-delimited triangle strips from already-triangulated ObjReader
// output.
//
// Strips never cross shape or material boundaries. A shared edge extends a
// strip only when it is used by exactly two compatible triangles within one
// shape: edges shared by three or more faces (counted by position index) force
// a break, and the two edge corners must be identical render vertices (same
// position/texcoord/normal triple) so texture seams stay split. Original
// triangle winding is always preserved; when joining would require reflecting
// a triangle the strip is broken instead.
//
// Returns false (and leaves `out` untouched) when the input is not fully
// triangulated, contains a zero-area triangle, references attributes out of
// range, or needs index widths that cannot be represented. When `err` is
// non-null it receives a human-readable location description on failure.
bool build_strips(const attrib_t &attrib,
                  const std::vector<shape_t> &shapes, StripMesh &out,
                  std::string *err = nullptr);

}  // namespace tinyobj

#endif  // TINY_OBJ_STRIPS_H_
