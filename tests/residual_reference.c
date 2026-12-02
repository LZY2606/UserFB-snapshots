/********************************************************************
 * tests/residual_reference.c
 *
 * Independent C content regression for the Theora strip-reconstruction
 * scheduling work.  It exercises the two causal consumption mechanisms
 * the decoder adjustment touches:
 *
 *   1. DC coefficient prediction history, kept per color plane and per
 *      reference identity, consumed while MCU/plane rows are rebuilt in
 *      raster order across successive stripe (MCU) calls.
 *   2. The coefficient-major DCT token lists (grouped by zig-zag
 *      coefficient position, not by block), which are parsed once from
 *      the packet and then consumed block-by-block as MCUs are rebuilt,
 *      with outstanding EOB runs carried between blocks and MCUs.
 *
 * The expected values are produced by an independent reference built
 * from the natural-coordinate fragment matrices the test itself
 * authors: its own zig-zag scan, its own DC predictor weight model
 * (the normative spec weight table evaluated generically, not a copy
 * of the production switch), and its own legal packet writer which
 * uses only the public TH_VP31_HUFF_CODES table for code words.
 *
 * Production-side observations come from the internal decoder state
 * and the test-only observation hooks in lib/residueobs.[ch] (DC
 * residual/predictor before unprediction, pre-transform coefficients,
 * pre-loop-filter reconstructed pixels).  Observed values are never
 * used to derive expectations.
 *
 * The file provides task_cases/task_case_count for task_support/driver.c
 * and defines no main().
 ********************************************************************/

#include "../task_support/check.h"

#include <theora/theoraenc.h>
#include <theora/theoradec.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "decint.h"
#include "residueobs.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

#define RR_MAXF 2048

static int rr_abs(int v){ return v<0?-v:v; }

/* Signed 16-bit truncation, matching the oc_fragment.dc bitfield. */
static int rr_s16(int v){ return (int)(int16_t)v; }

static void rr_mismatch(const char *what,int frag,int got,int exp){
  printf("  MISMATCH %s frag=%d got=%d expected=%d\n",what,frag,got,exp);
}

/* ------------------------------------------------------------------ */
/* Independent zig-zag scan (canonical VP3/Theora ordering, written   */
/* from the format definition rather than taken from production).      */
/* RR_FZIG[z] = natural coordinate of zig-zag position z.              */
/* ------------------------------------------------------------------ */

static const unsigned char RR_FZIG[64]={
   0, 1, 8,16, 9, 2, 3,10,
  17,24,32,25,18,11, 4, 5,
  12,19,26,33,40,48,41,34,
  27,20,13, 6, 7,14,21,28,
  35,42,49,56,57,50,43,36,
  29,22,15,23,30,37,44,51,
  58,59,52,45,38,31,39,46,
  53,60,61,54,47,55,62,63
};
static unsigned char RR_IZIG[64];

static void rr_izig_init(void){
  int z;
  for(z=0;z<64;z++) RR_IZIG[RR_FZIG[z]]=(unsigned char)z;
}

/* ------------------------------------------------------------------ */
/* Independent DC prediction model.                                    */
/*                                                                     */
/* The four spatial slots are, in the production array geometry:      */
/*   slot 0 L  : (y,   x-1)                                           */
/*   slot 1 UL : (y-1, x-1)                                           */
/*   slot 2 U  : (y-1, x)                                             */
/*   slot 3 UR : (y-1, x+1)                                           */
/* Each slot is usable only when that neighbor is coded AND uses the   */
/* same reference identity.  The weight/divisor/fallback rows are the   */
/* normative Table "Weights and Divisors for Each Set of Available DC   */
/* Predictors" from doc/spec/spec.tex, evaluated generically.          */
/* ------------------------------------------------------------------ */

typedef struct {
  int coded;   /* 0/1 */
  int ref;     /* 0 GOLD, 1 PREV, 2 SELF, 3 NONE */
  int raw;     /* DC token residual as decoded from the packet */
  int dc;      /* reconstructed (unpredicted) DC level */
} RCell;

typedef struct { int last[4]; } RHist;

struct RRWeightRow { signed char w[4]; int div; int fallback; };

/* Indexed by the 4-bit availability mask (slot i -> bit i). */
static const struct RRWeightRow RR_DCW[16]={
  /*0*/ { { 0, 0, 0, 0},   1,0},
  /*1 L*/{ { 1, 0, 0, 0},  1,0},
  /*2 UL*/{ { 0, 1, 0, 0},  1,0},
  /*3 L+UL*/{ {1, 0, 0, 0},  1,0},
  /*4 U*/{ { 0, 0, 1, 0},  1,0},
  /*5 L+U*/{ { 1, 0, 1, 0},  2,0},
  /*6 UL+U*/{ {0, 0, 1, 0},  1,0},
  /*7 L+UL+U*/{ {29,-26,29,0},32,1},
  /*8 UR*/{ { 0, 0, 0, 1},  1,0},
  /*9 L+UR*/{ {75, 0, 0,53},128,0},
  /*10 UL+UR*/{ {0, 1, 0, 1},  2,0},
  /*11 L+UL+UR*/{ {75,0, 0,53},128,0},
  /*12 U+UR*/{ { 0, 0, 1, 0},  1,0},
  /*13 L+U+UR*/{ {75,0, 0,53},128,0},
  /*14 UL+U+UR*/{ {0, 3,10, 3}, 16,0},
  /*15 all*/{ {29,-26,29,0},32,1}
};

/* Predict the DC value for cell (x,y).  Neighbor dc fields already hold
   their reconstructed levels (causal raster order). */
static int rr_dc_predict(const RCell *g,int W,int H,int x,int y,int ref,
 const RHist *h,int *pred_out){
  int have[4]={0,0,0,0};
  int val[4]={0,0,0,0};
  int mask,i,pred;
  (void)H;
  if(x>0 && g[y*W+x-1].coded && g[y*W+x-1].ref==ref){
    have[0]=1; val[0]=g[y*W+x-1].dc;
  }
  if(y>0 && x>0 && g[(y-1)*W+x-1].coded && g[(y-1)*W+x-1].ref==ref){
    have[1]=1; val[1]=g[(y-1)*W+x-1].dc;
  }
  if(y>0 && g[(y-1)*W+x].coded && g[(y-1)*W+x].ref==ref){
    have[2]=1; val[2]=g[(y-1)*W+x].dc;
  }
  if(y>0 && x+1<W && g[(y-1)*W+x+1].coded && g[(y-1)*W+x+1].ref==ref){
    have[3]=1; val[3]=g[(y-1)*W+x+1].dc;
  }
  mask=have[0]|(have[1]<<1)|(have[2]<<2)|(have[3]<<3);
  if(mask==0){
    pred=h->last[ref];          /* history fallback, 0 if never seen */
    if(pred_out)*pred_out=pred;
    return pred;
  }
  {
    const struct RRWeightRow *row=&RR_DCW[mask];
    long sum=0;
    for(i=0;i<4;i++) sum+=(long)row->w[i]*val[i];
    pred=(int)(sum/row->div);   /* C truncation towards zero, as specified */
    if(row->fallback){
      int p0=val[0],p1=val[1],p2=val[2];
      /* Out-of-range fallback order: U (p2), then L (p0), then UL (p1). */
      if(rr_abs(pred-p2)>128) pred=p2;
      else if(rr_abs(pred-p0)>128) pred=p0;
      else if(rr_abs(pred-p1)>128) pred=p1;
    }
  }
  if(pred_out)*pred_out=pred;
  return pred;
}

/* Run the independent DC model over one MCU/plane row chunk [y0,y1). */
static void rr_dc_run_chunk(RCell *g,int W,int H,int y0,int y1,RHist *h,
 int *predmap){
  int y,x;
  for(y=y0;y<y1;y++)for(x=0;x<W;x++){
    RCell *c=&g[y*W+x];
    int pred;
    if(!c->coded) continue;
    rr_dc_predict(g,W,H,x,y,c->ref,h,&pred);
    if(predmap) predmap[y*W+x]=pred;
    c->dc=rr_s16(c->raw+pred);
    h->last[c->ref]=c->dc;
  }
}

/* ------------------------------------------------------------------ */
/* Geometry: plane fragment grids and the Hilbert/super-block coded    */
/* order (the bitstream block ordering defined by the format).         */
/* ------------------------------------------------------------------ */

struct RRGeom {
  int W,H,pf;
  int nh[3],nv[3],nf[3],froff[3],nsbs_plane[3],nmbs;
  int coded[3][RR_MAXF];   /* global fragment indices in coded order */
  int ncode[3];
};

/* Hilbert block map inside a super-block (from the format figure). */
static const int RR_SB_MAP[4][4][2]={
  {{0,0},{0,1},{3,2},{3,3}},
  {{0,3},{0,2},{3,1},{3,0}},
  {{1,0},{1,3},{2,0},{2,3}},
  {{1,1},{1,2},{2,1},{2,2}}
};
/* Macro-block ordering inside a super-block. */
static const int RR_MB_MAP[2][2]={{0,3},{1,2}};

static void rr_geom_init(struct RRGeom *g,int W,int H,int pf){
  int hdec=(pf==TH_PF_420||pf==TH_PF_422)?1:0;
  int vdec=(pf==TH_PF_420)?1:0;
  int p;
  memset(g,0,sizeof(*g));
  g->W=W; g->H=H; g->pf=pf;
  g->nh[0]=W>>3; g->nv[0]=H>>3;
  g->nh[1]=g->nh[2]=(g->nh[0]+hdec)>>hdec;
  g->nv[1]=g->nv[2]=(g->nv[0]+vdec)>>vdec;
  g->nf[0]=g->nh[0]*g->nv[0];
  g->nf[1]=g->nf[2]=g->nh[1]*g->nv[1];
  g->froff[0]=0; g->froff[1]=g->nf[0]; g->froff[2]=g->nf[0]+g->nf[1];
  for(p=0;p<3;p++){
    int y,x;
    g->nsbs_plane[p]=((g->nh[p]+3)>>2)*((g->nv[p]+3)>>2);
    g->ncode[p]=0;
    for(y=0;y<g->nv[p];y+=4){
      int imax=g->nv[p]-y; if(imax>4)imax=4; if(imax<=0)break;
      for(x=0;x<g->nh[p];x+=4){
        int jmax=g->nh[p]-x; if(jmax>4)jmax=4; if(jmax<=0)break;
        int smap[4][4];
        int i,j,quadi,bi;
        memset(smap,-1,sizeof(smap));
        for(i=0;i<imax;i++)for(j=0;j<jmax;j++)
          smap[RR_SB_MAP[i][j][0]][RR_SB_MAP[i][j][1]]=(y+i)*g->nh[p]+(x+j);
        for(quadi=0;quadi<4;quadi++)for(bi=0;bi<4;bi++){
          int f=smap[quadi][bi];
          if(f>=0 && g->ncode[p]<RR_MAXF)
            g->coded[p][g->ncode[p]++]=g->froff[p]+f;
        }
      }
    }
  }
  g->nmbs=(((g->nh[0]+3)>>2)*((g->nv[0]+3)>>2))*4;
}

/* MCU/stripe row schedule for a plane, mirroring th_decode_packetin. */
static int rr_mcu_step(int pf){ return 4<<!(pf&2); }

static void rr_chunk_range(const struct RRGeom *g,int pli,int stripe,
 int *y0,int *y1){
  int step=rr_mcu_step(g->pf);
  int fshift=(pli!=0 && !(g->pf&2))?1:0;
  *y0=stripe>>fshift;
  *y1=g->nv[pli]<(*y0+(step>>fshift))?g->nv[pli]:(*y0+(step>>fshift));
}

/* The 12 (4 luma + 4 Cb + 4 Cr) global fragments of a 4:4:4 macro block. */
static void rr_mb444_frags(const struct RRGeom *g,int mbi,int out[12]){
  int sbi=mbi>>2, q=mbi&3;
  int yhsbs=(g->nh[0]+3)>>2;
  int sby=sbi/yhsbs, sbx=sbi%yhsbs;
  int ymb,xmb,i,j,k=0;
  for(ymb=0;ymb<2;ymb++)for(xmb=0;xmb<2;xmb++)
    if(RR_MB_MAP[ymb][xmb]==q){
      int fx0=4*sbx+2*xmb, fy0=4*sby+2*ymb;
      for(i=0;i<2;i++)for(j=0;j<2;j++){
        int lf=(fy0+i)*g->nh[0]+(fx0+j);
        out[k++]=g->froff[0]+lf;
        out[k++]=g->froff[1]+lf;
        out[k++]=g->froff[2]+lf;
      }
    }
}

/* ------------------------------------------------------------------ */
/* Minimal MSB-first bit writer (matching oc_pack_read ordering).      */
/* ------------------------------------------------------------------ */

typedef struct { unsigned char *d; size_t cap,len; int bit; } RRBit;

static void rr_bit_init(RRBit *b){
  b->cap=16384; b->d=(unsigned char*)calloc(1,b->cap); b->len=0; b->bit=0;
}
static void rr_bit_ensure(RRBit *b,size_t extra){
  if(b->len+extra+2<=b->cap)return;
  while(b->len+extra+2>b->cap)b->cap*=2;
  b->d=(unsigned char*)realloc(b->d,b->cap);
}
static void rr_put(RRBit *b,unsigned v,int n){
  if(n<=0)return;
  rr_bit_ensure(b,2);
  while(n>0){
    int take=8-b->bit; if(take>n)take=n;
    int shift=n-take;
    unsigned chunk=(v>>shift)&((1u<<take)-1u);
    b->d[b->len]|=(unsigned char)(chunk<<(8-b->bit-take));
    b->bit+=take; n-=take;
    if(b->bit==8){ b->bit=0; b->len++; b->d[b->len]=0; }
  }
}
static size_t rr_bit_bytes(RRBit *b){
  if(b->bit){ b->len++; b->bit=0; }
  return b->len;
}

/* Super-block run-length code (syntax tables from the bitstream scheme). */
static const unsigned RR_SB_MIN[8]={1,2,4,6,10,18,34,4130};
static const unsigned RR_SB_PFX[7]={0,4,0x0C,0x38,0xF0,0x3E0,0x3F000};
static const unsigned char RR_SB_NB[7]={1,3,4,6,8,10,18};
static void rr_put_sbrun(RRBit *b,int count){
  int i=0;
  while(i<6 && count>=(int)RR_SB_MIN[i+1]) i++;
  rr_put(b,RR_SB_PFX[i]+(unsigned)(count-RR_SB_MIN[i]),RR_SB_NB[i]);
}

/* Extra-bit widths of the 32 public spec DCT tokens (our own table). */
static const int RR_XBITS[32]={
  0,0,0,2,3,4,12,3,6, 0,0,0,0, 1,1,1,1, 2,3,4,5,6,10,
  1,1,1,1,1,3,4, 2,3
};

/* Write one DCT token using the PUBLIC VP3.1 Huffman code table only. */
static void rr_tok(RRBit *b,int table,int tok,unsigned eb){
  const th_huff_code *c=&TH_VP31_HUFF_CODES[table][tok];
  if(c->nbits<=0){ printf("bad public code table=%d tok=%d\n",table,tok); exit(3); }
  rr_put(b,c->pattern,c->nbits);
  if(RR_XBITS[tok]>0) rr_put(b,eb,RR_XBITS[tok]);
}

/* Map a zig-zag group z to the 16-table offset used by the packet syntax. */
static int rr_ac_table(int base,int z){
  int hgi=(z<=5)?1:(z<=14)?2:(z<=27)?3:4;
  return base+16*hgi;
}

/* ------------------------------------------------------------------ */
/* Test scenario: authored natural-coordinate facts + packet plan.      */
/* ------------------------------------------------------------------ */

typedef struct {
  struct RRGeom geom;
  int qis[3], nqis;
  int refg[RR_MAXF];    /* reference identity per global fragment */
  int qiig[RR_MAXF];    /* QI range index per global fragment */
  int dcraw[3][RR_MAXF];/* DC residual per plane-local natural fragment */
  int16_t ac[3][RR_MAXF][64]; /* natural-order AC q-levels (ci 1..63) */
} RRScene;

static RRScene gS;

/* Token event lists used while serializing a sparse packet. */
typedef struct { int tok; unsigned eb; } RREv;
static RREv g_st[3][64][RR_MAXF];
static int g_nst[3][64];

static void rr_st_add(int p,int z,int tok,unsigned eb){
  if(g_nst[p][z]<RR_MAXF){
    g_st[p][z][g_nst[p][z]].tok=tok;
    g_st[p][z][g_nst[p][z]].eb=eb;
    g_nst[p][z]++;
  }
}
static void rr_st_clear(void){ memset(g_nst,0,sizeof(g_nst)); }

/* DC residual in {-2,-1,+1,+2} -> the four no-extra-bit value tokens. */
static int rr_dc_token(int raw){
  if(raw==1)return 9;   /* OC_ONE */
  if(raw==-1)return 10; /* OC_MINUS_ONE */
  if(raw==2)return 11;  /* OC_TWO */
  return 12;            /* OC_MINUS_TWO (raw==-2) */
}

static int rr_raw_pattern(int f,int p){
  int v=(f*3+p*5+1)%5;          /* 0..4 */
  if(v==0||v==1)return 1;
  if(v==2)return -1;
  if(v==3)return 2;
  return -2;
}

/* Write the frame header (data bit, type, qi list, keyframe reserved). */
static void rr_write_frame_header(RRBit *b,int frame_type){
  rr_put(b,0,1);                          /* data packet marker */
  rr_put(b,(unsigned)frame_type,1);        /* 0 intra, 1 inter */
  rr_put(b,(unsigned)gS.qis[0],6);
  if(gS.nqis>=2){
    rr_put(b,1,1); rr_put(b,(unsigned)gS.qis[1],6);
    if(gS.nqis>=3){ rr_put(b,1,1); rr_put(b,(unsigned)gS.qis[2],6); }
    else rr_put(b,0,1);
  }else rr_put(b,0,1);
  if(frame_type==0) rr_put(b,0,3);         /* keyframe reserved bits */
}

/* Block QI RLE syntax for nqis==3, over the global coded fragment list. */
static int rr_global_coded(int pos);
static void rr_write_qii_rle(RRBit *b){
  int total=0,p,k;
  for(p=0;p<3;p++) total+=gS.geom.ncode[p];
  /* Pass 1: qii==0 vs qii!=0 runs. */
  {
    int flag=!!gS.qiig[gS.geom.coded[0][0]];
    int i=0;
    rr_put(b,(unsigned)flag,1);
    while(i<total){
      int run=0;
      while(i<total && (!!gS.qiig[rr_global_coded(i)]==flag)){ run++; i++; }
      rr_put_sbrun(b,run);
      flag=!flag;
    }
  }
  /* Pass 2: distinguish qii 1 vs 2 among non-zero fragments. */
  {
    int i=0,first=-1;
    int flag;
    while(i<total){ if(gS.qiig[rr_global_coded(i)]!=0){first=i;break;} i++; }
    if(first<0)return;
    flag=gS.qiig[rr_global_coded(first)]-1;
    rr_put(b,(unsigned)flag,1);
    i=first;
    while(i<total){
      int run=0;
      while(i<total){
        int gf=rr_global_coded(i);
        int q=gS.qiig[gf];
        if(q!=0 && q-1==flag){ run++; i++; }
        else if(q==0){ i++; }
        else break;
      }
      if(run>0) rr_put_sbrun(b,run);
      flag=!flag;
    }
  }
}
/* Map a global coded-list position to its global fragment index. */
static int rr_global_coded(int pos){
  int p;
  for(p=0;p<3;p++){
    if(pos<gS.geom.ncode[p]) return gS.geom.coded[p][pos];
    pos-=gS.geom.ncode[p];
  }
  return -1;
}

/* Serialize the residual section from g_st plus per-plane DC stacks that
   the caller already populated into g_st[pli][0]. */
static unsigned char *rr_serialize_packet(int frame_type,size_t *out_n){
  RRBit b; size_t n; int z,p,i;
  rr_bit_init(&b);
  rr_write_frame_header(&b,frame_type);
  if(gS.nqis>=2) rr_write_qii_rle(&b);
  /* DC Huffman table selectors: luma table 0, chroma table 1. */
  rr_put(&b,0,4); rr_put(&b,1,4);
  for(p=0;p<3;p++)
    for(i=0;i<g_nst[p][0];i++)
      rr_tok(&b,p==0?0:1,g_st[p][0][i].tok,g_st[p][0][i].eb);
  /* AC Huffman base selectors; group offsets (+16/+32/+48/+64) are added
     by the decoder per zig-zag group. */
  rr_put(&b,0,4); rr_put(&b,1,4);
  for(z=1;z<64;z++){
    for(p=0;p<3;p++){
      int tab=rr_ac_table(p==0?0:1,z);
      for(i=0;i<g_nst[p][z];i++)
        rr_tok(&b,tab,g_st[p][z][i].tok,g_st[p][z][i].eb);
    }
  }
  n=rr_bit_bytes(&b);
  *out_n=n;
  return b.d;
}

/* Build a DC-only keyframe packet: every block has all AC zero, encoded
   as one long EOB run per plane at zig-zag position 1.  DC residuals use
   the deterministic pattern (all nonzero). */
static unsigned char *rr_build_dconly_keyframe(size_t *out_n){
  int p,k;
  rr_st_clear();
  for(p=0;p<3;p++){
    for(k=0;k<gS.geom.ncode[p];k++){
      int gf=gS.geom.coded[p][k];
      int fl=gf-gS.geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      gS.dcraw[p][fl]=raw;
      gS.refg[gf]=OC_FRAME_SELF;
      rr_st_add(p,0,rr_dc_token(raw),0);
    }
    rr_st_add(p,1,6,(unsigned)gS.geom.nf[p]); /* EOB run covering plane */
  }
  return rr_serialize_packet(OC_INTRA_FRAME,out_n);
}

/* Independent per-block tokenizer: turn the authored natural matrix into
   zig-zag events and place them in the coefficient-major stacks.  Uses
   only no-extra value tokens (+/-1,+/-2), SHORT_ZRL zero runs and EOB. */
static void rr_plan_block_ac(int p,int fl,int coded_pos){
  int z;
  (void)coded_pos;
  z=1;
  while(z<64){
    if(gS.ac[p][fl][RR_FZIG[z]]==0){
      int r=0;
      while(z+r<64 && gS.ac[p][fl][RR_FZIG[z+r]]==0) r++;
      if(z+r>=64){
        /* Tail is all zero: end the block with an EOB at this position. */
        rr_st_add(p,z,0,0); /* EOB1 (run of one block) */
        return;
      }
      /* r zeros followed by a nonzero at z+r.  Encode the run. */
      if(r<=8) rr_st_add(p,z,7,(unsigned)(r-1)); /* SHORT_ZRL, 3 extra bits */
      else    rr_st_add(p,z,8,(unsigned)(r-1)); /* ZRL, 6 extra bits */
      z+=r;
    }else{
      int q=(int)gS.ac[p][fl][RR_FZIG[z]];
      if(q==1) rr_st_add(p,z,9,0);
      else if(q==-1) rr_st_add(p,z,10,0);
      else if(q==2) rr_st_add(p,z,11,0);
      else if(q==-2) rr_st_add(p,z,12,0);
      else { printf("planner: unsupported q=%d at p=%d z=%d\n",q,p,z); exit(4); }
      z++;
      if(z<64){
        int tail=0,zz;
        for(zz=z;zz<64;zz++) if(gS.ac[p][fl][RR_FZIG[zz]]!=0){tail=1;break;}
        if(!tail){ rr_st_add(p,z,0,0); return; }
      }
    }
  }
}

/* Build a sparse-coefficient keyframe packet from gS.ac matrices and the
   optional per-fragment qii assignment. */
static unsigned char *rr_build_sparse_keyframe(size_t *out_n){
  int p,k;
  rr_st_clear();
  for(p=0;p<3;p++){
    for(k=0;k<gS.geom.ncode[p];k++){
      int gf=gS.geom.coded[p][k];
      int fl=gf-gS.geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      gS.dcraw[p][fl]=raw;
      gS.refg[gf]=OC_FRAME_SELF;
      rr_st_add(p,0,rr_dc_token(raw),0);
      rr_plan_block_ac(p,fl,k);
    }
  }
  return rr_serialize_packet(OC_INTRA_FRAME,out_n);
}

/* Build the hand-crafted INTER packet: all super-blocks fully coded,
   scheme-7 constant-length modes (0=NOMV/PREV or 1=INTRA/SELF), the
   CLC MV selector bit with no MV bytes for these modes, single QI, and
   DC-only AC (one long EOB run per plane).  Mode pattern is supplied
   per macro block in gS via refg already filled by the caller. */
static unsigned char *rr_build_hand_inter(size_t *out_n,int *mode_per_mb){
  RRBit b; size_t n;
  int nsbs=gS.geom.nsbs_plane[0]+gS.geom.nsbs_plane[1]+gS.geom.nsbs_plane[2];
  int mbi,p,k;
  rr_st_clear();
  /* Residual DC stacks + AC EOB spans. */
  for(p=0;p<3;p++){
    for(k=0;k<gS.geom.ncode[p];k++){
      int gf=gS.geom.coded[p][k];
      int fl=gf-gS.geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      gS.dcraw[p][fl]=raw;
      rr_st_add(p,0,rr_dc_token(raw),0);
    }
    rr_st_add(p,1,6,(unsigned)gS.geom.nf[p]);
  }
  rr_bit_init(&b);
  rr_write_frame_header(&b,OC_INTER_FRAME);
  /* Coded super-block flags: no partially coded SBs, all fully coded. */
  rr_put(&b,0,1); rr_put_sbrun(&b,nsbs);   /* partial flags: all 0 */
  rr_put(&b,1,1); rr_put_sbrun(&b,nsbs);   /* full flags: all 1 */
  /* Macro-block modes: scheme 7 = fixed 3-bit CLC tree. */
  rr_put(&b,7,3);
  for(mbi=0;mbi<gS.geom.nmbs;mbi++)
    rr_put(&b,(unsigned)mode_per_mb[mbi],3);
  /* Motion vector coding selector: 1 = CLC component tree; no MV data
     because every mode is NOMV(0) or INTRA(1). */
  rr_put(&b,1,1);
  /* nqis==1: block QI section emits nothing. */
  /* Residual section (same serialization as keyframe). */
  rr_put(&b,0,4); rr_put(&b,1,4);
  for(p=0;p<3;p++)
    for(k=0;k<g_nst[p][0];k++)
      rr_tok(&b,p==0?0:1,g_st[p][0][k].tok,g_st[p][0][k].eb);
  rr_put(&b,0,4); rr_put(&b,1,4);
  for(int z=1;z<64;z++){
    for(p=0;p<3;p++){
      int tab=rr_ac_table(p==0?0:1,z);
      for(k=0;k<g_nst[p][z];k++)
        rr_tok(&b,tab,g_st[p][z][k].tok,g_st[p][z][k].eb);
    }
  }
  n=rr_bit_bytes(&b);
  *out_n=n;
  return b.d;
}

/* ------------------------------------------------------------------ */
/* Decoder environment built from encoder-generated headers.           */
/* ------------------------------------------------------------------ */

typedef struct {
  th_info ei,pi;
  th_comment ec,pc;
  th_setup_info *setup;
  th_enc_ctx *enc;
  th_dec_ctx *dec;
  ogg_packet hdrs[3];
} RREnv;

static int rr_env_open(RREnv *e,int W,int H,int pf,int quality){
  int nh=0;
  memset(e,0,sizeof(*e));
  th_info_init(&e->ei); th_info_init(&e->pi);
  th_comment_init(&e->ec); th_comment_init(&e->pc);
  e->ei.frame_width=e->ei.pic_width=W;
  e->ei.frame_height=e->ei.pic_height=H;
  e->ei.pic_x=0; e->ei.pic_y=0;
  e->ei.fps_numerator=25; e->ei.fps_denominator=1;
  e->ei.aspect_numerator=1; e->ei.aspect_denominator=1;
  e->ei.pixel_fmt=(th_pixel_fmt)pf;
  e->ei.quality=(unsigned)quality;
  e->ei.keyframe_granule_shift=6;
  e->enc=th_encode_alloc(&e->ei);
  if(!e->enc)return 1;
  while(th_encode_flushheader(e->enc,&e->ec,&e->hdrs[nh])>0){
    int r=th_decode_headerin(&e->pi,&e->pc,&e->setup,&e->hdrs[nh]);
    if(r<=0)return 2;
    nh++;
    if(nh==3)break;
  }
  if(nh!=3)return 3;
  e->dec=th_decode_alloc(&e->pi,e->setup);
  if(!e->dec)return 4;
  th_setup_free(e->setup); e->setup=NULL;
  return 0;
}

static void rr_env_close(RREnv *e){
  if(e->dec)th_decode_free(e->dec);
  if(e->setup)th_setup_free(e->setup);
  if(e->enc)th_encode_free(e->enc);
  th_info_clear(&e->ei); th_info_clear(&e->pi);
  th_comment_clear(&e->ec); th_comment_clear(&e->pc);
}

static int rr_decode_bytes(RREnv *e,const unsigned char *bytes,size_t n){
  ogg_packet op;
  memset(&op,0,sizeof(op));
  op.packet=(unsigned char*)bytes; op.bytes=(long)n; op.packetno=100;
  return th_decode_packetin(e->dec,&op,NULL);
}

/* Encode one deterministic frame and feed all its packets to the dec. */
static int rr_encode_and_decode_frame(RREnv *e,int frame,
 unsigned char *y,unsigned char *u,unsigned char *v,int W,int H,int pf){
  th_ycbcr_buffer in;
  ogg_packet op;
  int r;
  in[0].width=W; in[0].height=H; in[0].stride=W; in[0].data=y;
  if(pf==TH_PF_444){
    in[1].width=W; in[1].height=H; in[1].stride=W; in[1].data=u;
    in[2].width=W; in[2].height=H; in[2].stride=W; in[2].data=v;
  }else{
    int cw=W>>1,ch=H>>1;
    in[1].width=cw; in[1].height=ch; in[1].stride=cw; in[1].data=u;
    in[2].width=cw; in[2].height=ch; in[2].stride=cw; in[2].data=v;
  }
  r=th_encode_ycbcr_in(e->enc,in);
  if(r<0)return r;
  while(th_encode_packetout(e->enc,0,&op)>0){
    r=th_decode_packetin(e->dec,&op,NULL);
    if(r<0)return r;
  }
  (void)frame;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Stripe callback watch                                               */
/* ------------------------------------------------------------------ */

typedef struct {
  th_dec_ctx *dec;
  int calls;
  int y0[16],y1[16];
  long ti[16][3][64];
  long eob[16][3][64];
  int pred[16][3][4];
} RRWatch;

static void rr_stripe_cb(void *ctx,th_ycbcr_buffer buf,int yf0,int yf1){
  RRWatch *w=(RRWatch*)ctx;
  int c=w->calls;
  int p,z,r;
  (void)buf;
  if(c>=16)return;
  w->y0[c]=yf0; w->y1[c]=yf1;
  for(p=0;p<3;p++){
    for(z=0;z<64;z++){
      w->ti[c][p][z]=(long)w->dec->pipe.ti[p][z];
      w->eob[c][p][z]=(long)w->dec->pipe.eob_runs[p][z];
    }
    for(r=0;r<4;r++) w->pred[c][p][r]=w->dec->pipe.pred_last[p][r];
  }
  w->calls++;
}

static void rr_watch_install(RREnv *e,RRWatch *w){
  th_stripe_callback cb;
  memset(w,0,sizeof(*w)); w->dec=e->dec;
  cb.ctx=w; cb.stripe_decoded=rr_stripe_cb;
  th_decode_ctl(e->dec,TH_DECCTL_SET_STRIPE_CB,&cb,sizeof(cb));
}

/* ------------------------------------------------------------------ */
/* Observation lookup + independent-vs-production verification         */
/* ------------------------------------------------------------------ */

static const struct robs_dc_rec *rr_dc_by_frag(const void *state,int frag){
  int i;
  for(i=0;i<oc_res_obs_dc_count();i++){
    const struct robs_dc_rec *d=oc_res_obs_dc_get(i);
    if(d->state==state && d->fragi==frag)return d;
  }
  return NULL;
}
static const struct robs_blk_rec *rr_blk_by_frag(const void *state,int frag){
  int i;
  for(i=0;i<oc_res_obs_blk_count();i++){
    const struct robs_blk_rec *b=oc_res_obs_blk_get(i);
    if(b->state==state && b->fragi==frag)return b;
  }
  return NULL;
}
static const struct robs_pix_rec *rr_pix_by_frag(const void *state,int frag){
  int i;
  for(i=0;i<oc_res_obs_pix_count();i++){
    const struct robs_pix_rec *p=oc_res_obs_pix_get(i);
    if(p->state==state && p->fragi==frag)return p;
  }
  return NULL;
}

/* Build the independent DC grids for the scene and run the model with the
   exact MCU chunk schedule.  Returns number of mismatches (0 = good). */
static int rr_verify_dc_model(RREnv *e,RRScene *s){
  static RCell grid[3][RR_MAXF];
  static int predmap[3][RR_MAXF];
  RHist hist[3];
  int p,stripe,bad=0;
  const void *state=&e->dec->state;
  memset(hist,0,sizeof(hist));
  for(p=0;p<3;p++){
    int fl;
    for(fl=0;fl<s->geom.nf[p];fl++){
      int gf=s->geom.froff[p]+fl;
      grid[p][fl].coded=1;
      grid[p][fl].ref=s->refg[gf];
      grid[p][fl].raw=s->dcraw[p][fl];
      grid[p][fl].dc=s->dcraw[p][fl];
    }
    /* The scheduler advances one luma-fragment-row stripe coordinate and
       shifts it per chroma plane inside rr_chunk_range(). */
    {
      int sf=0, step=rr_mcu_step(s->geom.pf);
      for(;;){
        int y0,y1;
        rr_chunk_range(&s->geom,p,sf,&y0,&y1);
        rr_dc_run_chunk(grid[p],s->geom.nh[p],s->geom.nv[p],y0,y1,
         &hist[p],predmap[p]);
        /* Compare the production records produced by this exact MCU call. */
        for(fl=0;fl<s->geom.nf[p];fl++){
          int y=fl/s->geom.nh[p];
          const struct robs_dc_rec *d;
          if(y<y0||y>=y1)continue;
          d=rr_dc_by_frag(state,s->geom.froff[p]+fl);
          if(!d){ printf("  missing DC obs p=%d frag=%d\n",p,s->geom.froff[p]+fl); bad++; continue; }
          if(d->raw!=grid[p][fl].raw){ rr_mismatch("dcraw",d->fragi,d->raw,grid[p][fl].raw); bad++; }
          if(d->after!=grid[p][fl].dc){ rr_mismatch("dc_after",d->fragi,d->after,grid[p][fl].dc); bad++; }
          if(d->pred!=predmap[p][fl]){ rr_mismatch("dc_pred",d->fragi,d->pred,predmap[p][fl]); bad++; }
        }
        /* The last record of this MCU plane call carries the post-chunk
           per-reference history snapshot. */
        {
          const struct robs_dc_rec *last=NULL; int i;
          for(i=0;i<oc_res_obs_dc_count();i++){
            const struct robs_dc_rec *d=oc_res_obs_dc_get(i);
            if(d->state==state && d->pli==p && d->mcu0==y0 && d->mcu1==y1) last=d;
          }
          if(last){
            int r;
            for(r=0;r<4;r++) if(last->last[r]!=hist[p].last[r]){
              printf("  MISMATCH pred_last p=%d mcu=%d-%d ref=%d got=%d exp=%d\n",
               p,y0,y1,r,last->last[r],hist[p].last[r]); bad++;
            }
          }
        }
        if(y1>=s->geom.nv[p])break;
        sf+=step;
      }
    }
  }
  return bad;
}

/* Verify recovered pre-transform natural-coordinate AC coefficients and
   the per-fragment QI selection against the authored matrices. */
static int rr_verify_coefficients(RREnv *e,RRScene *s){
  const void *state=&e->dec->state;
  int p,k,bad=0,checked=0;
  for(p=0;p<3;p++){
    for(k=0;k<s->geom.ncode[p];k++){
      int gf=s->geom.coded[p][k];
      int fl=gf-s->geom.froff[p];
      const struct robs_blk_rec *b=rr_blk_by_frag(state,gf);
      int observed[64]; int i;
      memset(observed,0,sizeof(observed));
      if(!b){ printf("  missing block obs frag=%d\n",gf); bad++; continue; }
      if(b->qii!=s->qiig[gf]){
        printf("  MISMATCH qii frag=%d got=%d exp=%d\n",gf,b->qii,s->qiig[gf]); bad++;
      }
      for(i=0;i<b->nac;i++){
        int ci=b->ac[i].ci;
        if(ci>=1&&ci<64&&b->ac[i].val!=0) observed[ci]=(int)b->ac[i].val;
      }
      /* Every authored nonzero coefficient must come back exactly, using
         the fragment's qii-selected AC dequant table. */
      for(int ci=1;ci<64;ci++){
        int q=(int)s->ac[p][fl][ci];
        if(q==0)continue;
        int z=RR_IZIG[ci];
        int qi=e->dec->state.qis[b->qii];
        int scale=e->dec->state.dequant_tables[qi][p][0][z];
        int expected=(int16_t)(q*scale);
        checked++;
        if(observed[ci]!=expected){
          printf("  MISMATCH AC p=%d frag=%d ci=%d z=%d q=%d qii=%d qi=%d scale=%d got=%d exp=%d\n",
           p,gf,ci,z,q,b->qii,qi,scale,observed[ci],expected);
          bad++;
        }
      }
      /* No extra nonzero coefficient may appear. */
      for(int ci=1;ci<64;ci++){
        int q=(int)s->ac[p][fl][ci];
        if(q!=0)continue;
        if(observed[ci]!=0){
          printf("  EXTRA AC p=%d frag=%d ci=%d got=%d\n",p,gf,ci,observed[ci]); bad++;
        }
      }
    }
  }
  if(checked<1) printf("  WARNING: no AC coefficient checked\n");
  return bad;
}

/* Recompute the independent final DC level for one plane cell by running
   the causal model over the whole plane with the scene's ref/raw data. */
static int rr_model_d(RRScene *s,int p,int fl);

/* Exact pixel check for DC-only blocks: hand integer DC scaling, optional
   reference addition and saturation, compared with pre-filter pixels. */
static int rr_verify_dconly_pixels(RREnv *e,RRScene *s){
  const void *state=&e->dec->state;
  int p,fl,bad=0,nblk=0;
  for(p=0;p<3;p++){
    for(fl=0;fl<s->geom.nf[p];fl++){
      int gf=s->geom.froff[p]+fl;
      const struct robs_blk_rec *b=rr_blk_by_frag(state,gf);
      const struct robs_pix_rec *px=rr_pix_by_frag(state,gf);
      int D,dcq,pval,i;
      if(!b||!px){ printf("  missing pixel/block obs frag=%d\n",gf); bad++; continue; }
      if(b->last_zzi>=2)continue; /* only DC-only special path */
      /* Independent model D (the DC comparison already validated the
         production records against the same causal model). */
      D=rr_model_d(s,p,fl);
      dcq=b->dcq;
      pval=(D*(int)dcq+15)>>5;
      nblk++;
      for(i=0;i<64;i++){
        int exp;
        if(px->inter==0){
          exp=pval+128;
        }else if(px->inter==1){
          exp=pval+(int)px->src[i];
        }else{
          exp=pval+((int)px->src[i]+(int)px->src2[i])>>1;
        }
        if(exp<0)exp=0; if(exp>255)exp=255;
        if((int)px->dst[i]!=exp){
          if(bad<12)printf("  PIXEL MISMATCH p=%d frag=%d i=%d got=%d exp=%d kind=%d D=%d dcq=%d\n",
           p,gf,i,px->dst[i],exp,px->inter,D,dcq);
          bad++;
        }
      }
    }
  }
  printf("  dc-only pixel blocks checked=%d mismatches=%d\n",nblk,bad);
  return bad;
}

/* Recompute the independent final DC level for one plane cell by running
   the causal model over the whole plane with the scene's ref/raw data. */
static int rr_model_d(RRScene *s,int p,int fl){
  static RCell g[RR_MAXF];
  RHist h; int y,x,target;
  memset(&h,0,sizeof(h));
  for(int f=0;f<s->geom.nf[p];f++){
    int gf=s->geom.froff[p]+f;
    g[f].coded=1; g[f].ref=s->refg[gf]; g[f].raw=s->dcraw[p][f]; g[f].dc=s->dcraw[p][f];
  }
  target=fl;
  for(y=0;y<s->geom.nv[p];y++)for(x=0;x<s->geom.nh[p];x++){
    int f=y*s->geom.nh[p]+x;
    int pred;
    rr_dc_predict(g,s->geom.nh[p],s->geom.nv[p],x,y,g[f].ref,&h,&pred);
    g[f].dc=rr_s16(g[f].raw+pred);
    h.last[g[f].ref]=g[f].dc;
    if(f==target)return g[f].dc;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Case 1: dc_neighbors / dc_weight_rules                             */
/* ------------------------------------------------------------------ */

static int case_dc_weight_rules(void){
  enum{W=11,H=7};
  static oc_fragment frags[W*H];
  static oc_dec_ctx dec;
  static oc_dec_pipeline_state pipe;
  RCell g[W*H];
  RHist h;
  int y,x,chunk,bad=0;
  rr_izig_init();
  oc_res_obs_reset();
  memset(frags,0,sizeof(frags)); memset(&dec,0,sizeof(dec)); memset(&pipe,0,sizeof(pipe));
  memset(g,0,sizeof(g)); memset(&h,0,sizeof(h));
  dec.state.fplanes[0].nhfrags=W;
  dec.state.fplanes[0].nvfrags=H;
  dec.state.fplanes[0].froffset=0;
  dec.state.frags=frags;

  /* Deterministic authored grid: every cell coded; refs cycle through
     GOLD/PREV/SELF so every availability mask is exercised; raw values
     include negatives and large magnitudes to drive the >128 fallback. */
  for(y=0;y<H;y++)for(x=0;x<W;x++){
    int i=y*W+x;
    int ref=(x+2*y)%3;            /* 0,1,2 */
    int raw=((x*13+y*7)%21)-10;  /* -10..10 */
    if((x==4&&y==3)) raw=200;    /* force big predictor/fallback paths */
    if((x==5&&y==3)) raw=-190;
    if((x==6&&y==3)) raw=170;
    g[i].coded=1; g[i].ref=ref; g[i].raw=raw; g[i].dc=raw;
    frags[i].coded=1; frags[i].refi=(unsigned)ref; frags[i].dc=(signed short)raw;
  }
  /* Explicit negative-division probe: craft a small isolated check via
     the model itself (C truncation toward zero is the spec rule). */
  TASK_CHECK(rr_dc_predict(g,W,H,0,0,2,&h,NULL)==0); /* top-left: no neighbors, hist 0 */

  /* Split the frame into several legal MCU-plane calls (2 rows each). */
  for(chunk=0;chunk<H;chunk+=2){
    int y0=chunk, y1=chunk+2<H?chunk+2:H;
    int p,r,i;
    pipe.fragy0[0]=y0; pipe.fragy_end[0]=y1;
    oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
    rr_dc_run_chunk(g,W,H,y0,y1,&h,NULL);
    for(i=0;i<W*H;i++){
      if(frags[i].dc!=g[i].dc){
        rr_mismatch("whitebox_dc",i,frags[i].dc,g[i].dc); bad++;
      }
    }
    for(r=0;r<4;r++){
      if(pipe.pred_last[0][r]!=h.last[r]){
        printf("  MISMATCH whitebox pred_last ref=%d call=%d got=%d exp=%d\n",
         r,chunk,pipe.pred_last[0][r],h.last[r]); bad++;
      }
    }
    TASK_CHECK(bad==0);
  }
  /* Hand-pinned semantics: C truncation towards zero for a negative odd
     average.  Target (x=1,y=1) in a 4-wide, 2-tall grid; its L neighbor
     (index y*W+x = 1*4+0 = 4) is -3 and its U neighbor (index 0*4+1 = 1)
     is 0, both ref 1 -> mask L+U (row 5): pred=(-3+0)/2.  Under C99
     truncation towards zero this is -1 (a floor division would give -2). */
  {
    RCell tg[8]; RHist th; int pred;
    memset(tg,0,sizeof(tg)); memset(&th,0,sizeof(th));
    tg[4].coded=1; tg[4].ref=1; tg[4].dc=-3;   /* L  */
    tg[1].coded=1; tg[1].ref=1; tg[1].dc=0;     /* U  */
    pred=rr_dc_predict(tg,4,2,1,1,1,&th,NULL);
    TASK_CHECK(pred==-1);
  }
  /* Hand-pinned fallback order for mask 15 (all four same-ref neighbors,
     weights 29,-26,29,0 /32): the out-of-range checks run p2 (U), then
     p0 (L), then p1 (UL), each an else-if. */
  {
    RCell tg[16]; RHist th; int pred;
    memset(tg,0,sizeof(tg)); memset(&th,0,sizeof(th));
    /* target (2,2) in a 5-wide grid: L=(1,2) idx 11=p0; UL=(1,1) idx 6=p1;
       U=(2,1) idx 7=p2; UR=(3,1) idx 8=p3. */
    tg[8 ].coded=1; tg[8 ].ref=2; tg[8 ].dc=0;
    /* (a) No fallback: p0=10,p1=0,p2=0 -> (29*10)/32=9, all distances <=128. */
    tg[11].coded=1; tg[11].ref=2; tg[11].dc=10;
    tg[6 ].coded=1; tg[6 ].ref=2; tg[6 ].dc=0;
    tg[7 ].coded=1; tg[7 ].ref=2; tg[7 ].dc=0;
    pred=rr_dc_predict(tg,5,3,2,2,2,&th,NULL);
    TASK_CHECK(pred==9);
    /* (b) p2 out of range first: p0=200,p2=200,p1=0 -> weighted 362;
       |362-p2|=162>128 -> predictor becomes p2=200. */
    tg[11].dc=200; tg[7].dc=200;
    pred=rr_dc_predict(tg,5,3,2,2,2,&th,NULL);
    TASK_CHECK(pred==200);
    /* (c) Reach the p1 branch: p0=p2=200,p1=300 -> weighted
       (29*400-26*300)/32 = 3800/32 = 118 (trunc); |118-p2|=|118-p0|=82
       are within 128, while |118-p1|=182 > 128 -> predictor becomes p1=300. */
    tg[11].dc=200; tg[7].dc=200; tg[6].dc=300;
    pred=rr_dc_predict(tg,5,3,2,2,2,&th,NULL);
    TASK_CHECK(pred==300);
  }
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 2: dc_neighbors / uncoded fragments + empty strip preservation */
/* ------------------------------------------------------------------ */

static int case_dc_uncoded_empty(void){
  enum{W=8,H=8};
  static oc_fragment frags[W*H];
  static oc_dec_ctx dec;
  static oc_dec_pipeline_state pipe;
  RCell g[W*H]; RHist h;
  int y,x,bad=0;
  oc_res_obs_reset();
  memset(frags,0,sizeof(frags)); memset(&dec,0,sizeof(dec)); memset(&pipe,0,sizeof(pipe));
  memset(g,0,sizeof(g)); memset(&h,0,sizeof(h));
  dec.state.fplanes[0].nhfrags=W; dec.state.fplanes[0].nvfrags=H;
  dec.state.fplanes[0].froffset=0; dec.state.frags=frags;

  for(y=0;y<H;y++)for(x=0;x<W;x++){
    int i=y*W+x;
    int coded=1, ref=(x+y)%3;
    /* Uncoded gaps: a whole strip row 4, plus scattered cells.  Real
       decoder state tags uncoded fragments with OC_FRAME_NONE so their
       reference identity can never match a coded neighbor's ref. */
    if(y==4 || (x==2&&y==2) || (x==5&&y==5) || (x==0&&y==6)) coded=0;
    g[i].coded=coded; g[i].ref=ref;
    g[i].raw=((x*5+y*11)%17)-8; g[i].dc=g[i].raw;
    frags[i].coded=(unsigned)coded;
    frags[i].refi=(unsigned)(coded?ref:OC_FRAME_NONE);
    frags[i].dc=(signed short)g[i].raw;
  }
  /* Compare production vs model only over the row range just rebuilt. */
  #define RR_WB_COMPARE_ROWS(yA,yB) do{ \
    int yy,xx; \
    for(yy=(yA);yy<(yB);yy++)for(xx=0;xx<W;xx++){ int ii=yy*W+xx; \
      if(frags[ii].dc!=g[ii].dc){rr_mismatch("u_dc",ii,frags[ii].dc,g[ii].dc);bad++;} } \
  }while(0)
  /* First MCU call: rows 0..3. */
  pipe.fragy0[0]=0; pipe.fragy_end[0]=4;
  oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
  rr_dc_run_chunk(g,W,H,0,4,&h,NULL);
  RR_WB_COMPARE_ROWS(0,4);
  {
    int snap[4]; int r;
    for(r=0;r<4;r++)snap[r]=pipe.pred_last[0][r];
    /* Empty strip row 4 (all uncoded): must not touch history. */
    pipe.fragy0[0]=4; pipe.fragy_end[0]=5;
    oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
    rr_dc_run_chunk(g,W,H,4,5,&h,NULL);
    RR_WB_COMPARE_ROWS(4,5);
    for(r=0;r<4;r++) TASK_CHECK(pipe.pred_last[0][r]==snap[r]);
  }
  /* Continue rows 5..7; history from before the empty strip must survive. */
  pipe.fragy0[0]=5; pipe.fragy_end[0]=8;
  oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
  rr_dc_run_chunk(g,W,H,5,8,&h,NULL);
  RR_WB_COMPARE_ROWS(5,8);
  for(int r=0;r<4;r++) TASK_CHECK(pipe.pred_last[0][r]==h.last[r]);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 3: dc_neighbors / plane + reference isolation and new frame    */
/* ------------------------------------------------------------------ */

static int case_dc_plane_ref_reset(void){
  enum{W0=6,H0=6,W1=5,H1=5};
  static oc_fragment frags[W0*H0+W1*H1];
  static oc_dec_ctx dec;
  static oc_dec_pipeline_state pipe;
  RCell g0[W0*H0], g1[W1*H1];
  RHist h0,h1;
  int bad=0,r,i;
  oc_res_obs_reset();
  memset(frags,0,sizeof(frags)); memset(&dec,0,sizeof(dec)); memset(&pipe,0,sizeof(pipe));
  memset(g0,0,sizeof(g0)); memset(g1,0,sizeof(g1)); memset(&h0,0,sizeof(h0)); memset(&h1,0,sizeof(h1));
  dec.state.fplanes[0].nhfrags=W0; dec.state.fplanes[0].nvfrags=H0; dec.state.fplanes[0].froffset=0;
  dec.state.fplanes[1].nhfrags=W1; dec.state.fplanes[1].nvfrags=H1; dec.state.fplanes[1].froffset=W0*H0;
  dec.state.frags=frags;
  for(int y=0;y<H0;y++)for(int x=0;x<W0;x++){
    int i=y*W0+x,ref=(x*2+y)%3;
    g0[i].coded=1;g0[i].ref=ref;g0[i].raw=((x+y*3)%13)-6;g0[i].dc=g0[i].raw;
    frags[i].coded=1;frags[i].refi=(unsigned)ref;frags[i].dc=(signed short)g0[i].raw;
  }
  for(int y=0;y<H1;y++)for(int x=0;x<W1;x++){
    int i=y*W1+x,gi=W0*H0+i,ref=(x+y)%3;
    g1[i].coded=1;g1[i].ref=ref;g1[i].raw=((x*4+y)%11)-5;g1[i].dc=g1[i].raw;
    frags[gi].coded=1;frags[gi].refi=(unsigned)ref;frags[gi].dc=(signed short)g1[i].raw;
  }
  /* Run plane 0 then plane 1 as separate MCU-plane calls. */
  pipe.fragy0[0]=0;pipe.fragy_end[0]=H0;
  oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
  rr_dc_run_chunk(g0,W0,H0,0,H0,&h0,NULL);
  pipe.fragy0[1]=0;pipe.fragy_end[1]=H1;
  oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,1);
  rr_dc_run_chunk(g1,W1,H1,0,H1,&h1,NULL);
  for(i=0;i<W0*H0;i++) if(frags[i].dc!=g0[i].dc){rr_mismatch("p0",i,frags[i].dc,g0[i].dc);bad++;}
  for(i=0;i<W1*H1;i++) if(frags[W0*H0+i].dc!=g1[i].dc){rr_mismatch("p1",i,frags[W0*H0+i].dc,g1[i].dc);bad++;}
  /* Plane histories must not cross. */
  for(r=0;r<4;r++) TASK_CHECK(pipe.pred_last[0][r]==h0.last[r]);
  for(r=0;r<4;r++) TASK_CHECK(pipe.pred_last[1][r]==h1.last[r]);
  /* Simulate a new frame: pipeline_init zeroes pred_last; packet parse
     reloads raw DC values.  Re-run plane 0 and compare to a fresh model. */
  memset(pipe.pred_last,0,sizeof(pipe.pred_last));
  memset(&h0,0,sizeof(h0));
  for(i=0;i<W0*H0;i++){ g0[i].dc=g0[i].raw; frags[i].dc=(signed short)g0[i].raw; }
  pipe.fragy0[0]=0;pipe.fragy_end[0]=H0;
  oc_dec_dc_unpredict_mcu_plane_c(&dec,&pipe,0);
  rr_dc_run_chunk(g0,W0,H0,0,H0,&h0,NULL);
  for(i=0;i<W0*H0;i++) if(frags[i].dc!=g0[i].dc){rr_mismatch("reset",i,frags[i].dc,g0[i].dc);bad++;}
  for(r=0;r<4;r++) TASK_CHECK(pipe.pred_last[0][r]==h0.last[r]);
  /* Plane 1 history from the previous "frame" must not leak into plane 0
     storage (separate pred_last rows); and the fresh plane-0 run started
     from zero despite plane-1's earlier values. */
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 4: stripe_state / MCU schedule geometry for 4:2:0 and 4:4:4     */
/* ------------------------------------------------------------------ */

static int case_stripe_schedule(void){
  struct { int W,H,pf; const char *tag; int expect_calls; } cfgs[2]={
    {64,192,TH_PF_420,"420-64x192",3},
    {64, 96,TH_PF_444,"444-64x96",3}
  };
  int c,bad=0;
  rr_izig_init();
  for(c=0;c<2;c++){
    RREnv e; RRWatch w; size_t n; unsigned char *pkt;
    RRScene *s=&gS;
    int st,pl;
    memset(s,0,sizeof(*s));
    rr_geom_init(&s->geom,cfgs[c].W,cfgs[c].H,cfgs[c].pf);
    s->qis[0]=30; s->nqis=1;
    oc_res_obs_reset();
    TASK_CHECK(rr_env_open(&e,cfgs[c].W,cfgs[c].H,cfgs[c].pf,32)==0);
    rr_watch_install(&e,&w);
    pkt=rr_build_dconly_keyframe(&n);
    TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
    free(pkt);
    TASK_CHECK(w.calls==cfgs[c].expect_calls);
    printf("  %s stripe callbacks=%d\n",cfgs[c].tag,w.calls);
    /* Verify the observed MCU marker ranges match the scheduler. */
    for(pl=0;pl<3;pl++){
      int sf=0, step=rr_mcu_step(cfgs[c].pf);
      for(;;){
        int y0,y1,found=0,i;
        rr_chunk_range(&s->geom,pl,sf,&y0,&y1);
        for(i=0;i<oc_res_obs_dc_count();i++){
          const struct robs_dc_rec *d=oc_res_obs_dc_get(i);
          if(d->state==&e.dec->state && d->pli==pl && d->mcu0==y0 && d->mcu1==y1){found=1;break;}
        }
        if(!found){printf("  missing MCU marker p=%d y=%d-%d\n",pl,y0,y1);bad++;}
        if(y1>=s->geom.nv[pl])break;
        sf+=step;
      }
    }
    /* All EOB run counters must be drained after the frame. */
    for(pl=0;pl<3;pl++)for(int z=0;z<64;z++)
      TASK_CHECK(e.dec->pipe.eob_runs[pl][z]==0);
    TASK_CHECK(oc_res_obs_overflow()==0);
    rr_env_close(&e);
  }
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 5: stripe_state / causal DC history checkpoints per MCU        */
/* ------------------------------------------------------------------ */

static int case_stripe_history(void){
  RREnv e; size_t n; unsigned char *pkt; int bad;
  RRScene *s=&gS;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,96,TH_PF_444);
  s->qis[0]=28; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,96,TH_PF_444,32)==0);
  pkt=rr_build_dconly_keyframe(&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  bad=rr_verify_dc_model(&e,s);
  /* Every fragment must have an observation. */
  TASK_CHECK(oc_res_obs_dc_count()==s->geom.nf[0]+s->geom.nf[1]+s->geom.nf[2]);
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 6: token_runs / EOB spans across blocks, MCU and plane         */
/* ------------------------------------------------------------------ */

static int case_token_eob_spans(void){
  RREnv e; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int p,k,bad=0;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,96,TH_PF_444);   /* 96 frags/plane, 3 MCU rows */
  s->qis[0]=30; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,96,TH_PF_444,32)==0);

  rr_st_clear();
  /* DC stacks: distinct nonzero raw pattern in coded order. */
  for(p=0;p<3;p++)for(k=0;k<s->geom.ncode[p];k++){
    int gf=s->geom.coded[p][k], fl=gf-s->geom.froff[p];
    int raw=rr_raw_pattern(fl,p);
    s->dcraw[p][fl]=raw; s->refg[gf]=OC_FRAME_SELF;
    rr_st_add(p,0,rr_dc_token(raw),0);
  }
  /* Plane 0 (Y), stack z=1: 28 blocks carry a +1 at zig position 1,
     then ONE long EOB run (token 6, count 68) covering coded positions
     28..95.  The run starts inside MCU chunk 0 (coded positions 0..31)
     and crosses the MCU boundary at 32 (and 64).  The 28 value blocks
     each end with EOB1 at zig position 2 (stack z=2). */
  for(k=0;k<28;k++){ rr_st_add(0,1,9,0); rr_st_add(0,2,0,0); }
  rr_st_add(0,1,6,68);
  /* Plane 1 (Cb): 88 blocks carry +1 at z=1 with EOB1 at z=2, then an
     EOB run of 8 covers coded positions 88..95. */
  for(k=0;k<88;k++){ rr_st_add(1,1,9,0); rr_st_add(1,2,0,0); }
  rr_st_add(1,1,6,8);
  /* Plane 2 (Cr): one EOB run for all 96 blocks. */
  rr_st_add(2,1,6,96);

  pkt=rr_serialize_packet(OC_INTRA_FRAME,&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  /* Build the authored AC facts the packet implies. */
  for(k=0;k<28;k++){ int gf=s->geom.coded[0][k]; int fl=gf; s->ac[0][fl][RR_FZIG[1]]=1; }
  for(k=0;k<88;k++){ int gf=s->geom.coded[1][k]; int fl=gf-s->geom.froff[1]; s->ac[1][fl][RR_FZIG[1]]=1; }
  bad+=rr_verify_dc_model(&e,s);
  bad+=rr_verify_coefficients(&e,s);
  TASK_CHECK(oc_res_obs_overflow()==0);
  rr_env_close(&e);

  /* Second stream: explicit cross-plane EOB carry at stack z=1.
     Plane 0 emits 90 ONE events then an EOB6 count = 6 (Y tail) + 8
     (carried into Cb head).  Plane 1 therefore has 8 carried blocks and
     its stack list starts with 88 ONE events for coded positions 8..95.
     The carried run also crosses Y MCU boundaries (start at coded pos 90,
     which is in MCU chunk 2 positions 64..95). */
  {
    RREnv e2; RRScene *s2=&gS;
    memset(s2,0,sizeof(*s2));
    rr_geom_init(&s2->geom,64,96,TH_PF_444);
    s2->qis[0]=30; s2->nqis=1;
    oc_res_obs_reset();
    TASK_CHECK(rr_env_open(&e2,64,96,TH_PF_444,32)==0);
    rr_st_clear();
    for(p=0;p<3;p++)for(k=0;k<s2->geom.ncode[p];k++){
      int gf=s2->geom.coded[p][k], fl=gf-s2->geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      s2->dcraw[p][fl]=raw; s2->refg[gf]=OC_FRAME_SELF;
      rr_st_add(p,0,rr_dc_token(raw),0);
    }
    for(k=0;k<90;k++){ rr_st_add(0,1,9,0); rr_st_add(0,2,0,0); }
    rr_st_add(0,1,6,14);   /* 6 remaining Y + 8 carried Cb */
    for(k=0;k<88;k++){ rr_st_add(1,1,9,0); rr_st_add(1,2,0,0); } /* Cb coded pos 8..95 */
    rr_st_add(2,1,6,96);
    pkt=rr_serialize_packet(OC_INTRA_FRAME,&n);
    int r2=rr_decode_bytes(&e2,pkt,n);
    TASK_CHECK(r2==0);
    free(pkt);
    for(k=0;k<90;k++){ int gf=s2->geom.coded[0][k]; s2->ac[0][gf][RR_FZIG[1]]=1; }
    for(k=0;k<88;k++){ int gf=s2->geom.coded[1][8+k]; int fl=gf-s2->geom.froff[1]; s2->ac[1][fl][RR_FZIG[1]]=1; }
    int b2=rr_verify_dc_model(&e2,s2)+rr_verify_coefficients(&e2,s2);
    /* The 8 carried Cb blocks must be observed as DC-only (no AC events). */
    for(k=0;k<8;k++){
      int gf=s2->geom.coded[1][k];
      const struct robs_blk_rec *b=rr_blk_by_frag(&e2.dec->state,gf);
      TASK_CHECK(b!=NULL && b->last_zzi<2);
    }
    TASK_CHECK(b2==0);
    TASK_CHECK(oc_res_obs_overflow()==0);
    rr_env_close(&e2);
    bad+=b2;
  }
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 7: token_runs / zig-zag sparse events, zero run then nonzero,  */
/* negative coefficients, consecutive workspace reuse.                 */
/* ------------------------------------------------------------------ */

static int case_token_zigzag_sparse(void){
  RREnv e; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int p,k,bad=0;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,64,TH_PF_444);   /* 64 frags/plane, 2 MCU rows */
  s->qis[0]=24; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,64,TH_PF_444,32)==0);

  /* Author a variety of sparse matrices across all four Huffman groups.
     Patterns differ per fragment so stale workspace reuse cannot hide
     a missing/duplicated token. */
  for(p=0;p<3;p++){
    for(k=0;k<s->geom.ncode[p];k++){
      int gf=s->geom.coded[p][k];
      int fl=gf-s->geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      s->dcraw[p][fl]=raw; s->refg[gf]=OC_FRAME_SELF;
      /* Place coefficients at zig positions spanning groups; natural
         coordinates are filled through RR_FZIG. */
      int zpos[8]={1,3,5,6,14,15,27,28};
      int qi;
      for(qi=0;qi<8;qi++){
        int z=zpos[qi];
        if((k+qi+p)%3==0) continue;                 /* sparse */
        int q=((k+qi+p)%4==0)?-2:(((k+qi)%2)?1:-1); /* includes negatives */
        s->ac[p][fl][RR_FZIG[z]]=(int16_t)q;
      }
      /* A long zero run followed by a nonzero at high zig position for
         the first few blocks (exercises SHORT_ZRL/ZRL placement). */
      if(k<4 && p==0){
        memset(s->ac[p][fl],0,sizeof(s->ac[p][fl]));
        s->ac[p][fl][RR_FZIG[63]]=(k%2)?-1:2;      /* 62 zeros then value */
      }
    }
  }
  pkt=rr_build_sparse_keyframe(&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_coefficients(&e,s);
  TASK_CHECK(oc_res_obs_overflow()==0);
  /* Token consumption must finish with all EOB counters drained and the
     per-stack token pointers advanced past their initial offsets. */
  for(p=0;p<3;p++)for(int z=1;z<64;z++){
    TASK_CHECK(e.dec->pipe.eob_runs[p][z]==0);
    TASK_CHECK(e.dec->pipe.ti[p][z]>=e.dec->ti0[p][z]);
  }
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 8: coefficients / real multi-QI (DC uses qis[0], AC uses qii)  */
/* ------------------------------------------------------------------ */

static int rr_global_coded_at(int pos,RRScene *s);

static int case_coefficient_multiqi(void){
  RREnv e; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int total,p,k,bad=0;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,96,TH_PF_420);   /* Y 192, C 48 each */
  s->qis[0]=12; s->qis[1]=34; s->qis[2]=56; s->nqis=3;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,96,TH_PF_420,40)==0);

  total=s->geom.nf[0]+s->geom.nf[1]+s->geom.nf[2];
  /* Assign qii over the global coded list with long runs so both RLE
     passes are exercised: groups of 17/13/... fragments cycling 0,1,2. */
  {
    int pos=0;
    while(pos<total){
      int q=(pos/17)%3;
      int run=17-(pos%17);
      if(pos+run>total)run=total-pos;
      for(int i=0;i<run;i++){
        int gf=rr_global_coded_at(pos+i,s);
        s->qiig[gf]=q;
      }
      pos+=run;
    }
  }
  for(p=0;p<3;p++){
    for(k=0;k<s->geom.ncode[p];k++){
      int gf=s->geom.coded[p][k];
      int fl=gf-s->geom.froff[p];
      int raw=rr_raw_pattern(fl,p);
      s->dcraw[p][fl]=raw; s->refg[gf]=OC_FRAME_SELF;
      /* Sparse AC at positions in every quant group, small levels. */
      int zs[6]={1,6,15,28,40,63};
      for(int zi=0;zi<6;zi++){
        int z=zs[zi];
        if((k+zi+p)%2) continue;
        s->ac[p][fl][RR_FZIG[z]]=(int16_t)(((k+zi)%3==0)?-2:1);
      }
    }
  }
  pkt=rr_build_sparse_keyframe(&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_coefficients(&e,s);
  /* The three QI scales must be genuinely different for AC, while every
     block's DC quant scale is the qis[0] table entry. */
  {
    int qi0=s->qis[0],qi1=s->qis[1],qi2=s->qis[2];
    int sc0=e.dec->state.dequant_tables[qi0][0][0][RR_IZIG[RR_FZIG[5]]];
    int sc1=e.dec->state.dequant_tables[qi1][0][0][RR_IZIG[RR_FZIG[5]]];
    int sc2=e.dec->state.dequant_tables[qi2][0][0][RR_IZIG[RR_FZIG[5]]];
    TASK_CHECK(sc0!=sc1 && sc1!=sc2);
    for(k=0;k<s->geom.nf[0]+s->geom.nf[1]+s->geom.nf[2];k++){
      /* find global frag k in plane order */
      int p2=0, fl=k;
      while(fl>=s->geom.nf[p2]){ fl-=s->geom.nf[p2]; p2++; }
      int gf=s->geom.froff[p2]+fl;
      const struct robs_blk_rec *b=rr_blk_by_frag(&e.dec->state,gf);
      TASK_CHECK(b!=NULL && b->dcq==e.dec->state.dequant_tables[qi0][p2][0][0]);
    }
  }
  TASK_CHECK(oc_res_obs_overflow()==0);
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* global coded position -> frag for a scene (helper for qii setup) */
static int rr_global_coded_at(int pos,RRScene *s){
  int p;
  for(p=0;p<3;p++){
    if(pos<s->geom.ncode[p])return s->geom.coded[p][pos];
    pos-=s->geom.ncode[p];
  }
  return -1;
}

/* ------------------------------------------------------------------ */
/* Case 9: coefficients / DC-only integer scale + exact pixels         */
/* ------------------------------------------------------------------ */

static int case_coefficient_dconly_pixels(void){
  RREnv e; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int bad;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,64,TH_PF_420);   /* Y 64, C 16 each */
  s->qis[0]=22; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,64,TH_PF_420,30)==0);
  pkt=rr_build_dconly_keyframe(&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_dconly_pixels(&e,s);
  /* Explicit hand calculation for the first luma fragment: its model D
     is the top-left DC residual (raw pattern at fl=0,p=0 = 1). */
  {
    const struct robs_blk_rec *b=rr_blk_by_frag(&e.dec->state,0);
    int dcq=b?b->dcq:0;
    int pval=(1*dcq+15)>>5;
    const struct robs_pix_rec *px=rr_pix_by_frag(&e.dec->state,0);
    TASK_CHECK(b!=NULL && px!=NULL);
    TASK_CHECK(pval>=0 && pval<=255);
    for(int i=0;i<64;i++) TASK_CHECK(px->dst[i]==(unsigned char)(pval+128));
    printf("  hand DC-only frag0: D=1 dcq=%d p=%d pixel=%d\n",dcq,pval,pval+128);
  }
  TASK_CHECK(oc_res_obs_overflow()==0);
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 10: packet_pipeline / 4:2:0 directed stream through public entry */
/* ------------------------------------------------------------------ */

static int case_pipeline_420(void){
  RREnv e; RRWatch w; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int bad;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,192,TH_PF_420);
  s->qis[0]=26; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,192,TH_PF_420,36)==0);
  rr_watch_install(&e,&w);
  /* Rich sparse stream (multi-MCU luma + chroma schedules). */
  for(int p=0;p<3;p++)for(int k=0;k<s->geom.ncode[p];k++){
    int gf=s->geom.coded[p][k], fl=gf-s->geom.froff[p];
    int raw=rr_raw_pattern(fl,p);
    s->dcraw[p][fl]=raw; s->refg[gf]=OC_FRAME_SELF;
    int zs[5]={1,7,16,30,60};
    for(int zi=0;zi<5;zi++){
      int z=zs[zi];
      if((k+zi+p)%2)continue;
      s->ac[p][fl][RR_FZIG[z]]=(int16_t)(((k+zi)%2)?1:-1);
    }
  }
  pkt=rr_build_sparse_keyframe(&n);
  int r=rr_decode_bytes(&e,pkt,n);
  TASK_CHECK(r==0);
  free(pkt);
  TASK_CHECK(w.calls>=3);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_coefficients(&e,s);
  TASK_CHECK(oc_res_obs_overflow()==0);
  /* Public output buffer must be available with the right geometry. */
  {
    th_ycbcr_buffer out;
    TASK_CHECK(th_decode_ycbcr_out(e.dec,out)==0);
    TASK_CHECK(out[0].width==64 && out[0].height==192);
    TASK_CHECK(out[1].width==32 && out[1].height==96);
  }
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 11: packet_pipeline / 4:4:4 directed stream + stripe callback  */
/* ------------------------------------------------------------------ */

static int case_pipeline_444(void){
  RREnv e; RRWatch w; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  int bad;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,64,96,TH_PF_444);
  s->qis[0]=20; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,64,96,TH_PF_444,30)==0);
  rr_watch_install(&e,&w);
  pkt=rr_build_dconly_keyframe(&n);
  TASK_CHECK(rr_decode_bytes(&e,pkt,n)==0);
  free(pkt);
  TASK_CHECK(w.calls==3);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_dconly_pixels(&e,s);
  TASK_CHECK(oc_res_obs_overflow()==0);
  {
    th_ycbcr_buffer out;
    TASK_CHECK(th_decode_ycbcr_out(e.dec,out)==0);
    TASK_CHECK(out[1].width==64 && out[1].height==96);
    /* The decoded public frame must not be a flat constant: the authored
       DC pattern produces block-to-block variation. */
    {
      int nz=0,yy,xx;
      unsigned char base=out[0].data[0];
      for(yy=0;yy<96;yy+=3)for(xx=0;xx<64;xx+=3)
        if(out[0].data[yy*out[0].stride+xx]!=base) nz++;
      TASK_CHECK(nz>10);
    }
  }
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 12: packet_pipeline / encoder-generated real key+inter stream  */
/* ------------------------------------------------------------------ */

static int case_pipeline_encoder_frames(void){
  RREnv e; RRWatch w;
  enum{W=96,H=144};
  static unsigned char y[W*H],u[(W/2)*(H/2)],v[(W/2)*(H/2)];
  unsigned long sums[4]={0,0,0,0};
  int f,i,bad=0;
  rr_izig_init();
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,W,H,TH_PF_420,32)==0);
  rr_watch_install(&e,&w);
  for(f=0;f<4;f++){
    int prev_calls=w.calls;
    for(i=0;i<W*H;i++) y[i]=(unsigned char)(60+(i%W)/3+(i/W)/4+f*7);
    for(i=0;i<(W/2)*(H/2);i++){ u[i]=(unsigned char)(90+f*3+i%9); v[i]=(unsigned char)(170-f*4-i%11); }
    oc_res_obs_reset();
    TASK_CHECK(rr_encode_and_decode_frame(&e,f,y,u,v,W,H,TH_PF_420)==0);
    TASK_CHECK(w.calls>prev_calls); /* stripe callback per frame */
    {
      th_ycbcr_buffer out;
      int yy,xx;
      TASK_CHECK(th_decode_ycbcr_out(e.dec,out)==0);
      for(yy=0;yy<H;yy++)for(xx=0;xx<W;xx++)
        sums[f]+=out[0].data[yy*out[0].stride+xx];
    }
    TASK_CHECK(oc_res_obs_overflow()==0);
  }
  TASK_CHECK(sums[0]!=sums[3]);
  printf("  encoder stream sums=%lu,%lu,%lu,%lu stripe_calls=%d\n",
   sums[0],sums[1],sums[2],sums[3],w.calls);
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Case 13: packet_pipeline / hand-built INTER on a real encoder ref   */
/* ------------------------------------------------------------------ */

static int case_pipeline_hand_inter(void){
  RREnv e; size_t n; unsigned char *pkt;
  RRScene *s=&gS;
  enum{W=64,H=64};
  static unsigned char ky[W*H],ku[W*H],kv[W*H];
  int mode[16];
  int mbi,p,k,bad=0;
  rr_izig_init();
  memset(s,0,sizeof(*s));
  rr_geom_init(&s->geom,W,H,TH_PF_444);
  s->qis[0]=24; s->nqis=1;
  oc_res_obs_reset();
  TASK_CHECK(rr_env_open(&e,W,H,TH_PF_444,32)==0);
  /* Produce a real encoder keyframe as the PREV/GOLD reference. */
  for(int i=0;i<W*H;i++){ ky[i]=(unsigned char)(100+(i%W)*2+(i/W)); ku[i]=(unsigned char)(128+(i%7)); kv[i]=(unsigned char)(120+(i%5)); }
  TASK_CHECK(rr_encode_and_decode_frame(&e,0,ky,ku,kv,W,H,TH_PF_444)==0);
  oc_res_obs_reset();

  /* Mixed MB modes: every 4th Hilbert MB is INTRA (ref SELF=2), the
     rest INTER_NOMV with zero motion (ref PREV=1). */
  for(mbi=0;mbi<s->geom.nmbs;mbi++) mode[mbi]=(mbi%4==0)?OC_MODE_INTRA:OC_MODE_INTER_NOMV;
  /* Fill refg from the MB mode map (4:4:4 shares luma coordinates). */
  for(mbi=0;mbi<s->geom.nmbs;mbi++){
    int fr[12]; rr_mb444_frags(&s->geom,mbi,fr);
    int ref=(mode[mbi]==OC_MODE_INTRA)?OC_FRAME_SELF:OC_FRAME_PREV;
    for(k=0;k<12;k++) s->refg[fr[k]]=ref;
  }
  /* Any fragment not covered (none for full grid) defaults to PREV. */
  for(p=0;p<3;p++)for(k=0;k<s->geom.nf[p];k++){
    int gf=s->geom.froff[p]+k;
    if(s->refg[gf]==0 && gf!=0) s->refg[gf]=OC_FRAME_PREV;
    if(gf==0) s->refg[gf]=s->refg[0]?s->refg[0]:OC_FRAME_PREV;
  }
  pkt=rr_build_hand_inter(&n,mode);
  int r=rr_decode_bytes(&e,pkt,n);
  TASK_CHECK(r==0);
  free(pkt);
  bad=rr_verify_dc_model(&e,s);
  bad+=rr_verify_dconly_pixels(&e,s);
  /* Confirm both reference identities actually appear in observations. */
  {
    int saw_self=0,saw_prev=0,i;
    for(i=0;i<oc_res_obs_dc_count();i++){
      const struct robs_dc_rec *d=oc_res_obs_dc_get(i);
      if(d->state==&e.dec->state){ if(d->refi==OC_FRAME_SELF)saw_self++; if(d->refi==OC_FRAME_PREV)saw_prev++; }
    }
    TASK_CHECK(saw_self>0 && saw_prev>0);
    printf("  hand inter DC records self=%d prev=%d\n",saw_self,saw_prev);
  }
  TASK_CHECK(oc_res_obs_overflow()==0);
  rr_env_close(&e);
  TASK_CHECK(bad==0);
  return bad?1:0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[]={
  {"dc_neighbors","dc_weight_rules",          case_dc_weight_rules},
  {"dc_neighbors","dc_uncoded_empty_strip",  case_dc_uncoded_empty},
  {"dc_neighbors","dc_plane_ref_reset",      case_dc_plane_ref_reset},
  {"stripe_state","stripe_mcu_schedule",     case_stripe_schedule},
  {"stripe_state","stripe_history_checkpoints",case_stripe_history},
  {"token_runs","token_eob_spans",          case_token_eob_spans},
  {"token_runs","token_zigzag_sparse",      case_token_zigzag_sparse},
  {"coefficients","coefficient_multiqi_exact",case_coefficient_multiqi},
  {"coefficients","coefficient_dconly_pixels",case_coefficient_dconly_pixels},
  {"packet_pipeline","pipeline_420",         case_pipeline_420},
  {"packet_pipeline","pipeline_444",         case_pipeline_444},
  {"packet_pipeline","pipeline_encoder_frames",case_pipeline_encoder_frames},
  {"packet_pipeline","pipeline_hand_inter",  case_pipeline_hand_inter}
};
const size_t task_case_count=(sizeof(task_cases)/sizeof(task_cases[0]));
