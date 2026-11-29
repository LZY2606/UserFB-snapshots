#include <mp4v2/mp4v2.h>
#include <cstdio>
int main(){
 const char*p=".task-build/dbgedit.mp4"; remove(p);
 MP4FileHandle f=MP4CreateEx(p,0);
 MP4TrackId t=MP4AddH264VideoTrack(f,1000,MP4_INVALID_DURATION,16,16,0x42,0,0x1e,1);
 uint8_t b[4]={1,2,3,4}; MP4WriteSample(f,t,b,4,10,0,true);
 MP4EditId e1=MP4AddTrackEdit(f,t,MP4_INVALID_EDIT_ID,(MP4Timestamp)-1,7,false);
 MP4EditId e2=MP4AddTrackEdit(f,t,MP4_INVALID_EDIT_ID,10,30,false);
 printf("e1=%u media=%llu e2=%u media=%llu\n",(unsigned)e1,(unsigned long long)MP4GetTrackEditMediaStart(f,t,e1),(unsigned)e2,(unsigned long long)MP4GetTrackEditMediaStart(f,t,e2));
 MP4Close(f,0);
 return 0;
}
