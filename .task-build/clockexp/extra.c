/* Extra external-style API probe: all four standards, small-swing levels,
 * queue_size=1 interleaving, null/empty contract. Standalone main. */
#include "ltc.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define N 8
static unsigned char audio[96000];
static ltc_off_t edge[N][81];
static int widths[80];
static unsigned char raw[N][10];

static void widths_make(void){ int w=24; for(int b=0;b<80;b++){ widths[b]=w; int s=(b*5+1)%5-2; w+=s; if(w<16)w=16; if(w>32)w=32; } }

static void raw_make(int t, enum LTC_TV_STANDARD std){
    int p=(std==LTC_TV_625_50)?59:27, ones=0, b;
    memset(raw[t],0,10);
    unsigned u=0x2468ACE0u + (unsigned)t*0x01010101u;
    raw[t][0]=(t&15)|((u&15)<<4);
    raw[t][1]=((t/10)&3)|(((u>>4)&15)<<4);
    raw[t][2]=(t%10)|(((u>>8)&15)<<4);
    raw[t][3]=((t+1)%10)|(((u>>12)&15)<<4);
    raw[t][4]=((t+2)%10)|(((u>>16)&15)<<4);
    raw[t][5]=((t/10)&7)|(((u>>20)&15)<<4);
    raw[t][6]=(t%10)|(((u>>24)&15)<<4);
    raw[t][7]=((t+1)/10&3)|(((u>>28)&15)<<4);
    raw[t][8]=0xfc; raw[t][9]=0xbf;
    raw[t][p/8]&=~(1<<(p%8));
    for(b=0;b<80;b++) ones+=(raw[t][b/8]>>(b%8))&1;
    if(ones&1) raw[t][p/8]|=1<<(p%8);
}

static size_t build(enum LTC_TV_STANDARD std){
    size_t total=0; int level=0;
    widths_make();
    for(int t=0;t<N;t++){
        raw_make(t,std);
        for(int b=0;b<80;b++){
            int w=widths[b], one=(raw[t][b/8]>>(b%8))&1;
            edge[t][b]=(ltc_off_t)total;
            level=!level;
            for(int j=0;j<w;j++){ if(one&&j==w/2) level=!level; audio[total++]=(unsigned char)(level?218:38); }
        }
        edge[t][80]=(ltc_off_t)total;
    }
    level=!level; for(int i=0;i<24;i++) audio[total++]=(unsigned char)(level?218:38);
    return total;
}

static int probe_standard(enum LTC_TV_STANDARD std, const char *name){
    size_t total=build(std);
    const ltc_off_t origin=((ltc_off_t)1<<34)+7;
    LTCDecoder *d=ltc_decoder_create(1920,16);
    if(!d){printf("FAIL %s no decoder\n",name);return 1;}
    for(size_t at=0;at<total;){ size_t cn=317; if(cn>total-at)cn=total-at; ltc_decoder_write(d,audio+at,cn,origin+(ltc_off_t)at); at+=cn; }
    LTCFrameExt f; LTCFrameClock c; int got_tag=-1;
    while(ltc_decoder_read_clocked(d,&f,&c)==1){
        if(f.ltc.frame_units==4 && c.valid){ got_tag=4; break; }
    }
    if(got_tag!=4){printf("FAIL %s no clock tag4\n",name);return 1;}
    size_t span=(size_t)(c.edge[80]-c.edge[0]);
    static unsigned char out[4096], patched[96000];
    LTCFrame nf; memset(&nf,0,sizeof nf);
    nf.frame_units=9; nf.secs_units=1; nf.secs_tens=2; nf.mins_units=3; nf.mins_tens=4; nf.hours_units=5; nf.hours_tens=1;
    for(int k=0;k<8;k++){ unsigned nib=(0xFEDCBA98u>>(4*k))&15; switch(k){
        case 0: nf.user1=nib;break; case 1:nf.user2=nib;break; case 2:nf.user3=nib;break; case 3:nf.user4=nib;
        case 4:nf.user5=nib;break; case 5:nf.user6=nib;break; case 6:nf.user7=nib;break; case 7:nf.user8=nib; } }
    nf.sync_word=0xBFFC;
    /* small swing levels that still straddle 128 */
    int rc=ltc_encoder_render_clocked(&nf,&c,std,0,100,156,out,span);
    if(rc!=0){printf("FAIL %s render rc=%d\n",name,rc);return 1;}
    for(size_t i=0;i<span;i++) if(out[i]!=100&&out[i]!=156){printf("FAIL %s bad level %u\n",name,out[i]);return 1;}
    memcpy(patched,audio,total);
    size_t soff=(size_t)(c.edge[0]-origin);
    memcpy(patched+soff,out,span);
    ltc_decoder_free(d);
    LTCDecoder *d2=ltc_decoder_create(1920,16);
    for(size_t at=0;at<total;){ size_t cn=509; if(cn>total-at)cn=total-at; ltc_decoder_write(d2,patched+at,cn,origin+(ltc_off_t)at); at+=cn; }
    int found=0;
    while(ltc_decoder_read(d2,&f)){
        if(ltc_frame_get_user_bits(&f.ltc)==0xFEDCBA98ul && f.ltc.frame_units==9
           && f.ltc.secs_units==1 && f.ltc.secs_tens==2 && f.ltc.mins_units==3 && f.ltc.mins_tens==4
           && f.ltc.hours_units==5 && f.ltc.hours_tens==1){ found=1; }
    }
    ltc_decoder_free(d2);
    if(!found){printf("FAIL %s readback new label\n",name);return 1;}
    printf("OK standard %s span=%zu small-swing roundtrip\n",name,span);
    return 0;
}

static int probe_queue1(void){
    size_t total=build(LTC_TV_525_60);
    const ltc_off_t origin=123456;
    LTCDecoder *d=ltc_decoder_create(1920,2);
    LTCFrameExt f; LTCFrameClock c; int seen[N]={0}, cons=0, alt=0;
    for(size_t at=0;at<total;){
        size_t cn=100; if(cn>total-at)cn=total-at;
        ltc_decoder_write(d,audio+at,cn,origin+(ltc_off_t)at); at+=cn;
        for(;;){ int g;
            if((alt++&1)==0) g=ltc_decoder_read(d,&f);
            else g=ltc_decoder_read_clocked(d,&f,&c);
            if(g==0) break;
            int t=f.ltc.frame_units;
            if(t<0||t>=N||seen[t]){printf("FAIL queue1 dup/order t=%d\n",t);return 1;}
            seen[t]=1; cons++;
        }
    }
    ltc_decoder_free(d);
    if(cons!=N){printf("FAIL queue1 consumed %d/%d\n",cons,N);return 1;}
    /* null/empty contract on a fresh decoder */
    LTCDecoder *d3=ltc_decoder_create(1920,4);
    if(ltc_decoder_read_clocked(NULL,&f,&c)!=-1) {printf("FAIL null d\n");return 1;}
    if(ltc_decoder_read_clocked(d3,NULL,&c)!=-1){printf("FAIL null frame\n");return 1;}
    if(ltc_decoder_read_clocked(d3,&f,NULL)!=-1){printf("FAIL null clock\n");return 1;}
    if(ltc_decoder_read_clocked(d3,&f,&c)!=0){printf("FAIL empty read\n");return 1;}
    ltc_decoder_free(d3);
    printf("OK queue_size=1 interleaving consumed=%d; null/empty contract\n",cons);
    return 0;
}

int main(void){
    int rc=0;
    rc|=probe_standard(LTC_TV_525_60,"525_60");
    rc|=probe_standard(LTC_TV_625_50,"625_50");
    rc|=probe_standard(LTC_TV_1125_60,"1125_60");
    rc|=probe_standard(LTC_TV_FILM_24,"FILM_24");
    rc|=probe_queue1();
    printf("EXTRA_%s\n",rc?"FAIL":"OK");
    return rc;
}
