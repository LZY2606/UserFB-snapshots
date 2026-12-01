/**
 * Public DevelopedStrip operations: point evaluation, trace mapping and
 * triangle-grid mapping.
 *
 * Trace segments are split exactly at every U knot line and, for closed
 * strips, at every periodic cut; the two sides of a cut keep independent
 * endpoints whose three-dimensional positions coincide but whose planar
 * positions sit on their own cut. Each piece is then subdivided adaptively
 * against the true developed mapping at its midpoint and quarter points.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#include "develop_internal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace tinynurbs
{

using dvec2 = glm::dvec2;
using dvec3 = glm::dvec3;

namespace
{

using namespace develop_detail;

constexpr double kParamEps = 1e-12;

bool nearEqual(double a, double b)
{
    return std::abs(a - b) <= kParamEps * std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

/** One parameter interval of a trace segment after cut/knot splitting. */
struct SubInterval
{
    double t0 = 0, t1 = 1;
    int shift = 0;
    bool seam_run = false; // whole interval sits on a periodic cut
};

/**
 * Map a parameter value inside a sub-interval, forcing the interval's period
 * shift so cut endpoints inherit the correct side identity. Planar positions
 * are always expressed in the single canonical development band: U is reduced
 * modulo the period and mapped through the one established development. The two
 * sides of a periodic cut therefore land on the two distinct cut lines rather
 * than being welded, and shifting every input U by an integer period yields
 * identical planar output.
 */
TracePoint mapVertex(const DevelopedStrip::Impl &impl, WorkBudget &budget, int id,
                     std::size_t segment, double t, double raw_u, double v, int shift,
                     bool seam_run)
{
    double domain_u = raw_u - static_cast<double>(shift) * impl.period;
    domain_u = std::min(impl.u_max, std::max(impl.u_min, domain_u));
    if (seam_run)
    {
        // Whole-seam pieces are assigned to the minimum-U side of that period.
        domain_u = impl.u_min;
    }
    TracePoint out;
    out.id = id;
    out.segment_index = segment;
    out.t = t;
    out.u = raw_u;
    out.v = v;
    out.domain_u = domain_u;
    out.domain_v = v;
    dvec2 p, du, dv;
    impl.flatFrame(domain_u, v, 0, p, du, dv);
    out.flat = p;
    out.point3d = impl.sampler.point(budget, domain_u, v);
    return out;
}

/**
 * Adaptive subdivision of one cut-free interval. Returns mapped vertices in
 * strict parameter order; the two ends are always included.
 */
std::vector<TracePoint> subdivideInterval(const DevelopedStrip::Impl &impl, WorkBudget &budget,
                                          int id, std::size_t segment, const dvec2 &uv0,
                                          const dvec2 &uv1, const SubInterval &si)
{
    auto uvAt = [&](double t) {
        return dvec2(uv0.x + t * (uv1.x - uv0.x), uv0.y + t * (uv1.y - uv0.y));
    };
    auto vertex = [&](double t) {
        dvec2 uv = uvAt(t);
        return mapVertex(impl, budget, id, segment, t, uv.x, uv.y, si.shift, si.seam_run);
    };

    struct Job
    {
        double t0, t1;
    };
    // Recursive refinement: split while the chord error at the quarter and
    // midpoint samples exceeds the tolerance, then emit ordered leaves.
    std::vector<Job> leaves;
    std::vector<Job> stack{{si.t0, si.t1}};
    while (!stack.empty())
    {
        Job job = stack.back();
        stack.pop_back();
        TracePoint a = vertex(job.t0);
        TracePoint b = vertex(job.t1);
        double tq1 = 0.25 * job.t0 + 0.75 * job.t1;
        double tm = 0.5 * (job.t0 + job.t1);
        double tq2 = 0.75 * job.t0 + 0.25 * job.t1;
        auto chordError = [&](double t) {
            TracePoint s = vertex(t);
            double f = (t - job.t0) / (job.t1 - job.t0);
            dvec2 chord = a.flat + f * (b.flat - a.flat);
            double scale = std::max(1.0, glm::length(b.flat - a.flat));
            return glm::length(s.flat - chord) / scale;
        };
        double err = std::max({chordError(tq1), chordError(tm), chordError(tq2)});
        if (err > impl.options.chord_tolerance)
        {
            stack.push_back({tm, job.t1});
            stack.push_back({job.t0, tm});
            continue;
        }
        leaves.push_back(job);
    }
    std::sort(leaves.begin(), leaves.end(),
              [](const Job &x, const Job &y) { return x.t0 < y.t0; });

    std::vector<TracePoint> out;
    for (const Job &leaf : leaves)
    {
        if (out.empty()) out.push_back(vertex(leaf.t0));
        out.push_back(vertex(leaf.t1));
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// DevelopedStrip public facade
// ---------------------------------------------------------------------------

DevelopedStrip::DevelopedStrip(const RationalSurface3d &srf, bool closed_u,
                               const DevelopOptions &options)
    : impl_(new Impl(srf, closed_u, options))
{
}

DevelopedStrip::~DevelopedStrip() { delete impl_; }

DevelopedStrip::DevelopedStrip(DevelopedStrip &&other) noexcept : impl_(other.impl_)
{
    other.impl_ = nullptr;
}

DevelopedStrip &DevelopedStrip::operator=(DevelopedStrip &&other) noexcept
{
    if (this != &other)
    {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

double DevelopedStrip::uMin() const { return impl_->u_min; }
double DevelopedStrip::uMax() const { return impl_->u_max; }
double DevelopedStrip::vMin() const { return impl_->v_min; }
double DevelopedStrip::vMax() const { return impl_->v_max; }
bool DevelopedStrip::closedU() const { return impl_->closed_u; }
const DevelopOptions &DevelopedStrip::options() const { return impl_->options; }
std::size_t DevelopedStrip::workUsed() const { return impl_->work_used; }

FlatPoint DevelopedStrip::evaluate(double u, double v) const
{
    const Impl &im = *impl_;
    if (!(v >= im.v_min && v <= im.v_max))
    {
        throw std::invalid_argument("DevelopedStrip::evaluate: V outside the valid domain");
    }
    int shift = 0;
    double domain_u = u;
    if (im.closed_u)
    {
        // Inside the original knot domain the two seam values keep their own
        // identities; only values in other periods are reduced.
        if (u < im.u_min || u > im.u_max)
        {
            reduceU(im.u_min, im.period, u, domain_u, shift);
        }
    }
    else if (!(u >= im.u_min && u <= im.u_max))
    {
        throw std::invalid_argument("DevelopedStrip::evaluate: U outside the valid domain");
    }
    FlatPoint fp;
    im.flatFrame(domain_u, v, shift, fp.point, fp.derivative_u, fp.derivative_v);
    return fp;
}

glm::dvec3 DevelopedStrip::evaluate3d(double u, double v) const
{
    const Impl &im = *impl_;
    if (!(v >= im.v_min && v <= im.v_max))
    {
        throw std::invalid_argument("DevelopedStrip::evaluate3d: V outside the valid domain");
    }
    int shift = 0;
    double domain_u = u;
    if (im.closed_u && (u < im.u_min || u > im.u_max))
    {
        reduceU(im.u_min, im.period, u, domain_u, shift);
    }
    else if (!im.closed_u && !(u >= im.u_min && u <= im.u_max))
    {
        throw std::invalid_argument("DevelopedStrip::evaluate3d: U outside the valid domain");
    }
    WorkBudget budget(im.options.work_limit);
    return im.sampler.point(budget, domain_u, v);
}

std::vector<TracePoint> DevelopedStrip::mapTraces(const std::vector<TracePolyline> &traces) const
{
    const Impl &im = *impl_;
    WorkBudget budget(im.options.work_limit);
    std::vector<TracePoint> result;

    for (const TracePolyline &trace : traces)
    {
        if (trace.uv.size() < 2)
        {
            throw std::invalid_argument("DevelopedStrip::mapTraces: polyline needs >= 2 vertices");
        }
        for (const dvec2 &uv : trace.uv)
        {
            if (!std::isfinite(uv.x) || !std::isfinite(uv.y) || uv.y < im.v_min ||
                uv.y > im.v_max)
            {
                throw std::invalid_argument(
                    "DevelopedStrip::mapTraces: V outside the valid domain");
            }
            if (!im.closed_u && (uv.x < im.u_min || uv.x > im.u_max))
            {
                throw std::invalid_argument(
                    "DevelopedStrip::mapTraces: U outside the domain of an open strip");
            }
        }

        for (std::size_t seg = 0; seg + 1 < trace.uv.size(); ++seg)
        {
            const dvec2 uv0 = trace.uv[seg];
            const dvec2 uv1 = trace.uv[seg + 1];
            const double du = uv1.x - uv0.x;

            // Break parameters at knot lines and (closed) period cuts. Breaks
            // strictly inside the segment: a vertex on a seam makes no break.
            std::set<double> breaks;
            breaks.insert(0.0);
            breaks.insert(1.0);
            auto addBreakAtU = [&](double u_line) {
                if (std::abs(du) < std::numeric_limits<double>::min()) return;
                double t = (u_line - uv0.x) / du;
                if (t > 0.0 && t < 1.0) breaks.insert(t);
            };
            if (im.closed_u)
            {
                int n0 = static_cast<int>(std::floor((std::min(uv0.x, uv1.x) - im.u_min) /
                                                      im.period)) -
                         1;
                int n1 = static_cast<int>(std::floor((std::max(uv0.x, uv1.x) - im.u_min) /
                                                      im.period)) +
                         1;
                for (int n = n0; n <= n1; ++n)
                {
                    addBreakAtU(im.u_min + n * im.period);
                    for (double k : im.knot_values) addBreakAtU(k + n * im.period);
                }
            }
            else
            {
                for (double k : im.knot_values) addBreakAtU(k);
            }

            std::vector<double> tb(breaks.begin(), breaks.end());
            std::vector<SubInterval> intervals;
            for (std::size_t i = 0; i + 1 < tb.size(); ++i)
            {
                if (nearEqual(tb[i], tb[i + 1])) continue;
                SubInterval si;
                si.t0 = tb[i];
                si.t1 = tb[i + 1];
                double umid = uv0.x + 0.5 * (si.t0 + si.t1) * du;
                double dummy;
                reduceU(im.u_min, im.period, umid, dummy, si.shift);
                intervals.push_back(si);
            }

            // A segment running exactly along a seam goes to the minimum-U side.
            if (intervals.empty() && nearEqual(uv0.x, uv1.x))
            {
                double dummy;
                int shift;
                reduceU(im.u_min, im.period, uv0.x, dummy, shift);
                intervals.push_back(SubInterval{0.0, 1.0, shift, true});
            }

            // Intervals whose midpoint lands on a seam inherit the side of a
            // neighbouring non-seam interval; an all-seam line uses min U.
            for (std::size_t i = 0; i < intervals.size(); ++i)
            {
                double umid = uv0.x + 0.5 * (intervals[i].t0 + intervals[i].t1) * du;
                double d0 = umid - (im.u_min + intervals[i].shift * im.period);
                if (nearEqual(d0, 0.0) || nearEqual(d0, im.period))
                {
                    int neighbour = intervals[i].shift;
                    if (i > 0) neighbour = intervals[i - 1].shift;
                    else if (i + 1 < intervals.size()) neighbour = intervals[i + 1].shift;
                    intervals[i].shift = neighbour;
                    intervals[i].seam_run = true;
                }
            }

            for (const SubInterval &si : intervals)
            {
                std::vector<TracePoint> piece =
                    subdivideInterval(im, budget, trace.id, seg, uv0, uv1, si);
                // Junction points across a cut are intentionally distinct, so
                // pieces are concatenated without merging.
                result.insert(result.end(), piece.begin(), piece.end());
            }
        }
    }
    return result;
}

FlatGrid DevelopedStrip::mapGrid(const std::vector<double> &us,
                                 const std::vector<double> &vs) const
{
    const Impl &im = *impl_;
    WorkBudget budget(im.options.work_limit);
    if (us.size() < 2 || vs.size() < 2)
    {
        throw std::invalid_argument("DevelopedStrip::mapGrid: grid needs at least 2x2 values");
    }
    auto strictlyIncreasing = [](const std::vector<double> &x) {
        for (std::size_t i = 1; i < x.size(); ++i)
            if (!(x[i] > x[i - 1])) return false;
        return true;
    };
    if (!strictlyIncreasing(us) || !strictlyIncreasing(vs))
    {
        throw std::invalid_argument("DevelopedStrip::mapGrid: grid values must be increasing");
    }
    if (!nearEqual(us.front(), im.u_min) || !nearEqual(us.back(), im.u_max) ||
        !nearEqual(vs.front(), im.v_min) || !nearEqual(vs.back(), im.v_max))
    {
        throw std::invalid_argument(
            "DevelopedStrip::mapGrid: grid must contain both domain boundaries");
    }
    auto contains = [](const std::vector<double> &x, double value) {
        return std::any_of(x.begin(), x.end(),
                           [&](double q) { return std::abs(q - value) <= kParamEps; });
    };
    for (double k : im.knot_values)
    {
        if (!contains(us, k))
        {
            throw std::invalid_argument(
                "DevelopedStrip::mapGrid: grid must contain every U knot line");
        }
    }
    for (double u : us)
        if (u < im.u_min || u > im.u_max)
            throw std::invalid_argument("DevelopedStrip::mapGrid: U outside the domain");
    for (double v : vs)
        if (v < im.v_min || v > im.v_max)
            throw std::invalid_argument("DevelopedStrip::mapGrid: V outside the domain");

    FlatGrid grid;
    grid.num_u = us.size();
    grid.num_v = vs.size();
    grid.vertices.resize(us.size() * vs.size());
    for (std::size_t i = 0; i < us.size(); ++i)
    {
        for (std::size_t j = 0; j < vs.size(); ++j)
        {
            double u = us[i], v = vs[j];
            // u_min and u_max are separate vertices with their own domain
            // identity, so the two sides of a cut are never welded.
            GridVertex gv;
            gv.uv = dvec2(u, v);
            gv.point3d = im.sampler.point(budget, u, v);
            dvec2 p, du, dv;
            im.flatFrame(u, v, 0, p, du, dv);
            gv.flat = p;
            grid.vertices[i * vs.size() + j] = gv;
        }
    }
    auto idx = [&](std::size_t i, std::size_t j) {
        return static_cast<glm::uint32_t>(i * vs.size() + j);
    };
    for (std::size_t i = 0; i + 1 < us.size(); ++i)
    {
        for (std::size_t j = 0; j + 1 < vs.size(); ++j)
        {
            grid.triangles.push_back({idx(i, j), idx(i + 1, j), idx(i, j + 1)});
            grid.triangles.push_back({idx(i + 1, j), idx(i + 1, j + 1), idx(i, j + 1)});
        }
    }
    return grid;
}

} // namespace tinynurbs
