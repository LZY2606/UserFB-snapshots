#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
  const char* path=".task-build/sanity2.mp4"; remove(path);
  MP4FileHandle f=MP4Create(path,0); if(!f){puts("create fail");return 1;}
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,0,320,240,0x42,0,0x1e,1);
  printf("track=%u samples=%u\n", (unsigned)t, (unsigned)MP4GetTrackNumberOfSamples(f,t));
  bool e = MP4RescaleTrackTimeScale(f,t,900);
  printf("empty rescale=%d samples=%u\n", (int)e, (unsigned)MP4GetTrackNumberOfSamples(f,t));
  uint8_t p[4]={1,2,3,4};
  printf("write=%d\n", (int)MP4WriteSample(f,t,p,4,10,0,true));
  printf("samples=%u dur=%llu\n", (unsigned)MP4GetTrackNumberOfSamples(f,t),(unsigned long long)MP4GetTrackDuration(f,t));
  bool e2=MP4RescaleTrackTimeScale(f,t,900);
  printf("one-sample rescale=%d scale=%u dur=%llu\n",(int)e2,MP4GetTrackTimeScale(f,t),(unsigned long long)MP4GetTrackDuration(f,t));
  MP4Close(f,0);
  return 0;
}
