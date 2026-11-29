#include "task_support/fixture.h"
#include "boxblur.h"
#define NEED(x,msg) do{if(!(x)){fprintf(stderr,"MASK_CONSUMER_FAIL %s\n",msg);return 36;}}while(0)
int main(void){
 VSFrameInfo fi;NEED(vsFrameInfoInit(&fi,FIX_W,FIX_H,PF_GRAY8),"frameinfo");
 VSFrame in,out,scratch,old;vsFrameAllocate(&in,&fi);vsFrameAllocate(&out,&fi);vsFrameAllocate(&scratch,&fi);vsFrameAllocate(&old,&fi);fill_frame(&in,0,0);
 uint8_t validity[FIX_H*(FIX_W+3)];memset(validity,255,sizeof(validity));
 NEED(boxblurPlanarMasked(&out,&in,&scratch,&fi,3,validity,FIX_W+3)==VS_OK,"masked blur call");
 boxblurPlanar(&old,&in,&scratch,&fi,3,BoxBlurNoColor);
 for(int y=0;y<FIX_H;y++)NEED(memcmp(old.data[0]+y*old.linesize[0],out.data[0]+y*out.linesize[0],FIX_W)==0,"all-valid blur compatibility");
 VSMotionDetect md={0};VSMotionDetectConfig c=vsMotionDetectGetDefaultConfig("consumer");c.stepSize=2;c.numThreads=1;
 NEED(vsMotionDetectInit(&md,&c,&fi)==VS_OK,"detect init");
 LocalMotions m;NEED(vsMotionDetectionMasked(&md,&m,&in,validity,FIX_W+3)==VS_OK,"new detect first call");
 NEED(vs_vector_size(&m)==0,"first frame empty");vs_vector_del(&m);
 NEED(vsMotionDetectionMasked(&md,&m,&in,validity,FIX_W+3)==VS_OK,"new detect second call");
 NEED(vs_vector_size(&m)>0,"normal match required");NEED(finite_motions(&m),"finite local match and contrast");
 VSTransform t=vsSimpleMotionsToTransform(fi,"consumer",&m);NEED(finite_transform(t),"finite transform");NEED(zero_transform(t),"stable transform values");vs_vector_del(&m);
 int before=md.frameNum;memset(&m,0,sizeof(m));LocalMotions saved=m;
 NEED(vsMotionDetectionMasked(&md,&m,&in,validity,FIX_W-1)==VS_ERROR,"bad stride rejected");
 NEED(md.frameNum==before&&!memcmp(&m,&saved,sizeof(m)),"invalid request unconsumed");
 memset(validity,0,sizeof(validity));
 NEED(vsMotionDetectionMasked(&md,&m,&in,validity,FIX_W+3)==VS_OK,"empty-valid call");NEED(vs_vector_size(&m)==0,"empty support has no motions");vs_vector_del(&m);
 vsMotionDetectionCleanup(&md);vsFrameFree(&in);vsFrameFree(&out);vsFrameFree(&scratch);vsFrameFree(&old);puts("MASK_CONSUMER_OK");return 0;
}
