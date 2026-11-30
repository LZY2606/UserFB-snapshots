#include "lc3.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
static void encode(lc3_encoder_t e, unsigned char *b, int offset){
    short pcm[160];
    for(int i=0;i<160;i++) pcm[i]=(short)(12000*sin(6.283185307179586*(i+offset)/23.0));
    assert(lc3_encode(e,LC3_PCM_FORMAT_S16,pcm,1,40,b)==0);
}

int main(void){
    lc3_encoder_mem_16k_t em;
    lc3_decoder_mem_16k_t dm;
    lc3_encoder_t e=lc3_setup_encoder(10000,16000,16000,&em);
    lc3_decoder_t d=lc3_setup_decoder(10000,16000,16000,&dm);
    assert(d && e && lc3_frame_samples(10000,16000)==160);
    unsigned char bytes[40];
    short pcm[160];
    long active=0;
    for(int i=0;i<2;i++) {
        encode(e,bytes,i*160);
        assert(lc3_decode(d,bytes,40,LC3_PCM_FORMAT_S16,pcm,1)==0);
        for(int j=0;j<160;j++) active+=pcm[j]!=0;
    }
    int plc=lc3_decode(d,NULL,40,LC3_PCM_FORMAT_S16,pcm,1);
    assert(plc==1 && active);
    printf("LC3_BASELINE frames=3 samples=%d active=%d plc=%d\n",160,active>0,plc);
}
