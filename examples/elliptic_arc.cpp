//-----------------------------------------------------------------------------
// Headless example for the native ELLIPTIC_ARC entity. Builds one editable
// sketch on a rotated, translated workplane, solves it, and writes the
// piecewise-linear outline as SVG. A driver parameter is then edited, the
// same production System solves the sketch again, and the regenerated
// outline is appended as a second polyline.
//
// Copyright 2008-2013 Jonathan Westhauser.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "elliptic.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>

using namespace SolveSpace;

namespace {

constexpr double A = 3.0;
constexpr double B_BEFORE = 1.0;
constexpr double B_AFTER  = 1.9;

struct EditableSketch {
    Sketch sk = {};
    Entity origin = {}, normal = {}, plane = {};
    Group group = {};
    Request request = {};
    Entity *arc = nullptr;

    Vector o, u, v, n;
};

static void RequireFinite(const Vector &p, const char *what) {
    if(!std::isfinite(p.x) || !std::isfinite(p.y) ||
       !std::isfinite(p.z)) {
        throw std::runtime_error(std::string("non-finite ") + what);
    }
}

static EditableSketch BuildSketch() {
    EditableSketch es;

    // A workplane rotated 35 degrees about x and translated off the origin,
    // so the 2d ellipse is arbitrarily oriented in 3d.
    Quaternion q = Quaternion::From(Vector::From(1, 0, 0), 35.0*PI/180.0);
    es.u = q.RotationU();
    es.v = q.RotationV();
    es.n = q.RotationN();
    es.o = Vector::From(0.4, -0.3, 0.6);

    es.origin.h = {100};
    es.origin.type = Entity::Type::POINT_N_COPY;
    es.origin.numPoint = es.o;
    es.origin.sketch = &es.sk;

    es.normal.h = {101};
    es.normal.type = Entity::Type::NORMAL_N_COPY;
    es.normal.numNormal = q;
    es.normal.sketch = &es.sk;

    es.plane.h = {102};
    es.plane.type = Entity::Type::WORKPLANE;
    es.plane.point[0] = es.origin.h;
    es.plane.normal = es.normal.h;
    es.plane.sketch = &es.sk;

    es.sk.entity.Add(&es.origin);
    es.sk.entity.Add(&es.normal);
    es.sk.entity.Add(&es.plane);

    es.group.h = {2};
    es.group.type = Group::Type::DRAWING_WORKPLANE;
    es.group.solved.findToFixTimeout = 1000;

    // Ellipse axes expressed in 3d: U length a, rotated inside the plane;
    // V = N x U * (b/a).
    const double alpha = 25.0*PI/180.0;
    Vector U = es.u.ScaledBy(A*cos(alpha)).Plus(es.v.ScaledBy(A*sin(alpha)));
    Vector V = es.n.Cross(U).ScaledBy(B_BEFORE/A);
    Vector C = es.o.Plus(es.u.ScaledBy(1.0)).Plus(es.v.ScaledBy(-0.5));

    const double thetaS = 40.0*PI/180.0, thetaF = 160.0*PI/180.0;
    Vector start  = C.Plus(U.ScaledBy(cos(thetaS))).Plus(V.ScaledBy(sin(thetaS)));
    Vector finish = C.Plus(U.ScaledBy(cos(thetaF))).Plus(V.ScaledBy(sin(thetaF)));
    Vector axisPt = C.Plus(U);
    for(const Vector &p : {C, start, finish, axisPt, U, V}) RequireFinite(p, "point");

    es.request.h = {10};
    es.request.group = es.group.h;
    es.request.type = Request::Type::ELLIPTIC_ARC;
    es.request.workplane = es.plane.h;
    es.request.Generate(&es.sk, &es.sk.entity, &es.sk.param);

    es.arc = es.sk.GetEntity(es.request.h.entity(0));
    if(es.arc->type != Entity::Type::ELLIPTIC_ARC) {
        throw std::runtime_error("request did not generate an elliptic arc");
    }
    Vector points[4] = {C, start, finish, axisPt};
    for(int i = 0; i < 4; i++) {
        es.sk.GetEntity(es.arc->point[i])->PointForceTo(points[i]);
    }
    es.sk.GetEntity(es.arc->distance)->DistanceForceTo(B_BEFORE);

    // Pin only the center and axis endpoint; the arc endpoints stay free so
    // the native curve equations move them when the driver is edited.
    int pinned[2] = {0, 3};
    for(int i = 0; i < 2; i++) {
        Constraint c = {};
        c.h = {(uint32_t)(20 + i)};
        c.group = es.group.h;
        c.workplane = es.plane.h;
        c.type = Constraint::Type::WHERE_DRAGGED;
        c.ptA = es.arc->point[pinned[i]];
        es.sk.constraint.Add(&c);
    }
    return es;
}

static void Solve(EditableSketch *es, hParam locked = {}) {
    System sys = {};
    for(auto &p : es->sk.param) {
        // Mirror Sketch::WriteEqSystemForGroup: each solve starts from the
        // current parameter values as initial guesses, not as locked values.
        p.known = false;
        p.tag = 0;
        sys.param.Add(&p);
    }
    // A driver parameter is held at its edited value for this solve, the
    // same mechanism a constant named parameter uses. The system keeps its
    // own copy of each Param, so the lock goes on that copy.
    Param *skDriver = nullptr;
    if(locked.v) {
        skDriver = es->sk.GetParam(locked);
        Param *sysDriver = sys.param.FindById(locked);
        sysDriver->val = skDriver->val;
        sysDriver->known = true;
    }
    int dof = -1;
    List<hConstraint> bad = {};
    SolveResult result = sys.Solve(&es->sk, &es->group, &dof, &bad,
                                   false, false, true);
    if(skDriver != nullptr) skDriver->known = false;
    if(result != SolveResult::OKAY || bad.n != 0) {
        throw std::runtime_error("elliptic arc sketch did not solve");
    }
    sys.Clear();
}

static std::vector<Vector> Outline(EditableSketch *es) {
    SBezierList curves = {};
    es->arc->GenerateBezierCurves(&curves);
    if(curves.l.n < 1) throw std::runtime_error("no curves generated");

    std::vector<Vector> points;
    for(int i = 0; i < curves.l.n; i++) {
        const SBezier &sb = curves.l[i];
        if(sb.entity != es->arc->h.v) {
            throw std::runtime_error("curve lost its entity source");
        }
        List<Vector> pwl = {};
        sb.MakePwlInto(&pwl);
        for(int j = 0; j < pwl.n; j++) {
            RequireFinite(pwl[j], "pwl point");
            // Skip the duplicated join point between consecutive segments.
            if(!points.empty() && points.back().Equals(pwl[j])) continue;
            points.push_back(pwl[j]);
        }
        pwl.Clear();
    }
    curves.Clear();
    if(points.size() < 2) throw std::runtime_error("empty outline");
    return points;
}

static std::string Polyline(const std::vector<Vector> &points,
                            const char *phase, const char *color) {
    std::string out =
        "  <polyline data-phase=\"" + std::string(phase) +
        "\" fill=\"none\" stroke=\"" + color + "\" stroke-width=\"0.02\" points=\"";
    char buf[128];
    for(size_t i = 0; i < points.size(); i++) {
        std::snprintf(buf, sizeof(buf), "%s%.6f %.6f",
                      i ? " " : "", points[i].x, points[i].y);
        out += buf;
    }
    out += "\"/>\n";
    return out;
}

} // namespace

int main(int argc, char **argv) {
    if(argc != 2) {
        std::fprintf(stderr, "usage: %s output.svg\n", argv[0]);
        return 2;
    }

    SS.chordTolCalculated = 0.001;
    SS.maxSegments = 256;
    SS.exportMode = false;

    EditableSketch es = BuildSketch();
    Solve(&es);
    std::vector<Vector> before = Outline(&es);

    // Edit the driver: grow the minor semi-axis, then solve the unchanged
    // request/constraint graph again and regenerate the outline. The driver
    // parameter is locked for that solve, the way a constant dimension is.
    hParam minorH = es.sk.GetEntity(es.arc->distance)->param[0];
    es.sk.GetParam(minorH)->val = B_AFTER;
    Solve(&es, minorH);
    std::vector<Vector> after = Outline(&es);

    bool identical = before.size() == after.size();
    if(identical) {
        for(size_t i = 0; i < before.size(); i++) {
            if(!before[i].Equals(after[i])) { identical = false; break; }
        }
    }
    if(identical) throw std::runtime_error("outline did not change");

    double minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
    for(const auto &list : {&before, &after}) {
        for(const Vector &p : *list) {
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        }
    }
    double pad = 0.5;
    double width = (maxX - minX) + 2*pad;
    double height = (maxY - minY) + 2*pad;

    std::ofstream svg(argv[1]);
    if(!svg) throw std::runtime_error("cannot open output SVG");
    svg << "<svg xmlns=\"http://www.w3.org/2000/svg\""
           " viewBox=\"" << (minX - pad) << " " << (minY - pad)
        << " " << width << " " << height << "\">\n";
    svg << Polyline(before, "before", "#1f77b4");
    svg << Polyline(after,  "after",  "#d62728");
    svg << "</svg>\n";
    if(!svg) throw std::runtime_error("failed to write SVG");

    std::printf("ELLIPTIC_ARC_EXAMPLE before=%zu after=%zu svg=%s\n",
                before.size(), after.size(), argv[1]);

    es.sk.entity.Clear();
    es.sk.param.Clear();
    es.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}
