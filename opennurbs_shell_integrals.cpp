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
// Adaptive surface integration for multi-shell solid orientation.
//
// Every integral below is evaluated directly on the rational
// ON_NurbsSurface underlying a face.  The recursion roots are the
// individual non-empty knot span rectangles, so neither narrow knot
// intervals, non-unit parameter domains nor varying homogeneous
// weights can hide inside a fixed sampling grid.
//
////////////////////////////////////////////////////////////////

#include "opennurbs_shell_integrals.h"

#include <cmath>
#include <vector>

namespace
{
// 4-point Gauss-Legendre nodes/weights on [-1,1].
const double on_gl4_x[4] = {
  -0.86113631159405257522394648889281,
  -0.33998104358485626480266575910324,
   0.33998104358485626480266575910324,
   0.86113631159405257522394648889281
};
const double on_gl4_w[4] = {
   0.34785484513745385737306394922200,
   0.65214515486254614262693605077800,
   0.65214515486254614262693605077800,
   0.34785484513745385737306394922200
};

// 7-point Gauss-Legendre nodes/weights on [-1,1].
const double on_gl7_x[7] = {
  -0.94910791234275852452618968404785,
  -0.74153118559939443986386477318308,
  -0.40584515137739716690660641207696,
   0.0,
   0.40584515137739716690660641207696,
   0.74153118559939443986386477318308,
   0.94910791234275852452618968404785
};
const double on_gl7_w[7] = {
   0.12948496616886969327061143267908,
   0.27970539148927666790146777142378,
   0.38183005050511894495036977548898,
   0.41795918367346938775510204081633,
   0.38183005050511894495036977548898,
   0.27970539148927666790146777142378,
   0.12948496616886969327061143267908
};

const double on_four_pi = 12.566370614359172953850573533118;

bool on_finite3(const ON_3dPoint& p)
{
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

bool on_finite3v(const ON_3dVector& v)
{
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Selects which scalar integrand is being accumulated.
enum class ON_ShellIntegrand : unsigned char
{
  volume,
  winding
};

struct ON_ShellIntegralContext
{
  const ON_BrepFace* face = nullptr;
  ON_ShellIntegrand kind = ON_ShellIntegrand::volume;
  ON_3dPoint reference;          // volume origin or winding query point
  int* budget = nullptr;         // remaining subdomain evaluations
  int sign = 1;                  // +1 keeps m_bRev orientation, -1 flips it
  bool nonfinite = false;        // latches any bad evaluation
};

// One scalar sample of the selected integrand.  The oriented area
// normal comes exclusively from ON_EvaluateShellFace so the same
// m_bRev-aware path is used by every caller.
double on_shell_sample(
  ON_ShellIntegralContext& cx,
  double u,
  double v
  )
{
  ON_3dPoint point;
  ON_3dVector normal;
  if (!ON_EvaluateShellFace(*cx.face, u, v, point, normal))
  {
    cx.nonfinite = true;
    return 0.0;
  }
  if (!on_finite3(point) || !on_finite3v(normal))
  {
    cx.nonfinite = true;
    return 0.0;
  }

  if (cx.kind == ON_ShellIntegrand::volume)
  {
    const ON_3dVector r = point - cx.reference;
    return cx.sign * (r * normal) / 3.0;
  }

  const ON_3dVector r = point - cx.reference;
  const double d2 = r * r;
  if (!(d2 > 0.0) || !std::isfinite(d2))
  {
    cx.nonfinite = true;
    return 0.0;
  }
  const double d3 = d2 * std::sqrt(d2);
  return cx.sign * (r * normal) / (on_four_pi * d3);
}

// Tensor-product Gauss rule over a parameter rectangle.
// node_count must be 4 or 7.
double on_gauss_rectangle(
  ON_ShellIntegralContext& cx,
  double u0, double u1,
  double v0, double v1,
  int node_count
  )
{
  if (nullptr != cx.budget)
  {
    --(*cx.budget);
    if (*cx.budget < 0)
      return 0.0;
  }

  const double* x = (7 == node_count) ? on_gl7_x : on_gl4_x;
  const double* w = (7 == node_count) ? on_gl7_w : on_gl4_w;

  const double hu = 0.5 * (u1 - u0);
  const double hv = 0.5 * (v1 - v0);
  const double cu = 0.5 * (u1 + u0);
  const double cv = 0.5 * (v1 + v0);

  double sum = 0.0;
  for (int iu = 0; iu < node_count; ++iu)
  {
    const double u = cu + hu * x[iu];
    for (int iv = 0; iv < node_count; ++iv)
    {
      const double v = cv + hv * x[iv];
      sum += w[iu] * w[iv] * on_shell_sample(cx, u, v);
      if (cx.nonfinite)
        return 0.0;
    }
  }
  return hu * hv * sum;
}

// Recursive adaptive refinement.  coarse is the parent Gauss-7 value;
// local_tolerance is the absolute error allowance owned by this cell.
bool on_refine_rectangle(
  ON_ShellIntegralContext& cx,
  double u0, double u1,
  double v0, double v1,
  double coarse,
  double local_tolerance,
  int depth,
  double& value,
  double& error
  )
{
  const double um = 0.5 * (u0 + u1);
  const double vm = 0.5 * (v1 + v0);

  double s[4];
  s[0] = on_gauss_rectangle(cx, u0, um, v0, vm, 7);
  s[1] = on_gauss_rectangle(cx, um, u1, v0, vm, 7);
  s[2] = on_gauss_rectangle(cx, u0, um, vm, v1, 7);
  s[3] = on_gauss_rectangle(cx, um, u1, vm, v1, 7);
  if (cx.nonfinite || (nullptr != cx.budget && *cx.budget < 0))
    return false;

  const double fine = s[0] + s[1] + s[2] + s[3];
  // Gauss-7 vs. four independent Gauss-7 sub-rules.  The difference
  // shrinks by a large factor on each refinement level for smooth
  // integrands, so it is a conservative practical error estimate.
  double estimate = std::fabs(fine - coarse);
  if (!std::isfinite(estimate))
    return false;

  if (estimate <= local_tolerance || depth >= 40)
  {
    if (depth >= 40 && estimate > local_tolerance)
      return false;
    value = fine;
    error = estimate;
    return true;
  }

  double total = 0.0;
  double total_error = 0.0;
  // Four children each receive one quarter of the parent allowance,
  // so their accepted errors can never sum to more than the parent's.
  const double child_tolerance = 0.25 * local_tolerance;
  const double us[4][2] = {{u0, um}, {um, u1}, {u0, um}, {um, u1}};
  const double vs[4][2] = {{v0, vm}, {v0, vm}, {vm, v1}, {vm, v1}};
  for (int q = 0; q < 4; ++q)
  {
    double cv, ce;
    if (!on_refine_rectangle(
          cx, us[q][0], us[q][1], vs[q][0], vs[q][1],
          s[q], child_tolerance, depth + 1, cv, ce))
      return false;
    total += cv;
    total_error += ce;
  }
  value = total;
  error = total_error;
  return true;
}

// Integration driver shared by volume and winding queries.  It builds
// the root rectangles from the surface knot span vectors and hands
// each root its share of the requested absolute tolerance.
bool on_integrate_face(
  const ON_BrepFace& face,
  ON_ShellIntegrand kind,
  const ON_3dPoint& reference,
  double absolute_tolerance,
  int& subdomain_budget,
  double& value,
  double& estimated_error,
  int orientation_sign
  )
{
  value = 0.0;
  estimated_error = 0.0;

  const ON_Surface* surface = face.SurfaceOf();
  if (nullptr == surface)
    return false;
  const ON_NurbsSurface* nurbs = ON_NurbsSurface::Cast(surface);
  if (nullptr == nurbs)
    return false;

  const int span_count0 = nurbs->SpanCount(0);
  const int span_count1 = nurbs->SpanCount(1);
  if (span_count0 <= 0 || span_count1 <= 0)
    return false;

  std::vector<double> knots0(span_count0 + 1);
  std::vector<double> knots1(span_count1 + 1);
  if (!nurbs->GetSpanVector(0, knots0.data()) ||
      !nurbs->GetSpanVector(1, knots1.data()))
    return false;

  struct ON_RootRect { double u0, u1, v0, v1, area; };
  std::vector<ON_RootRect> roots;
  double total_area = 0.0;
  for (int i = 0; i < span_count0; ++i)
  {
    if (!(knots0[i + 1] > knots0[i]))
      continue;
    for (int j = 0; j < span_count1; ++j)
    {
      if (!(knots1[j + 1] > knots1[j]))
        continue;
      ON_RootRect r;
      r.u0 = knots0[i];
      r.u1 = knots0[i + 1];
      r.v0 = knots1[j];
      r.v1 = knots1[j + 1];
      r.area = (r.u1 - r.u0) * (r.v1 - r.v0);
      if (!(r.area > 0.0))
        continue;
      total_area += r.area;
      roots.push_back(r);
    }
  }
  if (roots.empty() || !(total_area > 0.0))
    return false;

  ON_ShellIntegralContext cx;
  cx.face = &face;
  cx.kind = kind;
  cx.reference = reference;
  cx.budget = &subdomain_budget;
  cx.sign = orientation_sign;

  double total = 0.0;
  double total_error = 0.0;
  for (const ON_RootRect& r : roots)
  {
    const double root_tolerance =
      absolute_tolerance * (r.area / total_area);

    const double coarse =
      on_gauss_rectangle(cx, r.u0, r.u1, r.v0, r.v1, 7);
    if (cx.nonfinite || subdomain_budget < 0)
      return false;

    double rv, re;
    if (!on_refine_rectangle(
          cx, r.u0, r.u1, r.v0, r.v1,
          coarse, root_tolerance, 0, rv, re))
      return false;
    total += rv;
    total_error += re;
  }

  if (!std::isfinite(total) || !std::isfinite(total_error))
    return false;
  value = total;
  estimated_error = total_error;
  return true;
}
}

bool ON_EvaluateShellFace(
  const ON_BrepFace& face,
  double u,
  double v,
  ON_3dPoint& point,
  ON_3dVector& area_normal
  )
{
  if (!std::isfinite(u) || !std::isfinite(v))
    return false;

  const ON_Surface* surface = face.SurfaceOf();
  if (nullptr == surface)
    return false;

  ON_3dPoint p;
  ON_3dVector su, sv;
  if (!surface->Ev1Der(u, v, p, su, sv))
    return false;
  if (!on_finite3(p) || !on_finite3v(su) || !on_finite3v(sv))
    return false;

  ON_3dVector normal = ON_CrossProduct(su, sv);
  if (!on_finite3v(normal))
    return false;
  if (face.m_bRev)
    normal = -normal;

  point = p;
  area_normal = normal;
  return true;
}

bool ON_AdaptiveShellFaceVolume(
  const ON_BrepFace& face,
  const ON_3dPoint& origin,
  double absolute_tolerance,
  int& subdomain_budget,
  double& value,
  double& estimated_error
  )
{
  if (!(absolute_tolerance > 0.0) || subdomain_budget <= 0)
    return false;
  if (!on_finite3(origin))
    return false;
  return on_integrate_face(
    face, ON_ShellIntegrand::volume, origin,
    absolute_tolerance, subdomain_budget, value, estimated_error, 1);
}

bool ON_AdaptiveShellWindingNumber(
  const ON_Brep& brep,
  const int* face_indices,
  int face_index_count,
  const ON_3dPoint& query,
  double absolute_tolerance,
  int& subdomain_budget,
  double& value,
  double& estimated_error,
  const int* orientation_sign
  )
{
  value = 0.0;
  estimated_error = 0.0;
  if (nullptr == face_indices || face_index_count <= 0)
    return false;
  if (!(absolute_tolerance > 0.0) || subdomain_budget <= 0)
    return false;
  if (!on_finite3(query))
    return false;

  // Per-face slice of the tolerance; the summed error stays bounded
  // by the caller's absolute tolerance.
  const double face_tolerance = absolute_tolerance / face_index_count;

  double total = 0.0;
  double total_error = 0.0;
  for (int k = 0; k < face_index_count; ++k)
  {
    const int fi = face_indices[k];
    if (fi < 0 || fi >= brep.m_F.Count())
      return false;
    const ON_BrepFace& face = brep.m_F[fi];

    int sign = 1;
    if (nullptr != orientation_sign)
    {
      sign = orientation_sign[k];
      if (1 != sign && -1 != sign)
        return false;
    }

    // No face is skipped from the winding integral: a point outside
    // one face's bounding box can still receive a large solid angle
    // from it, so the convergent integral always decides.  Bounding
    // boxes are used for outer-shell exclusion only by the caller.
    double fv, fe;
    if (!on_integrate_face(
          face, ON_ShellIntegrand::winding, query,
          face_tolerance, subdomain_budget, fv, fe, sign))
      return false;
    total += fv;
    total_error += fe;
  }

  if (!std::isfinite(total) || !std::isfinite(total_error))
    return false;
  value = total;
  estimated_error = total_error;
  return true;
}
