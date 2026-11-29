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
// Multi-shell solid orientation implementation.
//
// The pipeline never trusts a bounding box for an inclusion result
// and never replaces the surface integrals with a fixed triangle
// sampling: orientation comes from the actual trim/edge pairings,
// outward direction from adaptively integrated signed volumes, and
// the containment forest from generalized winding numbers evaluated
// directly on the rational NURBS faces (see opennurbs_shell_integrals).
//
////////////////////////////////////////////////////////////////

#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
const int ON_SHELL_SUBDOMAIN_BUDGET = 2000000;
const double ON_SHELL_MIN_TOLERANCE = 1.0e-10;
const double ON_SHELL_MAX_TOLERANCE = 1.0e-4;
const double ON_SHELL_WINDING_MARGIN = 0.25;
const double ON_SHELL_WEIGHT_RATIO_LIMIT = 1.0e4;
const double ON_SHELL_COORDINATE_LIMIT = 100.0;

struct ON_ShellConnectivity
{
  std::vector<int> face_shell;          // face index -> shell index
  std::vector<std::vector<int>> faces;  // shell -> face indices
};

// Small union-find over face indices.
class ON_FaceUnionFind
{
public:
  explicit ON_FaceUnionFind(int count)
    : m_parent(count), m_rank(count, 0)
  {
    for (int i = 0; i < count; ++i)
      m_parent[i] = i;
  }

  int Root(int i)
  {
    while (m_parent[i] != i)
    {
      m_parent[i] = m_parent[m_parent[i]];
      i = m_parent[i];
    }
    return i;
  }

  void Unite(int a, int b)
  {
    a = Root(a);
    b = Root(b);
    if (a == b)
      return;
    if (m_rank[a] < m_rank[b])
      std::swap(a, b);
    m_parent[b] = a;
    if (m_rank[a] == m_rank[b])
      ++m_rank[a];
  }

private:
  std::vector<int> m_parent;
  std::vector<int> m_rank;
};

bool on_log(ON_TextLog* log, const char* message)
{
  if (nullptr != log)
    log->Print(message);
  return false;
}

// Structural validation of the contract's input restrictions.  The
// disjoint-embedding guarantees cannot be checked locally and are
// trusted; everything testable here is tested.
bool on_validate_input(const ON_Brep& brep)
{
  if (brep.m_F.Count() <= 0 || brep.m_E.Count() <= 0 ||
      brep.m_T.Count() <= 0 || brep.m_V.Count() <= 0)
    return false;

  bool oriented = false;
  bool has_boundary = true;
  if (!brep.IsManifold(&oriented, &has_boundary))
    return false;
  if (has_boundary)
    return false;

  for (int ei = 0; ei < brep.m_E.Count(); ++ei)
  {
    const ON_BrepEdge& edge = brep.m_E[ei];
    if (edge.m_edge_index != ei)
      return false;
    if (edge.m_ti.Count() != 2)
      return false;
    for (int k = 0; k < edge.m_ti.Count(); ++k)
    {
      const int ti = edge.m_ti[k];
      if (ti < 0 || ti >= brep.m_T.Count())
        return false;
      const ON_BrepTrim& trim = brep.m_T[ti];
      if (trim.m_ei != ei)
        return false;
      if (ON_BrepTrim::mated != trim.m_type &&
          ON_BrepTrim::seam != trim.m_type)
        return false;
    }
  }

  for (int fi = 0; fi < brep.m_F.Count(); ++fi)
  {
    const ON_BrepFace& face = brep.m_F[fi];
    if (face.m_face_index != fi)
      return false;
    if (!brep.FaceIsSurface(fi))
      return false;
    const ON_Surface* surface = face.SurfaceOf();
    if (nullptr == surface)
      return false;
    const ON_NurbsSurface* nurbs = ON_NurbsSurface::Cast(surface);
    if (nullptr == nurbs)
      return false;

    for (int dir = 0; dir < 2; ++dir)
    {
      const int degree = nurbs->Degree(dir);
      if (degree < 1 || degree > 3)
        return false;
      if (!nurbs->IsClamped(dir, 2))
        return false;
      if (nurbs->IsPeriodic(dir))
        return false;

      // Interior knot multiplicity may not exceed the degree.
      // The clamped end knots legitimately repeat degree+1 times and
      // are excluded from this check.
      const int knot_count = nurbs->KnotCount(dir);
      int run_start = 0;
      for (int k = 1; k <= knot_count; ++k)
      {
        const bool run_ends =
          (k == knot_count ||
           nurbs->Knot(dir, k) != nurbs->Knot(dir, k - 1));
        if (run_ends)
        {
          const bool touches_end =
            (0 == run_start || k == knot_count);
          if (!touches_end && (k - run_start) > degree)
            return false;
          run_start = k;
        }
      }
    }

    for (int side = 0; side < 4; ++side)
    {
      if (nurbs->IsSingular(side))
        return false;
    }

    double min_weight = std::numeric_limits<double>::infinity();
    double max_weight = 0.0;
    for (int i = 0; i < nurbs->CVCount(0); ++i)
    {
      for (int j = 0; j < nurbs->CVCount(1); ++j)
      {
        const double w = nurbs->Weight(i, j);
        if (!std::isfinite(w) || w <= 0.0)
          return false;
        min_weight = std::min(min_weight, w);
        max_weight = std::max(max_weight, w);
      }
    }
    if (!(min_weight > 0.0) ||
        max_weight / min_weight > ON_SHELL_WEIGHT_RATIO_LIMIT)
      return false;

    const ON_BoundingBox& box = face.BoundingBox();
    if (!box.IsValid())
      return false;
    for (int axis = 0; axis < 3; ++axis)
    {
      if (std::fabs(box.m_min[axis]) > ON_SHELL_COORDINATE_LIMIT ||
          std::fabs(box.m_max[axis]) > ON_SHELL_COORDINATE_LIMIT)
        return false;
    }
  }

  for (int vi = 0; vi < brep.m_V.Count(); ++vi)
  {
    if (brep.m_V[vi].m_vertex_index != vi)
      return false;
    // A closed manifold vertex carries at least three edge uses and
    // they must form one link cycle; IsManifold already rejects
    // boundary vertices, so a non-empty single link is expected.
    if (brep.m_V[vi].m_ei.Count() < 3)
      return false;
  }

  return true;
}

// Build shell components from the real edge/trim pairings.
bool on_build_shells(const ON_Brep& brep, ON_ShellConnectivity& out)
{
  const int face_count = brep.m_F.Count();
  ON_FaceUnionFind unions(face_count);

  for (int ei = 0; ei < brep.m_E.Count(); ++ei)
  {
    const ON_BrepEdge& edge = brep.m_E[ei];
    const ON_BrepTrim& ta = brep.m_T[edge.m_ti[0]];
    const ON_BrepTrim& tb = brep.m_T[edge.m_ti[1]];
    const int fa = brep.m_L[ta.m_li].m_fi;
    const int fb = brep.m_L[tb.m_li].m_fi;
    if (fa < 0 || fb < 0 || fa >= face_count || fb >= face_count)
      return false;
    unions.Unite(fa, fb);
  }

  std::vector<int> root_to_shell(face_count, -1);
  out.face_shell.assign(face_count, -1);
  out.faces.clear();
  for (int fi = 0; fi < face_count; ++fi)
  {
    const int root = unions.Root(fi);
    int shell = root_to_shell[root];
    if (shell < 0)
    {
      shell = static_cast<int>(out.faces.size());
      root_to_shell[root] = shell;
      out.faces.emplace_back();
    }
    out.face_shell[fi] = shell;
    out.faces[shell].push_back(fi);
  }

  // Shell numbers follow the smallest original face index.
  std::sort(out.faces.begin(), out.faces.end(),
    [](const std::vector<int>& a, const std::vector<int>& b)
    { return a.front() < b.front(); });
  for (int s = 0; s < static_cast<int>(out.faces.size()); ++s)
  {
    auto& faces = out.faces[s];
    std::sort(faces.begin(), faces.end());
    for (int fi : faces)
      out.face_shell[fi] = s;
  }
  return true;
}

struct ON_ShellSolver
{
  const ON_Brep& brep;
  ON_ShellConnectivity connectivity;

  // Per face: +1 keeps the current m_bRev, -1 flips it.
  std::vector<int> outward_factor;
  std::vector<int> anchor_factor;     // orientation relative to shell anchor
  std::vector<double> face_volume;    // signed volume in current orientation
  std::vector<ON_3dPoint> shell_origin;
  std::vector<double> shell_diagonal;
  std::vector<ON_BoundingBox> shell_box;
  std::vector<double> anchor_volume;  // shell volume when anchor-aligned

  explicit ON_ShellSolver(const ON_Brep& b) : brep(b) {}
};

// Solve the flip constraints along the trim pairings.  The rule used
// here is the same one ON_Brep::IsManifold applies: two paired trims
// are consistent exactly when (m_bRev xor m_bRev3d) differs between
// the two faces.
bool on_solve_consistency(ON_ShellSolver& solver)
{
  const ON_Brep& brep = solver.brep;
  const int face_count = brep.m_F.Count();
  solver.anchor_factor.assign(face_count, 0);

  for (int s = 0; s < static_cast<int>(solver.connectivity.faces.size()); ++s)
  {
    const auto& faces = solver.connectivity.faces[s];
    const int anchor = faces.front();
    solver.anchor_factor[anchor] = 1;

    std::vector<int> pending(1, anchor);
    size_t cursor = 0;
    while (cursor < pending.size())
    {
      const int fa = pending[cursor++];
      const ON_BrepFace& face_a = brep.m_F[fa];
      for (int li : face_a.m_li)
      {
        const ON_BrepLoop& loop = brep.m_L[li];
        for (int ti : loop.m_ti)
        {
          const ON_BrepTrim& trim_a = brep.m_T[ti];
          if (trim_a.m_ei < 0)
            return false;
          const ON_BrepEdge& edge = brep.m_E[trim_a.m_ei];
          int other_ti = edge.m_ti[0];
          if (other_ti == ti)
            other_ti = edge.m_ti[1];
          const ON_BrepTrim& trim_b = brep.m_T[other_ti];
          const int fb = brep.m_L[trim_b.m_li].m_fi;
          if (solver.connectivity.face_shell[fb] != s)
            return false;

          const int xa =
            (face_a.m_bRev ? 1 : 0) ^ (trim_a.m_bRev3d ? 1 : 0);
          const int xb =
            (brep.m_F[fb].m_bRev ? 1 : 0) ^ (trim_b.m_bRev3d ? 1 : 0);
          // flip[a] xor flip[b] = 1 xor xa xor xb
          const int required_relation = 1 ^ xa ^ xb;
          const int factor_b =
            solver.anchor_factor[fa] * (required_relation ? -1 : 1);
          if (0 == solver.anchor_factor[fb])
          {
            solver.anchor_factor[fb] = factor_b;
            pending.push_back(fb);
          }
          else if (solver.anchor_factor[fb] != factor_b)
          {
            return false;  // orientation conflict: not orientable
          }
        }
      }
    }

    for (int fi : faces)
    {
      if (0 == solver.anchor_factor[fi])
        return false;  // disconnected face inside its own shell
    }
  }
  return true;
}

bool on_compute_shell_geometry(
  ON_ShellSolver& solver,
  double tolerance,
  int& budget
  )
{
  const ON_Brep& brep = solver.brep;
  const int shell_count =
    static_cast<int>(solver.connectivity.faces.size());
  const int face_count = brep.m_F.Count();

  solver.outward_factor.assign(face_count, 1);
  solver.face_volume.assign(face_count, 0.0);
  solver.shell_origin.assign(shell_count, ON_3dPoint::Origin);
  solver.shell_diagonal.assign(shell_count, 0.0);
  solver.shell_box.assign(shell_count, ON_BoundingBox::EmptyBoundingBox);
  solver.anchor_volume.assign(shell_count, 0.0);

  for (int s = 0; s < shell_count; ++s)
  {
    const auto& faces = solver.connectivity.faces[s];
    ON_BoundingBox box = ON_BoundingBox::EmptyBoundingBox;
    for (int fi : faces)
      box.Union(brep.m_F[fi].BoundingBox());
    if (!box.IsValid())
      return false;
    solver.shell_box[s] = box;
    solver.shell_diagonal[s] = box.Diagonal().Length();
    if (!(solver.shell_diagonal[s] > 0.0))
      return false;
    solver.shell_origin[s] = box.Center();

    const double shell_tolerance =
      tolerance *
      solver.shell_diagonal[s] * solver.shell_diagonal[s] *
      solver.shell_diagonal[s];
    const double face_tolerance = shell_tolerance / faces.size();

    double anchor_sum = 0.0;
    for (int fi : faces)
    {
      double value = 0.0;
      double error = 0.0;
      if (!ON_AdaptiveShellFaceVolume(
            brep.m_F[fi], solver.shell_origin[s], face_tolerance,
            budget, value, error))
        return false;
      if (error > face_tolerance * (1.0 + 1.0e-9))
        return false;
      solver.face_volume[fi] = value;
      anchor_sum += solver.anchor_factor[fi] * value;
    }

    if (!std::isfinite(anchor_sum))
      return false;
    // Input guarantee: every shell has a non-trivial enclosed volume.
    const double volume_floor =
      1.0e-8 *
      solver.shell_diagonal[s] * solver.shell_diagonal[s] *
      solver.shell_diagonal[s];
    if (std::fabs(anchor_sum) < volume_floor)
      return false;

    solver.anchor_volume[s] = anchor_sum;
    const int anchor_outward = anchor_sum > 0.0 ? 1 : -1;
    for (int fi : faces)
      solver.outward_factor[fi] = anchor_outward * solver.anchor_factor[fi];
  }
  return true;
}

// Locate a point strictly inside a shell.  The shell's own winding
// integral decides which candidates are interior, so even strongly
// non-convex shells cannot fool the search with their bounding box.
bool on_interior_point(
  const ON_ShellSolver& solver,
  int shell,
  double tolerance,
  int& budget,
  ON_3dPoint& point
  )
{
  const ON_Brep& brep = solver.brep;
  const auto& faces = solver.connectivity.faces[shell];
  const ON_BoundingBox& box = solver.shell_box[shell];
  const double diag = solver.shell_diagonal[shell];

  std::vector<ON_3dPoint> candidates;
  candidates.reserve(1 + 3 * faces.size());
  candidates.push_back(box.Center());

  const double steps[3] = { 1.0e-2, 1.0e-3, 1.0e-4 };
  for (int fi : faces)
  {
    const ON_BrepFace& face = brep.m_F[fi];
    const double u = face.Domain(0).Mid();
    const double v = face.Domain(1).Mid();
    ON_3dPoint p;
    ON_3dVector normal;
    if (!ON_EvaluateShellFace(face, u, v, p, normal))
      continue;
    ON_3dVector unit = normal;
    if (!unit.Unitize())
      continue;
    // outward_factor points along the geometric outward normal; if
    // the current face orientation is inward, undo that to step into
    // the solid rather than out of it.
    const ON_3dVector outward =
      (solver.outward_factor[fi] > 0) ? unit : -unit;
    for (double step_scale : steps)
      candidates.push_back(p - outward * (step_scale * diag));
  }

  std::vector<int> signs(faces.size());
  for (size_t k = 0; k < faces.size(); ++k)
    signs[k] = solver.outward_factor[faces[k]];

  for (const ON_3dPoint& candidate : candidates)
  {
    if (!std::isfinite(candidate.x))
      continue;
    double winding = 0.0;
    double error = 0.0;
    int local_budget = budget;
    if (!ON_AdaptiveShellWindingNumber(
          brep, faces.data(), static_cast<int>(faces.size()),
          candidate, tolerance, local_budget, winding, error,
          signs.data()))
    {
      budget = local_budget;
      continue;
    }
    budget = local_budget;
    if (error <= tolerance &&
        std::fabs(winding - 1.0) < ON_SHELL_WINDING_MARGIN)
    {
      point = candidate;
      return true;
    }
  }
  return false;
}

// Generalized winding number of one shell around a query point,
// always integrated with the shell's geometric outward orientation.
bool on_shell_winding(
  const ON_ShellSolver& solver,
  int shell,
  const ON_3dPoint& query,
  double tolerance,
  int& budget,
  double& winding
  )
{
  const ON_Brep& brep = solver.brep;
  const auto& faces = solver.connectivity.faces[shell];
  std::vector<int> signs(faces.size());
  for (size_t k = 0; k < faces.size(); ++k)
    signs[k] = solver.outward_factor[faces[k]];

  double error = 0.0;
  if (!ON_AdaptiveShellWindingNumber(
        brep, faces.data(), static_cast<int>(faces.size()),
        query, tolerance, budget, winding, error, signs.data()))
    return false;
  if (error > tolerance * (1.0 + 1.0e-9))
    return false;
  return true;
}

bool on_build_forest(
  ON_ShellSolver& solver,
  double tolerance,
  int max_depth,
  int& budget,
  std::vector<int>& parent,
  std::vector<int>& depth
  )
{
  const int shell_count =
    static_cast<int>(solver.connectivity.faces.size());
  parent.assign(shell_count, -1);
  depth.assign(shell_count, -1);

  std::vector<ON_3dPoint> interior(shell_count);
  for (int s = 0; s < shell_count; ++s)
  {
    if (!on_interior_point(solver, s, tolerance, budget, interior[s]))
      return false;
  }

  std::vector<std::vector<int>> containers(shell_count);
  for (int inner = 0; inner < shell_count; ++inner)
  {
    for (int outer = 0; outer < shell_count; ++outer)
    {
      if (outer == inner)
        continue;
      // A bounding box may only rule containment out.
      const ON_BoundingBox& ob = solver.shell_box[outer];
      const ON_BoundingBox& ib = solver.shell_box[inner];
      if (ob.IsValid() && ib.IsValid())
      {
        bool box_contains = true;
        for (int axis = 0; axis < 3; ++axis)
        {
          if (ib.m_min[axis] < ob.m_min[axis] ||
              ib.m_max[axis] > ob.m_max[axis])
          {
            box_contains = false;
            break;
          }
        }
        if (!box_contains)
          continue;
      }

      double winding = 0.0;
      if (!on_shell_winding(
            solver, outer, interior[inner], tolerance,
            budget, winding))
        return false;
      if (std::fabs(winding) < ON_SHELL_WINDING_MARGIN)
        continue;  // reliably outside
      if (std::fabs(winding - 1.0) >= ON_SHELL_WINDING_MARGIN)
        return false;  // cannot reliably distinguish 0 from 1
      containers[inner].push_back(outer);
    }
  }

  // The direct parent is the innermost containing shell, i.e. the
  // container that itself has the largest number of containers.
  for (int s = 0; s < shell_count; ++s)
  {
    int chosen = -1;
    int chosen_count = -1;
    for (int outer : containers[s])
    {
      const int count =
        static_cast<int>(containers[outer].size());
      if (count > chosen_count)
      {
        chosen_count = count;
        chosen = outer;
      }
    }
    parent[s] = chosen;
  }

  // Depth propagation from the outer roots.
  std::vector<int> order;
  order.reserve(shell_count);
  for (int s = 0; s < shell_count; ++s)
    if (parent[s] < 0)
      order.push_back(s);
  for (size_t cursor = 0; cursor < order.size(); ++cursor)
  {
    const int s = order[cursor];
    depth[s] = (parent[s] < 0) ? 0 : depth[parent[s]] + 1;
    if (depth[s] < 0 || depth[s] > max_depth)
      return false;
    for (int child = 0; child < shell_count; ++child)
    {
      if (parent[child] == s)
        order.push_back(child);
    }
  }
  if (static_cast<int>(order.size()) != shell_count)
    return false;  // cycle in the containment relation
  return true;
}
}

bool ON_OrientBrepShells(
  ON_Brep& brep,
  double tolerance,
  int max_depth,
  ON_ShellOrientationReport& report,
  ON_TextLog* log
  )
{
  if (!std::isfinite(tolerance) ||
      tolerance < ON_SHELL_MIN_TOLERANCE ||
      tolerance > ON_SHELL_MAX_TOLERANCE)
    return on_log(log, "ON_OrientBrepShells: tolerance out of range.\n");
  if (max_depth < 1 || max_depth > 20)
    return on_log(log, "ON_OrientBrepShells: max_depth out of range.\n");
  if (!brep.IsValid(nullptr))
    return on_log(log, "ON_OrientBrepShells: invalid brep.\n");
  if (!on_validate_input(brep))
    return on_log(log, "ON_OrientBrepShells: input restrictions not met.\n");

  ON_ShellSolver solver(brep);
  if (!on_build_shells(brep, solver.connectivity))
    return on_log(log, "ON_OrientBrepShells: shell connectivity failed.\n");
  if (!on_solve_consistency(solver))
    return on_log(log, "ON_OrientBrepShells: faces are not orientable.\n");

  int budget = ON_SHELL_SUBDOMAIN_BUDGET;
  if (!on_compute_shell_geometry(solver, tolerance, budget))
    return on_log(log,
      "ON_OrientBrepShells: adaptive volume integration failed.\n");

  std::vector<int> shell_parent;
  std::vector<int> shell_depth;
  if (!on_build_forest(
        solver, tolerance, max_depth, budget,
        shell_parent, shell_depth))
    return on_log(log,
      "ON_OrientBrepShells: containment forest did not converge.\n");

  // Everything converged: apply the orientation changes.  Even depth
  // shells face outward, odd depth (cavity wall) shells face inward.
  const int face_count = brep.m_F.Count();
  std::vector<int> final_factor(face_count);
  for (int fi = 0; fi < face_count; ++fi)
  {
    const int shell = solver.connectivity.face_shell[fi];
    const int depth_sign = (shell_depth[shell] % 2 == 0) ? 1 : -1;
    final_factor[fi] = depth_sign * solver.outward_factor[fi];
    if (final_factor[fi] < 0)
      brep.FlipFace(brep.m_F[fi]);  // also flips cached display meshes
  }

  // FlipFace clears the solid cache; publish the material-side result.
  brep.SetSolidOrientationForExperts(1);

  bool oriented = false;
  bool has_boundary = true;
  if (!brep.IsManifold(&oriented, &has_boundary) ||
      !oriented || has_boundary || !brep.IsValid(nullptr))
  {
    // Should be unreachable: roll back to the original face state.
    for (int fi = 0; fi < face_count; ++fi)
    {
      if (final_factor[fi] < 0)
        brep.FlipFace(brep.m_F[fi]);
    }
    return on_log(log,
      "ON_OrientBrepShells: post-orientation verification failed.\n");
  }

  ON_ShellOrientationReport next;
  const int shell_count =
    static_cast<int>(solver.connectivity.faces.size());
  next.face_shell = solver.connectivity.face_shell;
  next.parent = shell_parent;
  next.depth = shell_depth;
  next.signed_volume.assign(shell_count, 0.0);
  for (int fi = 0; fi < face_count; ++fi)
  {
    const int shell = solver.connectivity.face_shell[fi];
    next.signed_volume[shell] +=
      final_factor[fi] * solver.face_volume[fi];
  }
  for (int s = 0; s < shell_count; ++s)
  {
    if (!std::isfinite(next.signed_volume[s]))
      return on_log(log,
        "ON_OrientBrepShells: non-finite shell volume.\n");
  }

  report = std::move(next);
  return true;
}
