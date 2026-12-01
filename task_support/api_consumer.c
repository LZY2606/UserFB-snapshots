#include "tesselator.h"
#include <math.h>
#include <stdio.h>
static int finite_equal(double a,double b){return isfinite(a)&&isfinite(b)&&fabs(a-b)<1e-5;}
int main(void){
 TESSreal a[]={0,0,2,0,2,2,0,2},b[]={1,1,3,1,3,3,1,3},normal[]={0,0,1};int rules[]={TESS_WINDING_NONZERO,TESS_WINDING_NONZERO};unsigned char accept[]={0,0,0,1};
 TESStesselator*t=tessNewTess(0);if(!t)return 10;
 tessAddContourLayer(t,0,2,a,2*sizeof(TESSreal),4);tessAddContourLayer(t,1,2,b,2*sizeof(TESSreal),4);
 if(!tessTesselateLayers(t,2,rules,accept,TESS_CONNECTED_POLYGONS,3,2,normal))return 11;
 int count=tessGetElementCount(t),nv=tessGetVertexCount(t);const TESSreal*v=tessGetVertices(t);const TESSindex*e=tessGetElements(t);const unsigned int*m=tessGetElementLayerMasks(t);
 if(count<=0||nv<=0||!v||!e||!m)return 12;double area=0;
 for(int j=0;j<nv*2;j++)if(!isfinite(v[j])){fputs("API_CONSUMER_NONFINITE\n",stderr);return 13;}
 for(int i=0;i<count;i++){if(m[i]!=3)return 14;int x=e[i*6],y=e[i*6+1],z=e[i*6+2];if(x<0||y<0||z<0||x>=nv||y>=nv||z>=nv)return 15;double cross=(v[2*y]-v[2*x])*(v[2*z+1]-v[2*x+1])-(v[2*y+1]-v[2*x+1])*(v[2*z]-v[2*x]);if(!isfinite(cross)||cross<=0)return 16;area+=cross*.5;}
 if(!finite_equal(area,1)){fprintf(stderr,"API_CONSUMER_AREA %.9g\n",area);return 17;}
 tessDeleteTess(t);puts("LAYER_API_CONSUMER_OK");return 0;
}
