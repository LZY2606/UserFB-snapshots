#define QOA_IMPLEMENTATION
#include "qoa.h"
#include "qoa_player.h"
#include <assert.h>
#include <stdio.h>
typedef struct { unsigned char *frame; unsigned len; short pcm[6]; } sample;
static sample define(short *data,unsigned rate,unsigned ch,unsigned num){
    sample t={0};
    qoa_desc desc={.channels=ch,.samplerate=rate,.samples=num},play=desc;
    unsigned n=0,frames=0;
    t.frame=qoa_encode(data,&desc,&n);
    assert(t.frame && n>8);
    t.len=n-8;
    assert(qoa_decode_frame(t.frame+8,t.len,&play,t.pcm,&frames)==t.len && frames==num);
    return t;
}
static void checkpair(short *got,int l,int r){assert(got[0]==l&&got[1]==r);}
int main(void){
    short a[]={1000,-2000},b[]={-3300},c[]={1700,4000,2900,-1900,-4700,2500},d[]={-9900,6500};
    sample A=define(a,24000,1,2), B=define(b,24000,1,1), C=define(c,32000,2,3), D=define(d,48000,2,1);
    qoa_player *p=qoa_player_create();
    short out[32]={0};
    assert(p && !qoa_player_feed(p,A.frame+8,A.len));
    assert(qoa_player_read(p,out,16)==3);
    checkpair(out,A.pcm[0],A.pcm[0]);
    checkpair(out+2,(A.pcm[0]+A.pcm[1])/2,(A.pcm[0]+A.pcm[1])/2);
    checkpair(out+4,A.pcm[1],A.pcm[1]);
    assert(!qoa_player_read(p,out,16));
    assert(qoa_player_feed(p,B.frame+8,B.len-1)==-1);
    assert(!qoa_player_feed(p,B.frame+8,B.len));
    assert(qoa_player_feed(p,C.frame+8,C.len)==1);
    assert(qoa_player_read(p,out,1)==1);
    checkpair(out,(A.pcm[1]+B.pcm[0])/2,(A.pcm[1]+B.pcm[0])/2);
    assert(!qoa_player_feed(p,C.frame+8,C.len));
    assert(qoa_player_read(p,out,16)==6);
    checkpair(out,B.pcm[0],B.pcm[0]);
    checkpair(out+2,B.pcm[0],B.pcm[0]);
    checkpair(out+4,C.pcm[0],C.pcm[1]);
    checkpair(out+6,(C.pcm[0]+2*C.pcm[2])/3,(C.pcm[1]+2*C.pcm[3])/3);
    checkpair(out+8,(2*C.pcm[2]+C.pcm[4])/3,(2*C.pcm[3]+C.pcm[5])/3);
    checkpair(out+10,C.pcm[4],C.pcm[5]);
    assert(!qoa_player_feed(p,D.frame+8,D.len));
    qoa_player_finish(p);
    assert(qoa_player_read(p,out,16)==2);
    checkpair(out,C.pcm[4],C.pcm[5]);
    checkpair(out+2,D.pcm[0],D.pcm[1]);
    assert(!qoa_player_read(p,out,16) && qoa_player_feed(p,A.frame+8,A.len)==-1);
    puts("QOA_GRID_OK waiting=1 backpressure=1 formats=3 continuous_phase=1");
    qoa_player_destroy(p);free(A.frame);free(B.frame);free(C.frame);free(D.frame);
}
