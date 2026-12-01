/* Fixed consumer: public interface and normal output only, no decoder implementation. */
#include "dec/push_decoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned frames;
static int drain(thor_decoder *d,FILE *ref) {
    thor_frame f;int s;
    while((s=thor_decoder_next(d,&f))==1) {
        if(f.width!=64||f.height!=64||f.display_number!=frames)return -1;
        for(unsigned p=0;p<3;p++) {
            unsigned side=p?32:64;unsigned char row[64];
            if(!f.planes[p]||f.strides[p]<side)return -2;
            for(unsigned y=0;y<side;y++)if(fread(row,1,side,ref)!=side||memcmp(row,f.planes[p]+y*f.strides[p],side))return -3;
        }
        frames++;
    }
    return s==0?0:-4;
}
int main(void) {
    FILE *in=fopen(".task-build/fixed.bit","rb"),*ref=fopen(".task-build/fixed.dec.yuv","rb");
    thor_decoder *d=thor_decoder_create();if(!in||!ref||!d)return 10;
    int c;size_t used;unsigned steps=0;
    while((c=fgetc(in))!=EOF) {
        unsigned char b=(unsigned char)c;size_t pos=0;
        do {
            used=99;int s=thor_decoder_feed(d,&b+pos,1-pos,&used);
            if(s<0||used>1-pos||++steps>1000000)return 11;
            pos+=used;if(drain(d,ref))return 12;
            if(!used&&s==0&&pos<1)return 13;
        }while(pos<1);
    }
    int end;
    do {
        end=thor_decoder_finish(d);if(end<0||++steps>1000000)return 14;
        if(drain(d,ref))return 15;
        if(end==1&&thor_decoder_feed(d,NULL,0,&used)<0)return 16;
    }while(end==1);
    if(frames!=41||fgetc(ref)!=EOF||thor_decoder_finish(d)!=0)return 17;
    thor_frame f;if(thor_decoder_next(d,&f)!=0)return 18;
    thor_decoder_destroy(d);fclose(in);fclose(ref);
    puts("API_CONSUMER frames=41 pixels_equal");return 0;
}
