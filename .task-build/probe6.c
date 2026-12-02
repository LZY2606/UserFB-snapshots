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
enum { NFR=5000 };
static int run_one(int scenario, short *big, short *frg){
    struct context_data *c0=mk(),*c1=mk();
    xmp_start_timed_player((void*)c0,44100,0); xmp_set_player((void*)c0,XMP_PLAYER_INTERP,1);
    xmp_start_timed_player((void*)c1,44100,0); xmp_set_player((void*)c1,XMP_PLAYER_INTERP,1);
    /* scenario selects event(s) */
    if(scenario==0){ /* ch3 note@4200 only */
        struct xmp_event e=N(55,1,45);
        xmp_schedule_event((void*)c0,4200,3,&e); xmp_schedule_event((void*)c1,4200,3,&e);
    } else if(scenario==1){ /* ch0 note@3200 only */
        struct xmp_event e=N(72,2,64);
        xmp_schedule_event((void*)c0,3200,0,&e); xmp_schedule_event((void*)c1,3200,0,&e);
    } else if(scenario==2){ /* ch2 note@1764 only */
        struct xmp_event e=N(67,1,60);
        xmp_schedule_event((void*)c0,1764,2,&e); xmp_schedule_event((void*)c1,1764,2,&e);
    } else { /* ch3@4200 + ch0@3200 */
        struct xmp_event e3=N(55,1,45), e0=N(72,2,64);
        xmp_schedule_event((void*)c0,4200,3,&e3); xmp_schedule_event((void*)c1,4200,3,&e3);
        xmp_schedule_event((void*)c0,3200,0,&e0); xmp_schedule_event((void*)c1,3200,0,&e0);
    }
    int r=xmp_play_timed_buffer((void*)c0,big,NFR); if(r<0){printf("big err %d\n",r);return 1;}
    int got=0,ci=0; int cyc[]={1,17,257};
    while(got<NFR){ int w=cyc[ci++%3]; if(w>NFR-got)w=NFR-got; int rr=xmp_play_timed_buffer((void*)c1,frg+got*2,w); if(rr<0)return 1; got+=rr; }
    int nd=0,first=-1,i; for(i=0;i<NFR*2;i++) if(big[i]!=frg[i]){if(first<0)first=i;nd++;}
    printf("scenario %d: diffs=%d firstFrame=%d\n",scenario,nd,first/2);
    if(nd && first>=0){ int f=first/2; for(int fr=f-2;fr<=f+4;fr++) if(fr>=0) printf("  f%d big=%d frg=%d\n",fr,big[fr*2],frg[fr*2]); }
    xmp_end_player((void*)c0);xmp_release_module((void*)c0);xmp_free_context((void*)c0);
    xmp_end_player((void*)c1);xmp_release_module((void*)c1);xmp_free_context((void*)c1);
    return 0;
}
int main(void){ static short big[NFR*2],frg[NFR*2]; for(int s=0;s<4;s++) run_one(s,big,frg); return 0; }
