#include "mpeg-ps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct capture { unsigned char data[16384]; size_t n; int frames; int bad; };
static void* alloc_packet(void* p,size_t n){(void)p;return malloc(n);}
static void free_packet(void* p,void* b){(void)p;free(b);}
static int write_packet(void* p,int stream,void* b,size_t n){
    struct capture* c=p;(void)stream;
    if(n>sizeof(c->data)-c->n)return -1;
    memcpy(c->data+c->n,b,n);c->n+=n;return 0;
}
static int onframe(void* p,int stream,int codec,int flags,int64_t pts,int64_t dts,const void* b,size_t n){
    struct capture* c=p;const unsigned char* s=b;(void)stream;(void)flags;
    if(codec!=PSI_STREAM_AUDIO_G711A || n!=160 || pts!=90000+c->frames*1800 || dts!=pts || s[0]!=(unsigned char)(17+c->frames))c->bad=1;
    c->frames++;return 0;
}
int main(void){
    struct capture c={0};struct ps_muxer_func_t io={alloc_packet,free_packet,write_packet};
    struct ps_muxer_t* w=ps_muxer_create(&io,&c);if(!w)return 1;
    int t=ps_muxer_add_stream(w,PSI_STREAM_AUDIO_G711A,NULL,0);if(t<=0)return 2;
    for(int i=0;i<3;i++){unsigned char b[160];memset(b,17+i,sizeof(b));if(ps_muxer_input(w,t,0,90000+i*1800,90000+i*1800,b,sizeof(b)))return 3;}
    ps_muxer_destroy(w);
    struct ps_demuxer_t* r=ps_demuxer_create(onframe,&c);if(!r)return 4;
    for(size_t off=0;off<c.n;){size_t n=c.n-off>7?7:c.n-off;int used=ps_demuxer_input(r,c.data+off,n);if(used<0 || (size_t)used!=n)return 5;off+=n;}
    ps_demuxer_destroy(r);if(c.bad || c.frames!=3)return 6;
    printf("PS_BASELINE frames=%d timestamps=90000,91800,93600 payload=verified\n",c.frames);return 0;
}
