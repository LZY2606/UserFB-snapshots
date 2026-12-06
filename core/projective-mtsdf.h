#pragma once

/*
 * Projective (homography) entry point for the multi-channel signed distance
 * field generator.
 *
 * The regular pipeline expects the contour geometry to already live in texture
 * (texel) coordinates and treats every edge as a polynomial Bezier. When a
 * vector sign is photographed obliquely and a 3x3 homography H maps the design
 * coordinates of the contours onto the target texture, projecting only the
 * individual Bezier control points and then re-running the ordinary path is
 * wrong: the exact image of a Bezier curve under a homography is a *rational*
 * Bezier curve whose weights are the homogeneous denominator values at the
 * control points. The polynomial curve through the individually projected
 * control points cuts across the true projected arc.
 *
 * This module instead evaluates the true homography image of every source edge
 * C(t) = H * [x(t), y(t), 1] / w(t) and flattens it into polyline pieces with
 * an adaptive, error-certified subdivision. The error is measured in the
 * target texture's distance units (texels): the recursive splitter guarantees
 * that the chord of every emitted piece stays within ``curveTolerance`` texels
 * of the true projected curve over the *whole* parameter interval of the
 * original edge (not just at the control points). The resulting polyline Shape
 * keeps the original per-edge color semantics and is fed through the existing
 * MTSDF distance/median-correction pipeline with an identity spatial
 * projection, so all distances are expressed directly in target texels.
 *
 * Pixel layout / coordinate frame: H maps a source contour point (x, y) to the
 * logical texel coordinate used by the msdfgen BitmapSection indexing, i.e.
 * texel (px, py) is sampled at (px + 0.5, py + 0.5) with the library's default
 * Y-up orientation. A homography expressed in top-down image coordinates must
 * include the Y flip in H itself (for example compose with diag(1, -1, 1)).
 *
 * The homogeneous denominator w(t) of a Bezier edge is itself a Bernstein
 * polynomial whose coefficients are the denominator values at the edge's
 * control points. Because Bernstein basis functions are non-negative and sum
 * to one, w(t) >= min_i w(control_i) for every t in [0, 1]. The generation is
 * refused (and the output buffer is left completely untouched) unless this
 * guaranteed lower bound is a positive value at least ``minDenominator``.
 */

#include "BitmapRef.hpp"
#include "Shape.h"
#include "generator-config.h"

namespace msdfgen {

/// Row-major 3x3 homography.
///
/// With ``m[0..2]`` the first row, ``m[3..5]`` the second and ``m[6..8]`` the
/// third, a source point (x, y) maps to target texel coordinates (X, Y):
/// @code
///   w = m[6]*x + m[7]*y + m[8]
///   X = (m[0]*x + m[1]*y + m[2]) / w
///   Y = (m[3]*x + m[4]*y + m[5]) / w
/// @endcode
struct ProjectiveHomography {
    double m[9];

    ProjectiveHomography();
    explicit ProjectiveHomography(const double h[9]);

    static ProjectiveHomography identity();

    /// True iff every matrix entry is finite.
    bool isFinite() const;
    double determinant() const;

    /// Homogeneous denominator w at source point p.
    double denominatorAt(const Point2 &p) const;
    /// Applies the full projective division (callers must ensure w > 0).
    Point2 map(const Point2 &p) const;
    /// Maps a homogeneous vector (xw, yw, w) without allocating.
    static Point2 divideHomogeneous(double xw, double yw, double w);
};

/// Outcome of a projective MTSDF generation.
enum class ProjectiveMTSDFStatus {
    OK = 0,
    /// The homography contains NaN/Inf entries (or the raw pointer is null).
    INVALID_HOMOGRAPHY,
    /// The output section is null or has non-positive dimensions.
    INVALID_OUTPUT,
    /// The source shape has no contours / edges.
    EMPTY_SHAPE,
    /// An edge uses a segment type other than line / quadratic / cubic.
    UNSUPPORTED_EDGE_TYPE,
    /// A source control point is non-finite.
    INVALID_GEOMETRY,
    /// The guaranteed denominator lower bound is not a positive safe value.
    /// No pixel of the output was modified.
    DENOMINATOR_UNSAFE
};

struct ProjectiveMTSDFOptions {
    /// Maximum allowed deviation, in target texels, between the true
    /// homography image of an edge and the polyline chord used to approximate
    /// it. The adaptive subdivision enforces this bound on every sub-interval
    /// of the whole edge (see core/projective-mtsdf.cpp for the certificate).
    double curveTolerance = 0.02;

    /// Minimum required value of the guaranteed denominator lower bound
    /// (min of the control-point denominators over all edges). A bound below
    /// this (including any non-positive value) rejects the whole generation.
    double minDenominator = 1e-9;

    /// Hard recursion depth limit per original edge (safety valve).
    int maxSubdivisionDepth = 24;

    /// Symmetric width R (texels) of the RGB distance encoding used by the
    /// existing median error correction: rgb_channel = 0.5 + signedDistance/R.
    /// The alpha channel always stores the raw true signed distance in texels
    /// and is never range-mapped.
    double colorRange = 16.0;

    /// Halo width in texels used by tile generation around each requested
    /// rectangle so that the MTSDF error-correction neighborhood (8 neighbors
    /// plus corner protection) matches the full-image pass. Haloes are clipped
    /// at the shared full-texture bounds so outer border pixels also match.
    int tileHalo = 1;

    /// Error correction configuration applied to the RGB triplet with the
    /// standard MTSDF median / artifact-correction algorithm.
    MSDFGeneratorConfig msdfConfig = MSDFGeneratorConfig();
};

/// Diagnostics returned by a projective generation.
struct ProjectiveMTSDFReport {
    ProjectiveMTSDFStatus status = ProjectiveMTSDFStatus::OK;
    /// Human-readable rejection reason (valid for the lifetime of the program).
    const char *message = "";
    /// Guaranteed positive lower bound of w over all edges (min control w).
    double minDenominatorBound = 0.0;
    /// Number of polyline segments in the projected shape.
    int segmentCount = 0;
    /// Largest certified chord-error bound among emitted pieces (texels).
    double maxChordErrorBound = 0.0;
    /// True if an edge hit maxSubdivisionDepth before the tolerance was met.
    bool depthLimitReached = false;

    inline bool ok() const { return status == ProjectiveMTSDFStatus::OK; }
    inline explicit operator bool() const { return ok(); }
};

/// Builds the discretized projected shape without touching any bitmap.
///
/// On rejection returns a non-OK report and leaves ``projected`` unchanged
/// (it is only assigned after all validation succeeds).
ProjectiveMTSDFReport buildProjectedMTSDFShape(Shape &projected, const Shape &source,
                                              const ProjectiveHomography &H,
                                              const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());
ProjectiveMTSDFReport buildProjectedMTSDFShape(Shape &projected, const Shape &source,
                                              const double h[9],
                                              const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());

/// Generates a projective MTSDF for the whole output texture.
///
/// ``output`` must be a 4-channel float section (RGBA). R/G/B carry the
/// color-channel distances encoded with ``options.colorRange`` and undergo the
/// usual MTSDF median distortion correction; A carries the unnormalized true
/// signed distance in target texels (positive inside the filled region).
///
/// The homography is accepted only in the representative with w > 0 on every
/// edge. Since the projective Jacobian has the sign of det(H)/w^3, a negative
/// determinant means the map reverses handedness (a mirror or a coordinate
/// flip baked into H); the generated contours are then reversed as a whole so
/// that the output keeps the source shape's fill/hole sign semantics instead
/// of flipping the distance sign together with the winding.
///
/// On any rejection the function returns an error status and the output buffer
/// is not written at all, so its previous contents are preserved.
ProjectiveMTSDFReport generateProjectiveMTSDF(const BitmapSection<float, 4> &output,
                                              const Shape &shape,
                                              const ProjectiveHomography &H,
                                              const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());
ProjectiveMTSDFReport generateProjectiveMTSDF(const BitmapSection<float, 4> &output,
                                              const Shape &shape,
                                              const double h[9],
                                              const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());

/// Generates one rectangular sub-rectangle of a shared full texture.
///
/// The rectangle [rectX0, rectX1) x [rectY0, rectY1) is expressed in the same
/// shared texel origin/frame as the full texture of size fullWidth x
/// fullHeight and as the homography passed to generateProjectiveMTSDF.
/// ``tile`` must be a 4-channel section of exactly
/// (rectX1-rectX0) x (rectY1-rectY0) pixels and receives only the rectangle's
/// pixels. Internally a ``tileHalo``-texel neighborhood (clipped at the full
/// texture border) is rendered and error-corrected, which makes every written
/// pixel identical to the full-image generation, including pixels on tile
/// boundaries and at the outer texture border.
///
/// On rejection ``tile`` is left untouched.
ProjectiveMTSDFReport generateProjectiveMTSDFTile(const BitmapSection<float, 4> &tile,
                                                   const Shape &shape,
                                                   const ProjectiveHomography &H,
                                                   int rectX0, int rectY0,
                                                   int rectX1, int rectY1,
                                                   int fullWidth, int fullHeight,
                                                   const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());
ProjectiveMTSDFReport generateProjectiveMTSDFTile(const BitmapSection<float, 4> &tile,
                                                 const Shape &shape,
                                                 const double h[9],
                                                 int rectX0, int rectY0,
                                                 int rectX1, int rectY1,
                                                 int fullWidth, int fullHeight,
                                                 const ProjectiveMTSDFOptions &options = ProjectiveMTSDFOptions());

} // namespace msdfgen
