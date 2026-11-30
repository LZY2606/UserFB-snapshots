#include "plutovg.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define OK(x) do {if(!(x)){fprintf(stderr,"baseline:%d %s\n",__LINE__,#x);return 1;}}while(0)
static uint32_t pixel(plutovg_surface_t*s,int x,int y){return ((uint32_t*)(plutovg_surface_get_data(s)+y*plutovg_surface_get_stride(s)))[x];}
int main(void){
 plutovg_surface_t*s=plutovg_surface_create(8,4); OK(s);
 plutovg_canvas_t*c=plutovg_canvas_create(s); OK(c);
 plutovg_canvas_set_rgba(c,1,0,0,.5f);
 plutovg_canvas_fill_rect(c,0,0,5,4); plutovg_canvas_fill_rect(c,3,0,5,4);
 unsigned a=pixel(s,1,1)>>24,b=pixel(s,4,1)>>24;
 OK(a>=127&&a<=128); OK(b>=191&&b<=192);
 printf("BASE alpha single=%u overlap=%u\n",a,b);
 plutovg_canvas_save(c); plutovg_canvas_clip_rect(c,0,0,2,4);
 plutovg_canvas_set_rgb(c,0,0,1); plutovg_canvas_paint(c);
 OK(pixel(s,1,1)==0xff0000ffu); OK((pixel(s,4,1)>>24)==b);
 plutovg_canvas_restore(c); plutovg_canvas_set_rgb(c,0,1,0); plutovg_canvas_fill_rect(c,6,0,2,4);
 OK(pixel(s,7,1)==0xff00ff00u); puts("BASE clip_restore=ok");
 plutovg_surface_t*t=plutovg_surface_create(2,2); OK(t);
 uint32_t*d=(uint32_t*)plutovg_surface_get_data(t);for(int i=0;i<4;++i)d[i]=0xff123456u;
 plutovg_canvas_set_texture(c,t,PLUTOVG_TEXTURE_TYPE_TILED,1,NULL); plutovg_surface_destroy(t);
 plutovg_canvas_paint(c); OK(pixel(s,5,2)==0xff123456u);
 puts("BASE texture_retained=ok");
 plutovg_canvas_destroy(c);plutovg_surface_destroy(s);puts("BASELINE_COMPLETE");return 0;
}
