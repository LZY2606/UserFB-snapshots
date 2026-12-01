//-----------------------------------------------------------------------------
// Regression tests for the native ELLIPTIC_ARC entity: the entity solver
// equations, driven edits, elliptic-arc tangency against lines, circle arcs
// and cubic splines, and the rational quadratic Bezier output. Everything
// drives the production System solver; no geometry is pre-sampled.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "src/elliptic.h"
#include "task_support/check.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace SolveSpace;

namespace {

constexpr double EPS = 1.0e-7;
// The canonical, deliberately non-circular sketch: a = 3, b = 1, with the
// parameter-zero axis rotated inside the plane, start at 40 degrees and
// finish at 160 degrees (a 120 degree sweep), so every contact is well away
// from an axis end.
constexpr double A       = 3.0;
constexpr double B       = 1.0;
constexpr double ALPHA   = 25.0*PI/180.0;
constexpr double THETA_S = 40.0*PI/180.0;
constexpr double THETA_F = 160.0*PI/180.0;

bool Finite(double x) { return std::isfinite(x); }
bool Finite(const Vector &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// A rotated, translated workplane, so the 2d sketch lives on a plane that is
// arbitrarily oriented in 3d.
struct Plane {
    Sketch *sk;
    Entity origin, normal, plane;
    Vector o, u, v, n;
    Quaternion q;
};

void MakePlane(Sketch *sk, Plane *pl) {
    pl->sk = sk;
    pl->q = Quaternion::From(Vector::From(1, 0, 0), 35.0*PI/180.0);
    pl->u = pl->q.RotationU();
    pl->v = pl->q.RotationV();
    pl->n = pl->q.RotationN();
    pl->o = Vector::From(0.5, -0.25, 0.75);

    pl->origin = {};
    pl->origin.h = {100};
    pl->origin.type = Entity::Type::POINT_N_COPY;
    pl->origin.numPoint = pl->o;
    pl->origin.sketch = sk;

    pl->normal = {};
    pl->normal.h = {101};
    pl->normal.type = Entity::Type::NORMAL_N_COPY;
    pl->normal.numNormal = pl->q;
    pl->normal.sketch = sk;

    pl->plane = {};
    pl->plane.h = {102};
    pl->plane.type = Entity::Type::WORKPLANE;
    pl->plane.point[0] = pl->origin.h;
    pl->plane.normal = pl->normal.h;
    pl->plane.sketch = sk;

    sk->entity.Add(&pl->origin);
    sk->entity.Add(&pl->normal);
    sk->entity.Add(&pl->plane);
}

Vector PlanePoint(const Plane &pl, double cu, double cv) {
    return pl.o.Plus(pl.u.ScaledBy(cu)).Plus(pl.v.ScaledBy(cv));
}

Group MakeGroup() {
    Group g = {};
    g.h = {2};
    g.type = Group::Type::DRAWING_WORKPLANE;
    g.solved.findToFixTimeout = 1000;
    return g;
}

// The canonical, deliberately non-circular sketch used by every case:
// a = 3, b = 1, with the parameter-zero axis rotated inside the plane,
// start at 40 degrees and finish at 160 degrees (a 120 degree sweep), so
// every contact is well away from an axis end.
struct ArcSketch {
    Sketch sk = {};
    Plane pl;
    Group g;
    Request req;
    Entity *arc;

    Vector U, V, C, Start, Finish, Axis;
};

bool BuildArc(ArcSketch *as, hRequest hr = {10}) {
    MakePlane(&as->sk, &as->pl);
    as->g = MakeGroup();

    // U has length a and points along the parameter-zero direction, rotated
    // inside the workplane. V = N x U * (b/a), with length b.
    as->U = as->pl.u.ScaledBy(A*cos(ALPHA))
              .Plus(as->pl.v.ScaledBy(A*sin(ALPHA)));
    as->V = as->pl.n.Cross(as->U).ScaledBy(B / A);
    as->C = PlanePoint(as->pl, 1.0, -0.5);
    as->Start  = as->C.Plus(as->U.ScaledBy(cos(THETA_S)))
                       .Plus(as->V.ScaledBy(sin(THETA_S)));
    as->Finish = as->C.Plus(as->U.ScaledBy(cos(THETA_F)))
                       .Plus(as->V.ScaledBy(sin(THETA_F)));
    as->Axis   = as->C.Plus(as->U);

    as->req = {};
    as->req.h = hr;
    as->req.group = as->g.h;
    as->req.type = Request::Type::ELLIPTIC_ARC;
    as->req.workplane = as->pl.plane.h;
    as->req.Generate(&as->sk, &as->sk.entity, &as->sk.param);

    as->arc = as->sk.GetEntity(as->req.h.entity(0));
    if(as->arc->type != Entity::Type::ELLIPTIC_ARC) return false;
    if(as->arc->normal.v == 0 || as->arc->distance.v == 0) return false;
    for(int i = 0; i < 4; i++) {
        if(as->arc->point[i].v == 0) return false;
        as->sk.GetEntity(as->arc->point[i])->PointForceTo(
            i == 0 ? as->C : (i == 1 ? as->Start : (i == 2 ? as->Finish : as->Axis)));
    }
    as->sk.GetEntity(as->arc->distance)->DistanceForceTo(B);
    return true;
}

void AddDragged(ArcSketch *as, std::initializer_list<int> points,
                unsigned firstHandle = 20) {
    unsigned k = 0;
    for(int idx : points) {
        Constraint c = {};
        c.h = {firstHandle + k++};
        c.group = as->g.h;
        c.workplane = as->pl.plane.h;
        c.type = Constraint::Type::WHERE_DRAGGED;
        c.ptA = as->arc->point[idx];
        as->sk.constraint.Add(&c);
    }
}

SolveResult RunSolve(ArcSketch *as, int *dof, List<hConstraint> *bad,
                     hParam locked = {}) {
    System sys = {};
    for(auto &p : as->sk.param) {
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
        skDriver = as->sk.param.FindById(locked);
        Param *sysDriver = sys.param.FindById(locked);
        if(skDriver == nullptr || sysDriver == nullptr) {
            sys.Clear();
            return SolveResult::TOO_MANY_UNKNOWNS;
        }
        sysDriver->val = skDriver->val;
        sysDriver->known = true;
    }
    SolveResult r = sys.Solve(&as->sk, &as->g, dof, bad, false, false, true);
    if(skDriver != nullptr) skDriver->known = false;
    sys.Clear();
    return r;
}

// Independent implicit ellipse, reconstructed only from the frame, never
// from the Bezier output under test.
struct ImplicitEllipse {
    Vector C, U, V;
    double a, b;

    explicit ImplicitEllipse(const EllipticArcFrame &f)
        : C(f.center), U(f.axisU), V(f.axisV),
          a(f.axisU.Magnitude()), b(f.axisV.Magnitude()) {}

    double Residual(const Vector &p) const {
        Vector d = p.Minus(C);
        double x = d.Dot(U) / (a*a);
        double y = d.Dot(V) / (b*b);
        return x*x + y*y - 1.0;
    }
    Vector Gradient(const Vector &p) const {
        Vector d = p.Minus(C);
        double x = d.Dot(U) / (a*a);
        double y = d.Dot(V) / (b*b);
        return U.ScaledBy(2.0*x/(a*a)).Plus(V.ScaledBy(2.0*y/(b*b)));
    }
    double AngleOf(const Vector &p) const {
        Vector d = p.Minus(C);
        return atan2(d.Dot(V)/(b*b), d.Dot(U)/(a*a));
    }
};

double WrapPositive(double a) {
    while(a <= 0.0) a += 2.0*PI;
    while(a > 2.0*PI) a -= 2.0*PI;
    return a;
}

//-----------------------------------------------------------------------------
// entity_solver group
//-----------------------------------------------------------------------------

int DegreesOfFreedom() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    // Fix the center, axis endpoint and start point; the finish point and
    // the minor radius stay free.
    AddDragged(&as, {0, 3, 1});

    IdList<Equation,hEquation> entEqs = {};
    as.arc->GenerateEquations(&entEqs);
    TASK_CHECK(entEqs.n == 2);
    entEqs.Clear();

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);
    // 9 parameters (four 2d points + one distance), eight dragged
    // equations plus two native curve equations.
    TASK_CHECK(dof == 1);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    TASK_CHECK(Finite(f.center) && Finite(f.axisU) && Finite(f.axisV));
    TASK_CHECK(Finite(f.start) && Finite(f.sweep));
    ImplicitEllipse ell(f);
    TASK_CHECK(std::fabs(ell.Residual(as.arc->EndpointStart())) < EPS);
    TASK_CHECK(std::fabs(ell.Residual(as.arc->EndpointFinish())) < EPS);

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int DrivenEditsMoveGeometry() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    // Only the center and axis endpoint are pinned; both arc endpoints stay
    // free, so changing the minor semi-axis can move them onto the new
    // ellipse rather than contradicting a pinned point.
    AddDragged(&as, {0, 3});

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);
    // Nine parameters, four dragged equations and two native curve
    // equations leave three degrees of freedom: two endpoints and b.
    TASK_CHECK(dof == 3);

    const Vector finishBefore = as.arc->EndpointFinish();
    hParam minorH = as.sk.GetEntity(as.arc->distance)->param[0];

    // Drive the minor semi-axis through its distance parameter, then solve
    // again; the frame and the free endpoints must follow. Locking the
    // parameter is exactly how a constant dimension drives the solver.
    for(double bNew : {1.75, 0.6}) {
        as.sk.GetParam(minorH)->val = bNew;
        TASK_CHECK(RunSolve(&as, &dof, &bad, minorH) == SolveResult::OKAY);
        TASK_CHECK(bad.n == 0);

        EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
        TASK_CHECK(Finite(f.axisV));
        TASK_CHECK(std::fabs(f.axisV.Magnitude() - bNew) < EPS);
        TASK_CHECK(std::fabs(f.axisU.Magnitude() - A) < EPS);

        ImplicitEllipse ell(f);
        TASK_CHECK(std::fabs(ell.Residual(as.arc->EndpointStart())) < EPS);
        TASK_CHECK(std::fabs(ell.Residual(as.arc->EndpointFinish())) < EPS);
        TASK_CHECK(Finite(as.arc->EndpointFinish()));
    }
    TASK_CHECK(!as.arc->EndpointFinish().Equals(finishBefore));

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int CoincidentEndpointsFullTurn() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    // A closed loop: the finish point is forced onto the start point, with
    // an explicit coincident constraint.
    as.sk.GetEntity(as.arc->point[2])->PointForceTo(as.Start);
    AddDragged(&as, {0, 3, 1});

    Constraint coin = {};
    coin.h = {30};
    coin.group = as.g.h;
    coin.workplane = as.pl.plane.h;
    coin.type = Constraint::Type::POINTS_COINCIDENT;
    coin.ptA = as.arc->point[1];
    coin.ptB = as.arc->point[2];
    as.sk.constraint.Add(&coin);

    // The entity must not re-emit the same curve equation at the coincident
    // endpoints, or the rank test reports a redundant constraint.
    IdList<Equation,hEquation> entEqs = {};
    as.arc->GenerateEquations(&entEqs);
    TASK_CHECK(entEqs.n == 0);
    entEqs.Clear();

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    TASK_CHECK(std::fabs(f.sweep - 2.0*PI) < 1e-6);

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

//-----------------------------------------------------------------------------
// tangency group
//-----------------------------------------------------------------------------

Request AddLine(ArcSketch *as, Vector p0, Vector p1) {
    Request r = {};
    r.h = {40};
    r.group = as->g.h;
    r.type = Request::Type::LINE_SEGMENT;
    r.workplane = as->pl.plane.h;
    r.Generate(&as->sk, &as->sk.entity, &as->sk.param);
    Entity *e = as->sk.GetEntity(r.h.entity(0));
    as->sk.GetEntity(e->point[0])->PointForceTo(p0);
    as->sk.GetEntity(e->point[1])->PointForceTo(p1);
    return r;
}

Constraint MakeConstraint(ArcSketch *as, Constraint::Type type,
                          hEntity entityA, hEntity entityB,
                          bool other, bool other2, unsigned hval) {
    Constraint c = {};
    c.h = {hval};
    c.group = as->g.h;
    c.workplane = as->pl.plane.h;
    c.type = type;
    c.entityA = entityA;
    c.entityB = entityB;
    c.other = other;
    c.other2 = other2;
    return c;
}

int LineTangent() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3, 1});

    EllipticArcFrame f0 = GetEllipticArcFrame(*as.arc);
    Vector tangentStart = f0.axisV.ScaledBy(cos(THETA_S))
                        .Minus(f0.axisU.ScaledBy(sin(THETA_S)));
    // Deliberately mis-aim the line by about twelve degrees, so the solver
    // actually has to establish the tangency rather than inherit it.
    Vector misaim = f0.axisU.ScaledBy(cos(THETA_S))
                  .Plus(f0.axisV.ScaledBy(sin(THETA_S)));
    Vector lineEnd = as.Start.Plus(
        tangentStart.ScaledBy(1.6).Plus(misaim.ScaledBy(0.35)));
    Request line = AddLine(&as, as.Start, lineEnd);
    Entity *lineEnt = as.sk.GetEntity(line.h.entity(0));

    Constraint coin = MakeConstraint(&as, Constraint::Type::POINTS_COINCIDENT,
                                     {}, {}, false, false, 50);
    coin.ptA = as.arc->point[1];
    coin.ptB = lineEnt->point[0];
    as.sk.constraint.Add(&coin);

    Constraint tan = MakeConstraint(&as, Constraint::Type::ARC_LINE_TANGENT,
                                    as.arc->h, lineEnt->h, false, false, 51);
    as.sk.constraint.Add(&tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    ImplicitEllipse ell(f);
    Vector t = f.axisV.ScaledBy(cos(f.start))
             .Minus(f.axisU.ScaledBy(sin(f.start)));
    Vector d = lineEnt->EndpointFinish().Minus(lineEnt->EndpointStart());
    TASK_CHECK(Finite(d) && Finite(t));
    double sinAngle = as.pl.n.Dot(d.Cross(t)) / (d.Magnitude()*t.Magnitude());
    TASK_CHECK(std::fabs(sinAngle) < 1e-6);
    // The implicit ellipse gradient is independently perpendicular to its
    // own tangent.
    TASK_CHECK(std::fabs(ell.Gradient(lineEnt->EndpointStart()).Dot(t)) < 1e-6);

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int CircleArcTangent() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3, 1});

    EllipticArcFrame f0 = GetEllipticArcFrame(*as.arc);
    Vector tangentStart = f0.axisV.ScaledBy(cos(THETA_S))
                        .Minus(f0.axisU.ScaledBy(sin(THETA_S)));
    // Circle center along the ellipse normal at the shared start point.
    Vector qCenter = as.Start.Plus(
        f0.axisU.ScaledBy(cos(THETA_S)/(A))
          .Plus(f0.axisV.ScaledBy(sin(THETA_S)/(B)))
          .ScaledBy(2.0)
          .Plus(tangentStart.ScaledBy(0.2)));
    // Build a simple circle arc by an explicit request.
    Request car = {};
    car.h = {60};
    car.group = as.g.h;
    car.type = Request::Type::ARC_OF_CIRCLE;
    car.workplane = as.pl.plane.h;
    car.Generate(&as.sk, &as.sk.entity, &as.sk.param);
    Entity *circle = as.sk.GetEntity(car.h.entity(0));
    as.sk.GetEntity(circle->point[0])->PointForceTo(qCenter);
    as.sk.GetEntity(circle->point[1])->PointForceTo(as.Start);
    double radius = as.Start.Minus(qCenter).Magnitude();
    Vector radial = as.Start.Minus(qCenter).WithMagnitude(radius);
    Vector side = as.pl.n.Cross(radial);
    as.sk.GetEntity(circle->point[2])->PointForceTo(
        qCenter.Plus(radial.ScaledBy(cos(50.0*PI/180.0)))
               .Plus(side.ScaledBy(sin(50.0*PI/180.0))));

    Constraint coin = MakeConstraint(&as, Constraint::Type::POINTS_COINCIDENT,
                                     {}, {}, false, false, 61);
    coin.ptA = as.arc->point[1];
    coin.ptB = circle->point[1];
    as.sk.constraint.Add(&coin);

    Constraint tan = MakeConstraint(&as, Constraint::Type::CURVE_CURVE_TANGENT,
                                    as.arc->h, circle->h, false, false, 62);
    as.sk.constraint.Add(&tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    Vector t = f.axisV.ScaledBy(cos(f.start))
             .Minus(f.axisU.ScaledBy(sin(f.start)));
    Vector radiusSolved = as.sk.GetEntity(circle->point[1])->PointGetNum()
                        .Minus(as.sk.GetEntity(circle->point[0])->PointGetNum());
    TASK_CHECK(Finite(radiusSolved) && Finite(t));
    double cosAngle = radiusSolved.Dot(t) /
                      (radiusSolved.Magnitude()*t.Magnitude());
    TASK_CHECK(std::fabs(cosAngle) < 1e-6);

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int CubicTangent() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3, 1});

    EllipticArcFrame f0 = GetEllipticArcFrame(*as.arc);
    Vector tangentFinish = f0.axisV.ScaledBy(cos(THETA_F))
                         .Minus(f0.axisU.ScaledBy(sin(THETA_F)));
    Vector inward = f0.axisU.ScaledBy(-cos(THETA_F))
                  .Plus(f0.axisV.ScaledBy(-sin(THETA_F)));

    Request cub = {};
    cub.h = {70};
    cub.group = as.g.h;
    cub.type = Request::Type::CUBIC;
    cub.workplane = as.pl.plane.h;
    cub.Generate(&as.sk, &as.sk.entity, &as.sk.param);
    Entity *cubic = as.sk.GetEntity(cub.h.entity(0));
    Vector cp0 = as.Finish;
    Vector cp1 = cp0.Plus(tangentFinish.ScaledBy(0.45))
                     .Plus(inward.ScaledBy(0.12));
    Vector cp2 = cp0.Plus(tangentFinish.ScaledBy(1.1))
                     .Plus(inward.ScaledBy(0.35));
    Vector cp3 = cp0.Plus(tangentFinish.ScaledBy(1.7))
                     .Plus(inward.ScaledBy(0.55));
    Vector cps[4] = {cp0, cp1, cp2, cp3};
    for(int i = 0; i < 4; i++) {
        as.sk.GetEntity(cubic->point[i])->PointForceTo(cps[i]);
    }

    Constraint coin = MakeConstraint(&as, Constraint::Type::POINTS_COINCIDENT,
                                     {}, {}, false, false, 71);
    coin.ptA = as.arc->point[2];
    coin.ptB = cubic->point[0];
    as.sk.constraint.Add(&coin);

    // Arc finish (other == true) against cubic start (other2 == false).
    Constraint tan = MakeConstraint(&as, Constraint::Type::CURVE_CURVE_TANGENT,
                                    as.arc->h, cubic->h, true, false, 72);
    as.sk.constraint.Add(&tan);

    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    TASK_CHECK(bad.n == 0);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    double thetaEnd = WrapPositive(f.start + f.sweep);
    Vector t = f.axisV.ScaledBy(cos(thetaEnd))
             .Minus(f.axisU.ScaledBy(sin(thetaEnd)));
    Vector cubicTangent = cubic->CubicGetStartTangentNum();
    TASK_CHECK(Finite(cubicTangent) && Finite(t));
    double sinAngle = as.pl.n.Dot(cubicTangent.Cross(t)) /
                      (cubicTangent.Magnitude()*t.Magnitude());
    TASK_CHECK(std::fabs(sinAngle) < 1e-6);

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

//-----------------------------------------------------------------------------
// conic_output group
//-----------------------------------------------------------------------------

int RationalQuadraticSegments() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3, 1});
    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    ImplicitEllipse ell(f);

    SBezierList curves = {};
    as.arc->GenerateBezierCurves(&curves);
    // A 120 degree sweep splits into two <= 90 degree rational quadratics.
    TASK_CHECK(curves.l.n == 2);
    const double segmentAngle = f.sweep / curves.l.n;
    Vector previousFinish;
    for(int i = 0; i < curves.l.n; i++) {
        const SBezier &sb = curves.l[i];
        TASK_CHECK(sb.deg == 2);
        TASK_CHECK(sb.entity == as.arc->h.v);
        for(int k = 0; k <= 2; k++) TASK_CHECK(Finite(sb.ctrl[k]));
        for(int k = 0; k <= 2; k++) TASK_CHECK(Finite(sb.weight[k]));
        TASK_CHECK(std::fabs(sb.weight[0] - 1.0) < EPS);
        TASK_CHECK(std::fabs(sb.weight[2] - 1.0) < EPS);
        TASK_CHECK(sb.weight[1] > 0.0 && sb.weight[1] < 1.0);
        // Each conic spans at most ninety degrees, with the exact rational
        // weight for its angular span.
        double span = 2.0*std::acos(sb.weight[1]);
        TASK_CHECK(span <= PI/2 + 1e-9);
        TASK_CHECK(std::fabs(span - segmentAngle) < 1e-9);
        TASK_CHECK(std::fabs(sb.weight[1] - cos(segmentAngle/2.0)) < EPS);
        // Exact endpoints lie on the independent implicit ellipse.
        TASK_CHECK(std::fabs(ell.Residual(sb.Start())) < EPS);
        TASK_CHECK(std::fabs(ell.Residual(sb.Finish())) < EPS);
        // So do interior points of the rational conic, not just its ends.
        for(double t : {0.25, 0.5, 0.75}) {
            Vector p = sb.PointAt(t);
            TASK_CHECK(Finite(p));
            TASK_CHECK(std::fabs(ell.Residual(p)) < 1e-9);
        }
        if(i > 0) {
            TASK_CHECK(previousFinish.Equals(sb.Start()));
            // Continuous direction across the split.
            Vector ta = curves.l[i-1].TangentAt(1.0);
            Vector tb = sb.TangentAt(0.0);
            TASK_CHECK(std::fabs(as.pl.n.Dot(ta.Cross(tb))) < 1e-6);
        }
        previousFinish = sb.Finish();
    }
    TASK_CHECK(curves.l[0].Start().Equals(as.arc->EndpointStart()));
    TASK_CHECK(curves.l[curves.l.n-1].Finish().Equals(as.arc->EndpointFinish()));

    curves.Clear();

    // A full turn produces four segments, and a short arc one.
    as.sk.GetEntity(as.arc->point[2])->PointForceTo(as.Start);
    Constraint coin = MakeConstraint(&as, Constraint::Type::POINTS_COINCIDENT,
                                     {}, {}, false, false, 80);
    coin.ptA = as.arc->point[1];
    coin.ptB = as.arc->point[2];
    as.sk.constraint.Add(&coin);
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);
    SBezierList full = {};
    as.arc->GenerateBezierCurves(&full);
    TASK_CHECK(full.l.n == 4);
    TASK_CHECK(full.l[0].Start().Equals(full.l[full.l.n-1].Finish()));
    full.Clear();

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int PwlMatchesImplicitEllipseAndDerivative() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3, 1});
    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);

    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    ImplicitEllipse ell(f);

    SS.chordTolCalculated = 0.001;
    SS.maxSegments = 256;
    SS.exportMode = false;

    SBezierList curves = {};
    as.arc->GenerateBezierCurves(&curves);
    TASK_CHECK(curves.l.n >= 1);

    List<Vector> pwl = {};
    for(int i = 0; i < curves.l.n; i++) {
        curves.l[i].MakePwlInto(&pwl);
    }
    TASK_CHECK(pwl.n >= 4);

    double thetaMin = f.start;
    double thetaMax = WrapPositive(f.start + f.sweep);
    for(int i = 0; i < pwl.n; i++) {
        const Vector &p = pwl[i];
        TASK_CHECK(Finite(p));
        TASK_CHECK(std::fabs(ell.Residual(p)) < 2.0e-3);
        double theta = ell.AngleOf(p);
        double rel = WrapPositive(theta - thetaMin);
        TASK_CHECK(rel <= thetaMax - thetaMin + 1e-6);
    }

    // Independent derivative check: the implicit ellipse gradient at each
    // exact segment endpoint is perpendicular to that segment's rational
    // tangent, and the symbolic Entity tangent expressions agree with it.
    for(int i = 0; i < curves.l.n; i++) {
        const SBezier &sb = curves.l[i];
        Vector g0 = ell.Gradient(sb.Start());
        Vector t0 = sb.TangentAt(0.0);
        TASK_CHECK(std::fabs(g0.Dot(t0)) < 1e-6);

        bool finish = (i == curves.l.n - 1);
        ExprVector et = as.arc->EllipticArcTangentExprs(finish);
        Vector tev = Vector::From(as.sk.Evaluate(et.x),
                                  as.sk.Evaluate(et.y),
                                  as.sk.Evaluate(et.z));
        TASK_CHECK(Finite(tev));
        Vector ref = finish ? sb.TangentAt(1.0) : sb.TangentAt(0.0);
        double cross = as.pl.n.Dot(tev.Cross(ref)) /
                       (tev.Magnitude()*ref.Magnitude());
        TASK_CHECK(std::fabs(cross) < 1e-6);
    }

    pwl.Clear();
    curves.Clear();
    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

int RegenerationUsesFreshControlPoints() {
    ArcSketch as;
    TASK_CHECK(BuildArc(&as));
    AddDragged(&as, {0, 3});
    int dof = -1;
    List<hConstraint> bad = {};
    TASK_CHECK(RunSolve(&as, &dof, &bad) == SolveResult::OKAY);

    SBezierList before = {};
    as.arc->GenerateBezierCurves(&before);
    TASK_CHECK(before.l.n >= 1);
    Vector cachedControl = before.l[0].ctrl[1];
    before.Clear();

    // Edit the driver and regenerate into a brand new list; no old control
    // point or draw cache may survive into the new output.
    hParam minorH = as.sk.GetEntity(as.arc->distance)->param[0];
    as.sk.GetParam(minorH)->val = 2.2;
    TASK_CHECK(RunSolve(&as, &dof, &bad, minorH) == SolveResult::OKAY);
    SBezierList after = {};
    as.arc->GenerateBezierCurves(&after);
    TASK_CHECK(after.l.n >= 1);
    TASK_CHECK(!after.l[0].ctrl[1].Equals(cachedControl));
    EllipticArcFrame f = GetEllipticArcFrame(*as.arc);
    TASK_CHECK(std::fabs(f.axisV.Magnitude() - 2.2) < EPS);
    after.Clear();

    as.sk.entity.Clear(); as.sk.param.Clear(); as.sk.constraint.Clear();
    Platform::FreeAllTemporary();
    return 0;
}

} // namespace

const task_case task_cases[] = {
    { "entity_solver", "degrees_of_freedom",            DegreesOfFreedom },
    { "entity_solver", "driven_edits_move_geometry",    DrivenEditsMoveGeometry },
    { "entity_solver", "coincident_endpoints_full_turn", CoincidentEndpointsFullTurn },

    { "tangency", "line_tangent",          LineTangent },
    { "tangency", "circle_arc_tangent",    CircleArcTangent },
    { "tangency", "cubic_tangent",         CubicTangent },

    { "conic_output", "rational_quadratic_segments",        RationalQuadraticSegments },
    { "conic_output", "pwl_implicit_ellipse_and_derivative", PwlMatchesImplicitEllipseAndDerivative },
    { "conic_output", "regeneration_uses_fresh_control_points", RegenerationUsesFreshControlPoints },
};

const size_t task_case_count =
    sizeof(task_cases)/sizeof(task_cases[0]);
