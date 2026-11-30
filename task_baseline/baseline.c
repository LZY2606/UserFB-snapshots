#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "EulerAngles.h"
#include "QuatTypes.h"
typedef struct { double w,x,y,z; } SpinQuaternion;
extern void slerp(double a,SpinQuaternion *p,SpinQuaternion *q,SpinQuaternion *r,int spin);
int main(void) {
 SpinQuaternion a={1.,0.,0.,0.}, b={cos(M_PI/4),0.,0.,sin(M_PI/4)}, r;
 slerp(.5,&a,&b,&r,0);
 assert(fabs(r.z-sin(M_PI/8))<1e-6 && fabs(r.w-cos(M_PI/8))<1e-6);
 Quat q=Eul_ToQuat(Eul_(0,0,(float)(M_PI/4),EulOrdXYZs));
 assert(fabs(q.z-r.z)<1e-6);
 puts("BASELINE_OK open_slerp_midpoint_deg=45");
}
