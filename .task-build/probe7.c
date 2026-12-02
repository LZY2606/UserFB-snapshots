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
int main(int argc,char**argv){
    int mode = argc>1?atoi(argv[1]):0; /* 0=big, 2=fixed17 */
    static short out[NFR*2];
    struct ev evs[12] = {
        {17,0,N(60,1,64)},{257,1,N(72,2,50)},{500,2,N(64,1,40)},
        {1000,0,O()},{1764,2,N(67,1,60)},{2100,1,O()},
        {3000,0,C()},{3200,0,N(72,2,64)},{4200,3,N(55,1,45)},
        {5000,2,C()},{6000,1,N(76,2,55)},{7000,0,O()},
    };
    struct context_data *ctx=mk();
    xmp_start_timed_player((void*)ctx,44100,0); xmp_set_player((void*)ctx,XMP_PLAYER_INTERP,1);
    for(unsigned i=0;i<12;i++) xmp_schedule_event((void*)ctx,evs[i].at,evs[i].ch,&evs[i].e);
    fprintf(stderr,"=== RUN mode=%d START ===\n",mode);
    int got=0,ci=0; int cyc[]={1,17,257};
    while(got<NFR){ int w;
        if(mode==0) w=NFR-got;
        else if(mode==2) w=17;
        else { w=cyc[ci++%3]; }
        if(w>NFR-got) w=NFR-got;
        int r=xmp_play_timed_buffer((void*)ctx,out+got*2,w);
        if(r<0){printf("err %d\n",r);return 1;} got+=r;
    }
    fprintf(stderr,"=== RUN mode=%d END ===\n",mode);
    return 0;
}
