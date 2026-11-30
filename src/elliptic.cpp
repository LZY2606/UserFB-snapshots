//-----------------------------------------------------------------------------
// Shared evaluation of an elliptic arc entity, numerically for the rational
// quadratic output curves and symbolically for the constraint equations.
//
// With C = center, U = (axis endpoint) - C, a = |U|, N the workplane normal
// and b the positive minor semi-axis, the second semi-axis vector is
//     V = N x U * (b / a),
// and the ellipse is traced in the workplane as
//     P(phi) = C + U*cos(phi) + V*sin(phi).
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "elliptic.h"

#include <cmath>

namespace SolveSpace {

// Numerically resolve the center, the two semi-axis vectors, and the start
// angle and positive sweep of a solved elliptic arc.
EllipticArcFrame GetEllipticArcFrame(const EntityBase &e) {
    ssassert(e.type == EntityBase::Type::ELLIPTIC_ARC,
             "Expected an elliptic arc entity");

    Sketch *sketch = e.Owner();

    Vector center = sketch->GetEntity(e.point[0])->PointGetNum();
    Vector axisPoint = sketch->GetEntity(e.point[3])->PointGetNum();
    Vector axisU = axisPoint.Minus(center);
    double a = axisU.Magnitude();

    Vector n = e.Normal()->NormalN();
    double b = sketch->GetEntity(e.distance)->DistanceGetNum();

    // V = N x U * (b / a); N, U and V are mutually perpendicular, with U and
    // V carrying the actual semi-axis lengths.
    Vector axisV = n.Cross(axisU).ScaledBy(b / a);

    // The natural parameter angle phi normalizes the point's coordinates by
    // the two semi-axis lengths; Project2d() expects unit basis vectors.
    Vector unitU = axisU.ScaledBy(1.0 / a);
    Vector unitV = axisV.ScaledBy(1.0 / b);

    auto naturalAngleOf = [&](hEntity hp) {
        Vector d = sketch->GetEntity(hp)->PointGetNum().Minus(center);
        double eu = d.Dot(unitU) / a;
        double ev = d.Dot(unitV) / b;
        return atan2(ev, eu);
    };

    double phiStart = naturalAngleOf(e.point[1]);
    double phiFinish = naturalAngleOf(e.point[2]);

    // The exposed start/sweep are the natural positive-normal parameter
    // angles; coincident endpoints mean a full turn, not a zero arc, so keep
    // the sweep positive and in (0, 2*pi].
    double start = phiStart;
    double sweep = phiFinish - phiStart;
    while(sweep < 1e-6) sweep += 2.0 * PI;
    while(sweep > (2.0 * PI)) sweep -= 2.0 * PI;

    EllipticArcFrame f;
    f.center = center;
    f.axisU = axisU;
    f.axisV = axisV;
    f.start = start;
    f.sweep = sweep;
    return f;
}

ExprVector EntityBase::EllipticArcTangentExprs(bool finish) const {
    ssassert(type == Type::ELLIPTIC_ARC, "Expected an elliptic arc entity");

    // The endpoint angle is fixed by the current numerical solution; only the
    // tangent vector itself is built symbolically, so its derivatives reach
    // the Jacobian through the ordinary Expr differentiation rather than a
    // finite difference.
    EllipticArcFrame f = GetEllipticArcFrame(*this);
    double theta = f.start + (finish ? f.sweep : 0.0);
    double c = cos(theta), s = sin(theta);

    Sketch *sketch = Owner();
    ExprVector center = sketch->GetEntity(point[0])->PointGetExprs();
    ExprVector axisPoint = sketch->GetEntity(point[3])->PointGetExprs();
    ExprVector axisU = axisPoint.Minus(center);
    Expr *a = axisU.Magnitude();
    Expr *b = sketch->GetEntity(distance)->DistanceGetExpr();
    ExprVector n = Normal()->NormalExprsN();
    ExprVector axisV = n.Cross(axisU).ScaledBy(b->Div(a));

    return axisU.ScaledBy(Expr::From(-s)).Plus(axisV.ScaledBy(Expr::From(c)));
}

// The implicit ellipse equation F(P) = x^2 + y^2 - 1 = 0, where (x, y) are
// the coordinates of P along the semi-axis vectors U (length a) and V
// (length b). Every operand, including the axis length and the minor radius,
// stays symbolic, so this is linearized by the same Expr Jacobian path as the
// other constraints.
Expr *EllipticArcConicExpr(const EntityBase &e, hEntity point) {
    Sketch *sketch = e.Owner();

    ExprVector center = sketch->GetEntity(e.point[0])->PointGetExprs();
    ExprVector axisPoint = sketch->GetEntity(e.point[3])->PointGetExprs();
    ExprVector u = axisPoint.Minus(center);
    Expr *a = u.Magnitude();
    Expr *b = sketch->GetEntity(e.distance)->DistanceGetExpr();
    ExprVector n = e.Normal()->NormalExprsN();
    ExprVector v = n.Cross(u).ScaledBy(b->Div(a));

    ExprVector d = sketch->GetEntity(point)->PointGetExprs().Minus(center);

    Expr *x = d.Dot(u)->Div(a->Square());
    Expr *y = d.Dot(v)->Div(b->Square());

    return x->Square()->Plus(y->Square())->Minus(Expr::From(1.0));
}

} // namespace SolveSpace
