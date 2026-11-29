#ifndef TASK_FIXTURE_HPP
#define TASK_FIXTURE_HPP
#include <mp4v2/mp4v2.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
inline void need(bool ok,const char* s){if(!ok){std::fprintf(stderr,"FIXTURE_CHECK %s\n",s);std::exit(11);}}
inline void make_fixture(const char* path,unsigned count=6){
 MP4FileHandle f=MP4Create(path);need(f!=MP4_INVALID_FILE_HANDLE,"create");need(MP4SetTimeScale(f,1000),"movie scale");
 MP4TrackId v=MP4AddH264VideoTrack(f,25000,1000,16,16,66,0,10,3);MP4TrackId a=MP4AddAudioTrack(f,48000,1920,MP4_MPEG4_AUDIO_TYPE);need(v==1&&a==2,"tracks");
 uint8_t sps[]={0x67,0x42,0,0x0a,0xf8,0x41,0xa2};uint8_t pps[]={0x68,0xce,0x3c,0x80};MP4AddH264SequenceParameterSet(f,v,sps,sizeof(sps));MP4AddH264PictureParameterSet(f,v,pps,sizeof(pps));
 uint8_t asc[]={0x11,0x90};need(MP4SetTrackESConfiguration(f,a,asc,sizeof(asc)),"audio config");
 need(MP4SetTrackDurationPerChunk(f,v,3000),"video chunk");need(MP4SetTrackDurationPerChunk(f,a,5760),"audio chunk");
 for(unsigned i=0;i<count;i++){uint8_t vb[]={0,0,0,2,uint8_t(i%2==0?0x65:0x41),uint8_t(0xa0+i)};uint8_t ab[]={0x21,0x10,uint8_t(0xb0+i)};
 need(MP4WriteSample(f,v,vb,sizeof(vb),1000,0,i%2==0),"video sample");need(MP4WriteSample(f,a,ab,sizeof(ab),1920,0,true),"audio sample");}
 MP4Close(f);
}
inline void check_sample(MP4FileHandle f,MP4TrackId id,MP4SampleId sid,unsigned marker){
 uint8_t* b=NULL;uint32_t n=0;MP4Timestamp d=0;MP4Duration dur=0,off=0;bool sync=false;
 need(MP4ReadSample(f,id,sid,&b,&n,&d,&dur,&off,&sync),"read sample");need(n==(id==1?6u:3u)&&b[n-1]==marker,"payload identity");need(d==uint64_t(sid-1)*(id==1?1000:1920)&&dur==uint64_t(id==1?1000:1920)&&off==0,"sample time");MP4Free(b);
}
inline void check_movie(const char* path,unsigned count,unsigned movieDuration){MP4FileHandle f=MP4Read(path);need(f!=MP4_INVALID_FILE_HANDLE,"reopen");need(MP4GetNumberOfTracks(f)==2,"two tracks");need(MP4GetDuration(f)==movieDuration,"movie duration");for(unsigned id=1;id<=2;id++){need(MP4GetTrackNumberOfSamples(f,id)==count,"sample count");for(unsigned i=1;i<=count;i++)check_sample(f,id,i,(id==1?0xa0:0xb0)+i-1);}MP4Close(f);}
#endif
