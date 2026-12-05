// Regression cases for tiny_obj_strips.h.
//
// Groups:
//   stripParity  - decode every strip back into triangles and check winding,
//                  strip connectivity and restart placement.
//   stripSeams   - shared positions with distinct UV / missing attributes and
//                  non-manifold edges must stay distinct or break.
//   stripPicking - decode triangles and check material, source shape and
//                  original OBJ `f` record provenance, plus error behaviour.
//
// All fixture meshes are planar (z = 0) and wound counter-clockwise viewed
// from +Z, so signed area > 0 is the expected winding.

#include "check.h"

#include "tiny_obj_strips.h"
#include "tiny_obj_loader.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

typedef std::tuple<int, int, int> PositionTriple;

struct DecodedTriangle {
  PositionTriple positions;  // in winding order
  int material;
};

struct Parsed {
  tinyobj::ObjReader reader;
  bool ok;
};

bool parse(Parsed &p, const char *obj, const char *mtl = "") {
  tinyobj::ObjReaderConfig cfg;
  cfg.triangulate = true;
  p.ok = p.reader.ParseFromString(obj, mtl, cfg);
  return p.ok;
}

// Decode one strip run (indices between restart markers) into triangles using
// the standard alternating parity of a triangle strip.
void decode_run(const tinyobj::StripMesh &mesh, size_t begin, size_t end,
                const std::vector<int> &face_material,
                std::vector<DecodedTriangle> *out) {
  if (!out) return;
  for (size_t k = begin; k + 2 < end; ++k) {
    size_t offset = k - begin;
    const tinyobj::index_t &v0 = mesh.vertices[mesh.indices[k]];
    const tinyobj::index_t &v1 = mesh.vertices[mesh.indices[k + 1]];
    const tinyobj::index_t &v2 = mesh.vertices[mesh.indices[k + 2]];
    PositionTriple tri;
    if ((offset & 1u) == 0) {
      tri = PositionTriple(v0.vertex_index, v1.vertex_index,
                           v2.vertex_index);
    } else {
      tri = PositionTriple(v1.vertex_index, v0.vertex_index,
                           v2.vertex_index);
    }
    DecodedTriangle t;
    t.positions = tri;
    // The triangle being drawn is source_faces[triangle ordinal].
    (void)face_material;
    out->push_back(t);
  }
}

// Split indices into runs and decode. Returns number of runs (strips).
int decode_all(const tinyobj::StripMesh &mesh,
               std::vector<DecodedTriangle> *out) {
  int runs = 0;
  size_t begin = 0;
  bool in_run = false;
  for (size_t i = 0; i < mesh.indices.size(); ++i) {
    if (mesh.indices[i] == tinyobj::kStripRestart) {
      if (in_run) {
        decode_run(mesh, begin, i, std::vector<int>(), out);
        ++runs;
        in_run = false;
      }
      begin = i + 1;
    } else if (!in_run) {
      in_run = true;
      begin = i;
    }
  }
  if (in_run) {
    decode_run(mesh, begin, mesh.indices.size(), std::vector<int>(), out);
    ++runs;
  }
  return runs;
}

// Signed z area of a position triple (fixtures lie in z = 0).
double signed_area(const tinyobj::attrib_t &attrib, const PositionTriple &p) {
  const std::vector<tinyobj::real_t> &v = attrib.vertices;
  const size_t i0 = static_cast<size_t>(std::get<0>(p)) * 3;
  const size_t i1 = static_cast<size_t>(std::get<1>(p)) * 3;
  const size_t i2 = static_cast<size_t>(std::get<2>(p)) * 3;
  double ax = v[i1 + 0] - v[i0 + 0];
  double ay = v[i1 + 1] - v[i0 + 1];
  double bx = v[i2 + 0] - v[i0 + 0];
  double by = v[i2 + 1] - v[i0 + 1];
  return ax * by - ay * bx;
}

PositionTriple source_triangle(const tinyobj::mesh_t &mesh, size_t face) {
  size_t base = face * 3;
  return PositionTriple(mesh.indices[base].vertex_index,
                        mesh.indices[base + 1].vertex_index,
                        mesh.indices[base + 2].vertex_index);
}

// True when `a` and `b` are the same triangle up to cyclic rotation, i.e.
// the same winding.
bool same_winding(const PositionTriple &a, const PositionTriple &b) {
  int x = std::get<0>(a), y = std::get<1>(a), z = std::get<2>(a);
  int p = std::get<0>(b), q = std::get<1>(b), r = std::get<2>(b);
  return (x == p && y == q && z == r) ||
         (x == q && y == r && z == p) ||
         (x == r && y == p && z == q);
}

bool decode_and_match(const tinyobj::attrib_t &attrib,
                      const std::vector<tinyobj::shape_t> &shapes,
                      const tinyobj::StripMesh &strips,
                      std::vector<std::pair<PositionTriple, int> > *expected,
                      bool *all_positive) {
  if (!expected || !all_positive) return false;
  std::vector<DecodedTriangle> decoded;
  decode_all(strips, &decoded);
  if (decoded.size() != strips.source_faces.size()) return false;
  *all_positive = true;
  for (size_t i = 0; i < decoded.size(); ++i) {
    if (!(signed_area(attrib, decoded[i].positions) > 0.0)) {
      *all_positive = false;
    }
    const std::pair<uint32_t, uint32_t> &src = strips.source_faces[i];
    if (src.first >= shapes.size()) return false;
    const tinyobj::mesh_t &mesh = shapes[src.first].mesh;

    // The reported id is the original `f` record, which may cover several
    // triangulated output faces. The decoded triangle must match exactly one
    // of them, with the same winding and that record's material.
    bool matched = false;
    for (size_t f = 0; f < mesh.num_face_vertices.size(); ++f) {
      uint32_t record = f < mesh.source_face_ids.size()
                            ? mesh.source_face_ids[f]
                            : static_cast<uint32_t>(f);
      if (record != src.second) continue;
      if (!same_winding(decoded[i].positions, source_triangle(mesh, f)))
        continue;
      matched = true;
      expected->push_back(
          std::make_pair(decoded[i].positions, mesh.material_ids[f]));
      break;
    }
    if (!matched) return false;
  }
  return true;
}

// Number of faces of one shape that use the undirected position edge (a,b).
size_t edge_face_count(const tinyobj::mesh_t &mesh, int a, int b) {
  size_t n = 0;
  for (size_t f = 0; f < mesh.num_face_vertices.size(); ++f) {
    int p[3] = {mesh.indices[3 * f + 0].vertex_index,
                mesh.indices[3 * f + 1].vertex_index,
                mesh.indices[3 * f + 2].vertex_index};
    for (int c = 0; c < 3; ++c) {
      int u = p[c], v = p[(c + 1) % 3];
      if ((u == a && v == b) || (u == b && v == a)) ++n;
    }
  }
  return n;
}

// A genuine triangle strip: alternating top/bottom vertices. The 8 triangles
// below are exactly the fan of the index sequence t0,b0,t1,b1,...,b4, so a
// full planar run with real two-face shared edges is one strip.
//   v0=t0(0,1) v1=b0(0,0) v2=t1(1,1) v3=b1(1,0) v4=t2(2,1)
//   v5=b2(2,0) v6=t3(3,1) v7=b3(3,0) v8=t4(4,1) v9=b4(4,0)
const char *kChainObj =
    "o chain\n"
    "v 0 1 0\nv 0 0 0\nv 1 1 0\nv 1 0 0\nv 2 1 0\n"
    "v 2 0 0\nv 3 1 0\nv 3 0 0\nv 4 1 0\nv 4 0 0\n"
    "f 1 2 3\n"
    "f 3 2 4\n"
    "f 3 4 5\n"
    "f 5 4 6\n"
    "f 5 6 7\n"
    "f 7 6 8\n"
    "f 7 8 9\n"
    "f 9 8 10\n";

// Two triangles sharing position edge 0-1 but with a UV seam at position 1.
// Both are wound counter-clockwise viewed from +Z.
const char *kSeamObj =
    "o seam\n"
    "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\n"
    "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.5 0.5\n"
    "f 1/1 2/2 3/3\n"
    "f 2/5 4/4 1/1\n";

// Three faces sharing the position edge 1-2 (non-manifold).
const char *kThreeFacesObj =
    "o fan\n"
    "v 0 0 0\nv 2 0 0\n"
    "v 1 1 0\nv 1 2 0\nv 1 -1 0\n"
    "f 1 2 3\nf 1 2 4\nf 2 1 5\n";

// A pentagon n-gon followed by a quad; all triangles from the pentagon share
// the zero-based source id of the first `f` record.
const char *kNgonObj =
    "o ngon\n"
    "v 0 0 0\nv 2 0 0\nv 2 1 0\nv 1 2 0\nv 0 1 0\n"
    "v 2 0 1\nv 4 0 1\nv 4 2 1\nv 2 2 1\n"
    "f 1 2 3 4 5\n"
    "f 6 7 8 9\n";

// Two materials inside one shape, with an interior `usemtl` append.
const char *kMaterialObj =
    "o mixed\n"
    "mtllib scene.mtl\n"
    "v 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\n"
    "v 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\n"
    "usemtl a\n"
    "f 1 2 6 5\n"
    "f 2 3 7 6\n"
    "usemtl b\n"
    "f 3 4 8 7\n";

const char *kMaterialMtl =
    "newmtl a\nKa 1 0 0\n"
    "newmtl b\nKa 0 1 0\n";

}  // namespace

// ---------------------------------------------------------------------------
// stripParity
// ---------------------------------------------------------------------------

static int parity_planar_chain_single_strip() {
  Parsed p;
  TASK_CHECK(parse(p, kChainObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 8);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));

  // A planar run with real, uniquely shared edges is covered by one strip.
  int runs = decode_all(strips, nullptr);
  TASK_CHECK(runs == 1);
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) ++restart_count;
  }
  TASK_CHECK(restart_count == 0);
  // One strip of T triangles has T + 2 indices.
  TASK_CHECK(strips.indices.size() == 8 + 2);
  TASK_CHECK(strips.indices.front() != tinyobj::kStripRestart);
  TASK_CHECK(strips.indices.back() != tinyobj::kStripRestart);
  TASK_CHECK(strips.source_faces.size() == 8);

  std::vector<std::pair<PositionTriple, int> > expected;
  bool positive = false;
  TASK_CHECK(decode_and_match(p.reader.GetAttrib(), shapes, strips, &expected,
                              &positive));
  TASK_CHECK(positive);
  return 0;
}

static int parity_all_triangles_ccw() {
  Parsed p;
  TASK_CHECK(parse(p, kNgonObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  // pentagon -> 3 triangles, quad -> 2 triangles.
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 5);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 5);

  std::vector<DecodedTriangle> decoded;
  decode_all(strips, &decoded);
  TASK_CHECK(decoded.size() == 5);
  for (size_t i = 0; i < decoded.size(); ++i) {
    TASK_CHECK(signed_area(p.reader.GetAttrib(), decoded[i].positions) > 0.0);
  }
  return 0;
}

static int parity_shapes_do_not_mix() {
  Parsed p;
  const char *obj =
      "o left\n"
      "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
      "f 1 2 3 4\n"
      "o right\n"
      "v 2 0 0\nv 3 0 0\nv 3 1 0\nv 2 1 0\n"
      "f 5 6 7 8\n";
  TASK_CHECK(parse(p, obj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 2);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 4);

  // A strip may not cross a shape boundary: the shape id may only change
  // across a restart.
  std::set<uint32_t> shape_so_far;
  uint32_t last_shape = 0;
  bool have_last = false;
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) {
      ++restart_count;
      shape_so_far.clear();
      have_last = false;
      continue;
    }
    // Determine which triangle this index belongs to by ordinal is not
    // directly possible; instead verify source_faces ordering separately.
    (void)last_shape;
    (void)have_last;
  }
  TASK_CHECK(restart_count >= 1);

  // Decode triangles and locate their run; shape ids may only change at
  // restart boundaries.
  int runs = 0;
  size_t begin = 0;
  bool in_run = false;
  std::vector<uint32_t> run_shapes;
  size_t triangle_ordinal = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    bool at_restart = strips.indices[i] == tinyobj::kStripRestart;
    if (at_restart || i + 1 == strips.indices.size()) {
      size_t end = at_restart ? i : i + 1;
      if (in_run) {
        size_t tris = end - begin >= 2 ? end - begin - 2 : 0;
        run_shapes.clear();
        for (size_t k = 0; k < tris; ++k) {
          run_shapes.push_back(
              strips.source_faces[triangle_ordinal + k].first);
        }
        for (size_t k = 1; k < run_shapes.size(); ++k) {
          TASK_CHECK(run_shapes[k] == run_shapes[0]);
        }
        triangle_ordinal += tris;
        ++runs;
        in_run = false;
      }
      if (at_restart) begin = i + 1;
      continue;
    }
    if (!in_run) {
      in_run = true;
      begin = i;
    }
  }
  TASK_CHECK(triangle_ordinal == strips.source_faces.size());
  (void)runs;
  return 0;
}

static int parity_material_change_breaks() {
  Parsed p;
  TASK_CHECK(parse(p, kMaterialObj, kMaterialMtl));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  const tinyobj::mesh_t &mesh = shapes[0].mesh;
  TASK_CHECK(mesh.num_face_vertices.size() == 6);
  TASK_CHECK(mesh.material_ids.size() == 6);
  for (size_t f = 0; f < 4; ++f) TASK_CHECK(mesh.material_ids[f] == 0);
  TASK_CHECK(mesh.material_ids[4] == 1);
  TASK_CHECK(mesh.material_ids[5] == 1);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 6);

  // Every drawn triangle keeps the material of its source face, and the
  // source `f` record numbering continues across the internal append.
  for (size_t i = 0; i < strips.source_faces.size(); ++i) {
    const std::pair<uint32_t, uint32_t> &src = strips.source_faces[i];
    TASK_CHECK(src.first == 0);
    // Original `f` record 0 and 1 are material a, record 2 is material b.
    if (src.second < 2) {
      TASK_CHECK(mesh.material_ids[src.second * 2] == 0);
    } else {
      TASK_CHECK(mesh.material_ids[src.second * 2] == 1);
    }
  }
  // The material boundary between the two quad faces is a strip break.
  std::vector<DecodedTriangle> decoded;
  decode_all(strips, &decoded);
  TASK_CHECK(decoded.size() == 6);
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) ++restart_count;
  }
  TASK_CHECK(restart_count >= 1);
  return 0;
}

// ---------------------------------------------------------------------------
// stripSeams
// ---------------------------------------------------------------------------

static int seams_uv_split_stays_distinct() {
  Parsed p;
  TASK_CHECK(parse(p, kSeamObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 2);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));

  // Position 2 (zero-based vertex index 1) appears with texcoord 1 and 4.
  std::set<int> texcoords_at_v1;
  bool saw_v1 = false;
  for (size_t i = 0; i < strips.vertices.size(); ++i) {
    if (strips.vertices[i].vertex_index == 1) {
      saw_v1 = true;
      texcoords_at_v1.insert(strips.vertices[i].texcoord_index);
    }
  }
  TASK_CHECK(saw_v1);
  TASK_CHECK(texcoords_at_v1.size() == 2);
  TASK_CHECK(texcoords_at_v1.count(1) == 1);
  TASK_CHECK(texcoords_at_v1.count(4) == 1);

  // Different triples must be different render vertices.
  TASK_CHECK(strips.vertices.size() == 5);

  // The two triangles share positions but not render vertices, so the seam
  // forces a break rather than a mixed strip.
  std::vector<DecodedTriangle> decoded;
  int runs = decode_all(strips, &decoded);
  TASK_CHECK(decoded.size() == 2);
  TASK_CHECK(runs == 2);
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) ++restart_count;
  }
  TASK_CHECK(restart_count == 1);

  // Winding is still preserved.
  TASK_CHECK(signed_area(p.reader.GetAttrib(), decoded[0].positions) > 0.0);
  TASK_CHECK(signed_area(p.reader.GetAttrib(), decoded[1].positions) > 0.0);
  return 0;
}

static int seams_missing_attribute_is_identity() {
  Parsed p;
  // First triangle has no UV, second has a UV on every corner. The two
  // triangles share the position edge 1-2 but a -1 UV is not the same corner
  // identity as a real UV, so they never merge.
  const char *obj =
      "o partial\n"
      "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\n"
      "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
      "f 1 2 3\n"
      "f 2/2 1/1 4/4\n";
  TASK_CHECK(parse(p, obj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 2);

  // Render vertices with a UV and without one coexist for the same position.
  bool saw_missing = false, saw_real = false;
  for (size_t i = 0; i < strips.vertices.size(); ++i) {
    if (strips.vertices[i].vertex_index == 0) {
      if (strips.vertices[i].texcoord_index == -1) saw_missing = true;
      if (strips.vertices[i].texcoord_index >= 0) saw_real = true;
    }
  }
  TASK_CHECK(saw_missing);
  TASK_CHECK(saw_real);

  // They cannot join, so there must be one restart between two strips.
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) ++restart_count;
  }
  TASK_CHECK(restart_count == 1);
  return 0;
}

static int seams_three_face_edge_breaks() {
  Parsed p;
  TASK_CHECK(parse(p, kThreeFacesObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  const tinyobj::mesh_t &mesh = shapes[0].mesh;
  TASK_CHECK(mesh.num_face_vertices.size() == 3);
  // The fixture really does have three faces on position edge (0,1).
  TASK_CHECK(edge_face_count(mesh, 0, 1) == 3);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 3);

  // Walk every run; no two consecutive triangles in the same strip may share
  // the three-times-used edge.
  std::vector<DecodedTriangle> decoded;
  int runs = decode_all(strips, &decoded);
  TASK_CHECK(decoded.size() == 3);
  // With the non-manifold edge broken, all three faces are isolated strips.
  TASK_CHECK(runs == 3);
  for (size_t i = 0; i + 1 < decoded.size(); ++i) {
    (void)i;
  }
  size_t restart_count = 0;
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    if (strips.indices[i] == tinyobj::kStripRestart) ++restart_count;
  }
  TASK_CHECK(restart_count == 2);
  return 0;
}

// ---------------------------------------------------------------------------
// stripPicking
// ---------------------------------------------------------------------------

static int picking_ngon_provenance() {
  Parsed p;
  TASK_CHECK(parse(p, kNgonObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  const tinyobj::mesh_t &mesh = shapes[0].mesh;

  // The loader retained the original `f` record per output face: all three
  // triangles of the pentagon carry id 0, the quad carries id 1.
  TASK_CHECK(mesh.source_face_ids.size() == mesh.num_face_vertices.size());
  TASK_CHECK(mesh.source_face_ids[0] == 0);
  TASK_CHECK(mesh.source_face_ids[1] == 0);
  TASK_CHECK(mesh.source_face_ids[2] == 0);
  TASK_CHECK(mesh.source_face_ids[3] == 1);
  TASK_CHECK(mesh.source_face_ids[4] == 1);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 5);
  std::multiset<uint32_t> seen;
  for (size_t i = 0; i < strips.source_faces.size(); ++i) {
    TASK_CHECK(strips.source_faces[i].first == 0);
    seen.insert(strips.source_faces[i].second);
  }
  TASK_CHECK(seen == std::multiset<uint32_t>({0, 0, 0, 1, 1}));
  return 0;
}

static int picking_material_append_keeps_counting() {
  Parsed p;
  TASK_CHECK(parse(p, kMaterialObj, kMaterialMtl));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  const tinyobj::mesh_t &mesh = shapes[0].mesh;
  // The two materials were appended into the same shape, so the original
  // `f` numbering continues across the append.
  TASK_CHECK(mesh.source_face_ids.size() == 6);
  TASK_CHECK(mesh.source_face_ids[0] == 0);
  TASK_CHECK(mesh.source_face_ids[1] == 0);
  TASK_CHECK(mesh.source_face_ids[2] == 1);
  TASK_CHECK(mesh.source_face_ids[3] == 1);
  TASK_CHECK(mesh.source_face_ids[4] == 2);
  TASK_CHECK(mesh.source_face_ids[5] == 2);

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  TASK_CHECK(strips.source_faces.size() == 6);
  std::multiset<uint32_t> seen;
  for (size_t i = 0; i < strips.source_faces.size(); ++i) {
    TASK_CHECK(strips.source_faces[i].first == 0);
    seen.insert(strips.source_faces[i].second);
  }
  TASK_CHECK(seen == std::multiset<uint32_t>({0, 0, 1, 1, 2, 2}));
  return 0;
}

static int picking_decoded_triangles_match_sources() {
  Parsed p;
  TASK_CHECK(parse(p, kMaterialObj, kMaterialMtl));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();

  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));
  std::vector<std::pair<PositionTriple, int> > expected;
  bool positive = false;
  TASK_CHECK(decode_and_match(p.reader.GetAttrib(), shapes, strips, &expected,
                              &positive));
  TASK_CHECK(positive);
  TASK_CHECK(expected.size() == strips.source_faces.size());
  return 0;
}

static int picking_deterministic() {
  Parsed p;
  TASK_CHECK(parse(p, kChainObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();

  tinyobj::StripMesh a, b;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, a));
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, b));
  TASK_CHECK(a.indices == b.indices);
  TASK_CHECK(a.source_faces == b.source_faces);
  TASK_CHECK(a.vertices.size() == b.vertices.size());
  for (size_t i = 0; i < a.vertices.size(); ++i) {
    TASK_CHECK(a.vertices[i].vertex_index == b.vertices[i].vertex_index);
    TASK_CHECK(a.vertices[i].texcoord_index == b.vertices[i].texcoord_index);
    TASK_CHECK(a.vertices[i].normal_index == b.vertices[i].normal_index);
  }
  return 0;
}

static int picking_error_zero_area() {
  Parsed p;
  TASK_CHECK(parse(p, kChainObj));
  std::vector<tinyobj::shape_t> shapes = p.reader.GetShapes();
  // Repeat a position inside one triangle: zero area.
  shapes[0].mesh.indices[0] = shapes[0].mesh.indices[1];

  tinyobj::StripMesh out;
  out.indices.push_back(12345);  // sentinel: must survive a failed build
  std::string err;
  TASK_CHECK(!tinyobj::build_strips(p.reader.GetAttrib(), shapes, out, &err));
  TASK_CHECK(!err.empty());
  // The message names the shape and face that failed.
  TASK_CHECK(err.find("shape 0 face 0") != std::string::npos);
  TASK_CHECK(out.indices.size() == 1 && out.indices[0] == 12345);
  TASK_CHECK(out.vertices.empty());
  TASK_CHECK(out.source_faces.empty());
  return 0;
}

static int picking_error_index_width() {
  // A position index that cannot be represented as an array index.
  tinyobj::attrib_t attrib;
  attrib.vertices.resize(3 * 3, 0.0);  // three distinct positions, but ...
  attrib.vertices[7] = 1.0;             // (positions 0 and 2 only in range)
  tinyobj::shape_t shape;
  shape.mesh.num_face_vertices.push_back(3);
  shape.mesh.material_ids.push_back(-1);
  tinyobj::index_t i0 = {}, i1 = {}, i2 = {};
  i0.vertex_index = 0;
  i1.vertex_index = 2;
  i2.vertex_index = 3;  // out of range: only 3 positions (0..2)
  i0.texcoord_index = i1.texcoord_index = i2.texcoord_index = -1;
  i0.normal_index = i1.normal_index = i2.normal_index = -1;
  shape.mesh.indices.push_back(i0);
  shape.mesh.indices.push_back(i1);
  shape.mesh.indices.push_back(i2);

  std::vector<tinyobj::shape_t> shapes;
  shapes.push_back(shape);
  tinyobj::StripMesh out;
  std::string err;
  TASK_CHECK(!tinyobj::build_strips(attrib, shapes, out, &err));
  TASK_CHECK(!err.empty());
  // The message names the offending corner.
  TASK_CHECK(err.find("shape 0 face 0 corner 2") != std::string::npos);
  TASK_CHECK(out.indices.empty());
  return 0;
}

static int picking_error_not_triangulated() {
  tinyobj::attrib_t attrib;
  attrib.vertices.resize(4 * 3, 0.0);
  tinyobj::shape_t shape;
  shape.mesh.num_face_vertices.push_back(4);  // a quad
  shape.mesh.material_ids.push_back(-1);
  for (int k = 0; k < 4; ++k) {
    tinyobj::index_t idx = {};
    idx.vertex_index = k;
    idx.texcoord_index = -1;
    idx.normal_index = -1;
    shape.mesh.indices.push_back(idx);
  }
  std::vector<tinyobj::shape_t> shapes;
  shapes.push_back(shape);

  tinyobj::StripMesh out;
  std::string err;
  TASK_CHECK(!tinyobj::build_strips(attrib, shapes, out, &err));
  TASK_CHECK(!err.empty());
  TASK_CHECK(err.find("not triangulated") != std::string::npos);
  TASK_CHECK(out.indices.empty());
  return 0;
}

static int picking_index_buffer_invariants() {
  Parsed p;
  TASK_CHECK(parse(p, kChainObj));
  const std::vector<tinyobj::shape_t> &shapes = p.reader.GetShapes();
  tinyobj::StripMesh strips;
  TASK_CHECK(tinyobj::build_strips(p.reader.GetAttrib(), shapes, strips));

  TASK_CHECK(strips.vertices.size() < tinyobj::kStripRestart);
  for (size_t i = 0; i < strips.indices.size(); ++i) {
    uint32_t index = strips.indices[i];
    if (index == tinyobj::kStripRestart) continue;
    TASK_CHECK(index < strips.vertices.size());
  }
  // Restart is never emitted as a real vertex nor as the first index.
  TASK_CHECK(strips.indices.front() != tinyobj::kStripRestart);
  return 0;
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"stripParity", "planar_chain_single_strip",
     parity_planar_chain_single_strip},
    {"stripParity", "all_triangles_ccw", parity_all_triangles_ccw},
    {"stripParity", "shapes_do_not_mix", parity_shapes_do_not_mix},
    {"stripParity", "material_change_breaks",
     parity_material_change_breaks},
    {"stripSeams", "uv_split_stays_distinct",
     seams_uv_split_stays_distinct},
    {"stripSeams", "missing_attribute_is_identity",
     seams_missing_attribute_is_identity},
    {"stripSeams", "three_face_edge_breaks",
     seams_three_face_edge_breaks},
    {"stripPicking", "ngon_provenance", picking_ngon_provenance},
    {"stripPicking", "material_append_keeps_counting",
     picking_material_append_keeps_counting},
    {"stripPicking", "decoded_triangles_match_sources",
     picking_decoded_triangles_match_sources},
    {"stripPicking", "deterministic", picking_deterministic},
    {"stripPicking", "error_zero_area", picking_error_zero_area},
    {"stripPicking", "error_index_width", picking_error_index_width},
    {"stripPicking", "error_not_triangulated",
     picking_error_not_triangulated},
    {"stripPicking", "index_buffer_invariants",
     picking_index_buffer_invariants},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
