#include <stdio.h>
#include <string.h>
#include "aribcaption/aribcaption.h"
static int alpha(aribcc_render_result_t*r,int x,int y){int a=0;for(unsigned n=0;n<r->image_count;n++){aribcc_image_t*i=&r->images[n];int xx=x-i->dst_x,yy=y-i->dst_y;if(xx>=0&&yy>=0&&xx<i->width&&yy<i->height&&i->bitmap[yy*i->stride+4*xx+3])a=i->bitmap[yy*i->stride+4*xx+3];}return a;}
int main(void){
 aribcc_context_t*c=aribcc_context_alloc();if(!c)return 2;aribcc_renderer_t*r=aribcc_renderer_alloc(c);
 if(!r||!aribcc_renderer_initialize(r,(aribcc_captiontype_t)0x80,(aribcc_fontprovider_type_t)0,(aribcc_textrenderer_type_t)0)||!aribcc_renderer_set_frame_size(r,960,540)||!aribcc_renderer_set_margins(r,0,0,0,0))return 3;
 uint8_t ix[2]={0,1},flc[1]={1};aribcc_color_t pal[2]={ARIBCC_MAKE_RGBA(255,0,0,255),ARIBCC_MAKE_RGBA(255,0,0,255)};
 aribcc_bitmap_t b={0};b.x=10;b.y=10;b.width=2;b.height=1;b.indices=ix;b.indices_size=2;b.palette=pal;b.palette_count=2;b.flashing_indices=flc;b.flashing_count=1;
 aribcc_paint_item_t p={ARIBCC_PAINT_BITMAP,0};aribcc_caption_t cap={0};cap.type=(aribcc_captiontype_t)0x80;cap.pts=1000;cap.wait_duration=2000;cap.plane_width=960;cap.plane_height=540;cap.bitmaps=&b;cap.bitmap_count=1;cap.paint_order=&p;cap.paint_count=1;
 if(!aribcc_renderer_append_caption(r,&cap))return 4;
 aribcc_render_result_t out={0};
 if(aribcc_renderer_render(r,1500,&out)<2||alpha(&out,10,10)!=255||alpha(&out,11,10)!=0){fputs("BITMAP_C_PHASE_REJECT\n",stderr);return 31;}
 aribcc_render_result_cleanup(&out);
 aribcc_renderer_set_bitmap_flashing_enabled(r,false);
 if(aribcc_renderer_render(r,1500,&out)<2||alpha(&out,11,10)!=255){fputs("BITMAP_C_SWITCH_REJECT\n",stderr);return 32;}
 aribcc_render_result_cleanup(&out);aribcc_renderer_free(r);aribcc_context_free(c);puts("BITMAP_C_API_OK");return 0;
}
