#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xmp.h"
#include "../src/common.h"
#include "../src/player.h"
#include "../src/mixer.h"
#include "../src/virtual.h"
void create_simple_module(struct context_data *, int, int);
void set_quirk(struct context_data *, int, int);
static struct context_data *mk(void){
    xmp_context ox=xmp_create_context(); struct context_data *ctx=(void*)ox;
    struct xmp_module *mod=&ctx->m.mod;
    create_simple_module(ctx,2,2); set_quirk(ctx,QUIRKS_IT,READ_EVENT_IT);
    for(int c=0;c<mod->chn;c++) mod->xxc[c].pan=0x80;
    struct xmp_sample *s0=&mod->xxs[0]; s0->len=64;s0->lps=0;s0->lpe=64;s0->flg=XMP_SAMPLE_LOOP;
    for(int i=0;i<64;i++) s0->data[i]=(unsigned char)(i&0x7f);
    struct xmp_sample *s1=&mod->xxs[1]; s1->len=32;s1->lps=0;s1->lpe=32;s1->flg=XMP_SAMPLE_LOOP;
    for(int i=0;i<32;i++) s1->data[i]=(unsigned char)((i&1)?200:40);
    return ctx;
}
static struct xmp_event N(int n,int i,int v){struct xmp_event e;memset(&e,0,sizeof e);e.note=n;e.ins=i;e.vol=v;return e;}
static struct xmp_event O(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_OFF;return e;}
static struct xmp_event C(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_CUT;return e;}
struct ev { unsigned long long at; int ch; struct xmp_event e; };
enum { NFR=8000 };
static int run(int chanmask, int mode, short *out, struct ev *all){
    struct context_data *ctx=mk();
    xmp_start_timed_player((void*)ctx,44100,0); xmp_set_player((void*)ctx,XMP_PLAYER_INTERP,1);
    for(unsigned i=0;i<12;i++) if(chanmask & (1<<all[i].ch))
        xmp_schedule_event((void*)ctx,all[i].at,all[i].ch,&all[i].e);
    int got=0,ci=0; int cyc[]={1,17,257};
    while(got<NFR){ int w;
        if(mode==0) w=NFR-got; else { w=cyc[ci++%3]; }
        if(w>NFR-got) w=NFR-got;
        int r=xmp_play_timed_buffer((void*)ctx,out+got*2,w); if(r<0)return 1; got+=r; }
    xmp_end_player((void*)ctx);xmp_release_module((void*)ctx);xmp_free_context((void*)ctx);
    return 0;
}
int main(int argc,char**argv){
    int mask = argc>1?atoi(argv[1]):15;
    static short bb[NFR*2], ff[NFR*2];
    struct ev all[12] = {
        {17,0,N(60,1,64)},{257,1,N(72,2,50)},{500,2,N(64,1,40)},
        {1000,0,O()},{1764,2,N(67,1,60)},{2100,1,O()},
        {3000,0,C()},{3200,0,N(72,2,64)},{4200,3,N(55,1,45)},
        {5000,2,C()},{6000,1,N(76,2,55)},{7000,0,O()},
    };
    run(mask,0,bb,all); run(mask,1,ff,all);
    int nd=0,first=-1,i; for(i=0;i<NFR*2;i++) if(bb[i]!=ff[i]){if(first<0)first=i;nd++;}
    printf("mask=%d diffs=%d firstFrame=%d\n",mask,nd,first/2);
    if(nd&&first>=0){int f=first/2; for(int fr=f-2;fr<=f+5;fr++) if(fr>=0) printf(" f%d big=%d cyc=%d\n",fr,bb[fr*2],ff[fr*2]);}
    return 0;
}
