
#include "../msdfgen.h"

#include <cmath>
#include <vector>
#include "edge-selectors.h"
#include "contour-combiners.h"
#include "ShapeDistanceFinder.h"
#include "msdf-error-correction.h"
#include "equation-solver.h"

namespace msdfgen {

// Maximum number of bisections a single edge is allowed to be split into. The convex-hull chord bound
// shrinks quadratically with piece length for a smooth rational curve, so even strongly curved
// perspective edges converge well before this limit; hitting it means the tolerance cannot be
// guaranteed and the whole generation is refused.
#define MSDFGEN_PROJECTIVE_MAX_SUBDIVISIONS 24

// The stock median error correction only inspects the 8 direct neighbor texels (and marks the four
// texels around a corner), so a one-texel guard band gives a sub-rectangle exactly the same correction
// neighborhood as a full-bitmap generation.
#define MSDFGEN_PROJECTIVE_GUARD_BAND 1

ProjectiveMTSDFConfig::ProjectiveMTSDFConfig()
    : range(8), curveTolerance(.25), minDenominator(1e-12), overlapSupport(true), errorCorrection() { }

namespace {

/// Row-major 3x3 homography acting on homogeneous shape coordinates (x, y, 1).
class Homography {
public:
    double m[9];

    explicit Homography(const double matrix[9]) {
        for (int i = 0; i < 9; ++i)
            m[i] = matrix[i];
    }

    inline double weight(double x, double y) const {
        return m[6]*x+m[7]*y+m[8];
    }

    inline Point2 apply(double x, double y) const {
        double w = weight(x, y);
        return Point2((m[0]*x+m[1]*y+m[2])/w, (m[3]*x+m[4]*y+m[5])/w);
    }

    inline Point2 apply(const Point2 &p) const {
        return apply(p.x, p.y);
    }

    // A singular homography has no projective meaning and cannot be inverted safely.
    bool isNonSingular() const {
        double det =
            m[0]*(m[4]*m[8]-m[5]*m[7])-
            m[1]*(m[3]*m[8]-m[5]*m[6])+
            m[2]*(m[3]*m[7]-m[4]*m[6]);
        return det != 0;
    }
};

// A homogeneous control point (X, Y, W) of the rational Bezier obtained by projecting a source edge.
struct HPoint {
    double x, y, w;
};

inline HPoint toHomogeneous(const Point2 &p, const Homography &h) {
    HPoint q;
    q.x = h.m[0]*p.x+h.m[1]*p.y+h.m[2];
    q.y = h.m[3]*p.x+h.m[4]*p.y+h.m[5];
    q.w = h.weight(p.x, p.y);
    return q;
}

inline Point2 dehomogenize(const HPoint &q) {
    return Point2(q.x/q.w, q.y/q.w);
}

// The homogeneous denominator w(t) along a degree-1/2/3 Bezier edge is a polynomial of the same degree,
// expressed in Bernstein form with weights W_i sampled at the edge's control points.
struct DenominatorPolynomial {
    int degree;
    double w[4];

    explicit DenominatorPolynomial(int degree = 0) : degree(degree) {
        w[0] = w[1] = w[2] = w[3] = 1;
    }

    static DenominatorPolynomial fromEdge(const EdgeSegment &edge, const Homography &h) {
        DenominatorPolynomial d(edge.type());
        const Point2 *p = edge.controlPoints();
        for (int i = 0; i <= d.degree; ++i)
            d.w[i] = h.weight(p[i].x, p[i].y);
        return d;
    }

    // Strict lower bound of w(t) for t in [0, 1], i.e. the safety bound required on the whole edge.
    // The Bernstein coefficients bracket the polynomial range; interior stationary points are solved
    // exactly so the bound is not a sampling estimate.
    double minOnUnitInterval() const {
        double mn = w[0];
        for (int i = 1; i <= degree; ++i)
            if (w[i] < mn)
                mn = w[i];
        if (degree == 1)
            return mn;
        if (degree == 2) {
            double a = w[0]-2*w[1]+w[2];
            double b = 2*(w[1]-w[0]);
            if (a != 0) {
                double t = -b/(2*a);
                if (t > 0 && t < 1) {
                    double v = (1-t)*(1-t)*w[0]+2*(1-t)*t*w[1]+t*t*w[2];
                    if (v < mn)
                        mn = v;
                }
            }
            return mn;
        }
        // Cubic: differentiate the power-basis expansion and solve the quadratic derivative.
        double a = -w[0]+3*w[1]-3*w[2]+w[3];
        double b = 3*w[0]-6*w[1]+3*w[2];
        double c = -3*w[0]+3*w[1];
        double roots[2];
        int n = solveQuadratic(roots, a, b, c);
        for (int i = 0; i < n; ++i) {
            double t = roots[i];
            if (t > 0 && t < 1) {
                double mt = 1-t;
                double v = mt*mt*mt*w[0]+3*mt*mt*t*w[1]+3*mt*t*t*w[2]+t*t*t*w[3];
                if (v < mn)
                    mn = v;
            }
        }
        return mn;
    }
};

double distanceToSegmentPoint(const Point2 &p, const Point2 &a, const Point2 &b) {
    Vector2 ab = b-a;
    double len2 = dotProduct(ab, ab);
    double param = len2 != 0 ? clamp(dotProduct(p-a, ab)/len2, 0.0, 1.0) : 0;
    return (p-mix(a, b, param)).length();
}

// Rigorous upper bound (in projected target texels) of the deviation between a rational Bezier piece
// and the chord joining its endpoints. A rational Bezier with positive weights lies in the convex hull
// of its dehomogenized control points, and distance to a convex set (the chord segment) is a convex
// function, so every curve point is at most the maximum control-point-to-chord distance away.
double rationalChordBound(const HPoint *q, int degree) {
    Point2 a = dehomogenize(q[0]);
    Point2 b = dehomogenize(q[degree]);
    double bound = 0;
    for (int i = 1; i < degree; ++i)
        bound = max(bound, distanceToSegmentPoint(dehomogenize(q[i]), a, b));
    return bound;
}

// de Casteljau subdivision of a homogeneous rational Bezier at parameter t.
void splitRationalBezier(const HPoint *q, int degree, double t, HPoint *left, HPoint *right) {
    HPoint tmp[4];
    for (int i = 0; i <= degree; ++i)
        tmp[i] = q[i];
    left[0] = q[0];
    right[degree] = q[degree];
    for (int k = 1; k <= degree; ++k) {
        for (int i = 0; i <= degree-k; ++i) {
            tmp[i].x = (1-t)*tmp[i].x+t*tmp[i+1].x;
            tmp[i].y = (1-t)*tmp[i].y+t*tmp[i+1].y;
            tmp[i].w = (1-t)*tmp[i].w+t*tmp[i+1].w;
        }
        left[k] = tmp[0];
        right[degree-k] = tmp[degree-k];
    }
}

// Recursively emits chord pieces. The convex-hull bound is re-evaluated on every piece, so the
// tolerance is enforced on the union of pieces, i.e. the entire edge, rather than a single level.
bool tessellateRational(std::vector<Point2> &out, const HPoint *q, int degree, double tolerance, int depthLeft) {
    if (depthLeft < 0)
        return false;
    if (rationalChordBound(q, degree) <= tolerance) {
        out.push_back(dehomogenize(q[degree]));
        return true;
    }
    HPoint left[4], right[4];
    splitRationalBezier(q, degree, .5, left, right);
    return tessellateRational(out, left, degree, tolerance, depthLeft-1)
        && tessellateRational(out, right, degree, tolerance, depthLeft-1);
}

// Tessellates one projected edge into a polyline. Projective maps send line segments to line segments,
// so linear edges need no subdivision and carry zero approximation error.
bool tessellateProjectedEdge(std::vector<Point2> &out, const EdgeSegment &edge, const Homography &h, double tolerance) {
    int degree = edge.type();
    HPoint q[4];
    const Point2 *p = edge.controlPoints();
    for (int i = 0; i <= degree; ++i)
        q[i] = toHomogeneous(p[i], h);
    out.push_back(dehomogenize(q[0]));
    if (degree == LinearSegment::EDGE_TYPE) {
        out.push_back(dehomogenize(q[1]));
        return true;
    }
    return tessellateRational(out, q, degree, tolerance, MSDFGEN_PROJECTIVE_MAX_SUBDIVISIONS);
}

// Projects and tessellates the whole shape, preserving contour structure and edge colors.
// Returns false with an empty destination when a denominator is unsafe or the tolerance is unmet.
bool buildProjectedShape(Shape &dest, const Shape &shape, const Homography &h, double minDenominator, double tolerance) {
    dest.contours.clear();
    dest.inverseYAxis = shape.inverseYAxis;
    for (std::vector<Contour>::const_iterator contour = shape.contours.begin(); contour != shape.contours.end(); ++contour) {
        if (contour->edges.empty())
            continue;
        dest.addContour();
        Contour &outContour = dest.contours.back();
        for (std::vector<EdgeHolder>::const_iterator edge = contour->edges.begin(); edge != contour->edges.end(); ++edge) {
            // The homogeneous denominator must admit a positive safety lower bound on the entire edge.
            DenominatorPolynomial denominator = DenominatorPolynomial::fromEdge(**edge, h);
            if (!(denominator.minOnUnitInterval() >= minDenominator))
                return false;
            std::vector<Point2> polyline;
            if (!tessellateProjectedEdge(polyline, **edge, h, tolerance))
                return false;
            // Every piece inherits the source edge color, preserving the RGB channel semantics.
            for (size_t i = 1; i < polyline.size(); ++i)
                outContour.addEdge(EdgeHolder(polyline[i-1], polyline[i], (*edge)->color));
        }
    }
    return dest.validate();
}

// Distance-to-pixel conversion matching the stock MTSDF generator: RGB carry the per-color signed
// distances, alpha the true signed distance, both mapped through the target-texel range.
class ProjectivePixelConversion {
    DistanceMapping mapping;
public:
    inline explicit ProjectivePixelConversion(DistanceMapping mapping) : mapping(mapping) { }
    inline void operator()(float *pixels, const MultiAndTrueDistance &distance) const {
        pixels[0] = float(mapping(distance.r));
        pixels[1] = float(mapping(distance.g));
        pixels[2] = float(mapping(distance.b));
        pixels[3] = float(mapping(distance.a));
    }
};

// Rasterizes the projected shape into a bitmap section. Pixel (x, y) samples the absolute texture
// coordinate textureOrigin+(x+.5, y+.5), which is what lets any sub-rectangle share one texture origin.
template <class ContourCombiner>
void renderProjected(BitmapSection<float, 4> output, const Shape &projectedShape, const Point2 &textureOrigin, const DistanceMapping &mapping) {
    ProjectivePixelConversion pixelConversion(mapping);
    output.reorient(projectedShape.getYAxisOrientation());
    ShapeDistanceFinder<ContourCombiner> distanceFinder(projectedShape);
    int xDirection = 1;
    for (int y = 0; y < output.height; ++y) {
        int x = xDirection < 0 ? output.width-1 : 0;
        for (int col = 0; col < output.width; ++col) {
            Point2 texturePoint = textureOrigin+Point2(x+.5, y+.5);
            MultiAndTrueDistance distance = distanceFinder.distance(texturePoint);
            pixelConversion(output(x, y), distance);
            x += xDirection;
        }
        xDirection = -xDirection;
    }
}

// Copies the interior of the guard-band bitmap into the caller's section, honoring Y-axis orientation.
void copyInterior(const Bitmap<float, 4> &padded, BitmapSection<float, 4> destination, YAxisOrientation interiorOrientation) {
    BitmapSection<float, 4> dst = destination;
    dst.reorient(interiorOrientation);
    for (int y = 0; y < dst.height; ++y)
        for (int x = 0; x < dst.width; ++x) {
            const float *src = padded(x+MSDFGEN_PROJECTIVE_GUARD_BAND, y+MSDFGEN_PROJECTIVE_GUARD_BAND);
            float *out = dst(x, y);
            out[0] = src[0];
            out[1] = src[1];
            out[2] = src[2];
            out[3] = src[3];
        }
}

} // namespace

bool generateProjectiveMTSDF(const BitmapSection<float, 4> &output, const Shape &shape, const double homography[9], const Point2 &textureOrigin, const ProjectiveMTSDFConfig &config) {
    if (!output.pixels || output.width <= 0 || output.height <= 0)
        return false;
    if (!(config.curveTolerance > 0) || !(config.minDenominator > 0) || config.range.upper <= config.range.lower)
        return false;

    Homography h(homography);
    if (!h.isNonSingular())
        // Explicit refusal before touching any output pixel.
        return false;

    Shape projectedShape;
    if (!buildProjectedShape(projectedShape, shape, h, config.minDenominator, config.curveTolerance))
        // Unsafe denominator or unmeetable tolerance: the whole output stays untouched.
        return false;

    // The tessellation guarantees a Hausdorff distance of at most curveTolerance (target texels)
    // between each exact rational edge and its polyline. Since the signed-distance-to-a-curve function
    // is 1-Lipschitz, the encoded signed distances differ from the exact projected distances by at
    // most the same tolerance at every texel.

    // Render into a guard-band-enlarged bitmap so the median error correction has the same neighbor
    // texels available for a sub-rectangle as for a full bitmap.
    Bitmap<float, 4> padded(output.width+2*MSDFGEN_PROJECTIVE_GUARD_BAND, output.height+2*MSDFGEN_PROJECTIVE_GUARD_BAND);
    Point2 paddedOrigin = textureOrigin-Point2(MSDFGEN_PROJECTIVE_GUARD_BAND, MSDFGEN_PROJECTIVE_GUARD_BAND);
    DistanceMapping mapping(config.range);
    BitmapSection<float, 4> paddedSection = static_cast<BitmapSection<float, 4> >(padded);
    if (config.overlapSupport)
        renderProjected<OverlappingContourCombiner<MultiAndTrueDistanceSelector> >(paddedSection, projectedShape, paddedOrigin, mapping);
    else
        renderProjected<SimpleContourCombiner<MultiAndTrueDistanceSelector> >(paddedSection, projectedShape, paddedOrigin, mapping);

    // Identity scale: the projected outline already lives in absolute target-texel coordinates.
    // The translation shifts by the padded origin, so correction uses one shared texture space.
    Projection textureProjection(Vector2(1, 1), -paddedOrigin);
    MSDFGeneratorConfig generatorConfig(config.overlapSupport, config.errorCorrection);
    msdfErrorCorrection(paddedSection, projectedShape, textureProjection, config.range, generatorConfig);

    copyInterior(padded, output, projectedShape.getYAxisOrientation());
    return true;
}

}
