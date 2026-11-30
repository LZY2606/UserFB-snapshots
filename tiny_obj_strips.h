#ifndef TINY_OBJ_STRIPS_H_
#define TINY_OBJ_STRIPS_H_

#include <cstdint>
#include <utility>
#include <vector>

#include "tiny_obj_loader.h"

namespace tinyobj {

// Primitive restart index. Every occurrence in StripMesh::indices explicitly
// terminates the current triangle strip. It is therefore never a valid vertex
// table index.
const uint32_t kStripRestartIndex = UINT32_MAX;

// Triangle-strip representation of a triangulated Obj scene.
struct StripMesh {
  // Render indices into `vertices`. Runs of indices separated by
  // kStripRestartIndex are independent triangle strips decoded with the
  // standard (v0, v1, v2), (v1, v2, v3), ... rule.
  std::vector<uint32_t> indices;

  // Deduplicated render vertices referenced by `indices`. A render vertex is
  // identified by the whole (position, texcoord, normal) triple: corners that
  // merely share a position but differ in uv/normal stay distinct, and a -1
  // texcoord/normal index is an identity of its own rather than a wildcard.
  std::vector<index_t> vertices;

  // One entry per triangle actually issued by the strips, in draw order.
  // first  = source shape index in the input shape vector.
  // second = zero-based id of the original `f` record inside that shape
  //          (all triangles of one triangulated n-gon share that id).
  std::vector<std::pair<uint32_t, uint32_t> > source_faces;
};

// Build restart-indexed triangle strips from already-triangulated ObjReader
// output.
//
// Strips never cross shape or material boundaries. A shared edge extends a
// strip only when exactly two compatible triangles use it: both endpoints must
// be the same render vertices (full triple identity), the edge must be used by
// exactly two faces when counted by position index within the shape, and the
// join must reproduce each source triangle's winding under strip parity.
//
// Returns false, leaving `out` untouched, when the input is not fully
// triangulated, contains a zero-area triangle, an attribute index that cannot
// be expressed in the uint32_t vertex table, or an out-of-range attribute
// index; error locations name the offending shape and face.
bool build_strips(const attrib_t &attrib,
                  const std::vector<shape_t> &shapes, StripMesh &out);

}  // namespace tinyobj

#endif  // TINY_OBJ_STRIPS_H_
