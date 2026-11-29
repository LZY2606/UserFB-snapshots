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
// Example: orient a multi-shell solid made of nested closed NURBS
// shells whose face orientations have been locally scrambled.
//
// Usage: shell_orient <output.3dm>
//
// The program builds three nested shells (outer skin, cavity wall,
// inner solid) plus a disjoint second outer root.  Some faces use
// degree-2 rational NURBS surfaces with non-uniform knots, non-unit
// parameter domains and varying weights, and one face bulges so that
// its control net disagrees with its true surface about containment.
// Display meshes are attached before the entry point is called, the
// oriented model is written to the given .3dm path, then read back
// and re-oriented to demonstrate idempotence across serialization.
//
////////////////////////////////////////////////////////////////

#include "opennurbs.h"
#include "opennurbs_extensions.h"
#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

// Replace a box face's bilinear surface with a degree-2 rational
// surface that keeps the same four straight boundary edges but has
// interior knots, a non-unit domain and varying interior weights.
// When bulge != 0 the central control vertices move normal to the
// face, so the true surface and its control net no longer agree about
// the location of the face interior.  Boundary control vertices stay
// fixed, preserving every edge/vertex exactly.
void customize_face_surface(
  ON_Brep& brep,
  int face_index,
  const ON_Interval& u_domain,
  const ON_Interval& v_domain,
  double bulge,
  unsigned seed
  )
{
  ON_BrepFace& face = brep.m_F[face_index];
  const ON_NurbsSurface* old =
    ON_NurbsSurface::Cast(face.SurfaceOf());
  if (nullptr == old)
    throw std::runtime_error("expected NURBS face");

  std::unique_ptr<ON_NurbsSurface> srf(
    static_cast<ON_NurbsSurface*>(old->DuplicateSurface()));
  if (!srf->IncreaseDegree(0, 2) || !srf->IncreaseDegree(1, 2))
    throw std::runtime_error("degree elevation failed");
  if (!srf->MakeRational())
    throw std::runtime_error("rational conversion failed");

  // One interior knot per direction, multiplicity one (<= degree 2).
  const double ku = srf->Domain(0).Mid();
  const double kv = srf->Domain(1).Mid();
  if (!srf->InsertKnot(0, ku, 1) || !srf->InsertKnot(1, kv, 1))
    throw std::runtime_error("knot insertion failed");

  const int nu = srf->CVCount(0);
  const int nv = srf->CVCount(1);

  // Surface normal from the original bilinear patch; interior control
  // vertices move along it to create the bulge without touching edges.
  ON_3dPoint p00, p10, p11, p01;
  ON_3dVector du0, dv0, du1, dv1;
  const ON_Interval d0 = srf->Domain(0);
  const ON_Interval d1 = srf->Domain(1);
  srf->Ev1Der(d0.Min(), d1.Min(), p00, du0, dv0);
  srf->Ev1Der(d0.Max(), d1.Max(), p11, du1, dv1);
  srf->Ev1Der(d0.Max(), d1.Min(), p10, du0, dv0);
  srf->Ev1Der(d0.Min(), d1.Max(), p01, du0, dv0);
  ON_3dVector normal = ON_CrossProduct(p10 - p00, p01 - p00);
  if (!normal.Unitize())
    throw std::runtime_error("degenerate box face");
  const double span = p00.DistanceTo(p10);
  (void)span;

  for (int i = 0; i < nu; ++i)
  {
    for (int j = 0; j < nv; ++j)
    {
      const bool boundary =
        (0 == i || nu - 1 == i || 0 == j || nv - 1 == j);
      ON_4dPoint cv;
      if (!srf->GetCV(i, j, cv))
        throw std::runtime_error("GetCV failed");
      if (!boundary)
      {
        // Deterministic varying positive weights, ratio well under 1e4.
        const double weight =
          1.0 + 0.35 * std::sin(1.7 * (i + 1) + 2.3 * (j + seed));
        cv.x *= weight;
        cv.y *= weight;
        cv.z *= weight;
        cv.w = weight;
        if (0.0 != bulge)
        {
          cv.x += normal.x * bulge * weight;
          cv.y += normal.y * bulge * weight;
          cv.z += normal.z * bulge * weight;
        }
        if (!srf->SetCV(i, j, cv))
          throw std::runtime_error("SetCV failed");
      }
    }
  }

  const int old_si = face.m_si;
  const int new_si = brep.AddSurface(srf.get());
  face.m_si = new_si;
  face.SetProxySurface(brep.m_S[new_si]);
  srf.release();
  // The previous surface stays owned by the brep until Compact()
  // culls unreferenced geometry; leaving a null slot would invalidate
  // the brep, so it must not be deleted in place.
  (void)old_si;

  // Non-unit parameter domain; SetDomain remaps the 2d trim curves.
  if (!face.SetDomain(u_domain, v_domain))
    throw std::runtime_error("face SetDomain failed");
  brep.SetTrimIsoFlags(face);
  brep.ClearBoundingBox();
}

// Attach a render/analysis/preview mesh sampled on a parameter grid.
// The mesh winding follows the face's current m_bRev orientation.
void attach_display_meshes(ON_Brep& brep)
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
    {
      for (int i = 0; i < grid; ++i)
      {
        const double u = du.ParameterAt(
          static_cast<double>(i) / (grid - 1));
        const double v = dv.ParameterAt(
          static_cast<double>(j) / (grid - 1));
        ON_3dPoint p;
        ON_3dVector n;
        if (!ON_EvaluateShellFace(face, u, v, p, n))
          throw std::runtime_error("face evaluation for mesh failed");
        mesh->SetVertex(j * grid + i, p);
      }
    }
    for (int j = 0; j < grid - 1; ++j)
    {
      for (int i = 0; i < grid - 1; ++i)
      {
        const int a = j * grid + i;
        const int b = a + 1;
        const int c = a + grid + 1;
        const int d = a + grid;
        mesh->SetQuad(j * (grid - 1) + i, a, b, c, d);
      }
    }
    mesh->ComputeFaceNormals();
    mesh->ComputeVertexNormals();
    if (!face.SetMesh(ON::render_mesh, mesh.get()))
      throw std::runtime_error("render mesh attach failed");

    auto analysis = std::make_unique<ON_Mesh>(*mesh);
    auto preview = std::make_unique<ON_Mesh>(*mesh);
    face.SetMesh(ON::analysis_mesh, analysis.release());
    face.SetMesh(ON::preview_mesh, preview.release());
    mesh.release();
  }
}

ON_Brep* make_box_shell(
  const ON_3dPoint& center,
  const ON_3dVector& size,
  bool curved_top,
  double top_bulge,
  unsigned seed
  )
{
  ON_3dPoint corners[8];
  const ON_3dVector h = 0.5 * size;
  corners[0] = center + ON_3dVector(-h.x, -h.y, -h.z);
  corners[1] = center + ON_3dVector( h.x, -h.y, -h.z);
  corners[2] = center + ON_3dVector( h.x,  h.y, -h.z);
  corners[3] = center + ON_3dVector(-h.x,  h.y, -h.z);
  corners[4] = center + ON_3dVector(-h.x, -h.y,  h.z);
  corners[5] = center + ON_3dVector( h.x, -h.y,  h.z);
  corners[6] = center + ON_3dVector( h.x,  h.y,  h.z);
  corners[7] = center + ON_3dVector(-h.x,  h.y,  h.z);

  ON_Brep* brep = ON_BrepBox(corners);
  if (nullptr == brep)
    throw std::runtime_error("ON_BrepBox failed");

  // Distinct non-unit domains and interior knots on every face.
  for (int fi = 0; fi < brep->m_F.Count(); ++fi)
  {
    const double shift = 0.13 * (fi + 1 + seed);
    const ON_Interval udom(shift, shift + 2.0 + 0.1 * fi);
    const ON_Interval vdom(7.0 - 0.2 * fi, 11.0 + 0.17 * fi);
    const double bulge =
      (curved_top && 5 == fi) ? top_bulge : 0.0;
    customize_face_surface(*brep, fi, udom, vdom, bulge, seed);
  }
  if (!brep->IsValid(nullptr))
    throw std::runtime_error("customized box shell is invalid");
  return brep;
}

void require(bool condition, const char* message)
{
  if (!condition)
    throw std::runtime_error(message);
}
}

int main(int argc, char* argv[])
{
  try
  {
    if (2 != argc)
    {
      std::fprintf(stderr, "usage: %s <output.3dm>\n",
                   argc > 0 ? argv[0] : "shell_orient");
      return 2;
    }
    ON::Begin();

    // Outer skin (depth 0), cavity wall (depth 1), inner solid
    // (depth 2).  These three stay geometrically exact boxes (their
    // faces are still degree-2 rational NURBS with interior knots,
    // non-unit domains and varying weights), so their volumes have
    // exact analytic values.  The disjoint sibling carries an outward
    // bulge, giving a face whose control net overestimates its region.
    std::unique_ptr<ON_Brep> outer(make_box_shell(
      ON_3dPoint(0.0, 0.0, 0.0),
      ON_3dVector(10.0, 10.0, 10.0), false, 0.0, 1));
    std::unique_ptr<ON_Brep> cavity(make_box_shell(
      ON_3dPoint(0.0, 0.0, 0.0),
      ON_3dVector(6.0, 6.0, 6.0), false, 0.0, 2));
    std::unique_ptr<ON_Brep> inner(make_box_shell(
      ON_3dPoint(0.0, 0.0, 0.0),
      ON_3dVector(2.4, 2.4, 2.4), false, 0.0, 3));

    // A disjoint second outer root whose top face bulges outward.
    std::unique_ptr<ON_Brep> sibling(make_box_shell(
      ON_3dPoint(16.0, 0.0, 0.0),
      ON_3dVector(2.0, 2.0, 2.0), true, 0.6, 4));

    const int outer_faces = outer->m_F.Count();
    const int cavity_faces = cavity->m_F.Count();
    const int inner_faces = inner->m_F.Count();
    const int sibling_faces = sibling->m_F.Count();

    // Merge into one multi-shell brep.  The shells are disjoint, so
    // Append keeps every shell's topology intact without stitching.
    ON_Brep model;
    model.Append(*outer);
    model.Append(*cavity);
    model.Append(*inner);
    model.Append(*sibling);
    if (!model.IsValid(nullptr))
      throw std::runtime_error("merged model invalid");

    attach_display_meshes(model);

    // Locally scramble two faces on the outer shell, and reverse the
    // entire inner solid shell.
    model.FlipFace(model.m_F[2]);
    model.FlipFace(model.m_F[4]);
    const int inner_base = outer_faces + cavity_faces;
    for (int k = 0; k < inner_faces; ++k)
      model.FlipFace(model.m_F[inner_base + k]);
    require(!model.IsSolid(), "scrambled model should not be a solid");

    ON_ShellOrientationReport report;
    if (!ON_OrientBrepShells(model, 1.0e-7, 12, report, nullptr))
      throw std::runtime_error("ON_OrientBrepShells failed");

    require(static_cast<int>(report.face_shell.size()) == model.m_F.Count(),
            "face_shell size");
    require(4 == static_cast<int>(report.depth.size()),
            "expected four shells");
    require(report.depth[0] == 0, "outer shell depth");
    require(report.depth[1] == 1, "cavity shell depth");
    require(report.depth[2] == 2, "inner shell depth");
    require(report.depth[3] == 0, "sibling shell depth");
    require(report.parent[0] == -1 && report.parent[3] == -1,
            "outer roots have no parent");
    require(report.parent[1] == 0 && report.parent[2] == 1,
            "containment parents");
    require(model.IsSolid() && model.SolidOrientation() == 1,
            "material-side solid cache");
    require(std::fabs(std::fabs(report.signed_volume[0]) - 1000.0) < 2.0e-4,
            "outer shell volume");
    require(std::fabs(std::fabs(report.signed_volume[1]) - 216.0) < 2.0e-4,
            "cavity shell volume");
    require(std::fabs(std::fabs(report.signed_volume[2]) -
                      2.4 * 2.4 * 2.4) < 2.0e-4,
            "inner shell volume");
    // Even depth shells face outward (positive volume), cavity wall
    // faces its geometric interior (negative volume).
    require(report.signed_volume[0] > 0.0,
            "outer shell outward");
    require(report.signed_volume[1] < 0.0,
            "cavity wall inward");
    require(report.signed_volume[2] > 0.0,
            "inner solid outward");
    require(report.signed_volume[3] > 0.0,
            "sibling outward");

    // Publish the oriented model.
    ONX_Model out;
    out.AddModelGeometryComponent(&model, nullptr);
    if (!out.Write(argv[1], 0, nullptr))
      throw std::runtime_error("failed to write example.3dm");

    // Read it back and confirm the orientation survives the round
    // trip and a second invocation is idempotent.
    ONX_Model reread;
    ON_TextLog read_log;
    if (!reread.Read(argv[1], &read_log))
      throw std::runtime_error("failed to read example.3dm");
    ONX_ModelComponentIterator it(
      reread, ON_ModelComponent::Type::ModelGeometry);
    const ON_ModelComponentReference ref = it.FirstComponentReference();
    const ON_ModelGeometryComponent* component =
      ON_ModelGeometryComponent::FromModelComponentRef(ref, nullptr);
    require(nullptr != component, "missing model geometry");
    const ON_Brep* brep2 = ON_Brep::Cast(component->Geometry(nullptr));
    require(nullptr != brep2, "published geometry is not a brep");
    require(brep2->m_F.Count() ==
            outer_faces + cavity_faces + inner_faces + sibling_faces,
            "face count after round trip");
    require(brep2->IsSolid() && brep2->SolidOrientation() == 1,
            "solid cache after round trip");

    ON_ShellOrientationReport report2;
    if (!ON_OrientBrepShells(
          const_cast<ON_Brep&>(*brep2), 1.0e-7, 12, report2, nullptr))
      throw std::runtime_error("re-orientation after read failed");
    require(report2.depth == report.depth,
            "depth stable after round trip");
    require(report2.parent == report.parent,
            "parents stable after round trip");
    for (size_t k = 0; k < report.signed_volume.size(); ++k)
    {
      require(std::fabs(report2.signed_volume[k] -
                        report.signed_volume[k]) < 1.0e-5,
              "volume stable after round trip");
    }

    std::printf(
      "SHELL_ORIENT_EXAMPLE shells=%u faces=%d example=%s\n",
      static_cast<unsigned>(report.depth.size()),
      model.m_F.Count(), argv[1]);
    return 0;
  }
  catch (const std::exception& e)
  {
    std::fprintf(stderr, "shell_orient example failed: %s\n", e.what());
    return 1;
  }
}
