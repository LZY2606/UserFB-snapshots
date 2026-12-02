#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "nanovg.h"
static int created(void *arg) { (void)arg; return 1; }
static int texture(void *arg,int t,int w,int h,int f,const unsigned char *data) { (void)arg;(void)t;(void)w;(void)h;(void)f;(void)data; return 1; }
static int drop(void *arg,int id) { (void)arg;(void)id;return 1; }
static void destroy(void *arg) { (void)arg; }
static void view(void *arg,float w,float h,float r) { (void)arg;(void)w;(void)h;(void)r; }
static void fill(void *arg,NVGpaint *paint,NVGcompositeOperationState op,NVGscissor *sc,float fringe,const float *bounds,const NVGpath *paths,int count) {
 (void)paint;(void)op;(void)bounds;
 assert(fabsf(sc->extent[0]-3)<0.001f && fabsf(sc->extent[1]-2)<0.001f);
 assert(fabsf(sc->xform[4]-5)<0.001f && fabsf(fringe-0.5f)<0.001f);
 assert(count==1 && paths[0].nfill>=4); ++*(int*)arg;
}
int main(void) {
 int calls=0; NVGparams args={0}; args.userPtr=&calls; args.renderCreate=created; args.renderCreateTexture=texture; args.renderDeleteTexture=drop; args.renderDelete=destroy; args.renderViewport=view; args.renderFill=fill;
 NVGcontext *vg=nvgCreateInternal(&args); assert(vg);
 nvgBeginFrame(vg,64,64,2); nvgScissor(vg,0,0,10,10); nvgIntersectScissor(vg,2,3,6,4); nvgBeginPath(vg); nvgRect(vg,0,0,11,11); nvgFill(vg);
 assert(calls==1); nvgDeleteInternal(vg); puts("BASELINE_OK axis_overlap=6x4 fill_calls=1");
}
