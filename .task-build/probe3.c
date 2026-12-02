#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "xmp.h"
#include "../src/common.h"
#include "../src/player.h"
#include "../src/mixer.h"
#include "../src/virtual.h"

void create_simple_module(struct context_data *, int, int);
void new_event(struct context_data *, int, int, int, int, int, int, int, int, int, int);
void set_quirk(struct context_data *, int, int);
void set_instrument_nna(struct context_data *, int, int, int, int, int);
void set_instrument_envelope(struct context_data *, int, int, int, int);
void set_instrument_envelope_sus(struct context_data *, int, int);
void set_instrument_fadeout(struct context_data *, int, int);

static void fill_saw(struct xmp_sample *s, int len) {
    s->len = len; s->lps = 0; s->lpe = len; s->flg = XMP_SAMPLE_LOOP;
    for (int i = 0; i < len; i++) s->data[i] = (unsigned char)(i & 0x7f);
}

static int count_nonzero(const short *b, int n) { int c=0; for(int i=0;i<n;i++) if(b[i]) c++; return c; }

int main(void)
{
    int rate = 44100;

    /* ---- Test A: silent song, interior note at 100 ---- */
    {
        xmp_context nx = xmp_create_context();
        struct context_data *ctx = (struct context_data *)nx;
        create_simple_module(ctx, 2, 2);
        set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);
        for (int c=0;c<4;c++) ctx->m.mod.xxc[c].pan = 0x80;
        fill_saw(&ctx->m.mod.xxs[0], 256);
        /* no song events */
        xmp_start_timed_player(nx, rate, 0);
        xmp_set_player(nx, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
        struct xmp_event note = {60,1,64,0,0,0,0,0};
        int rc = xmp_schedule_event(nx, 100, 0, &note);
        printf("A schedule rc=%d\n", rc);
        static short buf[4096];
        int r1 = xmp_play_timed_buffer(nx, buf, 100);
        printf("A read100 ret=%d pos=", r1); unsigned long long pos; xmp_get_timed_position(nx,&pos); printf("%llu\n",pos);
        printf("A prefix nonzero samples in 200 shorts: %d (expect 0)\n", count_nonzero(buf, 200));
        /* render frames 100..260 into buf+200 (stereo) */
        int r = xmp_play_timed_buffer(nx, buf + 200, 160);
        printf("A read160 ret=%d (expect160)\n", r);
        printf("A frames[100..260] nonzero shorts: %d / %d\n", count_nonzero(buf+200, 320), 320);
        /* inspect voice */
        struct player_data *p=&ctx->p; int voc = p->virt.virt_channel[0].map;
        struct mixer_voice *vi = &p->virt.voice_array[voc];
        printf("A voc=%d vi->note=%d ins=%d smp=%d pos=%.3f vol=%d pan=%d flags=0x%x\n",
               voc, vi->note, vi->ins, vi->smp, vi->pos, vi->vol, vi->pan, vi->flags);
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }

    /* ---- Test B: boundary event at 0 vs old pattern note ---- */
    {
        static short ref[2048], tbd[2048];
        xmp_context ox = xmp_create_context(); struct context_data *oc=(void*)ox;
        create_simple_module(oc,2,2); set_quirk(oc,QUIRKS_IT,READ_EVENT_IT);
        for(int c=0;c<4;c++) oc->m.mod.xxc[c].pan=0x80;
        fill_saw(&oc->m.mod.xxs[0],256);
        new_event(oc,0,0,0,60,1,64,0,0,0,0);
        xmp_start_player(ox,rate,0); xmp_set_player(ox,XMP_PLAYER_INTERP,XMP_INTERP_LINEAR);
        xmp_play_buffer(ox, ref, 512*4, 0);
        xmp_end_player(ox); xmp_release_module(ox); xmp_free_context(ox);

        xmp_context nx = xmp_create_context(); struct context_data *nc=(void*)nx;
        create_simple_module(nc,2,2); set_quirk(nc,QUIRKS_IT,READ_EVENT_IT);
        for(int c=0;c<4;c++) nc->m.mod.xxc[c].pan=0x80;
        fill_saw(&nc->m.mod.xxs[0],256);
        xmp_start_timed_player(nx,rate,0); xmp_set_player(nx,XMP_PLAYER_INTERP,XMP_INTERP_LINEAR);
        struct xmp_event note={60,1,64,0,0,0,0,0};
        xmp_schedule_event(nx,0,0,&note);
        xmp_play_timed_buffer(nx,tbd,512);
        int d=0; for(int i=0;i<1024;i++) if(ref[i]!=tbd[i]) d++;
        printf("B boundary-event@0 vs old-pattern: %d diffs / 1024 shorts\n", d);
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }

    /* ---- Test C: validation ---- */
    {
        xmp_context nx=xmp_create_context(); struct context_data *ctx=(void*)nx;
        create_simple_module(ctx,2,2); set_quirk(ctx,QUIRKS_IT,READ_EVENT_IT);
        xmp_start_timed_player(nx,44100,0);
        struct xmp_event good={60,1,64,0,0,0,0,0};
        struct xmp_event badnote={0,1,64,0,0,0,0,0};
        struct xmp_event badins={60,99,64,0,0,0,0,0};
        struct xmp_event badvol={60,1,66,0,0,0,0,0};
        struct xmp_event badfx={60,1,64,1,0,0,0,0};
        struct xmp_event badflag={60,1,64,0,0,0,0,1};
        struct xmp_event off={XMP_KEY_OFF,0,0,0,0,0,0,0};
        struct xmp_event cut={XMP_KEY_CUT,0,0,0,0,0,0,0};
        struct xmp_event offbad={XMP_KEY_OFF,1,0,0,0,0,0,0};
        printf("C good=%d badnote=%d badins=%d badvol=%d badfx=%d badflag=%d off=%d cut=%d offbad=%d ch9=%d atpast=%d\n",
            xmp_schedule_event(nx,0,0,&good),
            xmp_schedule_event(nx,0,0,&badnote),
            xmp_schedule_event(nx,0,0,&badins),
            xmp_schedule_event(nx,0,0,&badvol),
            xmp_schedule_event(nx,0,0,&badfx),
            xmp_schedule_event(nx,0,0,&badflag),
            xmp_schedule_event(nx,0,0,&off),
            xmp_schedule_event(nx,0,0,&cut),
            xmp_schedule_event(nx,0,0,&offbad),
            xmp_schedule_event(nx,0,9,&good),
            xmp_schedule_event(nx,10,0,&good));
        /* advance 5 frames then at=3 rejected */
        static short b[64]; xmp_play_timed_buffer(nx,b,5);
        printf("C after5 at<pos: %d (expect -7)\n", xmp_schedule_event(nx,3,0,&good));
        printf("C play neg frames=%d nullout=%d frames0null=%d getnull=%d\n",
            xmp_play_timed_buffer(nx,b,-1),
            xmp_play_timed_buffer(nx,NULL,10),
            xmp_play_timed_buffer(nx,NULL,0),
            xmp_get_timed_position(nx,NULL));
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
        /* bad start modes */
        xmp_context y=xmp_create_context(); struct context_data *yc=(void*)y;
        create_simple_module(yc,2,2); set_quirk(yc,QUIRKS_IT,READ_EVENT_IT);
        printf("C start 8bit=%d mono8=%d ratebad=%d onmod? (XM test later)\n",
            xmp_start_timed_player(y,44100,XMP_FORMAT_8BIT),
            xmp_start_timed_player(y,44100,XMP_FORMAT_MONO|XMP_FORMAT_8BIT),
            xmp_start_timed_player(y,100,0));
        xmp_free_context(y);
    }

    /* ---- Test D: IT NNA CONT + sustain envelope + loop + cut ---- */
    {
        xmp_context nx=xmp_create_context(); struct context_data *ctx=(void*)nx;
        create_simple_module(ctx,2,2); set_quirk(ctx,QUIRKS_IT,READ_EVENT_IT);
        for(int c=0;c<4;c++) ctx->m.mod.xxc[c].pan=0x80;
        fill_saw(&ctx->m.mod.xxs[0], 64);
        /* ins0 sub0: NNA CONT, sustain envelope with node at x=0 y=64 and sustain point 0 */
        set_instrument_nna(ctx,0,0,XMP_INST_NNA_CONT,XMP_INST_DCT_OFF,XMP_INST_DCA_CUT);
        set_instrument_envelope(ctx,0,0,0,64);
        set_instrument_envelope_sus(ctx,0,0);
        set_instrument_fadeout(ctx,0, 0x100);
        fill_saw(&ctx->m.mod.xxs[1], 64);
        xmp_start_timed_player(nx,rate,0); xmp_set_player(nx,XMP_PLAYER_INTERP,XMP_INTERP_LINEAR);
        struct xmp_event n0={60,1,64,0,0,0,0,0};   /* ins index0 */
        struct xmp_event n1={72,2,64,0,0,0,0,0};   /* ins index1 */
        struct xmp_event cut={XMP_KEY_CUT,0,0,0,0,0,0,0};
        xmp_schedule_event(nx,0,0,&n0);
        /* render to 1500 (inside tick1 [882,1764)) */
        static short dbg[8192];
        int got=0; while(got<1500){ int w=257; if(w>1500-got)w=1500-got; int r=xmp_play_timed_buffer(nx,dbg+got*2,w); if(r<0){printf("D play err %d\n",r);break;} got+=r; }
        struct player_data *p=&ctx->p;
        printf("D after n0: rootmap voc=%d v0 ins=%d note=%d vidx=%d pos=%.2f\n",
            p->virt.virt_channel[0].map, p->virt.voice_array[p->virt.virt_channel[0].map].ins,
            p->virt.voice_array[p->virt.virt_channel[0].map].note, p->xc_data[0].v_idx,
            p->virt.voice_array[p->virt.virt_channel[0].map].pos);
        /* new note at 1500 triggers NNA migration of old */
        xmp_schedule_event(nx,1500,0,&n1);
        got=0; while(got<400){ int r=xmp_play_timed_buffer(nx,dbg+3000+got*2, (400-got>17?17:400-got)); if(r<0)break; got+=r; }
        int voices_ins0=0, voices_ins1=0, bg=-1;
        for(int v=0;v<p->virt.maxvoc;v++){ struct mixer_voice *vi=&p->virt.voice_array[v]; if(vi->chn>=0){ if(vi->ins==0){voices_ins0++; bg=vi->chn;} if(vi->ins==1) voices_ins1++; } }
        printf("D after n1@1500: ins0 voices=%d (bg ch=%d) ins1 voices=%d rootmap=%d\n",
            voices_ins0, bg, voices_ins1, p->virt.virt_channel[0].map);
        /* cut current root at 2200 */
        xmp_schedule_event(nx,2200,0,&cut);
        got=0; while(got<600){ int r=xmp_play_timed_buffer(nx,dbg+3800+got*2, 17); if(r<0)break; got+=r; }
        int active_after_cut=0;
        for(int v=0;v<p->virt.maxvoc;v++){ if(p->virt.voice_array[v].chn>=0) active_after_cut++; }
        printf("D after cut@2200: active voices=%d (expect NNA cont old + maybe)\n", active_after_cut);
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }
    printf("PROBE3_DONE\n");
    return 0;
}
