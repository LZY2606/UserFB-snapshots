#ifndef OPENNURBS_SHELL_INTEGRALS_INTERNAL_INC_
#define OPENNURBS_SHELL_INTEGRALS_INTERNAL_INC_

#include "opennurbs_shell_integrals.h"

/*
  Internal adaptive integration entry points shared by the shell orientation
  module.  All integrals are evaluated directly on rational NURBS faces,
  starting from the face's real knot intervals.
*/
namespace opennurbs_shell_integrals {

// Hard cap on adaptive subdomain decisions for a single face integral.
// Exhausting it is reported as failure rather than silently accepting an
// unconverged result.
constexpr unsigned long long kShellIntegralSubdomainBudget = 2000000;

// Signed volume 1/3 integral over one face, origin shifted to "origin".
bool adaptive_signed_volume(
  const ON_BrepFace& face,
  const ON_3dPoint& origin,
  double abs_tolerance,
  unsigned long long budget,
  double& volume
  );

// Generalized winding number of one face at query point q.
bool adaptive_winding_number(
  const ON_BrepFace& face,
  const ON_3dPoint& query,
  double abs_tolerance,
  unsigned long long budget,
  double& winding
  );

// Number of smooth knot rectangles the face integration starts from.
unsigned long long face_element_count(const ON_BrepFace& face);

} // namespace opennurbs_shell_integrals

#endif
