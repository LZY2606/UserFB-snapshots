/**
 * Development (flattening) of developable rational ruled strips onto the
 * plane while carrying drawn guide curves (traces) over with the map.
 *
 * The supported input is a RationalSurface3d whose V degree is 1 with exactly
 * two control point columns and equal positive weights on the two columns of
 * every row. Along every ruling the surface is therefore linear in V. The U
 * degree may be 1, 2 or 3 with clamped, possibly non-uniform knot vectors and
 * non-unit parameter domains.
 *
 * The construction never triangulates the surface and never special-cases
 * analytic primitives. It uses the library's rational point/derivative
 * evaluation to integrate the intrinsic development ODE along a directrix of
 * the ruled strip, so the first fundamental form (E, F, G) is preserved up to
 * the requested metric tolerance.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#ifndef TINYNURBS_DEVELOP_H
#define TINYNURBS_DEVELOP_H

#include "surface.h"
#include "glm/glm.hpp"
#include <cstddef>
#include <vector>

namespace tinynurbs
{

/**
 * Tolerances and work budget for building and querying a DevelopedStrip.
 *
 * - metric_tolerance: relative tolerance (denominator max(1, |value|)) used to
 *   accept developability, regularity, seam closure and first-fundamental-form
 *   residuals, as well as the adaptive ODE integration error estimate.
 * - chord_tolerance: maximum allowed deviation of a flattened polyline chord
 *   from the true developed curve at the checked midpoint/quarter points,
 *   relative to max(1, chord length).
 * - work_limit: hard budget on real evaluation/subdivision work. Every rational
 *   surface evaluation performed while building leaves, validating the strip or
 *   subdividing trace/grid output counts against it.
 */
struct DevelopOptions
{
    double metric_tolerance = 1e-7;
    double chord_tolerance = 1e-5;
    int work_limit = 200000;
};

/**
 * A developed point together with its partial derivatives with respect to the
 * original U/V parameters.
 */
struct FlatPoint
{
    glm::dvec2 point;
    glm::dvec2 derivative_u;
    glm::dvec2 derivative_v;
};

/**
 * An ordered UV polyline whose segments are linearly interpolated in the
 * original parameter domain. Each polyline carries its own integer id.
 */
struct TracePolyline
{
    int id = 0;
    std::vector<glm::dvec2> uv;
};

/**
 * One endpoint of an output flattened trace segment.
 */
struct TracePoint
{
    int id = 0;
    std::size_t segment_index = 0; // index of the segment in the input polyline
    double t = 0.0;                // interpolation parameter within that segment
    double u = 0.0;                // unmodified input U (may be any period)
    double v = 0.0;                // unmodified input V
    double domain_u = 0.0;         // U reduced into the original knot domain
    double domain_v = 0.0;         // V used for the actual evaluation
    glm::dvec2 flat;               // developed plane point
    glm::dvec3 point3d;            // point on the original surface
};

/**
 * One vertex of a developed triangle grid. Cut sides keep independent vertices
 * even when their three-dimensional positions coincide.
 */
struct GridVertex
{
    glm::dvec2 uv;
    glm::dvec3 point3d;
    glm::dvec2 flat;
};

/**
 * Triangle strip grid mapped from an increasing U/V parameter grid.
 */
struct FlatGrid
{
    std::vector<GridVertex> vertices; // row major: vertex(i, j) at i * num_v + j
    std::vector<glm::u32vec3> triangles;
    std::size_t num_u = 0;
    std::size_t num_v = 0;
};

/**
 * Workspace owning an independent copy of a developable rational ruled strip
 * and its single, continuously evaluated development map.
 *
 * The rigid motion of the planar map is fixed by placing the lower left corner
 * (u_min, v_min) at the origin, the V growth direction there on +X and the
 * component of the U tangent perpendicular to the ruling on +Y.
 */
class DevelopedStrip
{
  public:
    struct Impl; // defined in src/develop_internal.h

    DevelopedStrip(const RationalSurface3d &srf, bool closed_u, const DevelopOptions &options);
    ~DevelopedStrip();

    DevelopedStrip(const DevelopedStrip &) = delete;
    DevelopedStrip &operator=(const DevelopedStrip &) = delete;
    DevelopedStrip(DevelopedStrip &&) noexcept;
    DevelopedStrip &operator=(DevelopedStrip &&) noexcept;

    double uMin() const;
    double uMax() const;
    double vMin() const;
    double vMax() const;
    bool closedU() const;
    const DevelopOptions &options() const;
    std::size_t workUsed() const;

    /**
     * Evaluate the development at an original-domain parameter pair. U/V must
     * lie inside the original knot domain. With closed_u the two seam values
     * u_min and u_max keep their own identities and are never welded.
     */
    FlatPoint evaluate(double u, double v) const;

    /** Point on the original (copied) surface. */
    glm::dvec3 evaluate3d(double u, double v) const;

    /**
     * Map ordered UV polylines through the same development. When closed_u was
     * requested U may be shifted by any integer number of periods; otherwise U
     * outside the original domain is rejected. Output segments never cross a U
     * knot line or a periodic cut and are adaptively subdivided to the chord
     * tolerance. Different ids are never merged.
     */
    std::vector<TracePoint> mapTraces(const std::vector<TracePolyline> &traces) const;

    /**
     * Map an increasing U/V grid into a triangle strip. The grid must contain
     * every U knot line and both domain boundaries. All returned data is
     * independently owned.
     */
    FlatGrid mapGrid(const std::vector<double> &us, const std::vector<double> &vs) const;

  private:
    Impl *impl_;
};

} // namespace tinynurbs

#endif // TINYNURBS_DEVELOP_H
