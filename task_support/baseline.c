#include "task_support/host.h"
#include <inttypes.h>
int main(void){
 const char* paths[]={".task-build/baltan.so",".task-build/vertigo.so"};
 for(int k=0;k<2;k++){
  struct host h;if(!host_open(&h,paths[k]))return 1;
  f0r_plugin_info_t info;h.info(&info);
  f0r_instance_t a=h.create(64,48),b=h.create(64,48);if(!a||!b)return 2;
  uint32_t in[3072],out[3072],alias[3072];uint64_t sum=0;
  for(unsigned f=0;f<40;f++){
   texture(in,64,48,f);memcpy(alias,in,sizeof(in));
   h.update(a,f/25.0,in,out);h.update(b,f/25.0,alias,alias);
   if(memcmp(out,alias,sizeof(out))){fprintf(stderr,"alias mismatch %s\n",info.name);return 3;}
   for(unsigned j=0;j<3072;j++){
    if((out[j]&0xff000000u)!=(in[j]&0xff000000u))return 4;
    sum=sum*1099511628211ull+out[j];
   }
  }
  if(!sum)return 5;
  printf("PLUGIN_BASELINE_OK %s frames=40 checksum=%" PRIu64 "\n",info.name,sum);
  h.destroy(a);h.destroy(b);host_close(&h);
 }
 return 0;
}
