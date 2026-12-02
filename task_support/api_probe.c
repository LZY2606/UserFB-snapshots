#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include "wavl_read.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void){
    const unsigned char image[]={
      'R','I','F','F',104,0,0,0,'W','A','V','E',
      'f','m','t',' ',16,0,0,0,1,0,2,0,0x40,0x1f,0,0,0x00,0x7d,0,0,4,0,16,0,
      'L','I','S','T',68,0,0,0,'w','a','v','l',
      's','l','n','t',4,0,0,0,1,0,0,0,
      'd','a','t','a',8,0,0,0,8,0,0xf7,0xff,0xf0,0,0x88,0xff,
      's','l','n','t',4,0,0,0,2,0,0,0,
      's','l','n','t',4,0,0,0,1,0,0,0,
      'd','a','t','a',4,0,0,0,15,0,0xf1,0xff};
    drwav w;
    drwav_int16 out[14];
    const drwav_int16 want[]={0,0,8,-9,240,-120,240,-120,240,-120,240,-120,15,-15};
    assert(drwav_init_wavl_memory(&w,image,sizeof image));
    assert(w.totalPCMFrameCount==7 && w.channels==2);
    assert(drwav_read_pcm_frames_s16(&w,7,out)==7);
    assert(!memcmp(out,want,sizeof out));
    assert(drwav_seek_to_pcm_frame(&w,4));
    float f[4]={0};
    assert(drwav_read_pcm_frames_f32(&w,2,f)==2);
    for(size_t i=0;i<4;i++) assert(fabsf(f[i]-want[8+i]/32768.f)<1e-7f);
    assert(drwav_seek_to_pcm_frame(&w,0));
    assert(drwav_read_pcm_frames(&w,6,NULL)==6);
    drwav_uint64 pos=0;
    assert(drwav_get_cursor_in_pcm_frames(&w,&pos)==DRWAV_SUCCESS && pos==6);
    assert(drwav_read_pcm_frames_s16(&w,1,out)==1 && out[0]==15 && out[1]==-15);
    assert(drwav_seek_to_pcm_frame(&w,7));
    assert(drwav_read_pcm_frames_s16(&w,1,out)==0);
    drwav_uninit(&w);
    assert(!drwav_init_wavl_memory(&w,image,sizeof image-1));
    puts("WAVL_TIMELINE_OK stereo=1 slnt_holds=1 seek=1 truncated_rejected=1");
}
