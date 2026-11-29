#include "glint_material.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace glint
{

namespace
{

void require_finite(double v, const char* what)
{
    if(!std::isfinite(v))
    {
        throw std::invalid_argument(std::string("glint::shade: non-finite ") + what);
    }
}

void require_unit_direction(const std::array<double, 3>& d, const char* what)
{
    double length_sq = 0.0;
    for(int k = 0; k < 3; k++)
    {
        require_finite(d[k], what);
        length_sq += d[k] * d[k];
    }
    const double length = std::sqrt(length_sq);
    if(!(length > 0.0) || !std::isfinite(length))
    {
        throw std::invalid_argument(std::string("glint::shade: degenerate ") + what);
    }
}

std::array<double, 3> normalize3(const std::array<double, 3>& d)
{
    const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    return { d[0] / length, d[1] / length, d[2] / length };
}

} // namespace

std::array<double, 3> shade(const Distribution& distribution, const Sample& sample)
{
    /* validate the material parameters */
    for(int k = 0; k < 2; k++)
    {
        require_finite(sample.uv[k], "uv");
        require_finite(sample.duvdx[k], "duvdx");
        require_finite(sample.duvdy[k], "duvdy");
    }
    for(int k = 0; k < 3; k++)
    {
        require_finite(sample.f0[k], "f0");
        require_finite(sample.radiance[k], "radiance");
        if(!(sample.f0[k] >= 0.0 && sample.f0[k] <= 1.0))
        {
            throw std::invalid_argument("glint::shade: f0 must be in [0, 1]");
        }
        if(!(sample.radiance[k] >= 0.0))
        {
            throw std::invalid_argument("glint::shade: radiance must be non-negative");
        }
    }
    require_unit_direction(sample.view, "view");
    require_unit_direction(sample.light, "light");

    require_finite(sample.sigma, "sigma");
    if(!(sample.sigma > 0.0))
    {
        throw std::invalid_argument("glint::shade: sigma must be positive");
    }

    /* view / light in the orthonormal tangent frame; the geometric normal is
     * the frame's +z axis */
    const std::array<double, 3> view = normalize3(sample.view);
    const std::array<double, 3> light = normalize3(sample.light);

    const double ndotv_geom = view[2];
    const double ndotl_geom = light[2];
    if(!(ndotv_geom > 0.0) || !(ndotl_geom > 0.0))
    {
        return { 0.0, 0.0, 0.0 };
    }

    /* normalised half vector of light and view */
    std::array<double, 3> h { view[0] + light[0], view[1] + light[1], view[2] + light[2] };
    const double h_length = std::sqrt(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
    if(!(h_length > 0.0) || !std::isfinite(h_length))
    {
        return { 0.0, 0.0, 0.0 };
    }
    h[0] /= h_length;
    h[1] /= h_length;
    h[2] /= h_length;

    if(h[2] <= 0.0)
    {
        return { 0.0, 0.0, 0.0 };
    }

    /* footprint covariance: J = [dUV/dx, dUV/dy], cov = J J^T / 12 + sigma^2 I */
    const double j00 = sample.duvdx[0], j10 = sample.duvdx[1];
    const double j01 = sample.duvdy[0], j11 = sample.duvdy[1];
    const double sigma2 = sample.sigma * sample.sigma;
    const std::array<double, 3> cov {
        (j00 * j00 + j10 * j10) / 12.0 + sigma2,
        (j00 * j01 + j10 * j11) / 12.0,
        (j01 * j01 + j11 * j11) / 12.0 + sigma2
    };

    /* slope of the query half vector, and its shadowing factor */
    const double hx = -h[0] / h[2];
    const double hy = -h[1] / h[2];
    const std::array<double, 2> slope { hx, hy };

    const Result density = distribution.query(sample.uv, cov, slope,
                                              sample.roughness, sample.tolerance);
    const double hz4 = h[2] * h[2] * h[2] * h[2];
    const double D = density.density / hz4;
    if(!std::isfinite(D))
    {
        throw std::overflow_error("glint::shade: density out of double range");
    }

    /* Schlick Fresnel at NdotV; unit masking term G = 1 */
    const double one_minus_ndotv = 1.0 - ndotv_geom;
    const double fresnel_weight = one_minus_ndotv * one_minus_ndotv * one_minus_ndotv
                                * one_minus_ndotv * one_minus_ndotv;
    const double denominator = 4.0 * ndotv_geom;

    std::array<double, 3> result {};
    for(int k = 0; k < 3; k++)
    {
        const double fresnel = sample.f0[k] + (1.0 - sample.f0[k]) * fresnel_weight;
        const double value = sample.radiance[k] * fresnel * D / denominator;
        if(!std::isfinite(value))
        {
            throw std::overflow_error("glint::shade: radiance out of double range");
        }
        result[k] = value;
    }
    return result;
}

} // namespace glint
