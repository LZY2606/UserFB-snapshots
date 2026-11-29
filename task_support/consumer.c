#include "task_support/host.h"
#include "camera_motion.h"
#include <math.h>
#define REQUIRE(x,msg) do {if(!(x)){fprintf(stderr,"CAMERA_CONSUMER_FAIL %s\n",msg);return 21;}}while(0)
int main(void){
 uint32_t in[3072],aout[3072],bout[3072];texture(in,64,48,0);
 int dx=97,dy=97;
 REQUIRE(f0r_camera_translation(in,in,64,48,&dx,&dy)==1,"translation accepted");
 REQUIRE(dx==0&&dy==0,"translation result");
 const char*paths[]={".task-build/baltan.so",".task-build/vertigo.so"};
 for(int k=0;k<2;k++){
  struct host h;REQUIRE(host_open(&h,paths[k]),"plugin open");
  f0r_plugin_info_t pi;h.info(&pi);int idx=k==0?0:2;
  REQUIRE(pi.num_params==idx+1,"appended Camera Compensation parameter");
  f0r_param_info_t p;h.paraminfo(&p,idx);
  REQUIRE(p.type==F0R_PARAM_BOOL&&strcmp(p.name,"Camera Compensation")==0,"parameter metadata");
  f0r_instance_t a=h.create(64,48),b=h.create(64,48);REQUIRE(a&&b,"construct");
  double value=-1;h.get(b,&value,idx);REQUIRE(isfinite(value)&&value==0,"default off");
  value=1;h.set(b,&value,idx);value=-1;h.get(b,&value,idx);REQUIRE(isfinite(value)&&value==1,"parameter persistence");
  for(int f=0;f<2;f++){
   h.update(a,f/25.0,in,aout);h.update(b,f/25.0,in,bout);
   REQUIRE(memcmp(aout,bout,sizeof(aout))==0,"zero-motion original recurrence");
  }
  h.destroy(a);h.destroy(b);host_close(&h);
 }
 puts("CAMERA_CONSUMER_OK");return 0;
}
