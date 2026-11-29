/* scratch: build a legal I/S/P stream with hand-written VOP bits and decode it */
#include "xvidcore/src/xvid.h"
#include "xvidcore/src/global.h"
#include "xvidcore/src/decoder.h"
#include "xvidcore/src/bitstream/vlc_codes.h"
#include "xvidcore/src/bitstream/mbcoding.h"
#include "xvidcore/src/utils/mbfunctions.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int xvid_global(void*,int,void*,void*);

#define W 40
#define H 26
#define MBW ((W+15)/16)
#define MBH ((H+15)/16)

typedef struct { uint8_t*b; int cap, len; } BW;
static void bw_init(BW*w,uint8_t*b,int cap){w->b=b;w->cap=cap;w->len=0;memset(b,0,cap);}
static void bit(BW*w,int v){int by=w->len>>3,bi=7-(w->len&7); if(by<w->cap){ if(v)w->b[by]|=1<<bi; } w->len++;}
static void bits(BW*w,uint32_t v,int n){for(int i=n-1;i>=0;i--)bit(w,(v>>i)&1);}
static void sc32(BW*w,uint32_t c){bits(w,c,32);}
static void rough(BW*w,int q){ /* DC size luminance: emit size=q */
  /* get_dc_size_lum: codes: size1..=11: show 11 bits; size==1 is 11 bits of 1..1?
     Encoder uses dc_lum_tab indexed by coeff+255. We simply use the same:
     dc_lum_tab has {0,0},{4,3},{3,3},{0,3},{2,2},{2,2},{1,2},{1,2}
     For size s in 1..11, find table/derived. */
}
/* Use the same approach as the library: build dc_lum_tab get via decoder tables is decoder-only.
   Instead, hand-code DC size using the spec:
   luminance DC size VLC: size 1..11 => 11-bit code '1' followed by size-1 zeros? No.
   xvid get_dc_size_lum: code=show(11); for i=11..4: if code==1 -> skip i, return i+1.
   So size = i+1 corresponds to a 1 bit at position such that the 11-bit window == 1 after shifts.
   Equivalent: size s (2..12?) Hmm. Let's just use the library encoder path for DC. */
int main(void){
  xvid_gbl_init_t g={0};g.version=XVID_VERSION;g.cpu_flags=XVID_CPU_FORCE;
  if(xvid_global(NULL,XVID_GBL_INIT,&g,NULL)){puts("init fail");return 1;}
  static uint8_t pool[1<<16];
  BW w; bw_init(&w,pool,sizeof pool);
  /* VOS/visobj/vo/vol */
  sc32(&w,0x1b0); bits(&w,0xf5,8);
  sc32(&w,0x1b5); bit(&w,0); bits(&w,1,4); bit(&w,0);
  while(w.len&7)bit(&w,0);
  sc32(&w,0x100); while(w.len&7)bit(&w,0);
  sc32(&w,0x120);
  bit(&w,0); bits(&w,17,8); bit(&w,1); bits(&w,2,4); bits(&w,4,3);
  bits(&w,1,4);           /* par 1:1 */
  bit(&w,1); bits(&w,1,2); bit(&w,1); bit(&w,0); /* vol_control, 420, lowdelay, no vbv */
  bits(&w,0,2); bit(&w,1); /* shape, marker */
  bits(&w,25,16); bit(&w,1); bit(&w,1); bits(&w,1,5); bit(&w,1);
  bits(&w,W,13); bit(&w,1); bits(&w,H,13); bit(&w,1);
  bit(&w,0); bit(&w,1);   /* interlace, obmc */
  bits(&w,2,2); bits(&w,3,6); bits(&w,3,2); bit(&w,0); /* sprite GMC 3pts acc3 */
  bit(&w,0); bit(&w,0); bit(&w,0); /* not8, quant h263, qpel */
  bit(&w,1); bit(&w,1); bit(&w,0); bit(&w,0); bit(&w,0); bit(&w,0);
  while(w.len&7)bit(&w,0);
  /* I VOP header */
  sc32(&w,0x1b6); bits(&w,0,2); bit(&w,1); bit(&w,0); bit(&w,1); bits(&w,0,5); bit(&w,1); bit(&w,1);
  bits(&w,0,3); bits(&w,4,5);
  /* Now we need MB data. Write one intra MB using the library encoder writer. */
  /* Build a Bitstream tail with MBCoding for a flat DC block, then append its bits. */
  static uint32_t words[8192]; Bitstream bs; BitstreamInit(&bs,words,sizeof words);
  FRAMEINFO fi; memset(&fi,0,sizeof fi); fi.coding_type=I_VOP;
  MACROBLOCK mb; memset(&mb,0,sizeof mb); mb.mode=MODE_INTRA; mb.quant=4; mb.cbp=0;
  for(int k=0;k<6;k++) mb.acpred_directions[k]=0;
  int16_t qc[6*64]; memset(qc,0,sizeof qc);
  /* choose DC qcoeff so reconstructed is flat 64: dequant dc=qc0*8; idct dc scaling => (dc+4)>>3 */
  for(int k=0;k<6;k++) qc[k*64+0]=64; /* dc=512 -> 64 */
  Statistics st; memset(&st,0,sizeof st);
  MBCoding(&fi,&mb,qc,&bs,&st);
  int nb=BitstreamPos(&bs);
  /* copy nb bits from words (big-endian bit order) */
  for(int i=0;i<nb;i++){ uint32_t word=words[i>>5]; int sh=31-(i&31); bit(&w,(word>>sh)&1); }
  /* pad to next start code */
  while(w.len&7)bit(&w,0);
  int nbytes=(w.len+7)/8;
  printf("stream bytes=%d (%d bits)\n",nbytes,w.len);
  FILE*f=fopen(".task-build/scratch_stream.m4v","wb"); fwrite(pool,1,nbytes,f); fclose(f);

  /* decode */
  xvid_dec_create_t dc={0};dc.version=XVID_VERSION;dc.width=W;dc.height=H;
  if(xvid_decore(NULL,XVID_DEC_CREATE,&dc,NULL)){puts("dec create fail");return 1;}
  static uint8_t out[W*H*3/2];
  xvid_dec_frame_t df={0}; xvid_dec_stats_t ds={0};
  df.version=ds.version=XVID_VERSION; df.general=XVID_LOWDELAY;
  df.output.csp=XVID_CSP_I420; df.output.plane[0]=out; df.output.stride[0]=W;
  int pos=0,loops=0,used=0;
  while(pos<nbytes){ df.bitstream=pool+pos; df.length=nbytes-pos;
    used=xvid_decore(dc.handle,XVID_DEC_DECODE,&df,&ds);
    printf("loop used=%d type=%d pos=%d\n",used,ds.type,pos);
    if(used<=0)break; pos+=used; if(++loops>8)break; if(ds.type>0)break; }
  DECODER*dec=(DECODER*)dc.handle;
  printf("frames=%d mbw=%u mbh=%u\n",dec->frames,dec->mb_width,dec->mb_height);
  printf("out Y[0..7]:"); for(int i=0;i<8;i++)printf(" %d",out[i]); printf("\n");
  printf("last_mbs[0] mode=%d\n",dec->last_mbs[0].mode);
  return 0;
}
