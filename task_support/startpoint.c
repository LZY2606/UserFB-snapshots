#include "emu76489.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
int main(void){int q,i;uint32_t hash=2166136261u;long long energy=0;for(q=0;q<2;q++){
 SNG*a=SNG_new(3579545,44100),*b=SNG_new(3579545,44100);assert(a&&b);SNG_reset(a);SNG_reset(b);SNG_set_quality(a,q);SNG_set_quality(b,q);
 SNG_writeIO(a,0x81);SNG_writeIO(a,0x07);SNG_writeIO(a,0x90);SNG_writeIO(b,0x81);SNG_writeIO(b,0x07);SNG_writeIO(b,0x90);
 for(i=0;i<4096;i++){int32_t v[2];int16_t mono=SNG_calc(a);SNG_calc_stereo(b,v);assert(v[0]==mono&&v[1]==mono);energy+=(long long)mono*mono;hash=(hash^(uint16_t)mono)*16777619u;}
 SNG_writeGGIO(b,0x10);for(i=0;i<128;i++){int32_t v[2];SNG_calc_stereo(b,v);assert(v[1]==0);assert(v[0]==b->ch_out[0]);}
 SNG_delete(a);SNG_delete(b);
 }assert(energy>1000000);printf("PSG_BASELINE samples=8192 modes=2 hash=%08x energy=%lld GG_right=0\n",hash,energy);return 0;}
