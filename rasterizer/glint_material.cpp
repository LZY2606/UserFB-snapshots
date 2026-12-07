#include "glint_material.h"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace glint
{
namespace
{
bool finite(double v) { return std::isfinite(v); }

double dot3(const std::array<double, 3>& a, const std::array<double, 3>& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

std::array<double, 3> normalize3(const std::array<double, 3>& v)
{
    const double len = std::sqrt(dot3(v, v));
    return { v[0] / len, v[1] / len, v[2] / len };
}
} // namespace

std::array<double, 3> shade(const Distribution& distribution, const Sample& sample)
{
    for(double v : sample.uv) if(!finite(v)) throw std::invalid_argument("glint: non-finite uv");
    for(double v : sample.duvdx) if(!finite(v)) throw std::invalid_argument("glint: non-finite duvdx");
    for(double v : sample.duvdy) if(!finite(v)) throw std::invalid_argument("glint: non-finite duvdy");
    for(double v : sample.view) if(!finite(v)) throw std::invalid_argument("glint: non-finite view");
    for(double v : sample.light) if(!finite(v)) throw std::invalid_argument("glint: non-finite light");
    for(double v : sample.radiance) if(!finite(v)) throw std::invalid_argument("glint: non-finite radiance");
    for(double v : sample.f0)
        if(!finite(v) || v < 0.0 || v > 1.0)
            throw std::invalid_argument("glint: f0 must be finite and in [0,1]");

    if(!finite(sample.sigma) || sample.sigma <= 0.0)
        throw std::invalid_argument("glint: sigma must be finite and positive");
    if(!finite(sample.roughness) || sample.roughness <= 0.0)
        throw std::invalid_argument("glint: roughness must be finite and positive");
    if(!finite(sample.tolerance) || sample.tolerance <= 0.0)
        throw std::invalid_argument("glint: tolerance must be finite and positive");

    const double vlen = std::sqrt(dot3(sample.view, sample.view));
    const double llen = std::sqrt(dot3(sample.light, sample.light));
    if(!(vlen > 0.0) || !(llen > 0.0))
    {
        /* a zero direction has no half-vector; treat it as fully shadowed */
        return { 0.0, 0.0, 0.0 };
    }

    const std::array<double, 3> view = normalize3(sample.view);
    const std::array<double, 3> light = normalize3(sample.light);

    /* geometric hemisphere test in the orthonormal TBN (+z is the normal).
     * NdotL is used only here, never multiplied into the direct term again. */
    if(view[2] <= 0.0 || light[2] <= 0.0)
        return { 0.0, 0.0, 0.0 };

    /* normalized half-vector in the tangent basis */
    std::array<double, 3> h = { view[0] + light[0], view[1] + light[1], view[2] + light[2] };
    const double hlen2 = dot3(h, h);
    if(!(hlen2 > 0.0))
        return { 0.0, 0.0, 0.0 };
    const double hlen = std::sqrt(hlen2);
    h = { h[0] / hlen, h[1] / hlen, h[2] / hlen };

    if(h[2] <= 0.0)
        return { 0.0, 0.0, 0.0 };

    /* footprint covariance from the true UV Jacobian:
     *   J = [duvdx duvdy]  (2x2, columns are screen-space derivatives)
     *   cov = J J^T / 12 + sigma^2 I
     * The 1/12 term is the second moment of a pixel-sized box filter. */
    const std::array<double, 2>& jx = sample.duvdx;
    const std::array<double, 2>& jy = sample.duvdy;
    const double sigma2 = sample.sigma * sample.sigma;

    std::array<double, 3> cov;
    cov[0] = (jx[0] * jx[0] + jy[0] * jy[0]) / 12.0 + sigma2; /* xx */
    cov[1] = (jx[0] * jx[1] + jy[0] * jy[1]) / 12.0;          /* xy */
    cov[2] = (jx[1] * jx[1] + jy[1] * jy[1]) / 12.0 + sigma2; /* yy */

    /* h.z > 0, so the slope-space query point is well defined */
    const std::array<double, 2> slope = { -h[0] / h[2], -h[1] / h[2] };
    const Result r = distribution.query(sample.uv, cov, slope,
                                        sample.roughness, sample.tolerance);

    /* microfacet distribution D = density / cos^4(theta_h) */
    const double hz2 = h[2] * h[2];
    const double D = r.density / (hz2 * hz2);

    /* Schlick Fresnel evaluated at the half-vector angle */
    const double vdh = dot3(view, h);
    if(!(vdh >= -1.0) || !(vdh <= 1.0))
        throw std::invalid_argument("glint: half-vector angle is not finite");
    const double fresnel = std::pow(1.0 - vdh, 5.0);

    /* unit masking term G = 1; NdotV = view.z in the TBN */
    const double ndotv = view[2];

    std::array<double, 3> out{};
    for(int c = 0; c < 3; c++)
    {
        const double F = sample.f0[c] + (1.0 - sample.f0[c]) * fresnel;
        const double value = sample.radiance[c] * F * D / (4.0 * ndotv);
        if(!finite(value))
            throw std::overflow_error("glint: shade value exceeds double range");
        out[c] = value;
    }
    return out;
}

} // namespace glint
