#include <assert.h>
#include <stdio.h>
#include "tesselator.h"
int main(void) {
    const float rect[]={0,0,4,0,4,3,0,3};
    TESStesselator *t=tessNewTess(0);
    assert(t);
    tessAddContour(t,2,rect,2*sizeof(float),4);
    assert(tessTesselate(t,TESS_WINDING_ODD,TESS_CONNECTED_POLYGONS,3,2,0));
    assert(tessGetElementCount(t)==2 && tessGetVertexCount(t)==4);
    const TESSindex *e=tessGetElements(t);
    int shared=0;
    for(int i=0;i<2;i++) for(int edge=0;edge<3;edge++) shared+=e[6*i+3+edge]!=TESS_UNDEF;
    assert(shared==2);
    printf("BASELINE libtess2 vertices=%d triangles=%d shared_refs=%d\n",tessGetVertexCount(t),tessGetElementCount(t),shared);
    tessDeleteTess(t);
}
