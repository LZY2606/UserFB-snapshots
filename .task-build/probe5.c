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
static struct xmp_event mkO(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_OFF;return e;}
static struct xmp_event mkC(void){struct xmp_event e;memset(&e,0,sizeof e);e.note=XMP_KEY_CUT;return e;}
struct ev { unsigned long long at; int ch; struct xmp_event e; };
#define NE 12
enum { N=8000 };

static void schedule_all(struct context_data *ctx, struct ev *evs){
    unsigned i; for(i=0;i<NE;i++) xmp_schedule_event((xmp_context)ctx,evs[i].at,evs[i].ch,&evs[i].e);
}
static int drive(struct context_data *ctx, short *out, int mode){
    int got=0,ci=0; static const int cyc[]={1,17,257};
    while(got<N){ int w;
        if(mode==0) w=N-got;
        else if(mode==1){ w=cyc[ci++%3]; }
        else if(mode==2) w=17;
        else if(mode==3) w=1;
        else if(mode==4) w=882;
        if(w>N-got) w=N-got;
        int r=xmp_play_timed_buffer((xmp_context)ctx,out+got*2,w);
        if(r<0||r!=w){ printf("drive mode%d err r=%d w=%d got=%d\n",mode,r,w,got); return 1; }
        got+=r;
    } return 0;
}
static int cmp(const char*name,const short*a,const short*b){
    int nd=0,first=-1,i; for(i=0;i<N*2;i++) if(a[i]!=b[i]){ if(first<0)first=i; nd++; }
    printf("%s: diffs=%d firstShort=%d frame=%d\n",name,nd,first,first/2);
    return nd;
}
int main(void){
    static short bb[N*2], m1[N*2], m2[N*2], m3[N*2], m4[N*2];
    struct ev evs[NE] = {
        {17,0,mkN(60,1,64)},{257,1,mkN(72,2,50)},{500,2,mkN(64,1,40)},
        {1000,0,mkO()},{1764,2,mkN(67,1,60)},{2100,1,mkO()},
        {3000,0,mkC()},{3200,0,mkN(72,2,64)},{4200,3,mkN(55,1,45)},
        {5000,2,mkC()},{6000,1,mkN(76,2,55)},{7000,0,mkO()},
    };
    struct context_data *c0=mk(),*c1=mk(),*c2=mk(),*c3=mk(),*c4=mk();
    xmp_start_timed_player((xmp_context)c0,44100,0); xmp_set_player((xmp_context)c0,XMP_PLAYER_INTERP,1); schedule_all(c0,evs); drive(c0,bb,0);
    xmp_start_timed_player((xmp_context)c1,44100,0); xmp_set_player((xmp_context)c1,XMP_PLAYER_INTERP,1); schedule_all(c1,evs); drive(c1,m1,1);
    xmp_start_timed_player((xmp_context)c2,44100,0); xmp_set_player((xmp_context)c2,XMP_PLAYER_INTERP,1); schedule_all(c2,evs); drive(c2,m2,2);
    xmp_start_timed_player((xmp_context)c3,44100,0); xmp_set_player((xmp_context)c3,XMP_PLAYER_INTERP,1); schedule_all(c3,evs); drive(c3,m3,3);
    xmp_start_timed_player((xmp_context)c4,44100,0); xmp_set_player((xmp_context)c4,XMP_PLAYER_INTERP,1); schedule_all(c4,evs); drive(c4,m4,4);
    cmp("cycle vs big",bb,m1); cmp("17 vs big",bb,m2); cmp("1 vs big",bb,m3); cmp("882 vs big",bb,m4);
    cmp("17 vs cycle",m1,m2);
    /* dump first diff frames for fixed17 */
    int i; for(i=0;i<N*2 && bb[i]==m2[i];i++);
    if(i<N*2){ int f=i/2; printf("fixed17 first diff around frame %d:\n",f);
        for(int fr=f-3; fr<=f+6; fr++) if(fr>=0&&fr<N) printf(" f%d: big %d/%d 17 %d/%d\n",fr,bb[fr*2],bb[fr*2+1],m2[fr*2],m2[fr*2+1]); }
    return 0;
}
