/********************************************************************
 * Task-local observation registry implementation.
 * See residueobs.h for the contract. Recording is best-effort and
 * bounded: once a table is full, further records are dropped and the
 * overflow flag is set. Decoder behavior is unaffected.
 ********************************************************************/
#include <string.h>
#include <stddef.h>
#include "residueobs.h"

static struct robs_dc_rec  g_dc[ROBS_MAX_DC];
static struct robs_blk_rec g_blk[ROBS_MAX_BLK];
static struct robs_pix_rec g_pix[ROBS_MAX_PIX];
static int g_ndc, g_nblk, g_npix, g_overflow;

/* Accumulator for the AC events of the block currently being rebuilt. */
static struct robs_ac_ev g_ac[ROBS_MAX_AC];
static int g_nac;
static const void *g_ac_state;
static int g_ac_pli, g_ac_fragi;

void oc_res_obs_reset(void){
  g_ndc=g_nblk=g_npix=g_overflow=0;
  g_nac=0;
  memset(g_dc,0,sizeof(g_dc));
  memset(g_blk,0,sizeof(g_blk));
  memset(g_pix,0,sizeof(g_pix));
}

int oc_res_obs_dc_count(void){ return g_ndc; }
const struct robs_dc_rec *oc_res_obs_dc_get(int i){
  if(i<0||i>=g_ndc)return NULL;
  return &g_dc[i];
}
int oc_res_obs_blk_count(void){ return g_nblk; }
const struct robs_blk_rec *oc_res_obs_blk_get(int i){
  if(i<0||i>=g_nblk)return NULL;
  return &g_blk[i];
}
int oc_res_obs_pix_count(void){ return g_npix; }
const struct robs_pix_rec *oc_res_obs_pix_get(int i){
  if(i<0||i>=g_npix)return NULL;
  return &g_pix[i];
}
int oc_res_obs_overflow(void){ return g_overflow; }

void oc_res_obs_dc(const void *_state,int _pli,int _fragi,int _refi,int _qii,
 int _mcu0,int _mcu1,int _raw,int _pred,int _after,const int _last[4]){
  struct robs_dc_rec *r;
  if(g_ndc>=ROBS_MAX_DC){ g_overflow=1; return; }
  r=&g_dc[g_ndc++];
  r->state=_state; r->pli=_pli; r->fragi=_fragi; r->refi=_refi; r->qii=_qii;
  r->mcu0=_mcu0; r->mcu1=_mcu1;
  r->raw=_raw; r->pred=_pred; r->after=_after;
  if(_last)memcpy(r->last,_last,sizeof(r->last));
}

void oc_res_obs_ac(const void *_state,int _pli,int _fragi,
 int _ci,short _val){
  /* The zzi==0 replay of the DC stack writes coordinate 0; that value is
     immediately overwritten by the unpredicted DC level. Ignore it. */
  if(_ci<=0||_ci>=64)return;
  if(g_nac>=ROBS_MAX_AC){ g_overflow=1; return; }
  if(g_nac==0){ g_ac_state=_state; g_ac_pli=_pli; g_ac_fragi=_fragi; }
  g_ac[g_nac].ci=(unsigned char)_ci;
  g_ac[g_nac].val=_val;
  g_nac++;
}

void oc_res_obs_block(const void *_state,int _pli,int _fragi,int _qii,int _qti,
 int _dcq,int _last_zzi,int _dc){
  struct robs_blk_rec *r;
  int i;
  if(g_nblk>=ROBS_MAX_BLK){ g_overflow=1; g_nac=0; return; }
  r=&g_blk[g_nblk++];
  r->state=_state; r->pli=_pli; r->fragi=_fragi; r->qii=_qii; r->qti=_qti;
  r->dcq=_dcq; r->last_zzi=_last_zzi; r->dc=_dc; r->nac=g_nac;
  for(i=0;i<g_nac&&i<ROBS_MAX_AC;i++)r->ac[i]=g_ac[i];
  g_nac=0;
}

void oc_res_obs_pixels(const void *_state,int _pli,int _fragi,int _kind,
 const unsigned char *_dst,ptrdiff_t _ystride,
 const unsigned char *_src,ptrdiff_t _sstride,
 const unsigned char *_src2,ptrdiff_t _s2stride){
  struct robs_pix_rec *r;
  int y,x;
  if(g_npix>=ROBS_MAX_PIX){ g_overflow=1; return; }
  r=&g_pix[g_npix++];
  r->state=_state; r->pli=_pli; r->fragi=_fragi; r->inter=_kind;
  for(y=0;y<8;y++)for(x=0;x<8;x++){
    r->dst[y*8+x]=_dst[y*_ystride+x];
    if(_src)r->src[y*8+x]=_src[y*_sstride+x];
    if(_src2)r->src2[y*8+x]=_src2[y*_s2stride+x];
  }
}
