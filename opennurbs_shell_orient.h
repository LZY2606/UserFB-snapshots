#ifndef OPENNURBS_SHELL_ORIENT_INC_
#define OPENNURBS_SHELL_ORIENT_INC_

#include "opennurbs.h"
#include <vector>

/*
Description:
  Per-shell containment/orientation report produced by ON_OrientBrepShells.

  face_shell[i]  - shell index of brep face i (faces are numbered by their
                   original ON_Brep::m_F[] index).
  parent[k]      - direct enclosing shell of shell k, -1 for an outer root.
  depth[k]       - containment depth, 0 for an outer root.
  signed_volume[k] - volume of shell k with the sign of its final material
                   orientation (outer shells point outward and are positive,
                   cavity walls point inward and are negative).

  The vectors own their data; ON_OrientBrepShells never keeps a reference to
  a report it returns.
*/
struct ON_ShellOrientationReport
{
  std::vector<int>    face_shell;
  std::vector<int>    parent;
  std::vector<int>    depth;
  std::vector<double> signed_volume;
};

/*
Description:
  Restores a consistent material orientation on a closed multi-shell BRep.

  The BRep is a collection of closed, mutually non-intersecting shells made
  of full rectangular rational NURBS faces whose individual ON_BrepFace::m_bRev
  flags may disagree.  The function:
    1. rebuilds a coherent per-shell face orientation from the actual
       trim/edge pairings,
    2. orients every shell geometrically outward using an adaptive volume
       integral over the rational surfaces,
    3. builds the shell containment forest with generalized winding number
       integrals evaluated directly on the rational surfaces (bounding boxes
       are only used to rule containment out), and
    4. flips shells on odd containment depth so cavity walls point into
       their material region.
  Analysis/render/preview meshes and the solid orientation cache are kept in
  sync through ON_Brep::FlipFace.

Parameters:
  brep       - [in/out] compact closed multi-shell BRep.
  tolerance  - finite value in [1e-10, 1e-4].
  max_depth  - value in [1, 20].
  report     - [out] replaced only on success.
  text_log   - [in] optional rejection log.

Returns:
  true on success; false without modifying the BRep or the previous report
  when the inputs are rejected or an integral cannot be converged.
  Repeating a successful call is idempotent, including after a .3dm round
  trip.
*/
ON_DECL
bool ON_OrientBrepShells(
  ON_Brep& brep,
  double tolerance,
  int max_depth,
  ON_ShellOrientationReport& report,
  ON_TextLog* text_log = nullptr
  );

#endif
