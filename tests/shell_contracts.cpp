// Contract tests for ON_OrientBrepShells / ON_EvaluateShellFace.
//
// Registered in three groups (orientation, nesting, publication) through the
// task_support/check.h harness.  There is deliberately no main() here.
#include "task_support/check.h"

#include "opennurbs.h"
#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"
#include "opennurbs_shell_integrals_internal.h"

#include <cmath>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace {

constexpr double kTol = 1e-8;

// ---------------------------------------------------------------------------
// Geometry builders
// ---------------------------------------------------------------------------

ON_Brep* make_box(
  double x0, double y0, double z0,
  double x1, double y1, double z1
  )
{
  const ON_3dPoint p[8] = {
    ON_3dPoint(x0,y0,z0), ON_3dPoint(x1,y0,z0),
    ON_3dPoint(x1,y1,z0), ON_3dPoint(x0,y1,z0),
    ON_3dPoint(x0,y0,z1), ON_3dPoint(x1,y0,z1),
    ON_3dPoint(x1,y1,z1), ON_3dPoint(x0,y1,z1)
  };
  return ON_BrepBox(p);
}

// Builds closed shells from rectangular NURBS quad faces over a shared
// vertex/edge table, following the exact topology recipe used by ON_BrepBox.
struct QuadShellBuilder
{
  ON_Brep& brep;
  std::map<std::pair<int,int>, int> edge_map;

  explicit QuadShellBuilder(ON_Brep& b) : brep(b) {}

  int add_vertex(const ON_3dPoint& p)
  {
    return brep.NewVertex(p, 0.0).m_vertex_index;
  }

  int edge_for(int a, int b)
  {
    auto key = std::make_pair(std::min(a,b), std::max(a,b));
    auto it = edge_map.find(key);
    if (it != edge_map.end())
      return it->second;
    const int c3i = brep.m_C3.Count();
    brep.m_C3.Append(new ON_LineCurve(brep.m_V[a].point, brep.m_V[b].point));
    ON_BrepEdge& e = brep.NewEdge(brep.m_V[a], brep.m_V[b], c3i, nullptr, 0.0);
    edge_map[key] = e.m_edge_index;
    return e.m_edge_index;
  }

  // v[0..3] = SW, SE, NE, NW.  Takes ownership of "surface".
  void add_face(const int v[4], ON_NurbsSurface* surface)
  {
    const int si = brep.AddSurface(surface);
    ON_BrepFace& face = brep.NewFace(si);
    ON_BrepLoop& loop = brep.NewLoop(ON_BrepLoop::outer, face);
    const ON_Interval su = brep.m_S[si]->Domain(0);
    const ON_Interval sv = brep.m_S[si]->Domain(1);
    const ON_2dPoint p2d[4] = {
      ON_2dPoint(su[0],sv[0]), ON_2dPoint(su[1],sv[0]),
      ON_2dPoint(su[1],sv[1]), ON_2dPoint(su[0],sv[1])
    };
    const ON_Surface::ISO iso[4] = {
      ON_Surface::S_iso, ON_Surface::E_iso, ON_Surface::N_iso, ON_Surface::W_iso
    };
    static const int nextv[4][2] = {{0,1},{1,2},{2,3},{3,0}};
    for (int k = 0; k < 4; ++k)
    {
      const int a = v[nextv[k][0]];
      const int b = v[nextv[k][1]];
      const int ei = edge_for(a, b);
      const bool b_rev = (brep.m_E[ei].m_vi[0] != a);
      const int c2i = brep.AddTrimCurve(new ON_LineCurve(p2d[k], p2d[(k+1)%4]));
      ON_BrepTrim& trim = brep.NewTrim(brep.m_E[ei], b_rev, loop, c2i);
      trim.m_tolerance[0] = 0.0;
      trim.m_tolerance[1] = 0.0;
      trim.m_type = ON_BrepTrim::mated;
      trim.m_iso = iso[k];
    }
    loop.m_pbox.m_min.x = su[0];
    loop.m_pbox.m_min.y = sv[0];
    loop.m_pbox.m_min.z = 0.0;
    loop.m_pbox.m_max.x = su[1];
    loop.m_pbox.m_max.y = sv[1];
    loop.m_pbox.m_max.z = 0.0;
  }

  void add_quad_face(const int v[4])
  {
    add_face(v, ON_NurbsSurfaceQuadrilateral(
      brep.m_V[v[0]].point, brep.m_V[v[1]].point,
      brep.m_V[v[2]].point, brep.m_V[v[3]].point));
  }
};

// A planar NURBS face with non-unit parameter domains, interior knots and
// varying rational weights (degrees elevated to 2/3).  Its Euclidean locus
// stays exactly planar, so the enclosing polyhedron keeps its analytic
// volume while exercising every numerical path in the integrator.
ON_NurbsSurface* fancy_planar_surface(
  const ON_3dPoint& sw,
  const ON_3dPoint& se,
  const ON_3dPoint& ne,
  const ON_3dPoint& nw,
  int variant
  )
{
  ON_NurbsSurface* s = ON_NurbsSurfaceQuadrilateral(sw, se, ne, nw);
  if (nullptr == s)
    return nullptr;
  if (!s->MakeRational())
  {
    delete s;
    return nullptr;
  }
  // Non-uniform interior knots in both directions.
  const ON_Interval du = s->Domain(0);
  const ON_Interval dv = s->Domain(1);
  if (!s->InsertKnot(0, du.ParameterAt(0.37), 1) ||
      !s->InsertKnot(1, dv.ParameterAt(0.61), 1) ||
      !s->IncreaseDegree(0, (variant & 1) ? 3 : 2) ||
      !s->IncreaseDegree(1, (variant & 2) ? 3 : 2))
  {
    delete s;
    return nullptr;
  }
  // Varying rational weights on interior control vertices while keeping the
  // euclidean control points (and therefore the whole planar surface locus)
  // unchanged: set homogeneous CVs H = w * P.  Boundary vertices keep unit
  // weight so the boundary edges stay straight and coincident with their 3d
  // edge curves.  This yields a genuinely rational surface whose weights vary
  // in the interior without moving the face out of its plane.
  for (int i = 0; i < s->CVCount(0); ++i)
  {
    for (int j = 0; j < s->CVCount(1); ++j)
    {
      ON_3dPoint euclidean;
      if (!s->GetCV(i, j, euclidean))
      {
        delete s;
        return nullptr;
      }
      const double weight =
        (i >= 1 && i < s->CVCount(0) - 1 &&
         j >= 1 && j < s->CVCount(1) - 1)
        ? (1.0 + 0.35 * i + 0.17 * j)
        : 1.0;
      if (!s->SetCV(i, j, ON_4dPoint(
            euclidean.x * weight, euclidean.y * weight,
            euclidean.z * weight, weight)))
      {
        delete s;
        return nullptr;
      }
    }
  }
  // Arbitrary, non-unit parameter domains.
  if (!s->SetDomain(0, -2.5, 7.25) || !s->SetDomain(1, 1.5, 10.0))
  {
    delete s;
    return nullptr;
  }
  return s;
}

// Axis aligned box whose faces carry the fancy rational surfaces.
ON_Brep* make_fancy_box(
  double x0, double y0, double z0,
  double x1, double y1, double z1
  )
{
  auto brep = std::make_unique<ON_Brep>();
  QuadShellBuilder b(*brep);
  const int v[8] = {
    b.add_vertex(ON_3dPoint(x0,y0,z0)), b.add_vertex(ON_3dPoint(x1,y0,z0)),
    b.add_vertex(ON_3dPoint(x1,y1,z0)), b.add_vertex(ON_3dPoint(x0,y1,z0)),
    b.add_vertex(ON_3dPoint(x0,y0,z1)), b.add_vertex(ON_3dPoint(x1,y0,z1)),
    b.add_vertex(ON_3dPoint(x1,y1,z1)), b.add_vertex(ON_3dPoint(x0,y1,z1))
  };
  const ON_3dPoint& p0 = brep->m_V[v[0]].point;
  const ON_3dPoint& p1 = brep->m_V[v[1]].point;
  const ON_3dPoint& p2 = brep->m_V[v[2]].point;
  const ON_3dPoint& p3 = brep->m_V[v[3]].point;
  const ON_3dPoint& p4 = brep->m_V[v[4]].point;
  const ON_3dPoint& p5 = brep->m_V[v[5]].point;
  const ON_3dPoint& p6 = brep->m_V[v[6]].point;
  const ON_3dPoint& p7 = brep->m_V[v[7]].point;
  struct Face { int idx[4]; const ON_3dPoint* c[4]; };
  const Face faces[6] = {
    {{v[0],v[1],v[5],v[4]}, {&p0,&p1,&p5,&p4}},
    {{v[1],v[2],v[6],v[5]}, {&p1,&p2,&p6,&p5}},
    {{v[2],v[3],v[7],v[6]}, {&p2,&p3,&p7,&p6}},
    {{v[3],v[0],v[4],v[7]}, {&p3,&p0,&p4,&p7}},
    {{v[3],v[2],v[1],v[0]}, {&p3,&p2,&p1,&p0}},
    {{v[4],v[5],v[6],v[7]}, {&p4,&p5,&p6,&p7}}
  };
  for (int f = 0; f < 6; ++f)
  {
    ON_NurbsSurface* surface = fancy_planar_surface(
      *faces[f].c[0], *faces[f].c[1], *faces[f].c[2], *faces[f].c[3], f);
    if (nullptr == surface)
      return nullptr;
    b.add_face(faces[f].idx, surface);
  }
  return brep.release();
}

// L-shaped prism: 14 quad faces, non-convex but with a manifold boundary.
ON_Brep* make_l_prism()
{
  auto brep = std::make_unique<ON_Brep>();
  QuadShellBuilder b(*brep);
  ON_3dPoint pts[16];
  const double xy[8][2] = {
    {0,0},{2,0},{4,0},{4,2},{2,2},{2,4},{0,4},{0,2}
  };
  for (int i = 0; i < 8; ++i)
  {
    pts[i] = ON_3dPoint(xy[i][0], xy[i][1], 0.0);
    b.add_vertex(pts[i]);
  }
  for (int i = 0; i < 8; ++i)
  {
    pts[8+i] = ON_3dPoint(xy[i][0], xy[i][1], 2.0);
    b.add_vertex(pts[8+i]);
  }
  const int sides[8][4] = {
    {0,1,9,8},{1,2,10,9},{2,3,11,10},{3,4,12,11},
    {4,5,13,12},{5,6,14,13},{6,7,15,14},{7,0,8,15}
  };
  for (const auto& f : sides) b.add_quad_face(f);
  const int bottom[3][4] = {{0,1,4,7},{1,2,3,4},{7,4,5,6}};
  const int top[3][4]    = {{8,9,12,15},{9,10,11,12},{15,12,13,14}};
  for (const auto& f : bottom) b.add_quad_face(f);
  for (const auto& f : top) b.add_quad_face(f);
  return brep.release();
}

// Six-patch rational quad sphere with the upstream builder's unset
// tolerances zeroed so the BRep passes the validity checks.
ON_Brep* make_quad_sphere(const ON_3dPoint& center, double radius)
{
  std::unique_ptr<ON_Brep> brep(ON_BrepQuadSphere(center, radius, nullptr));
  if (nullptr == brep)
    return nullptr;
  for (int i = 0; i < brep->m_E.Count(); ++i) brep->m_E[i].m_tolerance = 0.0;
  for (int i = 0; i < brep->m_V.Count(); ++i) brep->m_V[i].m_tolerance = 0.0;
  for (int i = 0; i < brep->m_T.Count(); ++i)
  {
    brep->m_T[i].m_tolerance[0] = 0.0;
    brep->m_T[i].m_tolerance[1] = 0.0;
  }
  return brep.release();
}

// Two triangles per face, with face and vertex normals, so the mesh flip
// performed by ON_Brep::FlipFace can be checked index by index.
std::shared_ptr<ON_Mesh> make_face_mesh(const ON_BrepFace& face)
{
  auto mesh = std::make_shared<ON_Mesh>();
  const ON_Interval du = face.Domain(0);
  const ON_Interval dv = face.Domain(1);
  const double us[2] = { du.Min(), du.Max() };
  const double vs[2] = { dv.Min(), dv.Max() };
  for (int j = 0; j < 2; ++j)
    for (int i = 0; i < 2; ++i)
      mesh->SetVertex(mesh->VertexCount(), face.PointAt(us[i], vs[j]));
  mesh->SetTriangle(0, 0, 1, 2);
  mesh->SetTriangle(1, 0, 2, 3);
  if (!mesh->ComputeFaceNormals() || !mesh->ComputeVertexNormals())
    return nullptr;
  return mesh;
}

bool attach_meshes(ON_Brep& brep)
{
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    std::shared_ptr<ON_Mesh> mesh = make_face_mesh(brep.m_F[fi]);
    if (nullptr == mesh)
      return false;
    if (!brep.m_F[fi].SetMesh(ON::render_mesh,
          std::shared_ptr<const ON_Mesh>(mesh)))
      return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Independent reference computations
// ---------------------------------------------------------------------------

struct BoxRegion
{
  double lo[3], hi[3];
  bool contains(const ON_3dPoint& q) const
  {
    for (int k = 0; k < 3; ++k)
      if (!(q[k] > lo[k] && q[k] < hi[k]))
        return false;
    return true;
  }
};

// Analytic outward unit normal of an axis-aligned box face at a sample point.
bool box_face_normal(const ON_Brep& brep, int face_index, ON_3dVector& normal)
{
  const ON_BrepFace& face = brep.m_F[face_index];
  ON_3dPoint p;
  ON_3dVector area;
  if (!ON_EvaluateShellFace(
        face, face.Domain(0).Mid(), face.Domain(1).Mid(), p, area))
    return false;
  normal = area;
  if (!normal.Unitize())
    return false;
  return true;
}

void surface_point_snapshot(const ON_Brep& brep, std::vector<ON_3dPoint>& out)
{
  out.clear();
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    const ON_Surface* s = brep.m_F[fi].SurfaceOf();
    for (int gi = 0; gi <= 3; ++gi)
      for (int gj = 0; gj <= 3; ++gj)
      {
        const double u = s->Domain(0).ParameterAt(gi / 3.0);
        const double v = s->Domain(1).ParameterAt(gj / 3.0);
        out.push_back(s->PointAt(u, v));
      }
  }
}

ON_3dPoint face_center(const ON_Brep& brep, int fi)
{
  const ON_BrepFace& f = brep.m_F[fi];
  return f.PointAt(f.Domain(0).Mid(), f.Domain(1).Mid());
}

// ---------------------------------------------------------------------------
// orientation group
// ---------------------------------------------------------------------------

int case_local_scramble()
{
  std::unique_ptr<ON_Brep> brep(make_box(0,0,0, 2,3,4));
  brep->FlipFace(brep->m_F[2]);
  brep->FlipFace(brep->m_F[4]);
  TASK_CHECK(attach_meshes(*brep));

  ON_ShellOrientationReport report;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, report, nullptr));
  TASK_CHECK(brep->IsSolid());
  TASK_CHECK(brep->SolidOrientation() == 1);
  TASK_CHECK(report.signed_volume.size() == 1);
  TASK_CHECK(std::fabs(report.signed_volume[0] - 24.0) < 1e-7);
  TASK_CHECK(report.face_shell == std::vector<int>(6, 0));
  TASK_CHECK(report.parent == std::vector<int>{-1});
  TASK_CHECK(report.depth == std::vector<int>{0});

  // Every outward normal of the now exterior box must point away from its
  // center, checked against the analytic box geometry.
  const ON_3dPoint center(1, 1.5, 2);
  for (int fi = 0; fi < 6; ++fi)
  {
    const ON_3dPoint c = face_center(*brep, fi);
    const ON_3dVector outward = c - center;
    ON_3dVector n;
    TASK_CHECK(box_face_normal(*brep, fi, n));
    TASK_CHECK(outward * n > 0.9);
  }
  return 0;
}

int case_whole_shell_reversed()
{
  std::unique_ptr<ON_Brep> brep(make_box(0,0,0, 3,3,3));
  // Reversing every face keeps the trim pairing coherent but turns the whole
  // shell inward (a globally reversed, still oriented manifold).
  for (int fi = 0; fi < 6; ++fi)
    brep->FlipFace(brep->m_F[fi]);
  bool oriented = false;
  bool boundary = true;
  TASK_CHECK(brep->IsManifold(&oriented, &boundary));
  TASK_CHECK(oriented);
  TASK_CHECK(!boundary);
  for (int fi = 0; fi < 6; ++fi)
    TASK_CHECK(brep->m_F[fi].m_bRev);

  ON_ShellOrientationReport report;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, report, nullptr));
  TASK_CHECK(brep->IsSolid());
  TASK_CHECK(brep->SolidOrientation() == 1);
  TASK_CHECK(std::fabs(report.signed_volume[0] - 27.0) < 1e-7);
  // The globally reversed shell is turned back outward, restoring the
  // natural box face orientation flags.
  for (int fi = 0; fi < 6; ++fi)
    TASK_CHECK(!brep->m_F[fi].m_bRev);

  const ON_3dPoint center(1.5, 1.5, 1.5);
  for (int fi = 0; fi < 6; ++fi)
  {
    ON_3dVector n;
    TASK_CHECK(box_face_normal(*brep, fi, n));
    TASK_CHECK((face_center(*brep, fi) - center) * n > 0.9);
  }
  return 0;
}

int case_fancy_rational_parameters()
{
  std::unique_ptr<ON_Brep> brep(make_fancy_box(0,0,0, 2,5,7));
  // Prove the coverage: non-unit domains, interior knots, varying weights.
  const ON_NurbsSurface* s = ON_NurbsSurface::Cast(brep->m_F[0].SurfaceOf());
  TASK_CHECK(s != nullptr);
  TASK_CHECK(s->SpanCount(0) > 1 && s->SpanCount(1) > 1);
  TASK_CHECK(s->Domain(0).Min() != 0.0 || s->Domain(1).Min() != 0.0);
  double wmin = 1e300, wmax = 0.0;
  for (int i = 0; i < s->CVCount(0); ++i)
    for (int j = 0; j < s->CVCount(1); ++j)
    {
      const double w = s->Weight(i, j);
      wmin = std::min(wmin, w);
      wmax = std::max(wmax, w);
    }
  TASK_CHECK(wmax > wmin * 1.5);
  TASK_CHECK(s->Degree(0) >= 2 && s->Degree(1) >= 2);

  brep->FlipFace(brep->m_F[1]);
  brep->FlipFace(brep->m_F[3]);
  ON_ShellOrientationReport report;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, report, nullptr));
  // Analytic box volume, independent of the rational parameterization.
  TASK_CHECK(std::fabs(report.signed_volume[0] - 70.0) < 1e-6);
  TASK_CHECK(brep->SolidOrientation() == 1);

  // A second, looser-tolerance run must reach the same orientation decision
  // and a volume consistent with its own accuracy budget: the sign-based
  // decision cannot depend on knot spacing or parameter scale.
  ON_ShellOrientationReport report2;
  TASK_CHECK(ON_OrientBrepShells(*brep, 1e-4, 14, report2, nullptr));
  TASK_CHECK(report2.depth == report.depth);
  TASK_CHECK(report2.parent == report.parent);
  const double loose_budget = 1e-4 * 70.0;
  TASK_CHECK(std::fabs(report2.signed_volume[0] - 70.0) < 10.0 * loose_budget);
  return 0;
}

int case_mesh_and_surface_sync()
{
  std::unique_ptr<ON_Brep> brep(make_box(0,0,0, 4,4,4));
  TASK_CHECK(attach_meshes(*brep));
  const int scrambled_face = 2;
  const int untouched_face = 0;

  // Reference mesh state on the correctly oriented box.
  const ON_Mesh* ref = brep->m_F[scrambled_face].SharedMesh(ON::render_mesh).get();
  TASK_CHECK(ref != nullptr);
  const ON_MeshFace ref_face0 = ref->m_F[0];
  const ON_3fVector ref_fn0 = ref->m_FN[0];
  const ON_3fVector ref_vn0 = ref->m_N[0];
  const ON_Mesh* untouched_ref =
    brep->m_F[untouched_face].SharedMesh(ON::render_mesh).get();
  const ON_MeshFace untouched_face0 = untouched_ref->m_F[0];

  std::vector<ON_3dPoint> surface_before;
  surface_point_snapshot(*brep, surface_before);
  std::vector<int> si_before;
  for (int fi = 0; fi < brep->m_F.Count(); ++fi)
    si_before.push_back(brep->m_F[fi].m_si);

  // One local scramble: FlipFace must reverse the mesh winding/normals.
  brep->FlipFace(brep->m_F[scrambled_face]);
  const ON_Mesh* scrambled =
    brep->m_F[scrambled_face].SharedMesh(ON::render_mesh).get();
  TASK_CHECK(scrambled == ref);
  TASK_CHECK(scrambled->m_F[0].vi[1] != ref_face0.vi[1] ||
             scrambled->m_F[0].vi[2] != ref_face0.vi[2]);
  TASK_CHECK(std::fabs(scrambled->m_FN[0].x + ref_fn0.x) < 1e-5);
  TASK_CHECK(std::fabs(scrambled->m_N[0].x + ref_vn0.x) < 1e-5);

  ON_ShellOrientationReport report;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, report, nullptr));

  // The entry point flips the scrambled face back through FlipFace, so the
  // final display mesh has the original triangle corner order and normals.
  const ON_Mesh* after =
    brep->m_F[scrambled_face].SharedMesh(ON::render_mesh).get();
  TASK_CHECK(after != nullptr);
  TASK_CHECK(after->m_F[0].vi[0] == ref_face0.vi[0]);
  TASK_CHECK(after->m_F[0].vi[1] == ref_face0.vi[1]);
  TASK_CHECK(after->m_F[0].vi[2] == ref_face0.vi[2]);
  TASK_CHECK(after->m_F[0].vi[3] == ref_face0.vi[3]);
  TASK_CHECK(std::fabs(after->m_FN[0].x - ref_fn0.x) < 1e-5);
  TASK_CHECK(std::fabs(after->m_FN[0].y - ref_fn0.y) < 1e-5);
  TASK_CHECK(std::fabs(after->m_FN[0].z - ref_fn0.z) < 1e-5);
  TASK_CHECK(std::fabs(after->m_N[0].x - ref_vn0.x) < 1e-5);

  // A face that never needed flipping keeps exactly its mesh corner order.
  const ON_Mesh* untouched_after =
    brep->m_F[untouched_face].SharedMesh(ON::render_mesh).get();
  TASK_CHECK(untouched_after->m_F[0].vi[0] == untouched_face0.vi[0]);
  TASK_CHECK(untouched_after->m_F[0].vi[1] == untouched_face0.vi[1]);
  TASK_CHECK(untouched_after->m_F[0].vi[2] == untouched_face0.vi[2]);

  // Shared surface geometry, surface indices and parameterization are intact.
  std::vector<ON_3dPoint> surface_after;
  surface_point_snapshot(*brep, surface_after);
  TASK_CHECK(surface_after.size() == surface_before.size());
  for (size_t k = 0; k < surface_after.size(); ++k)
    TASK_CHECK(surface_after[k].DistanceTo(surface_before[k]) < 1e-10);
  for (int fi = 0; fi < brep->m_F.Count(); ++fi)
    TASK_CHECK(brep->m_F[fi].m_si == si_before[fi]);
  return 0;
}

int case_failure_preserves_brep_and_report()
{
  std::unique_ptr<ON_Brep> brep(make_box(0,0,0, 1,1,1));
  brep->FlipFace(brep->m_F[2]);
  TASK_CHECK(attach_meshes(*brep));

  ON_ShellOrientationReport good;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, good, nullptr));
  const std::vector<int> shell_snapshot = good.face_shell;
  const std::vector<double> volume_snapshot = good.signed_volume;
  // Reference mesh state after the successful orientation; rejected calls must
  // leave it exactly as it is now.
  const ON_Mesh* mesh_before = brep->m_F[2].SharedMesh(ON::render_mesh).get();
  const ON_MeshFace face_before = mesh_before->m_F[0];

  // Out-of-range tolerance must be rejected without touching anything.
  ON_ShellOrientationReport rejected;
  TASK_CHECK(!ON_OrientBrepShells(*brep, -1.0, 14, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*brep, 1e-12, 14, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*brep, kTol, 0, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*brep, kTol, 21, rejected, nullptr));
  TASK_CHECK(brep->IsSolid());
  TASK_CHECK(brep->SolidOrientation() == 1);
  TASK_CHECK(good.face_shell == shell_snapshot);
  TASK_CHECK(good.signed_volume == volume_snapshot);
  const ON_Mesh* mesh_after = brep->m_F[2].SharedMesh(ON::render_mesh).get();
  TASK_CHECK(mesh_after == mesh_before);
  TASK_CHECK(mesh_after->m_F[0].vi[0] == face_before.vi[0]);
  TASK_CHECK(mesh_after->m_F[0].vi[1] == face_before.vi[1]);
  TASK_CHECK(mesh_after->m_F[0].vi[2] == face_before.vi[2]);

  // Empty BRep is rejected as well.
  ON_Brep empty;
  ON_ShellOrientationReport empty_report;
  TASK_CHECK(!ON_OrientBrepShells(empty, kTol, 14, empty_report, nullptr));
  return 0;
}

int case_idempotent_and_eval()
{
  std::unique_ptr<ON_Brep> brep(make_box(0,0,0, 2,2,2));
  brep->FlipFace(brep->m_F[3]);
  ON_ShellOrientationReport first;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, first, nullptr));
  const auto m_bRev_first = brep->m_F[0].m_bRev;

  ON_ShellOrientationReport second;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, second, nullptr));
  TASK_CHECK(first.face_shell == second.face_shell);
  TASK_CHECK(first.parent == second.parent);
  TASK_CHECK(first.depth == second.depth);
  TASK_CHECK(first.signed_volume == second.signed_volume);
  TASK_CHECK(brep->m_F[0].m_bRev == m_bRev_first);
  TASK_CHECK(brep->SolidOrientation() == 1);

  // ON_EvaluateShellFace matches Ev1Der including the m_bRev sign.
  const ON_BrepFace& face = brep->m_F[1];
  const double u = face.Domain(0).ParameterAt(0.31);
  const double v = face.Domain(1).ParameterAt(0.67);
  ON_3dPoint p;
  ON_3dVector area;
  TASK_CHECK(ON_EvaluateShellFace(face, u, v, p, area));
  ON_3dPoint expected_p;
  ON_3dVector du, dv;
  TASK_CHECK(face.Ev1Der(u, v, expected_p, du, dv));
  ON_3dVector expected_area = ON_CrossProduct(du, dv);
  if (face.m_bRev) expected_area = -expected_area;
  TASK_CHECK(p.DistanceTo(expected_p) < 1e-10);
  TASK_CHECK((area - expected_area).Length() < 1e-9);
  TASK_CHECK(area.Length() > 0.0);

  // Failure leaves the outputs untouched.
  ON_3dPoint sentinel_p(7, 8, 9);
  ON_3dVector sentinel_a(1, 2, 3);
  ON_3dPoint out_p = sentinel_p;
  ON_3dVector out_a = sentinel_a;
  TASK_CHECK(!ON_EvaluateShellFace(face, std::nan(""), v, out_p, out_a));
  TASK_CHECK(out_p.DistanceTo(sentinel_p) == 0.0);
  TASK_CHECK((out_a - sentinel_a).Length() == 0.0);
  return 0;
}

// ---------------------------------------------------------------------------
// nesting group
// ---------------------------------------------------------------------------

int case_three_level_nesting()
{
  std::unique_ptr<ON_Brep> outer(make_box(0,0,0, 10,10,10));
  std::unique_ptr<ON_Brep> middle(make_box(2,2,2, 8,8,8));
  std::unique_ptr<ON_Brep> inner(make_box(4,4,4, 6,6,6));
  outer->Append(*middle);
  outer->Append(*inner);
  outer->FlipFace(outer->m_F[1]);
  outer->FlipFace(outer->m_F[9]);
  outer->FlipFace(outer->m_F[16]);

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*outer, kTol, 20, r, nullptr));
  TASK_CHECK(r.signed_volume.size() == 3);
  TASK_CHECK(r.parent == (std::vector<int>{-1, 0, 1}));
  TASK_CHECK(r.depth == (std::vector<int>{0, 1, 2}));
  TASK_CHECK(std::fabs(r.signed_volume[0] - 1000.0) < 1e-6);
  TASK_CHECK(std::fabs(r.signed_volume[1] + 216.0) < 1e-6);
  TASK_CHECK(std::fabs(r.signed_volume[2] - 8.0) < 1e-7);
  TASK_CHECK((int)r.face_shell.size() == outer->m_F.Count());

  // The depth-1 cavity shell (faces 6..11) points into its geometric
  // interior: every normal must point toward the shared center (5,5,5).
  const ON_3dPoint cavity_center(5, 5, 5);
  for (int fi = 6; fi < 12; ++fi)
  {
    ON_3dVector n;
    TASK_CHECK(box_face_normal(*outer, fi, n));
    const ON_3dVector toward_center = cavity_center - face_center(*outer, fi);
    TASK_CHECK(toward_center * n > 0.9 * toward_center.Length());
  }
  return 0;
}

int case_multiple_outer_roots()
{
  std::unique_ptr<ON_Brep> a(make_box(0,0,0, 2,2,2));
  std::unique_ptr<ON_Brep> b(make_box(8,8,8, 11,12,13));
  a->Append(*b);
  a->FlipFace(a->m_F[10]);

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*a, kTol, 20, r, nullptr));
  TASK_CHECK(r.signed_volume.size() == 2);
  TASK_CHECK(r.parent == (std::vector<int>{-1, -1}));
  TASK_CHECK(r.depth == (std::vector<int>{0, 0}));
  TASK_CHECK(std::fabs(r.signed_volume[0] - 8.0) < 1e-7);
  // Second box spans (8..11) x (8..12) x (8..13): 3 x 4 x 5 = 60.
  TASK_CHECK(std::fabs(r.signed_volume[1] - 60.0) < 1e-6);
  return 0;
}

int case_bbox_overlap_without_containment()
{
  std::unique_ptr<ON_Brep> lshell(make_l_prism());
  // Small box sitting in the L notch: wholly inside the L bounding box but
  // outside the L material.
  std::unique_ptr<ON_Brep> notch(make_box(2.75,2.75,0.75, 3.75,3.75,1.25));
  lshell->Append(*notch);
  TASK_CHECK(lshell->IsValid());

  // The two axis-aligned bounding boxes genuinely overlap.
  ON_BoundingBox box_l;
  for (int fi = 0; fi < 14; ++fi)
  {
    ON_BoundingBox fb;
    TASK_CHECK(lshell->m_F[fi].GetBoundingBox(fb, false));
    box_l.Union(fb);
  }
  ON_BoundingBox box_n;
  TASK_CHECK(lshell->m_F[14].GetBoundingBox(box_n, false));
  ON_BoundingBox overlap;
  TASK_CHECK(overlap.Intersection(box_l, box_n));

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*lshell, kTol, 20, r, nullptr));
  TASK_CHECK(r.signed_volume.size() == 2);
  // Neither shell contains the other: two outer roots.
  TASK_CHECK(r.parent == (std::vector<int>{-1, -1}));
  TASK_CHECK(r.depth == (std::vector<int>{0, 0}));
  TASK_CHECK(std::fabs(r.signed_volume[0] - 24.0) < 1e-6);
  TASK_CHECK(std::fabs(r.signed_volume[1] - 0.5) < 1e-7);
  return 0;
}

int case_winding_analytic_box()
{
  std::unique_ptr<ON_Brep> brep(make_box(-3,-2,-1, 4,5,6));
  // Orient first so the shell is geometrically outward.
  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*brep, kTol, 14, r, nullptr));

  const BoxRegion ref{ {-3,-2,-1}, {4,5,6} };
  const ON_3dPoint inside(0.1, 0.2, 0.3);
  const ON_3dPoint outside(4.5, 0.0, 0.0);
  TASK_CHECK(ref.contains(inside));
  TASK_CHECK(!ref.contains(outside));

  for (int pass = 0; pass < 2; ++pass)
  {
    const ON_3dPoint& q = (pass == 0) ? inside : outside;
    double winding = 0.0;
    for (int fi = 0; fi < 6; ++fi)
    {
      unsigned long long budget = 2000000;
      double face_winding = 0.0;
      TASK_CHECK(opennurbs_shell_integrals::adaptive_winding_number(
        brep->m_F[fi], q, 1e-9, budget, face_winding));
      winding += face_winding;
    }
    const double expected = (pass == 0) ? 1.0 : 0.0;
    TASK_CHECK(std::fabs(winding - expected) < 1e-7);
  }

  // Independent high-accuracy volume cross check against the analytic box.
  double volume = 0.0;
  const ON_3dPoint origin(0,0,0);
  for (int fi = 0; fi < 6; ++fi)
  {
    unsigned long long budget = 2000000;
    double face_volume = 0.0;
    TASK_CHECK(opennurbs_shell_integrals::adaptive_signed_volume(
      brep->m_F[fi], origin, 1e-10, budget, face_volume));
    volume += face_volume;
  }
  TASK_CHECK(std::fabs(volume - 7.0 * 7.0 * 7.0) < 1e-6);
  return 0;
}

int case_curved_shell_beats_control_net()
{
  // Radius-3 rational sphere centered at the origin.
  const double radius = 3.0;
  std::unique_ptr<ON_Brep> sphere(
    make_quad_sphere(ON_3dPoint(0,0,0), radius));

  // Bounding box of every homogeneous control point: the control cage extends
  // beyond the spherical locus.
  ON_BoundingBox cage;
  for (int fi = 0; fi < sphere->m_F.Count(); ++fi)
  {
    const ON_NurbsSurface* s =
      ON_NurbsSurface::Cast(sphere->m_F[fi].SurfaceOf());
    TASK_CHECK(s != nullptr && s->IsRational());
    for (int i = 0; i < s->CVCount(0); ++i)
      for (int j = 0; j < s->CVCount(1); ++j)
      {
        ON_3dPoint cv;
        TASK_CHECK(s->GetCV(i, j, cv));
        ON_BoundingBox cb(cv, cv);
        cage.Union(cb);
      }
  }

  // Point outside the sphere but inside the control cage along the diagonal.
  const double q_radius = radius * 1.04;
  ON_3dPoint q(
    q_radius / std::sqrt(3.0), q_radius / std::sqrt(3.0),
    q_radius / std::sqrt(3.0));
  TASK_CHECK(q.x > cage.m_min.x && q.x < cage.m_max.x);
  TASK_CHECK(q.DistanceTo(ON_3dPoint::Origin) > radius);

  ON_ShellOrientationReport sr;
  TASK_CHECK(ON_OrientBrepShells(*sphere, kTol, 14, sr, nullptr));
  const double analytic_sphere_volume =
    (4.0 / 3.0 * ON_PI * radius * radius * radius);
  // The six rational degree-2 patches are a quadric approximation, not an
  // exact sphere; the enclosed volume must be close to the analytic value and
  // repeat to far tighter accuracy than the difference, proving the adaptive
  // integral itself converged rather than inherited the patch error.
  TASK_CHECK(std::fabs(sr.signed_volume[0] - analytic_sphere_volume) < 0.1);
  ON_ShellOrientationReport sr_tight;
  TASK_CHECK(ON_OrientBrepShells(*sphere, 1e-10, 14, sr_tight, nullptr));
  TASK_CHECK(std::fabs(sr_tight.signed_volume[0] - sr.signed_volume[0]) < 1e-6);

  double winding = 0.0;
  for (int fi = 0; fi < sphere->m_F.Count(); ++fi)
  {
    unsigned long long budget = 2000000;
    double fw = 0.0;
    TASK_CHECK(opennurbs_shell_integrals::adaptive_winding_number(
      sphere->m_F[fi], q, 1e-7, budget, fw));
    winding += fw;
  }
  // The control cage/bbox would call this inside; the surface integral
  // correctly reports outside.
  TASK_CHECK(std::fabs(winding) < 0.25);

  // A tiny box around q stays outside the sphere: two disjoint outer roots
  // with overlapping bounding boxes.
  std::unique_ptr<ON_Brep> tiny(make_box(
    q.x - 0.03, q.y - 0.03, q.z - 0.03,
    q.x + 0.03, q.y + 0.03, q.z + 0.03));
  sphere->Append(*tiny);
  ON_ShellOrientationReport r2;
  TASK_CHECK(ON_OrientBrepShells(*sphere, kTol, 14, r2, nullptr));
  TASK_CHECK(r2.depth == (std::vector<int>{0, 0}));
  TASK_CHECK(r2.parent == (std::vector<int>{-1, -1}));
  return 0;
}

// ---------------------------------------------------------------------------
// publication group (consumes examples/shell_orient.cpp output)
// ---------------------------------------------------------------------------

const char* example_path()
{
  return ".task-build/example.3dm";
}

const ON_Brep* first_brep(const ONX_Model& model)
{
  ONX_ModelComponentIterator it(
    model, ON_ModelComponent::Type::ModelGeometry);
  ON_ModelComponentReference ref = it.FirstComponentReference();
  while (!ref.IsEmpty())
  {
    const ON_ModelGeometryComponent* gc =
      ON_ModelGeometryComponent::FromModelComponentRef(ref, nullptr);
    if (gc != nullptr)
    {
      const ON_Brep* brep = ON_Brep::Cast(gc->Geometry(nullptr));
      if (brep != nullptr)
        return brep;
    }
    ref = it.NextComponentReference();
  }
  return nullptr;
}

int case_publication_material_orientation()
{
  ONX_Model model;
  TASK_CHECK(model.Read(example_path(), nullptr));
  const ON_Brep* stored = first_brep(model);
  TASK_CHECK(stored != nullptr);
  TASK_CHECK(stored->IsSolid());
  TASK_CHECK(stored->SolidOrientation() == 1);
  TASK_CHECK(stored->m_F.Count() >= 12);

  // Outer shell faces point outward, cavity faces inward: verify with the
  // analytic box centers baked into the example.
  const ON_3dPoint outer_center(5, 5, 5);
  for (int fi = 0; fi < 6; ++fi)
  {
    ON_3dVector n;
    TASK_CHECK(box_face_normal(*stored, fi, n));
    TASK_CHECK((face_center(*stored, fi) - outer_center) * n > 0.9);
  }
  const ON_3dPoint cavity_center(5, 5, 5);
  for (int fi = 6; fi < 12; ++fi)
  {
    ON_3dVector n;
    TASK_CHECK(box_face_normal(*stored, fi, n));
    TASK_CHECK((cavity_center - face_center(*stored, fi)) * n > 0.9);
  }
  return 0;
}

int case_publication_containment_report()
{
  ONX_Model model;
  TASK_CHECK(model.Read(example_path(), nullptr));
  const ON_Brep* stored = first_brep(model);
  TASK_CHECK(stored != nullptr);

  // Re-run the entry point on the round-tripped model: the report must be
  // reproducible from the .3dm contents.
  ON_ShellOrientationReport report;
  TASK_CHECK(ON_OrientBrepShells(
    const_cast<ON_Brep&>(*stored), kTol, 20, report, nullptr));
  TASK_CHECK(report.signed_volume.size() == 3);
  TASK_CHECK(report.depth == (std::vector<int>{0, 1, 0}));
  TASK_CHECK(report.parent == (std::vector<int>{-1, 0, -1}));
  TASK_CHECK((int)report.face_shell.size() == stored->m_F.Count());
  TASK_CHECK(std::fabs(report.signed_volume[0] - 1000.0) < 1e-5);
  TASK_CHECK(std::fabs(report.signed_volume[1] + 216.0) < 1e-5);
  TASK_CHECK(std::fabs(report.signed_volume[2] - 27.0) < 1e-6);
  TASK_CHECK(stored->IsSolid() && stored->SolidOrientation() == 1);

  // Calling the entry point a second time changes nothing.
  ON_ShellOrientationReport again;
  TASK_CHECK(ON_OrientBrepShells(
    const_cast<ON_Brep&>(*stored), kTol, 20, again, nullptr));
  TASK_CHECK(again.depth == report.depth);
  TASK_CHECK(again.parent == report.parent);
  TASK_CHECK(again.signed_volume == report.signed_volume);
  return 0;
}

int case_publication_meshes_survive()
{
  ONX_Model model;
  TASK_CHECK(model.Read(example_path(), nullptr));
  const ON_Brep* stored = first_brep(model);
  TASK_CHECK(stored != nullptr);
  int with_mesh = 0;
  for (int fi = 0; fi < stored->m_F.Count(); ++fi)
  {
    const auto& mesh = stored->m_F[fi].SharedMesh(ON::render_mesh);
    if (mesh && mesh->FaceCount() > 0)
    {
      ++with_mesh;
      // Stored mesh winding must agree with the material orientation of the
      // face: the geometric normal of triangle 0 aligns with the oriented
      // Su x Sv (m_bRev applied).  This uses only positions and corner order,
      // not cached normal arrays that the archive may omit.
      const ON_BrepFace& face = stored->m_F[fi];
      ON_3dPoint p;
      ON_3dVector area;
      TASK_CHECK(ON_EvaluateShellFace(
        face, face.Domain(0).Mid(), face.Domain(1).Mid(), p, area));
      ON_3dVector face_n = area;
      TASK_CHECK(face_n.Unitize());
      const ON_MeshFace& tri = mesh->m_F[0];
      const ON_3dPoint a = mesh->Vertex(tri.vi[0]);
      const ON_3dPoint b = mesh->Vertex(tri.vi[1]);
      const ON_3dPoint c = mesh->Vertex(tri.vi[2]);
      ON_3dVector triangle_normal = ON_CrossProduct(b - a, c - a);
      TASK_CHECK(triangle_normal.Unitize());
      TASK_CHECK(triangle_normal * face_n > 0.9);
      if (mesh->HasFaceNormals())
      {
        ON_3dVector stored_fn(
          mesh->m_FN[0].x, mesh->m_FN[0].y, mesh->m_FN[0].z);
        TASK_CHECK(stored_fn.Unitize());
        TASK_CHECK(stored_fn * face_n > 0.9);
      }
    }
  }
  // The example attaches a render mesh to every face; when the archive keeps
  // them they all arrive aligned with the final material orientation.
  TASK_CHECK(with_mesh == stored->m_F.Count());
  return 0;
}

} // namespace

extern const struct task_case task_cases[];
const struct task_case task_cases[] = {
  { "orientation", "local_scramble",                case_local_scramble },
  { "orientation", "whole_shell_reversed",          case_whole_shell_reversed },
  { "orientation", "fancy_rational_parameters",     case_fancy_rational_parameters },
  { "orientation", "mesh_and_surface_sync",         case_mesh_and_surface_sync },
  { "orientation", "failure_preserves_brep_report", case_failure_preserves_brep_and_report },
  { "orientation", "idempotent_and_eval",           case_idempotent_and_eval },
  { "nesting",     "three_level_nesting",           case_three_level_nesting },
  { "nesting",     "multiple_outer_roots",          case_multiple_outer_roots },
  { "nesting",     "bbox_overlap_no_containment",   case_bbox_overlap_without_containment },
  { "nesting",     "winding_analytic_box",          case_winding_analytic_box },
  { "nesting",     "curved_shell_beats_control_net",case_curved_shell_beats_control_net },
  { "publication", "material_orientation",          case_publication_material_orientation },
  { "publication", "containment_report",            case_publication_containment_report },
  { "publication", "meshes_survive",                case_publication_meshes_survive }
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
