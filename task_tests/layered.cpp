// Task tests for the finite-angle layered BSDF.
//
// Three groups are registered:
//   operators - discrete-ordinate boundary value model and layer algebra,
//               checked against an independent block-tridiagonal solver
//   sampling  - ring selection, projected within-ring sampling, PDF
//               consistency, black rows and grazing angles
//   transport - Material/Scene/Interaction/PathTracer integration, including
//               area-light NEE and BSDF-hit-light evaluation, multiple
//               coating reflections, occlusion and legacy material behavior
//
// The file defines no main(): task_support/driver.c provides the runner.

#include "task_support/check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <glm/glm.hpp>
#include <glm/gtx/component_wise.hpp>

#include "source/material/layered.hpp"
#include "source/material/material.hpp"
#include "source/scene/scene.hpp"
#include "source/ray/ray.hpp"
#include "source/ray/interaction.hpp"
#include "source/integrator/path-tracer/path-tracer.hpp"
#include "source/sampling/sampler.hpp"
#include "source/common/coordinate-system.hpp"
#include "source/surface/surface.hpp"

namespace
{
    constexpr double PI = 3.14159265358979323846;

    bool near(double a, double b, double eps)
    {
        return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= eps;
    }

    bool finite3(const glm::dvec3& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    // ------------------------------------------------------------------
    // Independent reference solver.
    //
    // Depth-axis block-tridiagonal finite-difference solution of the same
    // boundary value problem. It deliberately shares no algorithm with the
    // production layer operator (no matrix exponential, invariant embedding
    // or adding-doubling). One-sided first-order differences are used at the
    // terminals and centered differences inside; three strictly nested grids
    // are combined with Richardson extrapolation.
    // ------------------------------------------------------------------
    namespace ref_solver
    {
        using Mat = std::vector<std::vector<double>>;

        Mat mat(size_t n, size_t m) { return Mat(n, std::vector<double>(m, 0.0)); }

        Mat invert(Mat A)
        {
            size_t n = A.size();
            Mat I = mat(n, n);
            for (size_t i = 0; i < n; ++i) I[i][i] = 1.0;
            for (size_t col = 0; col < n; ++col)
            {
                size_t piv = col;
                for (size_t r = col + 1; r < n; ++r)
                    if (std::abs(A[r][col]) > std::abs(A[piv][col])) piv = r;
                std::swap(A[piv], A[col]);
                std::swap(I[piv], I[col]);
                double d = A[col][col];
                for (size_t j = 0; j < n; ++j) { A[col][j] /= d; I[col][j] /= d; }
                for (size_t r = 0; r < n; ++r) if (r != col)
                {
                    double f = A[r][col];
                    for (size_t j = 0; j < n; ++j)
                    {
                        A[r][j] -= f * A[col][j];
                        I[r][j] -= f * I[col][j];
                    }
                }
            }
            return I;
        }

        Mat mul(const Mat& A, const Mat& B)
        {
            Mat C = mat(A.size(), B[0].size());
            for (size_t i = 0; i < A.size(); ++i)
                for (size_t k = 0; k < B.size(); ++k)
                    for (size_t j = 0; j < B[0].size(); ++j) C[i][j] += A[i][k] * B[k][j];
            return C;
        }

        Mat addm(const Mat& A, const Mat& B)
        {
            Mat C = mat(A.size(), A[0].size());
            for (size_t i = 0; i < A.size(); ++i)
                for (size_t j = 0; j < A[0].size(); ++j) C[i][j] = A[i][j] + B[i][j];
            return C;
        }

        Mat subm(const Mat& A, const Mat& B)
        {
            Mat C = mat(A.size(), A[0].size());
            for (size_t i = 0; i < A.size(); ++i)
                for (size_t j = 0; j < A[0].size(); ++j) C[i][j] = A[i][j] - B[i][j];
            return C;
        }

        Mat negm(Mat A)
        {
            for (auto& r : A) for (double& v : r) v = -v;
            return A;
        }

        Mat reflection(const std::vector<OpticalLayer>& layers, const glm::dvec3& sub,
                       size_t N, int channel, size_t divisor)
        {
            std::vector<double> mu(N), Q(N);
            for (size_t j = 0; j < N; ++j)
            {
                mu[j] = (static_cast<double>(j) + 0.5) / static_cast<double>(N);
                Q[j] = 2.0 * PI * mu[j] / static_cast<double>(N);
            }
            const double h_target = 0.02 / static_cast<double>(N);

            std::vector<double> h, a;
            for (const auto& l : layers)
            {
                if (l.tau == 0.0) continue;
                size_t M0 = std::max<size_t>(1, static_cast<size_t>(std::ceil(l.tau / h_target)));
                size_t M = M0 * divisor;
                double hh = l.tau / static_cast<double>(M);
                for (size_t k = 0; k < M; ++k) { h.push_back(hh); a.push_back(l.albedo[channel]); }
            }
            size_t K = h.size();
            size_t m = 2 * N;

            if (K == 0)
            {
                Mat R = mat(N, N);
                for (size_t i = 0; i < N; ++i)
                    for (size_t j = 0; j < N; ++j) R[i][j] = sub[channel] * Q[j] / PI;
                return R;
            }

            std::vector<Mat> P(K + 1), q(K + 1);
            // Top terminal: downward incidence Dirichlet, upward forward difference.
            {
                Mat D0 = mat(m, m), B0 = mat(m, m), r0 = mat(m, N);
                for (size_t s = 0; s < N; ++s)
                {
                    r0[N + s][s] = 1.0;
                    D0[N + s][N + s] = 1.0;
                    double c = a[0] / (2.0 * static_cast<double>(N));
                    B0[s][s] = -mu[s] / h[0];
                    D0[s][s] = mu[s] / h[0] + 1.0;
                    for (size_t j = 0; j < m; ++j) D0[s][j] -= c;
                }
                Mat Di = invert(D0);
                P[0] = negm(mul(Di, B0));
                q[0] = mul(Di, r0);
            }
            // Interior nodes: centered differences with signed ordinates.
            for (size_t k = 1; k < K; ++k)
            {
                double hsum = h[k - 1] + h[k];
                double c = a[k] / (2.0 * static_cast<double>(N));
                Mat A = mat(m, m), D = mat(m, m), B = mat(m, m), r = mat(m, N);
                for (size_t s = 0; s < N; ++s)
                {
                    A[s][s] = mu[s] / hsum;
                    B[s][s] = -mu[s] / hsum;
                    A[N + s][N + s] = -mu[s] / hsum;
                    B[N + s][N + s] = mu[s] / hsum;
                    D[s][s] = 1.0;
                    D[N + s][N + s] = 1.0;
                    for (size_t j = 0; j < m; ++j) { D[s][j] -= c; D[N + s][j] -= c; }
                }
                Mat M = addm(D, mul(A, P[k - 1]));
                Mat Mi = invert(M);
                P[k] = negm(mul(Mi, B));
                q[k] = mul(Mi, subm(r, mul(A, q[k - 1])));
            }
            // Bottom terminal: Lambert substrate plus backward difference.
            {
                Mat D = mat(m, m), A = mat(m, m), r = mat(m, N);
                for (size_t s = 0; s < N; ++s)
                {
                    D[s][s] = 1.0;
                    for (size_t j = 0; j < N; ++j) D[s][N + j] = -sub[channel] * Q[j] / PI;
                }
                double hh = h[K - 1];
                double c = a[K - 1] / (2.0 * static_cast<double>(N));
                for (size_t s = 0; s < N; ++s)
                {
                    size_t row = N + s;
                    A[row][row] = -mu[s] / hh;
                    D[row][row] = mu[s] / hh + 1.0;
                    for (size_t j = 0; j < m; ++j) D[row][j] -= c;
                }
                Mat M = addm(D, mul(A, P[K - 1]));
                q[K] = mul(invert(M), negm(mul(A, q[K - 1])));
            }
            std::vector<Mat> u(K + 1);
            u[K] = q[K];
            for (size_t k = K; k-- > 0; ) u[k] = addm(q[k], mul(P[k], u[k + 1]));

            Mat R = mat(N, N);
            for (size_t i = 0; i < N; ++i)
                for (size_t p = 0; p < N; ++p) R[i][p] = u[0][i][p];
            return R;
        }

        // Three nested grids cancel the leading grid error terms.
        Mat richardson(const std::vector<OpticalLayer>& layers, const glm::dvec3& sub,
                       size_t N, int channel)
        {
            Mat r1 = reflection(layers, sub, N, channel, 1);
            Mat r2 = reflection(layers, sub, N, channel, 2);
            Mat r4 = reflection(layers, sub, N, channel, 4);
            Mat A = subm(addm(r2, r2), r1);
            Mat B = subm(addm(r4, r4), r2);
            Mat R = mat(N, N);
            for (size_t i = 0; i < N; ++i)
                for (size_t j = 0; j < N; ++j)
                    R[i][j] = (4.0 * B[i][j] - A[i][j]) / 3.0;
            return R;
        }
    }

    using ref_solver::mat;

    double maxAbsDiff(const LayerOp::Operator& op, const ref_solver::Mat& ref,
                      size_t N, int channel)
    {
        double e = 0.0;
        for (size_t i = 0; i < N; ++i)
            for (size_t j = 0; j < N; ++j)
                e = std::max(e, std::abs(op.R(i, j)[channel] - ref[i][j]));
        return e;
    }

    // Monte Carlo mean and standard error.
    struct Moments { double mean = 0.0, sem = 0.0; };
}

// ==================================================================
// operators group
// ==================================================================

static int quadrature_and_substrate()
{
    const size_t N = 8;
    LayerOp::Quadrature q(N);
    for (size_t j = 0; j < N; ++j)
    {
        double expect_mu = (static_cast<double>(j) + 0.5) / static_cast<double>(N);
        TASK_CHECK(near(q.mu[j], expect_mu, 1e-15));
        TASK_CHECK(near(q.Q[j], 2.0 * PI * q.mu[j] / static_cast<double>(N), 1e-15));
    }

    glm::dvec3 substrate(0.3, 0.5, 0.7);
    auto sub = LayerOp::substrateOperator(substrate, q);
    for (size_t i = 0; i < N; ++i)
        for (size_t j = 0; j < N; ++j)
            for (int c = 0; c < 3; ++c)
                TASK_CHECK(near(sub.R(i, j)[c], substrate[c] * q.Q[j] / PI, 1e-15));

    // Zero layers must be exactly the closed Lambert substrate.
    LayeredBSDF none(std::vector<OpticalLayer>{}, substrate, N);
    for (size_t j = 0; j < N; ++j)
    {
        glm::dvec3 albedo = none.directionalAlbedo(j);
        for (int c = 0; c < 3; ++c) TASK_CHECK(near(albedo[c], substrate[c], 1e-14));
    }
    return 0;
}

static int pure_absorption_and_double_pass()
{
    const size_t N = 10;
    LayerOp::Quadrature q(N);
    const double tau = 2.5;

    auto slab = LayerOp::slabOperator(OpticalLayer(tau, glm::dvec3(0.0)), q);
    for (size_t i = 0; i < N; ++i)
        for (size_t j = 0; j < N; ++j)
        {
            // No scattering means no reflection and diagonal Beer transmission.
            TASK_CHECK(slab.R(i, j).x == 0.0);
            double expect_T = (i == j) ? std::exp(-tau / q.mu[j]) : 0.0;
            TASK_CHECK(near(slab.T(i, j).x, expect_T, 1e-13));
        }

    // Over a Lambert substrate the substrate term survives a double pass.
    glm::dvec3 s(0.5);
    auto stack = LayerOp::solveStack(
        std::vector<OpticalLayer>{OpticalLayer(tau, glm::dvec3(0.0))}, s, q);
    for (size_t i = 0; i < N; ++i)
        for (size_t j = 0; j < N; ++j)
        {
            double expect = std::exp(-tau / q.mu[i]) * (0.5 * q.Q[j] / PI) * std::exp(-tau / q.mu[j]);
            TASK_CHECK(near(stack.R(i, j).x, expect, 2e-8));
        }
    return 0;
}

static int reference_agreement_and_physical_properties()
{
    struct Cfg { std::vector<OpticalLayer> layers; glm::dvec3 substrate; };
    std::vector<Cfg> configs = {
        // Different layer orders and colored albedos.
        {std::vector<OpticalLayer>{OpticalLayer(1.3, glm::dvec3(0.8, 0.4, 0.2)),
                                   OpticalLayer(0.7, glm::dvec3(0.3, 0.9, 0.5))},
         glm::dvec3(0.6, 0.2, 0.7)},
        {std::vector<OpticalLayer>{OpticalLayer(0.7, glm::dvec3(0.3, 0.9, 0.5)),
                                   OpticalLayer(1.3, glm::dvec3(0.8, 0.4, 0.2))},
         glm::dvec3(0.6, 0.2, 0.7)},
        // Strong absorption.
        {std::vector<OpticalLayer>{OpticalLayer(4.0, glm::dvec3(0.05))}, glm::dvec3(0.3)},
        // Thick conservative scattering over a black and a white substrate.
        {std::vector<OpticalLayer>{OpticalLayer(12.0, glm::dvec3(1.0))}, glm::dvec3(0.0)},
        {std::vector<OpticalLayer>{OpticalLayer(8.0, glm::dvec3(1.0))}, glm::dvec3(1.0)},
        // Three mixed layers.
        {std::vector<OpticalLayer>{OpticalLayer(0.2, glm::dvec3(0.1, 0.5, 0.9)),
                                   OpticalLayer(2.5, glm::dvec3(0.7, 0.2, 0.4)),
                                   OpticalLayer(1.1, glm::dvec3(0.6))},
         glm::dvec3(0.8, 0.8, 0.2)},
    };

    double worst = 0.0;
    for (size_t N : {size_t(4), size_t(8), size_t(12)})
    {
        LayerOp::Quadrature q(N);
        for (const auto& cfg : configs)
        {
            auto op = LayerOp::solveStack(cfg.layers, cfg.substrate, q);
            for (int c = 0; c < 3; ++c)
            {
                auto ref = ref_solver::richardson(cfg.layers, cfg.substrate, N, c);
                double e = maxAbsDiff(op, ref, N, c);
                worst = std::max(worst, e);
                TASK_CHECK(e <= 2e-8);

                // Reciprocity of the effective BRDF: R[i,j]/Q_j == R[j,i]/Q_i.
                for (size_t i = 0; i < N; ++i)
                    for (size_t j = 0; j < N; ++j)
                    {
                        TASK_CHECK(near(op.R(i, j)[c] / q.Q[j],
                                        op.R(j, i)[c] / q.Q[i], 1e-11));
                        TASK_CHECK(op.R(i, j)[c] >= -1e-12);
                    }
            }

            // Directional hemispherical reflectance stays within [0, 1].
            for (size_t i = 0; i < N; ++i)
            {
                glm::dvec3 albedo(0.0);
                for (size_t j = 0; j < N; ++j) albedo += op.R(i, j);
                for (int c = 0; c < 3; ++c)
                {
                    TASK_CHECK(albedo[c] >= -1e-10 && albedo[c] <= 1.0 + 1e-10);
                }
            }
        }
    }

    // Conservative stack over a white Lambert substrate is a perfect reflector.
    {
        LayerOp::Quadrature q(10);
        auto op = LayerOp::solveStack(
            std::vector<OpticalLayer>{OpticalLayer(6.0, glm::dvec3(1.0)),
                                      OpticalLayer(3.0, glm::dvec3(1.0))},
            glm::dvec3(1.0), q);
        for (size_t i = 0; i < 10; ++i)
        {
            double albedo = 0.0;
            for (size_t j = 0; j < 10; ++j) albedo += op.R(i, j).x;
            TASK_CHECK(near(albedo, 1.0, 1e-10));
        }
    }
    std::printf("  [operators] independent BVP reference worst error: %.3e\n", worst);
    return 0;
}

static int splitting_invariance()
{
    const size_t N = 10;
    LayerOp::Quadrature q(N);

    auto single = LayerOp::solveStack(
        std::vector<OpticalLayer>{OpticalLayer(2.0, glm::dvec3(0.7, 0.4, 0.2))},
        glm::dvec3(0.3), q);
    auto split = LayerOp::solveStack(
        std::vector<OpticalLayer>{OpticalLayer(0.6, glm::dvec3(0.7, 0.4, 0.2)),
                                  OpticalLayer(1.4, glm::dvec3(0.7, 0.4, 0.2))},
        glm::dvec3(0.3), q);
    // A zero-thickness split must also be a no-op.
    auto zero_split = LayerOp::solveStack(
        std::vector<OpticalLayer>{OpticalLayer(0.0, glm::dvec3(0.7, 0.4, 0.2)),
                                  OpticalLayer(2.0, glm::dvec3(0.7, 0.4, 0.2))},
        glm::dvec3(0.3), q);

    for (size_t i = 0; i < N; ++i)
        for (size_t j = 0; j < N; ++j)
            for (int c = 0; c < 3; ++c)
            {
                TASK_CHECK(near(single.R(i, j)[c], split.R(i, j)[c], 2e-8));
                TASK_CHECK(near(single.R(i, j)[c], zero_split.R(i, j)[c], 2e-8));
            }
    return 0;
}

static int invalid_configurations()
{
    int caught = 0;
    auto expect_throw = [&](std::vector<OpticalLayer> layers, glm::dvec3 sub, size_t N)
    {
        try { LayeredBSDF b(layers, sub, N); (void)b; }
        catch (const std::invalid_argument&) { ++caught; }
    };

    expect_throw({}, glm::dvec3(0.5), 1);
    expect_throw({}, glm::dvec3(0.5), 25);
    expect_throw({OpticalLayer(81.0, glm::dvec3(0.5))}, glm::dvec3(0.5), 4);
    expect_throw({OpticalLayer(40.0, glm::dvec3(0.5)), OpticalLayer(41.0, glm::dvec3(0.5))},
                 glm::dvec3(0.5), 4);
    expect_throw({OpticalLayer(1.0, glm::dvec3(1.5))}, glm::dvec3(0.5), 4);
    expect_throw({OpticalLayer(1.0, glm::dvec3(0.5))}, glm::dvec3(-0.1), 4);
    expect_throw({OpticalLayer(-1.0, glm::dvec3(0.5))}, glm::dvec3(0.5), 4);
    std::vector<OpticalLayer> too_many(17, OpticalLayer(0.1, glm::dvec3(0.5)));
    expect_throw(too_many, glm::dvec3(0.5), 4);

    TASK_CHECK(caught == 8);
    return 0;
}

// ==================================================================
// sampling group
// ==================================================================

static int lambert_sampling_and_black_rows()
{
    LayeredBSDF b(std::vector<OpticalLayer>{}, glm::dvec3(0.25), 4);

    double pdf;
    glm::dvec3 f = b.evaluate(glm::dvec3(0, 0, 1), glm::dvec3(0, 0, 1), pdf);
    TASK_CHECK(near(pdf, 1.0 / PI, 1e-14));
    for (int c = 0; c < 3; ++c) TASK_CHECK(near(f[c], 0.25 / PI, 1e-14));

    std::mt19937_64 rng(2024);
    std::uniform_real_distribution<double> U(0.0, 1.0);
    for (int k = 0; k < 1000; ++k)
    {
        double sp;
        glm::dvec3 wi = b.sample(glm::dvec3(0, 0, 1), U(rng), U(rng), sp);
        TASK_CHECK(near(glm::dot(wi, wi), 1.0, 1e-12));
        TASK_CHECK(wi.z > 0.0);
        // Lambert projected sampling gives the cosine hemisphere PDF.
        TASK_CHECK(near(sp, wi.z / PI, 1e-14));

        double epdf;
        b.evaluate(glm::dvec3(0, 0, 1), wi, epdf);
        TASK_CHECK(near(epdf, sp, 1e-14));
    }

    // Fully black response: zero weight and zero PDF, never resampled.
    LayeredBSDF black(std::vector<OpticalLayer>{OpticalLayer(2.0, glm::dvec3(0.0))},
                      glm::dvec3(0.0), 6);
    glm::dvec3 wi = black.sample(glm::dvec3(0, 0, 1), 0.5, 0.5, pdf);
    TASK_CHECK(pdf == 0.0);
    TASK_CHECK(wi.x == 0.0 && wi.y == 0.0 && wi.z == 0.0);
    TASK_CHECK(black.directionalAlbedo(0) == glm::dvec3(0.0));
    glm::dvec3 bf = black.evaluate(glm::dvec3(0, 0, 1), glm::dvec3(0, 0, 1), pdf);
    TASK_CHECK(pdf == 0.0 && bf == glm::dvec3(0.0));
    return 0;
}

static int ring_mass_and_monte_carlo_albedo()
{
    LayeredBSDF b(std::vector<OpticalLayer>{
                      OpticalLayer(1.3, glm::dvec3(0.8, 0.4, 0.2)),
                      OpticalLayer(0.7, glm::dvec3(0.3, 0.9, 0.5))},
                  glm::dvec3(0.6, 0.2, 0.7), 10);

    // Ring index rule and ring boundaries.
    TASK_CHECK(b.ringIndex(1.0) == 9);
    TASK_CHECK(b.ringIndex(0.0) == 0);
    TASK_CHECK(b.ringIndex(0.5) == 5);

    // Azimuth does not change the response.
    double p1, p2;
    glm::dvec3 f1 = b.evaluate(glm::dvec3(0, 0, 0.8), glm::dvec3(0.3, 0.0, 0.7), p1);
    glm::dvec3 f2 = b.evaluate(glm::dvec3(0, 0, 0.8), glm::dvec3(-0.3, 0.0, 0.7), p2);
    TASK_CHECK(f1 == f2 && near(p1, p2, 1e-16));

    // Outside the upper hemisphere everything is zero.
    double pz;
    TASK_CHECK(b.evaluate(glm::dvec3(0, 0, 1), glm::dvec3(0, 0, -0.2), pz) == glm::dvec3(0.0));
    TASK_CHECK(pz == 0.0);

    glm::dvec3 wo(0.3, 0.1, std::sqrt(1.0 - 0.10));
    size_t ring = b.ringIndex(wo.z);
    glm::dvec3 target = b.directionalAlbedo(ring);

    const size_t S = 120000;
    std::mt19937_64 rng(99);
    std::uniform_real_distribution<double> U(0.0, 1.0);
    glm::dvec3 estimate(0.0);
    double pdf_mass = 0.0;
    for (size_t s = 0; s < S; ++s)
    {
        double pdf;
        glm::dvec3 wi = b.sample(wo, U(rng), U(rng), pdf);
        TASK_CHECK(pdf > 0.0 && wi.z > 0.0);
        pdf_mass += pdf;

        double epdf;
        glm::dvec3 f = b.evaluate(wo, wi, epdf);
        TASK_CHECK(near(epdf, pdf, 1e-12));
        estimate += f * wi.z / pdf;
    }
    estimate /= static_cast<double>(S);

    // The estimator is the directional hemispherical reflectance.
    double rel = 0.0;
    for (int c = 0; c < 3; ++c)
        rel = std::max(rel, std::abs(estimate[c] - target[c]) / std::max(target[c], 1e-4));
    std::printf("  [sampling] MC samples=%zu target=(%.5f,%.5f,%.5f) estimate=(%.5f,%.5f,%.5f) rel=%.2e\n",
                S, target.x, target.y, target.z, estimate.x, estimate.y, estimate.z, rel);
    TASK_CHECK(rel < 0.02);
    TASK_CHECK(std::isfinite(pdf_mass));
    return 0;
}

static int ring_pdf_integrates_to_one()
{
    LayeredBSDF b(std::vector<OpticalLayer>{OpticalLayer(2.0, glm::dvec3(0.6, 0.3, 0.8))},
                  glm::dvec3(0.4), 8);
    glm::dvec3 wo(0.0, 0.0, 0.55);
    size_t ring = b.ringIndex(wo.z);

    // Deterministic quadrature of the piecewise solid-angle PDF over the
    // hemisphere: within ring j, pdf(mu) = P_j mu / (pi dmu2_j).
    double total = 0.0;
    const size_t N = b.rings();
    for (size_t j = 0; j < N; ++j)
    {
        double low = static_cast<double>(j) / static_cast<double>(N);
        double high = static_cast<double>(j + 1) / static_cast<double>(N);
        double dmu2 = high * high - low * low;
        // Probe the ring probability mass through an evaluate() at its midpoint.
        double mu_mid = 0.5 * (low + high);
        double pdf;
        b.evaluate(wo, glm::dvec3(std::sqrt(1.0 - mu_mid * mu_mid), 0.0, mu_mid), pdf);
        double mass = pdf * PI * dmu2 / mu_mid;
        total += mass;
    }
    TASK_CHECK(near(total, 1.0, 1e-12));

    // Directional albedo from the same ring weights.
    glm::dvec3 albedo = b.directionalAlbedo(ring);
    for (int c = 0; c < 3; ++c) TASK_CHECK(albedo[c] >= 0.0 && albedo[c] <= 1.0 + 1e-12);
    return 0;
}

// ==================================================================
// transport group
// ==================================================================

static nlohmann::json coatingMaterial(const char* name, const glm::dvec3& substrate,
                                      std::vector<OpticalLayer> layers,
                                      const glm::dvec3& emittance = glm::dvec3(0.0))
{
    nlohmann::json j;
    nlohmann::json layer_arr = nlohmann::json::array();
    for (const auto& l : layers)
        layer_arr.push_back({ { "tau", l.tau },
                              { "albedo", { l.albedo.x, l.albedo.y, l.albedo.z } } });
    j["layered"] = {
        { "ordinates", 8 },
        { "substrate", { substrate.x, substrate.y, substrate.z } },
        { "layers", layer_arr }
    };
    if (emittance != glm::dvec3(0.0))
        j["emittance"] = { emittance.x, emittance.y, emittance.z };
    (void)name;
    return j;
}

static int material_json_and_conflicts()
{
    nlohmann::json j = coatingMaterial("c", glm::dvec3(0.4),
                                       { OpticalLayer(1.0, glm::dvec3(0.7)) });
    Material m = j.get<Material>();
    TASK_CHECK(m.layered != nullptr);
    TASK_CHECK(m.opaque && !m.dirac_delta && !m.rough_specular);

    // Emittance is independent of the scattering replacement.
    nlohmann::json je = coatingMaterial("e", glm::dvec3(0.4),
                                        { OpticalLayer(1.0, glm::dvec3(0.7)) },
                                        glm::dvec3(3.0, 4.0, 5.0));
    Material me = je.get<Material>();
    TASK_CHECK(me.layered != nullptr && me.emissive);
    TASK_CHECK(near(me.emittance.x, 3.0, 1e-12) && near(me.emittance.z, 5.0, 1e-12));

    auto expect_invalid = [](nlohmann::json bad)
    {
        try { Material mm = bad.get<Material>(); (void)mm; return false; }
        catch (const std::invalid_argument&) { return true; }
    };
    nlohmann::json t = j; t["transparency"] = 0.5;
    nlohmann::json mirror = j; mirror["perfect_mirror"] = true;
    nlohmann::json conductor = j; conductor["ior"] = nlohmann::json::object({ { "real", { 0.1, 0.1, 0.1 } }, { "imaginary", { 1.0, 1.0, 1.0 } } });
    nlohmann::json bad_ord = j; bad_ord["layered"]["ordinates"] = 30;
    TASK_CHECK(expect_invalid(t));
    TASK_CHECK(expect_invalid(mirror));
    TASK_CHECK(expect_invalid(conductor));
    TASK_CHECK(expect_invalid(bad_ord));

    // Shared read-only ownership: copies share the same solved operator.
    auto m2 = std::make_shared<Material>(m);
    TASK_CHECK(m2->layered.get() == m.layered.get());
    return 0;
}

// Builds a scene with a coated floor triangle, an area light and an optional
// occluder. Returns the JSON description.
static nlohmann::json lightScene(bool occluded, const glm::dvec3& substrate,
                                 const std::vector<OpticalLayer>& layers)
{
    nlohmann::json floor_mat = coatingMaterial("floor", substrate, layers);
    nlohmann::json blocker_vertices = occluded
        ? nlohmann::json::array({ nlohmann::json::array({ -0.8, 2.2, -0.8 }),
                                  nlohmann::json::array({ 0.8, 2.2, -0.8 }),
                                  nlohmann::json::array({ 0.0, 2.2, 0.8 }) })
        : nlohmann::json::array({ nlohmann::json::array({ -50.0, 50.0, -50.0 }),
                                  nlohmann::json::array({ -49.0, 50.0, -50.0 }),
                                  nlohmann::json::array({ -50.0, 50.0, -49.0 }) });
    return {
        { "num_render_threads", 1 },
        { "materials", {
            { "lamp", { { "reflectance", { 0, 0, 0 } },
                        { "specular_reflectance", { 0, 0, 0 } },
                        { "emittance", { 20.0, 20.0, 20.0 } } } },
            { "floor", floor_mat },
            { "blocker", { { "reflectance", { 0.0, 0.0, 0.0 } } } }
        } },
        { "surfaces", nlohmann::json::array({
            { { "type", "triangle" }, { "material", "lamp" },
              { "vertices", nlohmann::json::array({
                  { -1.0, 3.0, -1.0 }, { 1.0, 3.0, -1.0 }, { 0.0, 3.0, 1.0 }
              }) } },
            { { "type", "triangle" }, { "material", "floor" },
              { "vertices", nlohmann::json::array({
                  { -6.0, 0.0, 4.0 }, { 6.0, 0.0, 4.0 }, { 0.0, 0.0, -6.0 }
              }) } },
            { { "type", "triangle" }, { "material", "blocker" },
              { "vertices", blocker_vertices } }
        }) }
    };
}

// Independent direct-lighting estimator evaluated straight through the public
// LayeredBSDF and the scene's visibility test (no PathTracer code path).
static glm::dvec3 independentDirectLighting(const Scene& scene, const LayeredBSDF& bsdf,
                                            const glm::dvec3& p, const glm::dvec3& n,
                                            const glm::dvec3& wo_world,
                                            std::mt19937_64& rng)
{
    std::uniform_real_distribution<double> U(0.0, 1.0);
    const auto& light = scene.emissives[0];
    const glm::dvec3 Le = light->material->emittance; // radiosity after scene setup
    CoordinateSystem cs(n);
    glm::dvec3 wo = cs.to(wo_world);

    double u = U(rng), v = U(rng);
    double su = std::sqrt(u);
    glm::dvec3 y = (1.0 - su) * glm::dvec3(-1.0, 3.0, -1.0)
                 + su * ((1.0 - v) * glm::dvec3(1.0, 3.0, -1.0)
                         + v * glm::dvec3(0.0, 3.0, 1.0));
    glm::dvec3 to = y - p;
    double dist = glm::length(to);
    glm::dvec3 w = to / dist;
    if (glm::dot(w, n) <= 0.0) return glm::dvec3(0.0);

    Ray shadow(p + n * 1e-7, y);
    Intersection hit = scene.intersect(shadow);
    if (!hit || hit.surface != light) return glm::dvec3(0.0);

    double cos_light = glm::dot(-w, light->normal(y));
    if (cos_light <= 0.0) return glm::dvec3(0.0);

    double pdf_area = 1.0 / light->area();
    double pdf_world;
    glm::dvec3 wi = cs.to(w);
    glm::dvec3 f = bsdf.evaluate(wo, wi, pdf_world);
    return f * glm::dot(w, n) * cos_light * Le / (pdf_area * dist * dist);
}

// Fully independent path transport estimator. It uses only the public
// LayeredBSDF sampling/evaluation and Scene intersection: next-event
// estimation at every coating vertex (unbiased without MIS), BSDF-sampled
// continuation, and the scene sky on escape. This includes every coating
// inter-reflection order, unlike a single-bounce reference.
static glm::dvec3 independentPathEstimate(const Scene& scene, const LayeredBSDF& first_bsdf,
                                          glm::dvec3 p, const glm::dvec3& n,
                                          const glm::dvec3& wo_world, std::mt19937_64& rng)
{
    std::uniform_real_distribution<double> U(0.0, 1.0);
    const size_t max_depth = 10;

    glm::dvec3 radiance(0.0), throughput(1.0);
    glm::dvec3 position = p;
    glm::dvec3 normal = n;
    glm::dvec3 wo = wo_world;
    const LayeredBSDF* bsdf = &first_bsdf;

    for (size_t depth = 0; depth < max_depth; ++depth)
    {
        // Next-event direct lighting at this coating vertex.
        radiance += throughput * independentDirectLighting(scene, *bsdf, position, normal, wo, rng);

        // BSDF continuation.
        CoordinateSystem cs(normal);
        double u = U(rng), v = U(rng);
        double pdf;
        glm::dvec3 local_wi = bsdf->sample(cs.to(wo), u, v, pdf);
        if (pdf <= 0.0) break;
        glm::dvec3 w = cs.from(local_wi);

        double epdf;
        glm::dvec3 f = bsdf->evaluate(cs.to(wo), local_wi, epdf);
        throughput *= f * local_wi.z / pdf;

        Ray next(position + normal * 1e-7, w, 1.0);
        Intersection hit = scene.intersect(next);
        if (!hit)
        {
            radiance += throughput * scene.skyColor(next);
            break;
        }
        if (hit.surface->material->emissive)
        {
            // NEE already accounts for the single area light at non-dirac
            // vertices, so emission-on-hit is not added again.
            break;
        }
        if (!hit.surface->material->layered)
        {
            // Legacy diffuse surface: terminate this independent reference.
            break;
        }

        position = next(hit.t);
        normal = hit.surface->normal(position);
        wo = -w;
        bsdf = hit.surface->material->layered.get();
    }
    return radiance;
}

// Sample mean and standard error of the mean.
static void sampleStatistics(const std::vector<glm::dvec3>& v, glm::dvec3& mean, glm::dvec3& sem)
{
    mean = glm::dvec3(0.0);
    for (const auto& x : v) mean += x;
    mean /= static_cast<double>(v.size());
    glm::dvec3 var(0.0);
    for (const auto& x : v) var += (x - mean) * (x - mean);
    var /= static_cast<double>(v.size() * (v.size() - 1));
    sem = glm::sqrt(var);
}

static int nee_bsdf_hit_and_continuation()
{
    auto layers = std::vector<OpticalLayer>{
        OpticalLayer(1.2, glm::dvec3(0.85, 0.5, 0.3)),
        OpticalLayer(0.6, glm::dvec3(0.4, 0.7, 0.9))};
    nlohmann::json j = lightScene(false, glm::dvec3(0.6), layers);
    PathTracer pt(j);

    // Camera ray hits the floor near the centroid of the lit region.
    glm::dvec3 eye(0.0, 1.6, 1.2);
    glm::dvec3 target(0.0, 0.0, 0.0);
    glm::dvec3 dir = glm::normalize(target - eye);

    const size_t paths = 4096;
    Sampler::initiate(7);
    std::vector<glm::dvec3> pt_samples;
    pt_samples.reserve(paths);
    for (size_t s = 0; s < paths; ++s)
    {
        Sampler::setIndex(static_cast<uint32_t>(s));
        glm::dvec3 c = pt.sampleRay(Ray(eye, dir, 1.0));
        TASK_CHECK(finite3(c));
        TASK_CHECK(c.x >= -1e-9 && c.y >= -1e-9 && c.z >= -1e-9);
        pt_samples.push_back(c);
    }
    glm::dvec3 pt_mean, pt_sem;
    sampleStatistics(pt_samples, pt_mean, pt_sem);

    // Independent full-path expectation from the analytic BSDF and the same
    // scene geometry (NEE plus BSDF continuation and sky).
    std::shared_ptr<LayeredBSDF> bsdf;
    for (const auto& srf : pt.scene.surfaces)
        if (srf->material->layered) { bsdf = srf->material->layered; break; }
    TASK_CHECK(bsdf != nullptr);

    const size_t ref_paths = 4096;
    std::mt19937_64 rng(12345);
    std::vector<glm::dvec3> ind_samples;
    ind_samples.reserve(ref_paths);
    for (size_t s = 0; s < ref_paths; ++s)
    {
        ind_samples.push_back(independentPathEstimate(
            pt.scene, *bsdf, glm::dvec3(0.0, 0.0, 0.0), glm::dvec3(0, 1, 0),
            glm::normalize(eye - target), rng));
    }
    glm::dvec3 ind_mean, ind_sem;
    sampleStatistics(ind_samples, ind_mean, ind_sem);

    // The two independent estimators must agree within combined Monte Carlo
    // uncertainty; use a generous multiple of the combined standard error.
    glm::dvec3 diff = glm::abs(pt_mean - ind_mean);
    glm::dvec3 combined_sem = glm::sqrt(pt_sem * pt_sem + ind_sem * ind_sem);
    double z = 0.0;
    for (int c = 0; c < 3; ++c)
        z = std::max(z, diff[c] / std::max(combined_sem[c], 1e-6));
    std::printf("  [transport] PathTracer paths=%zu independent paths=%zu\n", paths, ref_paths);
    std::printf("              PT=(%.5f,%.5f,%.5f)+/-(%.5f,%.5f,%.5f)\n",
                pt_mean.x, pt_mean.y, pt_mean.z, pt_sem.x, pt_sem.y, pt_sem.z);
    std::printf("              ref=(%.5f,%.5f,%.5f)+/-(%.5f,%.5f,%.5f) max-z=%.2f\n",
                ind_mean.x, ind_mean.y, ind_mean.z, ind_sem.x, ind_sem.y, ind_sem.z, z);
    TASK_CHECK(z < 4.0);

    // Interaction-level coverage of both NEE evaluation and BSDF continuation.
    Ray probe_ray(eye, dir, 1.0);
    Intersection hit = pt.scene.intersect(probe_ray);
    TASK_CHECK(static_cast<bool>(hit));
    Interaction ia(hit, probe_ray, 1.0);
    TASK_CHECK(ia.material->layered != nullptr);

    // NEE uses BSDF(world direction) toward the light: nonzero response/pdf.
    glm::dvec3 to_light = glm::normalize(glm::dvec3(0.0, 3.0, -0.3) - ia.position);
    glm::dvec3 bsdf_absIdotN;
    double nee_pdf;
    bool nee_ok = ia.BSDF(bsdf_absIdotN, to_light, nee_pdf);
    TASK_CHECK(nee_ok && nee_pdf > 0.0);

    // Continuation uses sampleBSDF and produces a ray with a matching PDF.
    Ray next(ia.position, ia.out, 1.0);
    double cont_pdf;
    glm::dvec3 cont_weight;
    Sampler::setIndex(42);
    bool cont_ok = ia.sampleBSDF(cont_weight, cont_pdf, next);
    TASK_CHECK(cont_ok && cont_pdf > 0.0);
    TASK_CHECK(glm::dot(next.direction, ia.normal) > 0.0);
    return 0;
}

static int two_coating_reflections_and_occlusion()
{
    auto layers = std::vector<OpticalLayer>{OpticalLayer(1.5, glm::dvec3(0.9))};

    // White conservative-ish coatings over a reflective substrate keep energy
    // through several inter-reflections; a black coating extinguishes it.
    nlohmann::json bright = lightScene(false, glm::dvec3(0.9),
                                        { OpticalLayer(1.5, glm::dvec3(0.95)) });
    nlohmann::json dark = lightScene(false, glm::dvec3(0.0),
                                     { OpticalLayer(1.5, glm::dvec3(0.0)) });
    nlohmann::json blocked = lightScene(true, glm::dvec3(0.9),
                                        { OpticalLayer(1.5, glm::dvec3(0.95)) });

    glm::dvec3 eye(0.0, 1.6, 1.2);
    glm::dvec3 dir = glm::normalize(glm::dvec3(0.0) - eye);

    auto render_mean = [&](const nlohmann::json& scene_json, size_t paths)
    {
        PathTracer tracer(scene_json);
        Sampler::initiate(11);
        glm::dvec3 mean(0.0);
        for (size_t s = 0; s < paths; ++s)
        {
            Sampler::setIndex(static_cast<uint32_t>(s));
            mean += tracer.sampleRay(Ray(eye, dir, 1.0));
        }
        return mean / static_cast<double>(paths);
    };

    const size_t paths = 3000;
    glm::dvec3 bright_mean = render_mean(bright, paths);
    glm::dvec3 dark_mean = render_mean(dark, paths);
    glm::dvec3 blocked_mean = render_mean(blocked, paths);
    std::printf("  [transport] inter-reflection paths=%zu bright=%.5f dark=%.5f occluded=%.5f\n",
                paths, glm::compAdd(bright_mean), glm::compAdd(dark_mean), glm::compAdd(blocked_mean));

    TASK_CHECK(finite3(bright_mean) && finite3(dark_mean) && finite3(blocked_mean));
    // A black substrate under a purely absorbing coating returns no light.
    TASK_CHECK(glm::compAdd(dark_mean) < 1e-6);
    // Bright coatings transport substantially more energy than black ones.
    TASK_CHECK(glm::compAdd(bright_mean) > 10.0 * glm::compAdd(dark_mean) + 1e-6);
    // The occluder darkens the point relative to the unobstructed scene.
    TASK_CHECK(glm::compAdd(blocked_mean) < glm::compAdd(bright_mean));
    return 0;
}

static int emissive_coating_and_legacy_material()
{
    // Layered material that is also emissive. The coating is made purely
    // absorbing (black substrate, zero albedo) so its reflection vanishes
    // and a direct hit returns exactly the surface's emissive radiosity.
    const glm::dvec3 flux(2.0, 4.0, 6.0);
    nlohmann::json j = {
        { "num_render_threads", 1 },
        { "materials", {
            { "lamp_coat", coatingMaterial("lc", glm::dvec3(0.0),
                                           { OpticalLayer(1.0, glm::dvec3(0.0)) },
                                           flux) }
        } },
        { "surfaces", nlohmann::json::array({
            { { "type", "sphere" }, { "material", "lamp_coat" }, { "radius", 1.0 } }
        }) }
    };
    PathTracer pt(j);
    double sphere_area = 0.0;
    for (const auto& srf : pt.scene.surfaces) sphere_area = srf->area();
    TASK_CHECK(near(sphere_area, 4.0 * PI, 1e-10));

    Sampler::initiate(19);
    Sampler::setIndex(0);
    glm::dvec3 c = pt.sampleRay(Ray(glm::dvec3(0, 0, 3), glm::dvec3(0, 0, -1), 1.0));
    // Scene setup converts emissive flux to radiosity by dividing by area.
    glm::dvec3 expected = flux / sphere_area;
    TASK_CHECK(near(c.x, expected.x, 1e-10) && near(c.y, expected.y, 1e-10)
               && near(c.z, expected.z, 1e-10));

    // Legacy non-layered material keeps the exact baseline Lambert behavior.
    Material legacy;
    double pdf;
    glm::dvec3 f = legacy.diffuseReflection(glm::dvec3(0, 0, 1), glm::dvec3(0, 0, 1), pdf);
    TASK_CHECK(near(pdf, 1.0 / PI, 1e-12));
    TASK_CHECK(near(f.x, 1.0 / PI, 1e-12));
    TASK_CHECK(legacy.layered == nullptr);

    // Legacy emissive sphere reproduces the production baseline transport.
    nlohmann::json base = {
        { "num_render_threads", 1 },
        { "materials", { { "lamp", { { "reflectance", { 0, 0, 0 } },
                                      { "specular_reflectance", { 0, 0, 0 } },
                                      { "emittance", { 4 * PI, 8 * PI, 12 * PI } } } } } },
        { "surfaces", nlohmann::json::array({
            { { "type", "sphere" }, { "material", "lamp" }, { "radius", 1.0 } }
        }) }
    };
    PathTracer base_pt(base);
    Sampler::initiate(19);
    Sampler::setIndex(0);
    glm::dvec3 bc = base_pt.sampleRay(Ray(glm::dvec3(0, 0, 3), glm::dvec3(0, 0, -1), 1.0));
    TASK_CHECK(near(bc.x, 1.0, 1e-10) && near(bc.y, 2.0, 1e-10) && near(bc.z, 3.0, 1e-10));
    return 0;
}

// ==================================================================
// registration
// ==================================================================

const task_case task_cases[] = {
    { "operators", "quadrature_and_substrate", quadrature_and_substrate },
    { "operators", "pure_absorption_double_pass", pure_absorption_and_double_pass },
    { "operators", "reference_agreement_energy_reciprocity", reference_agreement_and_physical_properties },
    { "operators", "layer_splitting_invariance", splitting_invariance },
    { "operators", "invalid_configurations_throw", invalid_configurations },

    { "sampling", "lambert_sampling_black_rows", lambert_sampling_and_black_rows },
    { "sampling", "ring_mass_monte_carlo_albedo", ring_mass_and_monte_carlo_albedo },
    { "sampling", "ring_pdf_normalization", ring_pdf_integrates_to_one },

    { "transport", "material_json_conflicts_ownership", material_json_and_conflicts },
    { "transport", "nee_bsdf_hit_continuation", nee_bsdf_hit_and_continuation },
    { "transport", "two_reflections_occlusion", two_coating_reflections_and_occlusion },
    { "transport", "emissive_coating_legacy_compat", emissive_coating_and_legacy_material },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
