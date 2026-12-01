#ifndef WRAP_VISIBILITY_PROJECTED_VISIBILITY_H
#define WRAP_VISIBILITY_PROJECTED_VISIBILITY_H

// Persistent orthographic projected-visibility session.
//
// The template ProjectedVisibility<Mesh> binds a VCG mesh to a non-template
// VisibilityOverlay (implemented in projected_visibility.cpp) which owns the
// true planar topology: a half-edge arrangement of the projection plane where
// every bounded cell carries the complete, strictly ordered covering face
// stack (near to far, ties broken by source face index).

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include <vcg/space/point3.h>

namespace vcg {
namespace tri {

// Orthonormal right-handed viewing frame.  A 3D point P projects to
//   x = dot(P-origin, u), y = dot(P-origin, v), depth = dot(P-origin, depth)
// and a smaller depth is nearer to the viewer.
struct ProjectionFrame {
  vcg::Point3d origin;
  vcg::Point3d u;
  vcg::Point3d v;
  vcg::Point3d depth;

  ProjectionFrame()
      : origin(0, 0, 0), u(1, 0, 0), v(0, 1, 0), depth(0, 0, 1) {}
};

struct VisibilityVertex {
  uint64_t id = 0;
  std::array<double, 2> xy{{0.0, 0.0}};
};

struct VisibilityHalfedge {
  uint64_t id = 0;
  uint64_t origin = 0;  // vertex this halfedge leaves
  uint64_t twin = 0;    // opposite halfedge
  uint64_t next = 0;    // next halfedge around the cell loop
  uint64_t cell = 0;    // cell on the left; 0 is the unbounded exterior
};

struct VisibilityCell {
  uint64_t id = 0;
  std::vector<uint64_t> loops;            // loops[0] outer ring, rest are holes
  std::vector<size_t> stack;              // source face indices, near to far
};

struct VisibilityStats {
  std::vector<size_t> faces_read;         // ordered, de-duplicated source reads
  uint64_t full_rebuilds = 0;
  uint64_t pair_tests = 0;
  uint64_t cell_splits = 0;
  uint64_t cell_merges = 0;
};

// Non-template production object.  Holds the actual planar arrangement and is
// the sole owner of its vertices / halfedges / cells.  The nested Impl is
// defined in projected_visibility.cpp and carries the persistent topology.
class VisibilityOverlay {
 public:
  VisibilityOverlay();
  ~VisibilityOverlay();
  VisibilityOverlay(const VisibilityOverlay &) = delete;
  VisibilityOverlay &operator=(const VisibilityOverlay &) = delete;

  const std::map<uint64_t, VisibilityVertex> &vertices() const;
  const std::map<uint64_t, VisibilityHalfedge> &halfedges() const;
  const std::map<uint64_t, VisibilityCell> &cells() const;
  size_t cell_count() const;
  double covered_area() const;
  const VisibilityStats &stats() const;

  struct Impl;
  Impl *impl() const { return impl_; }

  // Internal: bind an engine produced by pvdetail::PvCreate.
  static VisibilityOverlay *AttachImpl(Impl *core);

 private:
  Impl *impl_;
};

namespace pvdetail {

// Plain-data bridge between the templated VCG binding (header) and the
// non-template topology engine (projected_visibility.cpp).
struct PVFrameData {
  double o[3];
  double u[3];
  double v[3];
  double d[3];
};

struct PVFaceData {
  int active;                 // 0: hidden/deleted slot, 1: covering triangle
  double p[3][3];             // 3D corner positions
  double wt[3][2];            // wedge texture coordinates per corner
  int wtn[3];                 // wedge texture indices
};

// All functions throw std::invalid_argument on bad input without mutating any
// already committed state.
VisibilityOverlay::Impl *PvCreate(const PVFrameData &frame,
                                  const PVFaceData *faces, size_t n);
// Wrap a live engine in an overlay object that owns and destroys it.
VisibilityOverlay *PvMakeOverlay(VisibilityOverlay::Impl *core);
void PvDestroy(VisibilityOverlay::Impl *core) noexcept;
// Validates the notified faces, resets per-operation statistics and returns
// the ordered, de-duplicated source slots the apply step must read.  An empty
// notification returns an empty set without touching the source.
std::vector<size_t> PvPlan(VisibilityOverlay::Impl *core,
                           const size_t *dirty, size_t m,
                           const PVFaceData *dirty_data);
// Commits the notified faces and rebuilds only their topological envelope.
void PvApply(VisibilityOverlay::Impl *core, const size_t *dirty, size_t m,
             const PVFaceData *dirty_data, const size_t *reads, size_t nr);
// Empty-notification commit: reset per-operation statistics, bump the version.
void PvBump(VisibilityOverlay::Impl *core);
uint64_t PvVersion(const VisibilityOverlay::Impl *core);
// Read-only cached snapshot access (no source mesh involved).
const PVFrameData &PvFrame(const VisibilityOverlay::Impl *core);
void PvCachedFace(const VisibilityOverlay::Impl *core, size_t slot,
                  PVFaceData &out);
// Hole-preserving constrained triangulation of one cell in plane coordinates.
void PvCellTriangles(
    const VisibilityOverlay::Impl *core, uint64_t cell_id,
    std::vector<std::array<std::array<double, 2>, 3>> &triangles);

}  // namespace pvdetail

template <class Mesh>
class ProjectedVisibility {
 public:
  typedef Mesh MeshType;

  ProjectedVisibility(const Mesh &mesh, const ProjectionFrame &frame);
  ~ProjectedVisibility();

  ProjectedVisibility(const ProjectedVisibility &) = delete;
  ProjectedVisibility &operator=(const ProjectedVisibility &) = delete;

  // Apply a batch of changed face slots.  Duplicate indices are allowed.
  // Only the notified faces, plus faces whose active projection overlaps the
  // old/new projection of a notified face with positive area, are read.
  void update(const Mesh &mesh, const std::vector<size_t> &dirty_faces);

  uint64_t version() const;
  const VisibilityOverlay &overlay() const;

  // Emit one triangle per arrangement cell, sourced from that cell's nearest
  // covering face.  face_source and corner_bary run parallel to out.face.
  void export_mesh(
      Mesh &out, std::vector<size_t> &face_source,
      std::vector<std::array<std::array<double, 3>, 3>> &corner_bary) const;

 private:
  class Session;
  Session *session_;
};

}  // namespace tri
}  // namespace vcg

#include "wrap/visibility/projected_visibility.hpp"

#endif  // WRAP_VISIBILITY_PROJECTED_VISIBILITY_H
