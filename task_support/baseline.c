#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include <assert.h>
#include <stdio.h>
int main(void){
    const unsigned char image[]={
        'R','I','F','F',44,0,0,0,'W','A','V','E',
        'f','m','t',' ',16,0,0,0,1,0,2,0,0x40,0x1f,0,0,0x00,0x7d,0,0,4,0,16,0,
        'd','a','t','a',8,0,0,0,3,0,5,0,239,255,19,0};
    drwav wav;
    drwav_int16 out[2];
    assert(drwav_init_memory(&wav,image,sizeof image,NULL));
    assert(wav.totalPCMFrameCount==2 && wav.channels==2 && wav.sampleRate==8000);
    assert(drwav_seek_to_pcm_frame(&wav,1));
    assert(drwav_read_pcm_frames_s16(&wav,1,out)==1);
    assert(out[0]==-17 && out[1]==19);
    printf("WAV_BASELINE rate=%u frames=%llu tail=%d,%d\n",wav.sampleRate,(unsigned long long)wav.totalPCMFrameCount,out[0],out[1]);
    drwav_uninit(&wav);
}
