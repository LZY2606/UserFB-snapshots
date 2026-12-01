#include "src/h264bsd_decoder.h"
#include "fixture.h"
#include <stdio.h>
#include <string.h>
static unsigned frames;
static int collect(storage_t *d,int damaged){
    u32 id,idr,err;u8 *pic;
    while((pic=h264bsdNextOutputPicture(d,&id,&idr,&err))!=NULL){
        if(frames>=3||h264bsdPicWidth(d)!=2||h264bsdPicHeight(d)!=2)return 20;
        unsigned want_err=damaged&&frames==1?2:0;
        if(err!=want_err){fprintf(stderr,"ERROR_COUNT frame=%u got=%u expected=%u\n",frames,err,want_err);return 21;}
        size_t off=0;
        for(unsigned p=0;p<3;p++){
            unsigned side=p?16:32;
            for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++){
                unsigned want=frames==0?128:((damaged&&y>=side/2)?128:192);
                if(pic[off++]!=want){fprintf(stderr,"PIXEL frame=%u plane=%u x=%u y=%u\n",frames,p,x,y);return 22;}
            }
        }
        printf("AVC_PICTURE damaged=%d frame=%u concealed_mbs=%u\n",damaged,frames,err);frames++;
    }
    return 0;
}
static int write_inputs(void){
    for(int damaged=0;damaged<=1;damaged++){
        FILE *f=fopen(damaged?".task-build/damaged.264":".task-build/plain.264","wb");if(!f)return 40;
        for(unsigned i=0;i<6;i++){
            if(damaged&&i==4)continue;
            unsigned char b[8192],prefix[]={0,0,0,1};size_t n=ts_unit(b,i);
            if(fwrite(prefix,1,4,f)!=4||fwrite(b,1,n,f)!=n)return 41;
        }
        if(fclose(f))return 42;
    }
    FILE *f=fopen(".task-build/damaged.expected.yuv","wb");if(!f)return 43;
    for(unsigned frame=0;frame<3;frame++)for(unsigned p=0;p<3;p++){
        unsigned side=p?16:32;
        for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++)
            if(fputc(frame==0?128:(y>=side/2?128:192),f)==EOF)return 44;
    }
    return fclose(f)?45:0;
}
static int decode(int damaged){
    storage_t *d=h264bsdAlloc();if(!d||h264bsdInit(d,1))return 10;frames=0;int result=0;
    for(unsigned i=0;i<6;i++){
        if(damaged&&i==4)continue;
        unsigned char b[8192];size_t len=ts_unit(b,i),off=0;unsigned loops=0;u32 used;
        do {
            u32 s=h264bsdDecode(d,b+off,(u32)(len-off),i>=3?i-2:0,&used);
            if(s>=H264BSD_ERROR){fprintf(stderr,"DECODE_ERROR unit=%u status=%u\n",i,s);result=30;goto done;}
            if(used>len-off||++loops>8){result=31;goto done;}
            off+=used;if((result=collect(d,damaged)))goto done;
        }while(off<len);
    }
    h264bsdFlushBuffer(d);result=collect(d,damaged);if(!result&&frames!=3)result=32;
done:
    h264bsdShutdown(d);h264bsdFree(d);
    if(!result)printf("AVC_BASELINE damaged=%d frames=3 pixels_equal\n",damaged);
    return result;
}
int main(int argc,char **argv){
    if(argc!=2)return 2;int r=write_inputs();if(r)return r;
    if(!strcmp(argv[1],"prepare"))return 0;
    if(strcmp(argv[1],"baseline")&&strcmp(argv[1],"normal"))return 3;
    r=decode(0);return r?r:decode(1);
}
