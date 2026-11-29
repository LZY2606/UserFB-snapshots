#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
  const char*p=".task-build/dbgchunk2.mp4"; remove(p);
  MP4FileHandle f=MP4CreateEx(p,0);
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,MP4_INVALID_DURATION,16,16,0x42,0,0x1e,1);
  MP4SetTrackDurationPerChunk(f,t,50);
  uint8_t b[6]={1,2,3,4,5,6};
  for(int i=0;i<3;i++) MP4WriteSample(f,t,b,6,10,0,true);
  MP4Duration got=0; MP4GetTrackDurationPerChunk(f,t,&got);
  printf("pre scale=%u dur=%llu chunkthr=%llu\n",MP4GetTrackTimeScale(f,t),(unsigned long long)MP4GetTrackDuration(f,t),(unsigned long long)got);
  printf("rescale=%d\n",(int)MP4RescaleTrackTimeScale(f,t,900));
  MP4GetTrackDurationPerChunk(f,t,&got);
  printf("post scale=%u chunkthr=%llu\n",MP4GetTrackTimeScale(f,t),(unsigned long long)got);
  printf("w4=%d\n",(int)MP4WriteSample(f,t,b,6,999,0,true));
  printf("samples=%u\n",(unsigned)MP4GetTrackNumberOfSamples(f,t));
  MP4Close(f,0); return 0;
}
