//-----------------------------------------------------------------------------
// Shared evaluation of the ELLIPTIC_ARC entity. The curve is
//
//      P(theta) = center + axisU * cos(theta) + axisV * sin(theta)
//
// where axisU and axisV are the (non-unit) semi-axis vectors. The frame and
// the symbolic tangent are computed from the entity's defining points and
// distance, so every caller (solver equations, tangency constraints, and the
// rational Bezier output) sees the same geometry.
//
// Copyright 2008-2013 Jonathan Westhues.
//-----------------------------------------------------------------------------
#ifndef SOLVESPACE_ELLIPTIC_H
#define SOLVESPACE_ELLIPTIC_H

#include "sketch.h"

namespace SolveSpace {

struct EllipticArcFrame {
    Vector center;
    // Semi-axis vectors, not unit vectors: axisU points at the parameter
    // zero direction, and axisV is normal.N crossed with axisU, scaled so
    // that its magnitude is the minor semi-axis distance b.
    Vector axisU;
    Vector axisV;
    // Angle of the start point, and the positive sweep to the finish point.
    double start;
    double sweep;
};

// Build the numerical frame of an ELLIPTIC_ARC entity. All inputs are
// checked for finiteness; degenerate axes are an error for well-posed
// sketches and are not papered over here.
EllipticArcFrame GetEllipticArcFrame(const EntityBase &e);

// The implicit ellipse equation at an arbitrary point entity: zero exactly
// when the point lies on the ellipse defined by the ELLIPTIC_ARC's center,
// axis endpoint, and minor semi-axis distance. Used by the native entity
// equations and their callers.
class Expr;
Expr *EllipticArcPointOnCurveExpr(const EntityBase &e, hEntity point);

} // namespace SolveSpace

#endif
