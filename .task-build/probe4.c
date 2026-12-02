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

static struct context_data *mk(void) {
    xmp_context ox = xmp_create_context();
    struct context_data *ctx = (struct context_data *)ox;
    struct xmp_module *mod = &ctx->m.mod;
    create_simple_module(ctx, 2, 2);
    set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);
    for (int c=0;c<mod->chn;c++) mod->xxc[c].pan=0x80;
    struct xmp_sample *s0=&mod->xxs[0]; s0->len=64;s0->lps=0;s0->lpe=64;s0->flg=XMP_SAMPLE_LOOP;
    for(int i=0;i<64;i++) s0->data[i]=(unsigned char)(i&0x7f);
    struct xmp_sample *s1=&mod->xxs[1]; s1->len=32;s1->lps=0;s1->lpe=32;s1->flg=XMP_SAMPLE_LOOP;
    for(int i=0;i<32;i++) s1->data[i]=(unsigned char)((i&1)?200:40);
    return ctx;
}
static struct xmp_event mkN(int n,int i,int v){struct xmp_event e;memset(&e,0,sizeof e);e.note=n;e.ins=i;e.vol=v;return e;}
static struct xmp_event O(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_OFF;return e;}
static struct xmp_event C(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_CUT;return e;}

struct ev { unsigned long long at; int ch; struct xmp_event e; };

int main(void){
    enum { N=8000 };
    static short bb[N*2], bf[N*2];
    struct ev evs[] = {
        {17,0,mkN(60,1,64)},{257,1,mkN(72,2,50)},{500,2,mkN(64,1,40)},
        {1000,0,O()},{1764,2,mkN(67,1,60)},{2100,1,O()},
        {3000,0,C()},{3200,0,mkN(72,2,64)},{4200,3,mkN(55,1,45)},
        {5000,2,C()},{6000,1,mkN(76,2,55)},{7000,0,O()},
    };
    unsigned i, ne=sizeof evs/sizeof evs[0];

    struct context_data *big=mk(), *frg=mk();
    xmp_start_timed_player((xmp_context)big,44100,0); xmp_set_player((xmp_context)big,XMP_PLAYER_INTERP,1);
    xmp_start_timed_player((xmp_context)frg,44100,0); xmp_set_player((xmp_context)frg,XMP_PLAYER_INTERP,1);
    for(i=0;i<ne;i++){ xmp_schedule_event((xmp_context)big,evs[i].at,evs[i].ch,&evs[i].e);
                       xmp_schedule_event((xmp_context)frg,evs[i].at,evs[i].ch,&evs[i].e); }
    int r=xmp_play_timed_buffer((xmp_context)big,bb,N); printf("big r=%d\n",r);
    int got=0,ci=0,chunks[]={1,17,257};
    while(got<N){ int w=chunks[ci++%3]; if(w>N-got)w=N-got; int rr=xmp_play_timed_buffer((xmp_context)frg,bf+got*2,w); if(rr<0){printf("frg err %d at got %d\n",rr,got);break;} got+=rr; }
    printf("frg got=%d\n",got);
    int first=-1, nd=0;
    for(i=0;i<N*2;i++) if(bb[i]!=bf[i]){ if(first<0)first=i; nd++; if(nd<=24) printf("diff short idx=%u frame=%u ch=%u big=%d frag=%d\n", i, i/2, i&1, bb[i], bf[i]); }
    printf("total diff shorts=%d first idx=%d (frame %d)\n", nd, first, first/2);
    return 0;
}
