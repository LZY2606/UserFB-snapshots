#ifndef MASK_FIXTURE_H
#define MASK_FIXTURE_H
#include "motiondetect.h"
#include "transform.h"
#include "localmotion2transform.h"
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define FIX_W 320
#define FIX_H 240
static unsigned pattern(int x,int y){
 uint32_t z=(uint32_t)x*0x1f123bb5u^(uint32_t)y*0x9e3779b9u;
 z^=z>>16;z*=0x7feb352du;z^=z>>15;return 16+(z%224);
}
static void fill_frame(VSFrame*f,int dx,int dy){
 for(int y=0;y<FIX_H;y++)for(int x=0;x<FIX_W;x++)f->data[0][y*f->linesize[0]+x]=(uint8_t)pattern(x-dx,y-dy);
}
static int finite_transform(VSTransform t){
 return isfinite(t.x)&&isfinite(t.y)&&isfinite(t.alpha)&&isfinite(t.zoom)&&isfinite(t.barrel)&&isfinite(t.rshutter);
}
static int zero_transform(VSTransform t){
 return finite_transform(t)&&fabs(t.x)<1e-8&&fabs(t.y)<1e-8&&fabs(t.alpha)<1e-8&&fabs(t.zoom)<1e-8&&fabs(t.barrel)<1e-8&&fabs(t.rshutter)<1e-8;
}
static int finite_motions(const LocalMotions*m){
 for(int i=0;i<vs_vector_size(m);i++){const LocalMotion*p=(const LocalMotion*)vs_vector_get(m,i);if(!isfinite(p->match)||!isfinite(p->contrast)||p->match<0||p->contrast<0)return 0;}
 return 1;
}
#endif
