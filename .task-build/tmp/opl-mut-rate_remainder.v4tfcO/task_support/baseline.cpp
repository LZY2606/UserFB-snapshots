#include "fixture.hpp"
#include <cstdio>
#include <vector>
#include <cstdint>
int main(){DBOPL::InitTables();long long total=0;for(int a=0;a<4;a++){
 DBOPL::Chip c;c.Setup(49716);task_fixture::setup_chip(c,a,true);
 std::vector<Bit32s> raw(2048);c.GenerateBlock3(1024,raw.data());long long e=0;for(auto x:raw)e+=(long long)x*x;
 if(!e||c.chan[0].op[0].state==DBOPL::Operator::OFF)return 2;
 ADL_MIDIPlayer*p=adl_init(49716);if(task_fixture::setup_player(p,a,true))return 3;
 std::vector<short> pcm(2048);if(adl_generate(p,2048,pcm.data())!=2048)return 4;
 long long pe=0;for(auto x:pcm)pe+=(long long)x*x;if(!pe)return 5;
 adl_rt_rawOPL3(p,0,0xb0,0x11);if(adl_generate(p,512,pcm.data())!=512)return 6;
 std::printf("OPL_BASELINE algorithm=%d core_energy=%lld public_energy=%lld\n",a,e,pe);total+=e;adl_close(p);
 }std::printf("OPL_BASELINE_OK algorithms=4 energy=%lld\n",total);return 0;}
