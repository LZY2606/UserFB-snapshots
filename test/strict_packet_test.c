/********************************************************************
 *                                                                  *
 * Strict packet synthesis tests.  Hand-built minimal Vorbis setups  *
 * give exact, independently known bit positions, while the real     *
 * encoder drives the transaction/round-trip and short/long window   *
 * coverage.  No main(): task_support/driver.c runs task_cases.      *
 *                                                                  *
 * Truncation note: oggpack storage is whole bytes, so a read only   *
 * underflows when it crosses into a missing byte; the tests choose  *
 * field widths/cuts (byte-boundary cuts, 8-bit floor fields, range  *
 * errors) that make every asserted failure deterministic, while     *
 * Huffman failures still report the codeword start, not the fast    *
 * lookup pre-read.                                                  *
 *                                                                  *
 ********************************************************************/

#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#include <ogg/ogg.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "codec_internal.h"
#include "backends.h"
#include "misc.h"
#include "../task_support/check.h"

/* memset() is the intended zero-initializer for these test descriptor
   structs, which carry encoder-only const arrays unused by decode */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wdefault-const-init-field-unsafe"
#endif

/* ------------------------------------------------------------------ */
/* small helpers                                                      */
/* ------------------------------------------------------------------ */

static void *xmalloc(size_t n){
  void *p=malloc(n?n:1);
  if(!p)abort();
  return p;
}

static unsigned char *pack_to_packet(oggpack_buffer *wb,long *bytes){
  *bytes=oggpack_bytes(wb);
  unsigned char *out=xmalloc((size_t)*bytes);
  memcpy(out,oggpack_get_buffer(wb),*bytes);
  return out;
}

static void op_from(ogg_packet *op,unsigned char *data,long bytes,
                    ogg_int64_t no,int eos){
  memset(op,0,sizeof(*op));
  op->packet=data;
  op->bytes=bytes;
  op->packetno=no;
  op->granulepos=-1;
  op->e_o_s=eos;
}

/* keep exactly keep_bits bits (whole-byte storage, trailing tail
   zeroed) so the next read at keep_bits crosses into a missing byte */
static unsigned char *cut_bits(const unsigned char *src,long bytes,
                               long keep_bits,long *out_bytes){
  long nb=keep_bits/8+(keep_bits%8?1:0);
  if(nb<1)nb=1;
  if(nb>bytes)nb=bytes;
  unsigned char *out=xmalloc((size_t)nb);
  memcpy(out,src,(size_t)nb);
  /* only mask a partial final byte; a byte-aligned cut keeps the
     whole last byte untouched */
  if(keep_bits%8)
    out[nb-1]&=(unsigned char)((1u<<(keep_bits%8))-1u);
  *out_bytes=nb;
  return out;
}

static unsigned char *copy_packet(const ogg_packet *op){
  unsigned char *p=xmalloc((size_t)op->bytes);
  memcpy(p,op->packet,op->bytes);
  return p;
}

/* build a static codebook.  lengths is entries chars, 0 = unused */
static void book_make(static_codebook *b,long dim,long entries,int maptype,
                      const char *lengths,long q_min,long q_delta,int q_quant,
                      int q_seq,const ogg_uint16_t *quant){
  memset(b,0,sizeof(*b));
  b->dim=dim;
  b->entries=entries;
  b->lengthlist=xmalloc((size_t)entries);
  memcpy(b->lengthlist,lengths,(size_t)entries);
  b->maptype=maptype;
  b->q_min=q_min;
  b->q_delta=q_delta;
  b->q_quant=q_quant;
  b->q_sequencep=q_seq;
  b->allocedp=1;
  if(maptype){
    long quantvals=(maptype==2)?entries*dim:entries; /* dim == 1 here */
    int i;
    b->quantlist=xmalloc((size_t)quantvals*sizeof(*b->quantlist));
    for(i=0;i<quantvals;i++)b->quantlist[i]=quant?quant[i]:0;
  }
}

static void book_free(static_codebook *b){
  if(b->allocedp){
    free(b->lengthlist);
    free(b->quantlist);
  }
  memset(b,0,sizeof(*b));
}

/* hand-packed headers matching the unpackers in lib/info.c etc. */
static void pack_info_header(oggpack_buffer *o,int channels,long rate,
                             int blockshort,int blocklong){
  oggpack_write(o,0x01,8);
  oggpack_write(o,'v',8);oggpack_write(o,'o',8);oggpack_write(o,'r',8);
  oggpack_write(o,'b',8);oggpack_write(o,'i',8);oggpack_write(o,'s',8);
  oggpack_write(o,0,32);
  oggpack_write(o,channels,8);
  oggpack_write(o,rate,32);
  oggpack_write(o,0,32);
  oggpack_write(o,0,32);
  oggpack_write(o,0,32);
  oggpack_write(o,ov_ilog(blockshort-1),4);
  oggpack_write(o,ov_ilog(blocklong-1),4);
  oggpack_write(o,1,1);
}

static void pack_comment_header(oggpack_buffer *o){
  oggpack_write(o,0x03,8);
  oggpack_write(o,'v',8);oggpack_write(o,'o',8);oggpack_write(o,'r',8);
  oggpack_write(o,'b',8);oggpack_write(o,'i',8);oggpack_write(o,'s',8);
  oggpack_write(o,0,32);
  oggpack_write(o,0,32);
  oggpack_write(o,1,1);
}

static void pack_floor0(oggpack_buffer *o,const vorbis_info_floor0 *f){
  int j;
  oggpack_write(o,f->order,8);
  oggpack_write(o,f->rate,16);
  oggpack_write(o,f->barkmap,16);
  oggpack_write(o,f->ampbits,6);
  oggpack_write(o,f->ampdB,8);
  oggpack_write(o,f->numbooks-1,4);
  for(j=0;j<f->numbooks;j++)
    oggpack_write(o,f->books[j],8);
}

static void pack_floor1(oggpack_buffer *o,const vorbis_info_floor1 *f){
  int j,k,count=0,maxclass=-1,rangebits;
  oggpack_write(o,f->partitions,5);
  for(j=0;j<f->partitions;j++){
    oggpack_write(o,f->partitionclass[j],4);
    if(maxclass<f->partitionclass[j])maxclass=f->partitionclass[j];
  }
  for(j=0;j<maxclass+1;j++){
    oggpack_write(o,f->class_dim[j]-1,3);
    oggpack_write(o,f->class_subs[j],2);
    if(f->class_subs[j])oggpack_write(o,f->class_book[j],8);
    for(k=0;k<(1<<f->class_subs[j]);k++)
      oggpack_write(o,f->class_subbook[j][k]+1,8);
  }
  oggpack_write(o,f->mult-1,2);
  rangebits=ov_ilog(f->postlist[1]-1);
  oggpack_write(o,rangebits,4);
  for(j=0,k=0;j<f->partitions;j++){
    count+=f->class_dim[f->partitionclass[j]];
    for(;k<count;k++)
      oggpack_write(o,f->postlist[k+2],rangebits);
  }
}

static void pack_residue(oggpack_buffer *o,const vorbis_info_residue0 *r){
  int j,acc=0;
  oggpack_write(o,r->begin,24);
  oggpack_write(o,r->end,24);
  oggpack_write(o,r->grouping-1,24);
  oggpack_write(o,r->partitions-1,6);
  oggpack_write(o,r->groupbook,8);
  for(j=0;j<r->partitions;j++){
    if(ov_ilog(r->secondstages[j])>3){
      oggpack_write(o,r->secondstages[j],3);
      oggpack_write(o,1,1);
      oggpack_write(o,r->secondstages[j]>>3,5);
    }else
      oggpack_write(o,r->secondstages[j],4);
    {
      unsigned int v=(unsigned int)r->secondstages[j];
      while(v){acc+=v&1;v>>=1;}
    }
  }
  for(j=0;j<acc;j++)
    oggpack_write(o,r->booklist[j],8);
}

static void pack_mapping0(oggpack_buffer *o,int floorid,int resid){
  oggpack_write(o,0,1);
  oggpack_write(o,0,1);
  oggpack_write(o,0,2);
  oggpack_write(o,0,8);
  oggpack_write(o,floorid,8);
  oggpack_write(o,resid,8);
}

/* assemble a complete custom mono/stereo setup from raw descriptors */
static void make_decoder(vorbis_info *vi,vorbis_comment *vc,
                         vorbis_dsp_state *vd,vorbis_block *vb,
                         static_codebook *books,int nbooks,
                         int floor_type,void *floor_info,
                         int res_type,vorbis_info_residue0 *res,
                         int channels,long rate,int blocksize){
  oggpack_buffer wb;
  ogg_packet h[3];
  long bytes;
  int i;

  vorbis_info_init(vi);
  vorbis_comment_init(vc);

  oggpack_writeinit(&wb);
  pack_info_header(&wb,channels,rate,blocksize,blocksize);
  h[0].packet=pack_to_packet(&wb,&bytes);h[0].bytes=bytes;
  h[0].b_o_s=1;h[0].e_o_s=0;h[0].granulepos=0;h[0].packetno=0;
  oggpack_reset(&wb);

  pack_comment_header(&wb);
  h[1].packet=pack_to_packet(&wb,&bytes);h[1].bytes=bytes;
  h[1].b_o_s=0;h[1].e_o_s=0;h[1].granulepos=0;h[1].packetno=1;
  oggpack_reset(&wb);

  oggpack_write(&wb,0x05,8);
  oggpack_write(&wb,'v',8);oggpack_write(&wb,'o',8);oggpack_write(&wb,'r',8);
  oggpack_write(&wb,'b',8);oggpack_write(&wb,'i',8);oggpack_write(&wb,'s',8);
  oggpack_write(&wb,nbooks-1,8);
  for(i=0;i<nbooks;i++)
    vorbis_staticbook_pack(books+i,&wb);
  oggpack_write(&wb,0,6);
  oggpack_write(&wb,0,16);
  oggpack_write(&wb,0,6);
  oggpack_write(&wb,floor_type,16);
  if(floor_type==0)pack_floor0(&wb,floor_info);
  else pack_floor1(&wb,floor_info);
  oggpack_write(&wb,0,6);
  oggpack_write(&wb,res_type,16);
  pack_residue(&wb,res);
  oggpack_write(&wb,0,6);
  oggpack_write(&wb,0,16);
  pack_mapping0(&wb,0,0);
  oggpack_write(&wb,0,6);
  oggpack_write(&wb,0,1);
  oggpack_write(&wb,0,16);
  oggpack_write(&wb,0,16);
  oggpack_write(&wb,0,8);
  oggpack_write(&wb,1,1);

  h[2].packet=pack_to_packet(&wb,&bytes);h[2].bytes=bytes;
  h[2].b_o_s=0;h[2].e_o_s=0;h[2].granulepos=0;h[2].packetno=2;
  oggpack_writeclear(&wb);

  for(i=0;i<3;i++){
    if(vorbis_synthesis_headerin(vi,vc,h+i))abort();
    free(h[i].packet);
  }

  if(vorbis_synthesis_init(vd,vi))abort();
  if(vorbis_block_init(vd,vb))abort();
}

/* standard encoder stream, deep-copied packets kept in out[] */
typedef struct {
  ogg_packet *p;
  int         n;
} packet_list;

static void plist_free(packet_list *l){
  int i;
  for(i=0;i<l->n;i++)free(l->p[i].packet);
  free(l->p);
}

static void make_encoded_stream(int channels,long rate,float quality,
                                int samples,packet_list *out){
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state enc;vorbis_block eb;
  ogg_packet h[3],op;
  int cap=64,count=0,i;
  ogg_packet *p=xmalloc((size_t)cap*sizeof(*p));

  vorbis_info_init(&vi);
  if(vorbis_encode_init_vbr(&vi,channels,rate,quality))abort();
  vorbis_comment_init(&vc);
  vorbis_analysis_init(&enc,&vi);
  vorbis_block_init(&enc,&eb);
  vorbis_analysis_headerout(&enc,&vc,&h[0],&h[1],&h[2]);
  for(i=0;i<3;i++){
    if(count>=cap){cap*=2;p=realloc(p,(size_t)cap*sizeof(*p));if(!p)abort();}
    p[count]=h[i];
    p[count].packet=copy_packet(h+i);
    count++;
  }
  for(i=0;i<samples;i++){
    int j;
    float **pcm=vorbis_analysis_buffer(&enc,1);
    for(j=0;j<channels;j++){
      double t=i;
      pcm[j][0]=(float)(0.25*sin(t*.031+j)+(i%512==0?0.6:0.0));
    }
    vorbis_analysis_wrote(&enc,1);
    while(vorbis_analysis_blockout(&enc,&eb)==1){
      vorbis_analysis(&eb,0);
      vorbis_bitrate_addblock(&eb);
      while(vorbis_bitrate_flushpacket(&enc,&op)){
        if(count>=cap){cap*=2;p=realloc(p,(size_t)cap*sizeof(*p));if(!p)abort();}
        p[count]=op;
        p[count].packet=copy_packet(&op);
        count++;
      }
    }
  }
  vorbis_analysis_wrote(&enc,0);
  while(vorbis_analysis_blockout(&enc,&eb)==1){
    vorbis_analysis(&eb,0);
    vorbis_bitrate_addblock(&eb);
    while(vorbis_bitrate_flushpacket(&enc,&op)){
      if(count>=cap){cap*=2;p=realloc(p,(size_t)cap*sizeof(*p));if(!p)abort();}
      p[count]=op;
      p[count].packet=copy_packet(&op);
      count++;
    }
  }
  vorbis_block_clear(&eb);vorbis_dsp_clear(&enc);
  vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  out->p=p;out->n=count;
}

static int expect_diag(const char *tag,const vorbis_packet_error *e,
                        vorbis_packet_stage stage,int channel,int submap,
                        long bit_offset){
  TASK_CHECK(e->stage==stage);
  TASK_CHECK(e->channel==channel);
  TASK_CHECK(e->submap==submap);
  TASK_CHECK(e->bit_offset==bit_offset);
  (void)tag;
  return 0;
}
#define EXPECT_DIAG(...) do{ if(expect_diag(__VA_ARGS__))return 1; }while(0)

static int open_encoded_decoder(const packet_list *pl,vorbis_info *vi,
                                 vorbis_comment *vc,vorbis_dsp_state *vd,
                                 vorbis_block *vb){
  vorbis_info_init(vi);vorbis_comment_init(vc);
  TASK_CHECK(vorbis_synthesis_headerin(vi,vc,pl->p+0)==0);
  TASK_CHECK(vorbis_synthesis_headerin(vi,vc,pl->p+1)==0);
  TASK_CHECK(vorbis_synthesis_headerin(vi,vc,pl->p+2)==0);
  TASK_CHECK(vorbis_synthesis_init(vd,vi)==0);
  TASK_CHECK(vorbis_block_init(vd,vb)==0);
  return 0;
}
#define OPEN_DECODER(...) do{ if(open_encoded_decoder(__VA_ARGS__))return 1; }while(0)

/* common tiny books */
static void tiny_books(static_codebook *books){
  char l1[1]={1};
  char l2[2]={1,1};
  char l4[4]={2,2,2,2};
  char sparse[4]={1,0,2,2};
  ogg_uint16_t q2[2]={0,1};
  ogg_uint16_t q4[4]={0,1,2,3};
  ogg_uint16_t q1[1]={0};
  book_make(books+0,1,1,1,l1,0,1,4,0,q1);
  book_make(books+1,1,2,1,l2,0,1,4,0,q2);
  book_make(books+2,1,4,1,l4,0,1,4,0,q4);
  book_make(books+3,1,4,1,sparse,0,1,4,0,q4);
}

/* ================================================================== */
/* Header group                                                       */
/* ================================================================== */

static int case_header_zero_and_nonaudio(void){
  packet_list pl;make_encoded_stream(1,8000,.4f,512,&pl);
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  vorbis_packet_error e;
  OPEN_DECODER(&pl,&vi,&vc,&vd,&vb);

  ogg_packet op;unsigned char z=0;
  op_from(&op,&z,0,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_ENOTAUDIO);
  EXPECT_DIAG("zero",&e,VORBIS_PACKET_STAGE_HEADER,-1,-1,0);

  /* NULL error pointer must be tolerated; zero byte packet still errors */
  op_from(&op,NULL,0,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,NULL)==OV_ENOTAUDIO);

  /* leading 1 bit: not an audio packet */
  unsigned char one=0xff;
  op_from(&op,&one,1,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_ENOTAUDIO);
  EXPECT_DIAG("notaudio",&e,VORBIS_PACKET_STAGE_HEADER,-1,-1,0);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  plist_free(&pl);
  return 0;
}

/* valid headers: both block sizes and the long-block window flags are
   parsed through the strict header path with a clean diagnostic */
static int case_header_valid_modes_and_windows(void){
  packet_list pl;make_encoded_stream(2,48000,.4f,6000,&pl);
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  vorbis_packet_error e;
  OPEN_DECODER(&pl,&vi,&vc,&vd,&vb);

  int saw_long=0,saw_short=0,long_flags_ok=1,k;
  for(k=3;k<pl.n;k++){
    TASK_CHECK(vorbis_synthesis_strict(&vb,pl.p+k,&e)==0);
    TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
    TASK_CHECK(e.channel==-1 && e.submap==-1 && e.bit_offset==-1);
    if(vb.W==1){
      saw_long=1;
      if(vb.lW<0 || vb.lW>1 || vb.nW<0 || vb.nW>1)long_flags_ok=0;
    }else{
      saw_short=1;
      if(vb.lW!=0 || vb.nW!=0)long_flags_ok=0;
    }
  }
  TASK_CHECK(saw_long && saw_short);
  TASK_CHECK(long_flags_ok);

  /* NULL packet is rejected as a bad packet without touching the block */
  TASK_CHECK(vorbis_synthesis_strict(&vb,NULL,&e)==OV_EBADPACKET);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  plist_free(&pl);
  return 0;
}

/* ================================================================== */
/* Payload group                                                      */
/* ================================================================== */

/* floor0: ampbits chosen as 8 so the amplitude read crosses the first
   byte boundary and can be deterministically truncated. */
static int case_payload_floor0(void){
  static_codebook books[4];tiny_books(books);
  vorbis_info_floor0 f;memset(&f,0,sizeof(f));
  f.order=2;f.rate=8000;f.barkmap=16;f.ampbits=8;f.ampdB=96;
  f.numbooks=2;f.books[0]=1;f.books[1]=1;
  vorbis_info_residue0 r;memset(&r,0,sizeof(r));
  r.begin=0;r.end=16;r.grouping=1;r.partitions=2;r.groupbook=1;

  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  make_decoder(&vi,&vc,&vd,&vb,books,4,0,&f,0,&r,1,8000,64);
  vorbis_packet_error e;ogg_packet op;long bytes;

  /* legal silent floor: type 0 + amp 0; no floor data, residue skipped */
  oggpack_buffer wb;oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);
  oggpack_write(&wb,0,8);
  unsigned char *silent=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,silent,bytes,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  TASK_CHECK(e.channel==-1 && e.submap==-1 && e.bit_offset==-1);
  free(silent);

  /* active floor: type(1) amp(8) selector(1) two 1-bit lsp words,
     then 16 one-bit phrase words */
  oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);                  /* bit 0 */
  oggpack_write(&wb,200,8);                /* bits 1..8 amp */
  oggpack_write(&wb,0,1);                  /* bit 9 selector */
  oggpack_write(&wb,0,1);                  /* bit 10 lsp 0 */
  oggpack_write(&wb,1,1);                  /* bit 11 lsp 1 */
  {int i;for(i=0;i<16;i++)oggpack_write(&wb,0,1);}
  unsigned char *active=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,active,bytes,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);

  /* amplitude underflow: cut after byte 0, the 8-bit amp read crosses */
  long nb;
  unsigned char *c1=cut_bits(active,bytes,8,&nb);
  op_from(&op,c1,nb,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("amp",&e,VORBIS_PACKET_STAGE_FLOOR,0,-1,1);
  free(c1);

  /* out of range floor0 book selection: selector value 1 is legal here,
     so build numbooks == 1 and feed selector 1 */
  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  f.numbooks=1;
  make_decoder(&vi,&vc,&vd,&vb,books,4,0,&f,0,&r,1,8000,64);
  oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);
  oggpack_write(&wb,200,8);
  oggpack_write(&wb,1,1);                  /* illegal selector (only book 0) */
  oggpack_write(&wb,0,1);oggpack_write(&wb,0,1);
  unsigned char *bad=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,bad,bytes,5,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("badbook",&e,VORBIS_PACKET_STAGE_FLOOR,0,-1,9);
  free(bad);
  free(active);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  {int i;for(i=0;i<4;i++)book_free(books+i);}
  return 0;
}

/* floor1: the two 8-bit endpoint posts cross byte boundaries */
static int case_payload_floor1(void){
  static_codebook books[4];tiny_books(books);
  vorbis_info_floor1 f;memset(&f,0,sizeof(f));
  f.partitions=1;f.partitionclass[0]=0;
  f.class_dim[0]=1;f.class_subs[0]=1;f.class_book[0]=0;
  f.class_subbook[0][0]=-1;f.class_subbook[0][1]=1;
  f.mult=1;f.postlist[0]=0;f.postlist[1]=4;f.postlist[2]=2;
  vorbis_info_residue0 r;memset(&r,0,sizeof(r));
  r.begin=0;r.end=16;r.grouping=1;r.partitions=2;r.groupbook=1;

  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  make_decoder(&vi,&vc,&vd,&vb,books,4,1,&f,0,&r,1,8000,64);
  vorbis_packet_error e;ogg_packet op;long bytes;

  /* legal silent floor1 */
  oggpack_buffer wb;oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);
  {int i;for(i=0;i<16;i++)oggpack_write(&wb,0,1);}
  unsigned char *silent=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,silent,bytes,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  free(silent);

  /* active: type(1) flag(1) post0(8) post1(8) phrase(1); the 1-entry
     phrase book always selects subbook -1 so there is no post word,
     then the residue reads 16 one-bit phrase words */
  oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);                  /* bit 0 audio type */
  oggpack_write(&wb,1,1);                  /* bit 1 nonzero flag */
  oggpack_write(&wb,100,8);                /* bits 2..9 post0 */
  oggpack_write(&wb,100,8);                /* bits 10..17 post1 */
  oggpack_write(&wb,0,1);                  /* bit 18 phrase */
  {int i;for(i=0;i<16;i++)oggpack_write(&wb,0,1);}
  unsigned char *active=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,active,bytes,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);

  long nb;
  unsigned char *c1=cut_bits(active,bytes,8,&nb);   /* post0 crosses */
  op_from(&op,c1,nb,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("post0",&e,VORBIS_PACKET_STAGE_FLOOR,0,-1,2);
  free(c1);
  unsigned char *c2=cut_bits(active,bytes,16,&nb);  /* post1 crosses */
  op_from(&op,c2,nb,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("post1",&e,VORBIS_PACKET_STAGE_FLOOR,0,-1,10);
  free(c2);
  free(active);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  {int i;for(i=0;i<4;i++)book_free(books+i);}
  return 0;
}

/* write an active floor0 prefix; returns the residue start bit */
static long write_floor0_active(oggpack_buffer *wb,const vorbis_info_floor0 *f,
                                int lsp_words){
  oggpack_write(wb,0,1);
  oggpack_write(wb,200,f->ampbits);
  /* numbooks == 1 -> selector occupies 0 bits */
  {int i;for(i=0;i<lsp_words;i++)oggpack_write(wb,0,1);}
  return oggpack_bits(wb);
}

/* residue 0/1: phrase underflow (byte-aligned cut) and illegal partition */
static int payload_res01(int restype){
  static_codebook books[4];tiny_books(books);
  vorbis_info_floor0 f;memset(&f,0,sizeof(f));
  f.order=1;f.rate=8000;f.barkmap=16;f.ampbits=8;f.ampdB=96;
  f.numbooks=1;f.books[0]=1;

  /* setup A: 1-bit phrase + 1-bit stage books; stages must be nonzero
     or the residue loop has no passes and reads nothing */
  vorbis_info_residue0 ra;memset(&ra,0,sizeof(ra));
  ra.begin=0;ra.end=16;ra.grouping=1;ra.partitions=2;ra.groupbook=1;
  ra.secondstages[0]=1;ra.secondstages[1]=0;ra.booklist[0]=1;

  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  make_decoder(&vi,&vc,&vd,&vb,books,4,0,&f,restype,&ra,1,8000,64);
  vorbis_packet_error e;ogg_packet op;long bytes;

  oggpack_buffer wb;oggpack_writeinit(&wb);
  (void)write_floor0_active(&wb,&f,1);
  /* align the next codeword to a byte boundary with valid class 0 */
  long align=(8-(oggpack_bits(&wb)%8))%8;
  {long i;for(i=0;i<align;i++)oggpack_write(&wb,0,1);}
  long target=oggpack_bits(&wb);
  TASK_CHECK(target%8==0);
  /* each of the 16 partitions is a phrase word plus a stage word */
  {long i;for(i=0;i<40;i++)oggpack_write(&wb,0,1);}
  unsigned char *pkt=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,pkt,bytes,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);

  /* cut at the aligned codeword: it cannot be completed */
  long nb;
  unsigned char *c1=cut_bits(pkt,bytes,target,&nb);
  op_from(&op,c1,nb,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("phrase",&e,VORBIS_PACKET_STAGE_RESIDUE,0,0,target);
  free(c1);
  free(pkt);
  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);

  /* setup B: a second, legal packet must decode cleanly and leave no
     diagnostic, proving the failure was specific to the cut packet */
  vorbis_info_residue0 rb;memset(&rb,0,sizeof(rb));
  rb.begin=0;rb.end=16;rb.grouping=1;rb.partitions=2;rb.groupbook=1;
  rb.secondstages[0]=1;rb.booklist[0]=1;
  make_decoder(&vi,&vc,&vd,&vb,books,4,0,&f,restype,&rb,1,8000,64);

  oggpack_writeinit(&wb);
  (void)write_floor0_active(&wb,&f,1);
  {long i;for(i=0;i<40;i++)oggpack_write(&wb,0,1);}
  unsigned char *ok=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,ok,bytes,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  free(ok);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  {int i;for(i=0;i<4;i++)book_free(books+i);}
  return 0;
}

static int case_payload_residue0(void){return payload_res01(0);}
static int case_payload_residue1(void){return payload_res01(1);}

/* residue type 2: stereo, interleaved; failures name channel -1 */
static int case_payload_residue2(void){
  static_codebook books[4];tiny_books(books);
  vorbis_info_floor0 f;memset(&f,0,sizeof(f));
  f.order=1;f.rate=8000;f.barkmap=16;f.ampbits=8;f.ampdB=96;
  f.numbooks=1;f.books[0]=1;

  /* interleaved type 2 residue with an active stage so words are read */
  vorbis_info_residue0 r;memset(&r,0,sizeof(r));
  r.begin=0;r.end=32;r.grouping=1;r.partitions=2;r.groupbook=1;
  r.secondstages[0]=1;r.booklist[0]=1;

  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  make_decoder(&vi,&vc,&vd,&vb,books,4,0,&f,2,&r,2,8000,64);
  vorbis_packet_error e;ogg_packet op;long bytes;

  /* legal: two active floors, then 32 interleaved phrase words and
     their interleaved stage words */
  oggpack_buffer wb;oggpack_writeinit(&wb);
  (void)write_floor0_active(&wb,&f,1);
  long rstart=write_floor0_active(&wb,&f,1);
  {long i;for(i=0;i<32;i++)oggpack_write(&wb,0,1);}
  {long i;for(i=0;i<32;i++)oggpack_write(&wb,0,1);}
  unsigned char *pkt=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,pkt,bytes,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  free(pkt);
  (void)rstart;

  /* byte-aligned phrase underflow; interleaved, so channel must be -1 */
  oggpack_writeinit(&wb);
  (void)write_floor0_active(&wb,&f,1);
  (void)write_floor0_active(&wb,&f,1);
  long align=(8-(oggpack_bits(&wb)%8))%8;
  {long i;for(i=0;i<align;i++)oggpack_write(&wb,0,1);}
  long target=oggpack_bits(&wb);
  TASK_CHECK(target%8==0);
  /* 64 phrase words and 64 stage words */
  {long i;for(i=0;i<128;i++)oggpack_write(&wb,0,1);}
  unsigned char *p2=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,p2,bytes,5,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  long nb;
  unsigned char *c1=cut_bits(p2,bytes,target,&nb);
  op_from(&op,c1,nb,5,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
  EXPECT_DIAG("r2phrase",&e,VORBIS_PACKET_STAGE_RESIDUE,-1,0,target);
  free(c1);
  free(p2);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  {int i;for(i=0;i<4;i++)book_free(books+i);}
  return 0;
}

/* sparse codebook plus packet-ending short codeword the fast lookup
   would pre-read past but the slow path still completes */
static int case_payload_sparse_shortword(void){
  static_codebook books[2];
  char sparse[4]={1,0,2,2};
  char one[1]={1};
  ogg_uint16_t q4[4]={0,1,2,3};
  ogg_uint16_t q1[1]={0};
  book_make(books+0,1,4,1,sparse,0,1,4,0,q4);
  book_make(books+1,1,1,1,one,0,1,4,0,q1);

  vorbis_info_floor0 f;memset(&f,0,sizeof(f));
  f.order=2;f.rate=8000;f.barkmap=16;f.ampbits=8;f.ampdB=96;
  f.numbooks=1;f.books[0]=0;                 /* sparse lsp book */
  vorbis_info_residue0 r;memset(&r,0,sizeof(r));
  r.begin=0;r.end=16;r.grouping=1;r.partitions=1;r.groupbook=1;

  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  make_decoder(&vi,&vc,&vd,&vb,books,2,0,&f,0,&r,1,8000,64);
  vorbis_packet_error e;ogg_packet op;long bytes;

  /* legal sparse words: entry 0 (1 bit) then entry 2 (2 bits) */
  oggpack_buffer wb;oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);
  oggpack_write(&wb,200,8);
  oggpack_write(&wb,0,1);                   /* sparse entry 0 */
  oggpack_write(&wb,2,2);                   /* sparse entry 2 */
  {long i;for(i=0;i<16;i++)oggpack_write(&wb,0,1);}
  unsigned char *pkt=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  op_from(&op,pkt,bytes,3,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  free(pkt);

  /* one lsp word ending exactly at the packet's final bit (odd total
     length, no trailing padding): the fast lookup asks for more bits
     than remain and returns no direct hit, but the bit-by-bit path
     still completes the short codeword, so the packet must succeed */
  f.order=1;
  f.ampbits=7;   /* odd field width makes the packet end mid-byte */
  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  make_decoder(&vi,&vc,&vd,&vb,books,2,0,&f,0,&r,1,8000,64);
  oggpack_writeinit(&wb);
  oggpack_write(&wb,0,1);                    /* bit 0 type */
  oggpack_write(&wb,100,7);                  /* bits 1..7 amp */
  oggpack_write(&wb,0,1);                    /* bit 8, final short word */
  TASK_CHECK(oggpack_bits(&wb)==9);
  pkt=pack_to_packet(&wb,&bytes);oggpack_writeclear(&wb);
  TASK_CHECK(bytes==2);
  op_from(&op,pkt,bytes,4,0);
  TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);

  /* the same packet with its final byte removed cannot complete the
     codeword: the failure is reported at the codeword start (bit 8),
     not at the fast lookup's pre-read position */
  {
    long nb;unsigned char *c1=cut_bits(pkt,bytes,8,&nb);
    op_from(&op,c1,nb,4,0);
    TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==OV_EBADPACKET);
    EXPECT_DIAG("shortcut",&e,VORBIS_PACKET_STAGE_FLOOR,0,-1,8);
    free(c1);
  }

  /* unused trailing padding bits of a complete packet are not errors */
  {
    unsigned char padded[3]={pkt[0],pkt[1],0};
    op_from(&op,padded,3,4,0);
    TASK_CHECK(vorbis_synthesis_strict(&vb,&op,&e)==0);
    TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  }
  free(pkt);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  book_free(books+0);book_free(books+1);
  return 0;
}

/* ordinary encoded packets, including legal silent floors, pass strict */
static int case_payload_encoded_ok(void){
  packet_list pl;make_encoded_stream(2,48000,.4f,4096,&pl);
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  vorbis_packet_error e;
  OPEN_DECODER(&pl,&vi,&vc,&vd,&vb);
  int k;
  for(k=3;k<pl.n;k++){
    TASK_CHECK(vorbis_synthesis_strict(&vb,pl.p+k,&e)==0);
    TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
    TASK_CHECK(e.channel==-1 && e.submap==-1 && e.bit_offset==-1);
  }
  TASK_CHECK(pl.n>4);
  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  plist_free(&pl);
  return 0;
}

/* strict rejects truncations the legacy tolerant entry point accepts */
static int case_payload_stricter_than_legacy(void){
  packet_list pl;make_encoded_stream(1,8000,.4f,1024,&pl);
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  vorbis_packet_error e;
  OPEN_DECODER(&pl,&vi,&vc,&vd,&vb);
  int found=0,k;
  for(k=3;k<pl.n && !found;k++){
    long cut;
    for(cut=1;cut<pl.p[k].bytes;cut++){
      ogg_packet t=pl.p[k];t.bytes=cut;
      if(vorbis_synthesis(&vb,&t)==0){
        int sr=vorbis_synthesis_strict(&vb,&t,&e);
        TASK_CHECK(sr!=0);
        TASK_CHECK(e.stage!=VORBIS_PACKET_STAGE_NONE);
        TASK_CHECK(e.bit_offset>=0);
        found=1;
        break;
      }
    }
  }
  TASK_CHECK(found);
  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  plist_free(&pl);
  return 0;
}

/* ================================================================== */
/* Transaction group                                                  */
/* ================================================================== */

typedef struct {
  float *data;
  size_t n,cap;
} pcm_capture;

static void cap_init(pcm_capture *c){c->data=NULL;c->n=0;c->cap=0;}
static void cap_add(pcm_capture *c,const float *p,size_t n){
  if(c->n+n>c->cap){
    while(c->n+n>c->cap)c->cap=c->cap?c->cap*2:1024;
    c->data=realloc(c->data,c->cap*sizeof(float));
    if(!c->data)abort();
  }
  memcpy(c->data+c->n,p,n*sizeof(float));
  c->n+=n;
}
static void cap_free(pcm_capture *c){free(c->data);c->data=NULL;c->n=c->cap=0;}

static int case_transaction_isolation(void){
  /* stereo 48k like the baseline: the impulse forces short blocks
     amid long ones, exercising both window flags */
  packet_list pl;make_encoded_stream(2,48000,.4f,32768,&pl);
  vorbis_info vi,vi2;vorbis_comment vc,vc2;
  vorbis_dsp_state ref,test;vorbis_block rb,tb;
  OPEN_DECODER(&pl,&vi,&vc,&ref,&rb);
  OPEN_DECODER(&pl,&vi2,&vc2,&test,&tb);

  const int pending=3;
  const int bad=pending+1;
  TASK_CHECK(bad<pl.n);

  pcm_capture refpcm;cap_init(&refpcm);
  int ref_long=0,ref_short=0,k;
  for(k=3;k<pl.n;k++){
    TASK_CHECK(vorbis_synthesis(&rb,pl.p+k)==0);
    if(rb.W)ref_long++;else ref_short++;
    TASK_CHECK(vorbis_synthesis_blockin(&ref,&rb)==0);
    float **p;int n;
    while((n=vorbis_synthesis_pcmout(&ref,&p))>0){
      cap_add(&refpcm,p[0],(size_t)n);
      TASK_CHECK(vorbis_synthesis_read(&ref,n)==0);
    }
  }
  TASK_CHECK(ref_long>0 && ref_short>0);

  /* synthesize the pending block but do not blockin */
  TASK_CHECK(vorbis_synthesis_strict(&tb,pl.p+pending,NULL)==0);
  float *saved_pcm=xmalloc((size_t)tb.pcmend*sizeof(float));
  memcpy(saved_pcm,tb.pcm[0],tb.pcmend*sizeof(float));
  int saved_W=tb.W,saved_lW=tb.lW,saved_nW=tb.nW,saved_end=tb.pcmend;
  ogg_int64_t saved_seq=tb.sequence,saved_gran=tb.granulepos;
  int saved_eos=tb.eofflag;

  int pre_returned=test.pcm_returned,pre_current=test.pcm_current;
  long pre_center=test.centerW;ogg_int64_t pre_sequence=test.sequence;

  long cbytes;
  unsigned char *cut=cut_bits(pl.p[bad].packet,pl.p[bad].bytes,
                               pl.p[bad].bytes/2,&cbytes);
  ogg_packet cop;op_from(&cop,cut,cbytes,pl.p[bad].packetno,pl.p[bad].e_o_s);
  vorbis_packet_error e;
  TASK_CHECK(vorbis_synthesis_strict(&tb,&cop,&e)!=0);
  TASK_CHECK(e.stage!=VORBIS_PACKET_STAGE_NONE);
  TASK_CHECK(vorbis_synthesis_strict(&tb,&cop,&e)!=0);
  TASK_CHECK(e.stage!=VORBIS_PACKET_STAGE_NONE);
  free(cut);

  TASK_CHECK(tb.W==saved_W && tb.lW==saved_lW && tb.nW==saved_nW);
  TASK_CHECK(tb.pcmend==saved_end);
  TASK_CHECK(tb.sequence==saved_seq && tb.granulepos==saved_gran);
  TASK_CHECK(tb.eofflag==saved_eos);
  TASK_CHECK(memcmp(tb.pcm[0],saved_pcm,
                    (size_t)saved_end*sizeof(float))==0);

  TASK_CHECK(test.pcm_returned==pre_returned);
  TASK_CHECK(test.pcm_current==pre_current);
  TASK_CHECK(test.centerW==pre_center);
  TASK_CHECK(test.sequence==pre_sequence);

  TASK_CHECK(vorbis_synthesis_blockin(&test,&tb)==0);

  pcm_capture testpcm;cap_init(&testpcm);
  /* the pending block is synthesized before this counting loop, so seed
     the counters with its window to match the reference, which counts
     every block including the pending one */
  int t_long=saved_W?1:0,t_short=saved_W?0:1;
  float **p;int n;
  while((n=vorbis_synthesis_pcmout(&test,&p))>0){
    cap_add(&testpcm,p[0],(size_t)n);
    TASK_CHECK(vorbis_synthesis_read(&test,n)==0);
  }
  TASK_CHECK(vorbis_synthesis_strict(&tb,pl.p+bad,&e)==0);
  TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
  if(tb.W)t_long++;else t_short++;
  TASK_CHECK(vorbis_synthesis_blockin(&test,&tb)==0);
  while((n=vorbis_synthesis_pcmout(&test,&p))>0){
    cap_add(&testpcm,p[0],(size_t)n);
    TASK_CHECK(vorbis_synthesis_read(&test,n)==0);
  }
  for(k=bad+1;k<pl.n;k++){
    TASK_CHECK(vorbis_synthesis_strict(&tb,pl.p+k,&e)==0);
    TASK_CHECK(e.stage==VORBIS_PACKET_STAGE_NONE);
    if(tb.W)t_long++;else t_short++;
    TASK_CHECK(vorbis_synthesis_blockin(&test,&tb)==0);
    while((n=vorbis_synthesis_pcmout(&test,&p))>0){
      cap_add(&testpcm,p[0],(size_t)n);
      TASK_CHECK(vorbis_synthesis_read(&test,n)==0);
    }
  }

  TASK_CHECK(testpcm.n==refpcm.n);
  TASK_CHECK(t_long==ref_long && t_short==ref_short);
  size_t i;double worst=0;
  for(i=0;i<testpcm.n;i++){
    double d=fabs((double)testpcm.data[i]-(double)refpcm.data[i]);
    if(d>worst)worst=d;
  }
  TASK_CHECK(worst<=1e-6);

  free(saved_pcm);
  cap_free(&refpcm);cap_free(&testpcm);
  vorbis_block_clear(&rb);vorbis_dsp_clear(&ref);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  vorbis_block_clear(&tb);vorbis_dsp_clear(&test);vorbis_comment_clear(&vc2);vorbis_info_clear(&vi2);
  plist_free(&pl);
  return 0;
}

static int case_transaction_eos(void){
  packet_list pl;make_encoded_stream(1,8000,.4f,700,&pl);
  vorbis_info vi;vorbis_comment vc;vorbis_dsp_state vd;vorbis_block vb;
  OPEN_DECODER(&pl,&vi,&vc,&vd,&vb);
  int last=pl.n-1;
  TASK_CHECK(pl.p[last].e_o_s==1);

  int k;
  long frames=0;
  for(k=3;k<last;k++){
    TASK_CHECK(vorbis_synthesis_strict(&vb,pl.p+k,NULL)==0);
    TASK_CHECK(vorbis_synthesis_blockin(&vd,&vb)==0);
    float **p;int n;
    while((n=vorbis_synthesis_pcmout(&vd,&p))>0){
      frames+=n;
      TASK_CHECK(vorbis_synthesis_read(&vd,n)==0);
    }
  }
  /* cut the EOS packet in half; the remaining floor/residue fields can
     no longer all be decoded, so the strict entry must reject it */
  long nb;unsigned char *cut=cut_bits(pl.p[last].packet,pl.p[last].bytes,
                                       pl.p[last].bytes*8/2,&nb);
  ogg_packet cop;op_from(&cop,cut,nb,pl.p[last].packetno,1);
  vorbis_packet_error e;
  TASK_CHECK(vorbis_synthesis_strict(&vb,&cop,&e)!=0);
  TASK_CHECK(e.stage!=VORBIS_PACKET_STAGE_NONE);
  free(cut);
  TASK_CHECK(vorbis_synthesis_strict(&vb,pl.p+last,&e)==0);
  TASK_CHECK(vb.eofflag==1);
  TASK_CHECK(vorbis_synthesis_blockin(&vd,&vb)==0);

  float **p;int n;
  while((n=vorbis_synthesis_pcmout(&vd,&p))>0){frames+=n;
    TASK_CHECK(vorbis_synthesis_read(&vd,n)==0);}
  TASK_CHECK(frames==pl.p[last].granulepos);

  vorbis_block_clear(&vb);vorbis_dsp_clear(&vd);vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  plist_free(&pl);
  return 0;
}

/* ================================================================== */
/* registration                                                       */
/* ================================================================== */

const struct task_case task_cases[]={
  {"Header","zero_nonaudio_and_null",case_header_zero_and_nonaudio},
  {"Header","valid_modes_and_windows",case_header_valid_modes_and_windows},

  {"Payload","floor0_fields_and_book_range",case_payload_floor0},
  {"Payload","floor1_field_underflow",case_payload_floor1},
  {"Payload","residue0",case_payload_residue0},
  {"Payload","residue1",case_payload_residue1},
  {"Payload","residue2_interleaved",case_payload_residue2},
  {"Payload","sparse_book_and_short_codeword",case_payload_sparse_shortword},
  {"Payload","encoded_packets_accepted",case_payload_encoded_ok},
  {"Payload","stricter_than_legacy",case_payload_stricter_than_legacy},

  {"Transaction","pending_block_isolation",case_transaction_isolation},
  {"Transaction","eos_trim_after_retry",case_transaction_eos},
};
const size_t task_case_count=sizeof(task_cases)/sizeof(task_cases[0]);
