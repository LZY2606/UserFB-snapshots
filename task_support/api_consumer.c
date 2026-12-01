#include "fixture.h"
#include <stdio.h>
static int fail(const char*s){fprintf(stderr,"API_CONTRACT_REJECT %s\n",s);return 41;}
int main(void){
 task_fixture a=task_make_fixture(),b=task_make_fixture();float al[1024],ar[1024],bl[1024],br[1024];double depth=7,diff=0,energy=0;int i;
 if(!a.synth||!b.synth)return fail("fixture");
 if(fluid_synth_get_fm_route(b.synth,0,1,&depth)!=0||!isfinite(depth)||depth!=0)return fail("default");
 if(fluid_synth_set_fm_route(NULL,0,1,12)!=(-1)||fluid_synth_set_fm_route(b.synth,0,1,NAN)!=(-1))return fail("invalid");
 if(fluid_synth_set_fm_route(b.synth,0,1,12)!=0||fluid_synth_get_fm_route(b.synth,0,1,&depth)!=0)return fail("route");
 if(!isfinite(depth)){fprintf(stderr,"API_NUMERIC_REJECT route\n");return 42;}if(fabs(depth-12)>1e-12)return fail("depth");
 fluid_synth_noteon(a.synth,0,60,100);fluid_synth_noteon(a.synth,1,67,100);fluid_synth_noteon(b.synth,0,60,100);fluid_synth_noteon(b.synth,1,67,100);
 if(fluid_synth_write_float(a.synth,1024,al,0,1,ar,0,1)!=0||fluid_synth_write_float(b.synth,1024,bl,0,1,br,0,1)!=0)return fail("render");
 for(i=0;i<1024;i++){
  if(!isfinite(al[i])||!isfinite(ar[i])||!isfinite(bl[i])||!isfinite(br[i])){fprintf(stderr,"API_NUMERIC_REJECT pcm frame=%d\n",i);return 42;}
  diff+=fabs(al[i]-bl[i])+fabs(ar[i]-br[i]);energy+=fabs(bl[i])+fabs(br[i]);
 }
 if(!isfinite(diff)||!isfinite(energy)||energy<1e-6||diff<1e-5)return fail("no_audio_effect");
 fluid_synth_system_reset(b.synth);
 if(fluid_synth_get_fm_route(b.synth,0,1,&depth)!=0||!isfinite(depth)||fabs(depth-12)>1e-12)return fail("reset_route");
 if(fluid_synth_write_float(b.synth,64,bl,0,1,br,0,1)!=0)return fail("reset_render");
 for(i=0;i<64;i++){if(!isfinite(bl[i])||!isfinite(br[i]))return fail("reset_finite");if(fabs(bl[i])>1e-7||fabs(br[i])>1e-7)return fail("reset_silent");}
 task_drop_fixture(&a);task_drop_fixture(&b);puts("API_CONSUMER_OK");return 0;
}
