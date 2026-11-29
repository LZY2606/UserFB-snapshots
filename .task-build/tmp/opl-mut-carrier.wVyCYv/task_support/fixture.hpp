#ifndef TASK_OPL_FIXTURE_HPP
#define TASK_OPL_FIXTURE_HPP
// Deterministic register fixture only; no independent reference or expected PCM.
#include "adlmidi.h"
#include "src/chips/dosbox/dbopl.h"
namespace task_fixture {
static const unsigned offsets[4]={0,3,8,11};
static const unsigned levels[4]={24,28,30,8};
template<class Write> void setup(Write write,int algorithm,bool moving_envelope){
 write(0x105,1);write(0x104,1);write(0x08,0);write(0xbd,0);
 for(int i=0;i<4;i++){
  write(0x20+offsets[i],0x21);write(0x40+offsets[i],levels[i]);
  write(0x60+offsets[i],moving_envelope?0xfb:0xf0);
  write(0x80+offsets[i],moving_envelope?0x48:0x00);write(0xe0+offsets[i],0);
 }
 write(0xc0,0x3c|(algorithm&1));write(0xc3,0x30|((algorithm>>1)&1));
 write(0xa0,0x98);write(0xb0,0x31);
}
static void setup_chip(DBOPL::Chip&c,int a,bool e){setup([&](unsigned r,unsigned v){c.WriteReg(r,(Bit8u)v);},a,e);}
static int setup_player(ADL_MIDIPlayer*p,int a,bool e){
 // Apply native-rate setup before rebuilding the final one-chip layout.
 if(!p||adl_switchEmulator(p,ADLMIDI_EMU_DOSBOX)||adl_setNumChips(p,2)||adl_setRunAtPcmRate(p,1)||adl_setNumChips(p,1))return 1;
 adl_setAutoArpeggio(p,0);
 setup([&](unsigned r,unsigned v){adl_rt_rawOPL3(p,0,(ADL_UInt16)r,(ADL_UInt8)v);},a,e);return 0;
}
}
#endif
