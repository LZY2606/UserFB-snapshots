#include <q/pitch/bacf_period_detector.hpp>
#include <q/synth/grain.hpp>
#include <q/utility/fractional_ring_buffer.hpp>
#include <cmath>
#include <iostream>
#include <vector>
int main(){namespace q=cycfi::q;
 q::bacf_period_detector detector(q::frequency{80},q::frequency{1000},48000,q::dB(-30));
 size_t accepted=0;double last=0;for(size_t i=0;i<48000;++i){float s=0.35f*std::sin(2*q::pi*200*i/48000.);if(detector(s)){auto f=detector.fundamental();if(f._period>0){if(!std::isfinite(f._period)||!std::isfinite(f._periodicity))return 2;last=48000/f._period;++accepted;}}}
 using buffer=q::fractional_ring_buffer<float,std::vector<float>,float,q::sample_interpolation::hermite>;
 buffer b(2048);for(int i=0;i<2048;++i)b.push(0.25f);q::grain<> grain{48000};grain.spawn(32.25f,512);double energy=0;for(int i=0;i<512;++i){b.push(0.25f);double s=grain(b);if(!std::isfinite(s))return 3;energy+=s*s;}
 if(!accepted||std::abs(last-200)>2||energy<=0)return 4;
 std::cout<<"BASELINE_BACF_OK accepted="<<accepted<<" hz="<<last<<"\nBASELINE_GRAIN_OK energy="<<energy<<'\n';
}
