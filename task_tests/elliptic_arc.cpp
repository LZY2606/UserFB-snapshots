//-----------------------------------------------------------------------------
// Regression tests for the native elliptic arc: its request/entity mapping,
// the symbolic on-ellipse equations inside the real System, the extended
// tangent constraints, and the rational quadratic output curves. Everything
// drives the production Request/System/SBezier code; no geometry is sampled
// into polylines before solving.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "elliptic.h"
#include "check.h"

#include <cmath>

using namespace SolveSpace;

namespace {

constexpr double EPS = 1.0e-6;

bool Finite(Vector v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vector Norm(Vector v) {
    return v.WithMagnitude(1.0);
}

// A workplane whose origin and orientation quaternion may be chosen freely,
// so the same sketch can be exercised in a rotated/translated 3d plane.
struct Plane {
    Sketch *sk;
    Entity origin = {}, normal = {}, plane = {};

    Plane(Sketch *sketch, Vector offset, Quaternion q) : sk(sketch) {
        origin.h = {100};
        origin.type = Entity::Type::POINT_N_COPY;
        origin.numPoint = offset;
        origin.sketch = sk;

        normal.h = {101};
        normal.type = Entity::Type::NORMAL_N_COPY;
        normal.numNormal = q;
        normal.sketch = sk;

        plane.h = {102};
        plane.type = Entity::Type::WORKPLANE;
        plane.point[0] = origin.h;
        plane.normal = normal.h;
        plane.sketch = sk;

        sk->entity.Add(&origin);
        sk->entity.Add(&normal);
        sk->entity.Add(&plane);
    }
};

struct GroupAndPlane {
    Sketch sk = {};
    Group g = {};
    Plane plane;

    GroupAndPlane(Vector offset = Vector::From(0, 0, 0),
                  Quaternion q = Quaternion::From(1, 0, 0, 0))
        : plane(&sk, offset, q) {
        g.h = {2};
        g.type = Group::Type::DRAWING_WORKPLANE;
        g.solved.findToFixTimeout = 1000;
    }

    ~GroupAndPlane() {
        sk.entity.Clear();
        sk.param.Clear();
        sk.constraint.Clear();
        Platform::FreeAllTemporary();
    }
};

// Generate a request of the given type in the shared workplane and return its
// primary entity. The generated points/normals/distances land in the sketch.
Entity *AddRequestEntity(GroupAndPlane &gp, Request::Type type, uint32_t reqId,
                         int extraPoints = 0) {
    Request r = {};
    r.h = {reqId};
    r.group = gp.g.h;
    r.type = type;
    r.workplane = gp.plane.plane.h;
    r.extraPoints = extraPoints;
    r.Generate(&gp.sk, &gp.sk.entity, &gp.sk.param);
    return gp.sk.GetEntity(r.h.entity(0));
}

void ForcePoint(GroupAndPlane &gp, hEntity p, Vector world) {
    gp.sk.GetEntity(p)->PointForceTo(world);
}

uint32_t NextConstraintHandle = 50;

void AddConstraint(GroupAndPlane &gp, Constraint c) {
    c.h = {NextConstraintHandle++};
    c.group = gp.g.h;
    c.workplane = gp.plane.plane.h;
    gp.sk.constraint.Add(&c);
}

void DragPoint(GroupAndPlane &gp, hEntity p) {
    Constraint c = {};
    c.type = Constraint::Type::WHERE_DRAGGED;
    c.ptA = p;
    AddConstraint(gp, c);
}

SolveResult RunSolve(GroupAndPlane &gp, int *dof, List<hConstraint> *bad) {
    System sys = {};
    for(auto &p : gp.sk.param) {
        // Mirror Sketch::WriteEqSystemForGroup(): each solving parameter
        // starts from its current sketch value and is treated as unknown.
        p.known = false;
        sys.param.Add(&p);
    }
    SolveResult result = sys.Solve(&gp.sk, &gp.g, dof, bad, false, false, true);
    sys.Clear();
    return result;
}

// Build the canonical off-axis ellipse: a = 3, b = 2, start at thetaStart
// and a sweep of 2.1 rad, so both contacts sit well away from the axis ends.
struct EllipseSpec {
    Vector center, axisU, axisV, start, finish, axisPoint;
    double a, b, thetaStart, sweep;
};

EllipseSpec MakeSpec(Quaternion q = Quaternion::From(1, 0, 0, 0),
                     Vector offset = Vector::From(0, 0, 0)) {
    Vector u = q.RotationU(), v = q.RotationV();
    EllipseSpec s;
    s.a = 3.0;
    s.b = 2.0;
    s.thetaStart = 0.6;
    s.sweep = 2.1;
    double thetaFinish = s.thetaStart + s.sweep;

    s.center = offset;
    s.axisU = u.ScaledBy(s.a);
    s.axisV = v.ScaledBy(s.b);
    s.axisPoint = s.center.Plus(s.axisU);
    s.start = s.center.Plus(s.axisU.ScaledBy(cos(s.thetaStart)))
                       .Plus(s.axisV.ScaledBy(sin(s.thetaStart)));
    s.finish = s.center.Plus(s.axisU.ScaledBy(cos(thetaFinish)))
                        .Plus(s.axisV.ScaledBy(sin(thetaFinish)));
    return s;
}

Entity *MakeEllipticArc(GroupAndPlane &gp, const EllipseSpec &s, uint32_t reqId = 10) {
    Entity *e = AddRequestEntity(gp, Request::Type::ELLIPTIC_ARC, reqId);
    ForcePoint(gp, e->point[0], s.center);
    ForcePoint(gp, e->point[1], s.start);
    ForcePoint(gp, e->point[2], s.finish);
    ForcePoint(gp, e->point[3], s.axisPoint);
    gp.sk.GetEntity(e->distance)->DistanceForceTo(s.b);
    return e;
}

// Independent implicit ellipse F(P), re-derived from the raw frame vectors
// rather than read back through the new interface.
double ImplicitResidual(Vector p, const EllipticArcFrame &f) {
    double a = f.axisU.Magnitude(), b = f.axisV.Magnitude();
    Vector d = p.Minus(f.center);
    double x = d.Dot(f.axisU) / (a * a);
    double y = d.Dot(f.axisV) / (b * b);
    return x * x + y * y - 1.0;
}

// Independent gradient of the same implicit equation.
Vector ImplicitGradient(Vector p, const EllipticArcFrame &f) {
    double a = f.axisU.Magnitude(), b = f.axisV.Magnitude();
    Vector d = p.Minus(f.center);
    double x = d.Dot(f.axisU) / (a * a);
    double y = d.Dot(f.axisV) / (b * b);
    return f.axisU.ScaledBy(2.0 * x / (a * a))
        .Plus(f.axisV.ScaledBy(2.0 * y / (b * b)));
}

// The analytic tangent dP/dtheta at a parameter angle.
Vector AnalyticTangent(const EllipseSpec &s, double theta) {
    return s.axisU.ScaledBy(-sin(theta)).Plus(s.axisV.ScaledBy(cos(theta)));
}

} // namespace

//--------------------------- entity_solver group -----------------------------

static int BareArcDofAndImplicit() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *e = MakeEllipticArc(gp, s);

    int dof = -1;
    List<hConstraint> bad = {};
    SolveResult result = RunSolve(gp, &dof, &bad);
    TASK_CHECK(result == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);
    // Four 2d points (8 params) plus the minor radius (1), minus the two
    // independent on-ellipse entity equations.
    TASK_CHECK(dof == 7);

    // The native entity kept its workplane normal and distance entities.
    TASK_CHECK(e->normal.v != 0 && e->distance.v != 0);
    TASK_CHECK(e->type == Entity::Type::ELLIPTIC_ARC);

    // After solving, both defining endpoints still lie on the same ellipse.
    EllipticArcFrame f = GetEllipticArcFrame(*e);
    TASK_CHECK(Finite(f.center) && Finite(f.axisU) && Finite(f.axisV));
    TASK_CHECK(std::abs(f.axisU.Magnitude() - s.a) < EPS);
    TASK_CHECK(std::abs(f.axisV.Magnitude() - s.b) < EPS);
    TASK_CHECK(std::abs(f.start - s.thetaStart) < EPS);
    TASK_CHECK(std::abs(f.sweep - s.sweep) < EPS);

    Vector gotStart = gp.sk.GetEntity(e->point[1])->PointGetNum();
    Vector gotFinish = gp.sk.GetEntity(e->point[2])->PointGetNum();
    TASK_CHECK(Finite(gotStart) && Finite(gotFinish));
    TASK_CHECK(std::abs(ImplicitResidual(gotStart, f)) < EPS);
    TASK_CHECK(std::abs(ImplicitResidual(gotFinish, f)) < EPS);

    // The symbolic tangent, evaluated through the sketch, matches the analytic
    // derivative at both ends and is not a center-to-endpoint radius vector.
    for(bool finish : {false, true}) {
        ExprVector et = e->EllipticArcTangentExprs(finish);
        Vector tv = Vector::From(gp.sk.Evaluate(et.x), gp.sk.Evaluate(et.y),
                                 gp.sk.Evaluate(et.z));
        double theta = f.start + (finish ? f.sweep : 0.0);
        Vector want = AnalyticTangent(s, theta);
        TASK_CHECK(Finite(tv));
        TASK_CHECK(tv.Minus(want).Magnitude() < EPS);
        Vector radial = (finish ? gotFinish : gotStart).Minus(f.center);
        TASK_CHECK(std::abs(Norm(tv).Dot(Norm(radial))) < 0.9);
    }
    bad.Clear();
    return 0;
}

static int DrivenEditThroughDimension() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *e = MakeEllipticArc(gp, s);

    // Fix the center and both endpoints; the major endpoint and the minor
    // radius are then driven by the entity equations plus a radius dimension.
    DragPoint(gp, e->point[0]);
    DragPoint(gp, e->point[1]);
    DragPoint(gp, e->point[2]);

    Constraint dim = {};
    dim.type = Constraint::Type::PT_PT_DISTANCE;
    dim.ptA = e->point[0];
    dim.ptB = e->point[3];
    dim.valA = s.a;
    AddConstraint(gp, dim);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);
    TASK_CHECK(dof == 0);

    Entity *axis = gp.sk.GetEntity(e->point[3]);
    double bBefore = gp.sk.GetEntity(e->distance)->DistanceGetNum();
    Vector axisBefore = axis->PointGetNum();
    TASK_CHECK(std::isfinite(bBefore));

    // Edit the driving dimension; the semi-axis endpoint and minor radius
    // must be re-solved, and the dragged endpoints stay on the new ellipse.
    Constraint *saved = nullptr;
    for(auto &c : gp.sk.constraint) {
        if(c.type == Constraint::Type::PT_PT_DISTANCE) saved = &c;
    }
    TASK_CHECK(saved != nullptr);
    saved->valA = 3.4;

    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(dof == 0);

    Vector axisAfter = axis->PointGetNum();
    double bAfter = gp.sk.GetEntity(e->distance)->DistanceGetNum();
    TASK_CHECK(std::isfinite(bAfter) && Finite(axisAfter));
    TASK_CHECK(std::abs(axisAfter.Minus(gp.sk.GetEntity(e->point[0])->PointGetNum())
                                .Magnitude() - 3.4) < 1.0e-5);
    // Something actually moved in response to the driver.
    TASK_CHECK(axisAfter.Minus(axisBefore).Magnitude() > 1.0e-4 ||
               std::abs(bAfter - bBefore) > 1.0e-4);

    EllipticArcFrame f = GetEllipticArcFrame(*e);
    Vector start = gp.sk.GetEntity(e->point[1])->PointGetNum();
    Vector finish = gp.sk.GetEntity(e->point[2])->PointGetNum();
    TASK_CHECK(std::abs(ImplicitResidual(start, f)) < EPS);
    TASK_CHECK(std::abs(ImplicitResidual(finish, f)) < EPS);
    bad.Clear();
    return 0;
}

static int CoincidentEndpointsFullTurn() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *e = MakeEllipticArc(gp, s);
    // Force the two endpoints together to describe a complete revolution.
    ForcePoint(gp, e->point[2], s.start);

    Constraint coin = {};
    coin.type = Constraint::Type::POINTS_COINCIDENT;
    coin.ptA = e->point[1];
    coin.ptB = e->point[2];
    AddConstraint(gp, coin);

    DragPoint(gp, e->point[0]);
    DragPoint(gp, e->point[3]);

    int dof = -1;
    List<hConstraint> bad = {};
    // With coincident endpoints the entity emits a single on-ellipse equation,
    // so the sketch must solve cleanly rather than report redundancy. Nine
    // unknowns (eight point coordinates plus the minor radius) minus seven
    // independent equations leave two degrees of freedom.
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);
    TASK_CHECK(dof == 2);

    EllipticArcFrame f = GetEllipticArcFrame(*e);
    TASK_CHECK(std::abs(f.sweep - 2.0 * PI) < 1.0e-5);
    bad.Clear();
    return 0;
}

//------------------------------ tangency group -------------------------------

static int LineTangentOffAxis() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *ell = MakeEllipticArc(gp, s);
    DragPoint(gp, ell->point[0]);
    DragPoint(gp, ell->point[3]);
    DragPoint(gp, ell->point[1]);

    // A line starting at the ellipse start, initialized along the analytic
    // tangent (which is deliberately not a radius direction).
    Entity *line = AddRequestEntity(gp, Request::Type::LINE_SEGMENT, 20);
    Vector tangent = AnalyticTangent(s, s.thetaStart).WithMagnitude(2.0);
    ForcePoint(gp, line->point[0], s.start);
    ForcePoint(gp, line->point[1], s.start.Plus(tangent));

    Constraint meet = {};
    meet.type = Constraint::Type::POINTS_COINCIDENT;
    meet.ptA = line->point[0];
    meet.ptB = ell->point[1];
    AddConstraint(gp, meet);

    Constraint tan = {};
    tan.type = Constraint::Type::ARC_LINE_TANGENT;
    tan.entityA = ell->h;
    tan.entityB = line->h;
    tan.other = false; // start endpoint
    AddConstraint(gp, tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    Vector l0 = gp.sk.GetEntity(line->point[0])->PointGetNum();
    Vector l1 = gp.sk.GetEntity(line->point[1])->PointGetNum();
    Vector lineDir = Norm(l1.Minus(l0));
    Vector want = Norm(AnalyticTangent(s, s.thetaStart));
    TASK_CHECK(Finite(l0) && Finite(l1));
    TASK_CHECK(std::abs(lineDir.Dot(want)) > 1.0 - 1.0e-5);

    // Confirm the contact really is away from either axis end.
    TASK_CHECK(std::abs(cos(s.thetaStart)) > 0.3 && std::abs(sin(s.thetaStart)) > 0.3);
    bad.Clear();
    return 0;
}

static int CircleArcTangentOffAxis() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *ell = MakeEllipticArc(gp, s);
    // Fix the ellipse center and both endpoints; the axis endpoint and minor
    // radius are then determined by the on-ellipse entity equations.
    DragPoint(gp, ell->point[0]);
    DragPoint(gp, ell->point[1]);
    DragPoint(gp, ell->point[2]);

    // Put a circular arc whose start coincides with the ellipse finish, and
    // whose center lies on the ellipse normal there.
    double thetaFinish = s.thetaStart + s.sweep;
    Vector normalDir = Norm(s.axisU.ScaledBy(cos(thetaFinish) / (s.a * s.a))
                           .Plus(s.axisV.ScaledBy(sin(thetaFinish) / (s.b * s.b))));
    double radius = 1.5;
    Vector circleCenter = s.finish.Plus(normalDir.ScaledBy(radius));
    // Rotate the start radius about the workplane normal to place the arc's
    // other endpoint, so the circular arc stays inside the same workplane.
    Vector workNormal = Vector::From(0, 0, 1);
    Vector circleEnd = circleCenter.Plus(s.finish.Minus(circleCenter)
                                             .WithMagnitude(radius)
                                             .RotatedAbout(workNormal, 0.7));

    Entity *arc = AddRequestEntity(gp, Request::Type::ARC_OF_CIRCLE, 21);
    ForcePoint(gp, arc->point[0], circleCenter);
    ForcePoint(gp, arc->point[1], s.finish);
    ForcePoint(gp, arc->point[2], circleEnd);
    // Fix only the circle center; the coincident, the arc's own equal-radius
    // equation and the tangency then determine the shared start, while the
    // arc is free to rotate about its center. This keeps the system exactly
    // determined rather than redundant.
    DragPoint(gp, arc->point[0]);

    Constraint meet = {};
    meet.type = Constraint::Type::POINTS_COINCIDENT;
    meet.ptA = arc->point[1];
    meet.ptB = ell->point[2];
    AddConstraint(gp, meet);

    Constraint tan = {};
    tan.type = Constraint::Type::CURVE_CURVE_TANGENT;
    tan.entityA = ell->h;
    tan.entityB = arc->h;
    tan.other = true;   // ellipse finish
    tan.other2 = false; // arc start
    AddConstraint(gp, tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    // The two tangent directions must be parallel in the plane.
    Vector ellTangent = Norm(AnalyticTangent(s, thetaFinish));
    Vector arcRadial = gp.sk.GetEntity(arc->point[1])->PointGetNum()
                           .Minus(gp.sk.GetEntity(arc->point[0])->PointGetNum());
    Vector arcTangent = Norm(gp.sk.GetEntity(arc->normal)->NormalN().Cross(arcRadial));
    TASK_CHECK(Finite(arcTangent));
    TASK_CHECK(std::abs(ellTangent.Dot(arcTangent)) > 1.0 - 1.0e-4);
    TASK_CHECK(std::abs(cos(thetaFinish)) > 0.3 && std::abs(sin(thetaFinish)) > 0.3);
    bad.Clear();
    return 0;
}

static int CubicTangentOffAxis() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *ell = MakeEllipticArc(gp, s);
    DragPoint(gp, ell->point[0]);
    DragPoint(gp, ell->point[3]);
    DragPoint(gp, ell->point[1]);

    // A cubic whose start is the ellipse start and whose first control point
    // is placed against the analytic tangent.
    Vector tangent = AnalyticTangent(s, s.thetaStart).WithMagnitude(1.0);
    Entity *cubic = AddRequestEntity(gp, Request::Type::CUBIC, 22);
    ForcePoint(gp, cubic->point[0], s.start);
    ForcePoint(gp, cubic->point[1], s.start.Minus(tangent));
    ForcePoint(gp, cubic->point[2], s.start.Plus(tangent.ScaledBy(2.5)));
    ForcePoint(gp, cubic->point[3], s.start.Plus(tangent.ScaledBy(4.0)));
    DragPoint(gp, cubic->point[2]);
    DragPoint(gp, cubic->point[3]);

    Constraint meet = {};
    meet.type = Constraint::Type::POINTS_COINCIDENT;
    meet.ptA = cubic->point[0];
    meet.ptB = ell->point[1];
    AddConstraint(gp, meet);

    Constraint tan = {};
    tan.type = Constraint::Type::CURVE_CURVE_TANGENT;
    tan.entityA = ell->h;
    tan.entityB = cubic->h;
    tan.other = false;  // ellipse start
    tan.other2 = false; // cubic start
    AddConstraint(gp, tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    Vector want = Norm(AnalyticTangent(s, s.thetaStart));
    Vector cubicTangent = Norm(cubic->CubicGetStartTangentNum());
    TASK_CHECK(Finite(cubicTangent));
    TASK_CHECK(std::abs(want.Dot(cubicTangent)) > 1.0 - 1.0e-4);
    TASK_CHECK(std::abs(cos(s.thetaStart)) > 0.3 && std::abs(sin(s.thetaStart)) > 0.3);
    bad.Clear();
    return 0;
}

//----------------------------- conic_output group ----------------------------

static int RationalQuadraticsMatchImplicitEllipse() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *e = MakeEllipticArc(gp, s);
    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);

    SBezierList curves = {};
    e->GenerateBezierCurves(&curves);

    // A 2.1 rad sweep splits into ceil(2.1 / (pi/2)) = 2 spans, each at most
    // 90 degrees.
    TASK_CHECK(curves.l.n == 2);
    EllipticArcFrame f = GetEllipticArcFrame(*e);

    Vector chainStart, chainFinish, previousFinish;
    for(int i = 0; i < curves.l.n; i++) {
        const SBezier &sb = curves.l[i];
        TASK_CHECK(sb.deg == 2);
        TASK_CHECK(sb.entity == e->h.v);
        // Endpoint weights are unity; the interior weight is cos(half span).
        TASK_CHECK(std::abs(sb.weight[0] - 1.0) < EPS);
        TASK_CHECK(std::abs(sb.weight[2] - 1.0) < EPS);
        TASK_CHECK(sb.weight[1] > 0.0 && sb.weight[1] <= 1.0);
        for(int k = 0; k <= sb.deg; k++) TASK_CHECK(Finite(sb.ctrl[k]));

        // Every sampled point satisfies the independently derived implicit
        // ellipse, and its tangent is perpendicular to the implicit gradient.
        for(int m = 0; m <= 20; m++) {
            double t = m / 20.0;
            Vector p = sb.PointAt(t);
            TASK_CHECK(Finite(p));
            TASK_CHECK(std::abs(ImplicitResidual(p, f)) < 1.0e-5);

            Vector tangent = sb.TangentAt(t);
            Vector grad = ImplicitGradient(p, f);
            TASK_CHECK(Finite(tangent) && Finite(grad));
            TASK_CHECK(std::abs(Norm(tangent).Dot(Norm(grad))) < 1.0e-4);
        }

        if(i == 0) {
            chainStart = sb.Start();
        } else {
            // Adjacent spans share an exact endpoint, so the rational
            // quadratic chain is C0 continuous along the whole sweep.
            TASK_CHECK(sb.Start().Equals(previousFinish, LENGTH_EPS));
        }
        previousFinish = sb.Finish();
        if(i == curves.l.n - 1) chainFinish = previousFinish;
    }

    // Exact endpoint preservation, including direction continuity at the join.
    TASK_CHECK(chainStart.Equals(gp.sk.GetEntity(e->point[1])->PointGetNum(), LENGTH_EPS));
    TASK_CHECK(chainFinish.Equals(gp.sk.GetEntity(e->point[2])->PointGetNum(), LENGTH_EPS));

    // Interior weight equals cosine of half the span angle.
    double spanAngle = f.sweep / curves.l.n;
    for(const SBezier &sb : curves.l) {
        TASK_CHECK(std::abs(sb.weight[1] - cos(spanAngle / 2.0)) < 1.0e-6);
    }
    curves.Clear();
    bad.Clear();
    return 0;
}

static int OutputInRotatedTranslatedWorkplane() {
    // Rotate about a tilted axis and translate the workplane in 3d.
    Quaternion q = Quaternion::From(Norm(Vector::From(1, 1, 0)), 0.9);
    Vector offset = Vector::From(2.0, -3.0, 1.5);
    GroupAndPlane gp(offset, q);
    EllipseSpec s = MakeSpec(q, offset);
    Entity *e = MakeEllipticArc(gp, s);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);

    EllipticArcFrame f = GetEllipticArcFrame(*e);
    TASK_CHECK(Finite(f.center) && Finite(f.axisU) && Finite(f.axisV));
    TASK_CHECK(std::abs(f.axisU.Magnitude() - s.a) < EPS);
    TASK_CHECK(std::abs(f.axisV.Magnitude() - s.b) < EPS);

    // The semi-axis vectors follow the rotated workplane basis.
    Vector wantU = q.RotationU().ScaledBy(s.a);
    Vector wantV = q.RotationV().ScaledBy(s.b);
    TASK_CHECK(f.axisU.Minus(wantU).Magnitude() < EPS);
    TASK_CHECK(f.axisV.Minus(wantV).Magnitude() < EPS);

    SBezierList curves = {};
    e->GenerateBezierCurves(&curves);
    TASK_CHECK(curves.l.n >= 2);

    Vector planeN = q.RotationN();
    for(const SBezier &sb : curves.l) {
        for(int m = 0; m <= 10; m++) {
            Vector p = sb.PointAt(m / 10.0);
            TASK_CHECK(Finite(p));
            // The output stays in the rotated workplane and on its ellipse.
            TASK_CHECK(std::abs(p.Minus(offset).Dot(planeN)) < 1.0e-5);
            TASK_CHECK(std::abs(ImplicitResidual(p, f)) < 1.0e-5);
        }
    }
    curves.Clear();
    bad.Clear();
    return 0;
}

static int PwlFollowsEditWithoutStaleCache() {
    GroupAndPlane gp;
    EllipseSpec s = MakeSpec();
    Entity *e = MakeEllipticArc(gp, s);
    DragPoint(gp, e->point[0]);
    DragPoint(gp, e->point[1]);
    DragPoint(gp, e->point[2]);
    Constraint dim = {};
    dim.type = Constraint::Type::PT_PT_DISTANCE;
    dim.ptA = e->point[0];
    dim.ptB = e->point[3];
    dim.valA = s.a;
    AddConstraint(gp, dim);

    SS.chordTolCalculated = 0.001;
    SS.maxSegments = 128;

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);

    SBezierList before = {};
    e->GenerateBezierCurves(&before);
    TASK_CHECK(before.l.n > 0);
    List<Vector> pwlBefore = {};
    for(const SBezier &sb : before.l) sb.MakePwlInto(&pwlBefore);
    TASK_CHECK(pwlBefore.n > 2);
    for(const Vector &p : pwlBefore) TASK_CHECK(Finite(p));

    // Drive the major radius, re-solve, and regenerate into a fresh list: the
    // new polylines must track the edited ellipse rather than the old cache.
    for(auto &c : gp.sk.constraint) {
        if(c.type == Constraint::Type::PT_PT_DISTANCE) c.valA = 3.6;
    }
    TASK_CHECK(RunSolve(gp, &dof, &bad) == SolveResult::OKAY);

    SBezierList after = {};
    e->GenerateBezierCurves(&after);
    List<Vector> pwlAfter = {};
    for(const SBezier &sb : after.l) sb.MakePwlInto(&pwlAfter);
    TASK_CHECK(pwlAfter.n > 2);

    EllipticArcFrame f = GetEllipticArcFrame(*e);
    for(const Vector &p : pwlAfter) {
        TASK_CHECK(Finite(p));
        TASK_CHECK(std::abs(ImplicitResidual(p, f)) < 1.0e-4);
    }

    bool changed = false;
    int common = std::min(pwlBefore.n, pwlAfter.n);
    for(int i = 0; i < common; i++) {
        if(pwlBefore[i].Minus(pwlAfter[i]).Magnitude() > 1.0e-4) changed = true;
    }
    TASK_CHECK(changed);

    pwlBefore.Clear();
    pwlAfter.Clear();
    before.Clear();
    after.Clear();
    bad.Clear();
    return 0;
}

//------------------------------- registration --------------------------------

const struct task_case task_cases[] = {
    {"entity_solver", "bare_arc_dof_and_implicit",  BareArcDofAndImplicit},
    {"entity_solver", "driven_edit_through_dimension", DrivenEditThroughDimension},
    {"entity_solver", "coincident_endpoints_full_turn", CoincidentEndpointsFullTurn},

    {"tangency", "line_tangent_off_axis",       LineTangentOffAxis},
    {"tangency", "circle_arc_tangent_off_axis", CircleArcTangentOffAxis},
    {"tangency", "cubic_tangent_off_axis",      CubicTangentOffAxis},

    {"conic_output", "rational_quadratics_match_implicit_ellipse",
        RationalQuadraticsMatchImplicitEllipse},
    {"conic_output", "rotated_translated_workplane", OutputInRotatedTranslatedWorkplane},
    {"conic_output", "pwl_follows_edit_without_stale_cache",
        PwlFollowsEditWithoutStaleCache},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
