#pragma once
#include <tinynurbs/tinynurbs.h>
#include <cmath>
inline tinynurbs::RationalSurface3d quarter_band(double r0=1,double r1=1,double h=2) {
    tinynurbs::RationalSurface3d s;
    s.degree_u=2; s.degree_v=1;
    s.knots_u={2,2,2,5,5,5}; s.knots_v={10,10,14,14};
    s.control_points={3,2,{glm::dvec3(r0,0,0),glm::dvec3(r1,0,h),glm::dvec3(r0,r0,0),glm::dvec3(r1,r1,h),glm::dvec3(0,r0,0),glm::dvec3(0,r1,h)}};
    double w=std::sqrt(.5);s.weights={3,2,{1,1,w,w,1,1}};return s;
}
