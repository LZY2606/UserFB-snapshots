#include "tesselator.h"
#include <math.h>
#include <stdio.h>
static int run(int rule,double expected){
 TESSreal a[]={0,0,2,0,2,2,0,2},b[]={1,1,3,1,3,3,1,3};
 TESStesselator*t=tessNewTess(0);if(!t)return 1;
 tessAddContour(t,2,a,2*sizeof(TESSreal),4);tessAddContour(t,2,b,2*sizeof(TESSreal),4);
 TESSreal n[]={0,0,1};if(!tessTesselate(t,rule,TESS_POLYGONS,3,2,n))return 2;
 const TESSreal*v=tessGetVertices(t);const TESSindex*e=tessGetElements(t);double area=0;
 for(int k=0;k<tessGetElementCount(t);k++){const TESSreal*p=v+2*e[k*3],*q=v+2*e[k*3+1],*r=v+2*e[k*3+2];for(int j=0;j<2;j++)if(!isfinite(p[j])||!isfinite(q[j])||!isfinite(r[j]))return 3;area+=fabs((q[0]-p[0])*(r[1]-p[1])-(q[1]-p[1])*(r[0]-p[0]))*.5;}
 printf("SCALAR rule=%d area=%.9g expected=%.9g elements=%d\n",rule,area,expected,tessGetElementCount(t));
 tessDeleteTess(t);return !isfinite(area)||fabs(area-expected)>1e-5;
}
int main(void){if(run(TESS_WINDING_NONZERO,7)||run(TESS_WINDING_ABS_GEQ_TWO,1))return 1;puts("LIBTESS_SCALAR_BASELINE_OK");return 0;}
