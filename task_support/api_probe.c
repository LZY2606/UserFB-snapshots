#include <ogg/ogg.h>
#include <ogg/page_edit.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
enum { LIMIT=80000, COMMENT=255*260 };
static void push(ogg_stream_state *s,unsigned char *bytes,long length,long number,int end){
    ogg_packet p={bytes,length,number==0,end,number,number};
    assert(ogg_stream_packetin(s,&p)==0);
}
static int append(ogg_stream_state *w,unsigned char *image,size_t *n){
    ogg_page p;
    if(!ogg_stream_flush(w,&p))return 0;
    assert(*n+p.header_len+p.body_len<LIMIT);
    memcpy(image+*n,p.header,p.header_len);
    memcpy(image+*n+p.header_len,p.body,p.body_len);
    *n+=(size_t)(p.header_len+p.body_len);
    return 1;
}
int main(void){
    unsigned char *image=malloc(LIMIT),*original=malloc(LIMIT),*a=malloc(COMMENT),*b=malloc(COMMENT);
    assert(image&&original&&a&&b);
    for(size_t i=0;i<COMMENT;i++) { a[i]=(unsigned char)(i%173); b[i]=(unsigned char)(233-i%131); }
    unsigned char h=13,t=46, u=29,v=70, wrong=82;
    ogg_stream_state x,y;
    assert(!ogg_stream_init(&x,19)&&!ogg_stream_init(&y,31));
    push(&x,&h,1,0,0);
    push(&x,a,COMMENT,1,0);
    push(&x,&t,1,2,1);
    push(&y,&u,1,0,0);
    push(&y,&u,1,1,1);
    size_t count=0;
    int some;
    do { some=append(&x,image,&count); some|=append(&y,image,&count); } while(some);
    memcpy(original,image,count);
    ogg_packet_edit edits[]={{19,1,a,b,COMMENT},{19,2,&wrong,&v,1}};
    assert(ogg_rewrite_packets(image,count,edits,2)==-1);
    assert(!memcmp(image,original,count));
    edits[1].before=&t;
    assert(!ogg_rewrite_packets(image,count,edits,2));
    ogg_sync_state sync;
    ogg_stream_state decoder;
    assert(!ogg_sync_init(&sync)&&!ogg_stream_init(&decoder,19));
    memcpy(ogg_sync_buffer(&sync,(long)count),image,count);
    assert(!ogg_sync_wrote(&sync,(long)count));
    int received=0,continued=0;
    size_t pos=0;
    ogg_page pg;
    int result;
    while((result=ogg_sync_pageout(&sync,&pg))==1){
        assert(!memcmp(image+pos,original+pos,22));
        assert(!memcmp(image+pos+26,original+pos+26,(size_t)pg.header_len-26));
        if(ogg_page_serialno(&pg)==31) {
            assert(!memcmp(image+pos,original+pos,(size_t)(pg.header_len+pg.body_len)));
        } else {
            continued+=ogg_page_continued(&pg)!=0;
            assert(!ogg_stream_pagein(&decoder,&pg));
            ogg_packet p;
            int got;
            while((got=ogg_stream_packetout(&decoder,&p))==1){
                assert(received<3);
                assert(p.bytes==(received==1 ? COMMENT : 1));
                assert(!memcmp(p.packet,received==0 ? &h : received==1 ? b : &v,(size_t)p.bytes));
                received++;
            }
            assert(got==0);
        }
        pos+=(size_t)(pg.header_len+pg.body_len);
    }
    assert(result==0 && received==3 && continued>0 && count==pos);
    puts("OGG_EDIT_OK packet_spans=1 crc_readback=1 rollback=1 unrelated_stream_unchanged=1");
    ogg_sync_clear(&sync);ogg_stream_clear(&decoder);ogg_stream_clear(&x);ogg_stream_clear(&y);
    free(b);free(a);free(original);free(image);
}
