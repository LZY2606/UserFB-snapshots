/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE OggTheora SOFTWARE CODEC SOURCE CODE.   *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 * THE Theora SOURCE CODE IS COPYRIGHT (C) 2002-2009                *
 * by the Xiph.Org Foundation https://xiph.org/                     *
 *                                                                  *
 ********************************************************************

  function: regression tests for th_decode_fork()

 ********************************************************************/

#include <theora/theoraenc.h>
#include <theora/theoradec.h>
#include <ogg/ogg.h>
#include "check.h"
#include "decint.h"
#include <stdlib.h>
#include <string.h>

#define TEST_W 64
#define TEST_H 48
#define TEST_NFRAMES 10
#define TEST_FORK_AT 4
#define TEST_MAX_VIDEO 32

/*A deep-copied encoded packet; the encoder's own buffers are not retained.*/
typedef struct{
  unsigned char *data;
  long           bytes;
  ogg_int64_t    granpos;
  int            b_o_s;
  int            e_o_s;
  ogg_int64_t    packetno;
}test_pkt;

typedef struct{
  test_pkt *pkts;
  int       npkts;
  int       nheaders;
}test_stream;

/*An image whose pixels are owned by the test, copied out of a decoder.*/
typedef struct{
  unsigned char *plane[3];
  th_img_plane   desc[3];
}test_image;

static void test_fill_frame(th_ycbcr_buffer _in,int _f,int _variant){
  int i;
  unsigned char *y;
  unsigned char *u;
  unsigned char *v;
  y=_in[0].data;
  u=_in[1].data;
  v=_in[2].data;
  for(i=0;i<TEST_W*TEST_H;i++){
    y[i]=(unsigned char)(40+(i%TEST_W)/2+(i/TEST_W)/3+_f*5+_variant*17);
  }
  for(i=0;i<(TEST_W/2)*(TEST_H/2);i++){
    u[i]=(unsigned char)(100+i%13+_f*3+_variant*7);
    v[i]=(unsigned char)(160-i%11-_f*2+_variant*11);
  }
}

/*Encodes TEST_NFRAMES frames, optionally inserting duplicate packets.
  Every emitted packet is deep-copied so the test never relies on encoder
   storage outliving the call.*/
static int test_stream_build(test_stream *_st,int _variant,int _dup_at,
 int _dup_count){
  th_info        info;
  th_comment     comment;
  th_enc_ctx    *enc;
  th_ycbcr_buffer input;
  unsigned char  y[TEST_W*TEST_H];
  unsigned char  u[(TEST_W/2)*(TEST_H/2)];
  unsigned char  v[(TEST_W/2)*(TEST_H/2)];
  ogg_packet     op;
  int            cap;
  int            f;
  int            rc;
  memset(_st,0,sizeof(*_st));
  cap=16;
  _st->pkts=(test_pkt *)malloc((size_t)cap*sizeof(*_st->pkts));
  if(_st->pkts==NULL)return 1;
  th_info_init(&info);
  th_comment_init(&comment);
  info.frame_width=info.pic_width=TEST_W;
  info.frame_height=info.pic_height=TEST_H;
  info.fps_numerator=25;
  info.fps_denominator=1;
  info.aspect_numerator=info.aspect_denominator=1;
  info.pixel_fmt=TH_PF_420;
  info.quality=42;
  info.keyframe_granule_shift=6;
  enc=th_encode_alloc(&info);
  TASK_CHECK(enc!=NULL);
  input[0]=(th_img_plane){TEST_W,TEST_H,TEST_W,y};
  input[1]=(th_img_plane){TEST_W/2,TEST_H/2,TEST_W/2,u};
  input[2]=(th_img_plane){TEST_W/2,TEST_H/2,TEST_W/2,v};
  while(th_encode_flushheader(enc,&comment,&op)>0){
    test_pkt *tp;
    if(_st->npkts>=cap){
      cap*=2;
      _st->pkts=(test_pkt *)realloc(_st->pkts,(size_t)cap*sizeof(*_st->pkts));
      TASK_CHECK(_st->pkts!=NULL);
    }
    tp=&_st->pkts[_st->npkts++];
    tp->data=(unsigned char *)malloc((size_t)op.bytes+1);
    TASK_CHECK(tp->data!=NULL);
    memcpy(tp->data,op.packet,op.bytes);
    tp->bytes=op.bytes;
    tp->granpos=op.granulepos;
    tp->b_o_s=op.b_o_s;
    tp->e_o_s=op.e_o_s;
    tp->packetno=op.packetno;
  }
  _st->nheaders=_st->npkts;
  for(f=0;f<TEST_NFRAMES;f++){
    int dup;
    dup=(f==_dup_at)?_dup_count:0;
    if(dup>0){
      rc=th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&dup,sizeof(dup));
      TASK_CHECK(rc==0);
    }
    test_fill_frame(input,f,_variant);
    rc=th_encode_ycbcr_in(enc,input);
    TASK_CHECK(rc==0);
    while(th_encode_packetout(enc,f==TEST_NFRAMES-1,&op)>0){
      test_pkt *tp;
      if(_st->npkts>=cap){
        cap*=2;
        _st->pkts=(test_pkt *)realloc(_st->pkts,(size_t)cap*sizeof(*_st->pkts));
        TASK_CHECK(_st->pkts!=NULL);
      }
      tp=&_st->pkts[_st->npkts++];
      tp->data=(unsigned char *)malloc((size_t)op.bytes+1);
      TASK_CHECK(tp->data!=NULL);
      if(op.bytes>0)memcpy(tp->data,op.packet,op.bytes);
      tp->bytes=op.bytes;
      tp->granpos=op.granulepos;
      tp->b_o_s=op.b_o_s;
      tp->e_o_s=op.e_o_s;
      tp->packetno=op.packetno;
    }
  }
  th_encode_free(enc);
  th_info_clear(&info);
  th_comment_clear(&comment);
  return 0;
}

static void test_stream_free(test_stream *_st){
  int i;
  for(i=0;i<_st->npkts;i++)free(_st->pkts[i].data);
  free(_st->pkts);
  memset(_st,0,sizeof(*_st));
}

static void test_pkt_to_ogg(const test_pkt *_tp,ogg_packet *_op){
  memset(_op,0,sizeof(*_op));
  _op->packet=_tp->data;
  _op->bytes=_tp->bytes;
  _op->granulepos=_tp->granpos;
  _op->b_o_s=_tp->b_o_s;
  _op->e_o_s=_tp->e_o_s;
  _op->packetno=_tp->packetno;
}

/*Allocates a decoder from a stream's headers, then frees the setup info
   immediately: forking must not depend on it staying alive.*/
static int test_dec_alloc(const test_stream *_st,th_dec_ctx **_out){
  th_info         info;
  th_comment      comment;
  th_setup_info  *setup;
  th_dec_ctx     *dec;
  int             i;
  int             pp;
  th_info_init(&info);
  th_comment_init(&comment);
  setup=NULL;
  for(i=0;i<_st->nheaders;i++){
    ogg_packet op;
    test_pkt_to_ogg(&_st->pkts[i],&op);
    TASK_CHECK(th_decode_headerin(&info,&comment,&setup,&op)>0);
  }
  TASK_CHECK(setup!=NULL);
  dec=th_decode_alloc(&info,setup);
  TASK_CHECK(dec!=NULL);
  th_setup_free(setup);
  pp=0;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_PPLEVEL,&pp,sizeof(pp))==0);
  th_info_clear(&info);
  th_comment_clear(&comment);
  *_out=dec;
  return 0;
}

/*Feeds one video packet and returns the decoder's granule position.*/
static int test_decode_one(th_dec_ctx *_dec,const test_pkt *_tp,
 ogg_int64_t *_gp){
  ogg_packet op;
  test_pkt_to_ogg(_tp,&op);
  return th_decode_packetin(_dec,&op,_gp);
}

/*Deep-copies the pixels of a decoder output into test-owned storage.*/
static int test_image_copy(test_image *_dst,const th_ycbcr_buffer _src){
  int pli;
  memset(_dst,0,sizeof(*_dst));
  for(pli=0;pli<3;pli++){
    size_t sz;
    int    row;
    sz=(size_t)_src[pli].width*(size_t)_src[pli].height;
    _dst->plane[pli]=(unsigned char *)malloc(sz);
    if(_dst->plane[pli]==NULL)return 1;
    _dst->desc[pli].width=_src[pli].width;
    _dst->desc[pli].height=_src[pli].height;
    _dst->desc[pli].stride=_src[pli].width;
    _dst->desc[pli].data=_dst->plane[pli];
    for(row=0;row<_src[pli].height;row++){
      memcpy(_dst->plane[pli]+row*(ptrdiff_t)_src[pli].width,
       _src[pli].data+row*(ptrdiff_t)_src[pli].stride,
       (size_t)_src[pli].width);
    }
  }
  return 0;
}

static void test_image_free(test_image *_img){
  int pli;
  for(pli=0;pli<3;pli++){
    free(_img->plane[pli]);
    _img->plane[pli]=NULL;
  }
}

/*Plane-by-plane, row-by-row pixel comparison against any th_ycbcr_buffer
   (decoder output or a copied test image).*/
static int test_image_equals_buffer(const test_image *_a,
 const th_ycbcr_buffer _b){
  int pli;
  for(pli=0;pli<3;pli++){
    int row;
    if(_a->desc[pli].width!=_b[pli].width||
     _a->desc[pli].height!=_b[pli].height)return 0;
    for(row=0;row<_b[pli].height;row++){
      if(memcmp(_a->plane[pli]+row*(ptrdiff_t)_a->desc[pli].stride,
       _b[pli].data+row*(ptrdiff_t)_b[pli].stride,
       (size_t)_b[pli].width)!=0)return 0;
    }
  }
  return 1;
}

static int test_buffers_equal(const th_ycbcr_buffer _a,
 const th_ycbcr_buffer _b){
  int pli;
  for(pli=0;pli<3;pli++){
    int row;
    if(_a[pli].width!=_b[pli].width||_a[pli].height!=_b[pli].height)return 0;
    for(row=0;row<_a[pli].height;row++){
      if(memcmp(_a[pli].data+row*(ptrdiff_t)_a[pli].stride,
       _b[pli].data+row*(ptrdiff_t)_b[pli].stride,
       (size_t)_a[pli].width)!=0)return 0;
    }
  }
  return 1;
}

static int test_plane_addresses_equal(const th_ycbcr_buffer _a,
 const th_ycbcr_buffer _b){
  return _a[0].data==_b[0].data&&_a[1].data==_b[1].data&&
   _a[2].data==_b[2].data;
}

/*A full sequential decode used as the independent oracle.*/
typedef struct{
  ogg_int64_t gp[TEST_MAX_VIDEO];
  int         rc[TEST_MAX_VIDEO];
  test_image  img[TEST_MAX_VIDEO];
  int         n;
}test_reference;

static int test_reference_build(const test_stream *_st,test_reference *_ref){
  th_dec_ctx *dec;
  int         i;
  memset(_ref,0,sizeof(*_ref));
  TASK_CHECK(test_dec_alloc(_st,&dec)==0);
  for(i=_st->nheaders;i<_st->npkts;i++){
    th_ycbcr_buffer out;
    ogg_int64_t      gp;
    int              rc;
    int              idx;
    rc=test_decode_one(dec,&_st->pkts[i],&gp);
    TASK_CHECK(rc==0||rc==TH_DUPFRAME);
    idx=_ref->n++;
    TASK_CHECK(idx<TEST_MAX_VIDEO);
    _ref->rc[idx]=rc;
    _ref->gp[idx]=gp;
    TASK_CHECK(th_decode_ycbcr_out(dec,out)==0);
    TASK_CHECK(test_image_copy(&_ref->img[idx],out)==0);
  }
  th_decode_free(dec);
  return 0;
}

static void test_reference_free(test_reference *_ref){
  int i;
  for(i=0;i<_ref->n;i++)test_image_free(&_ref->img[i]);
}

/*------------------------------ branches ----------------------------------*/

/*Fork after a shared prefix, then run identical suffixes against the
   sequential oracle, and divergent suffixes (including 0-byte duplicate
   packets) interleaved between sibling branches.*/
static int case_branches_diverge(void){
  test_stream     st;
  test_reference  ref;
  th_dec_ctx     *base;
  th_dec_ctx     *b1;
  th_dec_ctx     *b2;
  th_ycbcr_buffer out;
  ogg_int64_t     gp;
  int             i;
  int             rc;
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&base)==0);
  for(i=0;i<TEST_FORK_AT;i++){
    rc=test_decode_one(base,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==0||rc==TH_DUPFRAME);
  }
  b1=th_decode_fork(base);
  b2=th_decode_fork(base);
  TASK_CHECK(b1!=NULL&&b2!=NULL);
  /*The suffix packets are real inter frames: only frame 0 is a keyframe.*/
  {
    ogg_packet op;
    test_pkt_to_ogg(&st.pkts[st.nheaders+TEST_FORK_AT],&op);
    TASK_CHECK(th_packet_iskeyframe(&op)==0);
  }
  for(i=TEST_FORK_AT;i<ref.n;i++){
    th_ycbcr_buffer img1;
    th_ycbcr_buffer img2;
    ogg_int64_t     gp1;
    ogg_int64_t     gp2;
    int             rc1;
    int             rc2;
    /*Branch 1: the normal suffix, interleaved with branch 2's work.*/
    rc1=test_decode_one(b1,&st.pkts[st.nheaders+i],&gp1);
    TASK_CHECK(rc1==ref.rc[i]);
    TASK_CHECK(gp1==ref.gp[i]);
    TASK_CHECK(th_decode_ycbcr_out(b1,img1)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],img1));
    /*Branch 2: a deliberately different suffix.  After its first normal
       frame, feed a 0-byte duplicate packet and check the clock advances
       while the image is held.*/
    if(i==TEST_FORK_AT){
      th_ycbcr_buffer held;
      ogg_int64_t     gp2b;
      test_pkt        dup;
      ogg_packet      op;
      rc2=test_decode_one(b2,&st.pkts[st.nheaders+i],&gp2);
      TASK_CHECK(rc2==ref.rc[i]&&gp2==ref.gp[i]);
      TASK_CHECK(th_decode_ycbcr_out(b2,img2)==0);
      TASK_CHECK(test_image_equals_buffer(&ref.img[i],img2));
      TASK_CHECK(th_decode_ycbcr_out(b2,held)==0);
      memset(&dup,0,sizeof(dup));
      test_pkt_to_ogg(&dup,&op);
      rc2=th_decode_packetin(b2,&op,&gp2b);
      TASK_CHECK(rc2==TH_DUPFRAME);
      TASK_CHECK(gp2b==gp2+1);
      TASK_CHECK(th_decode_ycbcr_out(b2,out)==0);
      TASK_CHECK(test_buffers_equal(out,held));
    }
    /*Re-check branch 1 after the sibling mutated its own state: its output
       must be untouched by branch 2's divergent suffix.*/
    TASK_CHECK(th_decode_ycbcr_out(b1,out)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],out));
  }
  th_decode_free(b2);
  th_decode_free(b1);
  th_decode_free(base);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*Forks of forks: nested forking must keep producing oracle-identical output
   through several generations.*/
static int case_branches_nested(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *gen0;
  th_dec_ctx    *gen1;
  th_dec_ctx    *gen2;
  th_dec_ctx    *gen3;
  ogg_int64_t    gp;
  int            i;
  int            rc;
  TASK_CHECK(test_stream_build(&st,1,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&gen0)==0);
  for(i=0;i<2;i++){
    rc=test_decode_one(gen0,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==0);
  }
  gen1=th_decode_fork(gen0);
  TASK_CHECK(gen1!=NULL);
  rc=test_decode_one(gen1,&st.pkts[st.nheaders+2],&gp);
  TASK_CHECK(rc==0);
  gen2=th_decode_fork(gen1);
  TASK_CHECK(gen2!=NULL);
  rc=test_decode_one(gen2,&st.pkts[st.nheaders+3],&gp);
  TASK_CHECK(rc==0);
  gen3=th_decode_fork(gen2);
  TASK_CHECK(gen3!=NULL);
  for(i=4;i<ref.n;i++){
    th_ycbcr_buffer img;
    rc=test_decode_one(gen3,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==ref.rc[i]&&gp==ref.gp[i]);
    TASK_CHECK(th_decode_ycbcr_out(gen3,img)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],img));
  }
  /*Each generation must still be independently decodable.*/
  rc=test_decode_one(gen2,&st.pkts[st.nheaders+4],&gp);
  TASK_CHECK(rc==ref.rc[4]&&gp==ref.gp[4]);
  rc=test_decode_one(gen0,&st.pkts[st.nheaders+2],&gp);
  TASK_CHECK(rc==ref.rc[2]&&gp==ref.gp[2]);
  th_decode_free(gen3);
  th_decode_free(gen2);
  th_decode_free(gen1);
  th_decode_free(gen0);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*PREV/GOLD references: aliased to the same image right after a keyframe,
   and pointing at distinct images once inter frames have rotated the
   previous-frame slot.*/
static int case_branches_ref_aliases(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *dec;
  th_dec_ctx    *fork_alias;
  th_dec_ctx    *fork_distinct;
  th_ycbcr_buffer img;
  ogg_int64_t    gp;
  int            i;
  int            rc;
  TASK_CHECK(test_stream_build(&st,2,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&dec)==0);
  rc=test_decode_one(dec,&st.pkts[st.nheaders],&gp);
  TASK_CHECK(rc==0);
  /*After the keyframe GOLD and PREV alias the same slot.*/
  TASK_CHECK(dec->state.ref_frame_idx[OC_FRAME_GOLD]==
   dec->state.ref_frame_idx[OC_FRAME_PREV]);
  fork_alias=th_decode_fork(dec);
  TASK_CHECK(fork_alias!=NULL);
  TASK_CHECK(th_decode_ycbcr_out(fork_alias,img)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[0],img));
  /*Advance until GOLD and PREV reference different stored images.*/
  for(i=1;i<4;i++){
    rc=test_decode_one(dec,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==0);
  }
  TASK_CHECK(dec->state.ref_frame_idx[OC_FRAME_GOLD]!=
   dec->state.ref_frame_idx[OC_FRAME_PREV]);
  fork_distinct=th_decode_fork(dec);
  TASK_CHECK(fork_distinct!=NULL);
  TASK_CHECK(th_decode_ycbcr_out(fork_distinct,img)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[3],img));
  for(i=4;i<ref.n;i++){
    rc=test_decode_one(fork_distinct,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==ref.rc[i]&&gp==ref.gp[i]);
    TASK_CHECK(th_decode_ycbcr_out(fork_distinct,img)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],img));
  }
  th_decode_free(fork_distinct);
  th_decode_free(fork_alias);
  th_decode_free(dec);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*------------------------------ ownership ---------------------------------*/

/*Ancestors and siblings may be freed in arbitrary order; surviving contexts
   keep decoding and can fork again.*/
static int case_ownership_release_ancestors(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *a;
  th_dec_ctx    *b;
  th_dec_ctx    *c;
  th_dec_ctx    *d;
  th_ycbcr_buffer img;
  ogg_int64_t    gp;
  int            rc;
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&a)==0);
  rc=test_decode_one(a,&st.pkts[st.nheaders],&gp);
  TASK_CHECK(rc==0);
  b=th_decode_fork(a);
  TASK_CHECK(b!=NULL);
  rc=test_decode_one(b,&st.pkts[st.nheaders+1],&gp);
  TASK_CHECK(rc==0);
  c=th_decode_fork(b);
  TASK_CHECK(c!=NULL);
  /*Drop the ancestor first, then the sibling.*/
  th_decode_free(a);
  th_decode_free(b);
  /*The grandchild must still work and be allowed to fork again.*/
  rc=test_decode_one(c,&st.pkts[st.nheaders+2],&gp);
  TASK_CHECK(rc==ref.rc[2]&&gp==ref.gp[2]);
  d=th_decode_fork(c);
  TASK_CHECK(d!=NULL);
  rc=test_decode_one(d,&st.pkts[st.nheaders+3],&gp);
  TASK_CHECK(rc==ref.rc[3]&&gp==ref.gp[3]);
  TASK_CHECK(th_decode_ycbcr_out(d,img)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[3],img));
  th_decode_free(c);
  /*d outlives its parent and grandparent; its shared images survive.*/
  rc=test_decode_one(d,&st.pkts[st.nheaders+4],&gp);
  TASK_CHECK(rc==ref.rc[4]&&gp==ref.gp[4]);
  TASK_CHECK(th_decode_ycbcr_out(d,img)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[4],img));
  th_decode_free(d);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*Fresh forks expose identical plane addresses; after a branch advances it
   detaches into private storage without disturbing the other holder.*/
static int case_ownership_shared_then_detach(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *a;
  th_dec_ctx    *b;
  th_ycbcr_buffer ia;
  th_ycbcr_buffer ib;
  ogg_int64_t    gp;
  int            rc;
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&a)==0);
  /*Shared prefix: frames 0, 1 and 2, in order.*/
  {
    int k;
    for(k=0;k<3;k++){
      rc=test_decode_one(a,&st.pkts[st.nheaders+k],&gp);
      TASK_CHECK(rc==ref.rc[k]&&gp==ref.gp[k]);
    }
  }
  b=th_decode_fork(a);
  TASK_CHECK(b!=NULL);
  TASK_CHECK(th_decode_ycbcr_out(a,ia)==0);
  TASK_CHECK(th_decode_ycbcr_out(b,ib)==0);
  TASK_CHECK(test_plane_addresses_equal(ia,ib));
  TASK_CHECK(test_buffers_equal(ia,ib));
  /*Advance only b with the next frame: it must detach, while a's addresses
     stay put.*/
  rc=test_decode_one(b,&st.pkts[st.nheaders+3],&gp);
  TASK_CHECK(rc==ref.rc[3]&&gp==ref.gp[3]);
  TASK_CHECK(th_decode_ycbcr_out(a,ia)==0);
  TASK_CHECK(th_decode_ycbcr_out(b,ib)==0);
  TASK_CHECK(!test_plane_addresses_equal(ia,ib));
  TASK_CHECK(test_image_equals_buffer(&ref.img[3],ib));
  /*Freeing b leaves a's shared image valid and decodable.*/
  th_decode_free(b);
  rc=test_decode_one(a,&st.pkts[st.nheaders+3],&gp);
  TASK_CHECK(rc==ref.rc[3]&&gp==ref.gp[3]);
  TASK_CHECK(th_decode_ycbcr_out(a,ia)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[3],ia));
  th_decode_free(a);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

static void test_stripe_cb(void *_ctx,th_ycbcr_buffer _buf,int _y0,int _y1){
  (void)_ctx;(void)_buf;(void)_y0;(void)_y1;
}

/*NULL input and unsupported configurations (post-processing, stripe
   callback) must fail the fork while leaving the source fully usable.*/
static int case_ownership_unsupported(void){
  test_stream        st;
  th_dec_ctx        *dec;
  th_dec_ctx        *forked;
  th_stripe_callback cb;
  th_ycbcr_buffer    img;
  ogg_int64_t        gp;
  int                pp;
  int                rc;
  TASK_CHECK(th_decode_fork(NULL)==NULL);
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_dec_alloc(&st,&dec)==0);
  rc=test_decode_one(dec,&st.pkts[st.nheaders],&gp);
  TASK_CHECK(rc==0);
  pp=3;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_PPLEVEL,&pp,sizeof(pp))==0);
  forked=th_decode_fork(dec);
  TASK_CHECK(forked==NULL);
  pp=0;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_PPLEVEL,&pp,sizeof(pp))==0);
  cb.ctx=NULL;
  cb.stripe_decoded=test_stripe_cb;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_STRIPE_CB,&cb,sizeof(cb))==0);
  forked=th_decode_fork(dec);
  TASK_CHECK(forked==NULL);
  cb.stripe_decoded=NULL;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_STRIPE_CB,&cb,sizeof(cb))==0);
  /*The source survived both rejected forks and keeps decoding.*/
  rc=test_decode_one(dec,&st.pkts[st.nheaders+1],&gp);
  TASK_CHECK(rc==0);
  forked=th_decode_fork(dec);
  TASK_CHECK(forked!=NULL);
  TASK_CHECK(th_decode_ycbcr_out(forked,img)==0);
  TASK_CHECK(th_decode_ycbcr_out(dec,img)==0);
  th_decode_free(forked);
  th_decode_free(dec);
  test_stream_free(&st);
  return 0;
}

/*------------------------------ timeline ----------------------------------*/

/*Forking before the first video packet is allowed, and the fork reproduces
   the entire sequential timeline (granule positions, granule times, return
   codes and pixels).*/
static int case_timeline_fork_before_first_packet(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *dec;
  th_dec_ctx    *early;
  th_ycbcr_buffer img;
  int            i;
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&dec)==0);
  early=th_decode_fork(dec);
  TASK_CHECK(early!=NULL);
  for(i=0;i<ref.n;i++){
    ogg_int64_t gp;
    double      t_ref;
    double      t_fork;
    int         rc;
    rc=test_decode_one(early,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==ref.rc[i]);
    TASK_CHECK(gp==ref.gp[i]);
    t_ref=th_granule_time(dec,ref.gp[i]);
    t_fork=th_granule_time(early,gp);
    TASK_CHECK(t_ref==t_fork);
    TASK_CHECK(th_decode_ycbcr_out(early,img)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],img));
  }
  th_decode_free(early);
  th_decode_free(dec);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*A fork made right after a packetin reports the same current image and
   granule time as its source, then tracks its own timeline.*/
static int case_timeline_fork_matches_source(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *dec;
  th_dec_ctx    *forked;
  th_ycbcr_buffer dimg;
  th_ycbcr_buffer fimg;
  ogg_int64_t    dgp;
  ogg_int64_t    fgp;
  int            i;
  int            rc;
  TASK_CHECK(test_stream_build(&st,0,-1,0)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  TASK_CHECK(test_dec_alloc(&st,&dec)==0);
  for(i=0;i<=TEST_FORK_AT;i++){
    rc=test_decode_one(dec,&st.pkts[st.nheaders+i],&dgp);
    TASK_CHECK(rc==ref.rc[i]);
  }
  forked=th_decode_fork(dec);
  TASK_CHECK(forked!=NULL);
  TASK_CHECK(th_decode_ycbcr_out(dec,dimg)==0);
  TASK_CHECK(th_decode_ycbcr_out(forked,fimg)==0);
  TASK_CHECK(test_plane_addresses_equal(dimg,fimg));
  TASK_CHECK(test_buffers_equal(dimg,fimg));
  TASK_CHECK(th_granule_time(dec,dgp)==th_granule_time(forked,dgp));
  for(i=TEST_FORK_AT+1;i<ref.n;i++){
    rc=test_decode_one(forked,&st.pkts[st.nheaders+i],&fgp);
    TASK_CHECK(rc==ref.rc[i]&&fgp==ref.gp[i]);
    TASK_CHECK(th_decode_ycbcr_out(forked,fimg)==0);
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],fimg));
  }
  /*The source's clock and image remain where the fork left them.*/
  TASK_CHECK(th_decode_ycbcr_out(dec,dimg)==0);
  TASK_CHECK(test_image_equals_buffer(&ref.img[TEST_FORK_AT],dimg));
  th_decode_free(forked);
  th_decode_free(dec);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

/*Encoder-produced duplicate frames: return codes, held pixels and advancing
   granule clocks must match the sequential oracle across a fork.*/
static int case_timeline_duplicate_frames(void){
  test_stream    st;
  test_reference ref;
  th_dec_ctx    *dec;
  th_dec_ctx    *forked;
  test_image     held;
  th_ycbcr_buffer img;
  ogg_int64_t    gp;
  int            have_held;
  int            saw_dup;
  int            i;
  int            rc;
  /*Frame 3 gets two extra duplicates.*/
  TASK_CHECK(test_stream_build(&st,0,3,2)==0);
  TASK_CHECK(test_reference_build(&st,&ref)==0);
  saw_dup=0;
  for(i=0;i<ref.n;i++)if(ref.rc[i]==TH_DUPFRAME)saw_dup=1;
  TASK_CHECK(saw_dup);
  TASK_CHECK(test_dec_alloc(&st,&dec)==0);
  for(i=0;i<4;i++){
    rc=test_decode_one(dec,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==ref.rc[i]&&gp==ref.gp[i]);
  }
  forked=th_decode_fork(dec);
  TASK_CHECK(forked!=NULL);
  /*Remember the picture at the fork point; duplicate packets must hold it.*/
  TASK_CHECK(th_decode_ycbcr_out(forked,img)==0);
  TASK_CHECK(test_image_copy(&held,img)==0);
  have_held=1;
  for(i=4;i<ref.n;i++){
    rc=test_decode_one(forked,&st.pkts[st.nheaders+i],&gp);
    TASK_CHECK(rc==ref.rc[i]);
    TASK_CHECK(gp==ref.gp[i]);
    TASK_CHECK(th_decode_ycbcr_out(forked,img)==0);
    if(rc==TH_DUPFRAME){
      /*A duplicate keeps the previous picture while the clock moved on.*/
      TASK_CHECK(have_held);
      TASK_CHECK(test_image_equals_buffer(&held,img));
    }
    TASK_CHECK(test_image_equals_buffer(&ref.img[i],img));
    if(have_held)test_image_free(&held);
    TASK_CHECK(test_image_copy(&held,img)==0);
    have_held=1;
  }
  if(have_held)test_image_free(&held);
  th_decode_free(forked);
  th_decode_free(dec);
  test_reference_free(&ref);
  test_stream_free(&st);
  return 0;
}

const struct task_case task_cases[]={
  {"branches","diverge",case_branches_diverge},
  {"branches","nested",case_branches_nested},
  {"branches","ref_aliases",case_branches_ref_aliases},
  {"ownership","release_ancestors",case_ownership_release_ancestors},
  {"ownership","shared_then_detach",case_ownership_shared_then_detach},
  {"ownership","unsupported",case_ownership_unsupported},
  {"timeline","fork_before_first_packet",
   case_timeline_fork_before_first_packet},
  {"timeline","fork_matches_source",case_timeline_fork_matches_source},
  {"timeline","duplicate_frames",case_timeline_duplicate_frames},
};
const size_t task_case_count=
 sizeof(task_cases)/sizeof(task_cases[0]);
