#include <ogg/ogg.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void){
    ogg_stream_state writer, reader;
    ogg_sync_state sync;
    ogg_page page;
    unsigned char body[768], first=51;
    int pages=0, packets=0, bytes=0;
    memset(body, 73, sizeof body);
    assert(ogg_stream_init(&writer, 7)==0);
    assert(ogg_stream_init(&reader, 7)==0);
    assert(ogg_sync_init(&sync)==0);
    ogg_packet packet={&first,1,1,0,0,0};
    assert(ogg_stream_packetin(&writer,&packet)==0);
    packet=(ogg_packet){body,sizeof body,0,1,768,1};
    assert(ogg_stream_packetin(&writer,&packet)==0);
    while(ogg_stream_flush(&writer,&page)){
        const long count=page.header_len+page.body_len;
        char *dst=ogg_sync_buffer(&sync,count);
        memcpy(dst,page.header,page.header_len);
        memcpy(dst+page.header_len,page.body,page.body_len);
        bytes+=count;
        pages++;
        assert(ogg_sync_wrote(&sync,count)==0);
        assert(ogg_sync_pageout(&sync,&page)==1);
        assert(ogg_stream_pagein(&reader,&page)==0);
        while(ogg_stream_packetout(&reader,&packet)==1){
            assert(packet.bytes==(packets ? (long)sizeof body : 1));
            assert(!memcmp(packet.packet,packets ? body : &first,packet.bytes));
            packets++;
        }
    }
    assert(packets==2 && pages==2);
    printf("OGG_BASELINE bytes=%d packets=%d\n",bytes,packets);
    ogg_stream_clear(&writer);
    ogg_stream_clear(&reader);
    ogg_sync_clear(&sync);
}
