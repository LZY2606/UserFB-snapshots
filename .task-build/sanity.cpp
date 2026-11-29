#include <mp4v2/mp4v2.h>
#include <cstdio>
#include <cstring>
#include <vector>
using namespace std;
int main(){
  const char* path=".task-build/sanity.mp4";
  remove(path);
  MP4FileHandle f=MP4Create(path,0);
  if(!f){printf("create fail\n");return 1;}
  MP4TrackId t=MP4AddH264VideoTrack(f,1000,0,320,240,0x42,0,0x1e,1);
  if(!t){printf("track fail\n");return 1;}
  // variable durations with ctts offsets: dts 0,10,30,60 durations 10,20,30,40; offsets 0,5,0,15
  unsigned durs[4]={10,20,30,40}; int offs[4]={0,5,0,15};
  uint8_t payloads[4][4]={{1,2,3,4},{5,6,7,8},{9,10,11,12},{13,14,15,16}};
  MP4SetTrackDurationPerChunk(f,t,25);
  for(unsigned i=0;i<4;i++){
    if(!MP4WriteSample(f,t,payloads[i],4,durs[i],offs[i],true)){printf("write fail %u\n",i);return 1;}
  }
  // query before rescale
  printf("old scale=%u dur=%llu\n", MP4GetTrackTimeScale(f,t), (unsigned long long)MP4GetTrackDuration(f,t));
  for(unsigned i=1;i<=4;i++) printf(" old s%u t=%llu d=%llu o=%llu\n",i,(unsigned long long)MP4GetSampleTime(f,t,i),(unsigned long long)MP4GetSampleDuration(f,t,i),(unsigned long long)MP4GetSampleRenderingOffset(f,t,i));
  if(!MP4RescaleTrackTimeScale(f,t,900)){printf("rescale fail\n");return 1;}
  printf("new scale=%u dur=%llu\n", MP4GetTrackTimeScale(f,t), (unsigned long long)MP4GetTrackDuration(f,t));
  // expected endpoints Q at 900/1000
  for(unsigned i=1;i<=4;i++) printf(" new s%u t=%llu d=%llu o=%llu\n",i,(unsigned long long)MP4GetSampleTime(f,t,i),(unsigned long long)MP4GetSampleDuration(f,t,i),(unsigned long long)MP4GetSampleRenderingOffset(f,t,i));
  // sample id from time
  printf("sample@t=9 -> %u ; @t=27 -> %u\n", MP4GetSampleIdFromTime(f,t,9,false), MP4GetSampleIdFromTime(f,t,27,false));
  MP4Close(f,0);
  f=MP4Read(path);
  if(!f){printf("reopen fail\n");return 1;}
  printf("reopen scale=%u dur=%llu\n", MP4GetTrackTimeScale(f,t), (unsigned long long)MP4GetTrackDuration(f,t));
  for(unsigned i=1;i<=4;i++){
    uint8_t* p=NULL;uint32_t n=0;MP4Timestamp d=0;MP4Duration u=0,c=0;
    if(!MP4ReadSample(f,t,i,&p,&n,&d,&u,&c)){printf("read fail\n");return 1;}
    printf(" re s%u bytes=%s t=%llu d=%llu o=%llu\n",i, (n==4&&!memcmp(p,payloads[i-1],4))?"ok":"BAD",(unsigned long long)d,(unsigned long long)u,(unsigned long long)c);
    MP4Free(p);
  }
  MP4Close(f,0);
  return 0;
}
