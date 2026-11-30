//-----------------------------------------------------------------------------
// A headless, editable elliptic-arc sketch. It builds one native elliptic arc
// in a workplane, drives the major semi-axis with a point-to-point distance
// constraint, solves with the real System, and turns the resulting rational
// quadratic curves into piecewise-linear polylines. It then edits the driving
// dimension, solves again, and writes both the before and after outlines to an
// SVG file as two differently phased polylines.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "elliptic.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace SolveSpace;

namespace {

void CheckFinite(Vector v) {
    if(!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
        throw std::runtime_error("non-finite vector in elliptic arc sketch");
    }
}

// One fully self-contained editable sketch.
class EllipticArcSketch {
public:
    Sketch sk = {};
    Group g = {};
    Entity origin = {}, normal = {}, plane = {};
    Entity *ellipse = nullptr;
    Constraint *driver = nullptr;

    EllipticArcSketch() {
        origin.h = {100};
        origin.type = Entity::Type::POINT_N_COPY;
        origin.numPoint = Vector::From(0, 0, 0);
        origin.sketch = &sk;

        normal.h = {101};
        normal.type = Entity::Type::NORMAL_N_COPY;
        normal.numNormal = Quaternion::From(1, 0, 0, 0);
        normal.sketch = &sk;

        plane.h = {102};
        plane.type = Entity::Type::WORKPLANE;
        plane.point[0] = origin.h;
        plane.normal = normal.h;
        plane.sketch = &sk;

        sk.entity.Add(&origin);
        sk.entity.Add(&normal);
        sk.entity.Add(&plane);

        g.h = {2};
        g.type = Group::Type::DRAWING_WORKPLANE;
        g.solved.findToFixTimeout = 1000;

        Request r = {};
        r.h = {10};
        r.group = g.h;
        r.type = Request::Type::ELLIPTIC_ARC;
        r.workplane = plane.h;
        r.Generate(&sk, &sk.entity, &sk.param);
        ellipse = sk.GetEntity(r.h.entity(0));

        // A non-circular ellipse, with both contacts well off the axis ends.
        double a = 3.0, b = 2.0;
        double thetaStart = 0.6, sweep = 2.1, thetaFinish = thetaStart + sweep;
        Vector c = Vector::From(1, 1, 0);
        Vector u = Vector::From(a, 0, 0);
        Vector v = Vector::From(0, b, 0);
        Vector start = c.Plus(u.ScaledBy(cos(thetaStart)))
                        .Plus(v.ScaledBy(sin(thetaStart)));
        Vector finish = c.Plus(u.ScaledBy(cos(thetaFinish)))
                         .Plus(v.ScaledBy(sin(thetaFinish)));

        sk.GetEntity(ellipse->point[0])->PointForceTo(c);
        sk.GetEntity(ellipse->point[1])->PointForceTo(start);
        sk.GetEntity(ellipse->point[2])->PointForceTo(finish);
        sk.GetEntity(ellipse->point[3])->PointForceTo(c.Plus(u));
        sk.GetEntity(ellipse->distance)->DistanceForceTo(b);

        // Fix the center and endpoints, leaving the axis endpoint and minor
        // radius to be determined by the entity equations and the driver.
        for(int i = 0; i < 3; i++) {
            Constraint drag = {};
            drag.h = {static_cast<uint32_t>(40 + i)};
            drag.group = g.h;
            drag.workplane = plane.h;
            drag.type = Constraint::Type::WHERE_DRAGGED;
            drag.ptA = ellipse->point[i];
            sk.constraint.Add(&drag);
        }

        Constraint dim = {};
        dim.h = {50};
        dim.group = g.h;
        dim.workplane = plane.h;
        dim.type = Constraint::Type::PT_PT_DISTANCE;
        dim.ptA = ellipse->point[0];
        dim.ptB = ellipse->point[3];
        dim.valA = a;
        sk.constraint.Add(&dim);
        driver = sk.GetConstraint(dim.h);
    }

    ~EllipticArcSketch() {
        sk.entity.Clear();
        sk.param.Clear();
        sk.constraint.Clear();
        Platform::FreeAllTemporary();
    }

    void Solve() {
        System sys = {};
        for(auto &p : sk.param) {
            // Mirror Sketch::WriteEqSystemForGroup(): start each solving
            // parameter from its current value and mark it unknown.
            p.known = false;
            sys.param.Add(&p);
        }
        int dof = -1;
        List<hConstraint> bad = {};
        SolveResult result = sys.Solve(&sk, &g, &dof, &bad, false, false, true);
        if(result != SolveResult::OKAY || bad.n != 0 || dof != 0) {
            sys.Clear();
            throw std::runtime_error("elliptic arc sketch did not solve cleanly");
        }
        sys.Clear();
    }

    // Freshly generate the rational curves and linearize them; no cached
    // control points are reused, so an edited parameter always shows through.
    List<Vector> Polyline() {
        SBezierList curves = {};
        ellipse->GenerateBezierCurves(&curves);
        if(curves.l.IsEmpty()) throw std::runtime_error("no output curves");

        List<Vector> points = {};
        for(const SBezier &sb : curves.l) {
            sb.MakePwlInto(&points);
            CheckFinite(sb.Start());
            CheckFinite(sb.Finish());
        }
        for(const Vector &p : points) CheckFinite(p);
        curves.Clear();
        return points;
    }

    void SetMajorRadius(double value) {
        driver->valA = value;
    }
};

std::string PolylinePoints(const List<Vector> &points) {
    std::ostringstream out;
    for(int i = 0; i < points.n; i++) {
        if(i) out << ' ';
        out << points[i].x << ',' << points[i].y;
    }
    return out.str();
}

// Simple world-to-SVG transform: flip Y and add a margin, keeping mm units.
std::string Transform(double margin, double height) {
    std::ostringstream out;
    out << "translate(" << margin << "," << (height - margin) << ") scale(20,-20)";
    return out.str();
}

} // namespace

int main(int argc, char **argv) {
    if(argc != 2) {
        std::fprintf(stderr, "usage: %s output.svg\n", argv[0]);
        return 2;
    }

    SS.chordTolCalculated = 0.001;
    SS.maxSegments = 128;

    EllipticArcSketch sketch;
    sketch.Solve();
    List<Vector> before = sketch.Polyline();
    if(before.n < 3) throw std::runtime_error("before polyline is empty");

    // Edit the driving dimension and re-solve; the contour must move.
    sketch.SetMajorRadius(3.7);
    sketch.Solve();
    List<Vector> after = sketch.Polyline();
    if(after.n < 3) throw std::runtime_error("after polyline is empty");

    bool changed = false;
    int common = std::min(before.n, after.n);
    for(int i = 0; i < common; i++) {
        if(before[i].Minus(after[i]).Magnitude() > 1.0e-6) changed = true;
    }
    if(!changed) throw std::runtime_error("edit did not change the contour");

    const double width = 160.0, height = 120.0;
    std::ofstream svg(argv[1]);
    if(!svg) throw std::runtime_error("cannot open output svg");

    svg << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << width
        << "\" height=\"" << height << "\" viewBox=\"0 0 " << width << ' '
        << height << "\">\n";
    svg << "  <g transform=\"" << Transform(10.0, height) << "\">\n";
    svg << "    <polyline data-phase=\"before\" fill=\"none\" stroke=\"#1f5fbf\" "
           "stroke-width=\"0.08\" points=\"" << PolylinePoints(before) << "\"/>\n";
    svg << "    <polyline data-phase=\"after\" fill=\"none\" stroke=\"#bf2f1f\" "
           "stroke-width=\"0.08\" points=\"" << PolylinePoints(after) << "\"/>\n";
    svg << "  </g>\n</svg>\n";
    svg.close();
    if(!svg) throw std::runtime_error("failed writing svg");

    int beforeCount = before.n, afterCount = after.n;
    before.Clear();
    after.Clear();
    std::printf("ELLIPTIC_ARC_SVG before=%d after=%d\n", beforeCount, afterCount);
    return 0;
}
