#define OLIVEC_IMPLEMENTATION
#include "terrain/roam.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#define NEED(x) do {if(!(x)){fprintf(stderr,"API_PROBE_FAIL line=%d\n",__LINE__);return 71;}}while(0)
int main(void){
 float heights[9]={0};double m[16]={2,0,0,-1,0,0,2,-1,0,1,0,0,0,0,0,1};
 Olivec_Roam *r=olivec_roam_create(3,heights);NEED(r);
 NEED(olivec_roam_update(r,m,5,5,1.,64));Olivec_RoamStats a=olivec_roam_stats(r);
 NEED(a.leaves==2 && isfinite(a.max_error) && fabs(a.max_error)<1e-9);
 NEED(a.split_diamonds==0 && a.merge_diamonds==0 && a.forced_splits==0);
 Olivec_RoamLeaf l[2];NEED(olivec_roam_mesh(r,l,2)==2);NEED(l[0].id && l[1].id && l[0].id<l[1].id);
 uint32_t pixels[25],depth[25];float inf=INFINITY;for(int i=0;i<25;i++){pixels[i]=0xff000000;memcpy(depth+i,&inf,4);}
 NEED(olivec_roam_draw(r,olivec_canvas(pixels,5,5,5),olivec_canvas(depth,5,5,5),0xff0000ff,0xff00ff00));
 NEED(pixels[12]==0xff0000ff);float z;memcpy(&z,depth+12,4);NEED(isfinite(z)&&fabsf(z-.5f)<1e-6f);
 olivec_triangle3cz(olivec_canvas(pixels,5,5,5),olivec_canvas(depth,5,5,5),0,0,4,0,0,4,.25f,.25f,.25f,0xff00ff00,0xff00ff00,0xff00ff00);
 memcpy(&z,depth+6,4);NEED(isfinite(z)&&fabsf(z-.25f)<1e-6f&&pixels[6]==0xff00ff00);
 NEED(olivec_roam_update(r,m,5,5,1.,64));a=olivec_roam_stats(r);
 NEED(a.leaves==2&&isfinite(a.max_error)&&fabs(a.max_error)<1e-9&&a.split_diamonds==0&&a.merge_diamonds==0&&a.forced_splits==0);
 olivec_roam_destroy(r);puts("API_PROBE_OK flat leaves=2 z=0.5 stable=1");return 0;
}
