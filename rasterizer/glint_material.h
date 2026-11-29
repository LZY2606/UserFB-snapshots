#pragma once

#include "glint.h"

#include <array>

namespace glint
{

/*
 * Per-fragment input of the glint specular material.
 *
 * uv        - final interpolated surface coordinates
 * duvdx     - screen-space derivative of uv in x (from the derivative
 *             fragment entry point)
 * duvdy     - screen-space derivative of uv in y
 * view      - view direction in the orthonormal tangent frame (TBN)
 * light     - light direction in the same tangent frame
 * f0        - per-RGB Schlick Fresnel reflectance at normal incidence
 * radiance  - incoming radiance (HDR, may exceed 1)
 * sigma     - positive micro-facet spatial width
 * roughness - micro-facet slope roughness (standard deviation of the slope)
 * tolerance - absolute error tolerance for the density query
 */
struct Sample
{
    std::array<double, 2> uv { 0.0, 0.0 };
    std::array<double, 2> duvdx { 0.0, 0.0 };
    std::array<double, 2> duvdy { 0.0, 0.0 };
    std::array<double, 3> view { 0.0, 0.0, 1.0 };
    std::array<double, 3> light { 0.0, 0.0, 1.0 };
    std::array<double, 3> f0 { 0.04, 0.04, 0.04 };
    std::array<double, 3> radiance { 1.0, 1.0, 1.0 };
    double sigma = 0.0;
    double roughness = 1.0;
    double tolerance = 1e-4;
};

/*
 * Glint specular material evaluated against a facet distribution.
 *
 * The orthonormal tangent frame is supplied by the caller (TBN columns); all
 * directions in `Sample` live in that frame. The view and light directions
 * are re-normalised, the half vector h is formed and the distribution is
 * queried at the slope (-h.x/h.z, -h.y/h.z). The specular BRDF is
 *   F = f0 + (1 - f0)(1 - NdotV)^5
 *   D = density / h.z^4                      (micro-facet slope density)
 *   G = 1
 *   L = radiance * F * D / (4 * NdotV)
 * NdotL is only used for the hemisphere test, never multiplied in again.
 *
 * The footprint covariance is J * J^T / 12 + sigma^2 * I with
 * J = [duvdx, duvdy]; it is therefore recomputed for every call, so a moved
 * camera, a changed texture scale or a new Distribution cannot reuse a stale
 * footprint or density.
 */
std::array<double, 3> shade(const Distribution& distribution, const Sample& sample);

} // namespace glint
