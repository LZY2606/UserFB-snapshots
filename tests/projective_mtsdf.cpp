
// Regression tests for the homography-aware MTSDF generator.
// Registered through task_review/check.h; the review driver supplies main().

#include <cmath>
#include <vector>
#include "msdfgen.h"
#include "task_review/check.h"

using namespace msdfgen;

namespace {

const int TEX = 96;
const Range DISTANCE_RANGE(8);
const double PERSP = .15;

// Applies the row-major homography to a shape point.
struct HMap {
    static Point2 apply(const double m[9], const Point2 &p) {
        double w = m[6]*p.x+m[7]*p.y+m[8];
        return Point2((m[0]*p.x+m[1]*p.y+m[2])/w, (m[3]*p.x+m[4]*p.y+m[5])/w);
    }
};

// 8 texel/unit scale, an 8 texel translation and a non-trivial homogeneous denominator w = 1 + 0.15 x.
void perspectiveHomography(double m[9]) {
    m[0] = 8; m[1] = 0; m[2] = 8;
    m[3] = 0; m[4] = 8; m[5] = 8;
    m[6] = PERSP; m[7] = 0; m[8] = 1;
}

void affineHomography(double m[9], double scale, double translate) {
    m[0] = scale; m[1] = 0; m[2] = translate;
    m[3] = 0; m[4] = scale; m[5] = translate;
    m[6] = 0; m[7] = 0; m[8] = 1;
}

Shape makeSquare(double l, double b, double r, double t) {
    Shape shape;
    Contour &loop = shape.addContour();
    loop.addEdge(EdgeHolder(Point2(l, b), Point2(l, t)));
    loop.addEdge(EdgeHolder(Point2(l, t), Point2(r, t)));
    loop.addEdge(EdgeHolder(Point2(r, t), Point2(r, b)));
    loop.addEdge(EdgeHolder(Point2(r, b), Point2(l, b)));
    return shape;
}

// Outer CCW contour plus a CW hole contour.
Shape makeShapeWithHole() {
    Shape shape;
    Contour &outer = shape.addContour();
    outer.addEdge(EdgeHolder(Point2(1, 1), Point2(1, 9)));
    outer.addEdge(EdgeHolder(Point2(1, 9), Point2(9, 9)));
    outer.addEdge(EdgeHolder(Point2(9, 9), Point2(9, 1)));
    outer.addEdge(EdgeHolder(Point2(9, 1), Point2(1, 1)));
    Contour &inner = shape.addContour();
    inner.addEdge(EdgeHolder(Point2(3, 3), Point2(7, 3)));
    inner.addEdge(EdgeHolder(Point2(7, 3), Point2(7, 7)));
    inner.addEdge(EdgeHolder(Point2(7, 7), Point2(3, 7)));
    inner.addEdge(EdgeHolder(Point2(3, 7), Point2(3, 3)));
    return shape;
}

// Closed CCW contour whose right side is a quadratic Bezier that perspective bends clearly.
Shape makeCurvedShape() {
    Shape shape;
    Contour &loop = shape.addContour();
    loop.addEdge(EdgeHolder(Point2(2, 2), Point2(2, 8)));
    loop.addEdge(EdgeHolder(Point2(2, 8), Point2(8, 8)));
    loop.addEdge(EdgeHolder(Point2(8, 8), Point2(14, 5), Point2(8, 2)));
    loop.addEdge(EdgeHolder(Point2(8, 2), Point2(2, 2)));
    return shape;
}

double decodeDistance(float channelValue) {
    double width = DISTANCE_RANGE.upper-DISTANCE_RANGE.lower;
    return channelValue*width+DISTANCE_RANGE.lower;
}

double distanceToSegment(const Point2 &p, const Point2 &a, const Point2 &b) {
    Vector2 ab = b-a;
    double len2 = dotProduct(ab, ab);
    double param = len2 != 0 ? clamp(dotProduct(p-a, ab)/len2, 0.0, 1.0) : 0;
    return (p-mix(a, b, param)).length();
}

double polylineMinDistance(const std::vector<Point2> &polyline, const Point2 &texturePoint) {
    double minDistance = 1e100;
    for (size_t i = 1; i < polyline.size(); ++i)
        minDistance = min(minDistance, distanceToSegment(texturePoint, polyline[i-1], polyline[i]));
    return minDistance;
}

// Dense reference polyline of the EXACT rational projection of every edge.
std::vector<Point2> exactProjectedPolyline(const Shape &shape, const double m[9]) {
    std::vector<Point2> points;
    for (std::vector<Contour>::const_iterator contour = shape.contours.begin(); contour != shape.contours.end(); ++contour)
        for (std::vector<EdgeHolder>::const_iterator edge = contour->edges.begin(); edge != contour->edges.end(); ++edge) {
            int steps = (*edge)->type() == LinearSegment::EDGE_TYPE ? 1 : 240;
            for (int i = 0; i <= steps; ++i)
                points.push_back(HMap::apply(m, (*edge)->point(double(i)/steps)));
        }
    return points;
}

// Non-zero-winding containment over each closed, projected contour. A positive-denominator homography
// preserves orientation, so the outer CCW contour and the CW hole keep their windings and the hole
// stays exterior. This also gives the correct sign for the true signed distance.
bool pointInProjectedShape(const Shape &shape, const double m[9], const Point2 &p) {
    int winding = 0;
    for (std::vector<Contour>::const_iterator contour = shape.contours.begin(); contour != shape.contours.end(); ++contour) {
        if (contour->edges.empty())
            continue;
        Point2 prev = HMap::apply(m, contour->edges.back()->point(1));
        for (std::vector<EdgeHolder>::const_iterator edge = contour->edges.begin(); edge != contour->edges.end(); ++edge) {
            int steps = (*edge)->type() == LinearSegment::EDGE_TYPE ? 1 : 240;
            for (int i = 0; i < steps; ++i) {
                Point2 cur = HMap::apply(m, (*edge)->point(double(i+1)/steps));
                if (prev.y <= p.y) {
                    if (cur.y > p.y && (cur.x-prev.x)*(p.y-prev.y) > (p.x-prev.x)*(cur.y-prev.y))
                        ++winding;
                } else if (cur.y <= p.y && (cur.x-prev.x)*(p.y-prev.y) < (p.x-prev.x)*(cur.y-prev.y)) {
                    --winding;
                }
                prev = cur;
            }
        }
    }
    return winding != 0;
}

void fillSentinel(Bitmap<float, 4> &bitmap, float value) {
    for (int y = 0; y < bitmap.height(); ++y)
        for (int x = 0; x < bitmap.width(); ++x) {
            float *pixel = bitmap(x, y);
            for (int c = 0; c < 4; ++c)
                pixel[c] = value;
        }
}

bool bitmapUntouched(const Bitmap<float, 4> &bitmap, float sentinel) {
    for (int y = 0; y < bitmap.height(); ++y)
        for (int x = 0; x < bitmap.width(); ++x) {
            const float *pixel = bitmap(x, y);
            for (int c = 0; c < 4; ++c)
                if (pixel[c] != sentinel)
                    return false;
        }
    return true;
}

// ---- normal group --------------------------------------------------------

int straightAffineParity() {
    double m[9];
    affineHomography(m, 8, 8);
    Shape shape = makeSquare(1, 1, 7, 7);
    TASK_CHECK(shape.validate());
    edgeColoringSimple(shape, 3.0);

    Bitmap<float, 4> projective(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(projective, shape, m));

    // A unit-denominator homography is an ordinary affine map and tessellation is exact for lines.
    // The reference therefore builds the same projected outline in texel coordinates and runs the
    // stock MTSDF pipeline with an identity projection, i.e. both encode texel-space distances and
    // the same median error correction.
    Shape projected = makeSquare(16, 16, 64, 64);
    edgeColoringSimple(projected, 3.0);
    Bitmap<float, 4> reference(TEX, TEX);
    generateMTSDF(reference, projected, Projection(Vector2(1, 1), Vector2(0, 0)), DISTANCE_RANGE);

    double maxDelta = 0;
    double maxColorSpread = 0;
    for (int y = 0; y < TEX; ++y)
        for (int x = 0; x < TEX; ++x) {
            for (int c = 0; c < 4; ++c)
                maxDelta = max(maxDelta, fabs(double(projective(x, y)[c])-double(reference(x, y)[c])));
            const float *p = projective(x, y);
            maxColorSpread = max(maxColorSpread, double(fabs(p[0]-p[1])+fabs(p[1]-p[2])+fabs(p[0]-p[2])));
        }
    TASK_CHECK(maxDelta < 2e-4);
    // Edge coloring must survive projection: RGB is not collapsed into a monochrome field.
    TASK_CHECK(maxColorSpread > 1e-3);

    // Alpha is a true signed distance in target texels: positive inside, negative outside.
    TASK_CHECK(projective(40, 40)[3] > .5f);
    TASK_CHECK(projective(4, 4)[3] < .5f);
    // Like the stock generator, the mapped value is not clamped to [0, 1] outside the distance range,
    // but it must always stay finite.
    for (int y = 0; y < TEX; ++y)
        for (int x = 0; x < TEX; ++x)
            TASK_CHECK(std::isfinite(projective(x, y)[3]));
    return 0;
}

int perspectiveCurvedEdge() {
    double m[9];
    perspectiveHomography(m);
    Shape shape = makeCurvedShape();
    TASK_CHECK(shape.validate());
    edgeColoringSimple(shape, 3.0);

    ProjectiveMTSDFConfig config;
    config.curveTolerance = .25;
    Bitmap<float, 4> projective(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(projective, shape, m, Point2(0, 0), config));

    // Reference: true distance to the exact rational projected outline, sign from the winding rule.
    std::vector<Point2> referenceOutline = exactProjectedPolyline(shape, m);
    double maxReferenceError = 0;
    for (int y = 6; y < TEX-6; y += 5)
        for (int x = 6; x < TEX-6; x += 5) {
            Point2 pixelCenter(x+.5, y+.5);
            bool inside = pointInProjectedShape(shape, m, pixelCenter);
            double magnitude = polylineMinDistance(referenceOutline, pixelCenter);
            double expected = inside ? magnitude : -magnitude;
            double actual = decodeDistance(projective(x, y)[3]);
            maxReferenceError = max(maxReferenceError, fabs(actual-expected));
        }
    // The discrepancy is bounded by the requested curve tessellation tolerance (the dense reference
    // polyline adds its own small discretization), i.e. the error is defined in projected target texels.
    TASK_CHECK(maxReferenceError <= .6);

    // Naive projection of the control points ignores the rational weights and loses the curve bend.
    Shape naive;
    Contour &loop = naive.addContour();
    loop.addEdge(EdgeHolder(HMap::apply(m, Point2(2, 2)), HMap::apply(m, Point2(2, 8))));
    loop.addEdge(EdgeHolder(HMap::apply(m, Point2(2, 8)), HMap::apply(m, Point2(8, 8))));
    loop.addEdge(EdgeHolder(
        HMap::apply(m, Point2(8, 8)),
        HMap::apply(m, Point2(14, 5)),
        HMap::apply(m, Point2(8, 2))
    ));
    loop.addEdge(EdgeHolder(HMap::apply(m, Point2(8, 2)), HMap::apply(m, Point2(2, 2))));
    TASK_CHECK(naive.validate());
    edgeColoringSimple(naive, 3.0);
    Bitmap<float, 4> naiveBitmap(TEX, TEX);
    generateMTSDF(naiveBitmap, naive, Projection(Vector2(1, 1), Vector2(0, 0)), DISTANCE_RANGE);

    double maxNaiveDrift = 0;
    for (int y = 0; y < TEX; ++y)
        for (int x = 0; x < TEX; ++x)
            maxNaiveDrift = max(maxNaiveDrift, fabs(decodeDistance(projective(x, y)[3])-decodeDistance(naiveBitmap(x, y)[3])));
    TASK_CHECK(maxNaiveDrift > .3);

    // The rational midpoint of the projected quadratic is offset from the plain Bezier midpoint by
    // more than the tessellation tolerance: the weighted-curve effect is real and captured.
    Point2 sourceMid = shape.contours[0].edges[2]->point(.5);
    Point2 exactMid = HMap::apply(m, sourceMid);
    Point2 p0 = HMap::apply(m, Point2(8, 8));
    Point2 p1 = HMap::apply(m, Point2(14, 5));
    Point2 p2 = HMap::apply(m, Point2(8, 2));
    Point2 naiveMid = mix(mix(p0, p1, .5), mix(p1, p2, .5), .5);
    TASK_CHECK((exactMid-naiveMid).length() > config.curveTolerance);
    return 0;
}

// ---- boundary group ------------------------------------------------------

int unsafeDenominatorRejected() {
    // w = 1 - 0.2 x vanishes at x = 5, which a horizontal edge of the square spans.
    double bad[9] = { 8, 0, 8, 0, 8, 8, -.2, 0, 1 };
    Shape shape = makeSquare(1, 1, 7, 7);
    edgeColoringSimple(shape, 3.0);

    Bitmap<float, 4> untouched(TEX, TEX);
    fillSentinel(untouched, -3.f);
    TASK_CHECK(!generateProjectiveMTSDF(untouched, shape, bad));
    TASK_CHECK(bitmapUntouched(untouched, -3.f));

    // A singular homography is refused as well, again without touching the output.
    double singular[9] = { 0 };
    TASK_CHECK(!generateProjectiveMTSDF(untouched, shape, singular));
    TASK_CHECK(bitmapUntouched(untouched, -3.f));

    // Invalid configuration values are rejected up front.
    double good[9];
    perspectiveHomography(good);
    ProjectiveMTSDFConfig badConfig;
    badConfig.curveTolerance = 0;
    TASK_CHECK(!generateProjectiveMTSDF(untouched, shape, good, Point2(0, 0), badConfig));
    TASK_CHECK(bitmapUntouched(untouched, -3.f));
    return 0;
}

int denominatorThresholdBoundary() {
    double m[9];
    perspectiveHomography(m);
    Shape shape = makeSquare(1, 1, 7, 7);
    edgeColoringSimple(shape, 3.0);

    // The smallest denominator on the shape is w(1, y) = 1 + 0.15*1, so the boundary value is accepted
    // and any stricter lower bound is rejected.
    const double boundaryW = 1+PERSP*1;
    ProjectiveMTSDFConfig atBoundary;
    atBoundary.minDenominator = boundaryW;
    Bitmap<float, 4> accepted(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(accepted, shape, m, Point2(0, 0), atBoundary));
    // The projected square spans roughly texture coordinates [13.9, 31.2], so texel (24, 24) is interior.
    TASK_CHECK(accepted(24, 24)[3] > .5f);

    ProjectiveMTSDFConfig beyondBoundary = atBoundary;
    beyondBoundary.minDenominator = boundaryW+1e-9;
    Bitmap<float, 4> refused(TEX, TEX);
    fillSentinel(refused, -7.f);
    TASK_CHECK(!generateProjectiveMTSDF(refused, shape, m, Point2(0, 0), beyondBoundary));
    TASK_CHECK(bitmapUntouched(refused, -7.f));
    return 0;
}

// ---- compatibility group -------------------------------------------------

int holeStaysEmptyUnderReflection() {
    double m[9];
    perspectiveHomography(m);
    Shape shape = makeShapeWithHole();
    TASK_CHECK(shape.validate());
    edgeColoringSimple(shape, 3.0);

    Bitmap<float, 4> bitmap(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(bitmap, shape, m));

    Point2 holeCenter = HMap::apply(m, Point2(5, 5));
    Point2 ringInterior = HMap::apply(m, Point2(2, 2));
    int hx = int(floor(holeCenter.x)), hy = int(floor(holeCenter.y));
    int ix = int(floor(ringInterior.x)), iy = int(floor(ringInterior.y));
    TASK_CHECK(hx >= 0 && hx < TEX && hy >= 0 && hy < TEX);
    TASK_CHECK(ix >= 0 && ix < TEX && iy >= 0 && iy < TEX);

    // The perspective reflection must not fill the hole: alpha and the RGB median stay exterior.
    const float *holePixel = bitmap(hx, hy);
    TASK_CHECK(holePixel[3] < .5f);
    TASK_CHECK(median(holePixel[0], holePixel[1], holePixel[2]) < .5f);

    const float *insidePixel = bitmap(ix, iy);
    TASK_CHECK(insidePixel[3] > .5f);
    TASK_CHECK(median(insidePixel[0], insidePixel[1], insidePixel[2]) > .5f);

    TASK_CHECK(bitmap(2, 2)[3] < .5f);
    return 0;
}

int subrectangleSharesTextureOrigin() {
    double m[9];
    perspectiveHomography(m);
    Shape shape = makeCurvedShape();
    edgeColoringSimple(shape, 3.0);

    Bitmap<float, 4> full(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(full, shape, m));

    // Regenerate the same texture as four quadrant sections, each with its absolute texture origin.
    // The shared one-texel guard band gives every section the same error-correction neighborhood as
    // the full generation, so shared pixels must come out bit-identical.
    Bitmap<float, 4> tiled(TEX, TEX);
    const int half = TEX/2;
    TASK_CHECK(generateProjectiveMTSDF(tiled.getSection(0, 0, half, half), shape, m, Point2(0, 0)));
    TASK_CHECK(generateProjectiveMTSDF(tiled.getSection(half, 0, TEX, half), shape, m, Point2(half, 0)));
    TASK_CHECK(generateProjectiveMTSDF(tiled.getSection(0, half, half, TEX), shape, m, Point2(0, half)));
    TASK_CHECK(generateProjectiveMTSDF(tiled.getSection(half, half, TEX, TEX), shape, m, Point2(half, half)));

    for (int y = 0; y < TEX; ++y)
        for (int x = 0; x < TEX; ++x)
            for (int c = 0; c < 4; ++c)
                TASK_CHECK(full(x, y)[c] == tiled(x, y)[c]);

    // The projected outline actually straddles a tile seam (its projected bounds cross y = half),
    // so seam consistency is genuinely exercised rather than passing on disjoint geometry.
    double minX = 1e100, minY = 1e100, maxX = -1e100, maxY = -1e100;
    for (std::vector<Contour>::const_iterator contour = shape.contours.begin(); contour != shape.contours.end(); ++contour)
        for (std::vector<EdgeHolder>::const_iterator edge = contour->edges.begin(); edge != contour->edges.end(); ++edge)
            for (int i = 0; i <= 40; ++i) {
                Point2 q = HMap::apply(m, (*edge)->point(i/40.));
                minX = min(minX, q.x); maxX = max(maxX, q.x);
                minY = min(minY, q.y); maxY = max(maxY, q.y);
            }
    TASK_CHECK((minX < half && maxX > half) || (minY < half && maxY > half));
    return 0;
}

int sharpCornerAcrossTileSeam() {
    double m[9];
    perspectiveHomography(m);
    Shape shape = makeSquare(1, 1, 7, 7);
    edgeColoringSimple(shape, 3.0);

    Bitmap<float, 4> full(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(full, shape, m));

    // The projected corner H(1, 1) sits at ~(13.91, 13.91), so a horizontal split at row 14 cuts right
    // through the four texels that envelop the sharp corner. Generate the two halves as sections that
    // share the absolute texture origin and rely on the guard band for the correction neighborhood.
    const int seam = 14;
    Point2 corner = HMap::apply(m, Point2(1, 1));
    TASK_CHECK(fabs(corner.y-seam) < .5);

    Bitmap<float, 4> split(TEX, TEX);
    TASK_CHECK(generateProjectiveMTSDF(split.getSection(0, 0, TEX, seam), shape, m, Point2(0, 0)));
    TASK_CHECK(generateProjectiveMTSDF(split.getSection(0, seam, TEX, TEX), shape, m, Point2(0, seam)));

    // Every pixel must agree, in particular the corner's texels on both sides of the seam.
    for (int y = 0; y < TEX; ++y)
        for (int x = 0; x < TEX; ++x)
            for (int c = 0; c < 4; ++c)
                TASK_CHECK(full(x, y)[c] == split(x, y)[c]);

    // The four texels enveloping the projected corner straddle the seam and carry the corner signal.
    int b = int(floor(corner.y-.5));
    int l = int(floor(corner.x-.5));
    TASK_CHECK(b == seam-1);
    for (int dy = 0; dy <= 1; ++dy)
        for (int dx = 0; dx <= 1; ++dx)
            TASK_CHECK(std::isfinite(full(l+dx, b+dy)[3]));
    return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] = {
    { "normal", "straight_affine_parity", straightAffineParity },
    { "normal", "perspective_curved_edge", perspectiveCurvedEdge },
    { "boundary", "unsafe_denominator_rejected", unsafeDenominatorRejected },
    { "boundary", "denominator_threshold_boundary", denominatorThresholdBoundary },
    { "compatibility", "hole_reflection", holeStaysEmptyUnderReflection },
    { "compatibility", "subrectangle_texture_origin", subrectangleSharesTextureOrigin },
    { "compatibility", "sharp_corner_across_tile_seam", sharpCornerAcrossTileSeam },
};

extern "C" const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
