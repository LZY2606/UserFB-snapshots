#include "tessadvection.h"
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>

int main(void) {
    const TESSreal box[]={0,0,1,0,1,1,0,1};
    TESStesselator *mesh=tessNewTess(NULL);
    assert(mesh);
    tessAddContour(mesh,2,box,2*sizeof(TESSreal),4);
    assert(tessTesselate(mesh,TESS_WINDING_ODD,TESS_CONNECTED_POLYGONS,3,2,NULL));
    assert(tessGetElementCount(mesh)==2);
    const TESSindex *e=tessGetElements(mesh);
    const TESSreal *v=tessGetVertices(mesh);
    const double x0=v[2*e[0]]+v[2*e[1]]+v[2*e[2]], x1=v[2*e[6]]+v[2*e[7]]+v[2*e[8]];
    const double vx=x1>x0?1.:-1.;
    const double input[]={1,0};
    double out[]={13,13};
    assert(tessAdvect(mesh,input,NULL,vx,0,.25,1,out));
    assert(fabs(out[0]-.5)<1e-8 && fabs(out[1]-.5)<1e-8);
    assert(tessAdvect(mesh,input,NULL,-vx,0,.25,1,out));
    assert(out[0]==1. && out[1]==0.);
    assert(!tessAdvect(mesh,input,NULL,vx,0,.75,1,out));
    assert(out[0]==1. && out[1]==0.);
    assert(tessAdvect(mesh,input,NULL,vx,0,.75,2,out));
    assert(fabs(out[0]-.0625)<1e-8 && fabs(out[1]-.9375)<1e-8);
    unsigned char blocked[6]={0};
    for(int side=0;side<3;side++) if(e[3+side]!=TESS_UNDEF) blocked[side]=1;
    assert(tessAdvect(mesh,input,blocked,vx,0,.75,1,out));
    assert(out[0]==1. && out[1]==0.);
    tessDeleteTess(mesh);
    puts("FIXED_CONSUMER libtess2 oriented flux, CFL area conservation and blocked shared edge");
}
