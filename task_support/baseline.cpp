#include "signalsmith-stretch.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
static void require(bool ok){if(!ok)std::exit(2);}
static double peak(const std::vector<float>& x, double centre){
 double best=0, answer=0;
 for(int k=-80;k<=80;++k){double f=centre+k*.1, re=0,im=0;
  for(int n=12000;n<36000;++n){double p=2*M_PI*f*n/48000;re+=x[n]*cos(p);im+=x[n]*sin(p);}
  double e=re*re+im*im;if(e>best){best=e;answer=f;}
 }return answer;
}
int main(){
 const int n=48000;std::vector<float> l(n),r(n),a(n),b(n);
 for(int i=0;i<n;++i){l[i]=.3*sin(2*M_PI*223.5*i/48000);r[i]=-l[i];}
 for(int split=0;split<2;++split)for(double ratio:{1.,1.1}){
  signalsmith::stretch::SignalsmithStretch<float> s(42);s.configure(2,2048,256,split);s.reset();s.setTransposeFactor(ratio);
  for(int i=0;i<n;){int c=std::min(257,n-i);const float* in[]={l.data()+i,r.data()+i};float* out[]={a.data()+i,b.data()+i};s.process(in,c,out,c);i+=c;}
  double energy=0, anti=0;for(int i=12000;i<36000;++i){require(std::isfinite(a[i]));energy+=a[i]*a[i];anti=std::max(anti,double(std::abs(a[i]+b[i])));}
  double f=peak(a,223.5*ratio);require(energy/24000>.01 && std::abs(f-223.5*ratio)<.7 && anti<2e-5);
  std::printf("BASELINE_MANUAL split=%d ratio=%.2f peak=%.2f rms=%.6f anti=%.8f latency=%d\n",split,ratio,f,sqrt(energy/24000),anti,s.inputLatency()+s.outputLatency());
 }
 std::puts("SOURCE_GAP no scale/voicing/target-state API; estimateFrequency is formant-only");
 std::puts("BASELINE_COMPLETE");
}
