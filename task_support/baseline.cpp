#include "gme/Spc_Dsp.h"
#include <cassert>
#include <cstdio>
#include <cstdint>
static void setup(Spc_Dsp &d, uint8_t *ram){
    ram[0x2000]=0xe8; ram[0x2001]=0x03;
    ram[0x2002]=0x30; ram[0x2003]=0xf8;
    uint8_t regs[Spc_Dsp::register_count]={};
    regs[Spc_Dsp::r_esa]=0x20;
    regs[Spc_Dsp::r_edl]=1;
    regs[Spc_Dsp::r_flg]=0x20;
    regs[Spc_Dsp::r_evoll]=64;
    regs[Spc_Dsp::r_evolr]=64;
    regs[Spc_Dsp::r_fir+0x70]=64;
    d.init(ram);
    d.load(regs);
}

int main(){
    uint8_t ram[65536]={};
    Spc_Dsp d;
    setup(d,ram);
    short pcm[8]={};
    d.set_output(pcm,8);
    d.run(17);
    assert(d.sample_count()==0);
    d.run(15);
    assert(d.sample_count()==2 && pcm[0]==250 && pcm[1]==-500);
    printf("SPC_BASELINE sample_count=%d l=%d r=%d\n",d.sample_count(),pcm[0],pcm[1]);
}
