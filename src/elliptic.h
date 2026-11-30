//-----------------------------------------------------------------------------
// Shared evaluation of an elliptic arc entity, both numerically (for the
// rational quadratic output curves) and symbolically (for the constraint
// equations and their Jacobian).
//
// An elliptic arc lives in a workplane. With
//     C = center, U = (major axis endpoint) - C, a = |U|,
//     V = normal.N x U * (b / a), b = positive minor semi-axis,
// the curve is
//     P(theta) = C + U*cos(theta) + V*sin(theta),
// swept in the positive normal direction from the start point to the finish
// point, with a sweep in (0, 2*pi]; coincident endpoints denote a full turn.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#ifndef SOLVESPACE_ELLIPTIC_H
#define SOLVESPACE_ELLIPTIC_H

#include "dsc.h"

namespace SolveSpace {

class EntityBase;
class Expr;

struct EllipticArcFrame {
    // The center and the two (non-unit) semi-axis vectors, and the start
    // angle and positive sweep, in radians, measured about the workplane
    // normal against axisU. The sweep is always in (0, 2*pi].
    Vector center;
    Vector axisU;
    Vector axisV;
    double start;
    double sweep;
};

// Numerically evaluate the frame of a solved elliptic arc entity.
EllipticArcFrame GetEllipticArcFrame(const EntityBase &e);

// The implicit ellipse equation F(P) = 0 for a point P on the ellipse, built
// entirely from the symbolic point/normal/distance expressions so that it
// differentiates through the ordinary expression Jacobian.
Expr *EllipticArcConicExpr(const EntityBase &e, hEntity point);

} // namespace SolveSpace

#endif
