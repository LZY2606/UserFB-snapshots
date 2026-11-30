/* Fixed API call and minimal result; no group implementation. */
#include "plutovg.h"
#include <stdint.h>
#include <stdio.h>
#define REQUIRE(x) do{if(!(x)){fprintf(stderr,"API_CONSUMER_FAIL:%d:%s\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 plutovg_surface_t*s=plutovg_surface_create(4,2);REQUIRE(s);
 plutovg_canvas_t*c=plutovg_canvas_create(s);REQUIRE(c);
 REQUIRE(plutovg_canvas_begin_group(c,true,true,.5f));
 plutovg_canvas_set_rgb(c,1,0,0);plutovg_canvas_fill_rect(c,0,0,4,2);
 plutovg_canvas_set_rgb(c,0,1,0);plutovg_canvas_fill_rect(c,2,0,2,2);
 REQUIRE(plutovg_canvas_end_group(c));
 const uint32_t*p=(const uint32_t*)plutovg_surface_get_data(s);
 REQUIRE((p[0]>>24)>=127&&(p[0]>>24)<=128);
 REQUIRE((p[2]>>24)>=127&&(p[2]>>24)<=128);
 REQUIRE((p[0]&0x00ff0000u)>=0x007e0000u); REQUIRE((p[2]&0x0000ff00u)>=0x00007e00u);
 plutovg_canvas_destroy(c);plutovg_surface_destroy(s);puts("API_CONSUMER_COMPLETE");return 0;
}
