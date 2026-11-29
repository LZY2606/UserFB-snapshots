#include "FeedbackConvolver.h"
#include <cmath>
#include <cstdio>
static int verify(float out[2][9],bool feedback){
 const double a=1/.98,b=.1/.98;
 const double q0=.125*a,q1=.0625*b;
 for(int c=0;c<2;c++)for(int n=0;n<9;n++){
  double expected=0;
  if(n==0)expected=feedback?(c?b:a):(c?0:1);
  if(n==8)expected=feedback?(c?(.1*q0+q1)/.98:(q0+.2*q1)/.98):(c?0:.125);
  if(!std::isfinite(out[c][n])||std::fabs(out[c][n]-expected)>3e-5){std::fprintf(stderr,"FEEDBACK_PCM_REJECT phase=%s channel=%d frame=%d\n",feedback?"initial":"reset",c,n);return 0;}
 }return 1;
}
int main(){
 fftconvolver::FeedbackConvolver f;
 float ir[18]={},F[4]={0,.2f,.1f,0},zero[4]={},in[2][9]={},out[2][9]={};
 ir[0]=ir[9]=1;ir[8]=.125f;ir[17]=.0625f;in[0][0]=1;
 if(!f.init(2,8,9,ir,F))return 1;
 for(int off=0;off<9;){int n=off==0?1:(off==1?7:1);const float*p[2]={in[0]+off,in[1]+off};float*q[2]={out[0]+off,out[1]+off};f.process(p,q,n);off+=n;}
 if(!verify(out,true))return 2;
 fftconvolver::FeedbackStats s=f.stats();if(s.frames!=9||s.tailBlocks!=2)return 3;
 if(!f.setFeedback(zero))return 4;
 f.reset();s=f.stats();if(s.frames||s.tailBlocks)return 5;
 const float*p[2]={in[0],in[1]};float*q[2]={out[0],out[1]};f.process(p,q,9);
 if(!verify(out,false))return 6;
 s=f.stats();if(s.frames!=9||s.tailBlocks!=2)return 7;
 std::puts("FEEDBACK_API_BOUND algebra=1 tail=1 update=1 reset=1 stats=1 finite_pcm=1");return 0;
}
