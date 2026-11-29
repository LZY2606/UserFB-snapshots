#include "enc_if.h"
#include "task_support/model_api.h"
#include "task_support/vad_trace.h"
#include "task_support/input.h"
#include "tests/vad_reference.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Fixed compile/link/runtime consumer of the new reference and real
 * production observations. Contains no reference VAD or DTX implementation. */
static const VadVars *identity;
static task_vad_model *model;
static unsigned steps, tones, txs, packs, sid_first, sid_update, no_data, speech;
static Word16 last_type, last_requested, last_used;
static int frame;
static void require(int ok, const char *field) {
    if(!ok) {
        fprintf(stderr,"ASSERT binding frame=%d field=%s\n",frame,field);
        exit(42);
    }
}
void task_vad_trace_reset(const VadVars *id) {
    require(!identity||id==identity,"reset identity");
    identity=id;
    if(!model) model=task_vad_model_create();
    require(model!=NULL,"model create");
    task_vad_model_reset(model);
}
void task_vad_trace_tone(const VadVars *id, Word16 gain) {
    require(id==identity && model,"tone identity");
    task_vad_model_tone(model,gain); ++tones;
}
void task_vad_trace_step(const VadVars *id,const Word16 input[256],
                        const Word16 level[COMPLEN],Word32 power,Word16 decision) {
    struct task_vad_result r;
    require(id==identity && model,"step identity");
    memset(&r,0x5a,sizeof(r));
    require(task_vad_model_step(model,input,&r)==0,"model step return");
    require(r.power==power,"power");
    require(r.decision==decision,"decision");
    require(memcmp(r.level,level,sizeof(r.level))==0,"12 band levels");
#define ARRAY(field) require(memcmp(r.state.field,id->field,sizeof(id->field))==0,#field)
#define SCALAR(field) require(r.state.field==id->field,#field)
    ARRAY(bckr_est); ARRAY(ave_level); ARRAY(old_level); ARRAY(sub_level);
    ARRAY(a_data5); ARRAY(a_data3);
    SCALAR(burst_count); SCALAR(hang_count); SCALAR(stat_count);
    SCALAR(vadreg); SCALAR(tone_flag); SCALAR(sp_est_cnt); SCALAR(sp_max);
    SCALAR(sp_max_cnt); SCALAR(speech_level); SCALAR(prev_pow_sum);
#undef ARRAY
#undef SCALAR
    ++steps;
}
void task_vad_trace_tx(const VadVars *id,Word16 allow,Word16 requested,
                      Word16 used,Word16 hang,Word16 elapsed) {
    struct task_tx_result r;
    require(id==identity && model,"tx identity");
    memset(&r,0x5a,sizeof(r));
    require(task_vad_model_tx(model,allow,requested,&r)==0,"model tx return");
    require(r.used_mode==used,"MRDTX"); require(r.hang==hang,"DTX hangover");
    require(r.elapsed==elapsed,"DTX elapsed");
    last_requested=requested;last_used=used;++txs;
}
void task_vad_trace_pack(const VadVars *id,Word16 requested,Word16 used,
                        Word16 type,Word16 counter,Word16 debt) {
    struct task_pack_result r;
    require(id==identity && model,"pack identity");
    memset(&r,0x5a,sizeof(r));
    require(task_vad_model_pack(model,used,&r)==0,"model pack return");
    require(r.frame_type==type,"SID schedule");
    require(r.counter==counter && r.debt==debt,"SID counters");
    require(last_requested==requested && last_used==used,"pack coding mode");
    require(type>=0 && type<=3,"frame type range");
    last_type=type;++packs;
    if(type==0) ++speech;
    if(type==1) ++sid_first;
    if(type==2) ++sid_update;
    if(type==3) ++no_data;
}
int main(void) {
    short pcm[320];unsigned char data[128];
    void *s=E_IF_init();
    require(s!=NULL,"encoder init");
    for(frame=0;frame<600;frame++) {
        int mode=(frame%3==0)?0:2;
        int allow=frame>=40;
        int n,ft;
        unsigned prev_steps=steps,prev_txs=txs,prev_packs=packs;
        task_input(pcm,frame);
        n=E_IF_encode(s,mode,pcm,data,allow);
        require(steps==prev_steps+1 && txs==prev_txs+1 && packs==prev_packs+1,"production observation count");
        require(n>0 && n<=128,"encoded bytes");
        ft=(data[0]>>3)&15;
        if(last_type==0) require(ft==mode,"speech ToC mode");
        else if(last_type==3) require(ft==15 && n==1,"no-data ToC");
        else {
            require(ft==9 && n==6,"SID ToC");
            require(((data[5]>>4)&1)==(last_type==2),"SID type bit");
            require((data[5]&15)==mode,"SID mode bits");
        }
        if(!allow) require(last_type==0,"DTX disabled speech");
    }
    require(steps==600 && txs==600 && packs==600 && tones>0,"total observations");
    require(speech>0 && sid_first>0 && sid_update>1 && no_data>0,"frame class coverage");
    E_IF_exit(s);task_vad_model_destroy(model);
    printf("MODEL_PRODUCTION_BOUND steps=%u tones=%u tx=%u pack=%u sid_first=%u sid_update=%u no_data=%u\n",
           steps,tones,txs,packs,sid_first,sid_update,no_data);
    return 0;
}
