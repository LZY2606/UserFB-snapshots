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
// Adaptive integration over rectangular rational NURBS faces.
//
// The entry points in this header are shared by the shell orientation
// pipeline (opennurbs_shell_orient.cpp) and its callers so that every
// volume and generalized winding-number integral is evaluated directly
// on the true rational surface, starting from the surface's own knot
// rectangles rather than from a fixed sampled triangulation.
//
////////////////////////////////////////////////////////////////

#if !defined(OPENNURBS_SHELL_INTEGRALS_INC_)
#define OPENNURBS_SHELL_INTEGRALS_INC_

#include "opennurbs.h"

// Evaluate a brep face at its original surface parameters.
//
// Parameters:
//   face - [in] face whose underlying surface is an ON_NurbsSurface
//   u, v - [in] parameters in face.Domain(0) / face.Domain(1)
//   point - [out] S(u,v), the 3d location on the face
//   area_normal - [out] the unnormalized oriented area element
//                  Su x Sv, flipped when face.m_bRev is true
//
// Returns:
//   true on success.  When false is returned point and area_normal
//   are left untouched.  The normal vector is never unitized.
bool ON_EvaluateShellFace(
  const ON_BrepFace& face,
  double u,
  double v,
  ON_3dPoint& point,
  ON_3dVector& area_normal
  );

// Adaptive signed volume of a single closed-shell face:
//
//   V = (1/3) integral (S - origin) . (Su x Sv) du dv
//
// integrated with the face's current m_bRev orientation.  The recursion
// starts from every non-empty knot span rectangle of the underlying
// NURBS surface so narrow knot intervals are never merged into one
// fixed sampling grid.
//
// Parameters:
//   face - [in] oriented face to integrate
//   origin - [in] translation reference o used to limit cancellation
//   absolute_tolerance - [in] requested absolute error bound (> 0)
//   subdomain_budget - [in/out] maximum number of evaluated subdomains;
//                      on exit it holds the number still available
//   value - [out] integral value
//   estimated_error - [out] conservative error estimate
//
// Returns:
//   true when the estimate meets the tolerance within the budget and
//   every evaluation was finite.  false means the budget ran out, a
//   non-finite value appeared, or 0 could not be distinguished reliably.
bool ON_AdaptiveShellFaceVolume(
  const ON_BrepFace& face,
  const ON_3dPoint& origin,
  double absolute_tolerance,
  int& subdomain_budget,
  double& value,
  double& estimated_error
  );

// Adaptive generalized winding number of an oriented closed shell
// around a query point q:
//
//   w(q) = 1/(4 pi) integral (S-q) . (Su x Sv) / |S-q|^3 du dv
//
// The faces must already share a consistent outward orientation.
// Bounding boxes are used only to reject faces whose entire surface
// stays far from q; the decision itself always comes from the
// convergent surface integral.
//
// orientation_sign, when not null, has one entry per face index and
// carries +1 to keep the face's current m_bRev orientation or -1 to
// integrate its opposite.  This lets the orientation pipeline query
// an outward-oriented shell before the brep itself is modified.
bool ON_AdaptiveShellWindingNumber(
  const ON_Brep& brep,
  const int* face_indices,
  int face_index_count,
  const ON_3dPoint& query,
  double absolute_tolerance,
  int& subdomain_budget,
  double& value,
  double& estimated_error,
  const int* orientation_sign = nullptr
  );

#endif
