#include <StftPitchShift/StftPitchShift.h>
#include <cmath>
#include <iostream>
#include <vector>
void legacy_render(const double*,size_t,double*);
int main(){
 const size_t n=8192;std::vector<double> x(n),y(n),ref(n);
 for(size_t i=0;i<n;++i)x[i]=0.25*std::sin(2*std::acos(-1.)*437*i/48000.)+0.08*std::sin(2*std::acos(-1.)*931*i/48000.);
 stftpitchshift::StftPitchShift p(512,128,48000);p.shiftpitch(x,y,1.5);legacy_render(x.data(),n,ref.data());
 double energy=0,error=0;for(size_t i=0;i<n;++i){if(!std::isfinite(y[i])||!std::isfinite(ref[i]))return 2;energy+=y[i]*y[i];error=std::max(error,std::abs(y[i]-ref[i]));}
 if(!(energy>1)||error>2e-8)return 3;
 std::cout<<"BASELINE_PRODUCTION_OK samples="<<n<<" energy="<<energy<<"\nLEGACY_MAX_ERROR="<<error<<'\n';
}
