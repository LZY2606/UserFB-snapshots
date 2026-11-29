#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
  const char*p=".task-build/dbgchunk.mp4"; remove(p);
  MP4FileHandle f=MP4CreateEx(p,0);
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,MP4_INVALID_DURATION,16,16,0x42,0,0x1e,1);
  printf("set=%d\n",(int)MP4SetTrackDurationPerChunk(f,t,50));
  MP4Duration got=0; printf("get=%d got=%llu\n",(int)MP4GetTrackDurationPerChunk(f,t,&got),(unsigned long long)got);
  for(int i=0;i<3;i++){uint8_t b[6]={1,2,3,4,5,6}; MP4WriteSample(f,t,b,6,10,0,true);}
  printf("after writes get=%d got=%llu\n",(int)MP4GetTrackDurationPerChunk(f,t,&got),(unsigned long long)got);
  MP4Close(f,0); return 0;
}
