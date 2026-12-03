#include <q/fx/psola.hpp>
#include <q/pitch/bacf_period_detector.hpp>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>
static bool finite_state(const cycfi::q::psola_state&s){return std::isfinite(s.source_first)&&std::isfinite(s.source_second)&&std::isfinite(s.source_period)&&std::isfinite(s.target_period)&&std::isfinite(s.window_sum);}
int main(){namespace q=cycfi::q;
 q::bacf_period_detector d(q::frequency{80},q::frequency{1000},48000,q::dB(-30));
 q::psola p(48000,80,1000);p.set_factor(1.25f);if(p.latency()!=4800)return 10;
 double energy=0;bool saw_cycle=false;std::vector<float> rendered;rendered.reserve(24000);for(std::uint64_t i=0;i<24000;++i){float x=0.3f*std::sin(2*std::acos(-1.)*200*i/48000.);float y=p(x);rendered.push_back(y);
  if(!std::isfinite(y)){std::cerr<<"API_PCM_NONFINITE\n";return 11;}if(i>9600)energy+=double(y)*y;
  if(d(x)){auto c=d.accepted_cycle();if(c.valid){if(!std::isfinite(c.first)||!std::isfinite(c.second)||!std::isfinite(c.period)){std::cerr<<"API_CYCLE_NONFINITE\n";return 12;}if(!(c.first>=0&&c.second>c.first&&c.period>0&&c.harmonic>0&&c.analysis_end==i+1))return 13;if(std::abs((c.second-c.first)/c.harmonic-c.period)>2e-3)return 14;saw_cycle=true;}}
 }
 double re=0,im=0;for(size_t i=9600;i<rendered.size();++i){double a=2*std::acos(-1.)*250*i/48000.;re+=rendered[i]*std::cos(a);im-=rendered[i]*std::sin(a);}if(!std::isfinite(re)||!std::isfinite(im)||std::hypot(re,im)<100){std::cerr<<"API_SHIFTED_TONE\n";return 19;}
 auto s=p.state();if(!finite_state(s)){std::cerr<<"API_STATE_NONFINITE\n";return 15;}
 if(!saw_cycle||s.input_frames!=24000||s.output_frames!=24000||!s.accepted_cycles||!s.spawned_grains||!(energy>1))return 16;
 if(s.source_period<=0||s.target_period<=0||std::abs(s.target_period-s.source_period/1.25)>1)return 17;
 p.reset();d.reset();s=p.state();if(!finite_state(s)||s.input_frames||s.output_frames||s.accepted_cycles||s.spawned_grains||s.active_grains||d.accepted_cycle().valid)return 18;
 std::cout<<"API_CONSUMER_OK samples=24000\n";
}
