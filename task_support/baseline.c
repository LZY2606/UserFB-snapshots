#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "haloo3d.h"
#include "haloo3d_3d.h"
#include "haloo3d_ex.h"
#define main haloo3d_modelview_main
#include "../tests/t4_modelview.c"
#undef main
#define REQUIRE(x) do { if(!(x)) {fprintf(stderr,"baseline assertion: %s\n",#x); return 2;} } while(0)
static void draw(h3d_rasterface rv,h3d_fb *fb,uint16_t color) {
  H3DTRI_EASY_BEGIN(rv,fb->width,fb->height,linpol,1,bufi) {
    if(linpol[0] > fb->dbuffer[bufi]) {
      fb->dbuffer[bufi]=linpol[0]; fb->buffer[bufi]=color;
    }
    H3DTRI_LINPOL1(linpol);
  } H3DTRI_SCAN_END(fb->width);
}
int main(void) {
  h3d_fb fb;
  H3D_FB_INIT(&fb,32,24,sizeof(uint16_t));
  for(int i=0;i<32*24;i++) {fb.buffer[i]=0;fb.dbuffer[i]=0;}
  h3d_rasterface rv={0};
  rv[0].pos[0]=2;rv[0].pos[1]=2;
  rv[1].pos[0]=2;rv[1].pos[1]=22;
  rv[2].pos[0]=30;rv[2].pos[1]=12;
  for(int i=0;i<3;i++)rv[i].interpolants[0]=0.25f;
  draw(rv,&fb,0xfc00);
  for(int i=0;i<3;i++)rv[i].interpolants[0]=0.5f;
  draw(rv,&fb,0x83e0);
  for(int i=0;i<3;i++)rv[i].interpolants[0]=0.1f;
  draw(rv,&fb,0x801f);
  unsigned covered=0;
  for(int i=0;i<32*24;i++)if(fb.dbuffer[i]>0){covered++;REQUIRE(fb.dbuffer[i]==0.5f);REQUIRE(fb.buffer[i]==0x83e0);}
  REQUIRE(covered>200 && covered<400);
  h3d_3dface input={0},out[H3D_MAXCLIP];
  const float p[3][4]={{-0.5f,-0.5f,0,1},{-0.5f,0.5f,0,1},{0.5f,0,0,1}};
  for(int i=0;i<3;i++)for(int j=0;j<4;j++)input[i].pos[j]=p[i][j];
  int n=h3d_3dface_clip(input,out,0);
  REQUIRE(n==1);
  int normalized=h3d_3dface_normalize(out[0]);
  REQUIRE(normalized==0);
  h3d_fb tex; H3D_FB_INIT(&tex,2,2,sizeof(uint16_t));
  for(int i=0;i<4;i++)tex.buffer[i]=0x801f;
  for(int i=0;i<32*24;i++)fb.dbuffer[i]=0;
  for(int i=0;i<3;i++){rv[i].interpolants[0]=0.125f;rv[i].interpolants[1]=0.125f;rv[i].interpolants[2]=0.5f;}
  h3d_3dface_submit_texdepth(rv,&fb,&tex);
  unsigned textured=0;for(int i=0;i<32*24;i++)if(fb.dbuffer[i]>0){textured++;REQUIRE(fb.buffer[i]==0x801f);REQUIRE(fb.dbuffer[i]==0.5f);}
  REQUIRE(textured==covered);H3D_FB_FREE(&tex);
  h3d_fb_writeppmfile(&fb,".task-build/baseline.ppm",h3d_fb_out_A1R5G5B5);
  FILE *f=fopen(".task-build/baseline.ppm","rb");REQUIRE(f!=NULL);fseek(f,0,SEEK_END);long bytes=ftell(f);fclose(f);REQUIRE(bytes>2304);
  printf("BASELINE_STATIC_RASTER covered=%u clipped=%d center_depth=0.5 textured=272 ppm_bytes=%ld\n",covered,n,bytes);
  H3D_FB_FREE(&fb);
  return 0;
}
