/**
 * Private declarations shared by src/develop.cpp and src/develop_mesh.cpp.
 * Not part of the installed API.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#ifndef TINYNURBS_DEVELOP_INTERNAL_H
#define TINYNURBS_DEVELOP_INTERNAL_H

#include <tinynurbs/core/develop.h>
#include <tinynurbs/tinynurbs.h>
#include <cstddef>
#include <vector>

namespace tinynurbs
{
namespace develop_detail
{

using dvec2 = glm::dvec2;
using dvec3 = glm::dvec3;
using dvec4 = glm::dvec4;

/** Raw rational frame of the strip; oriented quantities live in Rate. */
struct Frame
{
    dvec3 p;
    dvec3 su;
    dvec3 sv;
    dvec3 suv;
    double E = 0, F = 0, G = 0, L = 0;
};

/** Intrinsic development rates of the directrix v = v_min. */
struct Rate
{
    double a = 0;     // S_u . e1   (speed along the ruling)
    double b = 0;     // S_u . e2   (speed across the ruling)
    double omega = 0; // phi' = S_uv . e2 / L
    double L = 0;     // ruling length |S_v|, constant in V
    double Ldot = 0;  // dL/du = S_uv . e1
};

/** Node of the adaptively integrated developed directrix. */
struct DirectrixNode
{
    double u = 0;
    double phi = 0; // ruling angle in the plane
    dvec2 q{0.0};   // developed position of (u, v_min)
    Rate rate;      // rates at this node, used for Hermite endpoint slopes
};

/** Directrix evaluation: position, angle, ruling length and Hermite slopes. */
struct DirectrixEval
{
    dvec2 q{0.0};
    double phi = 0;
    double L = 0;
    double a = 0;     // q' . e1
    double b = 0;     // q' . e2
    double omega = 0; // phi'
    double Ldot = 0;  // L'
};

/** One leaf between two consecutive distinct U knot values. */
struct Leaf
{
    double u0 = 0, u1 = 0;
    std::vector<DirectrixNode> nodes; // strictly increasing u, endpoints included
};

/** Counts real evaluation/subdivision work against a hard budget. */
class WorkBudget
{
  public:
    explicit WorkBudget(int limit) : limit_(limit) {}
    void tick()
    {
        ++used_;
        if (limit_ > 0 && used_ > static_cast<std::size_t>(limit_))
        {
            throw std::runtime_error("DevelopedStrip: work limit exceeded");
        }
    }
    std::size_t used() const { return used_; }
    int limit() const { return limit_; }

  private:
    int limit_;
    std::size_t used_ = 0;
};

/** Evaluates frames through the library's rational surface routines. */
class FrameSampler
{
  public:
    explicit FrameSampler(const RationalSurface3d &srf);
    const RationalSurface3d &surface() const { return srf_; }
    Frame frame(WorkBudget &budget, double u, double v) const;
    dvec3 point(WorkBudget &budget, double u, double v) const;

  private:
    RationalSurface3d srf_;
};

/** Oriented rates at (u, v_min) using the frame's own local tangent plane. */
Rate rateForFrame(const Frame &f);

/** Reduce an arbitrary U to the domain; returns domain U and integer period. */
void reduceU(double u_min, double period, double u, double &domain_u, int &period_shift);

dvec2 e1Flat(double phi);
dvec2 e2Flat(double phi);

} // namespace develop_detail

/** Full definition of the workspace, owned through a pointer in develop.h. */
struct DevelopedStrip::Impl
{
    DevelopOptions options;
    bool closed_u = false;
    double u_min = 0, u_max = 0, v_min = 0, v_max = 0, period = 0;
    develop_detail::FrameSampler sampler{RationalSurface3d{}};
    std::vector<double> knot_values;                     // distinct U knot values
    std::vector<develop_detail::Leaf> leaves;
    develop_detail::dvec2 seam_translation{0.0}; // q(u_max) - q(u_min), one period
    std::size_t work_used = 0;

    Impl(const RationalSurface3d &srf, bool closed, const DevelopOptions &opt);

    const develop_detail::Leaf &leafAt(double u) const;

    /** Cubic-Hermite directrix state with endpoint-slope-consistent rates. */
    develop_detail::DirectrixEval directrixEval(double u) const;
    /** Flat point and its U/V derivatives for domain U/V plus period shift. */
    void flatFrame(double domain_u, double v, int period_shift, develop_detail::dvec2 &point,
                   develop_detail::dvec2 &du, develop_detail::dvec2 &dv) const;
    develop_detail::dvec2 flatOf(double domain_u, double v, int period_shift) const;
};

} // namespace tinynurbs

#endif // TINYNURBS_DEVELOP_INTERNAL_H
