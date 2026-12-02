#include "pixel_probe.h"
int main(void){
 ASS_Library*l=ass_library_init();if(!l)return 2;
 ASS_Renderer*r=fixture_renderer(l);ASS_Track*t=fixture_track(l);
 if(!r||!t)return 3;
 int changed=0;Footprint a=footprint(ass_render_frame(r,t,1000,&changed));
 ass_set_contextual_wrap_enabled(r,1);
 Footprint b=footprint(ass_render_frame(r,t,1000,&changed));
 if(!a.sum||!b.sum||b.hash==a.hash||b.maxy-b.miny<=a.maxy-a.miny){
  fprintf(stderr,"CONTEXT_GEOMETRY_REJECT old=%d..%d new=%d..%d sum=%llu/%llu\n",a.miny,a.maxy,b.miny,b.maxy,(unsigned long long)a.sum,(unsigned long long)b.sum);return 21;
 }
 ass_set_contextual_wrap_enabled(r,0);
 Footprint c=footprint(ass_render_frame(r,t,1000,&changed));
 if(c.hash!=a.hash){fprintf(stderr,"CONTEXT_TOGGLE_REJECT\n");return 22;}
 printf("CONTEXT_API_OK\n");ass_free_track(t);ass_renderer_done(r);ass_library_done(l);return 0;
}
