//
// Copyright (c) 1993-2026 Robert McNeel & Associates. All rights reserved.
// OpenNURBS, Rhinoceros, and Rhino3D are registered trademarks of Robert
// McNeel & Associates.
//
// THIS SOFTWARE IS PROVIDED "AS IS" WITHOUT EXPRESS OR IMPLIED WARRANTY.
// ALL IMPLIED WARRANTIES OF FITNESS FOR ANY PARTICULAR PURPOSE AND OF
// MERCHANTABILITY ARE HEREBY DISCLAIMED.
//
////////////////////////////////////////////////////////////////
//
// Contract checks for ON_OrientBrepShells / ON_EvaluateShellFace.
//
// Three groups are registered through task_cases and TASK_CHECK:
//   orientation - trim-pair consistency, face eval, meshes, failure
//   nesting     - winding numbers, containment forest, non-convex
//   publication - the .3dm written by examples/shell_orient.cpp
//
// Volumes, winding numbers and face normals are verified against
// analytic boxes and an independent high-order (Gauss-10) integrator
// written here, rather than reusing the production adaptive path.
//
////////////////////////////////////////////////////////////////

#include "../task_support/check.h"

#include "opennurbs.h"
#include "opennurbs_extensions.h"
#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kFourPi = 12.56637061435917295385;

// Independent 10-point Gauss-Legendre rule on [-1,1].
const double g10_x[5] = {
  0.1488743389816312, 0.4333953941292472, 0.6794095682990244,
  0.8650633666889845, 0.9739065285171717
};
const double g10_w[5] = {
  0.2955242247147529, 0.2692667193099963, 0.2190863625159820,
  0.1494513491505806, 0.0666713443086881
};

bool close(double a, double b, double tol)
{
  return std::fabs(a - b) <= tol;
}

bool vec_close(const ON_3dVector& a, const ON_3dVector& b, double tol)
{
  return close(a.x, b.x, tol) && close(a.y, b.y, tol) &&
         close(a.z, b.z, tol);
}

ON_Brep* axis_box(
  const ON_3dPoint& center, const ON_3dVector& size
  )
{
  const ON_3dVector h = 0.5 * size;
  ON_3dPoint p[8];
  p[0] = center + ON_3dVector(-h.x, -h.y, -h.z);
  p[1] = center + ON_3dVector( h.x, -h.y, -h.z);
  p[2] = center + ON_3dVector( h.x,  h.y, -h.z);
  p[3] = center + ON_3dVector(-h.x,  h.y, -h.z);
  p[4] = center + ON_3dVector(-h.x, -h.y,  h.z);
  p[5] = center + ON_3dVector( h.x, -h.y,  h.z);
  p[6] = center + ON_3dVector( h.x,  h.y,  h.z);
  p[7] = center + ON_3dVector(-h.x,  h.y,  h.z);
  return ON_BrepBox(p);
}

// Replace a box face with a degree-2 rational surface whose boundary
// control vertices are unchanged.  The interior control vertices move
// along the face normal by bulge and carry varying positive weights;
// interior knots and an arbitrary parameter domain are added.
void customize_surface(
  ON_Brep& brep, int face_index,
  const ON_Interval& udom, const ON_Interval& vdom,
  double bulge, unsigned seed
  )
{
  ON_BrepFace& face = brep.m_F[face_index];
  const ON_NurbsSurface* old =
    ON_NurbsSurface::Cast(face.SurfaceOf());
  std::unique_ptr<ON_NurbsSurface> srf(
    static_cast<ON_NurbsSurface*>(old->DuplicateSurface()));
  srf->IncreaseDegree(0, 2);
  srf->IncreaseDegree(1, 2);
  srf->MakeRational();
  srf->InsertKnot(0, srf->Domain(0).Mid(), 1);
  srf->InsertKnot(1, srf->Domain(1).Mid(), 1);

  ON_3dPoint p00, p10, p01;
  ON_3dVector du, dv;
  srf->Ev1Der(srf->Domain(0).Min(), srf->Domain(1).Min(), p00, du, dv);
  srf->Ev1Der(srf->Domain(0).Max(), srf->Domain(1).Min(), p10, du, dv);
  srf->Ev1Der(srf->Domain(0).Min(), srf->Domain(1).Max(), p01, du, dv);
  ON_3dVector normal = ON_CrossProduct(p10 - p00, p01 - p00);
  normal.Unitize();

  const int nu = srf->CVCount(0);
  const int nv = srf->CVCount(1);
  for (int i = 0; i < nu; ++i)
  {
    for (int j = 0; j < nv; ++j)
    {
      const bool boundary =
        (0 == i || nu - 1 == i || 0 == j || nv - 1 == j);
      if (boundary)
        continue;
      ON_4dPoint cv;
      srf->GetCV(i, j, cv);
      const double w =
        1.0 + 0.3 * std::sin(1.3 * i + 2.1 * j + seed);
      cv.x *= w; cv.y *= w; cv.z *= w; cv.w = w;
      if (0.0 != bulge)
      {
        cv.x += normal.x * bulge * w;
        cv.y += normal.y * bulge * w;
        cv.z += normal.z * bulge * w;
      }
      srf->SetCV(i, j, cv);
    }
  }

  const int new_si = brep.AddSurface(srf.get());
  face.m_si = new_si;
  face.SetProxySurface(brep.m_S[new_si]);
  srf.release();
  face.SetDomain(udom, vdom);
  brep.SetTrimIsoFlags(face);
  brep.ClearBoundingBox();
}

void attach_grid_mesh(ON_Brep& brep)
{
  const int grid = 4;
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    ON_BrepFace& face = brep.m_F[fi];
    auto mesh = std::make_unique<ON_Mesh>(
      (grid - 1) * (grid - 1), grid * grid, true, false);
    const ON_Interval du = face.Domain(0);
    const ON_Interval dv = face.Domain(1);
    for (int j = 0; j < grid; ++j)
      for (int i = 0; i < grid; ++i)
      {
        const double u = du.ParameterAt(double(i) / (grid - 1));
        const double v = dv.ParameterAt(double(j) / (grid - 1));
        ON_3dPoint p; ON_3dVector n;
        ON_EvaluateShellFace(face, u, v, p, n);
        mesh->SetVertex(j * grid + i, p);
      }
    for (int j = 0; j < grid - 1; ++j)
      for (int i = 0; i < grid - 1; ++i)
      {
        const int a = j * grid + i;
        mesh->SetQuad(j * (grid - 1) + i, a, a + 1, a + grid + 1, a + grid);
      }
    mesh->ComputeFaceNormals();
    mesh->ComputeVertexNormals();

    auto analysis = std::make_unique<ON_Mesh>(*mesh);
    auto preview = std::make_unique<ON_Mesh>(*mesh);
    face.SetMesh(ON::render_mesh, mesh.get());
    face.SetMesh(ON::analysis_mesh, analysis.release());
    face.SetMesh(ON::preview_mesh, preview.release());
    mesh.release();
  }
}

// Exact winding number of an axis-aligned box from its analytic
// slab definition: 1 when the point is strictly inside all six faces,
// 0 otherwise.  This is the independent "analytic box" reference the
// contract asks for and never touches the production integrator.
double reference_analytic_box_winding(
  const ON_Brep& brep, const std::vector<int>& faces,
  const ON_3dPoint& q
  )
{
  ON_BoundingBox box;
  for (int fi : faces)
    box.Union(brep.m_F[fi].BoundingBox());
  for (int axis = 0; axis < 3; ++axis)
  {
    if (q[axis] <= box.m_min[axis] || q[axis] >= box.m_max[axis])
      return 0.0;
  }
  return 1.0;
}

// Independent high-precision face volume, evaluating the underlying
// surface directly (not through the production entry point).  Each
// knot span is further split into a fine fixed Gauss-10 grid, which is
// deliberately a different strategy from the production adaptive rule.
double reference_face_volume(
  const ON_BrepFace& face, const ON_3dPoint& origin
  )
{
  const ON_NurbsSurface* s =
    ON_NurbsSurface::Cast(face.SurfaceOf());
  const int n0 = s->SpanCount(0);
  const int n1 = s->SpanCount(1);
  std::vector<double> k0(n0 + 1), k1(n1 + 1);
  s->GetSpanVector(0, k0.data());
  s->GetSpanVector(1, k1.data());
  constexpr int sub = 4;
  double total = 0.0;
  for (int a = 0; a < n0; ++a)
    for (int b = 0; b < n1; ++b)
      for (int su0 = 0; su0 < sub; ++su0)
      for (int sv0 = 0; sv0 < sub; ++sv0)
      {
        const double ua0 = k0[a] +
          (k0[a + 1] - k0[a]) * (double(su0) / sub);
        const double ua1 = k0[a] +
          (k0[a + 1] - k0[a]) * (double(su0 + 1) / sub);
        const double va0 = k1[b] +
          (k1[b + 1] - k1[b]) * (double(sv0) / sub);
        const double va1 = k1[b] +
          (k1[b + 1] - k1[b]) * (double(sv0 + 1) / sub);
        const double hu = 0.5 * (ua1 - ua0);
        const double hv = 0.5 * (va1 - va0);
        const double cu = 0.5 * (ua1 + ua0);
        const double cv = 0.5 * (va1 + va0);
        double cell = 0.0;
        for (int iu = 0; iu < 10; ++iu)
        {
          const double su = (iu < 5 ? -1.0 : 1.0) * g10_x[iu % 5];
          const double wu = g10_w[iu % 5];
          for (int iv = 0; iv < 10; ++iv)
          {
            const double sv = (iv < 5 ? -1.0 : 1.0) * g10_x[iv % 5];
            const double wv = g10_w[iv % 5];
            ON_3dPoint p; ON_3dVector d0, d1;
            s->Ev1Der(cu + hu * su, cv + hv * sv, p, d0, d1);
            ON_3dVector n = ON_CrossProduct(d0, d1);
            if (face.m_bRev) n = -n;
            cell += wu * wv * ((p - origin) * n) / 3.0;
          }
        }
        total += hu * hv * cell;
      }
  return total;
}

// Independent high-precision winding number of an oriented shell.
double reference_shell_winding(
  const ON_Brep& brep, const std::vector<int>& faces,
  const ON_3dPoint& q
  )
{
  constexpr int sub = 4;
  double total = 0.0;
  for (int fi : faces)
  {
    const ON_BrepFace& face = brep.m_F[fi];
    const ON_NurbsSurface* s =
      ON_NurbsSurface::Cast(face.SurfaceOf());
    const int n0 = s->SpanCount(0);
    const int n1 = s->SpanCount(1);
    std::vector<double> k0(n0 + 1), k1(n1 + 1);
    s->GetSpanVector(0, k0.data());
    s->GetSpanVector(1, k1.data());
    for (int a = 0; a < n0; ++a)
      for (int b = 0; b < n1; ++b)
        for (int su0 = 0; su0 < sub; ++su0)
        for (int sv0 = 0; sv0 < sub; ++sv0)
        {
          const double ua0 = k0[a] +
            (k0[a + 1] - k0[a]) * (double(su0) / sub);
          const double ua1 = k0[a] +
            (k0[a + 1] - k0[a]) * (double(su0 + 1) / sub);
          const double va0 = k1[b] +
            (k1[b + 1] - k1[b]) * (double(sv0) / sub);
          const double va1 = k1[b] +
            (k1[b + 1] - k1[b]) * (double(sv0 + 1) / sub);
          const double hu = 0.5 * (ua1 - ua0);
          const double hv = 0.5 * (va1 - va0);
          const double cu = 0.5 * (ua1 + ua0);
          const double cv = 0.5 * (va1 + va0);
          double cell = 0.0;
          for (int iu = 0; iu < 10; ++iu)
          {
            const double su = (iu < 5 ? -1.0 : 1.0) * g10_x[iu % 5];
            const double wu = g10_w[iu % 5];
            for (int iv = 0; iv < 10; ++iv)
            {
              const double sv = (iv < 5 ? -1.0 : 1.0) * g10_x[iv % 5];
              const double wv = g10_w[iv % 5];
              ON_3dPoint p; ON_3dVector d0, d1;
              s->Ev1Der(cu + hu * su, cv + hv * sv, p, d0, d1);
              ON_3dVector n = ON_CrossProduct(d0, d1);
              if (face.m_bRev) n = -n;
              const ON_3dVector r = p - q;
              const double d3 = std::pow(r * r, 1.5);
              cell += wu * wv * (r * n) / (kFourPi * d3);
            }
          }
          total += hu * hv * cell;
        }
  }
  return total;
}

// Solid angle winding of a triangle seen from q.
double triangle_solid_angle(
  const ON_3dPoint& a, const ON_3dPoint& b,
  const ON_3dPoint& c, const ON_3dPoint& q
  )
{
  const ON_3dVector va = a - q, vb = b - q, vc = c - q;
  const double la = va.Length(), lb = vb.Length(), lc = vc.Length();
  const double det = va * ON_CrossProduct(vb, vc);
  const double denom =
    la * lb * lc + (va * vb) * lc + (vb * vc) * la + (vc * va) * lb;
  // Signed solid angle of a triangle is 2*atan2(det, denom).
  return 2.0 * std::atan2(det, denom);
}

// Coarse corner-only triangulation of a shell's top face set.  This
// deliberately ignores interior curvature so it can disagree with the
// true rational surface about a pocket point.
double coarse_mesh_winding_box(
  const ON_Brep& brep, const std::vector<int>& faces,
  const ON_3dPoint& q
  )
{
  double omega = 0.0;
  for (int fi : faces)
  {
    const ON_BrepFace& face = brep.m_F[fi];
    const ON_Surface* s = face.SurfaceOf();
    const ON_Interval du = s->Domain(0);
    const ON_Interval dv = s->Domain(1);
    ON_3dPoint c00 = s->PointAt(du.Min(), dv.Min());
    ON_3dPoint c10 = s->PointAt(du.Max(), dv.Min());
    ON_3dPoint c11 = s->PointAt(du.Max(), dv.Max());
    ON_3dPoint c01 = s->PointAt(du.Min(), dv.Max());
    // Corner winding follows the abstract (m_bRev) face orientation.
    double w01 = triangle_solid_angle(c00, c10, c11, q);
    double w02 = triangle_solid_angle(c00, c11, c01, q);
    if (face.m_bRev)
    {
      w01 = -w01;
      w02 = -w02;
    }
    omega += w01 + w02;
  }
  return omega / kFourPi;
}

std::vector<int> shell_face_list(
  const ON_ShellOrientationReport& r, int shell
  )
{
  std::vector<int> out;
  for (int fi = 0; fi < static_cast<int>(r.face_shell.size()); ++fi)
    if (r.face_shell[fi] == shell)
      out.push_back(fi);
  return out;
}

std::unique_ptr<ON_Brep> curved_box(
  const ON_3dPoint& center, const ON_3dVector& size,
  double top_bulge, unsigned seed
  )
{
  std::unique_ptr<ON_Brep> b(axis_box(center, size));
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
  {
    const ON_Interval udom(0.5 + 0.1 * fi, 3.0 + 0.2 * fi);
    const ON_Interval vdom(5.0 + 0.3 * fi, 9.0 + 0.1 * fi);
    const double bulge = (5 == fi) ? top_bulge : 0.0;
    customize_surface(*b, fi, udom, vdom, bulge, seed);
  }
  return b;
}

// Snapshot of everything FlipFace must leave untouched.
struct GeometrySnapshot
{
  int face;
  ON_Interval d0, d1;
  ON_3dPoint samples[3][3];
  unsigned int surface_crc;
};

std::vector<GeometrySnapshot> snapshot_geometry(const ON_Brep& brep)
{
  std::vector<GeometrySnapshot> out;
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    const ON_Surface* s = brep.m_F[fi].SurfaceOf();
    GeometrySnapshot g;
    g.face = fi;
    g.d0 = s->Domain(0);
    g.d1 = s->Domain(1);
    g.surface_crc = s->DataCRC(0);
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j)
      {
        const double u = g.d0.ParameterAt(double(i) / 2.0);
        const double v = g.d1.ParameterAt(double(j) / 2.0);
        g.samples[i][j] = s->PointAt(u, v);
      }
    out.push_back(g);
  }
  return out;
}

bool geometry_unchanged(
  const ON_Brep& brep, const std::vector<GeometrySnapshot>& snap
  )
{
  for (const GeometrySnapshot& g : snap)
  {
    const ON_Surface* s = brep.m_F[g.face].SurfaceOf();
    if (s->DataCRC(0) != g.surface_crc)
      return false;
    if (s->Domain(0) != g.d0 || s->Domain(1) != g.d1)
      return false;
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j)
      {
        const double u = g.d0.ParameterAt(double(i) / 2.0);
        const double v = g.d1.ParameterAt(double(j) / 2.0);
        if (s->PointAt(u, v).DistanceTo(g.samples[i][j]) > 1.0e-10)
          return false;
      }
  }
  return true;
}

const double kTol = 1.0e-7;
}

// ---------------- orientation group ----------------

static int case_local_scramble()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint::Origin,
                                       ON_3dVector(2, 3, 4)));
  attach_grid_mesh(*b);
  b->FlipFace(b->m_F[1]);
  b->FlipFace(b->m_F[4]);
  TASK_CHECK(!b->IsSolid());
  auto snap = snapshot_geometry(*b);
  std::vector<int> rev_before(b->m_F.Count());
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    rev_before[fi] = b->m_F[fi].m_bRev ? 1 : 0;

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));
  TASK_CHECK(b->IsSolid());
  TASK_CHECK(b->SolidOrientation() == 1);
  TASK_CHECK(r.face_shell == std::vector<int>(6, 0));
  TASK_CHECK(r.parent == std::vector<int>{-1});
  TASK_CHECK(r.depth == std::vector<int>{0});
  TASK_CHECK(r.signed_volume.size() == 1);
  // Analytic box volume = 2*3*4 = 24.
  TASK_CHECK(close(r.signed_volume[0], 24.0, 24.0 * 1.0e-6));
  TASK_CHECK(geometry_unchanged(*b, snap));

  // Independent high-precision volume over the now-outward faces.
  double ref = 0.0;
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    ref += reference_face_volume(b->m_F[fi], ON_3dPoint::Origin);
  TASK_CHECK(close(ref, 24.0, 2.0e-5));

  // Scrambled faces must actually have been flipped back.
  TASK_CHECK((b->m_F[1].m_bRev ? 1 : 0) != rev_before[1]);
  TASK_CHECK((b->m_F[4].m_bRev ? 1 : 0) != rev_before[4]);
  return 0;
}

static int case_whole_shell_reversed()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint(1, 2, 3),
                                       ON_3dVector(1, 2, 2)));
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    b->FlipFace(b->m_F[fi]);
  // Flipping every face keeps the shell coherently oriented (both
  // trims of each edge reverse together), but it now points inward.
  bool oriented = false, boundary = true;
  TASK_CHECK(b->IsManifold(&oriented, &boundary));
  TASK_CHECK(oriented && !boundary);
  double pre = 0.0;
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    pre += reference_face_volume(b->m_F[fi], ON_3dPoint(1, 2, 3));
  TASK_CHECK(pre < 0.0);

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));
  TASK_CHECK(b->IsSolid() && b->SolidOrientation() == 1);
  TASK_CHECK(close(r.signed_volume[0], 4.0, 4.0e-6));
  double ref = 0.0;
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    ref += reference_face_volume(b->m_F[fi], ON_3dPoint(1, 2, 3));
  TASK_CHECK(close(ref, 4.0, 1.0e-5));
  return 0;
}

static int case_face_eval_contract()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint::Origin,
                                       ON_3dVector(2, 2, 2)));
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
  {
    const ON_BrepFace& f = b->m_F[fi];
    const double u = f.Domain(0).Mid();
    const double v = f.Domain(1).Mid();
    ON_3dPoint p; ON_3dVector area;
    TASK_CHECK(ON_EvaluateShellFace(f, u, v, p, area));
    ON_3dPoint ep; ON_3dVector du, dv;
    TASK_CHECK(f.Ev1Der(u, v, ep, du, dv));
    ON_3dVector expect = ON_CrossProduct(du, dv);
    if (f.m_bRev) expect = -expect;
    TASK_CHECK(p.DistanceTo(ep) < 1.0e-12);
    TASK_CHECK(vec_close(area, expect, 1.0e-12));
    TASK_CHECK(area.Length() > 0.0);
  }
  // Failure leaves outputs untouched.
  ON_3dPoint p(7, 7, 7); ON_3dVector a(7, 7, 7);
  ON_3dPoint p0 = p; ON_3dVector a0 = a;
  TASK_CHECK(!ON_EvaluateShellFace(b->m_F[0],
            std::numeric_limits<double>::quiet_NaN(), 0.0, p, a));
  TASK_CHECK(p.DistanceTo(p0) == 0.0 && vec_close(a, a0, 0.0));
  return 0;
}

static int case_rational_curved_faces()
{
  std::unique_ptr<ON_Brep> b(curved_box(
    ON_3dPoint::Origin, ON_3dVector(4, 4, 4), 0.6, 11));
  TASK_CHECK(b->IsValid(nullptr));
  b->FlipFace(b->m_F[2]);

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));
  TASK_CHECK(b->IsSolid() && b->SolidOrientation() == 1);

  // Independent Gauss-10 volume must agree with the adaptive report.
  double ref = 0.0;
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    ref += reference_face_volume(b->m_F[fi], ON_3dPoint::Origin);
  TASK_CHECK(close(ref, r.signed_volume[0], 1.0e-4));
  TASK_CHECK(r.signed_volume[0] > 0.0);

  // Non-unit domains and interior knot spans really are present.
  const ON_NurbsSurface* s =
    ON_NurbsSurface::Cast(b->m_F[0].SurfaceOf());
  TASK_CHECK(s->SpanCount(0) >= 2 && s->SpanCount(1) >= 2);
  TASK_CHECK(s->IsRational());
  TASK_CHECK(s->Domain(0).Min() != 0.0 || s->Domain(0).Max() != 1.0);
  return 0;
}

static int case_mesh_flip_indices_normals()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint::Origin,
                                       ON_3dVector(2, 2, 2)));
  attach_grid_mesh(*b);
  // Snapshot mesh winding before the scramble/orient cycle.
  struct M { ON_MeshFace f; ON_3fVector fn; };
  std::vector<std::vector<M>> before(b->m_F.Count());
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
  {
    const ON_Mesh* m = b->m_F[fi].Mesh(ON::render_mesh);
    for (unsigned k = 0; k < m->FaceCount(); ++k)
      before[fi].push_back({m->m_F[k], m->m_FN[k]});
  }
  std::vector<int> rev_before(b->m_F.Count());
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    rev_before[fi] = b->m_F[fi].m_bRev ? 1 : 0;

  b->FlipFace(b->m_F[0]);
  b->FlipFace(b->m_F[3]);
  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));

  for (int fi = 0; fi < b->m_F.Count(); ++fi)
  {
    const bool flipped =
      (b->m_F[fi].m_bRev ? 1 : 0) != rev_before[fi];
    const ON_Mesh* m = b->m_F[fi].Mesh(ON::render_mesh);
    TASK_CHECK(m != nullptr && m->HasFaceNormals());
    for (unsigned k = 0; k < m->FaceCount(); ++k)
    {
      if (flipped)
      {
        // Triangle corner order 1 and 2 are swapped by ON_Mesh::Flip.
        TASK_CHECK(m->m_F[k].vi[0] == before[fi][k].f.vi[0]);
        TASK_CHECK(m->m_F[k].vi[1] == before[fi][k].f.vi[2]);
        TASK_CHECK(m->m_F[k].vi[2] == before[fi][k].f.vi[1]);
        TASK_CHECK(close(m->m_FN[k].x, -before[fi][k].fn.x, 1.0e-5));
        TASK_CHECK(close(m->m_FN[k].y, -before[fi][k].fn.y, 1.0e-5));
        TASK_CHECK(close(m->m_FN[k].z, -before[fi][k].fn.z, 1.0e-5));
      }
      else
      {
        TASK_CHECK(m->m_F[k].vi[0] == before[fi][k].f.vi[0]);
        TASK_CHECK(m->m_F[k].vi[1] == before[fi][k].f.vi[1]);
        TASK_CHECK(m->m_F[k].vi[2] == before[fi][k].f.vi[2]);
      }
    }
  }
  return 0;
}

static int case_failure_keeps_old_report()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint::Origin,
                                       ON_3dVector(1, 1, 1)));
  b->FlipFace(b->m_F[2]);
  ON_ShellOrientationReport good;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, good, nullptr));
  const ON_ShellOrientationReport saved = good;
  const std::vector<int> saved_rev(6, 0);
  std::vector<int> rev_after_good;
  for (int fi = 0; fi < 6; ++fi)
    rev_after_good.push_back(b->m_F[fi].m_bRev ? 1 : 0);

  ON_ShellOrientationReport rejected = good;
  // Out-of-range tolerance and depth must be rejected.
  TASK_CHECK(!ON_OrientBrepShells(*b, -1.0, 8, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*b, 1.0e-12, 8, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*b, kTol, 0, rejected, nullptr));
  TASK_CHECK(!ON_OrientBrepShells(*b, kTol, 21, rejected, nullptr));
  // Report and brep are untouched by the failed calls.
  TASK_CHECK(rejected.signed_volume == saved.signed_volume);
  TASK_CHECK(rejected.depth == saved.depth);
  TASK_CHECK(rejected.parent == saved.parent);
  for (int fi = 0; fi < 6; ++fi)
    TASK_CHECK((b->m_F[fi].m_bRev ? 1 : 0) == rev_after_good[fi]);
  TASK_CHECK(b->IsSolid());
  (void)saved_rev;
  return 0;
}

static int case_idempotent_repeat()
{
  std::unique_ptr<ON_Brep> b(curved_box(
    ON_3dPoint(2, 0, 0), ON_3dVector(3, 3, 3), 0.4, 5));
  b->FlipFace(b->m_F[1]);
  b->FlipFace(b->m_F[5]);
  ON_ShellOrientationReport r1;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 10, r1, nullptr));
  auto snap = snapshot_geometry(*b);
  std::vector<int> rev1;
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    rev1.push_back(b->m_F[fi].m_bRev ? 1 : 0);

  ON_ShellOrientationReport r2;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 10, r2, nullptr));
  TASK_CHECK(r1.face_shell == r2.face_shell);
  TASK_CHECK(r1.parent == r2.parent);
  TASK_CHECK(r1.depth == r2.depth);
  for (size_t k = 0; k < r1.signed_volume.size(); ++k)
    TASK_CHECK(close(r1.signed_volume[k], r2.signed_volume[k], 1.0e-9));
  for (int fi = 0; fi < b->m_F.Count(); ++fi)
    TASK_CHECK((b->m_F[fi].m_bRev ? 1 : 0) == rev1[fi]);
  TASK_CHECK(geometry_unchanged(*b, snap));
  return 0;
}

// ---------------- nesting group ----------------

static int case_three_layer_nesting()
{
  std::unique_ptr<ON_Brep> outer(axis_box(ON_3dPoint::Origin,
                                          ON_3dVector(10, 10, 10)));
  std::unique_ptr<ON_Brep> cavity(axis_box(ON_3dPoint::Origin,
                                           ON_3dVector(6, 6, 6)));
  std::unique_ptr<ON_Brep> inner(axis_box(ON_3dPoint::Origin,
                                          ON_3dVector(2, 2, 2)));
  ON_Brep model;
  model.Append(*outer); model.Append(*cavity); model.Append(*inner);
  model.FlipFace(model.m_F[7]);           // local scramble
  const int inner_base = 12;
  for (int k = 0; k < 6; ++k)
    model.FlipFace(model.m_F[inner_base + k]);  // whole inner shell

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(model, kTol, 12, r, nullptr));
  TASK_CHECK(r.depth == std::vector<int>({0, 1, 2}));
  TASK_CHECK(r.parent == std::vector<int>({-1, 0, 1}));
  TASK_CHECK(model.IsSolid() && model.SolidOrientation() == 1);
  // Outward, inward, outward material convention.
  TASK_CHECK(r.signed_volume[0] > 0.0);
  TASK_CHECK(r.signed_volume[1] < 0.0);
  TASK_CHECK(r.signed_volume[2] > 0.0);
  TASK_CHECK(close(std::fabs(r.signed_volume[0]), 1000.0, 1.0e-3));
  TASK_CHECK(close(std::fabs(r.signed_volume[1]), 216.0, 1.0e-3));
  TASK_CHECK(close(std::fabs(r.signed_volume[2]), 8.0, 1.0e-4));

  // Independent winding of the outer shell around layer points.
  const auto outer_faces = shell_face_list(r, 0);
  TASK_CHECK(close(reference_shell_winding(
    model, outer_faces, ON_3dPoint(0, 0, 0)), 1.0, 1.0e-6));
  TASK_CHECK(close(reference_shell_winding(
    model, outer_faces, ON_3dPoint(20, 0, 0)), 0.0, 1.0e-6));
  return 0;
}

static int case_multiple_outer_roots()
{
  std::unique_ptr<ON_Brep> a(axis_box(ON_3dPoint(0, 0, 0),
                                      ON_3dVector(2, 2, 2)));
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint(8, 0, 0),
                                      ON_3dVector(2, 2, 2)));
  ON_Brep model;
  model.Append(*a); model.Append(*b);
  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(model, kTol, 8, r, nullptr));
  TASK_CHECK(r.depth == std::vector<int>({0, 0}));
  TASK_CHECK(r.parent == std::vector<int>({-1, -1}));
  TASK_CHECK(r.signed_volume[0] > 0.0 && r.signed_volume[1] > 0.0);

  const auto faces_a = shell_face_list(r, 0);
  TASK_CHECK(close(reference_shell_winding(
    model, faces_a, ON_3dPoint(8, 0, 0)), 0.0, 1.0e-6));
  return 0;
}

static int case_nonconvex_pocket()
{
  // Outer box whose top face sags inward: the pocket between the sag
  // and the original top plane lies inside the bbox but outside the
  // solid.  A small box in the pocket has overlapping bboxes yet is
  // not contained.
  std::unique_ptr<ON_Brep> outer(curved_box(
    ON_3dPoint::Origin, ON_3dVector(8, 8, 8), -1.2, 7));
  std::unique_ptr<ON_Brep> pocket(axis_box(
    ON_3dPoint(0, 0, 3.35), ON_3dVector(0.8, 0.8, 0.5)));
  ON_Brep model;
  model.Append(*outer); model.Append(*pocket);
  TASK_CHECK(model.IsValid(nullptr));

  // Bboxes genuinely overlap.
  ON_BoundingBox ob = outer->BoundingBox();
  ON_BoundingBox pb = pocket->BoundingBox();
  TASK_CHECK(ob.Intersection(pb));

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(model, kTol, 8, r, nullptr));
  TASK_CHECK(r.depth == std::vector<int>({0, 0}));
  TASK_CHECK(r.parent == std::vector<int>({-1, -1}));

  // True winding says the pocket box center is outside the outer shell.
  const auto outer_faces = shell_face_list(r, 0);
  const ON_3dPoint q(0, 0, 3.35);
  TASK_CHECK(close(reference_shell_winding(model, outer_faces, q),
                   0.0, 1.0e-4));

  // The coarse corner-only triangulation incorrectly reports inside,
  // demonstrating why fixed sampling cannot replace the integral.
  const double coarse =
    coarse_mesh_winding_box(model, outer_faces, q);
  TASK_CHECK(std::fabs(coarse - 1.0) < 0.2);
  return 0;
}

static int case_control_net_disagrees()
{
  // A strongly bulged curved shell: a point just under the flat corner
  // plane is inside the control net's convex hull region but outside
  // the true sagged surface.  The adaptive integral must rule it out.
  std::unique_ptr<ON_Brep> b(curved_box(
    ON_3dPoint::Origin, ON_3dVector(6, 6, 6), -1.5, 3));
  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));
  const auto faces = shell_face_list(r, 0);
  const ON_3dPoint q(0, 0, 2.6);
  TASK_CHECK(close(reference_shell_winding(*b, faces, q), 0.0, 1.0e-4));
  const double coarse = coarse_mesh_winding_box(*b, faces, q);
  TASK_CHECK(std::fabs(coarse - 1.0) < 0.2);
  // A point well below the sag is genuinely inside.
  TASK_CHECK(close(reference_shell_winding(
    *b, faces, ON_3dPoint(0, 0, 0)), 1.0, 1.0e-5));
  return 0;
}

static int case_winding_analytic_box()
{
  std::unique_ptr<ON_Brep> b(axis_box(ON_3dPoint(0, 0, 0),
                                      ON_3dVector(2, 2, 2)));
  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(*b, kTol, 8, r, nullptr));
  const auto faces = shell_face_list(r, 0);
  const ON_3dPoint inside[3] = {
    ON_3dPoint(0, 0, 0), ON_3dPoint(0.5, -0.5, 0.7),
    ON_3dPoint(-0.9, 0.9, -0.9)
  };
  const ON_3dPoint outside[3] = {
    ON_3dPoint(5, 0, 0), ON_3dPoint(0, -8, 0), ON_3dPoint(0, 0, 3)
  };
  int budget = 2000000;
  for (const ON_3dPoint& q : inside)
  {
    double w = 0.0, e = 0.0;
    TASK_CHECK(ON_AdaptiveShellWindingNumber(
      *b, faces.data(), (int)faces.size(), q, kTol, budget, w, e));
    // The adaptive production integrator meets the contract tolerance.
    TASK_CHECK(close(w, 1.0, 1.0e-6));
    // Exact analytic rectangle solid angles give an independent
    // reference that stays sharp even near a face.
    TASK_CHECK(close(reference_analytic_box_winding(*b, faces, q),
                     1.0, 1.0e-9));
  }
  for (const ON_3dPoint& q : outside)
  {
    double w = 0.0, e = 0.0;
    TASK_CHECK(ON_AdaptiveShellWindingNumber(
      *b, faces.data(), (int)faces.size(), q, kTol, budget, w, e));
    TASK_CHECK(close(w, 0.0, 1.0e-6));
    TASK_CHECK(close(reference_analytic_box_winding(*b, faces, q),
                     0.0, 1.0e-9));
  }
  return 0;
}

static int case_knot_weight_invariance()
{
  // Same nominal box, two very different parameterizations: plain
  // bilinear unit-domain faces versus curved degree-2 rational faces
  // with non-unit domains, interior knots and varying weights.  The
  // inclusion forest and analytic volume must be identical.
  std::unique_ptr<ON_Brep> plain(axis_box(ON_3dPoint::Origin,
                                          ON_3dVector(4, 5, 6)));
  std::unique_ptr<ON_Brep> fancy(curved_box(ON_3dPoint::Origin,
                                            ON_3dVector(4, 5, 6),
                                            0.0, 9));
  ON_ShellOrientationReport rp, rf;
  TASK_CHECK(ON_OrientBrepShells(*plain, kTol, 8, rp, nullptr));
  TASK_CHECK(ON_OrientBrepShells(*fancy, kTol, 8, rf, nullptr));
  TASK_CHECK(rp.depth == rf.depth && rp.parent == rf.parent);
  TASK_CHECK(close(rp.signed_volume[0], rf.signed_volume[0], 1.0e-4));
  TASK_CHECK(close(rf.signed_volume[0], 120.0, 1.0e-3));
  return 0;
}

static int case_budget_exhaustion_fails()
{
  std::unique_ptr<ON_Brep> b(curved_box(ON_3dPoint::Origin,
                                        ON_3dVector(4, 4, 4), 0.7, 4));
  const auto faces = std::vector<int>{0, 1, 2, 3, 4, 5};
  double w = 0.0, e = 0.0;
  int tiny_budget = 2;  // exhausted immediately
  TASK_CHECK(!ON_AdaptiveShellWindingNumber(
    *b, faces.data(), 6, ON_3dPoint(0, 0, 0), kTol,
    tiny_budget, w, e));
  return 0;
}

// ---------------- publication group ----------------

static const ON_Brep* read_published_brep(ONX_Model& model)
{
  // This helper returns nullptr on any failure; the calling cases
  // assert on it with TASK_CHECK (the macro itself returns int and so
  // cannot be used inside a pointer-returning function).
  if (!model.Read(".task-build/example.3dm", nullptr))
    return nullptr;
  ONX_ModelComponentIterator it(
    model, ON_ModelComponent::Type::ModelGeometry);
  const ON_ModelComponentReference ref = it.FirstComponentReference();
  const ON_ModelGeometryComponent* c =
    ON_ModelGeometryComponent::FromModelComponentRef(ref, nullptr);
  if (nullptr == c)
    return nullptr;
  return ON_Brep::Cast(c->Geometry(nullptr));
}

static int case_publication_material_orientation()
{
  ONX_Model model;
  const ON_Brep* brep = read_published_brep(model);
  TASK_CHECK(brep->m_F.Count() == 24);
  TASK_CHECK(brep->IsSolid());
  TASK_CHECK(brep->SolidOrientation() == 1);

  ON_ShellOrientationReport r;
  TASK_CHECK(ON_OrientBrepShells(
    const_cast<ON_Brep&>(*brep), kTol, 12, r, nullptr));
  TASK_CHECK(r.depth == std::vector<int>({0, 1, 2, 0}));
  TASK_CHECK(r.parent == std::vector<int>({-1, 0, 1, -1}));
  TASK_CHECK(r.signed_volume[0] > 0.0);
  TASK_CHECK(r.signed_volume[1] < 0.0);
  TASK_CHECK(r.signed_volume[2] > 0.0);
  TASK_CHECK(r.signed_volume[3] > 0.0);
  return 0;
}

static int case_publication_report_and_recall()
{
  ONX_Model model;
  const ON_Brep* brep = read_published_brep(model);
  ON_Brep& mutable_brep = const_cast<ON_Brep&>(*brep);

  ON_ShellOrientationReport r1;
  TASK_CHECK(ON_OrientBrepShells(mutable_brep, kTol, 12, r1, nullptr));
  // Every face carries a display mesh after the round trip.
  for (int fi = 0; fi < mutable_brep.m_F.Count(); ++fi)
    TASK_CHECK(mutable_brep.m_F[fi].Mesh(ON::render_mesh) != nullptr);

  // Repeated invocation on the re-read model stays idempotent.
  ON_ShellOrientationReport r2;
  TASK_CHECK(ON_OrientBrepShells(mutable_brep, kTol, 12, r2, nullptr));
  TASK_CHECK(r1.face_shell == r2.face_shell);
  TASK_CHECK(r1.parent == r2.parent);
  TASK_CHECK(r1.depth == r2.depth);
  for (size_t k = 0; k < r1.signed_volume.size(); ++k)
    TASK_CHECK(close(r1.signed_volume[k], r2.signed_volume[k], 1.0e-9));
  TASK_CHECK(mutable_brep.IsSolid() &&
              mutable_brep.SolidOrientation() == 1);
  return 0;
}

static int case_publication_face_normals()
{
  ONX_Model model;
  const ON_Brep* brep = read_published_brep(model);
  TASK_CHECK(brep != nullptr);
  // Final mesh winding and any stored normals agree with the
  // m_bRev-aware surface normal.  A 4x4 vertex grid makes nine quads;
  // the first quad is centered at normalized parameter (1/6, 1/6).
  for (int fi = 0; fi < brep->m_F.Count(); ++fi)
  {
    const ON_BrepFace& f = brep->m_F[fi];
    const ON_Interval du = f.Domain(0);
    const ON_Interval dv = f.Domain(1);
    const double u = du.ParameterAt(1.0 / 6.0);
    const double v = dv.ParameterAt(1.0 / 6.0);
    ON_3dPoint p; ON_3dVector area;
    TASK_CHECK(ON_EvaluateShellFace(f, u, v, p, area));
    ON_3dVector unit = area;
    TASK_CHECK(unit.Unitize());
    const ON_Mesh* m = f.Mesh(ON::render_mesh);
    TASK_CHECK(m != nullptr && m->FaceCount() > 0);

    // Geometric normal from the first mesh face's own corner order,
    // so the check does not assume face normals were serialized.
    const ON_MeshFace& mf = m->m_F[0];
    ON_3dPoint a(m->m_V[mf.vi[0]]);
    ON_3dPoint b(m->m_V[mf.vi[1]]);
    ON_3dPoint c(m->m_V[mf.vi[2]]);
    ON_3dVector winding_normal = ON_CrossProduct(b - a, c - a);
    TASK_CHECK(winding_normal.Unitize());
    TASK_CHECK(winding_normal * unit > 0.85);

    // Stored face normals, when present, point the same way.
    if (m->HasFaceNormals() && m->m_FN.Count() > 0)
    {
      ON_3dVector fn(m->m_FN[0]);
      TASK_CHECK(fn.Unitize());
      TASK_CHECK(fn * unit > 0.9);
    }
    // Stored vertex normals, when present, point the same way too.
    if (m->HasVertexNormals() && m->m_N.Count() > 0)
    {
      ON_3dVector vn(m->m_N[mf.vi[0]]);
      TASK_CHECK(vn.Unitize());
      TASK_CHECK(vn * unit > 0.5);
    }
  }
  return 0;
}

extern const struct task_case task_cases[];
const struct task_case task_cases[] = {
  {"orientation", "local_scramble", case_local_scramble},
  {"orientation", "whole_shell_reversed", case_whole_shell_reversed},
  {"orientation", "face_eval_contract", case_face_eval_contract},
  {"orientation", "rational_curved_faces", case_rational_curved_faces},
  {"orientation", "mesh_flip_indices_normals",
   case_mesh_flip_indices_normals},
  {"orientation", "failure_keeps_old_report", case_failure_keeps_old_report},
  {"orientation", "idempotent_repeat", case_idempotent_repeat},
  {"nesting", "three_layer_nesting", case_three_layer_nesting},
  {"nesting", "multiple_outer_roots", case_multiple_outer_roots},
  {"nesting", "nonconvex_pocket", case_nonconvex_pocket},
  {"nesting", "control_net_disagrees", case_control_net_disagrees},
  {"nesting", "winding_analytic_box", case_winding_analytic_box},
  {"nesting", "knot_weight_invariance", case_knot_weight_invariance},
  {"nesting", "budget_exhaustion_fails", case_budget_exhaustion_fails},
  {"publication", "material_orientation",
   case_publication_material_orientation},
  {"publication", "report_and_recall", case_publication_report_and_recall},
  {"publication", "face_normals", case_publication_face_normals},
};
const size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
