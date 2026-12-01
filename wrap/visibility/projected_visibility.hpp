#ifndef WRAP_VISIBILITY_PROJECTED_VISIBILITY_HPP
#define WRAP_VISIBILITY_PROJECTED_VISIBILITY_HPP

// Template definitions binding a VCG mesh to the non-template engine.
// Included at the end of projected_visibility.h.

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>
#include <vector>

#include <vcg/complex/allocate.h>
#include <vcg/complex/algorithms/update/bounding.h>
#include <vcg/complex/algorithms/update/normal.h>

#include "wrap/visibility/projected_visibility.h"

namespace vcg {
namespace tri {

namespace pvdetail {

inline PVFrameData makeFrameData(const ProjectionFrame &fr) {
  PVFrameData d;
  const vcg::Point3d *src[4] = {&fr.origin, &fr.u, &fr.v, &fr.depth};
  double *dst[4] = {d.o, d.u, d.v, d.d};
  for (int q = 0; q < 4; ++q)
    for (int k = 0; k < 3; ++k) dst[q][k] = (*src[q])[k];
  return d;
}

// Read one VCG face slot into the engine's plain-data representation.
// Hidden or deleted slots are reported as inactive.
template <class Mesh>
PVFaceData readFace(const Mesh &m, size_t slot) {
  typedef typename Mesh::FaceType FaceType;
  const FaceType &f = m.face[slot];
  PVFaceData d;
  d.active = f.IsD() ? 0 : 1;
  for (int i = 0; i < 3; ++i) {
    const typename FaceType::VertexType *v = f.cV(i);
    d.p[i][0] = static_cast<double>(v->cP()[0]);
    d.p[i][1] = static_cast<double>(v->cP()[1]);
    d.p[i][2] = static_cast<double>(v->cP()[2]);
    d.wt[i][0] = static_cast<double>(f.cWT(i).P()[0]);
    d.wt[i][1] = static_cast<double>(f.cWT(i).P()[1]);
    d.wtn[i] = static_cast<int>(f.cWT(i).N());
  }
  return d;
}

}  // namespace pvdetail

template <class Mesh>
class ProjectedVisibility<Mesh>::Session {
 public:
  VisibilityOverlay *overlay = nullptr;
  size_t face_count = 0;
  // Identity of the last source mesh, used to reject an in-place export that
  // would overwrite the source the caller is still reading from.
  const void *source_face_data = nullptr;
  const void *source_vert_data = nullptr;

  Session(const Mesh &m, const ProjectionFrame &fr) {
    face_count = m.face.size();
    source_face_data = m.face.data();
    source_vert_data = m.vert.data();
    pvdetail::PVFrameData fd = pvdetail::makeFrameData(fr);
    std::vector<pvdetail::PVFaceData> faces(face_count);
    for (size_t i = 0; i < face_count; ++i)
      faces[i] = pvdetail::readFace(m, i);
    VisibilityOverlay::Impl *impl =
        pvdetail::PvCreate(fd, faces.data(), faces.size());
    overlay = pvdetail::PvMakeOverlay(impl);
  }
  ~Session() { delete overlay; }

  VisibilityOverlay::Impl *impl() const { return overlay->impl(); }

  void rememberSource(const Mesh &m) {
    source_face_data = m.face.data();
    source_vert_data = m.vert.data();
  }

  bool aliasesSource(const Mesh &out) const {
    return out.face.data() == source_face_data ||
           out.vert.data() == source_vert_data;
  }
};

template <class Mesh>
ProjectedVisibility<Mesh>::ProjectedVisibility(const Mesh &mesh,
                                                const ProjectionFrame &frame)
    : session_(new Session(mesh, frame)) {}

template <class Mesh>
ProjectedVisibility<Mesh>::~ProjectedVisibility() {
  delete session_;
}

template <class Mesh>
void ProjectedVisibility<Mesh>::update(
    const Mesh &mesh, const std::vector<size_t> &dirty_faces) {
  if (mesh.face.size() != session_->face_count)
    throw std::invalid_argument(
        "source container size changed between updates");
  VisibilityOverlay::Impl *impl = session_->impl();
  if (dirty_faces.empty()) {
    pvdetail::PvBump(impl);
    return;
  }
  for (size_t idx : dirty_faces)
    if (idx >= session_->face_count)
      throw std::invalid_argument("dirty face index out of range");

  std::vector<pvdetail::PVFaceData> dirty_data(dirty_faces.size());
  for (size_t i = 0; i < dirty_faces.size(); ++i)
    dirty_data[i] = pvdetail::readFace(mesh, dirty_faces[i]);

  // Plan: only dirty faces plus positive-area overlappers may be read.
  std::vector<size_t> reads = pvdetail::PvPlan(
      impl, dirty_faces.data(), dirty_faces.size(), dirty_data.data());

  std::vector<size_t> slots = reads;
  std::vector<pvdetail::PVFaceData> slot_data(slots.size());
  for (size_t i = 0; i < slots.size(); ++i)
    slot_data[i] = pvdetail::readFace(mesh, slots[i]);

  pvdetail::PvApply(impl, dirty_faces.data(), dirty_faces.size(),
                    dirty_data.data(), slots.data(), slots.size());
  session_->rememberSource(mesh);
}

template <class Mesh>
uint64_t ProjectedVisibility<Mesh>::version() const {
  return pvdetail::PvVersion(session_->impl());
}

template <class Mesh>
const VisibilityOverlay &ProjectedVisibility<Mesh>::overlay() const {
  return *session_->overlay;
}

namespace pvdetail {

// Project a 3D cached corner into plane coordinates.
inline std::array<double, 2> projectXY(const PVFrameData &fr,
                                       const double p[3]) {
  double rx = p[0] - fr.o[0], ry = p[1] - fr.o[1], rz = p[2] - fr.o[2];
  return {{rx * fr.u[0] + ry * fr.u[1] + rz * fr.u[2],
           rx * fr.v[0] + ry * fr.v[1] + rz * fr.v[2]}};
}

// Barycentric coordinates of a plane point in a projected source triangle.
inline std::array<double, 3> baryOf(const std::array<double, 2> &q,
                                    const std::array<double, 2> t[3]) {
  double ax = t[1][0] - t[0][0], ay = t[1][1] - t[0][1];
  double bx = t[2][0] - t[0][0], by = t[2][1] - t[0][1];
  double qx = q[0] - t[0][0], qy = q[1] - t[0][1];
  double den = ax * by - ay * bx;
  double w1 = (qx * by - qy * bx) / den;
  double w2 = (ax * qy - ay * qx) / den;
  std::array<double, 3> w{{1.0 - w1 - w2, w1, w2}};
  for (double &z : w)
    if (std::abs(z) < 1e-12) z = 0.0;
  return w;
}

}  // namespace pvdetail

template <class Mesh>
void ProjectedVisibility<Mesh>::export_mesh(
    Mesh &out, std::vector<size_t> &face_source,
    std::vector<std::array<std::array<double, 3>, 3>> &corner_bary) const {
  typedef typename Mesh::VertexType VertexType;
  typedef typename Mesh::FaceType FaceType;
  typedef typename VertexType::ScalarType OutScalar;

  // Exporting into the source mesh itself would destroy the geometry being
  // read, so it is rejected before any mutation.
  if (session_->aliasesSource(out))
    throw std::invalid_argument(
        "export_mesh output mesh must not alias the source mesh");

  // Replace the output contents; the source snapshot is never touched.
  out.vert.clear();
  out.face.clear();
  out.vn = 0;
  out.fn = 0;
  face_source.clear();
  corner_bary.clear();

  VisibilityOverlay::Impl *impl = session_->impl();
  const VisibilityOverlay &ov = *session_->overlay;
  const pvdetail::PVFrameData &fr = pvdetail::PvFrame(impl);

  // Gather the per-cell triangulation first so vertex/face storage can be
  // allocated in one shot.
  struct Job {
    size_t source;
    pvdetail::PVFaceData fd;
    std::vector<std::array<std::array<double, 2>, 3>> tris;
  };
  std::vector<Job> jobs;
  size_t total_tris = 0;
  for (const auto &kv : ov.cells()) {
    Job job;
    job.source = kv.second.stack[0];
    pvdetail::PvCachedFace(impl, job.source, job.fd);
    pvdetail::PvCellTriangles(impl, kv.first, job.tris);
    total_tris += job.tris.size();
    jobs.push_back(std::move(job));
  }
  if (total_tris == 0) {
    vcg::tri::UpdateBounding<Mesh>::Box(out);
    return;
  }

  vcg::tri::Allocator<Mesh>::AddVertices(out, 3 * total_tris);
  vcg::tri::Allocator<Mesh>::AddFaces(out, total_tris);

  size_t face_index = 0;
  size_t vertex_index = 0;
  for (const Job &job : jobs) {
    std::array<std::array<double, 2>, 3> src_xy;
    for (int i = 0; i < 3; ++i)
      src_xy[i] = pvdetail::projectXY(fr, job.fd.p[i]);

    for (const auto &tri : job.tris) {
      FaceType &nf = out.face[face_index];
      std::array<std::array<double, 3>, 3> bary;
      for (int i = 0; i < 3; ++i) {
        VertexType &v = out.vert[vertex_index + i];
        std::array<double, 2> tproj{{tri[i][0], tri[i][1]}};
        bary[i] = pvdetail::baryOf(tproj, src_xy.data());
        double px = 0.0, py = 0.0, pz = 0.0;
        double u = 0.0, w = 0.0;
        for (int k = 0; k < 3; ++k) {
          px += bary[i][k] * job.fd.p[k][0];
          py += bary[i][k] * job.fd.p[k][1];
          pz += bary[i][k] * job.fd.p[k][2];
          u += bary[i][k] * job.fd.wt[k][0];
          w += bary[i][k] * job.fd.wt[k][1];
        }
        if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz) ||
            !std::isfinite(u) || !std::isfinite(w))
          throw std::invalid_argument("non-finite exported vertex");
        v.P() = vcg::Point3<OutScalar>(static_cast<OutScalar>(px),
                                       static_cast<OutScalar>(py),
                                       static_cast<OutScalar>(pz));
        nf.V(i) = &v;
        nf.WT(i).P() =
            typename FaceType::TexCoordType::PointType(
                static_cast<typename FaceType::TexCoordType::PointType::
                                ScalarType>(u),
                static_cast<typename FaceType::TexCoordType::PointType::
                                ScalarType>(w));
        using TexIndexType =
            std::remove_reference_t<decltype(nf.WT(i).N())>;
        nf.WT(i).N() = static_cast<TexIndexType>(job.fd.wtn[i]);
      }
      face_source.push_back(job.source);
      corner_bary.push_back(bary);
      ++face_index;
      vertex_index += 3;
    }
  }

  // Normals follow the real VCG path.
  vcg::tri::UpdateNormal<Mesh>::PerFaceNormalized(out);
  vcg::tri::UpdateNormal<Mesh>::PerVertexNormalized(out);
  vcg::tri::UpdateBounding<Mesh>::Box(out);
}

}  // namespace tri
}  // namespace vcg

#endif  // WRAP_VISIBILITY_PROJECTED_VISIBILITY_HPP
