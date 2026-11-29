#include "task_support/fixture.h"
#include <inttypes.h>
#define NEED(x,n) do {if(!(x)){fprintf(stderr,"BASELINE_FAIL %s\n",#x);return n;}}while(0)
int main(void){
 VSFrameInfo fi;NEED(vsFrameInfoInit(&fi,FIX_W,FIX_H,PF_GRAY8),1);
 VSFrame in,out;vsFrameAllocate(&in,&fi);vsFrameAllocate(&out,&fi);fill_frame(&in,0,0);
 VSMotionDetect md={0};VSMotionDetectConfig c=vsMotionDetectGetDefaultConfig("baseline");c.stepSize=2;c.numThreads=1;
 NEED(vsMotionDetectInit(&md,&c,&fi)==VS_OK,2);
 LocalMotions m;NEED(vsMotionDetection(&md,&m,&in)==VS_OK,3);NEED(vs_vector_size(&m)==0,4);vs_vector_del(&m);
 NEED(vsMotionDetection(&md,&m,&in)==VS_OK,5);int n=vs_vector_size(&m);NEED(n>0&&finite_motions(&m),6);
 VSTransform t=vsSimpleMotionsToTransform(fi,"baseline",&m);NEED(zero_transform(t),7);
 printf("MOTION_BASELINE_OK local=%d frameNum=%d\n",n,md.frameNum);vs_vector_del(&m);
 VSTransformData td;VSTransformConfig tc=vsTransformGetDefaultConfig("baseline-warp");tc.crop=VSCropBorder;tc.optZoom=0;tc.lensCorrection=VSLensCorrectOff;tc.estimateLensDistortion=0;
 NEED(vsTransformDataInit(&td,&tc,&fi,&fi)==VS_OK,8);
 NEED(vsTransformPrepare(&td,&in,&out)==VS_OK,9);NEED(vsDoTransform(&td,t)==VS_OK,10);NEED(vsTransformFinish(&td)==VS_OK,11);
 uint64_t sum=0;for(int y=0;y<FIX_H;y++){NEED(memcmp(in.data[0]+y*in.linesize[0],out.data[0]+y*out.linesize[0],FIX_W)==0,12);for(int x=0;x<FIX_W;x++)sum=sum*1099511628211ull+out.data[0][y*out.linesize[0]+x];}
 printf("WARP_BASELINE_OK bytes=76800 checksum=%" PRIu64 "\n",sum);
 vsTransformDataCleanup(&td);vsMotionDetectionCleanup(&md);vsFrameFree(&in);vsFrameFree(&out);return 0;
}
