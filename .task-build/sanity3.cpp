#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
  const char* path=".task-build/sanity3.mp4"; remove(path);
  MP4FileHandle f=MP4Create(path,0);
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,0,320,240,0x42,0,0x1e,1);
  unsigned durs[4]={10,20,30,40}; int offs[4]={0,5,0,15};
  uint8_t p[4]={1,2,3,4};
  MP4SetTrackDurationPerChunk(f,t,25);
  for(unsigned i=0;i<4;i++) printf("w%u=%d\n",i,(int)MP4WriteSample(f,t,p,4,durs[i],offs[i],true));
  for(unsigned i=1;i<=4;i++) printf("s%u t=%llu d=%llu o=%llu\n",i,(unsigned long long)MP4GetSampleTime(f,t,i),(unsigned long long)MP4GetSampleDuration(f,t,i),(unsigned long long)MP4GetSampleRenderingOffset(f,t,i));
  bool e=MP4RescaleTrackTimeScale(f,t,900); printf("rescale=%d\n",(int)e);
  MP4Close(f,0);
  return 0;
}
