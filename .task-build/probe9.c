/* scratch probe 9: hand-built I/S/P stream + independent GMC/halfpel model */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/bitstream/vlc_codes.h"
#include "xvidcore/src/utils/mbfunctions.h"
#include "xvidcore/src/image/image.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int xvid_global(void*,int,void*,void*);

#define W 40
#define H 26
#define MBW ((W+15)/16)
#define MBH ((H+15)/16)
#define MBN (MBW*MBH)

/* ---- bit writer ---- */
typedef struct { uint8_t*b; int cap, len; } BW;
static void bw_init(BW*w,uint8_t*b,int cap){w->b=b;w->cap=cap;w->len=0;memset(b,0,cap);}
static void bit(BW*w,int v){int by=w->len>>3,bi=7-(w->len&7); if(by<w->cap&&v)w->b[by]|=1<<bi; w->len++;}
static void bits(BW*w,uint32_t v,int n){for(int i=n-1;i>=0;i--)bit(w,(v>>i)&1);}
static void sc32(BW*w,uint32_t c){bits(w,c,32);}
static void align0(BW*w){while(w->len&7)bit(w,0);}

static void put_vlc(BW*w,const VLC*v){bits(w,v->code,v->len);}

/* append bits from a Bitstream written region */
static void copy_bs(BW*w, Bitstream*bs, uint32_t *words, int nbits){
  (void)bs;
  for(int i=0;i<nbits;i++){uint32_t word=words[i>>5];int sh=31-(i&31);bit(w,(word>>sh)&1);}
}

/* ---- MB writer using library MBCoding ---- */
static void write_mb(BW*w, const FRAMEINFO*fi, MACROBLOCK*mb, int16_t qc[6*64], Statistics*st)
{
  static uint32_t words[8192];
  Bitstream bs; BitstreamInit(&bs,words,sizeof words);
  MBCoding(fi,mb,qc,&bs,st);
  int nb=BitstreamPos(&bs);
  copy_bs(w,&bs,words,nb);
}

static void write_vol(BW*w,int points,int acc)
{
  sc32(w,0x1b0); bits(w,0xf5,8);
  sc32(w,0x1b5); bit(w,0); bits(w,1,4); bit(w,0);
  align0(w);
  sc32(w,0x100); align0(w);
  sc32(w,0x120);
  bit(w,0); bits(w,17,8); bit(w,1); bits(w,2,4); bits(w,4,3);
  bits(w,1,4);
  bit(w,1); bits(w,1,2); bit(w,1); bit(w,0);
  bits(w,0,2); bit(w,1);
  bits(w,25,16); bit(w,1); bit(w,0);         /* no fixed_vop_rate: simpler */
  bits(w,W,13); bit(w,1); bits(w,H,13); bit(w,1);
  bit(w,0); bit(w,1);
  bits(w,2,2); bits(w,points,6); bits(w,acc,2); bit(w,0);
  bit(w,0); bit(w,0); bit(w,0);
  bit(w,1); bit(w,1); bit(w,0); bit(w,0); bit(w,0); bit(w,0);
  align0(w);
}

/* VOP header bits. time_inc_bits for res=25 -> log2(24)=5 */
#define TIB 5
static void write_vop(BW*w,int ctype,int quant,int fcode,int rounding,
                      int points,const WARPPOINTS*wp)
{
  sc32(w,0x1b6); bits(w,ctype,2);
  bit(w,1); bit(w,0);            /* modulo_time_base = 0 */
  bit(w,1);                      /* marker */
  bits(w,0,TIB);                 /* time_increment */
  bit(w,1);                      /* marker */
  bit(w,1);                      /* vop_coded */
  if(ctype==1||ctype==3) bit(w,rounding);
  bits(w,0,3);                   /* intra_dc_threshold */
  if(ctype==3){
    for(int i=0;i<points&&i<3;i++){
      int len=sprite_len_for(wp->duv[i].x);
      put_vlc(w,&sprite_trajectory_len[len]);
      if(len){ int code=sprite_code_for(wp->duv[i].x); bits(w,code,len); }
      bit(w,1);
      len=sprite_len_for(wp->duv[i].y);
      put_vlc(w,&sprite_trajectory_len[len]);
      if(len){ int code=sprite_code_for(wp->duv[i].y); bits(w,code,len); }
      bit(w,1);
    }
  }
  bits(w,quant,5);
  if(ctype!=0) bits(w,fcode,3);
}
/* independent sprite trajectory encoder helpers (mirror spec) */
static int sprite_len_for(int val){
  int a=val<0?-val:val; int k=0; while((1<<(k+1))<=a)k++; /* 2^k<=a<2^{k+1} */
  if(a==0)return 0; return k+1;
}
static int sprite_code_for(int val){
  int len=sprite_len_for(val); if(!len)return 0;
  int limit=1<<(len-1);
  if(val>0) return val;               /* in [limit,2limit-1] */
  return (2*limit-1)+val;             /* in [0,limit-1] */
}

int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  if(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)){puts("init");return 1;}
  static uint8_t buf[1<<16];
  BW w; bw_init(&w,buf,sizeof buf);

  write_vol(&w,2,3);

  /* I VOP: DC-only flat intra MBs, quant 4 */
  write_vop(&w,0,4,0,0,0,NULL);
  FRAMEINFO fi; memset(&fi,0,sizeof fi); fi.coding_type=I_VOP; fi.fcode=1;
  Statistics st; memset(&st,0,sizeof st);
  for(int m=0;m<MBN;m++){
    MACROBLOCK mb; memset(&mb,0,sizeof mb); mb.mode=MODE_INTRA; mb.quant=4; mb.cbp=0;
    for(int k=0;k<6;k++) mb.acpred_directions[k]=0;
    int16_t qc[6*64]; memset(qc,0,sizeof qc);
    /* DC value varies per MB to create block texture */
    int dcq = 40 + (m*7)%100;
    for(int k=0;k<6;k++) qc[k*64+0]=dcq;
    write_mb(&w,&fi,&mb,qc,&st);
  }
  align0(&w);
  while(w.len&7)bit(&w,0);

  /* S VOP: 2-point warp, acc3, rounding 1 */
  WARPPOINTS wp; memset(&wp,0,sizeof wp);
  wp.duv[0].x=1; wp.duv[0].y=-1;
  wp.duv[1].x=7; wp.duv[1].y=3;
  int sround=1, sfcode=1;
  write_vop(&w,3,4,sfcode,sround,2,&wp);
  fi.coding_type=S_VOP; fi.fcode=sfcode; fi.vol_flags=0;
  for(int m=0;m<MBN;m++){
    int x=m%MBW,y=m/MBW;
    if(y==0 && x==0){ /* mcsel coded global */
      MACROBLOCK mb; memset(&mb,0,sizeof mb); mb.mode=MODE_INTER; mb.mcsel=1; mb.quant=4; mb.cbp=0;
      int16_t qc[6*64]; memset(qc,0,sizeof qc);
      write_mb(&w,&fi,&mb,qc,&st);
    } else if(y==0 && x==1){ /* local coded, pmv 0 */
      MACROBLOCK mb; memset(&mb,0,sizeof mb); mb.mode=MODE_INTER; mb.mcsel=0; mb.quant=4; mb.cbp=0;
      mb.pmvs[0].x=0; mb.pmvs[0].y=0;
      int16_t qc[6*64]; memset(qc,0,sizeof qc);
      write_mb(&w,&fi,&mb,qc,&st);
    } else { /* uncoded global */
      MBSkip((Bitstream*)NULL);
    }
  }
  return 0;
}
