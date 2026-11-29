#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
  const char* p=".task-build/dbg64.mp4"; remove(p);
  MP4FileHandle f=MP4CreateEx(p, MP4_CREATE_64BIT_TIME); printf("create=%p\n",(void*)f);
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,MP4_INVALID_DURATION,16,16,0x42,0,0x1e,1);
  printf("track=%u\n",(unsigned)t);
  uint8_t b[8]={1,2,3,4,5,6,7,8};
  printf("w1=%d\n",(int)MP4WriteSample(f,t,b,8,4000000000u,0,true));
  printf("w2=%d\n",(int)MP4WriteSample(f,t,b,8,4000000000u,123456789u,false));
  printf("dur=%llu\n",(unsigned long long)MP4GetTrackDuration(f,t));
  printf("rescale=%d\n",(int)MP4RescaleTrackTimeScale(f,t,44100));
  printf("scale=%u dur=%llu\n",MP4GetTrackTimeScale(f,t),(unsigned long long)MP4GetTrackDuration(f,t));
  MP4Close(f,0);
  return 0;
}
