#ifndef CONTEXT_PIXEL_PROBE_H
#define CONTEXT_PIXEL_PROBE_H
#include "fixture.h"
#include <stdint.h>
typedef struct {int minx,miny,maxx,maxy; uint64_t sum,hash;} Footprint;
static Footprint footprint(ASS_Image *i) {
 unsigned char a[320*180]={0};
 for(;i;i=i->next)for(int y=0;y<i->h;y++)for(int x=0;x<i->w;x++){
  int px=i->dst_x+x,py=i->dst_y+y;
  if(px<0||py<0||px>=320||py>=180)continue;
  unsigned v=(unsigned)i->bitmap[y*i->stride+x]*(255-(i->color&255))/255;
  unsigned char *d=&a[py*320+px];*d=255-(255-*d)*(255-v)/255;
 }
 Footprint p={320,180,-1,-1,0,UINT64_C(1469598103934665603)};
 for(int y=0;y<180;y++)for(int x=0;x<320;x++){
  unsigned v=a[y*320+x];p.hash=(p.hash^v)*UINT64_C(1099511628211);p.sum+=v;
  if(!v)continue;if(x<p.minx)p.minx=x;if(x>p.maxx)p.maxx=x;
  if(y<p.miny)p.miny=y;if(y>p.maxy)p.maxy=y;
 }
 return p;
}
#endif
