#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals_internal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

/*
  Multi-shell material orientation.

  Stage 1  walk the real trim/edge pairings to split the BRep into closed
           shells and restore a coherent face orientation on each shell.
  Stage 2  integrate the signed volume of every (coherent) shell directly
           on its rational NURBS faces and point each shell geometrically
           outward.
  Stage 3  build the containment forest with generalized winding number
           integrals evaluated on the outward shells; bounding boxes are
           only used to rule containment out.
  Stage 4  flip odd-depth cavity walls inward, sync meshes and the solid
           cache through ON_Brep::FlipFace, and publish the report.
*/

namespace {

constexpr double kMinTolerance = 1e-10;
constexpr double kMaxTolerance = 1e-4;
constexpr double kMaxWeightRatio = 1.0e4;
constexpr double kWindingAmbiguous = 0.25;

struct ShellInfo
{
  std::vector<int> faces;
  ON_BoundingBox bbox;
  ON_3dPoint center = ON_3dPoint::Origin;
  double diagonal = 0.0;
  double outward_volume = 0.0;
  int parent = -1;
  int depth = 0;
};

class Rollback
{
public:
  explicit Rollback(ON_Brep& brep) : m_brep(brep) {}
  ~Rollback()
  {
    if (m_committed)
      return;
    // Undo flips in reverse; ON_Mesh::Flip() is its own inverse, so the
    // analysis/render/preview meshes and normals return to their original
    // winding as well.  FlipFace leaves the lazy solid cache unset, which is
    // recomputed identically on the next query.
    for (auto it = m_flipped.rbegin(); it != m_flipped.rend(); ++it)
      m_brep.FlipFace(m_brep.m_F[*it]);
  }
  Rollback(const Rollback&) = delete;
  Rollback& operator=(const Rollback&) = delete;

  void flip(int face_index)
  {
    m_brep.FlipFace(m_brep.m_F[face_index]);
    m_flipped.push_back(face_index);
  }
  void commit() { m_committed = true; }

private:
  ON_Brep& m_brep;
  std::vector<int> m_flipped;
  bool m_committed = false;
};

void log_reject(ON_TextLog* log, const char* message)
{
  if (nullptr != log)
    log->Print("ON_OrientBrepShells rejected: %s\n", message);
}

bool valid_nurbs_surface(const ON_NurbsSurface& srf, ON_TextLog* log)
{
  for (int dir = 0; dir < 2; ++dir)
  {
    const int degree = srf.Degree(dir);
    if (degree < 1 || degree > 3)
    {
      log_reject(log, "surface degree outside [1,3]");
      return false;
    }
    if (!srf.IsClamped(dir, 2) || srf.IsPeriodic(dir))
    {
      log_reject(log, "surface is not clamped and non-periodic");
      return false;
    }
    const ON_Interval domain = srf.Domain(dir);
    if (!domain.IsIncreasing() || !std::isfinite(domain.Min()) ||
        !std::isfinite(domain.Max()))
    {
      log_reject(log, "surface domain is invalid");
      return false;
    }
    const int knot_count = srf.KnotCount(dir);
    for (int ki = 0; ki < knot_count; ++ki)
    {
      const double knot = srf.Knot(dir, ki);
      if (!std::isfinite(knot))
      {
        log_reject(log, "non-finite knot");
        return false;
      }
      if (knot > domain.Min() && knot < domain.Max())
      {
        if (srf.KnotMultiplicity(dir, ki) > degree)
        {
          log_reject(log, "interior knot multiplicity exceeds degree");
          return false;
        }
      }
    }
  }
  for (int side = 0; side < 4; ++side)
  {
    if (srf.IsSingular(side))
    {
      log_reject(log, "surface has a singular edge");
      return false;
    }
  }

  double min_weight = std::numeric_limits<double>::infinity();
  double max_weight = 0.0;
  const int n0 = srf.CVCount(0);
  const int n1 = srf.CVCount(1);
  for (int i = 0; i < n0; ++i)
  {
    for (int j = 0; j < n1; ++j)
    {
      ON_4dPoint cv;
      if (!srf.GetCV(i, j, cv))
      {
        log_reject(log, "unable to read control vertex");
        return false;
      }
      if (!(std::isfinite(cv.x) && std::isfinite(cv.y) &&
            std::isfinite(cv.z) && std::isfinite(cv.w)))
      {
        log_reject(log, "non-finite control vertex");
        return false;
      }
      if (!(cv.w > 0.0))
      {
        log_reject(log, "non-positive control weight");
        return false;
      }
      min_weight = std::min(min_weight, cv.w);
      max_weight = std::max(max_weight, cv.w);
    }
  }
  if (max_weight / min_weight > kMaxWeightRatio)
  {
    log_reject(log, "control weight ratio exceeds 1e4");
    return false;
  }
  return true;
}

bool validate_input(const ON_Brep& brep, ON_TextLog* log)
{
  if (brep.m_F.Count() <= 0)
  {
    log_reject(log, "brep has no faces");
    return false;
  }
  if (!brep.IsValid())
  {
    log_reject(log, "brep topology or geometry is not valid");
    return false;
  }

  const int face_count = brep.m_F.Count();
  for (int fi = 0; fi < face_count; ++fi)
  {
    const ON_BrepFace& face = brep.m_F[fi];
    if (face.m_face_index != fi)
    {
      log_reject(log, "brep is not compact");
      return false;
    }
    if (!brep.FaceIsSurface(fi))
    {
      log_reject(log, "face is not a full surface face");
      return false;
    }
    const ON_Surface* srf = face.SurfaceOf();
    if (nullptr == srf)
    {
      log_reject(log, "face has no surface");
      return false;
    }
    const ON_NurbsSurface* nurbs = ON_NurbsSurface::Cast(srf);
    if (nullptr == nurbs)
    {
      log_reject(log, "face surface is not a NURBS surface");
      return false;
    }
    if (!valid_nurbs_surface(*nurbs, log))
      return false;
  }

  const int edge_count = brep.m_E.Count();
  for (int ei = 0; ei < edge_count; ++ei)
  {
    const ON_BrepEdge& edge = brep.m_E[ei];
    if (edge.m_ti.Count() != 2)
    {
      log_reject(log, "edge does not have exactly two trims");
      return false;
    }
    for (int k = 0; k < 2; ++k)
    {
      const int ti = edge.m_ti[k];
      if (ti < 0 || ti >= brep.m_T.Count())
      {
        log_reject(log, "edge references an invalid trim");
        return false;
      }
      const ON_BrepTrim& trim = brep.m_T[ti];
      if (trim.m_type != ON_BrepTrim::mated &&
          trim.m_type != ON_BrepTrim::seam)
      {
        log_reject(log, "trim is not mated or seam");
        return false;
      }
      if (trim.m_li < 0 || trim.m_li >= brep.m_L.Count())
      {
        log_reject(log, "trim references an invalid loop");
        return false;
      }
      const int fi = brep.m_L[trim.m_li].m_fi;
      if (fi < 0 || fi >= face_count)
      {
        log_reject(log, "loop references an invalid face");
        return false;
      }
    }
  }
  return true;
}

// Effective trim direction including the owning face's reversal.
int effective_trim_sign(const ON_Brep& brep, int trim_index)
{
  const ON_BrepTrim& trim = brep.m_T[trim_index];
  const int face_index = brep.m_L[trim.m_li].m_fi;
  return (trim.m_bRev3d ? 1 : 0) ^ (brep.m_F[face_index].m_bRev ? 1 : 0);
}

int trim_face(const ON_Brep& brep, int trim_index)
{
  return brep.m_L[brep.m_T[trim_index].m_li].m_fi;
}

// Split into shells over edge adjacency and assign, per face, whether it has
// to be flipped to reach a coherent shell orientation.
bool build_shells(
  const ON_Brep& brep,
  std::vector<ShellInfo>& shells,
  std::vector<int>& face_shell,
  std::vector<int>& needs_flip,
  ON_TextLog* log
  )
{
  const int face_count = brep.m_F.Count();
  face_shell.assign(face_count, -1);
  needs_flip.assign(face_count, 0);

  struct Adjacency
  {
    int neighbor_face;
    int trim_index;
    int neighbor_trim_index;
  };
  std::vector<std::vector<Adjacency>> adjacent(face_count);
  const int edge_count = brep.m_E.Count();
  for (int ei = 0; ei < edge_count; ++ei)
  {
    const ON_BrepEdge& edge = brep.m_E[ei];
    const int t0 = edge.m_ti[0];
    const int t1 = edge.m_ti[1];
    const int f0 = trim_face(brep, t0);
    const int f1 = trim_face(brep, t1);
    if (f0 == f1)
    {
      // Seam trims of one face: coherence is handled by the trim flags and
      // does not connect distinct faces.
      continue;
    }
    adjacent[f0].push_back({ f1, t0, t1 });
    adjacent[f1].push_back({ f0, t1, t0 });
  }

  for (int seed = 0; seed < face_count; ++seed)
  {
    if (face_shell[seed] != -1)
      continue;
    const int shell_index = static_cast<int>(shells.size());
    ShellInfo shell;
    std::vector<int> queue;
    queue.push_back(seed);
    face_shell[seed] = shell_index;
    shell.faces.push_back(seed);
    needs_flip[seed] = 0;

    while (!queue.empty())
    {
      const int fi = queue.back();
      queue.pop_back();
      for (const Adjacency& link : adjacent[fi])
      {
        const int fj = link.neighbor_face;
        // Coherent manifold pairing requires opposite effective trim
        // directions (see ON_Brep::IsManifold).
        const int sign_i =
          effective_trim_sign(brep, link.trim_index) ^ needs_flip[fi];
        const int base_sign_j = effective_trim_sign(brep, link.neighbor_trim_index);
        const int required_flip_j = 1 ^ sign_i ^ base_sign_j;
        if (face_shell[fj] == -1)
        {
          face_shell[fj] = shell_index;
          needs_flip[fj] = required_flip_j;
          shell.faces.push_back(fj);
          queue.push_back(fj);
        }
        else if (face_shell[fj] != shell_index)
        {
          log_reject(log, "shell adjacency crosses shell components");
          return false;
        }
        else if (needs_flip[fj] != required_flip_j)
        {
          log_reject(log, "shell is not orientable from its trim pairings");
          return false;
        }
      }
    }
    shells.push_back(std::move(shell));
  }

  // Number shells by their smallest original face index.
  std::vector<int> order(shells.size());
  for (size_t i = 0; i < order.size(); ++i)
    order[i] = static_cast<int>(i);
  std::sort(order.begin(), order.end(), [&](int a, int b) {
    return *std::min_element(shells[a].faces.begin(), shells[a].faces.end())
         < *std::min_element(shells[b].faces.begin(), shells[b].faces.end());
  });
  std::vector<ShellInfo> reordered;
  reordered.reserve(shells.size());
  std::vector<int> old_to_new(shells.size(), -1);
  for (size_t new_index = 0; new_index < order.size(); ++new_index)
  {
    old_to_new[order[new_index]] = static_cast<int>(new_index);
    reordered.push_back(std::move(shells[order[new_index]]));
  }
  shells = std::move(reordered);
  for (int fi = 0; fi < face_count; ++fi)
    face_shell[fi] = old_to_new[face_shell[fi]];
  return true;
}

bool shell_geometry(ON_Brep& brep, ShellInfo& shell)
{
  shell.bbox.Destroy();
  for (int fi : shell.faces)
  {
    ON_BoundingBox face_box;
    if (!brep.m_F[fi].GetBoundingBox(face_box, false))
      return false;
    shell.bbox.Union(face_box);
  }
  if (!shell.bbox.IsValid())
    return false;
  shell.center = shell.bbox.Center();
  shell.diagonal = shell.bbox.Diagonal().Length();
  return shell.diagonal > 0.0 && std::isfinite(shell.diagonal);
}

// Sum the adaptive per-face signed volumes of a coherently oriented shell.
bool integrate_shell_volume(
  ON_Brep& brep,
  const ShellInfo& shell,
  double tolerance,
  double& volume
  )
{
  volume = 0.0;
  const double shell_tolerance =
    tolerance * shell.diagonal * shell.diagonal * shell.diagonal;
  const double face_tolerance =
    shell_tolerance / static_cast<double>(shell.faces.size());
  unsigned long long total_budget =
    opennurbs_shell_integrals::kShellIntegralSubdomainBudget;
  for (int fi : shell.faces)
  {
    const unsigned long long elements =
      opennurbs_shell_integrals::face_element_count(brep.m_F[fi]);
    if (0 == elements)
      return false;
    unsigned long long budget =
      std::min(total_budget,
               opennurbs_shell_integrals::kShellIntegralSubdomainBudget);
    double face_volume = 0.0;
    if (!opennurbs_shell_integrals::adaptive_signed_volume(
          brep.m_F[fi], shell.center, face_tolerance, budget, face_volume))
      return false;
    volume += face_volume;
  }
  return std::isfinite(volume);
}

// Winding of an outward-oriented shell at a query point on another shell.
bool shell_winding(
  ON_Brep& brep,
  const ShellInfo& shell,
  const ON_3dPoint& query,
  double tolerance,
  double& winding
  )
{
  winding = 0.0;
  const double face_tolerance =
    tolerance / static_cast<double>(shell.faces.size());
  for (int fi : shell.faces)
  {
    unsigned long long budget =
      opennurbs_shell_integrals::kShellIntegralSubdomainBudget;
    double face_winding = 0.0;
    if (!opennurbs_shell_integrals::adaptive_winding_number(
          brep.m_F[fi], query, face_tolerance, budget, face_winding))
      return false;
    winding += face_winding;
  }
  return std::isfinite(winding);
}

// Points just inside a shell, taken from face midpoints shifted along the
// inward (negative outward) normal by a fraction of the shell diagonal that
// stays below the guaranteed inter-shell gap.
bool interior_queries(
  ON_Brep& brep,
  const ShellInfo& shell,
  std::vector<ON_3dPoint>& queries
  )
{
  const double delta = 1.0e-4 * shell.diagonal;
  const size_t wanted = std::min<size_t>(5, shell.faces.size());
  for (size_t k = 0; k < wanted; ++k)
  {
    const size_t pick =
      (k * shell.faces.size()) / wanted;
    const int fi = shell.faces[pick];
    const ON_BrepFace& face = brep.m_F[fi];
    const double u = face.Domain(0).Mid();
    const double v = face.Domain(1).Mid();
    ON_3dPoint p;
    ON_3dVector area;
    if (!ON_EvaluateShellFace(face, u, v, p, area))
      return false;
    ON_3dVector normal = area;
    if (!normal.Unitize())
      return false;
    const ON_3dPoint q = p - normal * delta;
    if (!(std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z)))
      return false;
    queries.push_back(q);
  }
  return !queries.empty();
}

enum class WindingClass
{
  Outside,
  Inside,
  Ambiguous
};

WindingClass classify(double winding)
{
  if (!std::isfinite(winding))
    return WindingClass::Ambiguous;
  // An interior point of an outward-oriented closed shell has winding 1,
  // an exterior point 0; anything in between the two safe windows means
  // the integral cannot reliably separate them.
  if (std::fabs(winding - 1.0) <= kWindingAmbiguous)
    return WindingClass::Inside;
  if (std::fabs(winding) <= kWindingAmbiguous)
    return WindingClass::Outside;
  return WindingClass::Ambiguous;
}

bool build_containment(
  ON_Brep& brep,
  std::vector<ShellInfo>& shells,
  double tolerance,
  int max_depth,
  ON_TextLog* log
  )
{
  const int shell_count = static_cast<int>(shells.size());
  // contains[a][b] == true means shell b lies inside shell a.
  std::vector<std::vector<bool>> contains(
    shell_count, std::vector<bool>(shell_count, false));

  for (int a = 0; a < shell_count; ++a)
  {
    for (int b = 0; b < shell_count; ++b)
    {
      if (a == b)
        continue;
      // Bounding boxes may only rule containment out, never assert it.
      bool bbox_can_overlap = true;
      {
        const ON_BoundingBox& box_a = shells[a].bbox;
        const ON_BoundingBox& box_b = shells[b].bbox;
        if (box_b.m_min.x > box_a.m_max.x || box_b.m_max.x < box_a.m_min.x ||
            box_b.m_min.y > box_a.m_max.y || box_b.m_max.y < box_a.m_min.y ||
            box_b.m_min.z > box_a.m_max.z || box_b.m_max.z < box_a.m_min.z)
        {
          bbox_can_overlap = false;
        }
      }
      if (!bbox_can_overlap)
      {
        contains[a][b] = false;
        continue;
      }

      std::vector<ON_3dPoint> queries;
      if (!interior_queries(brep, shells[b], queries))
      {
        log_reject(log, "unable to build interior query points");
        return false;
      }
      int inside_votes = 0;
      int outside_votes = 0;
      for (const ON_3dPoint& q : queries)
      {
        double winding = 0.0;
        if (!shell_winding(brep, shells[a], q, tolerance, winding))
        {
          log_reject(log, "winding integral did not converge");
          return false;
        }
        const WindingClass label = classify(winding);
        if (label == WindingClass::Ambiguous)
        {
          log_reject(log, "winding number cannot distinguish 0 from 1");
          return false;
        }
        if (label == WindingClass::Inside)
          ++inside_votes;
        else
          ++outside_votes;
      }
      if (inside_votes != 0 && outside_votes != 0)
      {
        log_reject(log, "inconsistent containment votes inside a shell");
        return false;
      }
      contains[a][b] = (inside_votes > 0);
    }
  }

  // Resolve the nearest enclosing shell (deepest container) and the depth
  // by repeated relaxation over the containment relation.
  for (int b = 0; b < shell_count; ++b)
  {
    shells[b].parent = -1;
    shells[b].depth = 0;
  }
  bool changed = true;
  int iterations = 0;
  while (changed)
  {
    changed = false;
    ++iterations;
    if (iterations > shell_count + 1)
    {
      log_reject(log, "containment forest has a cycle");
      return false;
    }
    for (int b = 0; b < shell_count; ++b)
    {
      int deepest = -1;
      int deepest_depth = -1;
      for (int a = 0; a < shell_count; ++a)
      {
        if (!contains[a][b])
          continue;
        if (shells[a].depth > deepest_depth)
        {
          deepest_depth = shells[a].depth;
          deepest = a;
        }
      }
      const int expected_parent = deepest;
      const int expected_depth = (deepest == -1) ? 0 : shells[deepest].depth + 1;
      if (shells[b].parent != expected_parent || shells[b].depth != expected_depth)
      {
        shells[b].parent = expected_parent;
        shells[b].depth = expected_depth;
        changed = true;
      }
    }
  }

  for (const ShellInfo& shell : shells)
  {
    if (shell.depth >= max_depth)
    {
      log_reject(log, "containment depth exceeds max_depth");
      return false;
    }
  }
  return true;
}

} // namespace

bool ON_OrientBrepShells(
  ON_Brep& brep,
  double tolerance,
  int max_depth,
  ON_ShellOrientationReport& report,
  ON_TextLog* text_log
  )
{
  if (!std::isfinite(tolerance) || tolerance < kMinTolerance ||
      tolerance > kMaxTolerance)
  {
    log_reject(text_log, "tolerance outside [1e-10,1e-4]");
    return false;
  }
  if (max_depth < 1 || max_depth > 20)
  {
    log_reject(text_log, "max_depth outside [1,20]");
    return false;
  }
  if (!validate_input(brep, text_log))
    return false;

  Rollback rollback(brep);

  std::vector<ShellInfo> shells;
  std::vector<int> face_shell;
  std::vector<int> coherence_flip;
  if (!build_shells(brep, shells, face_shell, coherence_flip, text_log))
    return false;

  // Stage 1: make every shell internally coherent.
  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    if (coherence_flip[fi])
      rollback.flip(fi);
  }

  for (ShellInfo& shell : shells)
  {
    if (!shell_geometry(brep, shell))
    {
      log_reject(text_log, "unable to evaluate shell geometry bounds");
      return false;
    }
  }

  // Stage 2: outward orientation from the signed volume of each shell.
  std::vector<double> outward_volume(shells.size(), 0.0);
  for (int si = 0; si < static_cast<int>(shells.size()); ++si)
  {
    double volume = 0.0;
    if (!integrate_shell_volume(brep, shells[si], tolerance, volume))
    {
      log_reject(text_log, "volume integral did not converge");
      return false;
    }
    if (!std::isfinite(volume) || volume == 0.0)
    {
      log_reject(text_log, "shell volume is not a usable positive number");
      return false;
    }
    if (volume < 0.0)
    {
      for (int fi : shells[si].faces)
        rollback.flip(fi);
      volume = -volume;
    }
    outward_volume[si] = volume;
  }

  // Stage 3: containment forest via generalized winding numbers.
  if (!build_containment(brep, shells, tolerance, max_depth, text_log))
    return false;

  // Stage 4: odd-depth cavity walls point into their geometric interior.
  for (int si = 0; si < static_cast<int>(shells.size()); ++si)
  {
    if (shells[si].depth % 2 == 1)
    {
      for (int fi : shells[si].faces)
        rollback.flip(fi);
    }
  }

  // Verify the trim/edge walk produced a closed oriented manifold and
  // publish the material-exterior solid cache.
  bool is_oriented = false;
  bool has_boundary = true;
  if (!brep.IsManifold(&is_oriented, &has_boundary) ||
      !is_oriented || has_boundary)
  {
    log_reject(text_log, "oriented brep is not a closed oriented manifold");
    return false;
  }
  brep.SetSolidOrientationForExperts(1);
  if (!brep.IsSolid() || brep.SolidOrientation() != 1)
  {
    log_reject(text_log, "solid orientation cache could not be published");
    return false;
  }

  ON_ShellOrientationReport next;
  next.face_shell = face_shell;
  next.parent.resize(shells.size());
  next.depth.resize(shells.size());
  next.signed_volume.resize(shells.size());
  for (int si = 0; si < static_cast<int>(shells.size()); ++si)
  {
    next.parent[si] = shells[si].parent;
    next.depth[si] = shells[si].depth;
    next.signed_volume[si] =
      (shells[si].depth % 2 == 0 ? 1.0 : -1.0) * outward_volume[si];
  }

  report = std::move(next);
  rollback.commit();
  return true;
}
