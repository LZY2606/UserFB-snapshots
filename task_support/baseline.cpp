#include "solvespace.h"
#include <cstdio>
#include <cmath>
#include <stdexcept>
using namespace SolveSpace;
static void check(bool x,const char*s){if(!x)throw std::runtime_error(s);}
int main(){
    Sketch sk={};
    Entity origin={}, normal={}, plane={};
    origin.h={100};origin.type=Entity::Type::POINT_N_COPY;origin.numPoint=Vector::From(0,0,0);origin.sketch=&sk;
    normal.h={101};normal.type=Entity::Type::NORMAL_N_COPY;normal.numNormal=Quaternion::From(1,0,0,0);normal.sketch=&sk;
    plane.h={102};plane.type=Entity::Type::WORKPLANE;plane.point[0]=origin.h;plane.normal=normal.h;plane.sketch=&sk;
    sk.entity.Add(&origin);sk.entity.Add(&normal);sk.entity.Add(&plane);
    Group g={};g.h={2};g.type=Group::Type::DRAWING_WORKPLANE;g.solved.findToFixTimeout=1000;
    Request r={};r.h={10};r.group=g.h;r.type=Request::Type::ARC_OF_CIRCLE;r.workplane=plane.h;
    r.Generate(&sk,&sk.entity,&sk.param);
    auto *arc=sk.GetEntity(r.h.entity(0));
    sk.GetEntity(arc->point[0])->PointForceTo(Vector::From(0,0,0));
    sk.GetEntity(arc->point[1])->PointForceTo(Vector::From(2,0,0));
    sk.GetEntity(arc->point[2])->PointForceTo(Vector::From(0,1.8,0));
    for(unsigned i=0;i<2;i++){Constraint c={};c.h={20+i};c.group=g.h;c.workplane=plane.h;c.type=Constraint::Type::WHERE_DRAGGED;c.ptA=arc->point[i];sk.constraint.Add(&c);}
    System sys={};for(auto&p:sk.param)sys.param.Add(&p);int dof=-1;List<hConstraint> bad={};
    const auto result=sys.Solve(&sk,&g,&dof,&bad,false,false,true);
    check(result==SolveResult::OKAY,"native System solve failed");check(dof==1,"circle arc DOF");
    const auto end=arc->EndpointFinish();check(std::isfinite(end.y)&&std::abs(end.Magnitude()-2)<1e-7,"circle endpoint not solved");
    SBezierList curves={};arc->GenerateBezierCurves(&curves);check(curves.l.n==1,"circle quadratic count");
    SS.chordTolCalculated=.001;SS.maxSegments=128;SS.exportMode=false;
    List<Vector> points={};curves.l[0].MakePwlInto(&points);check(points.n>2,"native curve PWL empty");
    for(auto &p:points)check(std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z),"nonfinite PWL");
    std::printf("BASELINE_NATIVE request=arc System=OK dof=%d rational_curves=%d pwl_points=%d\n",dof,curves.l.n,points.n);
    std::puts("CAPABILITY_GAP request_and_entity_types_have_no_ELLIPTIC_ARC");
    points.Clear();curves.Clear();sys.Clear();sk.entity.Clear();sk.param.Clear();sk.constraint.Clear();Platform::FreeAllTemporary();
}
