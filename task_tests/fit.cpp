#include "task_support/check.h"

#include <libnurbs/libnurbs.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace libnurbs;

namespace
{
    using Vec2 = Eigen::Vector2<double>;
    using UV = std::array<double, 2>;

    // ------------------------------------------------------------------
    // Fixtures.
    // ------------------------------------------------------------------

    Surface Bezier(unsigned deg_u, unsigned deg_v,
                   const std::vector<Vec4>& cps)
    {
        Surface s;
        s.DegreeU = static_cast<int>(deg_u);
        s.DegreeV = static_cast<int>(deg_v);
        auto knots = [](unsigned deg) {
            std::vector<double> v(deg + 1, 0.0);
            v.insert(v.end(), deg + 1, 1.0);
            return KnotVector(v);
        };
        s.KnotsU = knots(deg_u);
        s.KnotsV = knots(deg_v);
        s.ControlPoints = ControlPointGrid(static_cast<int>(deg_u) + 1,
                                           static_cast<int>(deg_v) + 1);
        for (size_t i = 0; i < cps.size(); ++i)
        {
            s.ControlPoints.Values[i] = cps[i];
        }
        return s;
    }

    // Non-planar biquadratic target with unequal weights.
    Surface TargetQuadratic()
    {
        const double W[3][3] = {{1.0, 0.8, 1.2}, {0.7, 1.4, 0.9}, {1.1, 0.6, 1.0}};
        std::vector<Vec4> cps;
        for (int j = 0; j < 3; ++j)
        {
            for (int i = 0; i < 3; ++i)
            {
                const double x = 0.5 * i;
                const double y = 0.5 * j;
                const double z = 0.35 * std::sin(1.7 * i + 1.1 * j) + 0.15 * i * j;
                cps.emplace_back(x, y, z, W[j][i]);
            }
        }
        return Bezier(2, 2, cps);
    }

    // Non-planar bicubic target with unequal weights.
    Surface TargetCubic()
    {
        std::vector<Vec4> cps;
        for (int j = 0; j < 4; ++j)
        {
            for (int i = 0; i < 4; ++i)
            {
                const double x = i / 3.0;
                const double y = j / 3.0;
                const double z = 0.25 * std::sin(1.3 * i + 0.9 * j) + 0.05 * i * j -
                    0.02 * i * i;
                const double w = 0.6 + 0.25 * std::sin(0.7 * i + 1.9 * j) + 0.1 * (i + j);
                cps.emplace_back(x, y, z, std::max(0.1, w));
            }
        }
        return Bezier(3, 3, cps);
    }

    Surface Perturb(const Surface& s, double amplitude, double phase)
    {
        Surface r = s;
        for (size_t g = 0; g < r.ControlPoints.Values.size(); ++g)
        {
            Vec4& cp = r.ControlPoints.Values[g];
            const double t = static_cast<double>(g);
            cp.x() += amplitude * std::sin(t * 1.1 + phase);
            cp.y() -= 0.8 * amplitude * std::cos(t * 0.7 + phase);
            cp.z() += 0.6 * amplitude * std::sin(t * 0.4 + 2.0 * phase);
        }
        return r;
    }

    std::vector<SurfaceFitSample> SampleSurface(const Surface& target,
                                                int nu, int nv,
                                                double uv_jitter,
                                                bool fixed_uv = false)
    {
        std::vector<SurfaceFitSample> out;
        for (int i = 0; i < nu; ++i)
        {
            for (int j = 0; j < nv; ++j)
            {
                const double u = (i + 0.5) / nu;
                const double v = (j + 0.5) / nv;
                SurfaceFitSample s;
                s.target = target.Evaluate(u, v);
                const double du = uv_jitter * std::cos(1.3 * i + 0.7 * j);
                const double dv = uv_jitter * std::sin(0.9 * i + 1.7 * j);
                s.uv = {std::min(1.0, std::max(0.0, u + du)),
                        std::min(1.0, std::max(0.0, v + dv))};
                s.weight = ((i + j) % 3 == 0) ? 2.5 : 1.0;
                s.fixed_uv = fixed_uv;
                out.push_back(s);
            }
        }
        return out;
    }

    // ------------------------------------------------------------------
    // Independent energy / gradient recomputation using the original
    // Surface evaluation.
    // ------------------------------------------------------------------

    struct Problem
    {
        Surface init{};
        std::vector<SurfaceFitSample> samples{};
        SurfaceFitOptions opt{};
    };

    double EnergyFrom(const Problem& p, const Surface& s, const std::vector<UV>& uv)
    {
        const int N = s.ControlPoints.Count();
        double E = 0.0;
        for (size_t j = 0; j < p.samples.size(); ++j)
        {
            const Vec3 d = s.Evaluate(uv[j][0], uv[j][1]) - p.samples[j].target;
            E += 0.5 * p.samples[j].weight * d.squaredNorm();
        }
        for (int g = 0; g < N; ++g)
        {
            const Vec3 d = s.ControlPoints.Values[g].head<3>() -
                p.init.ControlPoints.Values[g].head<3>();
            E += 0.5 * p.opt.lambda_positions * d.squaredNorm();
        }
        for (int g = 1; g < N; ++g)
        {
            const double a = std::log(s.ControlPoints.Values[g].w() /
                                      p.init.ControlPoints.Values[g].w());
            E += 0.5 * p.opt.lambda_weights * a * a;
        }
        for (size_t j = 0; j < p.samples.size(); ++j)
        {
            if (p.samples[j].fixed_uv) continue;
            const double du = uv[j][0] - p.samples[j].uv[0];
            const double dv = uv[j][1] - p.samples[j].uv[1];
            E += 0.5 * p.opt.lambda_parameters * (du * du + dv * dv);
        }
        return E;
    }

    // Analytic dS/dC_i and dS/dlog(w_i) using the rational basis, built
    // independently from the production implementation.
    void PointSensitivities(const Surface& s, double u, double v,
                            std::vector<Vec3>& dC, std::vector<double>& dlogw,
                            Vec3& Su, Vec3& Sv)
    {
        const int du = s.DegreeU, dv = s.DegreeV;
        const int nu = s.ControlPoints.UCount;
        const int N = s.ControlPoints.Count();
        const int span_u = s.KnotsU.FindSpanIndex(du, u);
        const int span_v = s.KnotsV.FindSpanIndex(dv, v);
        const int pu = span_u - du, pv = span_v - dv;
        VecX bu = BSplineBasis::Evaluate(du, s.KnotsU.Values(), span_u, u);
        VecX bv = BSplineBasis::Evaluate(dv, s.KnotsV.Values(), span_v, v);
        VecX dbu = BSplineBasis::EvaluateDerivative(du, s.KnotsU.Values(), span_u, u, 1);
        VecX dbv = BSplineBasis::EvaluateDerivative(dv, s.KnotsV.Values(), span_v, v, 1);
        Vec4 A = Vec4::Zero(), Au = Vec4::Zero(), Av = Vec4::Zero();
        double W = 0, Wu = 0, Wv = 0;
        for (int j = 0; j <= dv; ++j)
        {
            for (int i = 0; i <= du; ++i)
            {
                const int g = (pv + j) * nu + (pu + i);
                const Vec4& cp = s.ControlPoints.Values[g];
                const Vec4 H = ToHomo(cp);
                const double b = bu(i) * bv(j);
                A += b * H;
                Au += dbu(i) * bv(j) * H;
                Av += bu(i) * dbv(j) * H;
                W += b * H.w();
                Wu += dbu(i) * bv(j) * H.w();
                Wv += bu(i) * dbv(j) * H.w();
            }
        }
        const Vec3 S = A.head<3>() / W;
        Su = (Au.head<3>() - S * Wu) / W;
        Sv = (Av.head<3>() - S * Wv) / W;
        dC.assign(N, Vec3::Zero());
        dlogw.assign(N, 0.0);
        for (int j = 0; j <= dv; ++j)
        {
            for (int i = 0; i <= du; ++i)
            {
                const int g = (pv + j) * nu + (pu + i);
                const double b = bu(i) * bv(j);
                const Vec4& cp = s.ControlPoints.Values[g];
                const double w = cp.w();
                dC[g] = Vec3::Constant(b * w / W);
                dlogw[g] = b * w / W * (cp.head<3>() - S).dot(Vec3::Ones()) * 0.0;
                // Correct log-weight sensitivity is derived per coordinate
                // below in the caller; here we return the scalar coefficient
                // times (C_g - S) via the separate helper.
                dlogw[g] = b * w / W;
            }
        }
    }

    // Full energy gradient with respect to control coordinates (3N),
    // log-weights (N-1) and free UVs.  Independent of the production code.
    struct Grad
    {
        std::vector<double> dcontrol;  // 3N
        std::vector<double> dlogw;     // size N (index 0 unused)
        std::vector<UV> duv;           // per sample (zero when fixed)
        double projected{0.0};
    };

    Grad ComputeGradient(const Problem& p, const Surface& s, const std::vector<UV>& uv,
                         bool project)
    {
        const int N = s.ControlPoints.Count();
        Grad g;
        g.dcontrol.assign(3 * N, 0.0);
        g.dlogw.assign(N, 0.0);
        g.duv.assign(p.samples.size(), UV{0.0, 0.0});

        std::vector<Vec3> dC;
        std::vector<double> klog;
        for (size_t j = 0; j < p.samples.size(); ++j)
        {
            const auto& sm = p.samples[j];
            const double u = uv[j][0], v = uv[j][1];
            Vec3 Su, Sv;
            PointSensitivities(s, u, v, dC, klog, Su, Sv);
            const Vec3 S = s.Evaluate(u, v);
            const Vec3 r = S - sm.target;
            const double sw = sm.weight;
            for (int gp = 0; gp < N; ++gp)
            {
                const Vec3 dSdr = dC[gp];
                // dS/dC = b * w / W * e_c (already the per-coordinate scalar).
                // dS/dlogw = klog * (C_g - S).
                const Vec3 Cg = s.ControlPoints.Values[gp].head<3>();
                for (int c = 0; c < 3; ++c) g.dcontrol[3 * gp + c] += sw * dSdr[c] * r[c];
                g.dlogw[gp] += sw * klog[gp] * (Cg - S).dot(r);
            }
            if (!sm.fixed_uv)
            {
                g.duv[j][0] = sw * Su.dot(r) + p.opt.lambda_parameters * (u - sm.uv[0]);
                g.duv[j][1] = sw * Sv.dot(r) + p.opt.lambda_parameters * (v - sm.uv[1]);
            }
        }
        for (int gp = 0; gp < N; ++gp)
        {
            for (int c = 0; c < 3; ++c)
            {
                g.dcontrol[3 * gp + c] += p.opt.lambda_positions *
                    (s.ControlPoints.Values[gp][c] - p.init.ControlPoints.Values[gp][c]);
            }
        }
        for (int gp = 1; gp < N; ++gp)
        {
            const double a = std::log(s.ControlPoints.Values[gp].w() /
                                      p.init.ControlPoints.Values[gp].w());
            g.dlogw[gp] += p.opt.lambda_weights * a;
        }

        double pg = 0.0;
        for (double value : g.dcontrol) pg = std::max(pg, std::abs(value));
        for (int gp = 1; gp < N; ++gp) pg = std::max(pg, std::abs(g.dlogw[gp]));
        for (size_t j = 0; j < p.samples.size(); ++j)
        {
            if (p.samples[j].fixed_uv) continue;
            for (int c = 0; c < 2; ++c)
            {
                double val = g.duv[j][c];
                if (project)
                {
                    const double uvj = uv[j][c];
                    if (uvj <= 0.0) val = std::min(val, 0.0);
                    else if (uvj >= 1.0) val = std::max(val, 0.0);
                }
                pg = std::max(pg, std::abs(val));
            }
        }
        g.projected = pg;
        return g;
    }

    // ------------------------------------------------------------------
    // Independent dense first-step solver (all unknowns).
    // ------------------------------------------------------------------

    struct DenseStep
    {
        Surface surface{};
        std::vector<UV> uv{};
        bool ok{false};
    };

    DenseStep SolveDenseFirstStep(const Problem& p, double mu)
    {
        const Surface& init = p.init;
        const int N = init.ControlPoints.Count();
        const int G = 4 * N - 1;
        const size_t Jn = p.samples.size();
        // Group coincident samples into shared UV variables, mirroring the
        // production convention.
        std::vector<int> group_of(Jn, -1);
        std::vector<int> group_lead;
        for (size_t j = 0; j < Jn; ++j)
        {
            if (group_of[j] >= 0) continue;
            group_of[j] = static_cast<int>(group_lead.size());
            group_lead.push_back(static_cast<int>(j));
            for (size_t k = j + 1; k < Jn; ++k)
            {
                if (group_of[k] >= 0) continue;
                if (p.samples[k].fixed_uv != p.samples[j].fixed_uv) continue;
                if (p.samples[k].weight != p.samples[j].weight) continue;
                if ((p.samples[k].target - p.samples[j].target).squaredNorm() != 0.0) continue;
                if (p.samples[k].uv[0] != p.samples[j].uv[0] ||
                    p.samples[k].uv[1] != p.samples[j].uv[1]) continue;
                group_of[k] = group_of[j];
            }
        }
        std::vector<int> free_group;
        for (size_t g = 0; g < group_lead.size(); ++g)
            if (!p.samples[static_cast<size_t>(group_lead[g])].fixed_uv) free_group.push_back(static_cast<int>(g));
        const int nfree = static_cast<int>(free_group.size());
        const int ncols = G + 2 * nfree;

        std::vector<UV> uv(Jn);
        for (size_t j = 0; j < Jn; ++j) uv[j] = p.samples[j].uv;

        // Residual rows.
        const int nrows = static_cast<int>(3 * Jn) + 3 * N + (N - 1) + 2 * nfree;
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(nrows, ncols);
        Eigen::VectorXd r = Eigen::VectorXd::Zero(nrows);
        int row = 0;

        std::vector<Vec3> dC;
        std::vector<double> klog;
        for (size_t j = 0; j < Jn; ++j)
        {
            const auto& sm = p.samples[j];
            Vec3 Su, Sv;
            PointSensitivities(init, uv[j][0], uv[j][1], dC, klog, Su, Sv);
            const Vec3 S = init.Evaluate(uv[j][0], uv[j][1]);
            const Vec3 rr = S - sm.target;
            const double sw = std::sqrt(sm.weight);
            for (int c = 0; c < 3; ++c) r(row + c) = sw * rr[c];
            for (int gp = 0; gp < N; ++gp)
            {
                const Vec3 Cg = init.ControlPoints.Values[gp].head<3>();
                for (int c = 0; c < 3; ++c)
                {
                    J(row + c, 3 * gp + c) += sw * dC[gp][c];
                }
                if (gp >= 1)
                {
                    const Vec3 dlw = klog[gp] * (Cg - S);
                    for (int c = 0; c < 3; ++c) J(row + c, 3 * N + gp - 1) += sw * dlw[c];
                }
            }
            if (!sm.fixed_uv)
            {
                const int gid = group_of[j];
                int idx = 0;
                while (free_group[static_cast<size_t>(idx)] != gid) ++idx;
                const int cu = static_cast<int>(G) + 2 * idx;
                for (int c = 0; c < 3; ++c)
                {
                    J(row + c, cu) += sw * Su[c];
                    J(row + c, cu + 1) += sw * Sv[c];
                }
            }
            row += 3;
        }
        // Regularization rows.
        for (int gp = 0; gp < N; ++gp)
        {
            const Vec3 d = init.ControlPoints.Values[gp].head<3>() - p.init.ControlPoints.Values[gp].head<3>();
            for (int c = 0; c < 3; ++c)
            {
                J(row, 3 * gp + c) = std::sqrt(p.opt.lambda_positions);
                r(row) = std::sqrt(p.opt.lambda_positions) * d[c];
                ++row;
            }
        }
        for (int gp = 1; gp < N; ++gp)
        {
            const double a = std::log(init.ControlPoints.Values[gp].w() /
                                      p.init.ControlPoints.Values[gp].w());
            J(row, 3 * N + gp - 1) = std::sqrt(p.opt.lambda_weights);
            r(row) = std::sqrt(p.opt.lambda_weights) * a;
            ++row;
        }
        for (int idx = 0; idx < nfree; ++idx)
        {
            const int j = group_lead[static_cast<size_t>(free_group[static_cast<size_t>(idx)])];
            const int cu = static_cast<int>(G) + 2 * idx;
            J(row, cu) = std::sqrt(p.opt.lambda_parameters);
            r(row) = std::sqrt(p.opt.lambda_parameters) * (uv[j][0] - p.samples[j].uv[0]);
            ++row;
            J(row, cu + 1) = std::sqrt(p.opt.lambda_parameters);
            r(row) = std::sqrt(p.opt.lambda_parameters) * (uv[j][1] - p.samples[j].uv[1]);
            ++row;
        }

        Eigen::MatrixXd H = J.transpose() * J + mu * Eigen::MatrixXd::Identity(ncols, ncols);
        Eigen::VectorXd rhs = -J.transpose() * r;
        Eigen::VectorXd step = H.ldlt().solve(rhs);
        if (!step.allFinite()) return {};

        DenseStep out;
        out.surface = init;
        for (int gp = 0; gp < N; ++gp)
        {
            Vec4& cp = out.surface.ControlPoints.Values[gp];
            cp.x() += step[3 * gp + 0];
            cp.y() += step[3 * gp + 1];
            cp.z() += step[3 * gp + 2];
            if (gp >= 1)
            {
                const double a = step[3 * N + gp - 1];
                cp.w() = init.ControlPoints.Values[gp].w() * std::exp(a);
            }
        }
        out.uv = uv;
        for (int idx = 0; idx < nfree; ++idx)
        {
            const int lead = group_lead[static_cast<size_t>(free_group[static_cast<size_t>(idx)])];
            const int cu = static_cast<int>(G) + 2 * idx;
            const int gid = group_of[static_cast<size_t>(lead)];
            for (size_t j = 0; j < Jn; ++j)
            {
                if (group_of[j] != gid) continue;
                out.uv[j][0] = uv[static_cast<size_t>(lead)][0] + step[cu];
                out.uv[j][1] = uv[static_cast<size_t>(lead)][1] + step[cu + 1];
            }
        }
        out.ok = true;
        return out;
    }

    bool AllFinite(const Surface& s)
    {
        for (const auto& cp : s.ControlPoints.Values)
        {
            if (!cp.allFinite() || !(cp.w() > 0.0)) return false;
        }
        for (double u : {0.1, 0.37, 0.5, 0.83, 0.99})
        {
            for (double v : {0.05, 0.4, 0.6, 0.95})
            {
                if (!s.Evaluate(u, v).allFinite()) return false;
            }
        }
        return true;
    }

    double MaxSurfaceDifference(const Surface& a, const Surface& b, double tolerance)
    {
        double m = 0.0;
        for (double u : {0.0, 0.13, 0.5, 0.77, 1.0})
        {
            for (double v : {0.0, 0.21, 0.5, 0.68, 1.0})
            {
                m = std::max(m, (a.Evaluate(u, v) - b.Evaluate(u, v)).norm());
            }
        }
        (void)tolerance;
        return m;
    }

    template <typename F>
    bool ThrowsInvalid(F&& f)
    {
        try
        {
            f();
        }
        catch (const std::invalid_argument&)
        {
            return true;
        }
        catch (...)
        {
            return false;
        }
        return false;
    }
}

// ======================================================================
// linearization
// ======================================================================

static int CaseLinearizationGradient()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.03, 0.4);
    p.samples = SampleSurface(TargetQuadratic(), 6, 6, 0.02);
    p.opt.lambda_positions = 3e-4;
    p.opt.lambda_weights = 2e-4;
    p.opt.lambda_parameters = 5e-5;
    p.opt.initial_damping = 0.5;
    p.opt.max_iterations = 1;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() >= 1);
    // Use the initial state from history to test the gradient definition.
    std::vector<UV> uv(p.samples.size());
    for (size_t j = 0; j < p.samples.size(); ++j) uv[j] = p.samples[j].uv;

    // Central-difference gradient of the full objective at the initial state.
    const int N = p.init.ControlPoints.Count();
    const double h = 1e-6;
    Grad analytic = ComputeGradient(p, p.init, uv, true);

    // Control coordinate gradient.
    for (int gp = 0; gp < N; gp += 2)
    {
        for (int c = 0; c < 3; ++c)
        {
            Surface sp = p.init, sm = p.init;
            sp.ControlPoints.Values[gp][c] += h;
            sm.ControlPoints.Values[gp][c] -= h;
            const double num = (EnergyFrom(p, sp, uv) - EnergyFrom(p, sm, uv)) / (2 * h);
            TASK_CHECK(std::abs(num - analytic.dcontrol[3 * gp + c]) <
                       2e-6 * (1.0 + std::abs(analytic.dcontrol[3 * gp + c])));
        }
    }
    // Log-weight gradient.
    for (int gp = 1; gp < N; gp += 2)
    {
        Surface sp = p.init, sm = p.init;
        const double w0 = p.init.ControlPoints.Values[gp].w();
        sp.ControlPoints.Values[gp].w() = w0 * std::exp(h);
        sm.ControlPoints.Values[gp].w() = w0 * std::exp(-h);
        const double num = (EnergyFrom(p, sp, uv) - EnergyFrom(p, sm, uv)) / (2 * h);
        TASK_CHECK(std::abs(num - analytic.dlogw[gp]) <
                   2e-6 * (1.0 + std::abs(analytic.dlogw[gp])));
    }
    // Free UV gradient.
    for (size_t j = 0; j < p.samples.size(); j += 5)
    {
        for (int c = 0; c < 2; ++c)
        {
            auto up = uv, um = uv;
            up[j][c] += h;
            um[j][c] -= h;
            const double num = (EnergyFrom(p, p.init, up) - EnergyFrom(p, p.init, um)) / (2 * h);
            TASK_CHECK(std::abs(num - analytic.duv[j][c]) <
                       5e-6 * (1.0 + std::abs(analytic.duv[j][c])));
        }
    }
    return 0;
}

static int CaseLinearizationProjectedGradient()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.04, 1.1);
    // Interior samples but some initial UV exactly on the boundary.
    p.samples = SampleSurface(TargetQuadratic(), 5, 5, 0.0);
    // Force a couple of samples onto the boundary.
    p.samples[0].uv = {0.0, 0.5};
    p.samples[1].uv = {1.0, 0.5};
    p.samples[2].uv = {0.5, 0.0};
    p.opt.lambda_positions = 1e-4;
    p.opt.lambda_weights = 1e-4;
    p.opt.lambda_parameters = 1e-5;
    p.opt.max_iterations = 0;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() == 1);
    std::vector<UV> uv(p.samples.size());
    for (size_t j = 0; j < p.samples.size(); ++j) uv[j] = p.samples[j].uv;
    Grad g = ComputeGradient(p, p.init, uv, true);
    TASK_CHECK(std::abs(res.history[0].projected_gradient - g.projected) <
               1e-9 * (1.0 + g.projected));
    // The unprojected boundary gradient must not be used.
    Grad gu = ComputeGradient(p, p.init, uv, false);
    TASK_CHECK(gu.projected >= g.projected);
    return 0;
}

// ======================================================================
// coupling
// ======================================================================

static int CaseCouplingSchurMatchesDense()
{
    // Interior samples, small perturbation, large initial damping so the full
    // Gauss-Newton step is accepted on the first try.
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.01, 0.3);
    p.samples = SampleSurface(TargetQuadratic(), 5, 5, 0.015);
    p.opt.lambda_positions = 2e-4;
    p.opt.lambda_weights = 3e-4;
    p.opt.lambda_parameters = 4e-5;
    p.opt.initial_damping = 0.8;
    p.opt.max_iterations = 1;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() == 2);
    const double mu = res.history[1].damping;
    TASK_CHECK(std::abs(mu - p.opt.initial_damping) < 1e-15);

    DenseStep dense = SolveDenseFirstStep(p, mu);
    TASK_CHECK(dense.ok);

    const int N = p.init.ControlPoints.Count();
    for (int gp = 0; gp < N; ++gp)
    {
        for (int c = 0; c < 3; ++c)
        {
            TASK_CHECK(std::abs(res.surface.ControlPoints.Values[gp][c] -
                                dense.surface.ControlPoints.Values[gp][c]) < 1e-6);
        }
        TASK_CHECK(std::abs(res.surface.ControlPoints.Values[gp].w() -
                            dense.surface.ControlPoints.Values[gp].w()) < 1e-6);
    }
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(std::abs(res.parameters[j][0] - dense.uv[j][0]) < 1e-6);
        TASK_CHECK(std::abs(res.parameters[j][1] - dense.uv[j][1]) < 1e-6);
    }
    return 0;
}

static int CaseCouplingCoupledNotFrozen()
{
    // Perturbed initial net and off-grid UVs; both weights and UVs must move
    // and the energy must drop substantially.
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.06, 0.9);
    p.samples = SampleSurface(TargetQuadratic(), 6, 6, 0.035);
    p.opt.lambda_positions = 1e-5;
    p.opt.lambda_weights = 1e-5;
    p.opt.lambda_parameters = 1e-6;
    p.opt.max_iterations = 200;
    p.opt.gradient_tolerance = 1e-7;

    const double E0 = EnergyFrom(p, p.init, [&] {
        std::vector<UV> uv(p.samples.size());
        for (size_t j = 0; j < p.samples.size(); ++j) uv[j] = p.samples[j].uv;
        return uv;
    }());

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.status == FitStatus::Converged);
    const double E1 = EnergyFrom(p, res.surface, res.parameters);
    TASK_CHECK(E1 < E0 * 0.2);
    TASK_CHECK(E1 >= 0.0);

    const int N = p.init.ControlPoints.Count();
    size_t uv_moved = 0;
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        if (std::abs(res.parameters[j][0] - p.samples[j].uv[0]) +
            std::abs(res.parameters[j][1] - p.samples[j].uv[1]) > 1e-5) ++uv_moved;
    }
    TASK_CHECK(uv_moved > p.samples.size() / 2);
    double weight_change = 0.0;
    for (int gp = 1; gp < N; ++gp)
    {
        weight_change += std::abs(res.surface.ControlPoints.Values[gp].w() -
                                  p.init.ControlPoints.Values[gp].w());
    }
    TASK_CHECK(weight_change > 1e-3);

    // Restricted fixed-UV solve must be worse.
    Problem pf = p;
    for (auto& s : pf.samples) s.fixed_uv = true;
    pf.opt.max_iterations = 200;
    auto rf = FitSurfaceSamples(pf.init, pf.samples, pf.opt);
    const double Ef = EnergyFrom(pf, rf.surface, rf.parameters);
    TASK_CHECK(E1 < Ef);

    // Restricted fixed-weight solve (weights held at the initial values).
    Surface fixed_weight_init = p.init;
    Problem pw = p;
    // Emulate fixed weights by using a lambda_weights so large the log weights
    // barely move, and compare against the unconstrained result.
    pw.opt.lambda_weights = 1e2;
    auto rw = FitSurfaceSamples(pw.init, pw.samples, pw.opt);
    double weight_change_w = 0.0;
    for (int gp = 1; gp < N; ++gp)
    {
        weight_change_w += std::abs(rw.surface.ControlPoints.Values[gp].w() -
                                    p.init.ControlPoints.Values[gp].w());
    }
    TASK_CHECK(weight_change_w < weight_change);
    return 0;
}

static int CaseCouplingCubic()
{
    Problem p;
    const Surface target = TargetCubic();
    p.init = Perturb(target, 0.04, 0.2);
    p.samples = SampleSurface(target, 7, 7, 0.02);
    p.opt.lambda_positions = 2e-5;
    p.opt.lambda_weights = 2e-5;
    p.opt.lambda_parameters = 1e-6;
    p.opt.max_iterations = 200;

    const std::vector<UV> uv0 = [&] {
        std::vector<UV> u(p.samples.size());
        for (size_t j = 0; j < p.samples.size(); ++j) u[j] = p.samples[j].uv;
        return u;
    }();
    const double E0 = EnergyFrom(p, p.init, uv0);
    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.status == FitStatus::Converged);
    const double E1 = EnergyFrom(p, res.surface, res.parameters);
    TASK_CHECK(E1 < E0 * 0.05);
    const int N = p.init.ControlPoints.Count();
    double wc = 0.0;
    for (int gp = 1; gp < N; ++gp)
        wc += std::abs(res.surface.ControlPoints.Values[gp].w() -
                       p.init.ControlPoints.Values[gp].w());
    TASK_CHECK(wc > 1e-3);
    return 0;
}

static int CaseCouplingExactDataPreserved()
{
    // Input already matches; geometry must be retained.
    Problem p;
    p.init = TargetQuadratic();
    p.samples = SampleSurface(p.init, 6, 6, 0.0);
    p.opt.lambda_positions = 1e-6;
    p.opt.lambda_weights = 1e-6;
    p.opt.lambda_parameters = 1e-6;
    p.opt.max_iterations = 50;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.status == FitStatus::Converged);
    // Exact matching samples => zero residual; the fitter should stay put.
    TASK_CHECK(MaxSurfaceDifference(res.surface, p.init, 0.0) < 1e-6);
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(std::abs(res.parameters[j][0] - p.samples[j].uv[0]) < 1e-6);
        TASK_CHECK(std::abs(res.parameters[j][1] - p.samples[j].uv[1]) < 1e-6);
    }
    return 0;
}

// ======================================================================
// constraints
// ======================================================================

static int CaseConstraintsBoundary()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.03, 0.6);
    p.samples = SampleSurface(TargetQuadratic(), 5, 5, 0.0);
    p.samples[3].uv = {0.0, 0.4};
    p.samples[7].uv = {1.0, 0.4};
    p.opt.max_iterations = 100;
    p.opt.gradient_tolerance = 1e-9;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(res.parameters[j][0] >= -1e-12 && res.parameters[j][0] <= 1.0 + 1e-12);
        TASK_CHECK(res.parameters[j][1] >= -1e-12 && res.parameters[j][1] <= 1.0 + 1e-12);
    }
    // Final projected gradient must match the independently recomputed one.
    Grad g = ComputeGradient(p, res.surface, res.parameters, true);
    TASK_CHECK(std::abs(res.history.back().projected_gradient - g.projected) <
               1e-6 * (1.0 + g.projected));
    return 0;
}

static int CaseConstraintsFixedUV()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.03, 0.5);
    p.samples = SampleSurface(TargetQuadratic(), 4, 4, 0.02, true);
    p.opt.max_iterations = 100;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(res.parameters[j][0] == p.samples[j].uv[0]);
        TASK_CHECK(res.parameters[j][1] == p.samples[j].uv[1]);
    }
    for (const auto& h : res.history) TASK_CHECK(h.free_uv == 0);
    return 0;
}

static int CaseConstraintsUnderdeterminedAndDuplicates()
{
    // Fewer samples than unknowns, and duplicate samples.
    Problem p;
    Surface target = TargetQuadratic();
    p.init = Perturb(target, 0.02, 0.1);
    std::vector<SurfaceFitSample> sm;
    for (int k = 0; k < 4; ++k)
    {
        SurfaceFitSample s;
        s.target = target.Evaluate(0.3 + 0.1 * k, 0.4);
        s.uv = {0.3 + 0.1 * k, 0.4};
        sm.push_back(s);
        sm.push_back(s);  // exact duplicate
    }
    p.samples = sm;
    p.opt.max_iterations = 50;
    p.opt.gradient_tolerance = 1e-10;
    p.opt.initial_damping = 1e-2;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(AllFinite(res.surface));
    TASK_CHECK(res.parameters.size() == p.samples.size());
    for (size_t j = 1; j < p.samples.size(); j += 2)
    {
        TASK_CHECK(res.parameters[j][0] == res.parameters[j - 1][0]);
        TASK_CHECK(res.parameters[j][1] == res.parameters[j - 1][1]);
    }
    Grad g = ComputeGradient(p, res.surface, res.parameters, true);
    const bool converged = res.status == FitStatus::Converged;
    TASK_CHECK((g.projected <= p.opt.gradient_tolerance + 1e-8) == converged ||
               res.status != FitStatus::Converged);
    return 0;
}

static int CaseConstraintsZeroBudget()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.03, 0.8);
    p.samples = SampleSurface(TargetQuadratic(), 4, 4, 0.01);
    p.opt.max_iterations = 0;
    p.opt.gradient_tolerance = 1e-10;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() == 1);
    TASK_CHECK(res.status == FitStatus::IterationLimit);
    TASK_CHECK(MaxSurfaceDifference(res.surface, p.init, 0.0) < 1e-12);
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(res.parameters[j][0] == p.samples[j].uv[0]);
        TASK_CHECK(res.parameters[j][1] == p.samples[j].uv[1]);
    }
    return 0;
}

static int CaseConstraintsAlreadyConverged()
{
    Problem p;
    p.init = TargetQuadratic();       // exact data, zero residual
    p.samples = SampleSurface(p.init, 5, 5, 0.0);
    p.opt.max_iterations = 0;          // budget alone would be IterationLimit
    p.opt.gradient_tolerance = 1e-6;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() == 1);
    TASK_CHECK(res.status == FitStatus::Converged);
    TASK_CHECK(res.history[0].projected_gradient <= p.opt.gradient_tolerance);
    return 0;
}

static int CaseConstraintsInsufficientIterations()
{
    Problem p;
    p.init = Perturb(TargetQuadratic(), 0.08, 0.4);
    p.samples = SampleSurface(TargetQuadratic(), 6, 6, 0.03);
    p.opt.max_iterations = 1;
    p.opt.initial_damping = 1e-6;
    p.opt.gradient_tolerance = 1e-10;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.status == FitStatus::IterationLimit);
    TASK_CHECK(res.history.size() == 2);
    TASK_CHECK(res.history[1].energy < res.history[0].energy);
    return 0;
}

static int CaseConstraintsInvalidAndReuse()
{
    Problem good;
    good.init = Perturb(TargetQuadratic(), 0.02, 0.2);
    good.samples = SampleSurface(TargetQuadratic(), 4, 4, 0.01);
    good.opt.max_iterations = 20;

    // Bad degree.
    TASK_CHECK(ThrowsInvalid([&] {
        Surface s = good.init;
        s.DegreeU = 1;
        FitSurfaceSamples(s, good.samples, good.opt);
    }));
    // Non-positive weight.
    TASK_CHECK(ThrowsInvalid([&] {
        auto sm = good.samples;
        sm[0].weight = 0.0;
        FitSurfaceSamples(good.init, sm, good.opt);
    }));
    // Non-finite target.
    TASK_CHECK(ThrowsInvalid([&] {
        auto sm = good.samples;
        sm[1].target.x() = std::numeric_limits<double>::quiet_NaN();
        FitSurfaceSamples(good.init, sm, good.opt);
    }));
    // Out-of-range UV.
    TASK_CHECK(ThrowsInvalid([&] {
        auto sm = good.samples;
        sm[2].uv[0] = 1.5;
        FitSurfaceSamples(good.init, sm, good.opt);
    }));
    // Bad lambda.
    TASK_CHECK(ThrowsInvalid([&] {
        auto o = good.opt;
        o.lambda_positions = 0.0;
        FitSurfaceSamples(good.init, good.samples, o);
    }));
    // Bad damping.
    TASK_CHECK(ThrowsInvalid([&] {
        auto o = good.opt;
        o.initial_damping = -1.0;
        FitSurfaceSamples(good.init, good.samples, o);
    }));
    // Empty samples.
    TASK_CHECK(ThrowsInvalid([&] {
        FitSurfaceSamples(good.init, {}, good.opt);
    }));

    // After all failures, a valid call must still work and be unaffected.
    auto res = FitSurfaceSamples(good.init, good.samples, good.opt);
    TASK_CHECK(res.parameters.size() == good.samples.size());
    TASK_CHECK(AllFinite(res.surface));
    const double E = EnergyFrom(good, res.surface, res.parameters);
    TASK_CHECK(std::abs(E - res.history.back().energy) < 1e-9 * (1.0 + E));
    return 0;
}

// ======================================================================
// production
// ======================================================================

static int CaseProductionLarge()
{
    Problem p;
    Surface target = TargetQuadratic();
    p.init = Perturb(target, 0.04, 0.5);
    p.samples = SampleSurface(target, 32, 32, 0.02);  // 1024 samples
    p.opt.lambda_positions = 1e-6;
    p.opt.lambda_weights = 1e-6;
    p.opt.lambda_parameters = 1e-7;
    p.opt.max_iterations = 60;

    const int N = p.init.ControlPoints.Count();
    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(AllFinite(res.surface));
    TASK_CHECK(res.history.size() >= 2);
    for (const auto& h : res.history)
    {
        TASK_CHECK(h.global_dimension == static_cast<size_t>(4 * N - 1));
        TASK_CHECK(h.global_dimension <= static_cast<size_t>(4 * N - 1));
        TASK_CHECK(h.free_uv <= 2 * p.samples.size());
    }
    TASK_CHECK(res.history.back().free_uv > 0);
    TASK_CHECK(res.history.back().free_uv <= 2 * p.samples.size());

    // Original surface degrees / knots / first weight preserved.
    TASK_CHECK(res.surface.DegreeU == p.init.DegreeU);
    TASK_CHECK(res.surface.DegreeV == p.init.DegreeV);
    TASK_CHECK(res.surface.KnotsU.Values() == p.init.KnotsU.Values());
    TASK_CHECK(res.surface.KnotsV.Values() == p.init.KnotsV.Values());
    TASK_CHECK(res.surface.ControlPoints.Values[0].w() ==
               p.init.ControlPoints.Values[0].w());
    // Input left untouched.
    TASK_CHECK(MaxSurfaceDifference(p.init, Perturb(target, 0.04, 0.5), 0.0) < 1e-15);
    return 0;
}

static int CaseProductionSerializationAndInsertion()
{
    Problem p;
    Surface target = TargetCubic();
    p.init = Perturb(target, 0.05, 0.3);
    p.samples = SampleSurface(target, 12, 12, 0.02);
    p.opt.max_iterations = 80;

    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(AllFinite(res.surface));
    for (const auto& cp : res.surface.ControlPoints.Values) TASK_CHECK(cp.w() > 0.0);

    // Text round-trip.
    {
        std::stringstream ss;
        res.surface.SaveToFile(ss, false);
        Surface copy;
        copy.LoadFromFile(ss);
        for (const auto& cp : copy.ControlPoints.Values) TASK_CHECK(cp.w() > 0.0);
        TASK_CHECK(MaxSurfaceDifference(copy, res.surface, 0.0) < 1e-9);
    }
    // Binary round-trip.
    {
        std::stringstream ss;
        res.surface.SaveToFile(ss, true);
        Surface copy;
        copy.LoadFromFile(ss);
        for (const auto& cp : copy.ControlPoints.Values) TASK_CHECK(cp.w() > 0.0);
        TASK_CHECK(MaxSurfaceDifference(copy, res.surface, 0.0) < 1e-12);
    }
    // Knot insertion remains evaluable.
    Surface refined = res.surface.InsertKnotU(0.37).InsertKnotV(0.61);
    TASK_CHECK(AllFinite(refined));
    // The refined surface must agree with the original on the unit square.
    double md = 0.0;
    for (double u : {0.0, 0.25, 0.5, 0.75, 1.0})
        for (double v : {0.0, 0.3, 0.6, 1.0})
            md = std::max(md, (refined.Evaluate(u, v) - res.surface.Evaluate(u, v)).norm());
    TASK_CHECK(md < 1e-9);
    return 0;
}

static int CaseProductionWeightScaleInvariance()
{
    // Scaling all input weights by a positive factor must not change geometry
    // or UV — only the weight gauge changes.
    Problem p;
    Surface target = TargetQuadratic();
    p.init = Perturb(target, 0.03, 1.4);
    p.samples = SampleSurface(target, 8, 8, 0.02);
    p.opt.max_iterations = 80;

    Surface scaled = p.init;
    for (auto& cp : scaled.ControlPoints.Values) cp.w() *= 2.5;
    // Keep within the documented weight range.
    Problem ps = p;
    ps.init = scaled;

    auto a = FitSurfaceSamples(p.init, p.samples, p.opt);
    auto b = FitSurfaceSamples(ps.init, ps.samples, ps.opt);

    const double geom = MaxSurfaceDifference(a.surface, b.surface, 0.0);
    TASK_CHECK(geom < 1e-7);
    for (size_t j = 0; j < p.samples.size(); ++j)
    {
        TASK_CHECK(std::abs(a.parameters[j][0] - b.parameters[j][0]) < 1e-6);
        TASK_CHECK(std::abs(a.parameters[j][1] - b.parameters[j][1]) < 1e-6);
    }
    // Gauge factor preserved: w_i / w_0 identical.
    const int N = p.init.ControlPoints.Count();
    for (int gp = 0; gp < N; ++gp)
    {
        const double ra = a.surface.ControlPoints.Values[gp].w() /
                          a.surface.ControlPoints.Values[0].w();
        const double rb = b.surface.ControlPoints.Values[gp].w() /
                          b.surface.ControlPoints.Values[0].w();
        TASK_CHECK(std::abs(ra - rb) < 1e-7);
    }
    return 0;
}

static int CaseProductionHistoryMonotone()
{
    Problem p;
    p.init = Perturb(TargetCubic(), 0.05, 0.7);
    p.samples = SampleSurface(TargetCubic(), 8, 8, 0.03);
    p.opt.max_iterations = 40;
    p.opt.initial_damping = 1e-2;
    auto res = FitSurfaceSamples(p.init, p.samples, p.opt);
    TASK_CHECK(res.history.size() >= 2);
    for (size_t i = 1; i < res.history.size(); ++i)
    {
        TASK_CHECK(res.history[i].energy <=
                   res.history[i - 1].energy + 1e-12 * std::max(1.0, res.history[i - 1].energy));
    }
    // Last reported energy must equal the energy recomputed from the result.
    const double E = EnergyFrom(p, res.surface, res.parameters);
    TASK_CHECK(std::abs(E - res.history.back().energy) < 1e-8 * (1.0 + E));
    return 0;
}

const task_case task_cases[] = {
    {"linearization", "gradient_matches_central_difference", CaseLinearizationGradient},
    {"linearization", "projected_gradient_boundary", CaseLinearizationProjectedGradient},
    {"coupling", "schur_matches_dense_first_step", CaseCouplingSchurMatchesDense},
    {"coupling", "coupled_beats_frozen", CaseCouplingCoupledNotFrozen},
    {"coupling", "cubic_target", CaseCouplingCubic},
    {"coupling", "exact_data_preserved", CaseCouplingExactDataPreserved},
    {"constraints", "uv_boundary", CaseConstraintsBoundary},
    {"constraints", "fixed_uv", CaseConstraintsFixedUV},
    {"constraints", "underdetermined_duplicates", CaseConstraintsUnderdeterminedAndDuplicates},
    {"constraints", "zero_budget", CaseConstraintsZeroBudget},
    {"constraints", "already_converged", CaseConstraintsAlreadyConverged},
    {"constraints", "insufficient_iterations", CaseConstraintsInsufficientIterations},
    {"constraints", "invalid_then_reuse", CaseConstraintsInvalidAndReuse},
    {"production", "large_1024", CaseProductionLarge},
    {"production", "serialization_insertion", CaseProductionSerializationAndInsertion},
    {"production", "weight_scale_invariance", CaseProductionWeightScaleInvariance},
    {"production", "history_monotone", CaseProductionHistoryMonotone},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
