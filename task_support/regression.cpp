// Regression cases for tiny_obj_strips. run.sh compiles driver.c together
// with this file through clang++, so check.h shares C++ linkage everywhere.
#include "check.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "tiny_obj_loader.h"
#include "tiny_obj_strips.h"

namespace {

const uint32_t kRestart = std::numeric_limits<uint32_t>::max();

struct DecodedTriangle {
  uint32_t corner[3];
  size_t strip;
  size_t local_index;  // triangle index within its strip
};

// Decode the restart-indexed strips into plain triangles and reject any
// malformed restart placement or out-of-range index.
bool DecodeStrips(const tinyobj::StripMesh &mesh,
                  std::vector<DecodedTriangle> *triangles, size_t *strip_count,
                  std::string *why) {
  triangles->clear();
  *strip_count = 0;
  size_t strip = 0;
  size_t corner_in_strip = 0;
  size_t local_index = 0;
  uint32_t recent[2] = {0, 0};

  for (size_t i = 0; i < mesh.indices.size(); ++i) {
    const uint32_t index = mesh.indices[i];
    if (index == kRestart) {
      if (corner_in_strip < 3) {
        *why = "restart before a complete triangle";
        return false;
      }
      ++strip;
      corner_in_strip = 0;
      local_index = 0;
      continue;
    }
    if (index >= mesh.vertices.size()) {
      *why = "index outside the render vertex table";
      return false;
    }
    // Once this strip has two prior corners, the last three indices form the
    // next triangle (the first triangle is the opening three indices).
    if (corner_in_strip >= 2) {
      DecodedTriangle tri;
      tri.corner[0] = recent[0];
      tri.corner[1] = recent[1];
      tri.corner[2] = index;
      tri.strip = strip;
      tri.local_index = local_index++;
      triangles->push_back(tri);
    }
    recent[0] = recent[1];
    recent[1] = index;
    ++corner_in_strip;
  }
  if (mesh.indices.empty() || corner_in_strip < 3) {
    *why = "last strip does not contain a complete triangle";
    return false;
  }
  *strip_count = strip + 1;
  return triangles->size() == mesh.source_faces.size();
}

// All fixtures use CCW source triangles. A triangle strip alternates parity,
// so an even local triangle decodes CCW and an odd one CW; after undoing that
// alternation every triangle must keep the source winding.
double SignedArea(const tinyobj::StripMesh &mesh,
                  const tinyobj::attrib_t &attrib,
                  const DecodedTriangle &tri);

bool KeepsSourceWinding(const tinyobj::StripMesh &mesh,
                        const tinyobj::attrib_t &attrib,
                        const DecodedTriangle &tri) {
  const double area = SignedArea(mesh, attrib, tri);
  return tri.local_index % 2 == 0 ? area > 0.0 : area < 0.0;
}

// Signed area of a decoded triangle in the xy plane using source positions.
double SignedArea(const tinyobj::StripMesh &mesh,
                  const tinyobj::attrib_t &attrib,
                  const DecodedTriangle &tri) {
  double p[3][2];
  for (int c = 0; c < 3; ++c) {
    const int pos = mesh.vertices[tri.corner[c]].vertex_index;
    p[c][0] = static_cast<double>(attrib.vertices[3 * pos + 0]);
    p[c][1] = static_cast<double>(attrib.vertices[3 * pos + 1]);
  }
  return (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) -
         (p[1][1] - p[0][1]) * (p[2][0] - p[0][0]);
}

bool LoadTriangulated(const char *obj_text, const char *mtl_text,
                      tinyobj::ObjReader *reader) {
  tinyobj::ObjReaderConfig config;
  config.triangulate = true;
  return reader->ParseFromString(obj_text, mtl_text ? mtl_text : "", config);
}

// Multiset of (position, texcoord, normal) triples of a decoded triangle.
std::set<std::tuple<int, int, int> > TriangleTriples(
    const tinyobj::StripMesh &mesh, const DecodedTriangle &tri) {
  std::set<std::tuple<int, int, int> > triples;
  for (int c = 0; c < 3; ++c) {
    const tinyobj::index_t &v = mesh.vertices[tri.corner[c]];
    triples.insert(std::make_tuple(v.vertex_index, v.texcoord_index,
                                   v.normal_index));
  }
  return triples;
}

std::set<std::tuple<int, int, int> > SourceFaceTriples(
    const tinyobj::shape_t &shape, size_t face) {
  std::set<std::tuple<int, int, int> > triples;
  for (int c = 0; c < 3; ++c) {
    const tinyobj::index_t &v = shape.mesh.indices[3 * face + c];
    triples.insert(std::make_tuple(v.vertex_index, v.texcoord_index,
                                   v.normal_index));
  }
  return triples;
}

bool SameIndex(const tinyobj::index_t &a, const tinyobj::index_t &b) {
  return a.vertex_index == b.vertex_index &&
         a.texcoord_index == b.texcoord_index &&
         a.normal_index == b.normal_index;
}

bool SameIndexList(const std::vector<tinyobj::index_t> &a,
                   const std::vector<tinyobj::index_t> &b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (!SameIndex(a[i], b[i])) return false;
  }
  return true;
}

// Five CCW triangles forming a planar zigzag band on two rails. Consecutive
// faces traverse every shared edge in opposite directions, so the whole run
// is one strip-compatible chain (with every corner triple identical).
const char *kStripObj =
    "o band\n"
    "v 0 0 0\nv 0 1 0\nv 1 0 0\nv 1 1 0\nv 2 0 0\nv 2 1 0\nv 3 1 0\n"
    "vt 0.1 0.2\nvn 0 0 1\n"
    "f 2/1/1 1/1/1 4/1/1\n"
    "f 1/1/1 3/1/1 4/1/1\n"
    "f 4/1/1 3/1/1 6/1/1\n"
    "f 3/1/1 5/1/1 6/1/1\n"
    "f 6/1/1 5/1/1 7/1/1\n";

// Five CCW triangles fanned around one hub. Beyond two triangles a fan cannot
// be expressed as one strip (no single edge stays leading), so it must break
// into restart-separated bands while keeping every triangle.
const char *kFanObj =
    "o fan\n"
    "v 0 0 0\n"
    "v 0.5 -0.866 0\nv 0.809 -0.588 0\nv 0.978 -0.208 0\n"
    "v 0.978 0.208 0\nv 0.809 0.588 0\nv 0.5 0.866 0\n"
    "vt 0.1 0.2\nvn 0 0 1\n"
    "f 1/1/1 2/1/1 3/1/1\n"
    "f 1/1/1 3/1/1 4/1/1\n"
    "f 1/1/1 4/1/1 5/1/1\n"
    "f 1/1/1 5/1/1 6/1/1\n"
    "f 1/1/1 6/1/1 7/1/1\n";

}  // namespace

// ---------------------------------------------------------------------------
// stripParity: decoded triangles keep source winding and strip boundaries.
// ---------------------------------------------------------------------------

static int case_long_strip_is_one_band(void) {
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(kStripObj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));

  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 1);
  TASK_CHECK(tris.size() == 5);
  TASK_CHECK(mesh.source_faces.size() == 5);
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
    TASK_CHECK(mesh.source_faces[i].first == 0);
    TASK_CHECK(mesh.source_faces[i].second == i);
  }
  return 0;
}

// A fan around one hub is not one strip beyond two triangles: the shared edge
// never stays leading, so it must restart, while every triangle is still drawn
// once with its source winding and provenance.
static int case_fan_breaks_into_multiple_strips(void) {
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(kFanObj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));

  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips >= 2);
  TASK_CHECK(tris.size() == 5);
  TASK_CHECK(mesh.source_faces.size() == 5);
  std::multiset<uint32_t> drawn_faces;
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
    TASK_CHECK(mesh.source_faces[i].first == 0);
    drawn_faces.insert(mesh.source_faces[i].second);
  }
  TASK_CHECK(drawn_faces ==
             std::multiset<uint32_t>({0u, 1u, 2u, 3u, 4u}));
  return 0;
}

static int case_quad_pair_joins(void) {
  const char *obj =
      "o quad\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
      "f 1 2 3\nf 1 3 4\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 1 && tris.size() == 2);
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
  }
  return 0;
}

static int case_material_boundary_breaks_strip(void) {
  // Reuse a one-strip zigzag band, then split the per-face materials by hand:
  // ParseFromString cannot resolve mtllib names, but material ids are simply
  // stored on the mesh, so assigning them directly exercises the boundary.
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(kStripObj, nullptr, &reader));
  std::vector<tinyobj::shape_t> shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 5);
  shapes[0].mesh.material_ids.assign(5, -1);
  shapes[0].mesh.material_ids[0] = 7;
  shapes[0].mesh.material_ids[1] = 7;
  shapes[0].mesh.material_ids[2] = 8;
  shapes[0].mesh.material_ids[3] = 8;
  shapes[0].mesh.material_ids[4] = 8;

  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));

  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 2 && tris.size() == 5);

  int material_per_strip[2] = {-2, -2};
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
    const uint32_t shape_id = mesh.source_faces[i].first;
    const uint32_t face_id = mesh.source_faces[i].second;
    const int material = shapes[shape_id].mesh.material_ids[face_id];
    const size_t s = tris[i].strip;
    TASK_CHECK(s < 2);
    if (material_per_strip[s] == -2) {
      material_per_strip[s] = material;
    } else {
      TASK_CHECK(material_per_strip[s] == material);
    }
  }
  TASK_CHECK(material_per_strip[0] != material_per_strip[1]);
  TASK_CHECK(material_per_strip[0] >= 0 && material_per_strip[1] >= 0);
  return 0;
}

static int case_shape_boundary_breaks_strip(void) {
  const char *obj =
    "o first\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3\nf 1 3 4\n"
    "o second\nv 2 0 0\nv 3 0 0\nv 3 1 0\nv 2 1 0\nf 5 6 7\nf 5 7 8\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  TASK_CHECK(reader.GetShapes().size() == 2);
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 2 && tris.size() == 4);
  TASK_CHECK(mesh.source_faces[0].first == 0);
  TASK_CHECK(mesh.source_faces[1].first == 0);
  TASK_CHECK(mesh.source_faces[2].first == 1);
  TASK_CHECK(mesh.source_faces[3].first == 1);
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
  }
  return 0;
}

// Two CCW triangles that traverse their shared edge in the same direction
// cannot share a strip: the join would flip one triangle's winding.
static int case_same_direction_edge_does_not_join(void) {
  const char *obj =
      "o flap\n"
      "v 0 0 0\nv 1 0 0\nv 0 1 0\nv -1 0 0\n"
      "f 1 2 3\nf 2 3 4\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 2 && tris.size() == 2);
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
  }
  return 0;
}

// ---------------------------------------------------------------------------
// stripSeams: only identical (position, uv, normal) triples merge.
// ---------------------------------------------------------------------------

// A corner that shares a position but carries a different uv stays a separate
// render vertex, so incompatible edges cannot extend any strip.
static int case_split_uv_keeps_separate_vertices(void) {
  const char *obj =
      "o seam\n"
      "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 -1 0\n"
      "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.2 0.2\n"
      "f 1/1 2/2 3/3\nf 1/4 3/3 4/4\nf 2/5 1/1 5/1\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  const auto &shapes = reader.GetShapes();
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));

  // Position 0 is referenced with both vt #1 and vt #4: the two triples must
  // survive as distinct render vertices (the vt #1 corner is itself reused).
  std::set<uint32_t> render_ids_at_position0;
  for (size_t i = 0; i < mesh.vertices.size(); ++i) {
    if (mesh.vertices[i].vertex_index == 0) {
      render_ids_at_position0.insert(static_cast<uint32_t>(i));
    }
  }
  TASK_CHECK(render_ids_at_position0.size() == 2);

  // Neither shared position edge is triple-compatible, so all three faces
  // land in separate strips even though their positions touch.
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 3 && tris.size() == 3);

  // Every decoded triangle still references exactly its source triples.
  for (size_t i = 0; i < tris.size(); ++i) {
    const uint32_t shape_id = mesh.source_faces[i].first;
    const uint32_t face_id = mesh.source_faces[i].second;
    TASK_CHECK(TriangleTriples(mesh, tris[i]) ==
               SourceFaceTriples(shapes[shape_id], face_id));
  }
  return 0;
}

// A missing normal (-1) is an identity, not a wildcard: a corner with a real
// normal and one without never merge even at the same position.
static int case_missing_normal_is_distinct_identity(void) {
  const char *obj =
      "o gap\n"
      "v 0 0 0\nv 1 0 0\nv 0.5 1 0\nv 0.5 -1 0\n"
      "vn 0 0 1\n"
      "f 1//1 2//1 3//1\nf 2 1 4\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));

  bool has_minus_one_normal = false;
  bool has_real_normal = false;
  for (size_t i = 0; i < mesh.vertices.size(); ++i) {
    if (mesh.vertices[i].vertex_index <= 1) {
      if (mesh.vertices[i].normal_index == -1) has_minus_one_normal = true;
      if (mesh.vertices[i].normal_index == 0) has_real_normal = true;
    }
  }
  TASK_CHECK(has_minus_one_normal);
  TASK_CHECK(has_real_normal);

  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 2 && tris.size() == 2);
  return 0;
}

// Three faces share one position edge. The two triple-compatible faces would
// otherwise join, but the shared position edge forces a break. Dropping the
// third, uv-split face lets the same two faces form one strip.
static int case_three_faces_on_one_edge_break(void) {
  const char *obj =
      "o fanout\n"
      "v 0 0 0\nv 1 0 0\nv 0.25 1 0\nv 0.5 -1 0\nv 0.75 1 0\n"
      "vt 0.7 0.7\n"
      "f 1 2 3\nf 2 1 4\nf 1/1 2 5\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(strips == 3 && tris.size() == 3);
  for (size_t i = 0; i < tris.size(); ++i) {
    TASK_CHECK(KeepsSourceWinding(mesh, reader.GetAttrib(), tris[i]));
  }

  const char *obj_pair =
      "o pair\n"
      "v 0 0 0\nv 1 0 0\nv 0.25 1 0\nv 0.5 -1 0\n"
      "f 1 2 3\nf 2 1 4\n";
  tinyobj::ObjReader reader2;
  TASK_CHECK(LoadTriangulated(obj_pair, nullptr, &reader2));
  tinyobj::StripMesh mesh2;
  TASK_CHECK(tinyobj::build_strips(reader2.GetAttrib(), reader2.GetShapes(),
                                   mesh2));
  std::vector<DecodedTriangle> tris2;
  size_t strips2 = 0;
  TASK_CHECK(DecodeStrips(mesh2, &tris2, &strips2, &why));
  TASK_CHECK(strips2 == 1 && tris2.size() == 2);
  return 0;
}

// ---------------------------------------------------------------------------
// stripPicking: source_faces maps every drawn triangle back to its shape and
// original f record.
// ---------------------------------------------------------------------------

static int case_ngon_triangles_share_source_face(void) {
  const char *obj =
      "o plate\n"
      "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nv 1 -1 0\n"
      "f 1 2 3 4\nf 2 1 5\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
  const auto &shapes = reader.GetShapes();
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 3);
  TASK_CHECK(shapes[0].mesh.source_face_ids.size() == 3);
  TASK_CHECK(shapes[0].mesh.source_face_ids[0] == 0);
  TASK_CHECK(shapes[0].mesh.source_face_ids[1] == 0);
  TASK_CHECK(shapes[0].mesh.source_face_ids[2] == 1);

  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));
  TASK_CHECK(mesh.source_faces.size() == 3);
  std::multiset<uint32_t> face_ids;
  for (size_t i = 0; i < mesh.source_faces.size(); ++i) {
    TASK_CHECK(mesh.source_faces[i].first == 0);
    face_ids.insert(mesh.source_faces[i].second);
  }
  TASK_CHECK(face_ids == std::multiset<uint32_t>({0u, 0u, 1u}));
  return 0;
}

static int case_pentagon_and_material_append_keep_counting(void) {
  const char *obj =
      "o counted\n"
      "v 0 0 0\nv 1 0 0\nv 1.2 1 0\nv 0.6 1.6 0\nv -0.2 1 0\n"
      "v 3 0 0\nv 4 0 0\nv 4 1 0\nv 3 1 0\n"
      "usemtl red\nf 1 2 3 4 5\n"
      "usemtl blue\nf 6 7 8\nf 6 8 9\n";
  const char *mtl = "newmtl red\nnewmtl blue\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(obj, mtl, &reader));
  const auto &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  const auto &ids = shapes[0].mesh.source_face_ids;
  TASK_CHECK(ids.size() == 5);
  // The pentagon fans into three triangles, all source face 0; the internal
  // usemtl append does not reset the per-shape counter.
  TASK_CHECK(ids[0] == 0 && ids[1] == 0 && ids[2] == 0);
  TASK_CHECK(ids[3] == 1 && ids[4] == 2);

  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));
  std::multiset<std::pair<uint32_t, uint32_t> > picked(
      mesh.source_faces.begin(), mesh.source_faces.end());
  std::multiset<std::pair<uint32_t, uint32_t> > expected;
  expected.insert(std::make_pair(0u, 0u));
  expected.insert(std::make_pair(0u, 0u));
  expected.insert(std::make_pair(0u, 0u));
  expected.insert(std::make_pair(0u, 1u));
  expected.insert(std::make_pair(0u, 2u));
  TASK_CHECK(picked == expected);
  return 0;
}

static int case_picking_order_matches_draw_order(void) {
  tinyobj::ObjReader reader;
  TASK_CHECK(LoadTriangulated(kStripObj, nullptr, &reader));
  const auto &shapes = reader.GetShapes();
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));
  std::vector<DecodedTriangle> tris;
  size_t strips = 0;
  std::string why;
  TASK_CHECK(DecodeStrips(mesh, &tris, &strips, &why));
  TASK_CHECK(tris.size() == mesh.source_faces.size());
  for (size_t i = 0; i < tris.size(); ++i) {
    const uint32_t shape_id = mesh.source_faces[i].first;
    const uint32_t face_id = mesh.source_faces[i].second;
    TASK_CHECK(TriangleTriples(mesh, tris[i]) ==
               SourceFaceTriples(shapes[shape_id], face_id));
  }
  return 0;
}

static int case_failures_are_atomic_and_located(void) {
  // Zero-area triangle: duplicated position corner.
  {
    const char *obj = "o bad\nv 0 0 0\nv 1 0 0\nv 1 0 0\nf 1 2 3\n";
    tinyobj::ObjReader reader;
    TASK_CHECK(LoadTriangulated(obj, nullptr, &reader));
    tinyobj::StripMesh mesh;
    mesh.indices.push_back(7);
    mesh.vertices.push_back(tinyobj::index_t{1, 2, 3});
    mesh.source_faces.push_back(std::make_pair(9u, 9u));
    const tinyobj::StripMesh snapshot = mesh;
    TASK_CHECK(!tinyobj::build_strips(reader.GetAttrib(),
                                      reader.GetShapes(), mesh));
    TASK_CHECK(mesh.indices == snapshot.indices);
    TASK_CHECK(SameIndexList(mesh.vertices, snapshot.vertices));
    TASK_CHECK(mesh.source_faces == snapshot.source_faces);
  }

  // Non-triangulated input.
  {
    const char *obj = "o poly\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n";
    tinyobj::ObjReader reader;
    tinyobj::ObjReaderConfig config;
    config.triangulate = false;
    TASK_CHECK(reader.ParseFromString(obj, "", config));
    tinyobj::StripMesh mesh;
    TASK_CHECK(!tinyobj::build_strips(reader.GetAttrib(),
                                      reader.GetShapes(), mesh));
    TASK_CHECK(mesh.indices.empty());
    TASK_CHECK(mesh.vertices.empty());
    TASK_CHECK(mesh.source_faces.empty());
  }
  return 0;
}

static int case_reproducible_order(void) {
  tinyobj::ObjReader reader_a;
  tinyobj::ObjReader reader_b;
  TASK_CHECK(LoadTriangulated(kFanObj, nullptr, &reader_a));
  TASK_CHECK(LoadTriangulated(kFanObj, nullptr, &reader_b));
  tinyobj::StripMesh a, b;
  TASK_CHECK(tinyobj::build_strips(reader_a.GetAttrib(),
                                   reader_a.GetShapes(), a));
  TASK_CHECK(tinyobj::build_strips(reader_b.GetAttrib(),
                                   reader_b.GetShapes(), b));
  TASK_CHECK(a.indices == b.indices);
  TASK_CHECK(a.vertices.size() == b.vertices.size());
  for (size_t i = 0; i < a.vertices.size(); ++i) {
    TASK_CHECK(a.vertices[i].vertex_index == b.vertices[i].vertex_index);
    TASK_CHECK(a.vertices[i].texcoord_index == b.vertices[i].texcoord_index);
    TASK_CHECK(a.vertices[i].normal_index == b.vertices[i].normal_index);
  }
  TASK_CHECK(a.source_faces == b.source_faces);
  return 0;
}

const struct task_case task_cases[] = {
    {"stripParity", "longStripIsOneBand", case_long_strip_is_one_band},
    {"stripParity", "fanBreaksIntoMultipleStrips",
     case_fan_breaks_into_multiple_strips},
    {"stripParity", "quadPairJoins", case_quad_pair_joins},
    {"stripParity", "materialBoundaryBreaksStrip",
     case_material_boundary_breaks_strip},
    {"stripParity", "shapeBoundaryBreaksStrip",
     case_shape_boundary_breaks_strip},
    {"stripParity", "sameDirectionEdgeDoesNotJoin",
     case_same_direction_edge_does_not_join},

    {"stripSeams", "splitUvKeepsSeparateVertices",
     case_split_uv_keeps_separate_vertices},
    {"stripSeams", "missingNormalIsDistinctIdentity",
     case_missing_normal_is_distinct_identity},
    {"stripSeams", "threeFacesOnOneEdgeBreak",
     case_three_faces_on_one_edge_break},

    {"stripPicking", "ngonTrianglesShareSourceFace",
     case_ngon_triangles_share_source_face},
    {"stripPicking", "pentagonAndMaterialAppendKeepCounting",
     case_pentagon_and_material_append_keep_counting},
    {"stripPicking", "pickingOrderMatchesDrawOrder",
     case_picking_order_matches_draw_order},
    {"stripPicking", "failuresAreAtomicAndLocated",
     case_failures_are_atomic_and_located},
    {"stripPicking", "reproducibleOrder", case_reproducible_order},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
