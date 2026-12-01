/* Fixed public API consumer: a three-picture normal result and a known loss
 * region propagated into a later P picture. This does not implement tracking. */
#include "src/h264bsd_reliability.h"
#include "fixture.h"
#include <stdio.h>
#include <string.h>
static unsigned frames;
static int collect(storage_t *d){
    u32 id,idr,err;u8 *pic;
    while((pic=h264bsdNextOutputPicture(d,&id,&idr,&err))!=NULL){
        h264bsdReliability info;
        if(frames>=3||h264bsdGetOutputReliability(d,&info)!=0)return 50;
        if(info.width!=32||info.height!=32)return 51;
        h264bsdReliability again;
        if(h264bsdGetOutputReliability(d,&again)||again.planes[0]!=info.planes[0])return 52;
        size_t pos=0;
        for(unsigned p=0;p<3;p++){
            unsigned side=p?16:32,threshold=p?7:13,count=0;
            if(!info.planes[p]||info.stride[p]<side)return 53;
            for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++){
                unsigned got=info.planes[p][y*info.stride[p]+x];
                unsigned want=frames>0&&y>=threshold;
                if(got!=want){fprintf(stderr,"MASK frame=%u plane=%u x=%u y=%u got=%u expected=%u\n",frames,p,x,y,got,want);return 54;}
                count+=got;
                unsigned pixel=frames==0?128:(y>=side/2?128:192);
                if(pic[pos++]!=pixel)return 55;
            }
            if(count!=info.untrusted[p])return 56;
        }
        if(err!=(frames==1?2u:0u))return 57;
        frames++;
    }
    h264bsdReliability none;memset(&none,0xff,sizeof(none));
    if(h264bsdGetOutputReliability(d,&none)!=1||none.width||none.planes[0]||none.untrusted[0])return 58;
    return 0;
}
int main(void){
    storage_t *d=h264bsdAlloc();if(!d||h264bsdInit(d,1))return 10;
    if(h264bsdEnableReliability(d,1))return 11;
    for(unsigned i=0;i<6;i++){
        if(i==4)continue;
        unsigned char b[8192];size_t len=ts_unit(b,i),off=0;unsigned loops=0;u32 used;
        do {
            u32 s=h264bsdDecode(d,b+off,(u32)(len-off),i>=3?i-2:0,&used);
            if(s>=H264BSD_ERROR||used>len-off||++loops>8)return 12;
            off+=used;int r=collect(d);if(r)return r;
        }while(off<len);
    }
    h264bsdFlushBuffer(d);int r=collect(d);if(r)return r;
    if(frames!=3)return 59;
    h264bsdShutdown(d);h264bsdFree(d);
    puts("RELIABILITY_CONSUMER frames=3 luma=0,608,608 chroma=0,144,144 pixels_equal");return 0;
}
