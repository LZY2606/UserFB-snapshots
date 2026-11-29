#include "FFTConvolver.h"
#include "TwoStageFFTConvolver.h"
#include <cmath>
#include <cstdio>
#include <algorithm>
int main(){
 float in[73],ir[33]={},a[73],b[73];double maxa=0,maxb=0;
 for(int n=0;n<73;n++)in[n]=float((n%11)-5)/32;
 ir[0]=.5f;ir[7]=-.125f;ir[17]=.25f;ir[32]=.0625f;
 fftconvolver::FFTConvolver x;fftconvolver::TwoStageFFTConvolver y;
 if(!x.init(8,ir,33)||!y.init(8,16,ir,33))return 1;
 for(int off=0;off<73;){int len=std::min(7,73-off);x.process(in+off,a+off,len);y.process(in+off,b+off,len);off+=len;}
 for(int n=0;n<73;n++){double want=0;for(int k=0;k<33&&k<=n;k++)want+=double(ir[k])*in[n-k];if(!std::isfinite(a[n])||!std::isfinite(b[n]))return 2;maxa=std::max(maxa,std::fabs(a[n]-want));maxb=std::max(maxb,std::fabs(b[n]-want));if(maxa>1e-5||maxb>1e-5)return 3;}
 std::printf("BASELINE_FFT_OK frames=73 maxerr=%.9g\n",maxa);
 std::printf("BASELINE_TWO_STAGE_OK frames=73 maxerr=%.9g\n",maxb);return 0;
}
