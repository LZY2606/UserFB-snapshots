#include "layered.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "../common/constants.hpp"
#include "../sampling/sampling.hpp"

namespace
{
    // Rec.709 luma coefficients of linear sRGB.
    constexpr double REC709_R = 0.2126;
    constexpr double REC709_G = 0.7152;
    constexpr double REC709_B = 0.0722;

    double luminance(const glm::dvec3& v)
    {
        return REC709_R * v.r + REC709_G * v.g + REC709_B * v.b;
    }

    void validateConfiguration(const std::vector<OpticalLayer>& layers,
                               const glm::dvec3& substrate, size_t N)
    {
        if (N < 2 || N > 24)
        {
            throw std::invalid_argument("LayeredBSDF: ordinates N must be in [2, 24].");
        }
        for (int c = 0; c < 3; ++c)
        {
            if (!std::isfinite(substrate[c]) || substrate[c] < 0.0 || substrate[c] > 1.0)
            {
                throw std::invalid_argument("LayeredBSDF: substrate reflectance must be finite and in [0, 1].");
            }
        }
        if (layers.size() > 16)
        {
            throw std::invalid_argument("LayeredBSDF: at most 16 layers are allowed.");
        }

        double total_tau = 0.0;
        for (const auto& layer : layers)
        {
            if (!std::isfinite(layer.tau) || layer.tau < 0.0 || layer.tau > 80.0)
            {
                throw std::invalid_argument("LayeredBSDF: layer optical thickness must be finite and in [0, 80].");
            }
            for (int c = 0; c < 3; ++c)
            {
                if (!std::isfinite(layer.albedo[c]) || layer.albedo[c] < 0.0 || layer.albedo[c] > 1.0)
                {
                    throw std::invalid_argument("LayeredBSDF: layer albedo must be finite and in [0, 1].");
                }
            }
            total_tau += layer.tau;
        }
        if (total_tau > 80.0 + 1e-12)
        {
            throw std::invalid_argument("LayeredBSDF: total optical thickness must not exceed 80.");
        }
    }
}

LayeredBSDF::LayeredBSDF(const std::vector<OpticalLayer>& layers, glm::dvec3 substrate, size_t N)
    : N(N), quadrature(N)
{
    validateConfiguration(layers, substrate, N);

    reflection = LayerOp::solveStack(layers, substrate, quadrature);
    sampling.resize(N);
    albedo.resize(N);
    ring_low.resize(N);
    ring_high.resize(N);

    for (size_t j = 0; j < N; ++j)
    {
        ring_low[j] = static_cast<double>(j) / static_cast<double>(N);
        ring_high[j] = static_cast<double>(j + 1) / static_cast<double>(N);
    }

    buildSamplingTables();
}

size_t LayeredBSDF::ringIndex(double mu) const
{
    if (mu <= 0.0) return 0;
    size_t j = static_cast<size_t>(std::floor(N * mu));
    return std::min(N - 1, j);
}

void LayeredBSDF::buildSamplingTables()
{
    for (size_t i = 0; i < N; ++i)
    {
        RingSample& table = sampling[i];
        table.cdf.resize(N);
        table.weights.resize(N);

        glm::dvec3 row_albedo(0.0);
        double cumulative = 0.0;
        for (size_t j = 0; j < N; ++j)
        {
            const glm::dvec3& response = reflection.R(i, j);
            row_albedo += response;

            // Ring selection follows the projected measure of the same BRDF
            // response used by evaluate(): luminance(R/Q_j) * Q_j, which
            // reduces to the luminance of the operator response R.
            double weight = luminance(response / quadrature.Q[j]) * quadrature.Q[j];
            table.weights[j] = weight;
            cumulative += weight;
            table.cdf[j] = cumulative;
        }
        table.total = cumulative;
        albedo[i] = row_albedo;

        if (cumulative > 0.0)
        {
            for (double& v : table.cdf) v /= cumulative;
            table.cdf[N - 1] = 1.0;
        }
    }
}

glm::dvec3 LayeredBSDF::directionalAlbedo(size_t outgoingRing) const
{
    if (outgoingRing >= N)
    {
        throw std::invalid_argument("LayeredBSDF::directionalAlbedo: ring index out of range.");
    }
    return albedo[outgoingRing];
}

glm::dvec3 LayeredBSDF::evaluate(const glm::dvec3& wo, const glm::dvec3& wi, double& pdf) const
{
    pdf = 0.0;
    if (wo.z <= 0.0 || wi.z <= 0.0)
    {
        return glm::dvec3(0.0);
    }

    size_t i = ringIndex(wo.z);
    size_t j = ringIndex(wi.z);

    const RingSample& table = sampling[i];
    if (table.total <= 0.0)
    {
        return glm::dvec3(0.0);
    }

    // Effective ring-constant BRDF: R[i,j] / Q_j.
    glm::dvec3 brdf = reflection.R(i, j) / quadrature.Q[j];

    // Ring probability mass and the solid angle PDF of the projected
    // (cosine) measure used when sampling within the ring.
    double ring_mass = table.weights[j] / table.total;
    double mu_span_sq = ring_high[j] * ring_high[j] - ring_low[j] * ring_low[j];
    pdf = ring_mass * wi.z / (C::PI * mu_span_sq);

    return brdf;
}

glm::dvec3 LayeredBSDF::sample(const glm::dvec3& wo, double u, double v, double& pdf) const
{
    pdf = 0.0;
    if (wo.z <= 0.0)
    {
        return glm::dvec3(0.0);
    }

    size_t i = ringIndex(wo.z);
    const RingSample& table = sampling[i];
    if (table.total <= 0.0)
    {
        // Fully black response row: no resampling onto a non-black ring.
        return glm::dvec3(0.0);
    }

    // Ring selection from the luminance-times-projected-weight CDF.
    size_t j = Sampling::weightedIdx(u, table.cdf);

    // A zero-weight ring has no probability mass and must never be sampled.
    // Only reachable for measure-zero inputs (e.g. u = 0) on rows where some
    // individual rings are black while the row as a whole is not; move to the
    // nearest ring that actually carries mass.
    double previous = j == 0 ? 0.0 : table.cdf[j - 1];
    double ring_mass = table.cdf[j] - previous;
    double conditional = 0.0;
    if (ring_mass <= 0.0)
    {
        size_t found = N;
        for (size_t k = j; k < N; ++k)
            if (table.weights[k] > 0.0) { found = k; break; }
        if (found == N)
            for (size_t k = j + 1; k-- > 0; )
                if (table.weights[k] > 0.0) { found = k; break; }
        if (found == N) return glm::dvec3(0.0); // defensive: fully black row
        j = found;
        previous = j == 0 ? 0.0 : table.cdf[j - 1];
        ring_mass = table.cdf[j] - previous;
    }
    else
    {
        // Conditional remap of u to a uniform variable within the selected ring.
        conditional = std::clamp((u - previous) / ring_mass, 0.0, 1.0);
    }

    // Continuous cosine (projected) measure within the ring.
    double low_sq = ring_low[j] * ring_low[j];
    double high_sq = ring_high[j] * ring_high[j];
    double mu = std::sqrt(low_sq + conditional * (high_sq - low_sq));
    // The lower boundary of ring 0 is the horizon (mu = 0), a measure-zero
    // event for continuous inputs but reachable with u = 0. Keep the sampled
    // direction strictly inside the upper hemisphere.
    if (!(mu > 0.0)) mu = 1e-12;
    if (mu >= 1.0) mu = std::nextafter(1.0, 0.0);

    double azimuth = C::TWO_PI * v;
    double sin_theta = std::sqrt(std::max(0.0, 1.0 - mu * mu));

    glm::dvec3 wi(sin_theta * std::cos(azimuth), sin_theta * std::sin(azimuth), mu);

    // Matching solid angle PDF of the within-ring projected measure.
    double mu_span_sq = high_sq - low_sq;
    pdf = ring_mass * mu / (C::PI * mu_span_sq);

    return wi;
}
