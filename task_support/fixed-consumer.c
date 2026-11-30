#include "src/nanosvg_morph.h"
#include "src/nanosvgrast.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void render(NSVGrasterizer *r,NSVGimage *image,unsigned char *out) {
    assert(image != NULL);
    nsvgRasterize(r,image,0,0,1,out,12,12,48);
}

int main(void) {
    char a[]="<svg width='12' height='12'><path id='k' fill='#ff0000' fill-rule='evenodd' d='M1 1 H11 V11 H1 Z M4 4 H8 V8 H4 Z'/></svg>";
    char b[]="<svg width='12' height='12'><path id='k' fill='#0000ff' fill-rule='evenodd' d='M8 8 V4 H4 V8 Z M11 11 V1 H1 C1 4 1 8 1 11 Z'/></svg>";
    NSVGimage *first=nsvgParse(a,"px",96), *last=nsvgParse(b,"px",96);
    NSVGmorphPlan *plan=nsvgMorphPlanCreate(first,last);
    NSVGrasterizer*r=nsvgCreateRasterizer();
    unsigned char original0[576],original1[576],sample[576];
    assert(plan&&r);
    render(r,first,original0); render(r,last,original1);
    nsvgDelete(first); nsvgDelete(last);
    NSVGimage *zero=nsvgMorphSample(plan,0), *mid=nsvgMorphSample(plan,.5), *one=nsvgMorphSample(plan,1);
    render(r,zero,sample); assert(memcmp(sample,original0,sizeof sample)==0);
    render(r,one,sample); assert(memcmp(sample,original1,sizeof sample)==0);
    render(r,mid,sample);
    const int p=4*(3*12+3),hole=4*(6*12+6);
    assert(sample[hole+3]==0 && sample[p+3]==255 && sample[p]>120 && sample[p+2]>120 && sample[p+1]<4);
    NSVGimage bad={12,12,NULL};
    assert(nsvgMorphPlanCreate(zero,&bad)==NULL);
    nsvgDelete(zero);nsvgDelete(mid);nsvgDelete(one);
    nsvgMorphPlanDestroy(plan);nsvgDeleteRasterizer(r);
    puts("FIXED_CONSUMER NanoSVG endpoints=equal midpoint=hole");
}
