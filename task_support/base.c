#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#include <stdio.h>
int main(void) {
  static const unsigned char wav[]={
    'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
    0x40,0x1f,0,0,0x80,0x3e,0,0,2,0,16,0,'d','a','t','a',4,0,0,0,0x34,0x12,0x78,0x56
  };
  drwav reader; drwav_int16 sample;
  if (!drwav_init_memory(&reader,wav,sizeof(wav),0)) return 1;
  if (reader.totalPCMFrameCount!=2 || !drwav_seek_to_pcm_frame(&reader,1) ||
      drwav_read_pcm_frames_s16(&reader,1,&sample)!=1 || sample!=0x5678) return 2;
  drwav_uninit(&reader); puts("WAV_DATA_SEEK_OK"); return 0;
}
