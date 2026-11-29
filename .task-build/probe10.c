/* scratch probe10: verify hand-built textured I frame reconstructs varied pixels */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/bitstream.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/utils/mbfunctions.h"
#include <stdio.h>
#include <string.h>
int xvid_global(void*,int,void*,void*);
#define W 40
#define H 26
#define MBW ((W+15)/16)
#define MBH ((H+15)/16)
typedef struct { uint8_t*b; int cap,len; } BW;
static void bw_init(BW*w,uint8_t*b,int c){w->b=b;w->cap=c;w->len=0;memset(b,0,c);}
static void bit(BW*w,int v){int by=w->len>>3,bi=7-(w->len&7);if(by<w->cap&&v)w->b[by]|=1<<bi;w->len++;}
static void bits(BW*w,uint32_t v,int n){for(int i=n-1;i>=0;i--)bit(w,(v>>i)&1);}
static void sc32(BW*w,uint32_t c){bits(w,c,32);}
static void align0(BW*w){while(w->len&7)bit(w,0);}
static void write_mb(BW*w,const FRAMEINFO*fi,MACROBLOCK*mb,int16_t qc[384],Statistics*st){
  static uint32_t words[16384]; Bitstream bs; BitstreamInit(&bs,words,sizeof words);
  MBCoding(fi,mb,qc,&bs,st); int nb=BitstreamPos(&bs);
  for(int i=0;i<nb;i++){uint32_t x=words[i>>5];bit(w,(x>>(31-(i&31)))&1);}
}
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  xvid_global(NULL,XVID_GBL_INIT,&g,NULL);
  static uint8_t buf[1<<16]; BW w; bw_init(&w,buf,sizeof buf);
  sc32(&w,0x1b0);bits(&w,0xf5,8);
  sc32(&w,0x1b5);bit(&w,0);bits(&w,1,4);bit(&w,0);align0(&w);
  sc32(&w,0x100);align0(&w);sc32(&w,0x120);
  bit(&w,0);bits(&w,17,8);bit(&w,1);bits(&w,2,4);bits(&w,4,3);bits(&w,1,4);
  bit(&w,1);bits(&w,1,2);bit(&w,1);bit(&w,0);
  bits(&w,0,2);bit(&w,1);bits(&w,25,16);bit(&w,1);bit(&w,0);
  bits(&w,W,13);bit(&w,1);bits(&w,H,13);bit(&w,1);
  bit(&w,0);bit(&w,1);
  bits(&w,2,2);bits(&w,2,6);bits(&w,3,2);bit(&w,0);
  bit(&w,0);bit(&w,0);bit(&w,0);bit(&w,1);bit(&w,1);bit(&w,0);bit(&w,0);bit(&w,0);bit(&w,0);
  align0(&w);
  /* I VOP */
  sc32(&w,0x1b6);bits(&w,0,2);bit(&w,1);bit(&w,0);bit(&w,1);bits(&w,0,5);bit(&w,1);bit(&w,1);
  bits(&w,0,3);bits(&w,4,5);
  FRAMEINFO fi;memset(&fi,0,sizeof fi);fi.coding_type=I_VOP;fi.fcode=1;
  Statistics st;memset(&st,0,sizeof st);
  for(int m=0;m<MBW*MBH;m++){
    MACROBLOCK mb;memset(&mb,0,sizeof mb);mb.mode=MODE_INTRA;mb.quant=4;mb.cbp=0;
    int16_t qc[384];memset(qc,0,sizeof qc);
    /* vary DC per plane and MB, stay in DC-size range */
    int v=8 + m*4;
    for(int k=0;k<6;k++) qc[k*64+0]=(int16_t)(k<4? v : v/2+3);
    write_mb(&w,&fi,&mb,qc,&st);
  }
  align0(&w);
  /* ---- S VOP ---- */
  WARPPOINTS wp; memset(&wp,0,sizeof wp);
  wp.duv[0].x=1; wp.duv[0].y=-1;
  wp.duv[1].x=7; wp.duv[1].y=3;
  int sround=1,sfcode=1;
  sc32(&w,0x1b6);bits(&w,3,2);bit(&w,1);bit(&w,0);bit(&w,1);bits(&w,0,5);bit(&w,1);bit(&w,1);
  bits(&w,0,3);
  {
    int vals[6]={wp.duv[0].x,wp.duv[0].y,wp.duv[1].x,wp.duv[1].y};
    for(int i=0;i<2;i++){
      for(int c=0;c<2;c++){
        int val=vals[i*2+c];
        int a=val<0?-val:val; int len=0; if(a){int k=0;while((1<<(k+1))<=a)k++;len=k+1;}
        /* sprite_trajectory_len[len] */
        const int lc[15]={0x00,0x02,0x03,0x04,0x05,0x06,0x0E,0x1E,0x3E,0x7E,0xFE,0x1FE,0x3FE,0x7FE,0xFFE};
        const int ll[15]={2,3,3,3,3,3,4,5,6,7,8,9,10,11,12};
        bits(&w,lc[len],ll[len]);
        if(len){ int code = val>0? val : ((1<<(len-1))*2-1)+val; bits(&w,code,len); }
        bit(&w,1);
      }
    }
  }
  bits(&w,4,5); bits(&w,sfcode,3);
  fi.coding_type=S_VOP; fi.fcode=sfcode;
  /* MB 0: coded mcsel; MB1: local coded; rest: uncoded global */
  for(int m=0;m<MBW*MBH;m++){
    int x=m%MBW,y=m/MBW;
    if(y==0&&x==0){
      MACROBLOCK mb;memset(&mb,0,sizeof mb);mb.mode=MODE_INTER;mb.mcsel=1;mb.quant=4;mb.cbp=0;
      int16_t qc[384];memset(qc,0,sizeof qc);
      write_mb(&w,&fi,&mb,qc,&st);
    } else if(y==0&&x==1){
      MACROBLOCK mb;memset(&mb,0,sizeof mb);mb.mode=MODE_INTER;mb.mcsel=0;mb.quant=4;mb.cbp=0;
      mb.pmvs[0].x=0;mb.pmvs[0].y=0;
      int16_t qc[384];memset(qc,0,sizeof qc);
      write_mb(&w,&fi,&mb,qc,&st);
    } else {
      /* not coded bit */
      bit(&w,1);
    }
  }
  align0(&w);
  /* ---- P VOP: all coded local with pmv 0 ---- */
  sc32(&w,0x1b6);bits(&w,1,2);bit(&w,1);bit(&w,0);bit(&w,1);bits(&w,0,5);bit(&w,1);bit(&w,1);
  bit(&w,0); bits(&w,0,3); bits(&w,4,5); bits(&w,1,3);
  fi.coding_type=P_VOP; fi.fcode=1;
  for(int m=0;m<MBW*MBH;m++){
    MACROBLOCK mb;memset(&mb,0,sizeof mb);mb.mode=MODE_INTER;mb.mcsel=0;mb.quant=4;mb.cbp=0;
    int x=m%MBW,y=m/MBW;
    /* give some MBs a local mv so prediction matters: pmv decode of mv=+1 */
    mb.pmvs[0].x=(x==0&&y==0)?1:0; mb.pmvs[0].y=0;
    int16_t qc[384];memset(qc,0,sizeof qc);
    write_mb(&w,&fi,&mb,qc,&st);
  }
  align0(&w);
  int nbytes=(w.len+7)/8;
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=W;dc.height=H;
  xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL);
  static uint8_t out[W*H*3/2];
  xvid_dec_frame_t df={0};xvid_dec_stats_t ds={0};
  df.version=ds.version=XVID_VERSION;df.general=XVID_LOWDELAY;df.output.csp=XVID_CSP_I420;
  df.output.plane[0]=out;df.output.stride[0]=W;
  int pos=0,loops=0; int outs=0;
  while(pos<nbytes){df.bitstream=buf+pos;df.length=nbytes-pos;
    int u=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);
    if(u<=0)break;pos+=u;loops++;
    if(ds.type>0){outs++;printf("OUTPUT #%d type=%d pos=%d\n",outs,ds.type,pos);}
    if(loops>40)break;}
  DECODER*dec=(DECODER*)dc.handle;
  printf("frames=%d type=%d\n",dec->frames,ds.type);
  printf("P last_mbs modes/mvs:\n");
  for(int m=0;m<MBW*MBH;m++){MACROBLOCK*b=&dec->last_mbs[m];printf("  mb%d mode=%d mcsel=%d mv0=(%d,%d) amv=(%d,%d)\n",m,b->mode,(int)b->mcsel,b->mvs[0].x,b->mvs[0].y,b->amv.x,b->amv.y);}
  printf("visible Y rows (first 8 cols of each 16x16 MB, sampled):\n");
  for(int my=0;my<MBH;my++){for(int mx=0;mx<MBW;mx++){int y=16*my,x=16*mx;printf("MB%d,%d tl=%3d ",mx,my,dec->refn[0].y[y*dec->edged_width+x]);}printf("\n");}
  printf("row0 out:");for(int i=0;i<20;i++)printf(" %d",out[i]);printf("\n");
  printf("U row0:");for(int i=0;i<20;i++)printf(" %d",out[W*H+i]);printf("\n");
  return 0;
}
