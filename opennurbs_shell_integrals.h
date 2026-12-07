#ifndef OPENNURBS_SHELL_INTEGRALS_INC_
#define OPENNURBS_SHELL_INTEGRALS_INC_

#include "opennurbs.h"

/*
Description:
  Shared evaluation entry for a BRep face and the shell integration paths.

Parameters:
  face - [in] BRep face backed by a NURBS surface.
  u, v - [in] parameters in the face's original surface domain.
  point - [out] S(u,v).
  area_vector - [out] oriented surface element (dS/du x dS/dv) multiplied by
                the face's ON_BrepFace::m_bRev sign; it is not unitized.

Returns:
  true on success; on failure point and area_vector are left untouched.
*/
ON_DECL
bool ON_EvaluateShellFace(
  const ON_BrepFace& face,
  double u,
  double v,
  ON_3dPoint& point,
  ON_3dVector& area_vector
  );

#endif
