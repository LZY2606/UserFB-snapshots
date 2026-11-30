#include "libnurbs/Surface/SurfaceFit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#include "libnurbs/Basis/BSplineBasis.hpp"

namespace libnurbs
{
    namespace
    {
        using Vec2 = Eigen::Vector2<double>;
        using Mat2 = Eigen::Matrix<double, 2, 2>;

        // ------------------------------------------------------------------
        // Small dense solve (Gaussian elimination, partial pivoting).
        // Used only for the bounded global block (dimension <= 4N-1).
        // ------------------------------------------------------------------
        bool SolveDense(MatX& a, VecX& b)
        {
            const Eigen::Index n = a.rows();
            if (n <= 0) return true;
            if (a.cols() != n || b.size() != n) return false;
            for (Eigen::Index col = 0; col < n; ++col)
            {
                Eigen::Index pivot = col;
                Numeric best = std::abs(a(col, col));
                for (Eigen::Index r = col + 1; r < n; ++r)
                {
                    const Numeric v = std::abs(a(r, col));
                    if (v > best)
                    {
                        best = v;
                        pivot = r;
                    }
                }
                if (!(best > 0.0) || !std::isfinite(best)) return false;
                if (pivot != col)
                {
                    a.row(pivot).swap(a.row(col));
                    std::swap(b(pivot), b(col));
                }
                const Numeric inv = 1.0 / a(col, col);
                for (Eigen::Index r = col + 1; r < n; ++r)
                {
                    const Numeric factor = a(r, col) * inv;
                    if (factor == 0.0) continue;
                    a.row(r).tail(n - col).noalias() -= factor * a.row(col).tail(n - col);
                    b(r) -= factor * b(col);
                }
            }
            for (Eigen::Index row = n - 1; row >= 0; --row)
            {
                Numeric sum = b(row);
                for (Eigen::Index c = row + 1; c < n; ++c) sum -= a(row, c) * b(c);
                const Numeric diag = a(row, row);
                if (!(std::abs(diag) > 0.0)) return false;
                b(row) = sum / diag;
            }
            return b.allFinite();
        }

        // ------------------------------------------------------------------
        // Analytic rational evaluation at one parameter pair.
        // ------------------------------------------------------------------
        struct GeoEval
        {
            Vec3 S{Vec3::Zero()};
            Vec3 Su{Vec3::Zero()};
            Vec3 Sv{Vec3::Zero()};
            int nloc{0};
            std::array<int, 16> gidx{};
            std::array<double, 16> k{};  // (basis * weight) / W
        };

        // P holds physical (x,y,z) control coordinates, w the current weights.
        // Returns false if the evaluation is not finite / denominator <= 0.
        bool EvaluateGeo(const Surface& surf,
                         const std::vector<Vec3>& P,
                         const std::vector<double>& w,
                         double u, double v,
                         GeoEval& out)
        {
            const int du = surf.DegreeU;
            const int dv = surf.DegreeV;
            const int nu = surf.ControlPoints.UCount;
            if (!(u >= 0.0 && u <= 1.0) || !(v >= 0.0 && v <= 1.0)) return false;
            if (P.size() != w.size()) return false;

            const int span_u = surf.KnotsU.FindSpanIndex(du, u);
            const int span_v = surf.KnotsV.FindSpanIndex(dv, v);
            const int pre_u = span_u - du;
            const int pre_v = span_v - dv;

            VecX bu = BSplineBasis::Evaluate(du, surf.KnotsU.Values(), span_u, u);
            VecX bv = BSplineBasis::Evaluate(dv, surf.KnotsV.Values(), span_v, v);
            VecX dbu = BSplineBasis::EvaluateDerivative(du, surf.KnotsU.Values(), span_u, u, 1);
            VecX dbv = BSplineBasis::EvaluateDerivative(dv, surf.KnotsV.Values(), span_v, v, 1);

            Vec4 A = Vec4::Zero();
            Vec4 Au = Vec4::Zero();
            Vec4 Av = Vec4::Zero();
            Vec4 B = Vec4::Zero();  // scratch
            for (int j = 0; j <= dv; ++j)
            {
                Vec4 row_a = Vec4::Zero();
                Vec4 row_av = Vec4::Zero();
                for (int i = 0; i <= du; ++i)
                {
                    const int g = (pre_v + j) * nu + (pre_u + i);
                    const double wg = w[static_cast<size_t>(g)];
                    const Vec3& pg = P[static_cast<size_t>(g)];
                    B = Vec4(wg * pg.x(), wg * pg.y(), wg * pg.z(), wg);
                    const double b = bu(i) * bv(j);
                    A.noalias() += b * B;
                    Av.noalias() += (bu(i) * dbv(j)) * B;
                    row_a.noalias() += bu(i) * B;
                    row_av.noalias() += dbu(i) * B;
                }
                Au.noalias() += bv(j) * row_av;
                (void)row_a;
            }

            const double W = A.w();
            const double Wu = Au.w();
            const double Wv = Av.w();
            if (!(W > 0.0) || !std::isfinite(W)) return false;
            if (!A.allFinite() || !Au.allFinite() || !Av.allFinite()) return false;

            out.S = A.head<3>() / W;
            out.Su = (Au.head<3>() - out.S * Wu) / W;
            out.Sv = (Av.head<3>() - out.S * Wv) / W;
            if (!out.S.allFinite() || !out.Su.allFinite() || !out.Sv.allFinite()) return false;

            int nloc = 0;
            for (int j = 0; j <= dv; ++j)
            {
                for (int i = 0; i <= du; ++i)
                {
                    const int g = (pre_v + j) * nu + (pre_u + i);
                    const double kk = bu(i) * bv(j) * w[static_cast<size_t>(g)] / W;
                    out.gidx[static_cast<size_t>(nloc)] = g;
                    out.k[static_cast<size_t>(nloc)] = kk;
                    ++nloc;
                }
            }
            out.nloc = nloc;
            return true;
        }

        // ------------------------------------------------------------------
        // Per-sample state.
        // ------------------------------------------------------------------
        struct SampleData
        {
            bool fixed_uv{false};
            bool lin_u{true};
            bool lin_v{true};
            double weight{1.0};
            Vec3 target{Vec3::Zero()};
            double u{0.0};
            double v{0.0};
            double u0{0.0};
            double v0{0.0};
            GeoEval geo{};
            Vec3 r{Vec3::Zero()};
            double gu{0.0};
            double gv{0.0};
        };

        // A set of coincident samples that share a single UV variable.
        struct UVGroup
        {
            std::vector<int> members{};
            double u{0.0};
            double v{0.0};
            double reg_scale{1.0};  // number of free members (regularization multiplicity)
        };

        // Fill each sample's point/partials for the current state.
        bool PrepareAll(const Surface& surf,
                        const std::vector<Vec3>& P,
                        const std::vector<double>& w,
                        std::vector<SampleData>& samples)
        {
            for (auto& s : samples)
            {
                if (!EvaluateGeo(surf, P, w, s.u, s.v, s.geo)) return false;
                s.r = s.geo.S - s.target;
                if (!s.r.allFinite()) return false;
            }
            return true;
        }

        // Evaluate the full objective.  When `need_grad`, also fills the global
        // gradient and determines the UV active set / linearized components.
        // Returns false on non-finite values.
        bool EvaluateObjective(std::vector<SampleData>& samples,
                               const std::vector<Vec3>& P,
                               const std::vector<double>& a,
                               const std::vector<Vec3>& C0,
                               int N,
                               double lam_p, double lam_w, double lam_uv,
                               bool need_grad,
                               const std::vector<UVGroup>& uv_groups,
                               VecX* g, double* projected_gradient,
                               double& out_energy)
        {
            const int G = 3 * N + (N - 1);
            double E = 0.0;
            if (need_grad) g->setZero(G);
            double pg = 0.0;
            double dummy_projected = 0.0;
            const bool want_grad = need_grad && g != nullptr;

            for (auto& s : samples)
            {
                const double sw = s.weight;
                E += 0.5 * sw * s.r.squaredNorm();
                if (!want_grad) continue;

                // Spatial + log-weight gradient contributions.
                for (int li = 0; li < s.geo.nloc; ++li)
                {
                    const int gp = s.geo.gidx[static_cast<size_t>(li)];
                    const double kk = s.geo.k[static_cast<size_t>(li)];
                    const double base = sw * kk;
                    for (int c = 0; c < 3; ++c)
                    {
                        (*g)(3 * gp + c) += base * s.r[c];
                    }
                    if (gp >= 1)
                    {
                        const Vec3 d = P[static_cast<size_t>(gp)] - s.geo.S;
                        (*g)(3 * N + (gp - 1)) += base * d.dot(s.r);
                    }
                }

                double gu = 0.0;
                double gv = 0.0;
                if (!s.fixed_uv)
                {
                    gu = sw * s.geo.Su.dot(s.r) + lam_uv * (s.u - s.u0);
                    gv = sw * s.geo.Sv.dot(s.r) + lam_uv * (s.v - s.v0);
                    const double pu = (s.u <= 0.0) ? std::min(gu, 0.0)
                                      : (s.u >= 1.0) ? std::max(gu, 0.0) : gu;
                    const double pv = (s.v <= 0.0) ? std::min(gv, 0.0)
                                      : (s.v >= 1.0) ? std::max(gv, 0.0) : gv;
                    pg = std::max({pg, std::abs(pu), std::abs(pv)});
                    s.lin_u = !((s.u <= 0.0 && gu > 0.0) || (s.u >= 1.0 && gu < 0.0));
                    s.lin_v = !((s.v <= 0.0 && gv > 0.0) || (s.v >= 1.0 && gv < 0.0));
                }
                else
                {
                    s.lin_u = false;
                    s.lin_v = false;
                }
                s.gu = gu;
                s.gv = gv;
            }

            (void)dummy_projected;
            // Coincident samples share one UV variable: accumulate the shared
            // variable's projected gradient from every member.
            for (auto& group : uv_groups)
            {
                if (group.members.empty()) continue;
                double guc = 0.0, gvc = 0.0;
                bool any_free = false;
                for (int si : group.members)
                {
                    const auto& s = samples[static_cast<size_t>(si)];
                    if (s.fixed_uv) continue;
                    any_free = true;
                    guc += s.gu;
                    gvc += s.gv;
                }
                if (!any_free) continue;
                const double uc = samples[static_cast<size_t>(group.members.front())].u;
                const double vc = samples[static_cast<size_t>(group.members.front())].v;
                const double pu = (uc <= 0.0) ? std::min(guc, 0.0)
                                  : (uc >= 1.0) ? std::max(guc, 0.0) : guc;
                const double pv = (vc <= 0.0) ? std::min(gvc, 0.0)
                                  : (vc >= 1.0) ? std::max(gvc, 0.0) : gvc;
                pg = std::max({pg, std::abs(pu), std::abs(pv)});
                const bool lin_u = !((uc <= 0.0 && guc > 0.0) || (uc >= 1.0 && guc < 0.0));
                const bool lin_v = !((vc <= 0.0 && gvc > 0.0) || (vc >= 1.0 && gvc < 0.0));
                for (int si : group.members)
                {
                    samples[static_cast<size_t>(si)].lin_u = lin_u;
                    samples[static_cast<size_t>(si)].lin_v = lin_v;
                }
            }

            for (int gp = 0; gp < N; ++gp)
            {
                const Vec3 d = P[static_cast<size_t>(gp)] - C0[static_cast<size_t>(gp)];
                E += 0.5 * lam_p * d.squaredNorm();
                if (want_grad)
                {
                    for (int c = 0; c < 3; ++c) (*g)(3 * gp + c) += lam_p * d[c];
                }
            }
            for (int gp = 1; gp < N; ++gp)
            {
                const double av = a[static_cast<size_t>(gp)];
                E += 0.5 * lam_w * av * av;
                if (want_grad) (*g)(3 * N + (gp - 1)) += lam_w * av;
            }
            for (const auto& s : samples)
            {
                if (s.fixed_uv) continue;
                const double du = s.u - s.u0;
                const double dv = s.v - s.v0;
                E += 0.5 * lam_uv * (du * du + dv * dv);
            }

            if (!std::isfinite(E)) return false;
            if (want_grad)
            {
                if (!g->allFinite()) return false;
                for (Eigen::Index i = 0; i < g->size(); ++i)
                {
                    pg = std::max(pg, std::abs((*g)(i)));
                }
                if (projected_gradient != nullptr) *projected_gradient = pg;
            }
            out_energy = E;
            return true;
        }

        // ------------------------------------------------------------------
        // Coupled Gauss-Newton step with per-sample Schur elimination of UV.
        // Full damped system: (J^T J + mu I) delta = -J^T r, regularization
        // residuals included in J.  UV blocks are at most 2x2 and eliminated
        // sample by sample; only the global (<= 4N-1) block is factorized.
        // ------------------------------------------------------------------
        struct StepResult
        {
            VecX dg{};
            std::vector<Vec2> duv{};  // one per UV group
        };

        // Build the damped Gauss-Newton system and solve it.  Each coincident
        // sample group has one local UV block (at most 2x2); these are removed
        // by Schur complement so only the global block (<= 4N-1) is factorized.
        bool BuildAndSolveStep(const std::vector<SampleData>& samples,
                               const std::vector<UVGroup>& groups,
                               const std::vector<Vec3>& P,
                               const std::vector<double>& a,
                               const std::vector<Vec3>& C0,
                               int N,
                               double lam_p, double lam_w, double lam_uv,
                               double mu,
                               StepResult& out)
        {
            const int G = 3 * N + (N - 1);
            MatX H = MatX::Zero(G, G);
            VecX rhs = VecX::Zero(G);

            // Regularization (reference never reset between iterations).
            for (int gp = 0; gp < N; ++gp)
            {
                for (int c = 0; c < 3; ++c)
                {
                    const int gi = 3 * gp + c;
                    H(gi, gi) += lam_p;
                    rhs(gi) -= lam_p * (P[gp][c] - C0[gp][c]);
                }
            }
            for (int gp = 1; gp < N; ++gp)
            {
                const int gi = 3 * N + (gp - 1);
                H(gi, gi) += lam_w;
                rhs(gi) -= lam_w * a[gp];
            }

            // Per sample: the global rows that sample touches, plus the row
            // offset of each local control point's block.
            std::vector<std::vector<int>> rows_of(samples.size());
            std::vector<std::vector<int>> base_of(samples.size());
            for (size_t si = 0; si < samples.size(); ++si)
            {
                const auto& s = samples[si];
                auto& rows = rows_of[si];
                auto& bases = base_of[si];
                for (int li = 0; li < s.geo.nloc; ++li)
                {
                    const int gp = s.geo.gidx[static_cast<size_t>(li)];
                    bases.push_back(static_cast<int>(rows.size()));
                    rows.push_back(3 * gp + 0);
                    rows.push_back(3 * gp + 1);
                    rows.push_back(3 * gp + 2);
                    if (gp >= 1) rows.push_back(3 * N + (gp - 1));
                }
            }

            // Data contribution to the global block.
            for (size_t si = 0; si < samples.size(); ++si)
            {
                const auto& s = samples[si];
                const double sw = s.weight;
                const int nloc = s.geo.nloc;
                for (int li = 0; li < nloc; ++li)
                {
                    const int ga = s.geo.gidx[static_cast<size_t>(li)];
                    const double ka = s.geo.k[static_cast<size_t>(li)];
                    const Vec3 da = P[ga] - s.geo.S;
                    for (int lj = 0; lj < nloc; ++lj)
                    {
                        const int gb = s.geo.gidx[static_cast<size_t>(lj)];
                        const double kb = s.geo.k[static_cast<size_t>(lj)];
                        const double base = sw * ka * kb;
                        const Vec3 db = P[gb] - s.geo.S;
                        for (int c = 0; c < 3; ++c)
                            H(3 * ga + c, 3 * gb + c) += base;
                        if (gb >= 1)
                        {
                            const int wcol = 3 * N + (gb - 1);
                            for (int c = 0; c < 3; ++c) H(3 * ga + c, wcol) += base * db[c];
                        }
                        if (ga >= 1)
                        {
                            const int wrow = 3 * N + (ga - 1);
                            for (int c = 0; c < 3; ++c) H(wrow, 3 * gb + c) += base * da[c];
                            if (gb >= 1)
                                H(wrow, 3 * N + (gb - 1)) += base * da.dot(db);
                        }
                    }
                    for (int c = 0; c < 3; ++c) rhs(3 * ga + c) -= sw * ka * s.r[c];
                    if (ga >= 1) rhs(3 * N + (ga - 1)) -= sw * ka * da.dot(s.r);
                }
            }

            out.duv.assign(groups.size(), Vec2::Zero());

            // Local UV blocks (one per group) and Schur elimination.
            for (size_t gi = 0; gi < groups.size(); ++gi)
            {
                const auto& group = groups[gi];
                if (group.members.empty()) continue;
                const auto& lead = samples[static_cast<size_t>(group.members.front())];
                if (lead.fixed_uv) continue;
                // Data-only local Hessian and gradient (shared variable: the
                // regularization is added exactly once).
                double HuData[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
                double buData[2] = {0.0, 0.0};
                for (int mi : group.members)
                {
                    const auto& s = samples[static_cast<size_t>(mi)];
                    const double sw = s.weight;
                    const Vec3 uvvec[2] = {s.geo.Su, s.geo.Sv};
                    for (int c = 0; c < 2; ++c)
                    {
                        buData[c] += -sw * uvvec[c].dot(s.r);
                        for (int c2 = 0; c2 < 2; ++c2)
                            HuData[c][c2] += sw * uvvec[c].dot(uvvec[c2]);
                    }
                }
                for (int c = 0; c < 2; ++c)
                {
                    const double uv = (c == 0) ? lead.u : lead.v;
                    const double uv0 = (c == 0) ? lead.u0 : lead.v0;
                    buData[c] -= lam_uv * (uv - uv0);
                    HuData[c][c] += lam_uv + mu;
                }
                // Active set: keep a component fixed when it sits on a bound
                // and the Gauss-Newton step would leave the domain.
                bool lin[2];
                lin[0] = lead.lin_u;
                lin[1] = lead.lin_v;
                const double bound_uv[2] = {lead.u, lead.v};
                for (int c = 0; c < 2; ++c)
                {
                    if (!lin[c]) continue;
                    // buData is -grad; the local step follows its sign.  Drop a
                    // component whose step would leave the domain.
                    if (bound_uv[c] <= 0.0 && buData[c] < 0.0) lin[c] = false;
                    else if (bound_uv[c] >= 1.0 && buData[c] > 0.0) lin[c] = false;
                }
                const int k = (lin[0] ? 1 : 0) + (lin[1] ? 1 : 0);
                if (k == 0) continue;
                int comp[2];
                int nk = 0;
                if (lin[0]) comp[nk++] = 0;
                if (lin[1]) comp[nk++] = 1;
                double Hu[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
                double bu[2] = {0.0, 0.0};
                for (int p = 0; p < k; ++p)
                {
                    bu[p] = buData[comp[p]];
                    for (int q = 0; q < k; ++q) Hu[p][q] = HuData[comp[p]][comp[q]];
                }

                double inv[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
                if (k == 1)
                {
                    if (!(std::abs(Hu[0][0]) > 0.0) || !std::isfinite(Hu[0][0])) return false;
                    inv[0][0] = 1.0 / Hu[0][0];
                }
                else
                {
                    const double det = Hu[0][0] * Hu[1][1] - Hu[0][1] * Hu[1][0];
                    if (!(std::abs(det) > 0.0) || !std::isfinite(det)) return false;
                    inv[0][0] = Hu[1][1] / det;
                    inv[0][1] = -Hu[0][1] / det;
                    inv[1][0] = -Hu[1][0] / det;
                    inv[1][1] = Hu[0][0] / det;
                }

                // Each member contributes J_global^T J_uv for its own rows.
                for (int mi : group.members)
                {
                    const auto& s = samples[static_cast<size_t>(mi)];
                    const auto& rows = rows_of[static_cast<size_t>(mi)];
                    const auto& bases = base_of[static_cast<size_t>(mi)];
                    const size_t nrows = rows.size();
                    const double sw = s.weight;
                    const Vec3 uvvec[2] = {s.geo.Su, s.geo.Sv};

                    std::vector<double> hgu(nrows * 2, 0.0);
                    for (int li = 0; li < s.geo.nloc; ++li)
                    {
                        const int gp = s.geo.gidx[static_cast<size_t>(li)];
                        const double kk = s.geo.k[static_cast<size_t>(li)];
                        const Vec3 d = P[gp] - s.geo.S;
                        const int row0 = bases[static_cast<size_t>(li)];
                        for (int p = 0; p < k; ++p)
                        {
                            const Vec3& v = uvvec[comp[p]];
                            for (int c = 0; c < 3; ++c)
                                hgu[static_cast<size_t>(row0 + c) * 2 + p] += sw * kk * v[c];
                            if (gp >= 1)
                                hgu[static_cast<size_t>(row0 + 3) * 2 + p] += sw * kk * d.dot(v);
                        }
                    }
                    std::vector<double> temp(nrows * 2, 0.0);
                    for (size_t i = 0; i < nrows; ++i)
                        for (int p = 0; p < k; ++p)
                        {
                            double val = 0.0;
                            for (int q = 0; q < k; ++q)
                                val += hgu[i * 2 + q] * inv[q][p];
                            temp[i * 2 + p] = val;
                        }
                    for (size_t i = 0; i < nrows; ++i)
                    {
                        for (size_t j = 0; j < nrows; ++j)
                        {
                            double val = 0.0;
                            for (int p = 0; p < k; ++p)
                                val += temp[i * 2 + p] * hgu[j * 2 + p];
                            H(rows[i], rows[j]) -= val;
                        }
                        double rval = 0.0;
                        for (int p = 0; p < k; ++p) rval += temp[i * 2 + p] * bu[p];
                        rhs(rows[i]) -= rval;
                    }
                }
            }

            for (int i = 0; i < G; ++i) H(i, i) += mu;
            if (!SolveDense(H, rhs)) return false;
            out.dg = rhs;

            // Back-substitute the UV steps.
            for (size_t gi = 0; gi < groups.size(); ++gi)
            {
                const auto& group = groups[gi];
                if (group.members.empty()) continue;
                const auto& lead = samples[static_cast<size_t>(group.members.front())];
                if (lead.fixed_uv) continue;
                double HuData[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
                double buData[2] = {0.0, 0.0};
                for (int mi : group.members)
                {
                    const auto& s = samples[static_cast<size_t>(mi)];
                    const double sw = s.weight;
                    const Vec3 uvvec[2] = {s.geo.Su, s.geo.Sv};
                    for (int c = 0; c < 2; ++c)
                    {
                        buData[c] += -sw * uvvec[c].dot(s.r);
                        for (int c2 = 0; c2 < 2; ++c2)
                            HuData[c][c2] += sw * uvvec[c].dot(uvvec[c2]);
                    }
                }
                for (int c = 0; c < 2; ++c)
                {
                    const double uv = (c == 0) ? lead.u : lead.v;
                    const double uv0 = (c == 0) ? lead.u0 : lead.v0;
                    buData[c] -= lam_uv * (uv - uv0);
                    HuData[c][c] += lam_uv + mu;
                }
                bool lin[2];
                lin[0] = lead.lin_u;
                lin[1] = lead.lin_v;
                const double bound_uv[2] = {lead.u, lead.v};
                for (int c = 0; c < 2; ++c)
                {
                    if (!lin[c]) continue;
                    // buData is -grad; the local step follows its sign.  Drop a
                    // component whose step would leave the domain.
                    if (bound_uv[c] <= 0.0 && buData[c] < 0.0) lin[c] = false;
                    else if (bound_uv[c] >= 1.0 && buData[c] > 0.0) lin[c] = false;
                }
                const int k = (lin[0] ? 1 : 0) + (lin[1] ? 1 : 0);
                if (k == 0) continue;
                int comp[2];
                int nk = 0;
                if (lin[0]) comp[nk++] = 0;
                if (lin[1]) comp[nk++] = 1;
                double Hu[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
                double bu[2] = {0.0, 0.0};
                for (int p = 0; p < k; ++p)
                {
                    bu[p] = buData[comp[p]];
                    for (int q = 0; q < k; ++q) Hu[p][q] = HuData[comp[p]][comp[q]];
                }

                double t[2] = {bu[0], bu[1]};
                for (int mi : group.members)
                {
                    const auto& s = samples[static_cast<size_t>(mi)];
                    const double sw = s.weight;
                    const Vec3 uvvec[2] = {s.geo.Su, s.geo.Sv};
                    for (int li = 0; li < s.geo.nloc; ++li)
                    {
                        const int gp = s.geo.gidx[static_cast<size_t>(li)];
                        const double kk = s.geo.k[static_cast<size_t>(li)];
                        const Vec3 d = P[gp] - s.geo.S;
                        for (int p = 0; p < k; ++p)
                        {
                            const Vec3& v = uvvec[comp[p]];
                            double h = 0.0;
                            for (int c = 0; c < 3; ++c) h += sw * kk * v[c] * out.dg(3 * gp + c);
                            if (gp >= 1) h += sw * kk * d.dot(v) * out.dg(3 * N + (gp - 1));
                            t[p] -= h;
                        }
                    }
                }

                Vec2 uvstep = Vec2::Zero();
                if (k == 1)
                {
                    uvstep[comp[0]] = t[0] / Hu[0][0];
                }
                else
                {
                    const double det = Hu[0][0] * Hu[1][1] - Hu[0][1] * Hu[1][0];
                    if (!(std::abs(det) > 0.0) || !std::isfinite(det)) return false;
                    const double i00 = Hu[1][1] / det, i01 = -Hu[0][1] / det;
                    const double i10 = -Hu[1][0] / det, i11 = Hu[0][0] / det;
                    uvstep[comp[0]] = i00 * t[0] + i01 * t[1];
                    uvstep[comp[1]] = i10 * t[0] + i11 * t[1];
                }
                if (!uvstep.allFinite()) return false;
                out.duv[gi] = uvstep;
            }
            return out.dg.allFinite();
        }

        inline double ClampUnit(double v)
        {
            return std::min(1.0, std::max(0.0, v));
        }
    }

    SurfaceFitResult FitSurfaceSamples(const Surface& initial,
                                       const std::vector<SurfaceFitSample>& samples,
                                       const SurfaceFitOptions& options)
    {
        // ------------------------------------------------------------------
        // Validation, before the legacy evaluator can assert.
        // ------------------------------------------------------------------
        const int du = initial.DegreeU;
        const int dv = initial.DegreeV;
        if ((du != 2 && du != 3) || (dv != 2 && dv != 3))
        {
            throw std::invalid_argument("FitSurfaceSamples: degrees must be 2 or 3.");
        }
        auto clamped = [](const KnotVector& kv, int degree) -> bool
        {
            const auto& vals = kv.Values();
            const int m = static_cast<int>(vals.size());
            if (m != 2 * (degree + 1)) return false;
            for (int i = 0; i < m; ++i)
            {
                if (!std::isfinite(vals[static_cast<size_t>(i)])) return false;
            }
            for (int i = 0; i <= degree; ++i)
            {
                if (vals[static_cast<size_t>(i)] != 0.0) return false;
                if (vals[static_cast<size_t>(m - 1 - i)] != 1.0) return false;
            }
            return true;
        };
        if (!initial.KnotsU.IsValid() || !initial.KnotsV.IsValid() ||
            !clamped(initial.KnotsU, du) || !clamped(initial.KnotsV, dv))
        {
            throw std::invalid_argument("FitSurfaceSamples: knots must be valid and clamped.");
        }
        const int nu = initial.ControlPoints.UCount;
        const int nv = initial.ControlPoints.VCount;
        if (nu != du + 1 || nv != dv + 1 || nu <= 0 || nv <= 0)
        {
            throw std::invalid_argument(
                "FitSurfaceSamples: surface must be a clamped Bezier patch with no interior knots.");
        }
        const int N = nu * nv;
        if (static_cast<int>(initial.ControlPoints.Values.size()) != N)
        {
            throw std::invalid_argument("FitSurfaceSamples: invalid control point grid.");
        }
        for (const auto& cp : initial.ControlPoints.Values)
        {
            if (!cp.allFinite())
            {
                throw std::invalid_argument("FitSurfaceSamples: non-finite control point.");
            }
            const double w = cp.w();
            if (!(w > 0.0) || !std::isfinite(w))
            {
                throw std::invalid_argument("FitSurfaceSamples: control point weight must be positive.");
            }
            if (w < 0.1 || w > 10.0)
            {
                throw std::invalid_argument("FitSurfaceSamples: control point weight outside [0.1, 10].");
            }
            if (cp.head<3>().cwiseAbs().maxCoeff() > 10.0)
            {
                throw std::invalid_argument("FitSurfaceSamples: control coordinate outside [-10, 10].");
            }
        }
        if (samples.empty() || samples.size() > 2048)
        {
            throw std::invalid_argument("FitSurfaceSamples: sample count must lie in [1, 2048].");
        }
        for (const auto& s : samples)
        {
            if (!s.target.allFinite() || s.target.cwiseAbs().maxCoeff() > 10.0)
            {
                throw std::invalid_argument(
                    "FitSurfaceSamples: target coordinate is non-finite or outside [-10, 10].");
            }
            if (!std::isfinite(s.uv[0]) || !std::isfinite(s.uv[1]) ||
                s.uv[0] < 0.0 || s.uv[0] > 1.0 || s.uv[1] < 0.0 || s.uv[1] > 1.0)
            {
                throw std::invalid_argument("FitSurfaceSamples: initial uv must lie in [0, 1].");
            }
            if (!std::isfinite(s.weight) || s.weight < 1e-6 || s.weight > 1e6)
            {
                throw std::invalid_argument("FitSurfaceSamples: sample weight outside [1e-6, 1e6].");
            }
        }
        const auto valid_lambda = [](double v) {
            return std::isfinite(v) && v >= 1e-10 && v <= 1e2;
        };
        if (!valid_lambda(options.lambda_positions) ||
            !valid_lambda(options.lambda_weights) ||
            !valid_lambda(options.lambda_parameters))
        {
            throw std::invalid_argument("FitSurfaceSamples: lambda values must lie in [1e-10, 1e2].");
        }
        if (!std::isfinite(options.gradient_tolerance) ||
            options.gradient_tolerance < 1e-10 || options.gradient_tolerance > 1e-3)
        {
            throw std::invalid_argument("FitSurfaceSamples: gradient_tolerance outside [1e-10, 1e-3].");
        }
        if (!std::isfinite(options.initial_damping) ||
            options.initial_damping < 1e-10 || options.initial_damping > 1e6)
        {
            throw std::invalid_argument("FitSurfaceSamples: initial_damping outside [1e-10, 1e6].");
        }
        if (options.max_iterations > 200)
        {
            throw std::invalid_argument("FitSurfaceSamples: max_iterations must be <= 200.");
        }

        const double lam_p = options.lambda_positions;
        const double lam_w = options.lambda_weights;
        const double lam_uv = options.lambda_parameters;
        const double tol = options.gradient_tolerance;
        const int G = 3 * N + (N - 1);

        // ------------------------------------------------------------------
        // Initial state (all reads from `initial`; it is never modified).
        // ------------------------------------------------------------------
        SurfaceFitResult result;
        result.surface = initial;
        result.parameters.resize(samples.size());

        std::vector<Vec3> C0(static_cast<size_t>(N));
        std::vector<double> w0(static_cast<size_t>(N));
        for (int gp = 0; gp < N; ++gp)
        {
            const Vec4& cp = initial.ControlPoints.Values[static_cast<size_t>(gp)];
            C0[static_cast<size_t>(gp)] = cp.head<3>();
            w0[static_cast<size_t>(gp)] = cp.w();
        }

        VecX x = VecX::Zero(G);  // control deltas + log-weight offsets
        std::vector<Vec3> P(static_cast<size_t>(N));
        std::vector<double> wcur(static_cast<size_t>(N));
        std::vector<double> a(static_cast<size_t>(N), 0.0);

        auto apply_x = [&](const VecX& xx, std::vector<Vec3>& PP,
                           std::vector<double>& WW, std::vector<double>& aa) -> bool
        {
            aa[0] = 0.0;
            for (int gp = 0; gp < N; ++gp)
            {
                PP[static_cast<size_t>(gp)] = C0[static_cast<size_t>(gp)] +
                    Vec3(xx(3 * gp), xx(3 * gp + 1), xx(3 * gp + 2));
                if (!PP[static_cast<size_t>(gp)].allFinite()) return false;
                if (gp >= 1) aa[static_cast<size_t>(gp)] = xx(3 * N + (gp - 1));
                if (!std::isfinite(aa[static_cast<size_t>(gp)])) return false;
                const double ww = w0[static_cast<size_t>(gp)] * std::exp(aa[static_cast<size_t>(gp)]);
                if (!(ww > 0.0) || !std::isfinite(ww)) return false;
                WW[static_cast<size_t>(gp)] = ww;
            }
            return true;
        };

        std::vector<SampleData> state(samples.size());
        for (size_t j = 0; j < samples.size(); ++j)
        {
            SampleData& s = state[j];
            s.fixed_uv = samples[j].fixed_uv;
            s.weight = samples[j].weight;
            s.target = samples[j].target;
            s.u = s.u0 = samples[j].uv[0];
            s.v = s.v0 = samples[j].uv[1];
            result.parameters[j] = {s.u, s.v};
        }

        // Build coincident-sample groups: identical samples (same target,
        // residual weight and initial UV, both fixed or both free) share one
        // UV variable so they cannot drift apart.
        std::vector<UVGroup> groups;
        std::vector<int> group_of(samples.size(), -1);
        for (size_t j = 0; j < samples.size(); ++j)
        {
            if (group_of[j] >= 0) continue;
            UVGroup g;
            g.members.push_back(static_cast<int>(j));
            g.u = state[j].u;
            g.v = state[j].v;
            group_of[j] = static_cast<int>(groups.size());
            for (size_t k = j + 1; k < samples.size(); ++k)
            {
                if (group_of[k] >= 0) continue;
                if (samples[k].fixed_uv != samples[j].fixed_uv) continue;
                if (samples[k].weight != samples[j].weight) continue;
                if ((samples[k].target - samples[j].target).squaredNorm() != 0.0) continue;
                if (samples[k].uv[0] != samples[j].uv[0] ||
                    samples[k].uv[1] != samples[j].uv[1]) continue;
                group_of[k] = static_cast<int>(groups.size());
                g.members.push_back(static_cast<int>(k));
            }
            groups.push_back(std::move(g));
        }

        if (!apply_x(x, P, wcur, a) || !PrepareAll(result.surface, P, wcur, state))
        {
            // The (validated) initial surface should always evaluate; if it
            // does not, refuse to publish NaN.
            throw std::invalid_argument("FitSurfaceSamples: initial surface is not finite.");
        }

        double energy = 0.0;
        double pg = 0.0;
        VecX grad = VecX::Zero(G);
        const bool have_initial = EvaluateObjective(state, P, a, C0, N, lam_p, lam_w,
                                                    lam_uv, true, groups, &grad, &pg, energy);
        if (!have_initial)
        {
            throw std::invalid_argument("FitSurfaceSamples: initial objective is not finite.");
        }

        auto count_free_uv = [&]() -> size_t
        {
            size_t n = 0;
            for (const auto& g : groups)
            {
                if (g.members.empty()) continue;
                const auto& lead = state[static_cast<size_t>(g.members.front())];
                if (lead.fixed_uv) continue;
                n += (lead.lin_u ? 1u : 0u) + (lead.lin_v ? 1u : 0u);
            }
            return n;
        };

        result.history.push_back({energy, pg, options.initial_damping,
                                  static_cast<size_t>(G), count_free_uv()});

        auto finalize = [&](FitStatus status) -> SurfaceFitResult
        {
            result.status = status;
            for (size_t j = 0; j < state.size(); ++j)
            {
                result.parameters[j] = {state[j].u, state[j].v};
            }
            return result;
        };

        if (pg <= tol)
        {
            return finalize(FitStatus::Converged);
        }
        if (options.max_iterations == 0)
        {
            return finalize(FitStatus::IterationLimit);
        }

        // ------------------------------------------------------------------
        // Optimization loop.
        // ------------------------------------------------------------------
        double mu = options.initial_damping;
        constexpr int max_backtracks = 8;
        constexpr int max_damping_steps = 24;

        size_t accepted_count = 0;
        while (accepted_count < options.max_iterations)
        {
            bool accepted = false;
            double accepted_mu = mu;

            for (int damping_step = 0; damping_step < max_damping_steps && !accepted; ++damping_step)
            {
                StepResult step;
                if (!BuildAndSolveStep(state, groups, P, a, C0, N, lam_p, lam_w,
                                       lam_uv, mu, step))
                {
                    mu *= 10.0;
                    if (mu > 1e18) break;
                    continue;
                }

                // Full feasible step: limit alpha so every linearized UV stays
                // inside [0,1] (constraint elimination, not post-hoc clamping).
                double alpha = 1.0;
                for (size_t gi = 0; gi < groups.size(); ++gi)
                {
                    const auto& g = groups[gi];
                    if (g.members.empty()) continue;
                    const auto& lead = state[static_cast<size_t>(g.members.front())];
                    if (lead.fixed_uv) continue;
                    const double du_step = step.duv[gi][0];
                    const double dv_step = step.duv[gi][1];
                    if (lead.lin_u && du_step > 0.0) alpha = std::min(alpha, (1.0 - lead.u) / du_step);
                    if (lead.lin_u && du_step < 0.0) alpha = std::min(alpha, (0.0 - lead.u) / du_step);
                    if (lead.lin_v && dv_step > 0.0) alpha = std::min(alpha, (1.0 - lead.v) / dv_step);
                    if (lead.lin_v && dv_step < 0.0) alpha = std::min(alpha, (0.0 - lead.v) / dv_step);
                }
                if (!(alpha > 0.0)) alpha = 0.0;
                alpha = std::min(alpha, 1.0);

                auto restore_uv = [&]() {
                    for (size_t si = 0; si < state.size(); ++si)
                    {
                        state[si].u = result.parameters[si][0];
                        state[si].v = result.parameters[si][1];
                    }
                };
                auto apply_trial_uv = [&](double a) -> bool {
                    for (size_t gi = 0; gi < groups.size(); ++gi)
                    {
                        const auto& g = groups[gi];
                        if (g.members.empty()) continue;
                        const auto& lead = state[static_cast<size_t>(g.members.front())];
                        if (lead.fixed_uv) continue;
                        const double un = lead.u + a * step.duv[gi][0];
                        const double vn = lead.v + a * step.duv[gi][1];
                        if (!std::isfinite(un) || !std::isfinite(vn) ||
                            un < -1e-12 || un > 1.0 + 1e-12 ||
                            vn < -1e-12 || vn > 1.0 + 1e-12)
                        {
                            return false;
                        }
                        const double cu = ClampUnit(un);
                        const double cv = ClampUnit(vn);
                        for (int mi : g.members)
                        {
                            state[static_cast<size_t>(mi)].u = cu;
                            state[static_cast<size_t>(mi)].v = cv;
                        }
                    }
                    return true;
                };

                for (int bt = 0; bt <= max_backtracks; ++bt)
                {
                    VecX x_trial = x + alpha * step.dg;
                    std::vector<Vec3> P_trial(static_cast<size_t>(N));
                    std::vector<double> w_trial(static_cast<size_t>(N));
                    std::vector<double> a_trial(static_cast<size_t>(N), 0.0);
                    if (!apply_x(x_trial, P_trial, w_trial, a_trial) || !apply_trial_uv(alpha))
                    {
                        restore_uv();
                        alpha *= 0.5;
                        continue;
                    }
                    double trial_energy = 0.0;
                    if (!PrepareAll(result.surface, P_trial, w_trial, state) ||
                        !EvaluateObjective(state, P_trial, a_trial, C0, N, lam_p, lam_w,
                                           lam_uv, false, groups, nullptr, nullptr, trial_energy))
                    {
                        restore_uv();
                        alpha *= 0.5;
                        continue;
                    }
                    if (trial_energy < energy)
                    {
                        // Accept: commit state, geometry and UVs.
                        x = x_trial;
                        P = std::move(P_trial);
                        wcur = std::move(w_trial);
                        a = std::move(a_trial);
                        for (int gp = 0; gp < N; ++gp)
                        {
                            Vec4& cp = result.surface.ControlPoints.Values[static_cast<size_t>(gp)];
                            cp.x() = P[static_cast<size_t>(gp)].x();
                            cp.y() = P[static_cast<size_t>(gp)].y();
                            cp.z() = P[static_cast<size_t>(gp)].z();
                            cp.w() = wcur[static_cast<size_t>(gp)];
                        }
                        energy = trial_energy;
                        accepted_mu = mu;
                        accepted = true;
                        break;
                    }
                    restore_uv();
                    alpha *= 0.5;
                }

                if (!accepted)
                {
                    mu *= 10.0;
                    if (mu > 1e18) break;
                }
            }

            if (!accepted)
            {
                return finalize(FitStatus::NoProgress);
            }

            // Recompute gradient / projected gradient at the accepted state.
            if (!PrepareAll(result.surface, P, wcur, state))
            {
                return finalize(FitStatus::NoProgress);
            }
            if (!EvaluateObjective(state, P, a, C0, N, lam_p, lam_w, lam_uv,
                                   true, groups, &grad, &pg, energy))
            {
                return finalize(FitStatus::NoProgress);
            }
            for (size_t j = 0; j < state.size(); ++j)
            {
                result.parameters[j] = {state[j].u, state[j].v};
            }
            result.history.push_back({energy, pg, accepted_mu,
                                      static_cast<size_t>(G), count_free_uv()});
            ++accepted_count;

            if (pg <= tol)
            {
                return finalize(FitStatus::Converged);
            }

            // Relax damping after a successful step.
            mu = std::max(1e-14, accepted_mu * 0.25);
        }

        return finalize(FitStatus::IterationLimit);
    }
}
