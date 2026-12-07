// Example: restore a consistent material orientation on a multi-shell BRep
// with nested cavities and scrambled face directions, persist the oriented
// model (including display meshes) to a .3dm file, and read it back to prove
// the entry point keeps working after an archive round trip.
//
// Usage: shell_orient <output.3dm>
#include "opennurbs.h"
#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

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

// Two-triangle display mesh per face, with face and vertex normals, so the
// orientation entry point has real cached meshes to keep in sync.
std::shared_ptr<ON_Mesh> make_display_mesh(const ON_BrepFace& face)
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
    throw std::runtime_error("mesh normal computation failed");
  return mesh;
}

void attach_display_meshes(ON_Brep& brep)
{
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    if (!brep.m_F[fi].SetMesh(ON::render_mesh, make_display_mesh(brep.m_F[fi])))
      throw std::runtime_error("SetMesh failed");
  }
}

void check_report(const ON_ShellOrientationReport& report, int face_count)
{
  if (report.signed_volume.size() != 3)
    throw std::runtime_error("expected three shells");
  if (report.face_shell.size() != static_cast<size_t>(face_count))
    throw std::runtime_error("face_shell size mismatch");
  const std::vector<int> expected_parent{ -1, 0, -1 };
  const std::vector<int> expected_depth{ 0, 1, 0 };
  if (report.parent != expected_parent || report.depth != expected_depth)
    throw std::runtime_error("containment forest mismatch");
  const double expected[3] = { 1000.0, -216.0, 27.0 };
  for (int i = 0; i < 3; ++i)
  {
    if (std::fabs(report.signed_volume[i] - expected[i]) > 1e-5)
      throw std::runtime_error("signed volume mismatch");
  }
}

bool write_model(const char* path, const ON_Brep& brep)
{
  FILE* fp = ON::OpenFile(path, "wb");
  if (nullptr == fp)
    return false;
  ON_BinaryFile archive(ON::archive_mode::write3dm, fp);
  // The archive does not save BRep render meshes unless explicitly enabled.
  archive.EnableSave3dmRenderMeshes(
    static_cast<unsigned int>(ON::object_type::brep_object), true);
  ONX_Model model;
  if (model.AddModelGeometryComponent(&brep, nullptr).IsEmpty())
  {
    ON::CloseFile(fp);
    return false;
  }
  ON_TextLog error_log;
  const bool rc = model.Write(archive, 0, &error_log);
  ON::CloseFile(fp);
  return rc;
}

const ON_Brep* read_first_brep(const char* path, ONX_Model& model)
{
  if (!model.Read(path, nullptr))
    return nullptr;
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

} // namespace

int main(int argc, char* argv[])
{
  try
  {
    if (argc != 2)
    {
      std::cerr << "usage: " << argv[0] << " <output.3dm>\n";
      return 2;
    }
    ON::Begin();

    // Outer shell, a nested cavity shell, and a disjoint second outer root.
    std::unique_ptr<ON_Brep> outer(make_box(0,0,0, 10,10,10));
    std::unique_ptr<ON_Brep> cavity(make_box(2,2,2, 8,8,8));
    std::unique_ptr<ON_Brep> sibling(make_box(12,12,12, 15,15,15));
    outer->Append(*cavity);
    outer->Append(*sibling);

    // Attach display meshes while every face is in its pristine orientation,
    // so their winding and normals track m_bRev through the later flips.
    if (!outer->IsValid())
      throw std::runtime_error("input brep is not valid");
    attach_display_meshes(*outer);

    // Locally scramble face directions on every shell; the trim/edge pairing
    // still describes a valid orientable manifold.  FlipFace reverses the
    // cached display mesh winding and normals together with m_bRev.
    outer->FlipFace(outer->m_F[1]);
    outer->FlipFace(outer->m_F[8]);
    outer->FlipFace(outer->m_F[13]);
    outer->FlipFace(outer->m_F[17]);

    ON_ShellOrientationReport report;
    if (!ON_OrientBrepShells(*outer, 1e-8, 20, report, nullptr))
      throw std::runtime_error("ON_OrientBrepShells failed");
    if (!outer->IsSolid() || outer->SolidOrientation() != 1)
      throw std::runtime_error("solid cache was not published");
    check_report(report, outer->m_F.Count());

    // Every stored render mesh normal must now align with the oriented face.
    for (int fi = 0; fi < outer->m_F.Count(); ++fi)
    {
      const auto& mesh = outer->m_F[fi].SharedMesh(ON::render_mesh);
      if (!mesh || mesh->FaceCount() == 0)
        throw std::runtime_error("display mesh missing");
      const ON_BrepFace& face = outer->m_F[fi];
      ON_3dPoint p;
      ON_3dVector area;
      if (!ON_EvaluateShellFace(
            face, face.Domain(0).Mid(), face.Domain(1).Mid(), p, area))
        throw std::runtime_error("face evaluation failed");
      if (!area.Unitize())
        throw std::runtime_error("degenerate face normal");
      ON_3dVector mesh_normal(
        mesh->m_FN[0].x, mesh->m_FN[0].y, mesh->m_FN[0].z);
      if (!mesh_normal.Unitize() || mesh_normal * area < 0.9)
        throw std::runtime_error("mesh normal disagrees with face orientation");
    }

    if (!write_model(argv[1], *outer))
      throw std::runtime_error("failed to write .3dm");

    // Read the archive back and run the entry point again: it must remain
    // idempotent on deserialized geometry.
    ONX_Model round_trip;
    const ON_Brep* stored = read_first_brep(argv[1], round_trip);
    if (stored == nullptr)
      throw std::runtime_error("no brep in written .3dm");
    if (!stored->IsSolid() || stored->SolidOrientation() != 1)
      throw std::runtime_error("solid orientation did not survive the archive");
    int meshes_found = 0;
    for (int fi = 0; fi < stored->m_F.Count(); ++fi)
    {
      const auto& mesh = stored->m_F[fi].SharedMesh(ON::render_mesh);
      if (mesh && mesh->FaceCount() > 0)
        ++meshes_found;
    }
    if (meshes_found != stored->m_F.Count())
      throw std::runtime_error("display meshes did not survive the archive");

    ON_ShellOrientationReport again;
    if (!ON_OrientBrepShells(
          const_cast<ON_Brep&>(*stored), 1e-8, 20, again, nullptr))
      throw std::runtime_error("orientation after round trip failed");
    check_report(again, stored->m_F.Count());

    std::cout << "SHELL_ORIENT_EXAMPLE shells=" << report.signed_volume.size()
              << " faces=" << outer->m_F.Count() << " output=" << argv[1] << "\n";
    return 0;
  }
  catch (const std::exception& e)
  {
    std::cerr << "example failed: " << e.what() << '\n';
    return 1;
  }
}
