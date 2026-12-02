/* Fixed API consumer; no DVD production implementation is supplied here. */
#include "mpeg-ps.h"
#include <stdio.h>
#include <string.h>
struct result { int count; int bad; };
static int frame(void* p,int track,int codec,int flags,int64_t pts,int64_t dts,const void* b,size_t n){
    struct result* r=p;const unsigned char* s=b;(void)flags;
    if(track!=0xbd80 || codec!=PSI_STREAM_AUDIO_AC3 || pts!=0 || dts!=0 || n!=128 || s[0]!=0x0b || s[1]!=0x77)r->bad=1;
    r->count++;return 0;
}
int main(void){
    /* MPEG-2 pack, one private_stream_1 PES, one 48kHz/32kbit AC-3 syncframe. */
    unsigned char ps[160]={0,0,1,0xba,0x44,0,4,0,4,1,1,0x89,0xc3,0xf8,
      0,0,1,0xbd,0,140,0x80,0x80,5,0x21,0,1,0,1,0x80,1,0,1,0x0b,0x77,0,0,0,0x40};
    struct result out={0};struct ps_demuxer_t* r=ps_demuxer_create(frame,&out);if(!r)return 1;
    if(ps_demuxer_enable_dvd_ac3(r)!=0)return 2;
    if(ps_demuxer_input(r,ps,sizeof(ps))!=(int)sizeof(ps))return 3;
    if(ps_demuxer_finish_dvd_ac3(r)!=0)return 4;
    ps_demuxer_destroy(r);
    if(out.count!=1 || out.bad){fprintf(stderr,"DVD_API_RESULT count=%d bad=%d\n",out.count,out.bad);return 5;}
    puts("DVD_API_NORMAL frame=128 track=bd80 pts=0");return 0;
}
