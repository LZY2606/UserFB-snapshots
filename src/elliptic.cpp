//-----------------------------------------------------------------------------
// Shared evaluation of the ELLIPTIC_ARC entity, see elliptic.h.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "elliptic.h"

namespace SolveSpace {

static bool Finite(double x) { return std::isfinite(x); }
static bool Finite(const Vector &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

EllipticArcFrame GetEllipticArcFrame(const EntityBase &e) {
    ssassert(e.type == EntityBase::Type::ELLIPTIC_ARC,
             "Unexpected entity type for elliptic arc frame");

    Sketch *sk = e.Owner();
    Vector center = sk->GetEntity(e.point[0])->PointGetNum();
    Vector start  = sk->GetEntity(e.point[1])->PointGetNum();
    Vector finish = sk->GetEntity(e.point[2])->PointGetNum();
    Vector axisPt = sk->GetEntity(e.point[3])->PointGetNum();
    double b      = sk->GetEntity(e.distance)->DistanceGetNum();
    Vector n      = e.Normal()->NormalN();

    ssassert(Finite(center) && Finite(start) && Finite(finish) &&
             Finite(axisPt) && Finite(n) && Finite(b),
             "Elliptic arc references a non-finite value");
    ssassert(b > 0.0, "Elliptic arc minor semi-axis must be positive");

    // U = A - C, the parameter-zero semi-axis vector (not unit length);
    // V = N x U * (b / a), so V is perpendicular to U with length b.
    Vector U = axisPt.Minus(center);
    double a = U.Magnitude();
    ssassert(Finite(a) && a > 0.0, "Elliptic arc major semi-axis is degenerate");

    Vector V = n.Cross(U).ScaledBy(b / a);
    ssassert(Finite(V), "Elliptic arc frame is non-finite");

    // Recover the eccentric-anomaly angles of each endpoint in the (U, V)
    // basis. d = U*cos(theta) + V*sin(theta), with U perpendicular to V,
    // so cos(theta) = d.U / a^2 and sin(theta) = d.V / b^2.
    auto angleOf = [&](Vector p) {
        Vector d = p.Minus(center);
        double cosTheta = d.Dot(U) / (a * a);
        double sinTheta = d.Dot(V) / (b * b);
        double theta = atan2(sinTheta, cosTheta);
        ssassert(Finite(theta), "Elliptic arc endpoint angle is non-finite");
        return theta;
    };

    double thetaStart  = angleOf(start);
    double thetaFinish = angleOf(finish);

    // The arc always runs in the positive normal sense; coincident endpoints
    // mean a full turn. The sweep is therefore in (0, 2*pi].
    double sweep = thetaFinish - thetaStart;
    while(sweep <= 0.0)             sweep += 2.0 * PI;
    while(sweep >  2.0 * PI)        sweep -= 2.0 * PI;

    ssassert(Finite(thetaStart) && Finite(sweep),
             "Elliptic arc sweep is non-finite");

    return { center, U, V, thetaStart, sweep };
}

//-----------------------------------------------------------------------------
// The symbolic semi-axis vectors, shared by the tangent expressions and the
// implicit curve equation. Everything is built from the entity's own point
// and distance expressions, so the derivatives come straight from the Expr
// differentiation/Jacobian path.
//-----------------------------------------------------------------------------
static ExprVector EllipticArcAxisUExprs(const EntityBase &e) {
    Sketch *sk = e.Owner();
    ExprVector center = sk->GetEntity(e.point[0])->PointGetExprs();
    ExprVector axisPt = sk->GetEntity(e.point[3])->PointGetExprs();
    return axisPt.Minus(center);
}

static ExprVector EllipticArcAxisVExprs(const EntityBase &e) {
    Sketch *sk = e.Owner();
    ExprVector U = EllipticArcAxisUExprs(e);
    Expr *a = U.Magnitude();
    Expr *b = sk->GetEntity(e.distance)->DistanceGetExpr();
    ExprVector n = e.Normal()->NormalExprsN();
    // V = N x U * (b / a)
    return n.Cross(U).ScaledBy(b->Div(a));
}

ExprVector EntityBase::EllipticArcTangentExprs(bool finish) const {
    ssassert(type == Type::ELLIPTIC_ARC,
             "Unexpected entity type for elliptic arc tangent");

    Sketch *sk = Owner();
    ExprVector center = sk->GetEntity(point[0])->PointGetExprs();
    ExprVector endpoint =
        sk->GetEntity(point[finish ? 2 : 1])->PointGetExprs();

    ExprVector U = EllipticArcAxisUExprs(*this);
    ExprVector V = EllipticArcAxisVExprs(*this);
    Expr *a = U.Magnitude();
    Expr *b = sk->GetEntity(distance)->DistanceGetExpr();

    // d = P - C = U*cos(theta) + V*sin(theta)
    ExprVector d = endpoint.Minus(center);
    Expr *cosTheta = d.Dot(U)->Div(a->Square());
    Expr *sinTheta = d.Dot(V)->Div(b->Square());

    // dP/dtheta = -U*sin(theta) + V*cos(theta); not unitized, per the spec.
    return U.ScaledBy(sinTheta->Negate()).Plus(V.ScaledBy(cosTheta));
}

//-----------------------------------------------------------------------------
// The implicit equation of the ellipse evaluated at an arbitrary defining
// point. For d = P - C, the point lies on the same ellipse exactly when
//
//      (d.U / a^2)^2 + (d.V / b^2)^2 = 1.
//
// The returned expression is zero on the curve, and carries symbolic
// derivatives with respect to every defining point and the distance.
//-----------------------------------------------------------------------------
Expr *EllipticArcPointOnCurveExpr(const EntityBase &e, hEntity hp) {
    ssassert(e.type == EntityBase::Type::ELLIPTIC_ARC,
             "Unexpected entity type for elliptic arc equation");

    Sketch *sk = e.Owner();
    ExprVector center = sk->GetEntity(e.point[0])->PointGetExprs();
    ExprVector point  = sk->GetEntity(hp)->PointGetExprs();

    ExprVector U = EllipticArcAxisUExprs(e);
    ExprVector V = EllipticArcAxisVExprs(e);
    Expr *a = U.Magnitude();
    Expr *b = sk->GetEntity(e.distance)->DistanceGetExpr();

    ExprVector d = point.Minus(center);
    Expr *alongU = d.Dot(U)->Div(a->Square());
    Expr *alongV = d.Dot(V)->Div(b->Square());

    return alongU->Square()->Plus(alongV->Square())->Minus(Expr::From(1.0));
}

} // namespace SolveSpace
