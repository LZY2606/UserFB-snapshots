// Regression tests for the projective (3x3 homography) MTSDF entry point.
//
// This file is linked together with task_review/driver.c (which provides main)
// by task_review/bin/c++: it only registers task_cases / task_case_count and
// asserts through TASK_CHECK. The three required groups are normal, boundary
// and compatibility.
//
// Independent oracles used below:
//   * RingOracle samples the TRUE homography image of every source edge
//     (evaluating the original polynomial Bezier at dense parameters and
//     applying the full projective division), then computes signed distance
//     to the dense polyline with a plain segment-distance + even-odd
//     point-in-ring fill test. It does not use msdfgen's contour combiner.
//   * The "naive" shape projects only the individual control points and keeps
//     polynomial Bezier edges (the buggy approach described in the task); its
//     dense rings show how far that cuts across the true projected arc.

#include "task_review/check.h"

#include "msdfgen.h"
#include "core/projective-mtsdf.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace msdfgen;

namespace {

constexpr float SENTINEL = -98765.25f;

bool nearly(double a, double b, double eps) {
    return std::fabs(a - b) <= eps;
}

// H = [[sx, 0, tx], [0, sy, ty], [ax, ay, 1]]
ProjectiveHomography perspectiveH(double sx, double sy, double tx, double ty,
                                  double ax, double ay) {
    double h[9] = { sx, 0.0, tx, 0.0, sy, ty, ax, ay, 1.0 };
    return ProjectiveHomography(h);
}

ProjectiveHomography rawH(const double h[9]) {
    return ProjectiveHomography(h);
}

// Rectangle in the source frame with the same traversal handedness as the
// upstream baseline square (positive msdfgen winding, positive distance inside):
// bottom-left -> top-left -> top-right -> bottom-right -> close.
Shape positiveRectangle(double x0, double y0, double x1, double y1,
                       EdgeColor color = WHITE) {
    Shape shape;
    Contour &contour = shape.addContour();
    contour.addEdge(EdgeHolder(Point2(x0, y0), Point2(x0, y1), color));
    contour.addEdge(EdgeHolder(Point2(x0, y1), Point2(x1, y1), color));
    contour.addEdge(EdgeHolder(Point2(x1, y1), Point2(x1, y0), color));
    contour.addEdge(EdgeHolder(Point2(x1, y0), Point2(x0, y0), color));
    return shape;
}

double segmentDistance(const Point2 &p, const Point2 &a, const Point2 &b) {
    Vector2 ab = b - a;
    double lengthSquared = ab.squaredLength();
    double t = 0.0;
    if (lengthSquared > 0.0)
        t = clamp(dotProduct(p - a, ab) / lengthSquared, 0.0, 1.0);
    return (p - (a + ab * t)).length();
}

// Brute-force signed distance over dense closed rings; sign comes from an
// even-odd ray cast across ALL rings (outer ring + hole rings), so holes are
// handled independently of msdfgen's winding combiner.
struct RingOracle {
    std::vector<std::vector<Point2> > rings;

    double signedDistance(const Point2 &p) const {
        double nearest = std::numeric_limits<double>::infinity();
        for (size_t r = 0; r < rings.size(); ++r) {
            const std::vector<Point2> &ring = rings[r];
            size_t n = ring.size();
            for (size_t i = 0; i < n; ++i)
                nearest = min(nearest, segmentDistance(p, ring[i], ring[(i + 1) % n]));
        }
        bool inside = false;
        for (size_t r = 0; r < rings.size(); ++r) {
            const std::vector<Point2> &ring = rings[r];
            size_t n = ring.size();
            for (size_t i = 0; i < n; ++i) {
                const Point2 &a = ring[i];
                const Point2 &b = ring[(i + 1) % n];
                if ((a.y > p.y) != (b.y > p.y)) {
                    double xIntersection = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                    if (xIntersection > p.x)
                        inside = !inside;
                }
            }
        }
        return inside ? nearest : -nearest;
    }
};

// Dense samples of the TRUE homography image of every source edge.
RingOracle trueProjectedOracle(const Shape &shape, const ProjectiveHomography &H,
                               int samplesPerEdge) {
    RingOracle oracle;
    for (size_t c = 0; c < shape.contours.size(); ++c) {
        const Contour &contour = shape.contours[c];
        std::vector<Point2> ring;
        for (size_t e = 0; e < contour.edges.size(); ++e) {
            const EdgeSegment &edge = *contour.edges[e];
            for (int k = 0; k < samplesPerEdge; ++k) {
                double t = (double) k / (double) samplesPerEdge;
                ring.push_back(H.map(edge.point(t)));
            }
        }
        oracle.rings.push_back(std::move(ring));
    }
    return oracle;
}

// Dense samples of a shape that already lives in target coordinates.
RingOracle directShapeOracle(const Shape &shape, int samplesPerEdge) {
    RingOracle oracle;
    for (size_t c = 0; c < shape.contours.size(); ++c) {
        const Contour &contour = shape.contours[c];
        std::vector<Point2> ring;
        for (size_t e = 0; e < contour.edges.size(); ++e) {
            const EdgeSegment &edge = *contour.edges[e];
            for (int k = 0; k < samplesPerEdge; ++k) {
                double t = (double) k / (double) samplesPerEdge;
                ring.push_back(edge.point(t));
            }
        }
        oracle.rings.push_back(std::move(ring));
    }
    return oracle;
}

// The naive wrong approach: project each control point with the full
// homography division but rebuild a plain polynomial Bezier through them,
// dropping the rational weights.
Shape naiveProjectedShape(const Shape &source, const ProjectiveHomography &H) {
    Shape result;
    result.setYAxisOrientation(Y_UPWARD);
    for (size_t c = 0; c < source.contours.size(); ++c) {
        const Contour &sourceContour = source.contours[c];
        Contour &targetContour = result.addContour();
        for (size_t e = 0; e < sourceContour.edges.size(); ++e) {
            const EdgeSegment &edge = *sourceContour.edges[e];
            int degree = edge.type();
            const Point2 *cp = edge.controlPoints();
            Point2 q[4];
            for (int i = 0; i <= degree; ++i)
                q[i] = H.map(cp[i]);
            EdgeColor color = edge.color;
            if (degree == 1)
                targetContour.addEdge(EdgeHolder(q[0], q[1], color));
            else if (degree == 2)
                targetContour.addEdge(EdgeHolder(q[0], q[1], q[2], color));
            else
                targetContour.addEdge(EdgeHolder(q[0], q[1], q[2], q[3], color));
        }
    }
    return result;
}

struct AlphaCompare {
    double maxAbsError = 0.0;
    int strongSignMismatches = 0;
};

AlphaCompare compareAlpha(const Bitmap<float, 4> &image, const RingOracle &oracle,
                          int xMin, int yMin, int xMax, int yMax) {
    AlphaCompare result;
    for (int y = yMin; y < yMax; ++y) {
        for (int x = xMin; x < xMax; ++x) {
            double wanted = oracle.signedDistance(Point2(x + 0.5, y + 0.5));
            double got = (double) image(x, y)[3];
            result.maxAbsError = max(result.maxAbsError, std::fabs(got - wanted));
            if (std::fabs(wanted) > 0.75 && (got > 0.0) != (wanted > 0.0))
                ++result.strongSignMismatches;
        }
    }
    return result;
}

AlphaCompare compareScalarField(const RingOracle &field, const RingOracle &reference,
                                int width, int height) {
    AlphaCompare result;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            Point2 center(x + 0.5, y + 0.5);
            double wanted = reference.signedDistance(center);
            double got = field.signedDistance(center);
            result.maxAbsError = max(result.maxAbsError, std::fabs(got - wanted));
            if (std::fabs(wanted) > 0.75 && (got > 0.0) != (wanted > 0.0))
                ++result.strongSignMismatches;
        }
    }
    return result;
}

double pointToRingDistance(const Point2 &p, const std::vector<Point2> &ring) {
    double nearest = std::numeric_limits<double>::infinity();
    size_t n = ring.size();
    for (size_t i = 0; i < n; ++i)
        nearest = min(nearest, segmentDistance(p, ring[i], ring[(i + 1) % n]));
    return nearest;
}

// Symmetric Hausdorff distance between two sets of dense closed rings, in
// target texels. The rings themselves are dense curve samples, so this is a
// direct geometric measure of how far two projected curve representations are.
double ringsHausdorff(const std::vector<std::vector<Point2> > &a,
                     const std::vector<std::vector<Point2> > &b) {
    double distance = 0.0;
    for (size_t r = 0; r < a.size(); ++r)
        for (size_t i = 0; i < a[r].size(); ++i) {
            double nearest = std::numeric_limits<double>::infinity();
            for (size_t s = 0; s < b.size(); ++s)
                nearest = min(nearest, pointToRingDistance(a[r][i], b[s]));
            distance = max(distance, nearest);
        }
    for (size_t r = 0; r < b.size(); ++r)
        for (size_t i = 0; i < b[r].size(); ++i) {
            double nearest = std::numeric_limits<double>::infinity();
            for (size_t s = 0; s < a.size(); ++s)
                nearest = min(nearest, pointToRingDistance(b[r][i], a[s]));
            distance = max(distance, nearest);
        }
    return distance;
}

std::vector<float> snapshotBitmap(const Bitmap<float, 4> &bitmap) {
    std::vector<float> data((size_t) bitmap.width() * bitmap.height() * 4);
    for (int y = 0; y < bitmap.height(); ++y)
        for (int x = 0; x < bitmap.width(); ++x)
            for (int c = 0; c < 4; ++c)
                data[((size_t) y * bitmap.width() + x) * 4 + c] = bitmap(x, y)[c];
    return data;
}

void fillSentinel(Bitmap<float, 4> &bitmap) {
    for (int y = 0; y < bitmap.height(); ++y)
        for (int x = 0; x < bitmap.width(); ++x)
            for (int c = 0; c < 4; ++c)
                bitmap(x, y)[c] = SENTINEL;
}

bool snapshotUnchanged(const std::vector<float> &snapshot, const Bitmap<float, 4> &bitmap) {
    if (snapshot.size() != (size_t) bitmap.width() * bitmap.height() * 4)
        return false;
    size_t index = 0;
    for (int y = 0; y < bitmap.height(); ++y)
        for (int x = 0; x < bitmap.width(); ++x)
            for (int c = 0; c < 4; ++c) {
                if (snapshot[index++] != bitmap(x, y)[c])
                    return false;
            }
    return true;
}

float maxTileChannelDifference(const Bitmap<float, 4> &tile, const Bitmap<float, 4> &full,
                               int rectX, int rectY) {
    float maximum = 0.0f;
    for (int y = 0; y < tile.height(); ++y)
        for (int x = 0; x < tile.width(); ++x)
            for (int c = 0; c < 4; ++c)
                maximum = max(maximum, std::fabs(tile(x, y)[c] - full(rectX + x, rectY + y)[c]));
    return maximum;
}

ProjectiveMTSDFOptions tightOptions() {
    ProjectiveMTSDFOptions options;
    options.curveTolerance = 0.02;
    options.colorRange = 16.0;
    return options;
}

// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

// Straight edges under an affine homography map to straight lines exactly;
// alpha must be the true signed distance in target texels and the edge color
// semantics must survive projection.
static int case_normal_straight_edges(void) {
    ProjectiveHomography H = perspectiveH(2.0, 2.0, 4.0, 4.0, 0.0, 0.0);
    Shape shape = positiveRectangle(0.0, 0.0, 10.0, 8.0);
    edgeColoringSimple(shape, 3.0, 7);

    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> image(32, 24);
    ProjectiveMTSDFReport report = generateProjectiveMTSDF(image, shape, H, options);
    std::printf("  straight: status=%d segments=%d bound=%.6f capped=%d\n",
                (int) report.status, report.segmentCount, report.maxChordErrorBound,
                (int) report.depthLimitReached);
    TASK_CHECK(report.ok());
    TASK_CHECK(report.segmentCount >= 4);
    TASK_CHECK(report.maxChordErrorBound <= options.curveTolerance * 1.000001 + 1e-12);
    TASK_CHECK(!report.depthLimitReached);
    TASK_CHECK(report.minDenominatorBound > 0.999);

    // Pixel (14,12) center (14.5,12.5): target rectangle is [4,24]x[4,20],
    // nearest edge is the top y=20 at +7.5 texels (interior, positive).
    float alphaInside = image(14, 12)[3];
    std::printf("  straight: alpha(14,12)=%.5f expected ~7.5\n", alphaInside);
    TASK_CHECK(nearly(alphaInside, 7.5, 0.05));

    // Pixel (2,2) center (2.5,2.5): outside near corner (4,4), distance -1.5*sqrt(2).
    float alphaOutside = image(2, 2)[3];
    std::printf("  straight: alpha(2,2)=%.5f expected ~-2.1213\n", alphaOutside);
    TASK_CHECK(nearly(alphaOutside, -1.5 * std::sqrt(2.0), 0.05));

    TASK_CHECK(image(10, 10)[3] > 6.0f);   // center (10.5,10.5), ~+6.5
    TASK_CHECK(image(30, 22)[3] < -5.0f);  // far outside the (24,20) corner

    // Color routing: manually colored four edges keep their color masks and
    // their order after building the projected shape (identity homography).
    Shape colored;
    Contour &coloredContour = colored.addContour();
    coloredContour.addEdge(EdgeHolder(Point2(0, 0), Point2(0, 10), RED));
    coloredContour.addEdge(EdgeHolder(Point2(0, 10), Point2(10, 10), GREEN));
    coloredContour.addEdge(EdgeHolder(Point2(10, 10), Point2(10, 0), BLUE));
    coloredContour.addEdge(EdgeHolder(Point2(10, 0), Point2(0, 0), YELLOW));
    Shape projectedColored;
    ProjectiveMTSDFReport colorReport =
        buildProjectedMTSDFShape(projectedColored, colored, ProjectiveHomography::identity(), options);
    TASK_CHECK(colorReport.ok());
    TASK_CHECK(colorReport.segmentCount == 4);
    const EdgeColor expectedColors[4] = { RED, GREEN, BLUE, YELLOW };
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(projectedColored.contours[0].edges[i]->color == expectedColors[i]);

    // With every edge WHITE all three RGB selectors see the same edges and
    // produce bit-identical channels; with correction disabled the encoded
    // RGB is 0.5 + rawDistance/colorRange while alpha stays raw texels.
    ProjectiveMTSDFOptions noCorrection = tightOptions();
    noCorrection.msdfConfig.errorCorrection.mode = ErrorCorrectionConfig::DISABLED;
    Shape whiteShape = positiveRectangle(0.0, 0.0, 10.0, 8.0, WHITE);
    Bitmap<float, 4> whiteImage(32, 24);
    ProjectiveMTSDFReport whiteReport =
        generateProjectiveMTSDF(whiteImage, whiteShape, H, noCorrection);
    TASK_CHECK(whiteReport.ok());
    for (int y = 0; y < whiteImage.height(); ++y)
        for (int x = 0; x < whiteImage.width(); ++x) {
            const float *p = whiteImage(x, y);
            TASK_CHECK(p[0] == p[1] && p[1] == p[2]);
        }
    TASK_CHECK(nearly(whiteImage(14, 12)[0], 0.5 + 7.5 / noCorrection.colorRange, 1e-5));
    TASK_CHECK(nearly(whiteImage(14, 12)[3], 7.5, 1e-5));

    // The independent dense oracle agrees across the whole image.
    RingOracle oracle = trueProjectedOracle(shape, H, 64);
    AlphaCompare stats = compareAlpha(image, oracle, 0, 0, image.width(), image.height());
    std::printf("  straight: oracle maxAlphaErr=%.6f signMismatch=%d\n",
                stats.maxAbsError, stats.strongSignMismatches);
    TASK_CHECK(stats.maxAbsError < 0.1);
    TASK_CHECK(stats.strongSignMismatches == 0);
    return 0;
}

// A quadratic arch under a strong perspective homography becomes a rational
// curve whose middle departs sharply from the polynomial through the
// individually projected controls. Our flattening tracks the true image;
// the naive control-point approach does not.
static int case_normal_perspective_bent_curve(void) {
    // Perspective along both axes with a compact target footprint:
    // w = 1 + 0.012*x - 0.006*y stays >= 0.88 on every control point, while
    // the arch weights vary enough that the polynomial through the individually
    // projected controls sits ~3 texels away from the true rational image.
    ProjectiveHomography H = perspectiveH(1.0, 1.0, 0.0, 0.0, 0.012, -0.006);

    Shape shape;
    Contour &contour = shape.addContour();
    contour.addEdge(EdgeHolder(Point2(10, 10), Point2(10, 40), WHITE));                 // left side up
    contour.addEdge(EdgeHolder(Point2(10, 40), Point2(50, 95), Point2(90, 40), WHITE)); // arched top (quadratic)
    contour.addEdge(EdgeHolder(Point2(90, 40), Point2(90, 10), WHITE));                 // right side down
    contour.addEdge(EdgeHolder(Point2(90, 10), Point2(10, 10), WHITE));                 // bottom

    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> image(72, 112);
    ProjectiveMTSDFReport report = generateProjectiveMTSDF(image, shape, H, options);
    std::printf("  bent: status=%d segments=%d bound=%.6f capped=%d minW=%.4f\n",
                (int) report.status, report.segmentCount, report.maxChordErrorBound,
                (int) report.depthLimitReached, report.minDenominatorBound);
    TASK_CHECK(report.ok());
    TASK_CHECK(!report.depthLimitReached);
    TASK_CHECK(report.maxChordErrorBound <= options.curveTolerance * 1.000001 + 1e-12);
    TASK_CHECK(report.segmentCount > 8);

    // Direct geometric proof that the naive polynomial curve is wrong.
    Shape naive = naiveProjectedShape(shape, H);
    const EdgeSegment &trueArch = *shape.contours[0].edges[1];
    const EdgeSegment &naiveArch = *naive.contours[0].edges[1];
    Point2 trueMid = H.map(trueArch.point(0.5));
    Point2 naiveMid = naiveArch.point(0.5);
    double midDeviation = (trueMid - naiveMid).length();
    std::printf("  bent: true arch mid=(%.3f,%.3f) naive mid=(%.3f,%.3f) param-mid deviation=%.3f texels\n",
                trueMid.x, trueMid.y, naiveMid.x, naiveMid.y, midDeviation);
    TASK_CHECK(midDeviation > 2.0);

    RingOracle truth = trueProjectedOracle(shape, H, 240);
    RingOracle naiveTruth = directShapeOracle(naive, 240);
    double geometricGap = ringsHausdorff(truth.rings, naiveTruth.rings);
    std::printf("  bent: true-vs-naive dense ring Hausdorff gap=%.4f texels\n", geometricGap);
    TASK_CHECK(geometricGap > 2.0);

    AlphaCompare ours = compareAlpha(image, truth, 0, 0, image.width(), image.height());
    AlphaCompare naiveField = compareScalarField(naiveTruth, truth, image.width(), image.height());
    std::printf("  bent: ours maxErr=%.5f signBad=%d | naive maxErr=%.4f signBad=%d\n",
                ours.maxAbsError, ours.strongSignMismatches,
                naiveField.maxAbsError, naiveField.strongSignMismatches);

    TASK_CHECK(ours.maxAbsError < 0.25);
    TASK_CHECK(ours.strongSignMismatches == 0);
    TASK_CHECK(naiveField.maxAbsError > 1.0);
    // Our result must be dramatically closer to the true projected distance.
    TASK_CHECK(ours.maxAbsError < naiveField.maxAbsError * 0.25);

    // Spot-check pixels around the arch with the independent oracle.
    for (int y = 8; y < 98; y += 4) {
        for (int x = 8; x < 56; x += 4) {
            double wanted = truth.signedDistance(Point2(x + 0.5, y + 0.5));
            double got = (double) image(x, y)[3];
            TASK_CHECK(nearly(got, wanted, 0.3));
        }
    }
    return 0;
}

// A shape with an inner hole, transformed by a homography with negative
// determinant (a reflection plus perspective). The hole must stay a hole:
// the alpha channel is negative at the reflected hole center and positive in
// the sign body, matching an independent even-odd oracle.
static int case_normal_holed_reflection(void) {
    // det(H) < 0: X is mirrored (source x grows towards smaller target X).
    ProjectiveHomography H = perspectiveH(-0.6, 0.6, 95.0, 15.0, 0.004, 0.001);
    TASK_CHECK(H.determinant() < 0.0);

    Shape shape;
    Contour &outer = shape.addContour();
    outer.addEdge(EdgeHolder(Point2(0, 0), Point2(0, 60), WHITE));
    outer.addEdge(EdgeHolder(Point2(0, 60), Point2(100, 60), WHITE));
    outer.addEdge(EdgeHolder(Point2(100, 60), Point2(100, 0), WHITE));
    outer.addEdge(EdgeHolder(Point2(100, 0), Point2(0, 0), WHITE));

    // Hole with the opposite contour orientation (CCW in source Y-up).
    Contour &hole = shape.addContour();
    hole.addEdge(EdgeHolder(Point2(30, 20), Point2(70, 20), WHITE));
    hole.addEdge(EdgeHolder(Point2(70, 20), Point2(70, 40), WHITE));
    hole.addEdge(EdgeHolder(Point2(70, 40), Point2(30, 40), WHITE));
    hole.addEdge(EdgeHolder(Point2(30, 40), Point2(30, 20), WHITE));
    edgeColoringSimple(shape, 3.0, 11);

    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> image(120, 64);
    ProjectiveMTSDFReport report = generateProjectiveMTSDF(image, shape, H, options);
    std::printf("  hole-reflect: status=%d segments=%d minW=%.4f\n",
                (int) report.status, report.segmentCount, report.minDenominatorBound);
    TASK_CHECK(report.ok());
    TASK_CHECK(report.minDenominatorBound > 0.9);

    // The projected shape preserves the reflected winding flip: the outer
    // contour's msdfgen winding changes sign under the det<0 map while the
    // contour/edge sequence itself is never reversed or re-oriented.
    Shape projected;
    ProjectiveMTSDFReport built = buildProjectedMTSDFShape(projected, shape, H, options);
    TASK_CHECK(built.ok());
    TASK_CHECK(projected.contours.size() == 2);
    int sourceOuterWinding = shape.contours[0].winding();
    int sourceHoleWinding = shape.contours[1].winding();
    int targetOuterWinding = projected.contours[0].winding();
    int targetHoleWinding = projected.contours[1].winding();
    std::printf("  hole-reflect: windings source outer=%d hole=%d -> target outer=%d hole=%d\n",
                sourceOuterWinding, sourceHoleWinding, targetOuterWinding, targetHoleWinding);
    TASK_CHECK(sourceOuterWinding * targetOuterWinding < 0);
    TASK_CHECK(sourceHoleWinding * targetHoleWinding < 0);
    TASK_CHECK(targetOuterWinding != targetHoleWinding);

    RingOracle oracle = trueProjectedOracle(shape, H, 128);

    // Body probe: source (12,30) maps near target (81.45, 30.61) -> pixel (81,30).
    Point2 bodyCenter(81.5, 30.5);
    double bodyWanted = oracle.signedDistance(bodyCenter);
    float bodyAlpha = image(81, 30)[3];
    std::printf("  hole-reflect: body pixel alpha=%.4f oracle=%.4f\n", bodyAlpha, bodyWanted);
    TASK_CHECK(bodyAlpha > 2.0f);
    TASK_CHECK(nearly(bodyAlpha, bodyWanted, 0.35));

    // Hole probe: source (50,30) maps near target (52.85, 26.83) -> pixel (52,26).
    Point2 holeCenter(52.5, 26.5);
    double holeWanted = oracle.signedDistance(holeCenter);
    float holeAlpha = image(52, 26)[3];
    std::printf("  hole-reflect: hole pixel alpha=%.4f oracle=%.4f (must be negative)\n",
                holeAlpha, holeWanted);
    TASK_CHECK(holeAlpha < -2.0f);
    TASK_CHECK(holeWanted < -2.0);
    TASK_CHECK(nearly(holeAlpha, holeWanted, 0.35));

    AlphaCompare stats = compareAlpha(image, oracle, 0, 0, image.width(), image.height());
    std::printf("  hole-reflect: oracle maxAlphaErr=%.6f signMismatch=%d\n",
                stats.maxAbsError, stats.strongSignMismatches);
    TASK_CHECK(stats.maxAbsError < 0.2);
    TASK_CHECK(stats.strongSignMismatches == 0);

    // Explicitly verify the hole interior region as a whole stays unfilled.
    int negativeHolePixels = 0;
    for (int y = 22; y < 34; ++y)
        for (int x = 44; x < 66; ++x)
            if (image(x, y)[3] < -1.0f)
                ++negativeHolePixels;
    TASK_CHECK(negativeHolePixels > 40);
    return 0;
}

// A sharp corner placed exactly at the cross of four 20x20 tiles of a 40x40
// texture. Full-image and per-tile generation must agree pixel for pixel and
// the corner must stay sharp (correct signed distances on both sides).
static int case_normal_cross_tile_corner(void) {
    const int W = 40, HH = 40, T = 20;
    ProjectiveHomography homography = ProjectiveHomography::identity();

    // Triangle with its apex exactly at shared texel coordinate (20,20), i.e.
    // on all four tile boundaries. Ordering matches the positive-winding
    // baseline convention so interior distances are positive.
    Shape shape;
    Contour &contour = shape.addContour();
    contour.addEdge(EdgeHolder(Point2(4, 4), Point2(20, 20), RED));
    contour.addEdge(EdgeHolder(Point2(20, 20), Point2(36, 4), YELLOW));
    contour.addEdge(EdgeHolder(Point2(36, 4), Point2(4, 4), BLUE));

    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> full(W, HH);
    ProjectiveMTSDFReport report = generateProjectiveMTSDF(full, shape, homography, options);
    TASK_CHECK(report.ok());

    const int rects[4][4] = {
        { 0, 0, T, T },
        { T, 0, W, T },
        { 0, T, T, HH },
        { T, T, W, HH }
    };
    float worstDifference = 0.0f;
    int exactDifferencePixels = 0;
    for (int r = 0; r < 4; ++r) {
        int x0 = rects[r][0], y0 = rects[r][1], x1 = rects[r][2], y1 = rects[r][3];
        Bitmap<float, 4> tile(x1 - x0, y1 - y0);
        ProjectiveMTSDFReport tileReport = generateProjectiveMTSDFTile(
            tile, shape, homography, x0, y0, x1, y1, W, HH, options);
        TASK_CHECK(tileReport.ok());
        float diff = maxTileChannelDifference(tile, full, x0, y0);
        worstDifference = max(worstDifference, diff);
        for (int y = 0; y < tile.height(); ++y)
            for (int x = 0; x < tile.width(); ++x)
                for (int c = 0; c < 4; ++c)
                    if (tile(x, y)[c] != full(x0 + x, y0 + y)[c])
                        ++exactDifferencePixels;
    }
    std::printf("  corner-tiles: worst channel diff=%.3e differingValues=%d\n",
                worstDifference, exactDifferencePixels);
    TASK_CHECK(worstDifference <= 1e-6f);
    TASK_CHECK(exactDifferencePixels == 0);

    // Sharp-corner distance probes (independent oracle + geometric values).
    RingOracle oracle = trueProjectedOracle(shape, homography, 96);
    AlphaCompare stats = compareAlpha(full, oracle, 0, 0, W, HH);
    std::printf("  corner-tiles: oracle maxAlphaErr=%.6f signMismatch=%d\n",
                stats.maxAbsError, stats.strongSignMismatches);
    TASK_CHECK(stats.maxAbsError < 0.05);
    TASK_CHECK(stats.strongSignMismatches == 0);

    // Pixels just inside the two edges meeting at the apex: ~0.707 texels.
    TASK_CHECK(nearly(full(19, 18)[3], 1.0 / std::sqrt(2.0), 0.05));
    TASK_CHECK(nearly(full(20, 18)[3], 1.0 / std::sqrt(2.0), 0.05));
    // Pixels just outside the apex wedge stay clearly negative (corner not
    // rounded/filled across the tile boundary).
    TASK_CHECK(full(19, 21)[3] < -1.0f);
    TASK_CHECK(full(21, 21)[3] < -1.5f);
    TASK_CHECK(full(20, 20)[3] <= 0.0f); // apex lies on the edges
    return 0;
}

// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

// Any edge whose homogeneous denominator loses its positive safe lower bound
// must reject the whole generation and leave the output (full or tile) with
// exactly its previous contents.
static int case_boundary_rejection_preserves_output(void) {
    Shape shape = positiveRectangle(0.0, 0.0, 10.0, 8.0);

    // w(x,y) = -y + 1 is positive at y=0 (w=1) and negative at y=8 (w=-7);
    // it crosses zero along the vertical edges.
    double crossingH[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, -1.0, 1.0 };
    ProjectiveHomography crossing = rawH(crossingH);
    TASK_CHECK(crossing.denominatorAt(Point2(0, 8)) < 0.0);

    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> image(16, 16);
    fillSentinel(image);
    std::vector<float> before = snapshotBitmap(image);

    ProjectiveMTSDFReport report = generateProjectiveMTSDF(image, shape, crossing, options);
    std::printf("  reject-cross: status=%d bound=%.6g msg=%s\n",
                (int) report.status, report.minDenominatorBound, report.message);
    TASK_CHECK(!report.ok());
    TASK_CHECK(report.status == ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE);
    TASK_CHECK(report.minDenominatorBound < 0.0);
    TASK_CHECK(snapshotUnchanged(before, image));
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(image(3, 5)[i] == SENTINEL);

    // The tile entry must reject and preserve its destination as well.
    Bitmap<float, 4> tile(8, 8);
    fillSentinel(tile);
    std::vector<float> tileBefore = snapshotBitmap(tile);
    ProjectiveMTSDFReport tileReport = generateProjectiveMTSDFTile(
        tile, shape, crossing, 0, 0, 8, 8, 16, 16, options);
    TASK_CHECK(!tileReport.ok());
    TASK_CHECK(tileReport.status == ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE);
    TASK_CHECK(snapshotUnchanged(tileBefore, tile));

    // Exact zero denominator at a control point is also a rejection.
    double zeroH[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.1, 0.0, 0.0 };
    ProjectiveHomography zero = rawH(zeroH);
    Bitmap<float, 4> image2(12, 12);
    fillSentinel(image2);
    std::vector<float> before2 = snapshotBitmap(image2);
    ProjectiveMTSDFReport zeroReport = generateProjectiveMTSDF(image2, shape, zero, options);
    TASK_CHECK(!zeroReport.ok());
    TASK_CHECK(zeroReport.status == ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE);
    TASK_CHECK(zeroReport.minDenominatorBound == 0.0);
    TASK_CHECK(snapshotUnchanged(before2, image2));
    return 0;
}

// The reported safe lower bound is the min control-point denominator; the
// configurable threshold accepts/rejects accordingly; non-finite H is an
// invalid-homography rejection that also preserves the output.
static int case_boundary_safe_bound_and_invalid_h(void) {
    Shape shape = positiveRectangle(0.0, 0.0, 10.0, 8.0);

    // All denominators positive but tiny: w = 1e-10*x + 1e-10, min = 1e-10
    // at the x=0 control points.
    double tinyH[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1e-10, 0.0, 1e-10 };
    ProjectiveHomography tiny = rawH(tinyH);
    double independentBound = std::numeric_limits<double>::infinity();
    for (size_t c = 0; c < shape.contours.size(); ++c)
        for (size_t e = 0; e < shape.contours[c].edges.size(); ++e) {
            const EdgeSegment &edge = *shape.contours[c].edges[e];
            int degree = edge.type();
            const Point2 *cp = edge.controlPoints();
            for (int i = 0; i <= degree; ++i)
                independentBound = min(independentBound, tiny.denominatorAt(cp[i]));
        }
    TASK_CHECK(nearly(independentBound, 1e-10, 1e-18));

    ProjectiveMTSDFOptions defaultOptions = tightOptions(); // minDenominator = 1e-9
    Shape projected;
    ProjectiveMTSDFReport tooSmall =
        buildProjectedMTSDFShape(projected, shape, tiny, defaultOptions);
    TASK_CHECK(!tooSmall.ok());
    TASK_CHECK(tooSmall.status == ProjectiveMTSDFStatus::DENOMINATOR_UNSAFE);
    TASK_CHECK(nearly(tooSmall.minDenominatorBound, independentBound, 1e-18));

    ProjectiveMTSDFOptions relaxed = tightOptions();
    relaxed.minDenominator = 1e-12;
    relaxed.maxSubdivisionDepth = 4; // keep the pathological-scale flattening bounded
    ProjectiveMTSDFReport accepted =
        buildProjectedMTSDFShape(projected, shape, tiny, relaxed);
    std::printf("  safe-bound: tiny w=%.3g accepted segments=%d capped=%d\n",
                accepted.minDenominatorBound, accepted.segmentCount,
                (int) accepted.depthLimitReached);
    TASK_CHECK(accepted.ok());
    TASK_CHECK(nearly(accepted.minDenominatorBound, independentBound, 1e-18));
    TASK_CHECK(accepted.segmentCount > 0);

    // NaN homography entry -> explicit invalid homography, output preserved.
    double nanH[9] = {
        1.0, 0.0, 0.0, 0.0, 1.0, 0.0,
        std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0
    };
    ProjectiveHomography nan = rawH(nanH);
    TASK_CHECK(!nan.isFinite());
    Bitmap<float, 4> image(10, 10);
    fillSentinel(image);
    std::vector<float> before = snapshotBitmap(image);
    ProjectiveMTSDFReport nanReport = generateProjectiveMTSDF(image, shape, nan, tightOptions());
    TASK_CHECK(!nanReport.ok());
    TASK_CHECK(nanReport.status == ProjectiveMTSDFStatus::INVALID_HOMOGRAPHY);
    TASK_CHECK(snapshotUnchanged(before, image));

    // Null output section is rejected without crashing.
    BitmapSection<float, 4> nullSection(NULL, 4, 4);
    ProjectiveMTSDFReport nullReport =
        generateProjectiveMTSDF(nullSection, shape, ProjectiveHomography::identity(), tightOptions());
    TASK_CHECK(!nullReport.ok());
    TASK_CHECK(nullReport.status == ProjectiveMTSDFStatus::INVALID_OUTPUT);
    return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// For an affine homography the projected shape is an ordinary polynomial
// shape (weights are all 1); our RGB output must be bit-identical to the
// stock generateMTSDF run on the built projected shape with the same
// identity spatial projection and distance mapping, while alpha is the raw
// texel distance instead of the range-mapped value.
static int case_compat_affine_matches_standard(void) {
    ProjectiveHomography H = perspectiveH(1.3, 0.9, 7.0, 5.0, 0.0, 0.0);
    Shape shape = positiveRectangle(0.0, 0.0, 20.0, 12.0);
    edgeColoringSimple(shape, 3.0, 12345);

    ProjectiveMTSDFOptions options = tightOptions();
    options.colorRange = 12.0;

    Bitmap<float, 4> ours(40, 32);
    ProjectiveMTSDFReport oursReport = generateProjectiveMTSDF(ours, shape, H, options);
    TASK_CHECK(oursReport.ok());

    Shape projected;
    ProjectiveMTSDFReport built = buildProjectedMTSDFShape(projected, shape, H, options);
    TASK_CHECK(built.ok());

    DistanceMapping mapping { Range(options.colorRange) };
    SDFTransformation transformation {
        Projection(Vector2(1.0, 1.0), Vector2(0.0, 0.0)), mapping
    };
    Bitmap<float, 4> reference(40, 32);
    MSDFGeneratorConfig correctionConfig = options.msdfConfig;
    generateMTSDF(reference, projected, transformation, correctionConfig);

    int rgbValueDifferences = 0;
    float maximumRgbDifference = 0.0f;
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 40; ++x)
            for (int c = 0; c < 3; ++c) {
                float difference = std::fabs(ours(x, y)[c] - reference(x, y)[c]);
                maximumRgbDifference = max(maximumRgbDifference, difference);
                if (ours(x, y)[c] != reference(x, y)[c])
                    ++rgbValueDifferences;
            }
    std::printf("  compat-affine: RGB differing values=%d maxDiff=%.3e\n",
                rgbValueDifferences, maximumRgbDifference);
    TASK_CHECK(rgbValueDifferences == 0);

    // Stock alpha is range-mapped; inverting the mapping recovers our raw
    // texel distance (up to float rounding of the stored reference alpha).
    DistanceMapping inverse = mapping.inverse();
    int alphaMismatches = 0;
    for (int y = 0; y < 32; y += 3)
        for (int x = 0; x < 40; x += 3) {
            double recovered = inverse((double) reference(x, y)[3]);
            if (!nearly((double) ours(x, y)[3], recovered, 1e-4))
                ++alphaMismatches;
        }
    TASK_CHECK(alphaMismatches == 0);
    return 0;
}

// Tiling a richer perspectively-bent + colored shape with a regular grid and
// an irregular rectangle must reproduce the full-image pixels through the
// shared origin and halo neighborhood.
static int case_compat_tiles_match_full(void) {
    ProjectiveHomography H = perspectiveH(0.8, 0.8, 60.0, 60.0, 0.012, 0.004);
    Shape shape;
    Contour &contour = shape.addContour();
    contour.addEdge(EdgeHolder(Point2(10, 10), Point2(10, 40), RED));
    contour.addEdge(EdgeHolder(Point2(10, 40), Point2(50, 95), Point2(90, 40), GREEN));
    contour.addEdge(EdgeHolder(Point2(90, 40), Point2(90, 10), BLUE));
    contour.addEdge(EdgeHolder(Point2(90, 10), Point2(10, 10), YELLOW));
    edgeColoringSimple(shape, 3.0, 99);

    const int W = 120, Hh = 100;
    ProjectiveMTSDFOptions options = tightOptions();
    Bitmap<float, 4> full(W, Hh);
    ProjectiveMTSDFReport fullReport = generateProjectiveMTSDF(full, shape, H, options);
    TASK_CHECK(fullReport.ok());

    const int rects[][4] = {
        { 0,   0,  40,  50 },
        { 40,  0,  80,  50 },
        { 80,  0,  W,   50 },
        { 0,  50,  40,  Hh },
        { 40, 50,  80,  Hh },
        { 80, 50,  W,   Hh },
        { 10, 15,  55,  60 }, // irregular rectangle crossing grid boundaries
        { 60, 30, 110,  85 }  // another irregular tile over the arch region
    };
    float worstDifference = 0.0f;
    int differingValues = 0;
    for (size_t r = 0; r < sizeof(rects) / sizeof(rects[0]); ++r) {
        int x0 = rects[r][0], y0 = rects[r][1], x1 = rects[r][2], y1 = rects[r][3];
        Bitmap<float, 4> tile(x1 - x0, y1 - y0);
        ProjectiveMTSDFReport tileReport = generateProjectiveMTSDFTile(
            tile, shape, H, x0, y0, x1, y1, W, Hh, options);
        TASK_CHECK(tileReport.ok());
        float diff = maxTileChannelDifference(tile, full, x0, y0);
        worstDifference = max(worstDifference, diff);
        for (int y = 0; y < tile.height(); ++y)
            for (int x = 0; x < tile.width(); ++x)
                for (int c = 0; c < 4; ++c)
                    if (tile(x, y)[c] != full(x0 + x, y0 + y)[c])
                        ++differingValues;
    }
    std::printf("  compat-tiles: worst channel diff=%.3e differingValues=%d\n",
                worstDifference, differingValues);
    TASK_CHECK(worstDifference <= 1e-6f);
    TASK_CHECK(differingValues == 0);
    return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] = {
    { "normal",       "straight_edges_texel_distance_and_colors",   case_normal_straight_edges },
    { "normal",       "perspective_bent_curve_tracks_projection",  case_normal_perspective_bent_curve },
    { "normal",       "holed_reflection_preserves_hole",           case_normal_holed_reflection },
    { "normal",       "cross_tile_sharp_corner_matches_full",       case_normal_cross_tile_corner },
    { "boundary",     "denominator_rejection_preserves_output",    case_boundary_rejection_preserves_output },
    { "boundary",     "safe_denominator_bound_and_invalid_h",      case_boundary_safe_bound_and_invalid_h },
    { "compatibility","affine_matches_standard_mtsdf_pipeline",    case_compat_affine_matches_standard },
    { "compatibility","subrectangle_tiles_match_full_image",        case_compat_tiles_match_full }
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
