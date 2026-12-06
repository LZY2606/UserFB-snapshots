// Regression cases for the primitive-restart triangle strip adapter.
//
// The cases parse small embedded OBJ modeling assets, build strips, then
// decode the restart-delimited indices independently (GL_TRIANGLE_STRIP
// alternating parity) and verify triangle winding, per-strip material/shape
// coherence and source-face picking. Two dedicated assets exercise (1) a
// position edge whose corners diverge in UV and (2) an edge shared by three
// faces, which must force a strip break.

#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "tiny_obj_strips.h"

namespace {

const uint32_t kRestart = std::numeric_limits<uint32_t>::max();

struct DecodedTri {
  uint32_t vertex[3];  // render vertex ids (StripMesh::vertices)
  size_t strip;        // strip ordinal the triangle belongs to
};

// Independently decode the index stream exactly like a hardware consumer:
// even triangles keep vertex order, odd triangles reverse it.
std::vector<DecodedTri> DecodeStrips(const tinyobj::StripMesh &mesh) {
  std::vector<DecodedTri> out;
  std::vector<uint32_t> strip;
  size_t strip_id = 0;
  const auto flush = [&]() {
    for (size_t i = 0; i + 2 < strip.size(); ++i) {
      DecodedTri tri;
      if (i % 2 == 0) {
        tri.vertex[0] = strip[i];
        tri.vertex[1] = strip[i + 1];
        tri.vertex[2] = strip[i + 2];
      } else {
        tri.vertex[2] = strip[i];
        tri.vertex[1] = strip[i + 1];
        tri.vertex[0] = strip[i + 2];
      }
      tri.strip = strip_id;
      out.push_back(tri);
    }
    strip.clear();
    ++strip_id;
  };
  for (size_t i = 0; i < mesh.indices.size(); ++i) {
    if (mesh.indices[i] == kRestart) {
      flush();
    } else {
      strip.push_back(mesh.indices[i]);
    }
  }
  flush();
  return out;
}

int CountRestarts(const tinyobj::StripMesh &mesh) {
  int n = 0;
  for (size_t i = 0; i < mesh.indices.size(); ++i) {
    if (mesh.indices[i] == kRestart) ++n;
  }
  return n;
}

// Locate the source face behind a decoded triangle. Returns the face slot in
// its shape when the render triple is a cyclic (never reflected) match.
bool FindSourceFace(const tinyobj::StripMesh &mesh,
                    const std::vector<tinyobj::shape_t> &shapes,
                    const DecodedTri &decoded, uint32_t shape_id,
                    uint32_t face_id, size_t *face_slot) {
  const tinyobj::mesh_t &src_mesh = shapes[shape_id].mesh;
  const tinyobj::index_t want[3] = {
      mesh.vertices[decoded.vertex[0]], mesh.vertices[decoded.vertex[1]],
      mesh.vertices[decoded.vertex[2]]};
  for (size_t f = 0; f < src_mesh.num_face_vertices.size(); ++f) {
    if (src_mesh.source_face_ids[f] != face_id) continue;
    const tinyobj::index_t got[3] = {src_mesh.indices[3 * f + 0],
                                     src_mesh.indices[3 * f + 1],
                                     src_mesh.indices[3 * f + 2]};
    for (int rot = 0; rot < 3; ++rot) {
      bool equal = true;
      for (int k = 0; k < 3; ++k) {
        const tinyobj::index_t &a = want[k];
        const tinyobj::index_t &b = got[(rot + k) % 3];
        if (a.vertex_index != b.vertex_index ||
            a.texcoord_index != b.texcoord_index ||
            a.normal_index != b.normal_index) {
          equal = false;
          break;
        }
      }
      if (equal) {
        *face_slot = f;
        return true;
      }
    }
  }
  return false;
}

void FaceNormal(const tinyobj::attrib_t &attrib, const tinyobj::mesh_t &mesh,
                size_t face, double n[3]) {
  const int i0 = mesh.indices[3 * face + 0].vertex_index;
  const int i1 = mesh.indices[3 * face + 1].vertex_index;
  const int i2 = mesh.indices[3 * face + 2].vertex_index;
  const double p0[3] = {attrib.vertices[3 * i0], attrib.vertices[3 * i0 + 1],
                        attrib.vertices[3 * i0 + 2]};
  const double p1[3] = {attrib.vertices[3 * i1], attrib.vertices[3 * i1 + 1],
                        attrib.vertices[3 * i1 + 2]};
  const double p2[3] = {attrib.vertices[3 * i2], attrib.vertices[3 * i2 + 1],
                        attrib.vertices[3 * i2 + 2]};
  const double e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
  const double e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
  n[0] = e1[1] * e2[2] - e1[2] * e2[1];
  n[1] = e1[2] * e2[0] - e1[0] * e2[2];
  n[2] = e1[0] * e2[1] - e1[1] * e2[0];
}

// Every decoded triangle: in-range indices, cyclic source match, preserved
// normal direction, coherent shape/material within one strip, picking aligned
// with source_faces draw order.
int VerifyCommonInvariants(const tinyobj::attrib_t &attrib,
                           const std::vector<tinyobj::shape_t> &shapes,
                           const tinyobj::StripMesh &mesh) {
  for (size_t i = 0; i < mesh.indices.size(); ++i) {
    TASK_CHECK(mesh.indices[i] == kRestart ||
               mesh.indices[i] <
                   static_cast<uint32_t>(mesh.vertices.size()));
  }

  const std::vector<DecodedTri> decoded = DecodeStrips(mesh);
  TASK_CHECK(decoded.size() == mesh.source_faces.size());

  size_t total_faces = 0;
  for (size_t s = 0; s < shapes.size(); ++s) {
    total_faces += shapes[s].mesh.num_face_vertices.size();
  }
  TASK_CHECK(decoded.size() == total_faces);

  std::set<std::pair<size_t, uint32_t> > strip_shapes;
  std::set<std::pair<size_t, int> > strip_materials;
  for (size_t i = 0; i < decoded.size(); ++i) {
    const uint32_t shape_id = mesh.source_faces[i].first;

    size_t face_slot = 0;
    TASK_CHECK(FindSourceFace(mesh, shapes, decoded[i], shape_id,
                              mesh.source_faces[i].second, &face_slot));

    double src_n[3];
    FaceNormal(attrib, shapes[shape_id].mesh, face_slot, src_n);
    const double src_len =
        std::sqrt(src_n[0] * src_n[0] + src_n[1] * src_n[1] +
                  src_n[2] * src_n[2]);
    TASK_CHECK(src_len > 0.0);

    // Normal of the triangle as actually decoded from the strip.
    double dec_n[3];
    {
      const int i0 = mesh.vertices[decoded[i].vertex[0]].vertex_index;
      const int i1 = mesh.vertices[decoded[i].vertex[1]].vertex_index;
      const int i2 = mesh.vertices[decoded[i].vertex[2]].vertex_index;
      const double p0[3] = {attrib.vertices[3 * i0],
                            attrib.vertices[3 * i0 + 1],
                            attrib.vertices[3 * i0 + 2]};
      const double p1[3] = {attrib.vertices[3 * i1],
                            attrib.vertices[3 * i1 + 1],
                            attrib.vertices[3 * i1 + 2]};
      const double p2[3] = {attrib.vertices[3 * i2],
                            attrib.vertices[3 * i2 + 1],
                            attrib.vertices[3 * i2 + 2]};
      dec_n[0] = (p1[1] - p0[1]) * (p2[2] - p0[2]) -
                 (p1[2] - p0[2]) * (p2[1] - p0[1]);
      dec_n[1] = (p1[2] - p0[2]) * (p2[0] - p0[0]) -
                 (p1[0] - p0[0]) * (p2[2] - p0[2]);
      dec_n[2] = (p1[0] - p0[0]) * (p2[1] - p0[1]) -
                 (p1[1] - p0[1]) * (p2[0] - p0[0]);
    }
    const double dot = src_n[0] * dec_n[0] + src_n[1] * dec_n[1] +
                       src_n[2] * dec_n[2];
    TASK_CHECK(dot > 0.0);  // same facing direction => winding preserved

    strip_shapes.insert(
        std::make_pair(decoded[i].strip, shape_id));
    strip_materials.insert(std::make_pair(
        decoded[i].strip, shapes[shape_id].mesh.material_ids[face_slot]));
  }

  // One strip must never mix shapes or materials.
  const size_t strip_count = static_cast<size_t>(CountRestarts(mesh)) + 1;
  TASK_CHECK(strip_shapes.size() == strip_count);
  TASK_CHECK(strip_materials.size() == strip_count);
  return 0;
}

bool Parse(const char *text, tinyobj::ObjReader *reader,
           const char *mtl_text = "") {
  tinyobj::ObjReaderConfig config;
  config.triangulate = true;
  return reader->ParseFromString(text, mtl_text, config);
}

// ---------------------------------------------------------------------------
// stripParity: a planar bar of consistent-CCW triangles must land in one
// strip and every decoded triangle keeps the source winding.
// ---------------------------------------------------------------------------
int ParityBar() {
  std::string obj = "o bar\n";
  for (int x = 0; x <= 4; ++x) {
    obj += "v " + std::to_string(x) + " 0 0\n";
    obj += "v " + std::to_string(x) + " 1 0\n";
  }
  for (int i = 0; i < 4; ++i) {
    const int a = 2 * i + 1, b = 2 * i + 2, c = 2 * (i + 1) + 2,
              d = 2 * (i + 1) + 1;
    obj += "f " + std::to_string(a) + " " + std::to_string(b) + " " +
           std::to_string(c) + " " + std::to_string(d) + "\n";
  }

  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj.c_str(), &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  TASK_CHECK(mesh.source_faces.size() == 8);  // 4 quads -> 8 triangles
  TASK_CHECK(CountRestarts(mesh) == 0);       // the whole bar is one strip
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), reader.GetShapes(),
                                    mesh) == 0);
  return 0;
}

// Reproducible ordering: the same fixed input yields byte-identical strips.
int ParityDeterministic() {
  const char *obj =
      "o d\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 2 0 0\nv 2 1 0\n"
      "f 1 2 3\nf 2 4 3\nf 2 5 4\nf 5 6 4\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  tinyobj::StripMesh a, b;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(), a));
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(), b));
  TASK_CHECK(a.indices == b.indices);
  TASK_CHECK(a.source_faces == b.source_faces);
  TASK_CHECK(a.vertices.size() == b.vertices.size());
  for (size_t i = 0; i < a.vertices.size(); ++i) {
    TASK_CHECK(a.vertices[i].vertex_index == b.vertices[i].vertex_index &&
               a.vertices[i].texcoord_index ==
                   b.vertices[i].texcoord_index &&
               a.vertices[i].normal_index == b.vertices[i].normal_index);
  }
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), reader.GetShapes(),
                                    a) == 0);
  return 0;
}

// ---------------------------------------------------------------------------
// stripSeams: corners sharing a position but diverging in UV stay distinct
// render vertices and break the would-be strip.
// ---------------------------------------------------------------------------
int SeamUvSplit() {
  const char *obj =
      "o seam\n"
      "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\n"
      "vt 0 0\nvt 1 0\nvt 0 1\nvt 1 1\nvt 0.3 0.3\n"
      "f 1/1 2/2 3/3\n"
      "f 2/5 4/4 3/3\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  TASK_CHECK(mesh.source_faces.size() == 2);
  TASK_CHECK(CountRestarts(mesh) == 1);  // UV seam splits the strip

  // Position index 1 occurs with two different UV identities.
  std::set<int> uv_at_shared;
  for (size_t i = 0; i < mesh.vertices.size(); ++i) {
    if (mesh.vertices[i].vertex_index == 1) {
      uv_at_shared.insert(mesh.vertices[i].texcoord_index);
    }
  }
  TASK_CHECK(uv_at_shared == std::set<int>({1, 4}));
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), reader.GetShapes(),
                                    mesh) == 0);
  return 0;
}

// Three faces sharing one position edge: that edge is blocked, so none of the
// triangles can join through it.
int SeamThreeFaceEdge() {
  const char *obj =
      "o triedge\n"
      "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\n"
      "f 1 2 3\nf 1 2 4\nf 1 2 5\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  TASK_CHECK(mesh.source_faces.size() == 3);
  TASK_CHECK(CountRestarts(mesh) == 2);  // three isolated strips
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), reader.GetShapes(),
                                    mesh) == 0);
  return 0;
}

// A missing attribute (-1) is an identity of its own: attributed and
// unattributed corners sharing a position never weld together.
int SeamMissingAttribute() {
  const char *obj =
      "o missing\n"
      "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\n"
      "vn 0 0 1\n"
      "f 1//1 2//1 3//1\nf 2 4 3\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                   mesh));
  bool saw_minus_one = false, saw_normal = false;
  for (size_t i = 0; i < mesh.vertices.size(); ++i) {
    if (mesh.vertices[i].normal_index == -1) saw_minus_one = true;
    if (mesh.vertices[i].normal_index == 0) saw_normal = true;
  }
  TASK_CHECK(saw_minus_one && saw_normal);
  TASK_CHECK(CountRestarts(mesh) == 1);  // triples differ -> no weld
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), reader.GetShapes(),
                                    mesh) == 0);
  return 0;
}

// ---------------------------------------------------------------------------
// stripPicking: source_faces maps every drawn triangle back to its shape and
// original `f` ordinal; triangulated n-gons share one id, material changes
// keep counting, and shape boundaries restart the numbering.
// ---------------------------------------------------------------------------
int PickingQuadProvenance() {
  const char *obj =
      "o pick\n"
      "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nv 1 -1 0\n"
      "f 1 2 3 4\nf 2 1 5\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.source_face_ids.size() == 3);
  TASK_CHECK(shapes[0].mesh.source_face_ids[0] == 0 &&
             shapes[0].mesh.source_face_ids[1] == 0 &&
             shapes[0].mesh.source_face_ids[2] == 1);

  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));
  TASK_CHECK(mesh.source_faces.size() == 3);

  std::multiset<uint32_t> ids;
  for (size_t i = 0; i < mesh.source_faces.size(); ++i) {
    TASK_CHECK(mesh.source_faces[i].first == 0);
    ids.insert(mesh.source_faces[i].second);
  }
  TASK_CHECK(ids == std::multiset<uint32_t>({0, 0, 1}));
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), shapes, mesh) == 0);
  return 0;
}

// Material switch inside one shape keeps face ids counting; a second object
// restarts numbering. Strips never cross either boundary.
int PickingMaterialAndShape() {
  const char *obj =
      "mtllib m.mtl\n"
      "o one\n"
      "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\n"
      "v 2 0 0\nv 3 0 0\nv 2 1 0\n"
      "v 5 5 5\nv 6 5 5\nv 5 6 5\n"
      "usemtl a\nf 1 2 3\nf 2 4 3\n"
      "usemtl b\nf 5 6 7\n"
      "o two\n"
      "f 8 9 10\n";
  const char *mtl = "newmtl a\nnewmtl b\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader, mtl));
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 2);
  TASK_CHECK(shapes[0].mesh.source_face_ids.size() == 3);
  TASK_CHECK(shapes[1].mesh.source_face_ids.size() == 1);
  TASK_CHECK(shapes[1].mesh.source_face_ids[0] == 0);

  // The two materials really are distinct: ids 0 and 1, assigned per face.
  TASK_CHECK(shapes[0].mesh.material_ids.size() == 3);
  TASK_CHECK(shapes[0].mesh.material_ids[0] == 0 &&
             shapes[0].mesh.material_ids[1] == 0 &&
             shapes[0].mesh.material_ids[2] == 1);

  tinyobj::StripMesh mesh;
  TASK_CHECK(tinyobj::build_strips(reader.GetAttrib(), shapes, mesh));
  TASK_CHECK(mesh.source_faces.size() == 4);

  std::set<std::pair<uint32_t, uint32_t> > pairs(
      mesh.source_faces.begin(), mesh.source_faces.end());
  TASK_CHECK(pairs.count(std::make_pair(0u, 0u)) == 1);
  TASK_CHECK(pairs.count(std::make_pair(0u, 1u)) == 1);
  TASK_CHECK(pairs.count(std::make_pair(0u, 2u)) == 1);
  TASK_CHECK(pairs.count(std::make_pair(1u, 0u)) == 1);

  // The two mat-a triangles join (one strip); the mat-b triangle and the
  // second object each force a break: three strips total.
  TASK_CHECK(CountRestarts(mesh) == 2);
  TASK_CHECK(VerifyCommonInvariants(reader.GetAttrib(), shapes, mesh) == 0);
  return 0;
}

// Invalid input (zero-area face) fails without handing back partial output.
int PickingRejectsZeroArea() {
  const char *obj = "o z\nv 0 0 0\nv 1 0 0\nv 2 0 0\nf 1 2 3\n";
  tinyobj::ObjReader reader;
  TASK_CHECK(Parse(obj, &reader));
  tinyobj::StripMesh mesh;
  std::string err;
  TASK_CHECK(!tinyobj::build_strips(reader.GetAttrib(), reader.GetShapes(),
                                    mesh, &err));
  TASK_CHECK(!err.empty());
  TASK_CHECK(mesh.indices.empty() && mesh.vertices.empty() &&
             mesh.source_faces.empty());
  return 0;
}

}  // namespace

const struct task_case task_cases[] = {
    {"stripParity", "planarBarSingleStrip", ParityBar},
    {"stripParity", "reproducibleOrder", ParityDeterministic},
    {"stripSeams", "sharedPositionDifferentUv", SeamUvSplit},
    {"stripSeams", "threeFacesSharingEdge", SeamThreeFaceEdge},
    {"stripSeams", "missingAttributeIdentity", SeamMissingAttribute},
    {"stripPicking", "quadTriangulationProvenance", PickingQuadProvenance},
    {"stripPicking", "materialSwitchAndShapeRestart",
     PickingMaterialAndShape},
    {"stripPicking", "zeroAreaRejectedAtomically", PickingRejectsZeroArea},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
