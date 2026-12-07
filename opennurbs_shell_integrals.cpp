#include "opennurbs_shell_integrals.h"
#include "opennurbs_shell_integrals_internal.h"

#include <cmath>
#include <vector>

/*
  Adaptive surface integrals over rational NURBS faces.

  The face is split at every distinct knot value in both parameter
  directions so that each initial element is a smooth NURBS patch; no fixed
  sampling is ever imposed across a narrow knot interval.  Every element is
  evaluated with two nested Gauss-Legendre tensor rules (order 5 inside order
  7, sharing the central abscissa).  The difference between the two orders is
  a genuine truncation-error estimate: an element is refined by quartering
  (both parameter intervals halved) until its error meets the share of the
  caller's absolute tolerance assigned to that initial knot rectangle.
  Refinement decisions therefore depend only on the achieved accuracy, never
  on parameter scale, knot spacing or weight magnitude.  Exhausting the
  subdomain budget, non-finite values or an error that cannot be driven down
  are reported as failure rather than accepted as a converged result.
*/

namespace {

constexpr double kPi = 3.14159265358979323846;

// Gauss-Legendre abscissae and weights, orders 5 and 7, on [-1,1].
constexpr int kOrder5 = 5;
constexpr int kOrder7 = 7;

const double kX5[kOrder5] = {
  -0.9061798459386640, -0.5384693101056831, 0.0,
   0.5384693101056831,  0.9061798459386640
};
const double kW5[kOrder5] = {
  0.2369268850561891, 0.4786286704993665, 0.5688888888888889,
  0.4786286704993665, 0.2369268850561891
};

const double kX7[kOrder7] = {
  -0.9491079123427585, -0.7415311855993945, -0.4058451513773972, 0.0,
   0.4058451513773972,  0.7415311855993945,  0.9491079123427585
};
const double kW7[kOrder7] = {
  0.1294849661688697, 0.2797053914892767, 0.3818300505051189,
  0.4179591836734694,
  0.3818300505051189, 0.2797053914892767, 0.1294849661688697
};

bool finite_point(const ON_3dPoint& p)
{
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

bool finite_vector(const ON_3dVector& v)
{
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

struct SurfaceElements
{
  std::vector<double> u_edge;
  std::vector<double> v_edge;
};

bool build_elements(const ON_NurbsSurface& srf, SurfaceElements& out)
{
  for (int dir = 0; dir < 2; ++dir)
  {
    const int span_count = srf.SpanCount(dir);
    if (span_count <= 0)
      return false;
    std::vector<double> edge(static_cast<size_t>(span_count) + 1);
    if (!srf.GetSpanVector(dir, edge.data()))
      return false;
    for (int i = 0; i <= span_count; ++i)
    {
      if (!std::isfinite(edge[i]))
        return false;
      if (i > 0 && !(edge[i] > edge[i - 1]))
        return false;
    }
    if (dir == 0)
      out.u_edge = std::move(edge);
    else
      out.v_edge = std::move(edge);
  }
  return true;
}

class Kernel
{
public:
  virtual ~Kernel() = default;
  virtual bool value(
    const ON_3dPoint& p,
    const ON_3dVector& area,
    double& result
    ) const = 0;
};

// 1/3 (S - o) . (Su x Sv)
class VolumeKernel : public Kernel
{
public:
  explicit VolumeKernel(const ON_3dPoint& origin) : m_origin(origin) {}
  bool value(const ON_3dPoint& p, const ON_3dVector& area, double& r) const override
  {
    r = ((p - m_origin) * area) / 3.0;
    return std::isfinite(r);
  }
private:
  ON_3dPoint m_origin;
};

// 1/(4 pi) (S-q) . (Su x Sv) / |S-q|^3
class WindingKernel : public Kernel
{
public:
  explicit WindingKernel(const ON_3dPoint& q) : m_q(q) {}
  bool value(const ON_3dPoint& p, const ON_3dVector& area, double& r) const override
  {
    const ON_3dVector d = p - m_q;
    const double dist2 = d.LengthSquared();
    if (!(dist2 > 0.0))
      return false;
    r = (d * area) / (4.0 * kPi * dist2 * std::sqrt(dist2));
    return std::isfinite(r);
  }
private:
  ON_3dPoint m_q;
};

struct Element
{
  double u0, u1, v0, v1;
};

// One tensor Gauss rule over a parameter rectangle.
template <int Order>
bool integrate_rule(
  const ON_BrepFace& face,
  const Kernel& kernel,
  double u0, double u1, double v0, double v1,
  const double* xs,
  const double* ws,
  double& integral
  )
{
  const double hu = 0.5 * (u1 - u0);
  const double hv = 0.5 * (v1 - v0);
  const double mu = 0.5 * (u0 + u1);
  const double mv = 0.5 * (v0 + v1);
  const double jac = hu * hv;
  double total = 0.0;
  for (int iu = 0; iu < Order; ++iu)
  {
    const double u = mu + hu * xs[iu];
    const double wu = ws[iu];
    for (int iv = 0; iv < Order; ++iv)
    {
      const double v = mv + hv * xs[iv];
      ON_3dPoint p;
      ON_3dVector area;
      if (!ON_EvaluateShellFace(face, u, v, p, area))
        return false;
      if (!finite_point(p) || !finite_vector(area))
        return false;
      double f;
      if (!kernel.value(p, area, f) || !std::isfinite(f))
        return false;
      total += f * wu * ws[iv] * jac;
    }
  }
  if (!std::isfinite(total))
    return false;
  integral = total;
  return true;
}

// Nested GL5/GL7 evaluation of one rectangle with a truncation estimate.
bool nested_evaluate(
  const ON_BrepFace& face,
  const Kernel& kernel,
  const Element& e,
  double& fine,
  double& error
  )
{
  double coarse = 0.0;
  if (!integrate_rule<kOrder5>(face, kernel, e.u0, e.u1, e.v0, e.v1,
                               kX5, kW5, coarse))
    return false;
  if (!integrate_rule<kOrder7>(face, kernel, e.u0, e.u1, e.v0, e.v1,
                               kX7, kW7, fine))
    return false;
  error = std::fabs(fine - coarse);
  return std::isfinite(error);
}

} // namespace

bool ON_EvaluateShellFace(
  const ON_BrepFace& face,
  double u,
  double v,
  ON_3dPoint& point,
  ON_3dVector& area_vector
  )
{
  if (!std::isfinite(u) || !std::isfinite(v))
    return false;
  ON_3dPoint p;
  ON_3dVector su, sv;
  if (!face.Ev1Der(u, v, p, su, sv))
    return false;
  if (!finite_point(p) || !finite_vector(su) || !finite_vector(sv))
    return false;
  ON_3dVector area = ON_CrossProduct(su, sv);
  if (!finite_vector(area))
    return false;
  if (face.m_bRev)
    area = -area;
  point = p;
  area_vector = area;
  return true;
}

namespace opennurbs_shell_integrals {

unsigned long long face_element_count(const ON_BrepFace& face)
{
  SurfaceElements elements;
  const ON_NurbsSurface* srf = ON_NurbsSurface::Cast(face.SurfaceOf());
  if (nullptr == srf || !build_elements(*srf, elements))
    return 0;
  return static_cast<unsigned long long>(
    (elements.u_edge.size() - 1) * (elements.v_edge.size() - 1));
}

// Adaptive quad-tree integration of the whole face.  Every initial knot
// rectangle owns an equal share of the absolute tolerance; the decision is
// purely error-driven.
bool adaptive_integral(
  const ON_BrepFace& face,
  const Kernel& kernel,
  double abs_tolerance,
  unsigned long long budget,
  double& result
  )
{
  result = 0.0;
  SurfaceElements elements;
  {
    const ON_NurbsSurface* srf = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (nullptr == srf || !build_elements(*srf, elements))
      return false;
  }
  const size_t rectangle_count =
    (elements.u_edge.size() - 1) * (elements.v_edge.size() - 1);
  if (rectangle_count == 0)
    return false;
  const double per_rectangle_tolerance =
    abs_tolerance / static_cast<double>(rectangle_count);

  // Pending knot rectangles, refined only when their nested-rule error
  // exceeds the tolerance share assigned to the initial rectangle.
  std::vector<Element> stack;
  stack.reserve(128);
  for (size_t iu = elements.u_edge.size() - 1; iu-- > 0; )
  {
    for (size_t iv = elements.v_edge.size() - 1; iv-- > 0; )
    {
      stack.push_back(Element{
        elements.u_edge[iu], elements.u_edge[iu + 1],
        elements.v_edge[iv], elements.v_edge[iv + 1]
      });
    }
  }

  while (!stack.empty())
  {
    const Element e = stack.back();
    stack.pop_back();

    double fine = 0.0;
    double error = 0.0;
    if (!nested_evaluate(face, kernel, e, fine, error))
      return false;

    if (error <= per_rectangle_tolerance)
    {
      result += fine;
      continue;
    }

    // Refuse to refine a rectangle whose parameter size has collapsed; that
    // signals a genuinely non-convergent integrand.
    const double du = e.u1 - e.u0;
    const double dv = e.v1 - e.v0;
    if (!(du > 0.0) || !(dv > 0.0))
      return false;

    if (budget == 0)
      return false;
    --budget;

    const double um = 0.5 * (e.u0 + e.u1);
    const double vm = 0.5 * (e.v0 + e.v1);
    stack.push_back(Element{ e.u0, um, e.v0, vm });
    stack.push_back(Element{ um, e.u1, e.v0, vm });
    stack.push_back(Element{ e.u0, um, vm, e.v1 });
    stack.push_back(Element{ um, e.u1, vm, e.v1 });
  }
  return std::isfinite(result);
}

bool adaptive_signed_volume(
  const ON_BrepFace& face,
  const ON_3dPoint& origin,
  double abs_tolerance,
  unsigned long long budget,
  double& volume
  )
{
  if (!(abs_tolerance > 0.0) || !std::isfinite(abs_tolerance))
    return false;
  const VolumeKernel kernel(origin);
  return adaptive_integral(face, kernel, abs_tolerance, budget, volume);
}

bool adaptive_winding_number(
  const ON_BrepFace& face,
  const ON_3dPoint& query,
  double abs_tolerance,
  unsigned long long budget,
  double& winding
  )
{
  if (!(abs_tolerance > 0.0) || !std::isfinite(abs_tolerance))
    return false;
  const WindingKernel kernel(query);
  return adaptive_integral(face, kernel, abs_tolerance, budget, winding);
}

} // namespace opennurbs_shell_integrals
