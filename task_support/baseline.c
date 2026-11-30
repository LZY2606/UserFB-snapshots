#define OLIVEC_IMPLEMENTATION
#include "olive.c"
#include <stdio.h>
#include <math.h>
#include <string.h>
int main(void){
 uint32_t p[8*8],z[8*8],tex[4]={0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
 Olivec_Canvas c=olivec_canvas(p,8,8,8),d=olivec_canvas(z,8,8,8),t=olivec_canvas(tex,2,2,2);
 olivec_fill(c,0xff000000);olivec_triangle(c,1,1,6,1,1,6,0xff0000ff);
 if(p[2*8+2]!=0xff0000ff||p[7*8+7]!=0xff000000)return 2;
 olivec_triangle3z(d,1,1,6,1,1,6,.25f,.25f,.25f);float v;memcpy(&v,&z[18],4);
 if(!isfinite(v)||fabsf(v-.25f)>1e-6f)return 3;
 olivec_triangle3uv(c,1,1,6,1,1,6,0,0,1,0,0,1,1,1,1,t);
 if((p[18]&0xff000000)!=0xff000000)return 4;
 printf("BASELINE olive triangle=red depth=%.2f textured_alpha=255\n",v);return 0;
}
