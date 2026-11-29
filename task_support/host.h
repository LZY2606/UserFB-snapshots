#ifndef TASK_HOST_H
#define TASK_HOST_H
#include "frei0r.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct host {
 void *lib;
 int (*init)(void); void (*deinit)(void);
 void (*info)(f0r_plugin_info_t*);
 void (*paraminfo)(f0r_param_info_t*,int);
 f0r_instance_t (*create)(unsigned,unsigned);
 void (*destroy)(f0r_instance_t);
 void (*set)(f0r_instance_t,f0r_param_t,int);
 void (*get)(f0r_instance_t,f0r_param_t,int);
 void (*update)(f0r_instance_t,double,const uint32_t*,uint32_t*);
};
#define HOST_SYM(member,name) do { *(void**)(&h->member)=dlsym(h->lib,name); if(!h->member){fprintf(stderr,"missing %s\n",name);return 0;} } while(0)
static int host_open(struct host *h,const char *path){
 memset(h,0,sizeof(*h)); h->lib=dlopen(path,RTLD_NOW|RTLD_LOCAL);
 if(!h->lib){fprintf(stderr,"dlopen: %s\n",dlerror());return 0;}
 HOST_SYM(init,"f0r_init"); HOST_SYM(deinit,"f0r_deinit");
 HOST_SYM(info,"f0r_get_plugin_info");HOST_SYM(paraminfo,"f0r_get_param_info");
 HOST_SYM(create,"f0r_construct");HOST_SYM(destroy,"f0r_destruct");
 HOST_SYM(set,"f0r_set_param_value");HOST_SYM(get,"f0r_get_param_value");HOST_SYM(update,"f0r_update");
 return h->init()!=0;
}
static void host_close(struct host*h){h->deinit();dlclose(h->lib);}
static void texture(uint32_t *p,unsigned w,unsigned h,unsigned frame){
 for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
 unsigned r=(x*23+y*41+frame*17)&255,g=(x*71+y*3+frame*29)&255,b=(x*11+y*67+frame*13)&255;
 p[y*w+x]=0x7f000000u|(b<<16)|(g<<8)|r;
 }
}
#endif
