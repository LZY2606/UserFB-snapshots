
#include "projective-mtsdf.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "Bitmap.h"
#include "DistanceMapping.h"
#include "MSDFErrorCorrection.h"
#include "ShapeDistanceFinder.h"
#include "arithmetics.hpp"
#include "msdf-error-correction.h"

namespace msdfgen {

namespace {

/// Homogeneous transformed control point: H * [x, y, 1]^T, not yet divided by z.
struct HomPoint {
    double x, y, z;
};

inline HomPoint homLerp(const HomPoint &a, const HomPoint &b, double t) {
    return HomPoint {
        mix(a.x, b.x, t),
        mix(a.y, b.y, t),
        mix(a.z, b.z, t)
    };
}

inline Point2 homProject(const HomPoint &p) {
    return Point2(p.x / p.z, p.y / p.z);
}

inline bool finiteDouble(double v) {
    return std::isfinite(v);
}

/// De Casteljau subdivision of a degree-``deg`` homogeneous Bezier at t.
/// ``left`` receives the [0, t] controls and ``right`` the [t, 1] controls,
/// each reparameterized to [0, 1].
void bezierSplit(const HomPoint *c, int deg, double t, HomPoint *left, HomPoint *right) {
    HomPoint tri[4][4];
    for (int i = 0; i <= deg; ++i)
        tri[0][i] = c[i];
    for (int k = 1; k <= deg; ++k)
        for (int i = 0; i <= deg - k; ++i)
            tri[k][i] = homLerp(tri[k - 1][i], tri[k - 1][i + 1], t);
    for (int k = 0; k <= deg; ++k)
        left[k] = tri[k][0];
    for (int k = 0; k <= deg; ++k)
        right[deg - k] = tri[k][deg - k];
}

/// Evaluates a degree-``deg`` homogeneous Bezier at t via de Casteljau.
HomPoint bezierEval(const HomPoint *c, int deg, double t) {
    HomPoint cur[4];
    for (int i = 0; i <= deg; ++i)
        cur[i] = c[i];
    for (int k = 1; k <= deg; ++k) {
        for (int i = 0; i <= deg - k; ++i)
            cur[i] = homLerp(cur[i], cur[i + 1], t);
    }
    return cur[0];
}

double pointSegmentDistance(const Point2 &p, const Point2 &a, const Point2 &b) {
    Vector2 ab = b - a;
    double lengthSquared = ab.squaredLength();
    double t = 0.0;
    if (lengthSquared > 0.0)
        t = clamp(dotProduct(p - a, ab) / lengthSquared, 0.0, 1.0);
    return (p - (a + ab * t)).length();
}

/// Rigorous upper bound (in target texels) on the maximum deviation of the
/// rational curve C(u) = N(u)/w(u) from its parameter-aligned chord over the
/// interval represented by the restricted homogeneous controls R[0..deg].
///
/// The polynomial Bernstein derivative bounds
///   |p'(u)| <= deg * max|c[i+1]-c[i]|
///   |p''(u)| <= deg*(deg-1) * max|c[i+2]-2c[i+1]+c[i]|
/// bound the derivatives of N and w. Differentiating the quotient gives a bound
/// M2 on |C''(u)|, and the linear-interpolation remainder yields
///   max_u |C(u) - chord(u)| <= M2 / 8.
double rationalChordErrorBound(const HomPoint *r, int deg) {
    double wMin = r[0].z;
    for (int i = 1; i <= deg; ++i)
        wMin = min(wMin, r[i].z);

    double nMax = 0.0;
    for (int i = 0; i <= deg; ++i)
        nMax = max(nMax, std::hypot(r[i].x, r[i].y));

    double n1 = 0.0;
    for (int i = 0; i < deg; ++i)
        n1 = max(n1, std::hypot(r[i + 1].x - r[i].x, r[i + 1].y - r[i].y));
    n1 *= deg;

    double n2 = 0.0;
    if (deg >= 2) {
        for (int i = 0; i + 2 <= deg; ++i) {
            double dx = r[i + 2].x - 2.0 * r[i + 1].x + r[i].x;
            double dy = r[i + 2].y - 2.0 * r[i + 1].y + r[i].y;
            n2 = max(n2, std::hypot(dx, dy));
        }
        n2 *= deg * (deg - 1);
    }

    double w1 = 0.0;
    for (int i = 0; i < deg; ++i)
        w1 = max(w1, std::fabs(r[i + 1].z - r[i].z));
    w1 *= deg;

    double w2 = 0.0;
    if (deg >= 2) {
        for (int i = 0; i + 2 <= deg; ++i) {
            double d = r[i + 2].z - 2.0 * r[i + 1].z + r[i].z;
            w2 = max(w2, std::fabs(d));
        }
        w2 *= deg * (deg - 1);
    }

    const double wm2 = wMin * wMin;
    const double wm3 = wm2 * wMin;
    double secondDerivativeBound =
        n2 / wMin +
        2.0 * n1 * w1 / wm2 +
        nMax * w2 / wm2 +
        2.0 * nMax * w1 * w1 / wm3;
    return secondDerivativeBound / 8.0;
}

/// Maximum number of emitted chord pieces per source edge, a hard guard against
/// pathological homographies whose denominator is only barely positive.
static const int MAX_LEAVES_PER_EDGE = 1024;

/// Adaptive whole-segment flattening. The recursion partitions the original
/// parameter interval [0, 1] of one source edge; every leaf chord is certified
/// to stay within options.curveTolerance texels of the true projected curve.
void flattenProjectedEdge(const HomPoint *r, int deg, int depth,
                         const ProjectiveMTSDFOptions &options,
                         std::vector<Point2> &vertices,
                         double &worstLeafBound, bool &depthCapped,
                         int &leafBudget) {
    Point2 a = homProject(r[0]);
    Point2 b = homProject(r[deg]);
    double certifiedBound = rationalChordErrorBound(r, deg);

    HomPoint midHom = bezierEval(r, deg, 0.5);
    Point2 mid = homProject(midHom);
    double midpointDeviation = pointSegmentDistance(mid, a, b);

    bool needsSplit = certifiedBound > options.curveTolerance ||
                      midpointDeviation > options.curveTolerance;
    bool depthLimit = depth >= options.maxSubdivisionDepth;
    if (depthLimit || leafBudget <= 1) {
        if (needsSplit)
            depthCapped = true;
        --leafBudget;
        worstLeafBound = max(worstLeafBound, certifiedBound);
        vertices.push_back(b);
        return;
    }

    if (!needsSplit) {
        --leafBudget;
        worstLeafBound = max(worstLeafBound, certifiedBound);
        vertices.push_back(b);
        return;
    }

    HomPoint left[4], right[4];
    bezierSplit(r, deg, 0.5, left, right);
    flattenProjectedEdge(left, deg, depth + 1, options,
                          vertices, worstLeafBound, depthCapped, leafBudget);
    flattenProjectedEdge(right, deg, depth + 1, options,
                          vertices, worstLeafBound, depthCapped, leafBudget);
}

const char *statusMessage(ProjectiveMTSDFStatus status) {
    switch (status) {
        case ProjectiveMTSDFStatus::OK:
            return "ok";
        case ProjectiveMTSDFStatus::INVALID_HOMOGRAPHY:
            return "homography contains non-finite entries";
        case ProjectiveMTSDFStatus::INVALID_OUTPUT:
            return "output section is null or has invalid dimensions";
        case ProjectiveMTSDFStatus::EMPTY_SHAPE:
            return "source shape contains no contours with edges";
        case ProjectiveMTSDFStatus::UNSUPPORTED_EDGE_TYPE:
            return "only line, quadratic and cubic edges are supported";
        case ProjectiveMTSDFStatus::INVALID_GEOMETRY:
            return "source edge control point is non-finite";
        case ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE:
            return "homogeneous denominator lacks a positive safe lower bound on every edge";
    }
    return "unknown error";
}

/// Restores the source shape's contour handedness in the target texel frame.
///
/// The denominator gate accepts only the homography representative with w > 0
/// on every edge, so the sign of det(H) is the orientation sign of the map
/// itself (the projective Jacobian determinant is det(H)/w^3). An
/// orientation-reversing homography (a mirror or a coordinate-frame flip baked
/// into H) reverses every projected contour's winding; reversing the
/// projected contours back keeps the MTSDF signed-distance convention
/// (positive inside the sign material, negative in holes and outside) and the
/// color-change corner detection consistent with the source shape.
void normalizeProjectedOrientation(Shape &projected, const ProjectiveHomography &H) {
    if (H.determinant() < 0.0) {
        for (std::vector<Contour>::iterator contour = projected.contours.begin();
             contour != projected.contours.end(); ++contour)
            contour->reverse();
    }
}

ProjectiveMTSDFReport failure(ProjectiveMTSDFStatus status, double denominatorBound = 0.0) {
    ProjectiveMTSDFReport report;
    report.status = status;
    report.message = statusMessage(status);
    report.minDenominatorBound = denominatorBound;
    return report;
}

/// Runs the existing MTSDF pipeline on an already projected polyline Shape.
///
/// ``originX/originY`` is the shared texture coordinate of the section's pixel
/// (0, 0); the spatial projection translates section coordinates into that
/// shared frame. Distances are therefore always in target texels. RGB is
/// range-encoded around 0.5 so the stock median error correction works with
/// its original conventions; alpha receives the raw signed distance.
void renderProjectedSection(BitmapSection<float, 4> output,
                            const Shape &projectedShape,
                            int originX, int originY,
                            double colorRange,
                            const MSDFGeneratorConfig &correctionConfig) {
    DistanceMapping colorMapping { Range(colorRange) };
    SDFTransformation transformation {
        Projection(Vector2(1.0, 1.0), Vector2(-(double) originX, -(double) originY)),
        colorMapping
    };

    output.reorient(projectedShape.getYAxisOrientation());

    ShapeDistanceFinder<OverlappingContourCombiner<MultiAndTrueDistanceSelector> > distanceFinder(projectedShape);
    int xDirection = 1;
    for (int y = 0; y < output.height; ++y) {
        int x = xDirection < 0 ? output.width - 1 : 0;
        for (int column = 0; column < output.width; ++column) {
            Point2 sample = transformation.unproject(Point2((double) x + 0.5, (double) y + 0.5));
            MultiAndTrueDistance distance = distanceFinder.distance(sample);
            float *pixel = output(x, y);
            pixel[0] = (float) colorMapping(distance.r);
            pixel[1] = (float) colorMapping(distance.g);
            pixel[2] = (float) colorMapping(distance.b);
            // Alpha is the true signed distance in target texels, unnormalized.
            pixel[3] = (float) distance.a;
            x += xDirection;
        }
        xDirection = -xDirection;
    }

    msdfErrorCorrection(output, projectedShape, transformation, correctionConfig);
}

} // anonymous namespace

ProjectiveHomography::ProjectiveHomography() {
    m[0] = 1.0; m[1] = 0.0; m[2] = 0.0;
    m[3] = 0.0; m[4] = 1.0; m[5] = 0.0;
    m[6] = 0.0; m[7] = 0.0; m[8] = 1.0;
}

ProjectiveHomography::ProjectiveHomography(const double h[9]) {
    for (int i = 0; i < 9; ++i)
        m[i] = h[i];
}

ProjectiveHomography ProjectiveHomography::identity() {
    return ProjectiveHomography();
}

bool ProjectiveHomography::isFinite() const {
    for (int i = 0; i < 9; ++i)
        if (!finiteDouble(m[i]))
            return false;
    return true;
}

double ProjectiveHomography::determinant() const {
    return m[0] * (m[4] * m[8] - m[5] * m[7])
         - m[1] * (m[3] * m[8] - m[5] * m[6])
         + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

double ProjectiveHomography::denominatorAt(const Point2 &p) const {
    return m[6] * p.x + m[7] * p.y + m[8];
}

Point2 ProjectiveHomography::divideHomogeneous(double xw, double yw, double w) {
    return Point2(xw / w, yw / w);
}

Point2 ProjectiveHomography::map(const Point2 &p) const {
    double w = denominatorAt(p);
    return divideHomogeneous(
        m[0] * p.x + m[1] * p.y + m[2],
        m[3] * p.x + m[4] * p.y + m[5],
        w
    );
}

ProjectiveMTSDFReport buildProjectedMTSDFShape(Shape &projected, const Shape &source,
                                              const ProjectiveHomography &H,
                                              const ProjectiveMTSDFOptions &options) {
    if (!H.isFinite())
        return failure(ProjectiveMTSDFStatus::INVALID_HOMOGRAPHY);
    if (source.contours.empty())
        return failure(ProjectiveMTSDFStatus::EMPTY_SHAPE);

    // Validation pass: every edge is line (type 1), quadratic (type 2) or
    // cubic (type 3). The denominator along a degree-``deg`` Bezier is the
    // same Bernstein combination of its control-point denominators, hence
    // min over the control points is a guaranteed lower bound for the whole
    // edge parameter interval.
    double minimumDenominator = std::numeric_limits<double>::infinity();
    bool hasEdge = false;
    for (std::vector<Contour>::const_iterator contour = source.contours.begin();
         contour != source.contours.end(); ++contour) {
        for (std::vector<EdgeHolder>::const_iterator holder = contour->edges.begin();
             holder != contour->edges.end(); ++holder) {
            const EdgeSegment &edge = **holder;
            int degree = edge.type();
            if (degree < 1 || degree > 3)
                return failure(ProjectiveMTSDFStatus::UNSUPPORTED_EDGE_TYPE);
            const Point2 *controlPoints = edge.controlPoints();
            for (int i = 0; i <= degree; ++i) {
                if (!finiteDouble(controlPoints[i].x) || !finiteDouble(controlPoints[i].y))
                    return failure(ProjectiveMTSDFStatus::INVALID_GEOMETRY);
                double w = H.denominatorAt(controlPoints[i]);
                if (!finiteDouble(w))
                    return failure(ProjectiveMTSDFStatus::INVALID_HOMOGRAPHY);
                minimumDenominator = min(minimumDenominator, w);
            }
            hasEdge = true;
        }
    }
    if (!hasEdge)
        return failure(ProjectiveMTSDFStatus::EMPTY_SHAPE);

    if (!(minimumDenominator >= options.minDenominator)) {
        // Includes zero, negative and sub-threshold denominators. The output
        // bitmap is never touched by this function.
        return failure(ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE, minimumDenominator);
    }

    // Projection + whole-segment adaptive flattening pass.
    Shape built;
    built.setYAxisOrientation(Y_UPWARD);

    int segmentCount = 0;
    double worstBound = 0.0;
    bool depthCapped = false;

    for (std::vector<Contour>::const_iterator contour = source.contours.begin();
         contour != source.contours.end(); ++contour) {
        if (contour->edges.empty())
            continue;
        Contour &targetContour = built.addContour();
        for (std::vector<EdgeHolder>::const_iterator holder = contour->edges.begin();
             holder != contour->edges.end(); ++holder) {
            const EdgeSegment &edge = **holder;
            int degree = edge.type();
            const Point2 *controlPoints = edge.controlPoints();

            HomPoint homogeneousControls[4];
            for (int i = 0; i <= degree; ++i) {
                const Point2 &p = controlPoints[i];
                homogeneousControls[i] = HomPoint {
                    H.m[0] * p.x + H.m[1] * p.y + H.m[2],
                    H.m[3] * p.x + H.m[4] * p.y + H.m[5],
                    H.m[6] * p.x + H.m[7] * p.y + H.m[8]
                };
            }

            std::vector<Point2> vertices;
            vertices.reserve(64);
            vertices.push_back(homProject(homogeneousControls[0]));
            int leafBudget = MAX_LEAVES_PER_EDGE;
            flattenProjectedEdge(homogeneousControls, degree, 0, options,
                                 vertices, worstBound, depthCapped, leafBudget);

            EdgeColor edgeColor = edge.color;
            for (size_t i = 0; i + 1 < vertices.size(); ++i) {
                // Drop exact degenerate pieces (zero-length source edges).
                if (vertices[i] == vertices[i + 1])
                    continue;
                targetContour.addEdge(EdgeHolder(vertices[i], vertices[i + 1], edgeColor));
                ++segmentCount;
            }
        }
    }

    projected.contours = std::move(built.contours);
    projected.setYAxisOrientation(Y_UPWARD);

    ProjectiveMTSDFReport report;
    report.status = ProjectiveMTSDFStatus::OK;
    report.message = statusMessage(ProjectiveMTSDFStatus::OK);
    report.minDenominatorBound = minimumDenominator;
    report.segmentCount = segmentCount;
    report.maxChordErrorBound = worstBound;
    report.depthLimitReached = depthCapped;
    return report;
}

ProjectiveMTSDFReport buildProjectedMTSDFShape(Shape &projected, const Shape &source,
                                              const double h[9],
                                              const ProjectiveMTSDFOptions &options) {
    return buildProjectedMTSDFShape(projected, source, ProjectiveHomography(h), options);
}

ProjectiveMTSDFReport generateProjectiveMTSDF(const BitmapSection<float, 4> &output,
                                              const Shape &shape,
                                              const ProjectiveHomography &H,
                                              const ProjectiveMTSDFOptions &options) {
    if (output.pixels == NULL || output.width <= 0 || output.height <= 0)
        return failure(ProjectiveMTSDFStatus::INVALID_OUTPUT);

    // All validation and geometry construction happens before any pixel write,
    // so a rejection leaves the caller's output buffer unchanged.
    Shape projectedShape;
    ProjectiveMTSDFReport report = buildProjectedMTSDFShape(projectedShape, shape, H, options);
    if (!report.ok())
        return report;

    normalizeProjectedOrientation(projectedShape, H);
    renderProjectedSection(output, projectedShape, 0, 0,
                           options.colorRange, options.msdfConfig);
    return report;
}

ProjectiveMTSDFReport generateProjectiveMTSDF(const BitmapSection<float, 4> &output,
                                              const Shape &shape,
                                              const double h[9],
                                              const ProjectiveMTSDFOptions &options) {
    return generateProjectiveMTSDF(output, shape, ProjectiveHomography(h), options);
}

ProjectiveMTSDFReport generateProjectiveMTSDFTile(const BitmapSection<float, 4> &tile,
                                                   const Shape &shape,
                                                   const ProjectiveHomography &H,
                                                   int rectX0, int rectY0,
                                                   int rectX1, int rectY1,
                                                   int fullWidth, int fullHeight,
                                                   const ProjectiveMTSDFOptions &options) {
    int tileWidth = rectX1 - rectX0;
    int tileHeight = rectY1 - rectY0;
    if (tile.pixels == NULL || tile.width != tileWidth || tile.height != tileHeight ||
        tileWidth <= 0 || tileHeight <= 0)
        return failure(ProjectiveMTSDFStatus::INVALID_OUTPUT);
    if (fullWidth <= 0 || fullHeight <= 0 ||
        rectX0 < 0 || rectY0 < 0 || rectX1 > fullWidth || rectY1 > fullHeight)
        return failure(ProjectiveMTSDFStatus::INVALID_OUTPUT);

    Shape projectedShape;
    ProjectiveMTSDFReport report = buildProjectedMTSDFShape(projectedShape, shape, H, options);
    if (!report.ok())
        return report; // The destination tile has not been touched.

    normalizeProjectedOrientation(projectedShape, H);

    // One texel of neighborhood is exactly what the error correction reads
    // (the current texel plus its 8 neighbors and the corner envelope). The
    // halo is clipped at the shared texture bounds so outer-border texels see
    // the same missing outside neighbors as the full-image pass.
    int halo = options.tileHalo < 1 ? 1 : options.tileHalo;
    int haloX0 = max(0, rectX0 - halo);
    int haloY0 = max(0, rectY0 - halo);
    int haloX1 = min(fullWidth, rectX1 + halo);
    int haloY1 = min(fullHeight, rectY1 + halo);
    int haloWidth = haloX1 - haloX0;
    int haloHeight = haloY1 - haloY0;

    Bitmap<float, 4> haloBitmap(haloWidth, haloHeight);
    BitmapSection<float, 4> haloSection = haloBitmap;
    renderProjectedSection(haloSection, projectedShape,
                            haloX0, haloY0, options.colorRange, options.msdfConfig);

    int interiorX0 = rectX0 - haloX0;
    int interiorY0 = rectY0 - haloY0;
    for (int y = 0; y < tileHeight; ++y) {
        for (int x = 0; x < tileWidth; ++x) {
            float *destination = tile(x, y);
            const float *source = haloSection(interiorX0 + x, interiorY0 + y);
            for (int channel = 0; channel < 4; ++channel)
                destination[channel] = source[channel];
        }
    }
    return report;
}

ProjectiveMTSDFReport generateProjectiveMTSDFTile(const BitmapSection<float, 4> &tile,
                                                   const Shape &shape,
                                                   const double h[9],
                                                   int rectX0, int rectY0,
                                                   int rectX1, int rectY1,
                                                   int fullWidth, int fullHeight,
                                                   const ProjectiveMTSDFOptions &options) {
    return generateProjectiveMTSDFTile(tile, shape, ProjectiveHomography(h),
                                        rectX0, rectY0, rectX1, rectY1,
                                        fullWidth, fullHeight, options);
}

} // namespace msdfgen
