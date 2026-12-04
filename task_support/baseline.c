#include "ym3438.h"
#include <assert.h>
#include <stdio.h>
static void step(ym3438_t*c,unsigned n){Bit16s b[2];while(n--)OPN2_Clock(c,b);}
static void reg(ym3438_t*c,unsigned p,unsigned a,unsigned v){OPN2_Write(c,p,a);step(c,24);OPN2_Write(c,p+1,v);step(c,24);}
int main(void){ym3438_t c;Bit16s b[2];OPN2_Reset(&c);OPN2_SetChipType(ym3438_mode_ym2612|ym3438_mode_readmode);reg(&c,2,0xb6,0xc0);reg(&c,0,0x2b,0x80);reg(&c,0,0x2a,0xf0);long sum=0;for(unsigned i=0;i<2400;i++){OPN2_Clock(&c,b);sum+=b[0]<0?-b[0]:b[0];sum+=b[1]<0?-b[1]:b[1];}assert(sum>100);assert(c.cycles<24);printf("OPN2_BASELINE_OK clocks=2400 energy=%ld\n",sum);}
