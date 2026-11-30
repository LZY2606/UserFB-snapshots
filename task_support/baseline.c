#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bcg729/encoder.h"
#include "bcg729/decoder.h"
#include "typedef.h"
static uint16_t advance(uint16_t s, unsigned n) {
    while(n--) s=(uint16_t)((uint32_t)s*31821u+13849u);
    return s;
}
int main(void) {
    bcg729EncoderChannelContextStruct *e=initBcg729EncoderChannel(0);
    bcg729DecoderChannelContextStruct *d=initBcg729DecoderChannel();
    int16_t in[80],out[80]; uint8_t pkt[10],len;
    uint64_t speech=0,noise=0; unsigned f,i;
    assert(e && d);
    for(f=0;f<8;f++) {
        for(i=0;i<80;i++) in[i]=(((f*80+i)%53)<26?4000:-4000)+(int16_t)((i*17)%101);
        bcg729Encoder(e,in,pkt,&len); assert(len==10);
        bcg729Decoder(d,pkt,len,0,0,0,out);
        for(i=0;i<80;i++) speech+=(int32_t)out[i]*(int32_t)out[i];
        assert(d->CNGpseudoRandomSeed==11111);
    }
    const uint8_t sid[2]={0,32};
    uint16_t expected=11111;
    for(f=0;f<5;f++) {
        bcg729Decoder(d,f?NULL:sid,f?0:2,0,1,0,out);
        expected=advance(expected,966);
        assert(d->CNGpseudoRandomSeed==expected);
        assert(d->previousFrameIsActiveFlag==0);
        for(i=0;i<80;i++) noise+=(int32_t)out[i]*(int32_t)out[i];
    }
    assert(speech>0 && noise>0);
    printf("BCG729_BASELINE speech_frames=8 noise_frames=5 speech_energy=%llu noise_energy=%llu seed=%u\n",(unsigned long long)speech,(unsigned long long)noise,expected);
    closeBcg729EncoderChannel(e); closeBcg729DecoderChannel(d);
    return 0;
}
