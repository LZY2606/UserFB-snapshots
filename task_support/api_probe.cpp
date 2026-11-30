#include "solvespace.h"
#include "src/elliptic.h"
#include <cmath>
#include <cstdio>
#include <stdexcept>
using namespace SolveSpace;
static void near(double a,double b,const char *label){
    if(!std::isfinite(a))throw std::runtime_error(std::string("NONFINITE ")+label);
    if(std::abs(a-b)>1e-8)throw std::runtime_error(std::string("NUMERIC ")+label);
}
static void vectorNear(Vector a,Vector b,const char *label){near(a.x,b.x,label);near(a.y,b.y,label);near(a.z,b.z,label);}
int main(){
    Sketch sk={};Entity origin={},normal={},plane={};
    origin.h={100};origin.type=Entity::Type::POINT_N_COPY;origin.numPoint=Vector::From(0,0,0);origin.sketch=&sk;
    normal.h={101};normal.type=Entity::Type::NORMAL_N_COPY;normal.numNormal=Quaternion::From(1,0,0,0);normal.sketch=&sk;
    plane.h={102};plane.type=Entity::Type::WORKPLANE;plane.point[0]=origin.h;plane.normal=normal.h;plane.sketch=&sk;
    sk.entity.Add(&origin);sk.entity.Add(&normal);sk.entity.Add(&plane);
    Request r={};r.h={10};r.group={2};r.type=Request::Type::ELLIPTIC_ARC;r.workplane=plane.h;
    r.Generate(&sk,&sk.entity,&sk.param);
    Entity *e=sk.GetEntity(r.h.entity(0));
    if(e->type!=Entity::Type::ELLIPTIC_ARC||!e->normal.v||!e->distance.v)throw std::runtime_error("native request mapping missing");
    const double root3=std::sqrt(3.0);
    const Vector c=Vector::From(1,-1,0),start=Vector::From(1+1.5*root3,-.5,0),end=Vector::From(1-1.5*root3,-.5,0),major=Vector::From(4,-1,0);
    const Vector p[]={c,start,end,major};
    for(int i=0;i<4;i++){if(!e->point[i].v)throw std::runtime_error("missing defining point");sk.GetEntity(e->point[i])->PointForceTo(p[i]);}
    sk.GetEntity(e->distance)->DistanceForceTo(1);
    EllipticArcFrame f=GetEllipticArcFrame(*e);
    vectorNear(f.center,c,"frame.center");vectorNear(f.axisU,Vector::From(3,0,0),"frame.axisU");vectorNear(f.axisV,Vector::From(0,1,0),"frame.axisV");near(f.start,PI/6,"frame.start");near(f.sweep,2*PI/3,"frame.sweep");
    for(bool finish:{false,true}){
        ExprVector t=e->EllipticArcTangentExprs(finish);
        Vector v=Vector::From(sk.Evaluate(t.x),sk.Evaluate(t.y),sk.Evaluate(t.z));
        vectorNear(v,Vector::From(-1.5,(finish?-1:1)*root3/2,0),finish?"finish_tangent":"start_tangent");
    }
    std::puts("ELLIPTIC_API_PROBE_OK request=4points+radius frame=finite tangent=both");
    sk.entity.Clear();sk.param.Clear();Platform::FreeAllTemporary();
}
