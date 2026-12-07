#pragma once

#include "glint.h"

#include "math/vector3.h"

#include <array>

namespace glint
{

/* One shading point handed to the glint material.
 *
 * uv / duvdx / duvdy are the texture coordinates and their screen-space
 * derivatives, taken from the varying interpolation of the current fragment
 * (not from the face centre).
 *
 * view / light and f0 / radiance are expressed in the orthonormal tangent
 * basis (TBN) of the surface at that point. radiance may exceed 1: the
 * material is HDR and the floating-point framebuffer keeps it unclamped.
 *
 * sigma is the positive spatial width of the micro-facets in UV units,
 * roughness is the positive slope-space width of the reflection lobe, and
 * tolerance is the absolute error tolerance handed to Distribution::query. */
struct Sample
{
    std::array<double, 2> uv;
    std::array<double, 2> duvdx;
    std::array<double, 2> duvdy;
    std::array<double, 3> view;   /* orthonormal TBN, finite unit direction */
    std::array<double, 3> light;  /* orthonormal TBN, finite unit direction */
    std::array<double, 3> f0;     /* per-RGB reflectance in [0,1] */
    std::array<double, 3> radiance; /* HDR, may exceed 1 */
    double sigma;
    double roughness;
    double tolerance;
};

/* Returns the RGB specular radiance of the glint material. All components
 * are HDR floats; the caller may write them to a floating-point framebuffer
 * directly, while the Byte RGBA path quantises as before. */
std::array<double, 3> shade(const Distribution& distribution, const Sample& sample);

} // namespace glint
