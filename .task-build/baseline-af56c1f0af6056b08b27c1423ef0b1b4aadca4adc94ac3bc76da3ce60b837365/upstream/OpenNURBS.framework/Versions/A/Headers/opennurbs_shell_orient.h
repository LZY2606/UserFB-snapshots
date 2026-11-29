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
// Consistent material orientation for multi-shell solid breps.
//
// A brep made of several closed, mutually non-intersecting NURBS
// shells can have locally scrambled face orientations.  The entry
// point below:
//
//   1. recovers one consistent orientation per shell from the
//      real trim/edge pairings,
//   2. makes every shell geometrically outward-facing using its
//      adaptively integrated signed volume,
//   3. builds the shell containment forest with generalized winding
//      number integrals evaluated directly on the rational surfaces,
//   4. turns even-depth shells outward and odd-depth (cavity wall)
//      shells toward their geometric interior.
//
// Geometry, parameterization and all edge/trim/loop/vertex indices
// are preserved; only face orientation, the face display meshes and
// the solid orientation cache are updated.
//
////////////////////////////////////////////////////////////////

#if !defined(OPENNURBS_SHELL_ORIENT_INC_)
#define OPENNURBS_SHELL_ORIENT_INC_

#include "opennurbs.h"
#include <vector>

// Shell orientation report.  face_shell is indexed by the original
// brep face index; parent, depth and signed_volume are indexed by the
// shell number (shells are ordered by their smallest original face).
struct ON_ShellOrientationReport
{
  // Shell number owning each face, one entry per original face.
  std::vector<int> face_shell;

  // Shell number of the nearest enclosing shell, or -1 for an outer
  // root shell.  One entry per shell.
  std::vector<int> parent;

  // Containment depth: 0 for an outer root, 1 for its cavity wall,
  // 2 for the solid inside that cavity, and so on.  One entry per shell.
  std::vector<int> depth;

  // Signed shell volume (sum over the shell faces of
  // 1/3 integral of (S-o).(Su x Sv)) carrying the final orientation
  // sign.  One entry per shell.
  std::vector<double> signed_volume;
};

// Orient every closed shell of a multi-shell solid brep.
//
// Parameters:
//   brep - [in/out] non-empty compact manifold brep whose faces are
//          rectangular rational NURBS surfaces
//   tolerance - [in] finite value in [1e-10, 1e-4]; the volume error
//          target is tolerance * (shell bbox diagonal)^3 and the
//          winding number error target is tolerance
//   max_depth - [in] containment depth limit in [1, 20]
//   report - [out] orientation report; replaced only on success, so
//          a failed call leaves the previous report untouched
//   log - [in] optional destination for rejection diagnostics
//
// Returns:
//   true when all shells were oriented and the containment forest
//   converged.  On failure the brep and report are unchanged.  A
//   successful call is idempotent, including after a .3dm round trip.
bool ON_OrientBrepShells(
  ON_Brep& brep,
  double tolerance,
  int max_depth,
  ON_ShellOrientationReport& report,
  ON_TextLog* log = nullptr
  );

#endif
