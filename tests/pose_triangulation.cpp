//
// tests/pose_triangulation.cpp
//
// Regression cases for the offline cross-pose triangulation option
// (TriangulateAcrossPoses, implemented in pose_triangulation.cc).
//
// Registered through task_cases/task_case_count; task_review/driver.c
// supplies main() and task_check().
//

#include <cmath>
#include <string>
#include <vector>

#include "task_review/check.h"
#include "tiny_obj_loader.h"

namespace {

using tinyobj::real_t;

struct Vec3 {
  double x;
  double y;
  double z;
};

Vec3 Sub(Vec3 a, Vec3 b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }

Vec3 Cross(Vec3 a, Vec3 b) {
  return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
              a.x * b.y - a.y * b.x};
}

double Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 Pos(const std::vector<real_t> &v, int idx) {
  const size_t o = 3 * size_t(idx);
  return Vec3{double(v[o]), double(v[o + 1]), double(v[o + 2])};
}

bool LoadPolygons(const std::string &obj, const std::string &mtl,
                  tinyobj::ObjReader *reader) {
  tinyobj::ObjReaderConfig config;
  config.triangulate = false;  // keep polygons, as the option requires
  return reader->ParseFromString(obj, mtl, config) && reader->Valid();
}

// For every source polygon face, the triangles emitted for it must, in each
// pose, be positively oriented, non-degenerate and sum to the source face
// area: complete coverage of the original region without flips, zero-area
// triangles or overlap.
bool CoverageOk(const std::vector<tinyobj::shape_t> &in_shapes,
                const std::vector<tinyobj::shape_t> &out_shapes,
                const std::vector<std::vector<real_t> > &poses) {
  if (in_shapes.size() != out_shapes.size()) return false;
  for (size_t s = 0; s < in_shapes.size(); ++s) {
    const tinyobj::mesh_t &im = in_shapes[s].mesh;
    const tinyobj::mesh_t &om = out_shapes[s].mesh;
    size_t ioff = 0;
    size_t ooff = 0;
    for (size_t f = 0; f < im.num_face_vertices.size(); ++f) {
      const size_t nv = im.num_face_vertices[f];
      if (nv < 3) {
        ioff += nv;
        continue;
      }
      std::vector<int> verts(nv);
      for (size_t c = 0; c < nv; ++c) {
        verts[c] = im.indices[ioff + c].vertex_index;
      }
      for (size_t p = 0; p < poses.size(); ++p) {
        Vec3 nrm = Vec3{0, 0, 0};
        for (size_t c = 0; c < nv; ++c) {
          const Vec3 a = Pos(poses[p], verts[c]);
          const Vec3 b = Pos(poses[p], verts[(c + 1) % nv]);
          nrm.x += (a.y - b.y) * (a.z + b.z);
          nrm.y += (a.z - b.z) * (a.x + b.x);
          nrm.z += (a.x - b.x) * (a.y + b.y);
        }
        const double n2 = Dot(nrm, nrm);
        if (!(n2 > 0.0)) return false;
        double sum = 0.0;
        for (size_t t = 0; t < nv - 2; ++t) {
          const Vec3 a = Pos(poses[p], om.indices[ooff + 3 * t].vertex_index);
          const Vec3 b =
              Pos(poses[p], om.indices[ooff + 3 * t + 1].vertex_index);
          const Vec3 c =
              Pos(poses[p], om.indices[ooff + 3 * t + 2].vertex_index);
          const double d = Dot(Cross(Sub(b, a), Sub(c, a)), nrm);
          if (!(d > 0.0)) return false;  // flipped or zero-area triangle
          sum += d;
        }
        if (std::fabs(sum - n2) > 1e-6 * n2) return false;  // coverage gap
      }
      ioff += nv;
      ooff += 3 * (nv - 2);
    }
    if (ooff != om.indices.size()) return false;
  }
  return true;
}

bool SameCorners(const tinyobj::mesh_t &a, const tinyobj::mesh_t &b) {
  if (a.indices.size() != b.indices.size()) return false;
  for (size_t i = 0; i < a.indices.size(); ++i) {
    if (a.indices[i].vertex_index != b.indices[i].vertex_index ||
        a.indices[i].texcoord_index != b.indices[i].texcoord_index ||
        a.indices[i].normal_index != b.indices[i].normal_index) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// normal: a UV seam prop. Two quads share an edge's vertices but use
// different texcoords on each side; the shared triangulation must carry the
// per-corner position/texcoord/normal indices, material and smoothing group
// into every triangle.
// ---------------------------------------------------------------------------
int UvSeamSharedIndices() {
  const std::string obj =
      "v 0 0 0\n"
      "v 1 0 0\n"
      "v 2 0 0\n"
      "v 0 1 0\n"
      "v 1 1 0\n"
      "v 2 1 0\n"
      "vt 0 0\n"
      "vt 0.5 0\n"
      "vt 0.5 1\n"
      "vt 0 1\n"
      "vt 0.5 0\n"  // seam: same uv as vt 2, different index
      "vt 1 0\n"
      "vt 1 1\n"
      "vt 0.5 1\n"  // seam: same uv as vt 3, different index
      "vn 0 0 1\n"
      "mtllib seam_prop.mtl\n"  // filename ignored; mtl text below is used
      "o seam_prop\n"
      "usemtl mat_a\n"
      "s 3\n"
      "f 1/1/1 2/2/1 5/3/1 4/4/1\n"
      "usemtl mat_b\n"
      "s 5\n"
      "f 2/5/1 3/6/1 6/7/1 5/8/1\n";
  const std::string mtl = "newmtl mat_a\nnewmtl mat_b\n";

  tinyobj::ObjReader reader;
  TASK_CHECK(LoadPolygons(obj, mtl, &reader));
  const tinyobj::attrib_t &attrib = reader.GetAttrib();
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 2);

  std::vector<std::vector<real_t> > poses;
  poses.push_back(attrib.vertices);
  poses.push_back(attrib.vertices);
  for (size_t i = 0; i < poses[1].size(); ++i) {
    poses[1][i] *= 2;  // uniform scale: normalized areas are pose-invariant
  }

  std::vector<tinyobj::shape_t> out;
  std::vector<tinyobj::pose_triangulation_failure_t> failures;
  std::string err;
  TASK_CHECK(tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out,
                                             &failures, &err));
  TASK_CHECK(failures.empty());
  TASK_CHECK(out.size() == 1);
  TASK_CHECK(out[0].name == "seam_prop");

  const tinyobj::mesh_t &m = out[0].mesh;
  TASK_CHECK(m.num_face_vertices.size() == 4);
  for (size_t f = 0; f < 4; ++f) {
    TASK_CHECK(m.num_face_vertices[f] == 3);
  }
  TASK_CHECK(m.indices.size() == 12);

  // Both quads are symmetric in both poses, so the tie is broken by the
  // sorted diagonal sequence: diagonal (corner 0, corner 2) wins.
  const int expect_v[12] = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
  const int expect_vt[12] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
  for (size_t i = 0; i < 12; ++i) {
    TASK_CHECK(m.indices[i].vertex_index == expect_v[i]);
    TASK_CHECK(m.indices[i].texcoord_index == expect_vt[i]);
    TASK_CHECK(m.indices[i].normal_index == 0);
  }

  // Material and smoothing group carried per triangle.
  TASK_CHECK(m.material_ids.size() == 4);
  TASK_CHECK(m.material_ids[0] == 0 && m.material_ids[1] == 0);
  TASK_CHECK(m.material_ids[2] == 1 && m.material_ids[3] == 1);
  TASK_CHECK(m.smoothing_group_ids.size() == 4);
  TASK_CHECK(m.smoothing_group_ids[0] == 3 && m.smoothing_group_ids[1] == 3);
  TASK_CHECK(m.smoothing_group_ids[2] == 5 && m.smoothing_group_ids[3] == 5);

  // Valid coverage in every pose.
  TASK_CHECK(CoverageOk(shapes, out, poses));

  // Deterministic: a second run produces the identical index sequence.
  std::vector<tinyobj::shape_t> out2;
  TASK_CHECK(tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out2,
                                             &failures, &err));
  TASK_CHECK(SameCorners(out[0].mesh, out2[0].mesh));
  return 0;
}

// ---------------------------------------------------------------------------
// normal: a common diagonal is eliminated. Pose A alone would prefer
// diagonal (1, 3) (larger minimum normalized area), but pose B makes corner
// 2 reflex so diagonal (1, 3) leaves the polygon; the shared triangulation
// must fall back to diagonal (0, 2).
// ---------------------------------------------------------------------------
int CommonDiagonalEliminated() {
  const std::string obj =
      "v 3 0 0\n"
      "v 2 1 0\n"
      "v 0 2 0\n"
      "v 0 0 0\n"
      "o flap\n"
      "s 1\n"
      "f 1 2 3 4\n";

  tinyobj::ObjReader reader;
  TASK_CHECK(LoadPolygons(obj, "", &reader));
  const tinyobj::attrib_t &attrib = reader.GetAttrib();
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 1);

  std::vector<std::vector<real_t> > poses;
  poses.push_back(attrib.vertices);
  // Pose B: corner 2 moves inward across diagonal (1, 3), becoming reflex.
  const real_t pose_b[12] = {3, 0, 0, 2, 1, 0, real_t(1.8), real_t(0.5), 0,
                             0, 0, 0};
  poses.push_back(std::vector<real_t>(pose_b, pose_b + 12));

  std::vector<tinyobj::shape_t> out;
  std::vector<tinyobj::pose_triangulation_failure_t> failures;
  std::string err;
  TASK_CHECK(tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out,
                                             &failures, &err));
  TASK_CHECK(out.size() == 1);
  const tinyobj::mesh_t &m = out[0].mesh;
  TASK_CHECK(m.indices.size() == 6);
  TASK_CHECK(m.num_face_vertices.size() == 2);
  TASK_CHECK(m.num_face_vertices[0] == 3 && m.num_face_vertices[1] == 3);

  // Only diagonal (corner 0, corner 2) survives both poses.
  const int expect_v[6] = {0, 1, 2, 0, 2, 3};
  for (size_t i = 0; i < 6; ++i) {
    TASK_CHECK(m.indices[i].vertex_index == expect_v[i]);
    TASK_CHECK(m.indices[i].texcoord_index == -1);
    TASK_CHECK(m.indices[i].normal_index == -1);
  }
  TASK_CHECK(m.smoothing_group_ids.size() == 2);
  TASK_CHECK(m.smoothing_group_ids[0] == 1 && m.smoothing_group_ids[1] == 1);
  TASK_CHECK(m.material_ids.size() == 2);
  TASK_CHECK(m.material_ids[0] == -1 && m.material_ids[1] == -1);

  TASK_CHECK(CoverageOk(shapes, out, poses));
  return 0;
}

// ---------------------------------------------------------------------------
// boundary: no common triangulation exists. The quad's reflex corner sits at
// corner 1 in pose A (only diagonal (1, 3) is internal) and at corner 2 in
// pose B (only diagonal (0, 2) is internal), so the diagonal sets are
// disjoint. The failure must name the shape and face, and neither the input
// nor the caller's existing output may be modified.
// ---------------------------------------------------------------------------
int NoCommonTriangulation() {
  const std::string obj =
      "v 0 0 0\n"
      "v 1 0 0\n"
      "v 0 1 0\n"
      "v 3 0 0\n"
      "v 1.5 0.8 0\n"
      "v 0 2 0\n"
      "v 0 0 0\n"
      "o prop\n"
      "f 1 2 3\n"
      "f 4 5 6 7\n";

  tinyobj::ObjReader reader;
  TASK_CHECK(LoadPolygons(obj, "", &reader));
  const tinyobj::attrib_t &attrib = reader.GetAttrib();
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 2);

  std::vector<std::vector<real_t> > poses;
  poses.push_back(attrib.vertices);
  std::vector<real_t> pose_b = attrib.vertices;
  // Pose B: quad corners become (3,0) (2,1) (1.8,0.5) (0,0); reflex corner
  // moves from corner 1 to corner 2.
  pose_b[3 * 4 + 0] = 2;
  pose_b[3 * 4 + 1] = 1;
  pose_b[3 * 5 + 0] = real_t(1.8);
  pose_b[3 * 5 + 1] = real_t(0.5);
  poses.push_back(pose_b);

  std::vector<tinyobj::shape_t> out(1);
  out[0].name = "sentinel";  // must survive the failed call untouched
  std::vector<tinyobj::pose_triangulation_failure_t> failures;
  std::string err;
  TASK_CHECK(!tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out,
                                              &failures, &err));

  // The failure identifies the shape and the face.
  TASK_CHECK(failures.size() == 1);
  TASK_CHECK(failures[0].shape_index == 0);
  TASK_CHECK(failures[0].face_index == 1);
  TASK_CHECK(!err.empty());

  // Caller's existing output is unchanged.
  TASK_CHECK(out.size() == 1);
  TASK_CHECK(out[0].name == "sentinel");

  // Input is unchanged.
  TASK_CHECK(shapes[0].mesh.num_face_vertices.size() == 2);
  TASK_CHECK(shapes[0].mesh.num_face_vertices[0] == 3);
  TASK_CHECK(shapes[0].mesh.num_face_vertices[1] == 4);
  TASK_CHECK(shapes[0].mesh.indices.size() == 7);
  return 0;
}

// ---------------------------------------------------------------------------
// boundary: a face that degenerates (zero area) in one pose has no valid
// triangulation; and invalid arguments (fewer than 2 poses, mismatched pose
// sizes) are rejected without touching the caller's outputs.
// ---------------------------------------------------------------------------
int DegeneratePoseAndInvalidInput() {
  const std::string obj =
      "v 0 0 0\n"
      "v 1 0 0\n"
      "v 0 1 0\n"
      "o tri\n"
      "f 1 2 3\n";

  tinyobj::ObjReader reader;
  TASK_CHECK(LoadPolygons(obj, "", &reader));
  const tinyobj::attrib_t &attrib = reader.GetAttrib();
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();

  // Pose B collapses the triangle to a single point: no valid triangulation.
  std::vector<std::vector<real_t> > poses;
  poses.push_back(attrib.vertices);
  poses.push_back(std::vector<real_t>(9, 1));

  std::vector<tinyobj::shape_t> out(1);
  out[0].name = "sentinel";
  std::vector<tinyobj::pose_triangulation_failure_t> failures;
  std::string err;
  TASK_CHECK(!tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out,
                                              &failures, &err));
  TASK_CHECK(failures.size() == 1);
  TASK_CHECK(failures[0].shape_index == 0);
  TASK_CHECK(failures[0].face_index == 0);
  TASK_CHECK(out.size() == 1 && out[0].name == "sentinel");

  // Fewer than 2 poses: rejected, outputs untouched.
  std::vector<std::vector<real_t> > one_pose(1, attrib.vertices);
  std::vector<tinyobj::pose_triangulation_failure_t> failures2(1);
  failures2[0].shape_index = 77;
  TASK_CHECK(!tinyobj::TriangulateAcrossPoses(attrib, shapes, one_pose, &out,
                                              &failures2, &err));
  TASK_CHECK(out.size() == 1 && out[0].name == "sentinel");
  TASK_CHECK(failures2.size() == 1 && failures2[0].shape_index == 77);

  // Pose vertex count mismatch: rejected, outputs untouched.
  std::vector<std::vector<real_t> > bad_poses = poses;
  bad_poses[1].pop_back();
  TASK_CHECK(!tinyobj::TriangulateAcrossPoses(attrib, shapes, bad_poses, &out,
                                              &failures2, &err));
  TASK_CHECK(out.size() == 1 && out[0].name == "sentinel");
  TASK_CHECK(failures2.size() == 1 && failures2[0].shape_index == 77);
  return 0;
}

// ---------------------------------------------------------------------------
// compatibility: the original single-frame loading paths are unchanged.
// ---------------------------------------------------------------------------
int SingleFrameLoadingUnchanged() {
  const std::string mesh =
      "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\n"
      "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
      "o plate\ns 7\nf 1/4 2/1 3/2 4/3\n";

  tinyobj::ObjReaderConfig config;
  config.triangulate = false;
  tinyobj::ObjReader reader;
  TASK_CHECK(reader.ParseFromString(mesh, "", config));
  const tinyobj::mesh_t &m = reader.GetShapes().at(0).mesh;
  TASK_CHECK(m.num_face_vertices.at(0) == 4);
  TASK_CHECK(m.indices.at(0).texcoord_index == 3);
  TASK_CHECK(m.smoothing_group_ids.at(0) == 7);

  config.triangulate = true;
  tinyobj::ObjReader triangles;
  TASK_CHECK(triangles.ParseFromString(mesh, "", config));
  TASK_CHECK(triangles.GetShapes().at(0).mesh.indices.size() == 6);
  return 0;
}

// ---------------------------------------------------------------------------
// compatibility: faces that are already triangles pass through with their
// indices identical, line elements are preserved, and a successful call
// clears the failure list.
// ---------------------------------------------------------------------------
int TriangleFacesPassthrough() {
  const std::string obj =
      "v 0 0 0\n"
      "v 1 0 0\n"
      "v 0 1 0\n"
      "v 2 0 0\n"
      "v 2 1 0\n"
      "o tri_pair\n"
      "s 2\n"
      "f 1 2 3\n"
      "f 2 4 5\n"
      "l 1 4\n";

  tinyobj::ObjReader reader;
  TASK_CHECK(LoadPolygons(obj, "", &reader));
  const tinyobj::attrib_t &attrib = reader.GetAttrib();
  const std::vector<tinyobj::shape_t> &shapes = reader.GetShapes();
  TASK_CHECK(shapes.size() == 1);
  TASK_CHECK(shapes[0].lines.indices.size() == 2);

  std::vector<std::vector<real_t> > poses;
  poses.push_back(attrib.vertices);
  poses.push_back(attrib.vertices);
  for (size_t i = 0; i < poses[1].size(); ++i) {
    poses[1][i] = poses[1][i] * real_t(1.5) + real_t(0.25);
  }

  std::vector<tinyobj::shape_t> out;
  std::vector<tinyobj::pose_triangulation_failure_t> failures(1);
  failures[0].face_index = 9;  // must be cleared on success
  std::string err;
  TASK_CHECK(tinyobj::TriangulateAcrossPoses(attrib, shapes, poses, &out,
                                             &failures, &err));
  TASK_CHECK(failures.empty());
  TASK_CHECK(out.size() == 1);
  TASK_CHECK(out[0].name == "tri_pair");
  TASK_CHECK(out[0].lines.indices.size() == 2);
  TASK_CHECK(out[0].lines.indices[0].vertex_index == 0);
  TASK_CHECK(out[0].lines.indices[1].vertex_index == 3);

  // Indices identical to the input; per-face attributes preserved.
  TASK_CHECK(SameCorners(shapes[0].mesh, out[0].mesh));
  TASK_CHECK(out[0].mesh.num_face_vertices.size() == 2);
  TASK_CHECK(out[0].mesh.num_face_vertices[0] == 3);
  TASK_CHECK(out[0].mesh.num_face_vertices[1] == 3);
  TASK_CHECK(out[0].mesh.smoothing_group_ids.size() == 2);
  TASK_CHECK(out[0].mesh.smoothing_group_ids[0] == 2);
  TASK_CHECK(out[0].mesh.smoothing_group_ids[1] == 2);

  TASK_CHECK(CoverageOk(shapes, out, poses));
  return 0;
}

}  // namespace

const task_case task_cases[] = {
    {"normal", "uv_seam_shared_indices", &UvSeamSharedIndices},
    {"normal", "common_diagonal_eliminated", &CommonDiagonalEliminated},
    {"boundary", "no_common_triangulation", &NoCommonTriangulation},
    {"boundary", "degenerate_pose_and_invalid_input",
     &DegeneratePoseAndInvalidInput},
    {"compatibility", "single_frame_loading_unchanged",
     &SingleFrameLoadingUnchanged},
    {"compatibility", "triangle_faces_passthrough", &TriangleFacesPassthrough},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
