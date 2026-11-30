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

#include "lc3_group.h"

int main(void){
    lc3_encoder_mem_16k_t ea,eb;
    lc3_decoder_mem_16k_t da,db;
    lc3_encoder_t a=lc3_setup_encoder(10000,16000,16000,&ea), b=lc3_setup_encoder(10000,16000,16000,&eb);
    lc3_decoder_t x=lc3_setup_decoder(10000,16000,16000,&da), y=lc3_setup_decoder(10000,16000,16000,&db);
    assert(a&&b&&x&&y);
    unsigned char packet[2][2][40];
    for(int f=0;f<2;f++) { encode(a,packet[f][0],f*160); encode(b,packet[f][1],f*160+7); }
    short pcm[320], expectedL[160],expectedR[160];
    int caps[2]={40,40};
    unsigned mask=9;
    uint64_t deadline=0;
    memset(pcm,0x5C,sizeof pcm);
    lc3_group *g=lc3_group_create(2,10000,16000,0,caps);
    assert(g);
    assert(!lc3_group_put(g,1,1,packet[1][1],40));
    assert(!lc3_group_put(g,0,0,packet[0][0],40));
    assert(!lc3_group_put(g,0,0,packet[0][0],40));
    assert(lc3_group_put(g,0,0,packet[0][1],40)==-1);
    assert(lc3_group_play(g,NULL,pcm,320,&mask)==0 && mask==9);
    assert(lc3_group_play(g,&deadline,pcm,319,&mask)==-1 && mask==9);
    for(int i=0;i<320;i++) assert(pcm[i]==0x5C5C);
    assert(lc3_group_play(g,&deadline,pcm,320,&mask)==1 && mask==2);
    assert(!lc3_decode(x,packet[0][0],40,LC3_PCM_FORMAT_S16,expectedL,1));
    assert(lc3_decode(y,NULL,40,LC3_PCM_FORMAT_S16,expectedR,1)==1);
    for(int i=0;i<160;i++)assert(pcm[i*2]==expectedL[i] && pcm[i*2+1]==expectedR[i]);
    assert(lc3_group_put(g,0,1,packet[0][1],40)==-1);
    assert(!lc3_group_put(g,1,0,packet[1][0],40));
    assert(lc3_group_play(g,NULL,pcm,320,&mask)==1 && !mask);
    assert(!lc3_decode(x,packet[1][0],40,LC3_PCM_FORMAT_S16,expectedL,1));
    assert(!lc3_decode(y,packet[1][1],40,LC3_PCM_FORMAT_S16,expectedR,1));
    for(int i=0;i<160;i++)assert(pcm[i*2]==expectedL[i] && pcm[i*2+1]==expectedR[i]);
    puts("LC3_GROUP_OK initial_wait=1 partial_plc=1 retained_history=1 late_rejected=1");
    lc3_group_destroy(g);
}
