/* Production smoke only: no independent HF reference or target solution. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "common.h"
#include "sbr_dec.h"
#include "sbr_hfgen.h"
#include "sbr_qmf.h"
int main(void) {
    sbr_info *s=calloc(1,sizeof(*s));
    qmf_t low[MAX_NTSRHFG][64],high[MAX_NTSRHFG][64],bands[MAX_NTSRHFG][64];
    real_t pcm[2048];
    double energy=0;
    int f,t,k;
    qmfs_info *synth=qmfs_init(64);
    if(!s || !synth) return 2;
    s->numTimeSlotsRate=32; s->tHFAdj=2; s->N_Q=2; s->kx=32;
    s->L_E[0]=1; s->t_E[0][1]=32; s->noPatches=2;
    s->patchNoSubbands[0]=4; s->patchNoSubbands[1]=4;
    s->patchStartSubband[0]=4; s->patchStartSubband[1]=12;
    for(k=32;k<40;k++) s->table_map_k_to_g[k]=(k<36?0:1);
    for(f=0;f<8;f++) {
        memset(low,0,sizeof(low)); memset(high,0,sizeof(high)); memset(bands,0,sizeof(bands));
        for(t=0;t<40;t++) for(k=0;k<32;k++) {
            double n=f*32+t-2;
            QMF_RE(low[t][k])=(real_t)(0.3*sin(n*(.13+.004*k))+.07*cos(n*.79+k));
            QMF_IM(low[t][k])=(real_t)(0.2*cos(n*(.21+.003*k))-.09*sin(n*.53-k));
        }
        s->bs_invf_mode[0][0]=(f+1)%4; s->bs_invf_mode[0][1]=(f+3)%4;
        hf_generation(s,low,high,0);
        for(k=0;k<2;k++) if(!isfinite(s->bwArray[0][k]) || !isfinite(s->bwArray_prev[0][k])) return 3;
        for(t=0;t<32;t++) for(k=0;k<40;k++) {
            real_t re=(k<32?QMF_RE(low[t+2][k]):QMF_RE(high[t+2][k]));
            real_t im=(k<32?QMF_IM(low[t+2][k]):QMF_IM(high[t+2][k]));
            if(!isfinite(re)||!isfinite(im)) {fprintf(stderr,"NONFINITE_HF frame=%d slot=%d band=%d\n",f,t,k);return 3;}
            QMF_RE(bands[t][k])=re; QMF_IM(bands[t][k])=im;
        }
        sbr_qmf_synthesis_64(s,synth,bands,pcm);
        for(t=0;t<2048;t++) {
            if(!isfinite(pcm[t])) {fprintf(stderr,"NONFINITE_PCM frame=%d sample=%d\n",f,t);return 3;}
            energy+=(double)pcm[t]*pcm[t];
        }
    }
    qmfs_end(synth); free(s);
    if(!isfinite(energy) || energy<=1e-12) return 4;
    printf("SBR_BASELINE frames=8 hf_coefficients=2048 pcm=16384 finite=1 energy=%.9g\n",energy);
    return 0;
}
