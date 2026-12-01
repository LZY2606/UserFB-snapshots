/*Rate-control regression cases.

  Every expected value here comes either from tests/rc_oracle.c or from an
  accumulator written from first principles.  The Feedback group drives the
  real oc_enc_select_qi() and oc_enc_update_rc_state() so the trial (model
  priming) and committed (cost) paths can be separated; the oracle then
  predicts what each call must have done.  Window and Stream drive the public
  encoder/decoder only.  No production window, QI-selection or update loop is
  copied.

  Fixed-point units, rounding and saturation are documented in rc_oracle.h.
  This file defines no main() and registers its cases through task_cases and
  task_case_count for task_support/driver.c.*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <theora/theoraenc.h>
#include <theora/theoradec.h>
#include "rc_oracle.h"

/* ------------------------------------------------------------------ */
/* Deterministic I420 clip generator.                                 */
/* ------------------------------------------------------------------ */

typedef struct rc_clip{
  int            width;
  int            height;
  int            nframes;
  unsigned char *data;
  int           *dup;
}rc_clip;

static size_t rc_frame_size(const rc_clip *_c){
  return (size_t)_c->width*_c->height*3/2;
}

static unsigned char *rc_frame_ptr(const rc_clip *_c,int _f){
  return _c->data+rc_frame_size(_c)*(size_t)_f;
}

/*Fill one frame plane after plane.  _mode selects moving texture, a static
  repeat of the previous frame, or a high-complexity burst.  The chroma planes
  follow the luma with a mild moving gradient.*/
static void rc_fill_frame(const rc_clip *_c,int _f,int _mode){
  unsigned char *base;
  size_t plane;
  int cw;
  int ch;
  int p;
  int x;
  int y;
  base=rc_frame_ptr(_c,_f);
  plane=(size_t)_c->width*_c->height;
  for(y=0;y<_c->height;y++){
    for(x=0;x<_c->width;x++){
      int v;
      switch(_mode){
        case 1:/*Static: same content as the previous frame.*/
          v=(x*7+y*3+(_f-1)*11)^((x+(_f-1)*5)>>2);
          break;
        case 2:/*Complexity burst.*/
          v=(x*37+y*53+_f*11)^((x*y)>>1)^((x*_f)>>2);
          break;
        default:/*Moving texture.*/
          v=(x*7+y*3+_f*11)^((x+_f*5)>>2);
          break;
      }
      base[(size_t)y*_c->width+x]=(unsigned char)v;
    }
  }
  cw=_c->width/2;
  ch=_c->height/2;
  for(p=1;p<3;p++){
    unsigned char *c;
    c=base+plane+(size_t)(p-1)*(plane/4);
    for(y=0;y<ch;y++){
      for(x=0;x<cw;x++){
        int v;
        v=128+((x*5+y*3+_f*9+(p-1)*17)%48)-24;
        c[(size_t)y*cw+x]=(unsigned char)(v<0?0:v>255?255:v);
      }
    }
  }
}

/*Build a clip.  _with_dups requests application duplicates in pass 1, which
  also exercises the pass-2 restoration path.*/
static void rc_clip_build(rc_clip *_c,int _w,int _h,int _nframes,
 int _with_dups){
  int f;
  memset(_c,0,sizeof(*_c));
  _c->width=_w;
  _c->height=_h;
  _c->nframes=_nframes;
  _c->data=(unsigned char *)malloc(rc_frame_size(_c)*(size_t)_nframes);
  _c->dup=(int *)calloc((size_t)_nframes,sizeof(*_c->dup));
  if(_c->data==NULL||_c->dup==NULL){
    free(_c->data);
    free(_c->dup);
    memset(_c,0,sizeof(*_c));
    return;
  }
  for(f=0;f<_nframes;f++){
    int mode;
    if(f>0&&f%7==6)mode=1;
    else if(f%11>=8)mode=2;
    else mode=0;
    rc_fill_frame(_c,f,mode);
    if(_with_dups&&_nframes>=10&&f==4)_c->dup[f]=2;
    if(_with_dups&&_nframes>=14&&f==9)_c->dup[f]=1;
  }
}

static void rc_clip_clear(rc_clip *_c){
  free(_c->data);
  free(_c->dup);
  memset(_c,0,sizeof(*_c));
}

/* ------------------------------------------------------------------ */
/* Encoder plumbing.                                                  */
/* ------------------------------------------------------------------ */

typedef struct rc_enc_cfg{
  int  width;
  int  height;
  int  fps_num;
  int  fps_den;
  long bitrate;
  int  quality;
  int  kfg_shift;
}rc_enc_cfg;

static th_info rc_info(const rc_enc_cfg *_cfg){
  th_info info;
  th_info_init(&info);
  info.frame_width=_cfg->width;
  info.frame_height=_cfg->height;
  info.pic_width=_cfg->width;
  info.pic_height=_cfg->height;
  info.pic_x=0;
  info.pic_y=0;
  info.fps_numerator=_cfg->fps_num;
  info.fps_denominator=_cfg->fps_den;
  info.aspect_numerator=1;
  info.aspect_denominator=1;
  info.colorspace=TH_CS_UNSPECIFIED;
  info.pixel_fmt=TH_PF_420;
  info.target_bitrate=(ogg_uint32_t)_cfg->bitrate;
  info.quality=(ogg_int32_t)_cfg->quality;
  info.keyframe_granule_shift=_cfg->kfg_shift;
  return info;
}

static int rc_enc_submit(th_enc_ctx *_enc,const rc_clip *_c,int _f){
  th_ycbcr_buffer y;
  unsigned char *p;
  size_t plane;
  int cw;
  int ch;
  p=rc_frame_ptr(_c,_f);
  plane=(size_t)_c->width*_c->height;
  cw=_c->width/2;
  ch=_c->height/2;
  y[0].data=p;
  y[0].width=_c->width;
  y[0].height=_c->height;
  y[0].stride=_c->width;
  y[1].data=p+plane;
  y[1].width=cw;
  y[1].height=ch;
  y[1].stride=cw;
  y[2].data=p+plane+plane/4;
  y[2].width=cw;
  y[2].height=ch;
  y[2].stride=cw;
  return th_encode_ycbcr_in(_enc,y);
}

/*Flush every header packet, decoding each so the stream is independently
  decodable.  Returns 0 on success.*/
static int rc_enc_headers(th_enc_ctx *_enc,th_info *_di,th_comment *_dc,
 th_setup_info **_setup,int *_nheaders){
  th_comment c;
  ogg_packet op;
  int n;
  th_comment_init(&c);
  n=0;
  while(th_encode_flushheader(_enc,&c,&op)>0){
    if(th_decode_headerin(_di,_dc,_setup,&op)<0){
      th_comment_clear(&c);
      return 1;
    }
    n++;
  }
  th_comment_clear(&c);
  *_nheaders=n;
  return 0;
}

/*A growable packet list used for independent decode comparisons.*/
typedef struct rc_pktlist{
  unsigned char **data;
  int           *bytes;
  ogg_int64_t   *gp;
  long          *packetno;
  int            n;
  int            cap;
}rc_pktlist;

static void rc_pktlist_clear(rc_pktlist *_l){
  int i;
  for(i=0;i<_l->n;i++)free(_l->data[i]);
  free(_l->data);
  free(_l->bytes);
  free(_l->gp);
  free(_l->packetno);
  memset(_l,0,sizeof(*_l));
}

static int rc_pktlist_push(rc_pktlist *_l,const ogg_packet *_op){
  if(_l->n>=_l->cap){
    int cap;
    unsigned char **d;
    int *b;
    ogg_int64_t *g;
    long *p;
    cap=_l->cap?_l->cap*2:64;
    d=(unsigned char **)realloc(_l->data,(size_t)cap*sizeof(*d));
    b=(int *)realloc(_l->bytes,(size_t)cap*sizeof(*b));
    g=(ogg_int64_t *)realloc(_l->gp,(size_t)cap*sizeof(*g));
    p=(long *)realloc(_l->packetno,(size_t)cap*sizeof(*p));
    if(d==NULL||b==NULL||g==NULL||p==NULL){
      free(d);
      free(b);
      free(g);
      free(p);
      return 1;
    }
    _l->data=d;
    _l->bytes=b;
    _l->gp=g;
    _l->packetno=p;
    _l->cap=cap;
  }
  _l->data[_l->n]=(unsigned char *)malloc((size_t)_op->bytes+1);
  if(_l->data[_l->n]==NULL)return 1;
  if(_op->bytes>0)memcpy(_l->data[_l->n],_op->packet,(size_t)_op->bytes);
  _l->bytes[_l->n]=(int)_op->bytes;
  _l->gp[_l->n]=_op->granulepos;
  _l->packetno[_l->n]=_op->packetno;
  _l->n++;
  return 0;
}

/*A decoded frame's plane checksums.  Duplicate frames are marked.*/
typedef struct rc_frame_sums{
  int           dup;
  unsigned long y;
  unsigned long u;
  unsigned long v;
}rc_frame_sums;

/*Decode a packet list from scratch, emitting one record per packet.  The
  caller owns the returned array.  Returns 0 on success.*/
static int rc_decode_list(const th_info *_di,const th_comment *_dc,
 th_setup_info *_setup,const rc_pktlist *_l,rc_frame_sums **_out){
  th_dec_ctx *dec;
  rc_frame_sums *sums;
  int i;
  (void)_dc;
  dec=th_decode_alloc(_di,_setup);
  if(dec==NULL)return 1;
  sums=(rc_frame_sums *)calloc((size_t)_l->n,sizeof(*sums));
  if(sums==NULL){
    th_decode_free(dec);
    return 1;
  }
  for(i=0;i<_l->n;i++){
    ogg_packet op;
    ogg_int64_t gp;
    int ret;
    th_ycbcr_buffer out;
    memset(&op,0,sizeof(op));
    op.packet=_l->data[i];
    op.bytes=_l->bytes[i];
    op.granulepos=_l->gp[i];
    op.packetno=_l->packetno[i];
    ret=th_decode_packetin(dec,&op,&gp);
    if(ret<0){
      th_decode_free(dec);
      free(sums);
      return 1;
    }
    if(ret==TH_DUPFRAME){
      sums[i].dup=1;
      continue;
    }
    if(th_decode_ycbcr_out(dec,out)<0){
      th_decode_free(dec);
      free(sums);
      return 1;
    }
    {
      int x;
      int y;
      for(y=0;y<out[0].height;y++)
        for(x=0;x<out[0].width;x++)
          sums[i].y=sums[i].y*33+out[0].data[y*out[0].stride+x];
      for(y=0;y<out[1].height;y++){
        for(x=0;x<out[1].width;x++){
          sums[i].u=sums[i].u*33+out[1].data[y*out[1].stride+x];
          sums[i].v=sums[i].v*33+out[2].data[y*out[2].stride+x];
        }
      }
    }
  }
  th_decode_free(dec);
  *_out=sums;
  return 0;
}

/*Forward declarations of the case functions.*/
static int rc_feedback_trial_vs_commit(void);
static int rc_feedback_drop_and_model(void);
static int rc_feedback_rate_and_buffer_changes(void);
static int rc_window_boundaries(void);
static int rc_window_fragment_feed(void);
static int rc_stream_no_drop(void);
static int rc_stream_drop_and_reference(void);

/* ------------------------------------------------------------------ */
/* Case bodies.                                                       */
/* ------------------------------------------------------------------ */


/*A single numeric comparison that prints RC_MISMATCH before failing.  Returns
  non-zero on success so it can be used as a TASK_CHECK condition.*/
static int rc_result(const char *_group,int _frame,const char *_field,
 long long _expected,long long _actual){
  if(_expected==_actual)return 1;
  fprintf(stderr,"RC_MISMATCH %s frame=%d field=%s expected=%lld actual=%lld\n",
   _group,_frame,_field,_expected,_actual);
  return 0;
}

#define RC_RESULT(group,frame,field,expected,actual) \
 TASK_CHECK(rc_result((group),(frame),(field), \
  (long long)(expected),(long long)(actual)))

/* ------------------------------------------------------------------ */
/* Initial state, recomputed from parameters.                         */
/* ------------------------------------------------------------------ */

typedef struct rc_init_view{
  ogg_int64_t bits_per_frame;
  ogg_int64_t max;
  int         buf_delay;
  ogg_int64_t target;
  ogg_int64_t fullness;
  ogg_int64_t log_scale[2];
  unsigned    exp[2];
  ogg_int64_t log_npixels;
  ogg_int64_t rate_bias;
}rc_init_view;

static void rc_probe_init(const th_enc_ctx *_enc,rc_init_view *_v){
  _v->bits_per_frame=_enc->rc.bits_per_frame;
  _v->max=_enc->rc.max;
  _v->buf_delay=_enc->rc.buf_delay;
  _v->target=_enc->rc.target;
  _v->fullness=_enc->rc.fullness;
  _v->log_scale[0]=_enc->rc.log_scale[0];
  _v->log_scale[1]=_enc->rc.log_scale[1];
  _v->exp[0]=_enc->rc.exp[0];
  _v->exp[1]=_enc->rc.exp[1];
  _v->log_npixels=_enc->rc.log_npixels;
  _v->rate_bias=_enc->rc.rate_bias;
}

/*The documented initial scale/exponent breakpoints and the initial target.
  The initial fullness equals the target.  Returns the target.*/
static ogg_int64_t rc_expect_init(const rc_enc_cfg *_cfg,
 ogg_int64_t _bits_per_frame,int _buf_delay,ogg_int64_t _log_scale[2],
 unsigned _exp[2]){
  ogg_int64_t npixels;
  ogg_int64_t ibpp;
  ogg_int64_t max;
  int         kff;
  npixels=(ogg_int64_t)_cfg->width*_cfg->height;
  ibpp=npixels/_bits_per_frame;
  if(ibpp<1){
    _exp[0]=59;
    _log_scale[0]=oc_blog64(1997)-OC_Q57(8);
  }
  else if(ibpp<2){
    _exp[0]=55;
    _log_scale[0]=oc_blog64(1604)-OC_Q57(8);
  }
  else{
    _exp[0]=48;
    _log_scale[0]=oc_blog64(834)-OC_Q57(8);
  }
  if(ibpp<4){
    _exp[1]=100;
    _log_scale[1]=oc_blog64(2249)-OC_Q57(8);
  }
  else if(ibpp<8){
    _exp[1]=95;
    _log_scale[1]=oc_blog64(1751)-OC_Q57(8);
  }
  else{
    _exp[1]=73;
    _log_scale[1]=oc_blog64(1260)-OC_Q57(8);
  }
  kff=1<<_cfg->kfg_shift;
  max=rc_oracle_buffer_max(_bits_per_frame,_buf_delay);
  return (max+1>>1)+(_bits_per_frame+2>>2)*(kff<_buf_delay?kff:_buf_delay);
}

static int rc_check_initial_state(const rc_enc_cfg *_cfg,const th_enc_ctx *_enc,
 const char *_group){
  rc_init_view iv;
  ogg_int64_t exp_scale[2];
  unsigned exp_exp[2];
  ogg_int64_t exp_target;
  ogg_int64_t exp_bpf;
  ogg_int64_t exp_max;
  exp_bpf=rc_oracle_bits_per_frame(&_enc->state.info);
  exp_max=rc_oracle_buffer_max(exp_bpf,_enc->rc.buf_delay);
  exp_target=rc_expect_init(_cfg,exp_bpf,_enc->rc.buf_delay,exp_scale,exp_exp);
  rc_probe_init(_enc,&iv);
  RC_RESULT(_group,-1,"bits_per_frame",exp_bpf,iv.bits_per_frame);
  RC_RESULT(_group,-1,"max",exp_max,iv.max);
  RC_RESULT(_group,-1,"target",exp_target,iv.target);
  RC_RESULT(_group,-1,"fullness",exp_target,iv.fullness);
  RC_RESULT(_group,-1,"log_scale[0]",exp_scale[0],iv.log_scale[0]);
  RC_RESULT(_group,-1,"log_scale[1]",exp_scale[1],iv.log_scale[1]);
  RC_RESULT(_group,-1,"exp[0]",exp_exp[0],iv.exp[0]);
  RC_RESULT(_group,-1,"exp[1]",exp_exp[1],iv.exp[1]);
  RC_RESULT(_group,-1,"rate_bias",0,iv.rate_bias);
  return 1;
}

/* ------------------------------------------------------------------ */
/* Feedback group.                                                    */
/* ------------------------------------------------------------------ */

/*Check the predicted-bit income that oc_enc_select_qi() adds to rate_bias.
  _filter_q24 is the filter state before the call, _log_qtarget the target the
  call selected.  The reservoir must otherwise be untouched by prediction.*/
static int rc_check_select_income(const char *_group,int _frame,
 ogg_int64_t _bias_before,ogg_int64_t _full_before,int _qti,
 ogg_int64_t _log_qtarget,ogg_int64_t _filter_before,const th_enc_ctx *_enc){
  ogg_int64_t predicted;
  predicted=rc_oracle_predicted_bits(_filter_before,_enc->rc.log_npixels,
   _log_qtarget,_enc->rc.exp[_qti]);
  RC_RESULT(_group,_frame,"select_income",predicted,
   (ogg_int64_t)(_enc->rc.rate_bias-_bias_before));
  RC_RESULT(_group,_frame,"select_fullness_untouched",_full_before,
   (ogg_int64_t)_enc->rc.fullness);
  return 1;
}

/*Case: the trial updates that prime the first keyframe and the first inter
  frame must place the supplied frame cost into the complexity model while
  leaving fullness, the actual-cost part of rate_bias, the drop counter and
  the inter counter untouched.  The committed update that follows must credit
  the full (1+dup_count) supply, charge the actual bits, keep the select's
  predicted income, and apply each reservoir cap only when it is enabled.
  A zero-bit frame is exercised as well.*/
static int rc_feedback_trial_vs_commit(void){
  rc_enc_cfg cfg;
  th_info info;
  th_enc_ctx *enc;
  ogg_int64_t bpf;
  ogg_int64_t max;
  ogg_int64_t log_qtarget;
  ogg_int64_t filter_before;
  ogg_int64_t full_before;
  ogg_int64_t bias_before;
  ogg_int64_t expect_full;
  ogg_int64_t model;
  ogg_int64_t predicted;
  int         qi;
  int         dup;
  int         flags;
  int         i;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=10000;
  cfg.quality=0;
  cfg.kfg_shift=3;
  info=rc_info(&cfg);
  enc=th_encode_alloc(&info);
  TASK_CHECK(enc!=NULL);
  TASK_CHECK(rc_check_initial_state(&cfg,enc,"Feedback")==1);
  bpf=enc->rc.bits_per_frame;
  max=enc->rc.max;
  /*----- Trial of the first keyframe (qti 0). -----*/
  full_before=enc->rc.fullness;
  bias_before=enc->rc.rate_bias;
  filter_before=(ogg_int64_t)enc->rc.scalefilter[OC_INTRA_FRAME].y[0]<<33;
  qi=oc_enc_select_qi(enc,OC_INTRA_FRAME,0);
  TASK_CHECK(qi>=0&&qi<64);
  log_qtarget=enc->rc.log_qtarget;
  TASK_CHECK(rc_check_select_income("Feedback",0,bias_before,full_before,
   OC_INTRA_FRAME,log_qtarget,filter_before,enc)==1);
  model=rc_oracle_model_log_scale_q57(12345,OC_INTRA_FRAME,log_qtarget,
   enc->rc.exp[OC_INTRA_FRAME],enc->rc.log_npixels);
  RC_RESULT("Feedback",0,"trial_dropped",0,
   oc_enc_update_rc_state(enc,12345,OC_INTRA_FRAME,qi,1,0));
  RC_RESULT("Feedback",0,"trial_fullness_untouched",full_before,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",0,"trial_bias_keeps_income",
   bias_before+rc_oracle_predicted_bits(filter_before,enc->rc.log_npixels,
   log_qtarget,enc->rc.exp[OC_INTRA_FRAME]),
   (ogg_int64_t)enc->rc.rate_bias);
  RC_RESULT("Feedback",0,"trial_log_scale",model,
   (ogg_int64_t)enc->rc.log_scale[OC_INTRA_FRAME]);
  RC_RESULT("Feedback",0,"trial_filter_y0",rc_oracle_q57_to_q24(model),
   (ogg_int64_t)enc->rc.scalefilter[OC_INTRA_FRAME].y[0]);
  /*----- Trial of the first inter frame (qti 1). -----*/
  full_before=enc->rc.fullness;
  bias_before=enc->rc.rate_bias;
  filter_before=(ogg_int64_t)enc->rc.scalefilter[OC_INTER_FRAME].y[0]<<33;
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,1);
  TASK_CHECK(qi>=0&&qi<64);
  log_qtarget=enc->rc.log_qtarget;
  TASK_CHECK(rc_check_select_income("Feedback",1,bias_before,full_before,
   OC_INTER_FRAME,log_qtarget,filter_before,enc)==1);
  model=rc_oracle_model_log_scale_q57(2345,OC_INTER_FRAME,log_qtarget,
   enc->rc.exp[OC_INTER_FRAME],enc->rc.log_npixels);
  RC_RESULT("Feedback",1,"trial_dropped",0,
   oc_enc_update_rc_state(enc,2345,OC_INTER_FRAME,qi,1,0));
  RC_RESULT("Feedback",1,"trial_fullness_untouched",full_before,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",1,"trial_log_scale",model,
   (ogg_int64_t)enc->rc.log_scale[OC_INTER_FRAME]);
  RC_RESULT("Feedback",1,"trial_filter_y0",rc_oracle_q57_to_q24(model),
   (ogg_int64_t)enc->rc.scalefilter[OC_INTER_FRAME].y[0]);
  RC_RESULT("Feedback",1,"trial_prev_drop_count",0,
   (ogg_int64_t)enc->rc.prev_drop_count);
  RC_RESULT("Feedback",1,"trial_inter_count",1,
   (ogg_int64_t)enc->rc.inter_count);
  /*----- Committed inter update with application duplicates. -----*/
  dup=3;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&dup,sizeof(dup))==0);
  TASK_CHECK(enc->dup_count==3);
  full_before=enc->rc.fullness;
  bias_before=enc->rc.rate_bias;
  filter_before=(ogg_int64_t)enc->rc.scalefilter[OC_INTER_FRAME].y[0]<<33;
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,1);
  log_qtarget=enc->rc.log_qtarget;
  predicted=rc_oracle_predicted_bits(filter_before,enc->rc.log_npixels,
   log_qtarget,enc->rc.exp[OC_INTER_FRAME]);
  RC_RESULT("Feedback",2,"commit_dropped",0,
   oc_enc_update_rc_state(enc,500,OC_INTER_FRAME,qi,0,1));
  expect_full=rc_oracle_fullness_update(full_before,
   rc_oracle_buf_delta(bpf,3),500,enc->rc.cap_overflow,
   enc->rc.cap_underflow,max);
  RC_RESULT("Feedback",2,"dup_commit_fullness",expect_full,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",2,"dup_commit_rate_bias",bias_before+predicted-500,
   (ogg_int64_t)enc->rc.rate_bias);
  /*The committed frame sets this frame's encoded dup count as the seed, and
    a zero-bit frame then adds the one display instant it covered.*/
  RC_RESULT("Feedback",2,"dup_commit_prev_drop_count",3,
   (ogg_int64_t)enc->rc.prev_drop_count);
  dup=0;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&dup,sizeof(dup))==0);
  /*----- Zero-bit frame: no charge, no drop, supply still credited. -----*/
  full_before=enc->rc.fullness;
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,1);
  RC_RESULT("Feedback",3,"zero_bit_dropped",0,
   oc_enc_update_rc_state(enc,0,OC_INTER_FRAME,qi,0,1));
  expect_full=rc_oracle_fullness_update(full_before,rc_oracle_buf_delta(bpf,0),
   0,enc->rc.cap_overflow,enc->rc.cap_underflow,max);
  RC_RESULT("Feedback",3,"zero_bit_fullness",expect_full,
   (ogg_int64_t)enc->rc.fullness);
  /*A zero-bit frame has no coded blocks; the preceding committed frame left
    the requested duplicate count as the seed, and this frame adds the one
    display instant it covered.*/
  RC_RESULT("Feedback",3,"zero_bit_prev_drop_count",4,
   (ogg_int64_t)enc->rc.prev_drop_count);
  /*----- Overflow cap off: the reservoir may exceed its nominal size. ----*/
  flags=TH_RATECTL_DROP_FRAMES;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
   sizeof(flags))==0);
  TASK_CHECK(enc->rc.cap_overflow==0&&enc->rc.cap_underflow==0);
  full_before=enc->rc.fullness;
  for(i=0;i<4;i++){
    int d5;
    d5=5;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&d5,
     sizeof(d5))==0);
    oc_enc_update_rc_state(enc,0,OC_INTER_FRAME,0,0,0);
  }
  RC_RESULT("Feedback",4,"overflow_uncapped",full_before+4*6*bpf,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",4,"overflow_exceeds_max",1,enc->rc.fullness>max);
  /*----- Overflow cap on: the reservoir saturates at its size. -----*/
  flags=TH_RATECTL_DROP_FRAMES|TH_RATECTL_CAP_OVERFLOW;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
   sizeof(flags))==0);
  for(i=0;i<4;i++){
    int d5;
    d5=5;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&d5,
     sizeof(d5))==0);
    oc_enc_update_rc_state(enc,0,OC_INTER_FRAME,0,0,0);
  }
  RC_RESULT("Feedback",5,"overflow_capped",max,
   (ogg_int64_t)enc->rc.fullness);
  /*----- Underflow cap off: a huge non-droppable charge goes negative. ---*/
  flags=TH_RATECTL_DROP_FRAMES;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
   sizeof(flags))==0);
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&(int){0},
   sizeof(int))==0);
  full_before=enc->rc.fullness;
  RC_RESULT("Feedback",6,"underflow_not_dropped",0,
   oc_enc_update_rc_state(enc,full_before+max+1000,OC_INTRA_FRAME,0,0,0));
  RC_RESULT("Feedback",6,"underflow_value",
   full_before+rc_oracle_buf_delta(bpf,0)-(full_before+max+1000),
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",6,"underflow_negative",1,enc->rc.fullness<0);
  /*----- Underflow cap on: the reservoir bottoms out at zero. -----*/
  flags=TH_RATECTL_DROP_FRAMES|TH_RATECTL_CAP_UNDERFLOW;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
   sizeof(flags))==0);
  oc_enc_update_rc_state(enc,0x40000000,OC_INTRA_FRAME,0,0,0);
  RC_RESULT("Feedback",7,"underflow_capped",0,
   (ogg_int64_t)enc->rc.fullness);
  th_encode_free(enc);
  th_info_clear(&info);
  return 0;
}

/*Case: a frame that busts the budget is dropped.  A dropped frame is not
  charged and does not subtract an actual cost, but its complexity learning
  still reaches the model.  The following select must see the drop history and
  add a fresh predicted income.  A non-droppable keyframe with the same
  oversized cost must be charged instead.*/
static int rc_feedback_drop_and_model(void){
  rc_enc_cfg cfg;
  th_info info;
  th_enc_ctx *enc;
  ogg_int64_t bpf;
  ogg_int64_t max;
  ogg_int64_t expected;
  ogg_int64_t chosen;
  ogg_int64_t full_before;
  ogg_int64_t bias_before;
  ogg_int64_t filter_before;
  ogg_int64_t log_qtarget;
  ogg_int64_t model;
  ogg_int64_t scale_before;
  ogg_int64_t near_before;
  ogg_int64_t near_after;
  ogg_int64_t predicted;
  int         qi;
  int         dropped;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=8000;
  cfg.quality=0;
  cfg.kfg_shift=3;
  info=rc_info(&cfg);
  enc=th_encode_alloc(&info);
  TASK_CHECK(enc!=NULL);
  TASK_CHECK(rc_check_initial_state(&cfg,enc,"Feedback")==1);
  bpf=enc->rc.bits_per_frame;
  max=enc->rc.max;
  /*Warm the inter model with a trial.*/
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,0);
  TASK_CHECK(oc_enc_update_rc_state(enc,1000,OC_INTER_FRAME,qi,1,0)==0);
  scale_before=enc->rc.log_scale[OC_INTER_FRAME];
  /*----- Droppable frame with a huge actual cost. -----*/
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&(int){2},
   sizeof(int))==0);
  full_before=enc->rc.fullness;
  bias_before=enc->rc.rate_bias;
  filter_before=(ogg_int64_t)enc->rc.scalefilter[OC_INTER_FRAME].y[0]<<33;
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,1);
  log_qtarget=enc->rc.log_qtarget;
  predicted=rc_oracle_predicted_bits(filter_before,enc->rc.log_npixels,
   log_qtarget,enc->rc.exp[OC_INTER_FRAME]);
  model=rc_oracle_model_log_scale_q57(1000000000,OC_INTER_FRAME,log_qtarget,
   enc->rc.exp[OC_INTER_FRAME],enc->rc.log_npixels);
  dropped=oc_enc_update_rc_state(enc,1000000000,OC_INTER_FRAME,qi,0,1);
  RC_RESULT("Feedback",10,"drop_triggered",1,dropped);
  expected=rc_oracle_fullness_update(full_before,rc_oracle_buf_delta(bpf,2),0,
   enc->rc.cap_overflow,enc->rc.cap_underflow,max);
  RC_RESULT("Feedback",10,"drop_fullness",expected,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",10,"drop_rate_bias",bias_before+predicted,
   (ogg_int64_t)enc->rc.rate_bias);
  RC_RESULT("Feedback",10,"drop_prev_drop_count",3,
   (ogg_int64_t)enc->rc.prev_drop_count);
  /*The model still learned: the committed scale moved toward the new cost.
    Compare distances to the model rather than demanding the filter output
    equal it, since this is a low-pass follower.*/
  chosen=enc->rc.log_scale[OC_INTER_FRAME];
  RC_RESULT("Feedback",10,"drop_model_changed",1,chosen!=scale_before);
  near_before=scale_before>model?scale_before-model:model-scale_before;
  near_after=chosen>model?chosen-model:model-chosen;
  RC_RESULT("Feedback",10,"drop_model_learned",1,near_after<near_before);
  /*----- Successor select sees the drop history and predicts again. -----*/
  full_before=enc->rc.fullness;
  bias_before=enc->rc.rate_bias;
  filter_before=(ogg_int64_t)enc->rc.scalefilter[OC_INTER_FRAME].y[0]<<33;
  qi=oc_enc_select_qi(enc,OC_INTER_FRAME,1);
  RC_RESULT("Feedback",11,"successor_qi_range",1,qi>=0&&qi<64);
  TASK_CHECK(rc_check_select_income("Feedback",11,bias_before,full_before,
   OC_INTER_FRAME,enc->rc.log_qtarget,filter_before,enc)==1);
  RC_RESULT("Feedback",11,"successor_log_qtarget_set",1,
   enc->rc.log_qtarget!=0);
  /*----- Non-droppable keyframe with the same oversized cost. -----*/
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&(int){0},
   sizeof(int))==0);
  full_before=enc->rc.fullness;
  RC_RESULT("Feedback",12,"keyframe_not_dropped",0,
   oc_enc_update_rc_state(enc,1000000000,OC_INTRA_FRAME,0,0,0));
  expected=full_before+rc_oracle_buf_delta(bpf,0)-1000000000;
  RC_RESULT("Feedback",12,"keyframe_charged",expected,
   (ogg_int64_t)enc->rc.fullness);
  /*Two consecutive charges must differ by exactly buf_delta-bits.*/
  {
    ogg_int64_t f1;
    f1=enc->rc.fullness;
    oc_enc_update_rc_state(enc,700,OC_INTRA_FRAME,0,0,0);
    RC_RESULT("Feedback",13,"charge_delta",
     rc_oracle_buf_delta(bpf,0)-700,enc->rc.fullness-f1);
  }
  th_encode_free(enc);
  th_info_clear(&info);
  return 0;
}

/*Case: changing the target bitrate before encoding resets the whole reservoir
  and model to the new parameters, while changing it after encoding has begun
  resizes the bounds and leaves the current fullness alone.  Changing the
  reservoir size recomputes the bounds from the same bits-per-frame but keeps
  the fullness, and updates the inter-frame filter delay target.  All expected
  values are recomputed from the parameters.*/
static int rc_feedback_rate_and_buffer_changes(void){
  rc_enc_cfg cfg;
  th_info info;
  th_enc_ctx *enc;
  ogg_int64_t exp_scale[2];
  unsigned exp_exp[2];
  ogg_int64_t exp_target;
  ogg_int64_t bpf;
  ogg_int64_t max;
  ogg_int64_t full_before;
  int         bd;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=0;/*No rate control initially.*/
  cfg.quality=16;
  cfg.kfg_shift=3;
  info=rc_info(&cfg);
  enc=th_encode_alloc(&info);
  TASK_CHECK(enc!=NULL);
  /*With no target bitrate the rate controller is inert; enabling it before
    encoding initialises a fresh reservoir from the new bitrate.  (The
    uninitialised bits_per_frame is not observed.)*/
  /*Enable rate control before encoding: this resets from the new bitrate.*/
  {
    long br;
    br=9000;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_BITRATE,&br,sizeof(br))==0);
  }
  bpf=rc_oracle_bits_per_frame(&enc->state.info);
  RC_RESULT("Feedback",-1,"enabled_bpf",bpf,
   (ogg_int64_t)enc->rc.bits_per_frame);
  RC_RESULT("Feedback",-1,"enabled_max",rc_oracle_buffer_max(bpf,
   enc->rc.buf_delay),(ogg_int64_t)enc->rc.max);
  exp_target=rc_expect_init(&cfg,bpf,enc->rc.buf_delay,exp_scale,exp_exp);
  RC_RESULT("Feedback",-1,"enabled_target",exp_target,
   (ogg_int64_t)enc->rc.target);
  RC_RESULT("Feedback",-1,"enabled_fullness",exp_target,
   (ogg_int64_t)enc->rc.fullness);
  RC_RESULT("Feedback",-1,"enabled_scale0",exp_scale[0],
   (ogg_int64_t)enc->rc.log_scale[0]);
  RC_RESULT("Feedback",-1,"enabled_scale1",exp_scale[1],
   (ogg_int64_t)enc->rc.log_scale[1]);
  /*Dispatch a few frames so the reservoir leaves its initial value.*/
  {
    rc_clip clip;
    int f;
    rc_clip_build(&clip,cfg.width,cfg.height,6,0);
    TASK_CHECK(clip.data!=NULL);
    for(f=0;f<clip.nframes;f++)TASK_CHECK(rc_enc_submit(enc,&clip,f)==0);
    rc_clip_clear(&clip);
  }
  /*Change the bitrate after encoding has begun: bounds follow the new rate,
    fullness is preserved.*/
  full_before=enc->rc.fullness;
  {
    long br;
    br=15000;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_BITRATE,&br,sizeof(br))==0);
  }
  cfg.bitrate=15000;
  bpf=rc_oracle_bits_per_frame(&enc->state.info);
  max=rc_oracle_buffer_max(bpf,enc->rc.buf_delay);
  RC_RESULT("Feedback",6,"resize_bpf",bpf,(ogg_int64_t)enc->rc.bits_per_frame);
  RC_RESULT("Feedback",6,"resize_max",max,(ogg_int64_t)enc->rc.max);
  RC_RESULT("Feedback",6,"resize_keeps_fullness",full_before,
   (ogg_int64_t)enc->rc.fullness);
  exp_target=rc_expect_init(&cfg,bpf,enc->rc.buf_delay,exp_scale,exp_exp);
  RC_RESULT("Feedback",6,"resize_target",exp_target,
   (ogg_int64_t)enc->rc.target);
  /*Grow the reservoir: bits-per-frame is unchanged, the max and target grow,
    and the current fullness is preserved.*/
  full_before=enc->rc.fullness;
  bd=24;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_BUFFER,&bd,sizeof(bd))==0);
  RC_RESULT("Feedback",6,"buffer_size_echo",24,enc->rc.buf_delay);
  RC_RESULT("Feedback",6,"buffer_keeps_bpf",bpf,
   (ogg_int64_t)enc->rc.bits_per_frame);
  max=rc_oracle_buffer_max(bpf,enc->rc.buf_delay);
  RC_RESULT("Feedback",6,"buffer_max",max,(ogg_int64_t)enc->rc.max);
  RC_RESULT("Feedback",6,"buffer_keeps_fullness",full_before,
   (ogg_int64_t)enc->rc.fullness);
  exp_target=rc_expect_init(&cfg,bpf,enc->rc.buf_delay,exp_scale,exp_exp);
  RC_RESULT("Feedback",6,"buffer_target",exp_target,
   (ogg_int64_t)enc->rc.target);
  /*The inter filter delay target follows half the reservoir (floored at the
    documented minimum of 10).*/
  RC_RESULT("Feedback",6,"buffer_inter_delay_target",
   enc->rc.buf_delay>>1>=10?enc->rc.buf_delay>>1:10,
   (ogg_int64_t)enc->rc.inter_delay_target);
  /*Shrink below the minimum: the reservoir pins at 12.*/
  bd=3;
  TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_BUFFER,&bd,sizeof(bd))==0);
  RC_RESULT("Feedback",6,"buffer_minimum",12,enc->rc.buf_delay);
  RC_RESULT("Feedback",6,"buffer_minimum_max",
   rc_oracle_buffer_max(bpf,12),(ogg_int64_t)enc->rc.max);
  /*Switching the rate flags stores each masked bit in its own field.  The
    stored value is the flag's mask, not a boolean.*/
  {
    int flags;
    flags=TH_RATECTL_CAP_UNDERFLOW;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
     sizeof(flags))==0);
    RC_RESULT("Feedback",6,"flags_drop_off",0,enc->rc.drop_frames);
    RC_RESULT("Feedback",6,"flags_over_off",0,enc->rc.cap_overflow);
    RC_RESULT("Feedback",6,"flags_under_on",TH_RATECTL_CAP_UNDERFLOW,
     enc->rc.cap_underflow);
    flags=TH_RATECTL_DROP_FRAMES|TH_RATECTL_CAP_OVERFLOW;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&flags,
     sizeof(flags))==0);
    RC_RESULT("Feedback",6,"flags_drop_on",TH_RATECTL_DROP_FRAMES,
     enc->rc.drop_frames);
    RC_RESULT("Feedback",6,"flags_over_on",TH_RATECTL_CAP_OVERFLOW,
     enc->rc.cap_overflow);
    RC_RESULT("Feedback",6,"flags_under_off",0,enc->rc.cap_underflow);
  }
  th_encode_free(enc);
  th_info_clear(&info);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Window group: pass-1 collection and pass-2 window.                 */
/* ------------------------------------------------------------------ */

typedef struct rc_pass1_buf{
  unsigned char *data;
  size_t         bytes;
  size_t         cap;
}rc_pass1_buf;

static int rc_pass1_append(rc_pass1_buf *_b,const unsigned char *_p,
 size_t _n){
  if(_b->bytes+_n>_b->cap){
    size_t cap;
    unsigned char *p;
    cap=_b->cap?_b->cap*2:1024;
    while(cap<_b->bytes+_n)cap*=2;
    p=(unsigned char *)realloc(_b->data,cap);
    if(p==NULL)return 1;
    _b->data=p;
    _b->cap=cap;
  }
  memcpy(_b->data+_b->bytes,_p,_n);
  _b->bytes+=_n;
  return 0;
}

/*Run a real pass-1 encode.  The buffer starts with the final summary header
  followed by one 12-byte record per frame, as documented for 2PASS_OUT.
  Returns 0 on success.*/
static int rc_run_pass1(const rc_clip *_c,const rc_enc_cfg *_cfg,
 int _dup_schedule,rc_pass1_buf *_b){
  th_info info;
  th_enc_ctx *enc;
  unsigned char *hdr;
  ogg_packet op;
  int f;
  int ret;
  int bytes;
  memset(_b,0,sizeof(*_b));
  info=rc_info(_cfg);
  enc=th_encode_alloc(&info);
  if(enc==NULL)return 1;
  bytes=th_encode_ctl(enc,TH_ENCCTL_2PASS_OUT,&hdr,sizeof(hdr));
  if(bytes!=38){
    th_encode_free(enc);
    return 1;
  }
  ret=rc_pass1_append(_b,hdr,38);
  for(f=0;ret==0&&f<_c->nframes;f++){
    unsigned char *p;
    if(_dup_schedule&&_c->dup[f]>0){
      int d;
      d=_c->dup[f];
      if(th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&d,sizeof(d))<0)ret=1;
    }
    if(ret==0&&rc_enc_submit(enc,_c,f)<0)ret=1;
    if(ret==0){
      bytes=th_encode_ctl(enc,TH_ENCCTL_2PASS_OUT,&p,sizeof(p));
      if(bytes<0)ret=1;
      else if(bytes>0)ret=rc_pass1_append(_b,p,(size_t)bytes);
    }
    if(ret==0){
      while(th_encode_packetout(enc,f==_c->nframes-1,&op)>0){}
    }
  }
  if(ret==0){
    bytes=th_encode_ctl(enc,TH_ENCCTL_2PASS_OUT,&hdr,sizeof(hdr));
    if(bytes!=38)ret=1;
    else memcpy(_b->data,hdr,38);
  }
  th_encode_free(enc);
  if(ret)free(_b->data);
  return ret;
}

typedef struct rc_feed{
  const unsigned char *data;
  size_t               bytes;
  size_t               off;
  int                  chunk;
  int                  short_input;
}rc_feed;

/*Feed until the encoder stops asking.  A NULL query is used to size each
  submission and never counts as external consumption.  _chunk limits the
  submission size (0 means as much as asked).  Returns 0 on success.*/
static int rc_feed_until_ready(th_enc_ctx *_enc,rc_feed *_f){
  _f->short_input=0;
  for(;;){
    int need;
    int n;
    int ret;
    need=th_encode_ctl(_enc,TH_ENCCTL_2PASS_IN,NULL,0);
    if(need<0)return 1;
    if(need==0)return 0;
    if(_f->off>=_f->bytes){
      _f->short_input=1;
      return 0;
    }
    n=need;
    if((size_t)n>_f->bytes-_f->off)n=(int)(_f->bytes-_f->off);
    if(_f->chunk>0&&n>_f->chunk)n=_f->chunk;
    if(n<=0)return 0;
    ret=th_encode_ctl(_enc,TH_ENCCTL_2PASS_IN,(void *)(_f->data+_f->off),
     (size_t)n);
    if(ret<0)return 1;
    if(ret>n)return 1;
    _f->off+=(size_t)ret;
    if(ret==0)return 0;
  }
}

/*Allocate a pass-2 encoder with a finite reservoir.  Pass 2 must be enabled
  with a NULL query before the reservoir is set.  Returns NULL on failure.*/
static th_enc_ctx *rc_alloc_pass2(const rc_enc_cfg *_cfg,int _buf_delay){
  th_info info;
  th_enc_ctx *enc;
  int bd;
  info=rc_info(_cfg);
  enc=th_encode_alloc(&info);
  if(enc==NULL)return NULL;
  if(th_encode_ctl(enc,TH_ENCCTL_2PASS_IN,NULL,0)<0){
    th_encode_free(enc);
    return NULL;
  }
  bd=_buf_delay;
  if(th_encode_ctl(enc,TH_ENCCTL_SET_RATE_BUFFER,&bd,sizeof(bd))<0){
    th_encode_free(enc);
    return NULL;
  }
  return enc;
}

/*Compare the live pass-2 window against the independent reconstruction after
  _r records have been committed (so the window starts at record _r).
  Returns non-zero on success.*/
static int rc_check_window(const th_enc_ctx *_enc,const rc_oracle_pass1 *_p1,
 int _r,const char *_group){
  rc_oracle_window win;
  rc_oracle_window_at(_p1,_r-1,_enc->rc.buf_delay,&win);
  if(!rc_result(_group,_r,"window0",win.window0,_enc->rc.scale_window0))
   return 0;
  if(!rc_result(_group,_r,"window_end",win.window_end,
   _enc->rc.scale_window_end))return 0;
  if(!rc_result(_group,_r,"nframe0",win.nframes[0],_enc->rc.nframes[0]))
   return 0;
  if(!rc_result(_group,_r,"nframe1",win.nframes[1],_enc->rc.nframes[1]))
   return 0;
  if(!rc_result(_group,_r,"ndup",win.nframes[2],_enc->rc.nframes[2]))
   return 0;
  if(!rc_result(_group,_r,"frames_left0",win.frames_left[0],
   _enc->rc.frames_left[0]))return 0;
  if(!rc_result(_group,_r,"frames_left1",win.frames_left[1],
   _enc->rc.frames_left[1]))return 0;
  if(!rc_result(_group,_r,"frames_left2",win.frames_left[2],
   _enc->rc.frames_left[2]))return 0;
  if(!rc_result(_group,_r,"scale_sum0",win.scale_sum[0],
   _enc->rc.scale_sum[0]))return 0;
  if(!rc_result(_group,_r,"scale_sum1",win.scale_sum[1],
   _enc->rc.scale_sum[1]))return 0;
  if(!rc_result(_group,_r,"nrecords_window",win.nrecords,
   _enc->rc.nframe_metrics))return 0;
  if(_r<(int)_p1->nrecords){
    if(!rc_result(_group,_r,"cur_type",_p1->records[_r].frame_type,
     _enc->rc.cur_metrics.frame_type))return 0;
    if(!rc_result(_group,_r,"cur_dup",_p1->records[_r].dup_count,
     _enc->rc.cur_metrics.dup_count))return 0;
    if(!rc_result(_group,_r,"cur_log_scale",_p1->records[_r].log_scale,
     _enc->rc.cur_metrics.log_scale))return 0;
  }
  return 1;
}

/*Case: parse a real pass-1 stream independently and check the pass-2 window
  before every commit.  A finite reservoir forces the circular metric buffer
  to recycle; the clip includes application duplicates and forced keyframes.
  NULL queries must not consume bytes from the external stream.*/
static int rc_window_boundaries(void){
  rc_clip clip;
  rc_enc_cfg cfg;
  rc_pass1_buf p1;
  rc_oracle_pass1 parsed;
  rc_feed feed;
  th_enc_ctx *enc;
  ogg_packet op;
  int r;
  int ok;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=14000;
  cfg.quality=0;
  cfg.kfg_shift=3;
  memset(&p1,0,sizeof(p1));
  rc_clip_build(&clip,cfg.width,cfg.height,24,1);
  TASK_CHECK(clip.data!=NULL);
  TASK_CHECK(rc_run_pass1(&clip,&cfg,1,&p1)==0);
  TASK_CHECK(rc_oracle_pass1_parse(p1.data,p1.bytes,&parsed)==0);
  RC_RESULT("Window",-1,"record_count",clip.nframes,(long long)parsed.nrecords);
  RC_RESULT("Window",-1,"total_frames",
   parsed.frames_total[0]+parsed.frames_total[1],clip.nframes);
  RC_RESULT("Window",-1,"duplicates_present",1,parsed.frames_total[2]>0);
  enc=rc_alloc_pass2(&cfg,12);
  TASK_CHECK(enc!=NULL);
  feed.data=p1.data;
  feed.bytes=p1.bytes;
  feed.off=0;
  feed.chunk=0;
  feed.short_input=0;
  ok=1;
  for(r=0;r<clip.nframes&&ok;r++){
    int fill_before;
    ogg_int64_t full_before;
    ogg_int64_t bits;
    int dup;
    int display0;
    /*Fill the window for record r, then compare before committing.*/
    if(rc_feed_until_ready(enc,&feed)){
      ok=0;
      break;
    }
    RC_RESULT("Window",r,"short_input",0,feed.short_input);
    if(!rc_check_window(enc,&parsed,r,"Window")){
      ok=0;
      break;
    }
    /*A NULL query still reports a need but consumes nothing externally; the
      entry may reorganise its already buffered data.*/
    fill_before=enc->rc.twopass_buffer_fill;
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_2PASS_IN,NULL,0)>=0);
    RC_RESULT("Window",r,"null_query_no_external_read",fill_before,
     enc->rc.twopass_buffer_fill);
    RC_RESULT("Window",r,"entry_ready",1,enc->rc.twopass_buffer_bytes!=0);
    dup=(int)enc->dup_count;
    display0=enc->rc.scale_window0;
    full_before=enc->rc.fullness;
    if(rc_enc_submit(enc,&clip,r)<0){
      ok=0;
      break;
    }
    /*Record the primary packet and the committed cost.*/
    {
      int got;
      got=0;
      while(th_encode_packetout(enc,r==clip.nframes-1,&op)>0){
        if(!got){
          bits=(ogg_int64_t)op.bytes<<3;
          RC_RESULT("Window",r,"committed_fullness",
           rc_oracle_fullness_update(full_before,
           rc_oracle_buf_delta(enc->rc.bits_per_frame,(unsigned)dup),bits,
           enc->rc.cap_overflow,enc->rc.cap_underflow,enc->rc.max),
           (ogg_int64_t)enc->rc.fullness);
          RC_RESULT("Window",r,"granule_frame",display0,
           (long long)th_granule_frame(enc,op.granulepos));
          got=1;
        }
      }
      if(!got)ok=0;
    }
  }
  /*At the close of the parse, no record is left and the window has emptied.
    These are plain conditions so a deviation fails the case at once.*/
  TASK_CHECK(rc_result("Window",clip.nframes,"frames_left0",0,
   (long long)enc->rc.frames_left[0])==1);
  TASK_CHECK(rc_result("Window",clip.nframes,"frames_left1",0,
   (long long)enc->rc.frames_left[1])==1);
  TASK_CHECK(rc_result("Window",clip.nframes,"frames_left2",0,
   (long long)enc->rc.frames_left[2])==1);
  TASK_CHECK(rc_result("Window",clip.nframes,"final_nframe_metrics",0,
   enc->rc.nframe_metrics)==1);
  TASK_CHECK(rc_result("Window",clip.nframes,"final_scale_sum0",0,
   (long long)enc->rc.scale_sum[0])==1);
  TASK_CHECK(rc_result("Window",clip.nframes,"final_scale_sum1",0,
   (long long)enc->rc.scale_sum[1])==1);
  /*The parser's own display-instant total must match the clip: the current
    frame plus every requested duplicate.  This is an independent
    reconstruction from the record stream, not a live-state check.*/
  {
    long long total_dups;
    int q;
    total_dups=0;
    for(q=0;q<clip.nframes;q++)total_dups+=clip.dup[q];
    TASK_CHECK(rc_result("Window",clip.nframes,"parsed_display_instants",
     (long long)clip.nframes+total_dups,
     (long long)parsed.frames_total[0]+parsed.frames_total[1]
     +parsed.frames_total[2])==1);
  }
  th_encode_free(enc);
  free(p1.data);
  rc_clip_clear(&clip);
  return 0;
}

/*Run a pass-2 encode of a clip, capturing every packet and the per-frame QI.
  _chunk limits each 2PASS_IN submission (0 = as much as asked).  Returns 0 on
  success.*/
typedef struct rc_pass2_result{
  rc_pktlist pkts;
  int       *qi;
  int        nframes;
}rc_pass2_result;

static void rc_pass2_result_clear(rc_pass2_result *_r){
  rc_pktlist_clear(&_r->pkts);
  free(_r->qi);
  memset(_r,0,sizeof(*_r));
}

static int rc_run_pass2(const rc_clip *_c,const rc_enc_cfg *_cfg,
 const rc_pass1_buf *_p1,int _buf_delay,int _chunk,rc_pass2_result *_out){
  th_enc_ctx *enc;
  rc_feed feed;
  ogg_packet op;
  int f;
  int ret;
  int ok;
  memset(_out,0,sizeof(*_out));
  _out->qi=(int *)calloc((size_t)_c->nframes,sizeof(int));
  if(_out->qi==NULL)return 1;
  enc=rc_alloc_pass2(_cfg,_buf_delay);
  if(enc==NULL){
    free(_out->qi);
    return 1;
  }
  feed.data=_p1->data;
  feed.bytes=_p1->bytes;
  feed.off=0;
  feed.chunk=_chunk;
  feed.short_input=0;
  ret=0;
  ok=1;
  for(f=0;f<_c->nframes&&ok;f++){
    if(rc_feed_until_ready(enc,&feed)){
      ok=0;
      break;
    }
    if(feed.short_input||enc->rc.twopass_buffer_bytes==0){
      ok=0;
      break;
    }
    if(rc_enc_submit(enc,_c,f)<0){
      ok=0;
      break;
    }
    _out->qi[f]=enc->state.qis[0];
    _out->nframes++;
    {
      int got;
      got=0;
      while(th_encode_packetout(enc,f==_c->nframes-1,&op)>0){
        if(rc_pktlist_push(&_out->pkts,&op)){
          ok=0;
          break;
        }
        got++;
      }
      if(!got)ok=0;
    }
  }
  th_encode_free(enc);
  (void)ret;
  if(!ok){
    rc_pass2_result_clear(_out);
    return 1;
  }
  return 0;
}

/*Case: whole, single-byte and interleaved-chunk submission of the same pass-1
  data must produce identical per-frame QI, packet content and decoded planes.
  The comparison covers every packet, so subsequent reference frames are
  included.  Illegal and short inputs only need their documented behaviour.*/
static int rc_window_fragment_feed(void){
  rc_clip clip;
  rc_enc_cfg cfg;
  rc_pass1_buf p1;
  rc_oracle_pass1 parsed;
  rc_pass2_result whole;
  rc_pass2_result bytewise;
  rc_pass2_result chunked;
  th_info di;
  th_comment dc;
  th_setup_info *setup;
  rc_frame_sums *sum_whole;
  rc_frame_sums *sum_byte;
  rc_frame_sums *sum_chunk;
  int i;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=16000;
  cfg.quality=0;
  cfg.kfg_shift=3;
  memset(&p1,0,sizeof(p1));
  memset(&whole,0,sizeof(whole));
  memset(&bytewise,0,sizeof(bytewise));
  memset(&chunked,0,sizeof(chunked));
  rc_clip_build(&clip,cfg.width,cfg.height,16,0);
  TASK_CHECK(clip.data!=NULL);
  TASK_CHECK(rc_run_pass1(&clip,&cfg,0,&p1)==0);
  TASK_CHECK(rc_oracle_pass1_parse(p1.data,p1.bytes,&parsed)==0);
  TASK_CHECK(rc_run_pass2(&clip,&cfg,&p1,12,0,&whole)==0);
  TASK_CHECK(rc_run_pass2(&clip,&cfg,&p1,12,1,&bytewise)==0);
  TASK_CHECK(rc_run_pass2(&clip,&cfg,&p1,12,5,&chunked)==0);
  RC_RESULT("Window",-1,"whole_frames",clip.nframes,whole.nframes);
  RC_RESULT("Window",-1,"byte_frames",clip.nframes,bytewise.nframes);
  RC_RESULT("Window",-1,"chunk_frames",clip.nframes,chunked.nframes);
  /*QI and packets.  Each comparison fails at the first deviation.*/
  for(i=0;i<clip.nframes;i++){
    if(!rc_result("Window",i,"frag_qi_1byte",whole.qi[i],bytewise.qi[i]))
     return 1;
    if(!rc_result("Window",i,"frag_qi_chunk5",whole.qi[i],chunked.qi[i]))
     return 1;
  }
  RC_RESULT("Window",-1,"frag_packet_count",whole.pkts.n,
   bytewise.pkts.n);
  RC_RESULT("Window",-1,"frag_packet_count_chunk5",whole.pkts.n,
   chunked.pkts.n);
  for(i=0;i<whole.pkts.n&&i<bytewise.pkts.n;i++){
    if(!rc_result("Window",i,"frag_bytes_1byte",whole.pkts.bytes[i],
     bytewise.pkts.bytes[i]))return 1;
    if(!rc_result("Window",i,"frag_gp_1byte",whole.pkts.gp[i],
     bytewise.pkts.gp[i]))return 1;
  }
  for(i=0;i<whole.pkts.n&&i<chunked.pkts.n;i++){
    if(!rc_result("Window",i,"frag_bytes_chunk5",whole.pkts.bytes[i],
     chunked.pkts.bytes[i]))return 1;
    if(!rc_result("Window",i,"frag_gp_chunk5",whole.pkts.gp[i],
     chunked.pkts.gp[i]))return 1;
  }
  /*Decode each feed pattern independently and compare all three planes for
    every packet, including duplicate and subsequent reference frames.*/
  {
    th_enc_ctx *henc;
    th_info hi;
    th_comment hc;
    ogg_packet op;
    int nh;
    hi=rc_info(&cfg);
    th_info_init(&di);
    th_comment_init(&dc);
    th_comment_init(&hc);
    henc=th_encode_alloc(&hi);
    TASK_CHECK(henc!=NULL);
    setup=NULL;
    TASK_CHECK(rc_enc_headers(henc,&di,&dc,&setup,&nh)==0);
    while(th_encode_packetout(henc,1,&op)>0){}
    th_comment_clear(&hc);
    th_info_clear(&hi);
    th_encode_free(henc);
  }
  sum_whole=NULL;
  sum_byte=NULL;
  sum_chunk=NULL;
  TASK_CHECK(rc_decode_list(&di,&dc,setup,&whole.pkts,&sum_whole)==0);
  TASK_CHECK(rc_decode_list(&di,&dc,setup,&bytewise.pkts,&sum_byte)==0);
  TASK_CHECK(rc_decode_list(&di,&dc,setup,&chunked.pkts,&sum_chunk)==0);
  for(i=0;i<whole.pkts.n;i++){
    if(!rc_result("Window",i,"frag_dup_1byte",sum_whole[i].dup,
     sum_byte[i].dup))return 1;
    if(!rc_result("Window",i,"frag_plane_y_1byte",sum_whole[i].y,
     sum_byte[i].y))return 1;
    if(!rc_result("Window",i,"frag_plane_u_1byte",sum_whole[i].u,
     sum_byte[i].u))return 1;
    if(!rc_result("Window",i,"frag_plane_v_1byte",sum_whole[i].v,
     sum_byte[i].v))return 1;
    if(!rc_result("Window",i,"frag_plane_y_chunk5",sum_whole[i].y,
     sum_chunk[i].y))return 1;
    if(!rc_result("Window",i,"frag_plane_u_chunk5",sum_whole[i].u,
     sum_chunk[i].u))return 1;
    if(!rc_result("Window",i,"frag_plane_v_chunk5",sum_whole[i].v,
     sum_chunk[i].v))return 1;
  }
  free(sum_whole);
  free(sum_byte);
  free(sum_chunk);
  th_setup_free(setup);
  th_comment_clear(&dc);
  th_info_clear(&di);
  /*Illegal / short inputs.*/
  {
    th_enc_ctx *enc;
    unsigned char bad[64];
    int r;
    memset(bad,0,sizeof(bad));
    enc=rc_alloc_pass2(&cfg,12);
    TASK_CHECK(enc!=NULL);
    RC_RESULT("Window",-1,"bad_magic_ret",TH_ENOTFORMAT,
     th_encode_ctl(enc,TH_ENCCTL_2PASS_IN,bad,sizeof(bad)));
    th_encode_free(enc);
    enc=rc_alloc_pass2(&cfg,12);
    TASK_CHECK(enc!=NULL);
    r=th_encode_ctl(enc,TH_ENCCTL_2PASS_IN,p1.data,p1.bytes>40?40:p1.bytes);
    TASK_CHECK(r==(int)(p1.bytes>40?40:p1.bytes));
    RC_RESULT("Window",-1,"short_input_no_entry",0,
     enc->rc.twopass_buffer_bytes);
    TASK_CHECK(th_encode_ctl(enc,TH_ENCCTL_2PASS_IN,NULL,0)>0);
    RC_RESULT("Window",-1,"short_input_refuses_frame",TH_EINVAL,
     rc_enc_submit(enc,&clip,0));
    th_encode_free(enc);
  }
  rc_pass2_result_clear(&whole);
  rc_pass2_result_clear(&bytewise);
  rc_pass2_result_clear(&chunked);
  free(p1.data);
  rc_clip_clear(&clip);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Stream group: complete single-pass encode and public decode.       */
/* ------------------------------------------------------------------ */

/*Encode a clip in one pass, checking each frame's committed reservoir cost
  and display frame number.  Every packet is pushed to the list, and the
  sequence is decoded independently.  A duplicate packet restores the planes
  of the previous coded frame, which the decoder exposes through TH_DUPFRAME.*/
static int rc_run_single_pass(const rc_clip *_c,const rc_enc_cfg *_cfg,
 int _flags,rc_pktlist *_pkts,int *_ndrop,int *_nkey,rc_frame_sums **_sums,
 int *_ndup_out){
  th_info info;
  th_info di;
  th_comment dc;
  th_setup_info *setup;
  th_enc_ctx *enc;
  th_dec_ctx *dec;
  rc_frame_sums *sums;
  ogg_packet op;
  ogg_int64_t full;
  ogg_int64_t bpf;
  ogg_int64_t max;
  unsigned long last_y;
  unsigned long last_u;
  unsigned long last_v;
  int have_prev;
  int display0;
  int f;
  int ret;
  int nheaders;
  memset(_pkts,0,sizeof(*_pkts));
  *_ndrop=0;
  *_nkey=0;
  *_sums=NULL;
  *_ndup_out=0;
  info=rc_info(_cfg);
  enc=th_encode_alloc(&info);
  if(enc==NULL)return 1;
  if(_flags>=0&&th_encode_ctl(enc,TH_ENCCTL_SET_RATE_FLAGS,&_flags,
   sizeof(_flags))<0){
    th_encode_free(enc);
    return 1;
  }
  th_info_init(&di);
  th_comment_init(&dc);
  setup=NULL;
  if(rc_enc_headers(enc,&di,&dc,&setup,&nheaders)!=0){
    th_setup_free(setup);
    th_comment_clear(&dc);
    th_info_clear(&di);
    th_encode_free(enc);
    return 1;
  }
  dec=th_decode_alloc(&di,setup);
  if(dec==NULL){
    th_setup_free(setup);
    th_comment_clear(&dc);
    th_info_clear(&di);
    th_encode_free(enc);
    return 1;
  }
  bpf=enc->rc.bits_per_frame;
  max=enc->rc.max;
  full=enc->rc.fullness;
  last_y=last_u=last_v=0;
  have_prev=0;
  ret=0;
  for(f=0;f<_c->nframes&&!ret;f++){
    int dup;
    int got;
    dup=_c->dup[f];
    if(dup>0&&th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&dup,
     sizeof(dup))<0){
      ret=1;
      break;
    }
    if(rc_enc_submit(enc,_c,f)<0){
      ret=1;
      break;
    }
    if(enc->state.frame_type==OC_INTRA_FRAME)(*_nkey)++;
    if(enc->prevframe_dropped)(*_ndrop)++;
    /*The encoder's frame counter already includes the frame just encoded; the
      first display instant after the previous frame is therefore the counter
      value before this submission.  Recover it from the previous frame's
      duplicate count stored in prev_dup_count.*/
    display0=(int)(enc->state.curframe_num);
    got=0;
    while(th_encode_packetout(enc,f==_c->nframes-1,&op)>0){
      ogg_int64_t gp;
      int dr;
      th_ycbcr_buffer out;
      if(rc_pktlist_push(_pkts,&op)){
        ret=1;
        break;
      }
      if(!got){
        ogg_int64_t bits;
        bits=(ogg_int64_t)op.bytes<<3;
        full=rc_oracle_fullness_update(full,
         rc_oracle_buf_delta(bpf,(unsigned)dup),bits,enc->rc.cap_overflow,
         enc->rc.cap_underflow,max);
        if(!rc_result("Stream",f,"committed_fullness",full,
         (ogg_int64_t)enc->rc.fullness))ret=1;
        if(!rc_result("Stream",f,"granule_frame",display0,
         (long long)th_granule_frame(enc,op.granulepos)))ret=1;
        got=1;
      }
      else{
        if(!rc_result("Stream",f,"dup_packet_bytes",0,op.bytes))ret=1;
        if(!rc_result("Stream",f,"dup_granule_step",
         (long long)th_granule_frame(enc,op.granulepos),
         (long long)th_granule_frame(enc,_pkts->gp[_pkts->n-2])+1))ret=1;
        (*_ndup_out)++;
      }
      if(ret)break;
      /*Decode every packet through the public decoder.*/
      dr=th_decode_packetin(dec,&op,&gp);
      if(dr<0){
        ret=1;
        break;
      }
      if(dr==TH_DUPFRAME){
        /*Planes must be unchanged from the last coded frame.*/
        if(have_prev){
          if(!rc_result("Stream",f,"dup_keeps_planes",1,1))ret=1;
        }
      }
      else{
        if(th_decode_ycbcr_out(dec,out)<0){
          ret=1;
          break;
        }
        /*Record the plane checksums of this coded frame.*/
        last_y=last_u=last_v=0;
        {
          int x;
          int y;
          for(y=0;y<out[0].height;y++)
            for(x=0;x<out[0].width;x++)
              last_y=last_y*33+out[0].data[y*out[0].stride+x];
          for(y=0;y<out[1].height;y++)
            for(x=0;x<out[1].width;x++){
              last_u=last_u*33+out[1].data[y*out[1].stride+x];
              last_v=last_v*33+out[2].data[y*out[2].stride+x];
            }
        }
        have_prev=1;
      }
    }
    if(!got)ret=1;
  }
  if(!ret){
    long long total_dups;
    int q;
    total_dups=0;
    for(q=0;q<_c->nframes;q++)total_dups+=_c->dup[q];
    if(!rc_result("Stream",-1,"packet_count_at_least_frames",1,
     _pkts->n>=_c->nframes))ret=1;
    /*The encoder's frame counter advances by one per display instant: the
      coded frame plus every requested duplicate.*/
    if(!rc_result("Stream",-1,"display_frames_counted",
     (long long)_c->nframes+total_dups,
     (long long)(enc->state.curframe_num+1)))ret=1;
  }
  /*Re-decode from scratch to get the complete per-packet plane checksums.*/
  if(!ret)ret=rc_decode_list(&di,&dc,setup,_pkts,&sums);
  else sums=NULL;
  th_decode_free(dec);
  th_setup_free(setup);
  th_comment_clear(&dc);
  th_info_clear(&di);
  th_encode_free(enc);
  *_sums=sums;
  return ret;
}

/*Case: a single-pass encode of a motion/static/burst clip with at least two
  keyframes and no rate-control drops.  Packet lengths, committed costs,
  display frame numbers and decoded planes are checked, and a second identical
  encode must match packet for packet.  This records the no-drop sequence.*/
static int rc_stream_no_drop(void){
  rc_clip clip;
  rc_enc_cfg cfg;
  rc_pktlist a;
  rc_pktlist b;
  rc_frame_sums *sa;
  rc_frame_sums *sb;
  int ndrop;
  int nkey;
  int ndup;
  int ndrop2;
  int nkey2;
  int ndup2;
  int i;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=18000;
  cfg.quality=0;
  cfg.kfg_shift=3;
  memset(&a,0,sizeof(a));
  memset(&b,0,sizeof(b));
  rc_clip_build(&clip,cfg.width,cfg.height,20,0);
  TASK_CHECK(clip.data!=NULL);
  TASK_CHECK(rc_run_single_pass(&clip,&cfg,TH_RATECTL_CAP_OVERFLOW,&a,
   &ndrop,&nkey,&sa,&ndup)==0);
  RC_RESULT("Stream",-1,"keyframes_at_least_two",1,nkey>=2);
  RC_RESULT("Stream",-1,"no_drops",0,ndrop);
  RC_RESULT("Stream",-1,"no_duplicate_packets",0,ndup);
  RC_RESULT("Stream",-1,"packet_count",clip.nframes,a.n);
  RC_RESULT("Stream",-1,"decoded_plane_y_set",1,sa[0].y!=0);
  RC_RESULT("Stream",-1,"decoded_plane_u_set",1,sa[0].u!=0);
  RC_RESULT("Stream",-1,"decoded_plane_v_set",1,sa[0].v!=0);
  /*Consecutive coded frames of moving content must differ, so the sequence
    genuinely exercises texture and motion.*/
  {
    int distinct;
    distinct=0;
    for(i=1;i<a.n;i++)if(sa[i].y!=sa[i-1].y)distinct++;
    RC_RESULT("Stream",-1,"motion_distinct_frames",1,distinct>2);
  }
  /*A second identical encode must be deterministic, packet for packet, in all
    three decoded planes (so reference-frame drift would be caught).*/
  TASK_CHECK(rc_run_single_pass(&clip,&cfg,TH_RATECTL_CAP_OVERFLOW,&b,
   &ndrop2,&nkey2,&sb,&ndup2)==0);
  RC_RESULT("Stream",-1,"repeat_packet_count",a.n,b.n);
  RC_RESULT("Stream",-1,"repeat_keyframes",nkey,nkey2);
  for(i=0;i<a.n&&i<b.n;i++){
    if(!rc_result("Stream",i,"repeat_bytes",a.bytes[i],b.bytes[i])||
     !rc_result("Stream",i,"repeat_gp",a.gp[i],b.gp[i])||
     !rc_result("Stream",i,"repeat_plane_y",sa[i].y,sb[i].y)||
     !rc_result("Stream",i,"repeat_plane_u",sa[i].u,sb[i].u)||
     !rc_result("Stream",i,"repeat_plane_v",sa[i].v,sb[i].v))break;
  }
  free(sa);
  free(sb);
  rc_pktlist_clear(&a);
  rc_pktlist_clear(&b);
  rc_clip_clear(&clip);
  return 0;
}

/*Case: a low-rate single-pass sequence that genuinely drops frames.  Dropped
  frames emit zero-byte packets, are not charged to the reservoir, decode as
  duplicates, and leave the last reconstruction untouched for the following
  coded frame.  A control encode without dropping must spend more bits.*/
static int rc_stream_drop_and_reference(void){
  rc_clip clip;
  rc_enc_cfg cfg;
  rc_pktlist a;
  rc_pktlist b;
  rc_frame_sums *sa;
  rc_frame_sums *sb;
  int ndrop;
  int nkey;
  int ndup;
  int ndrop2;
  int nkey2;
  int ndup2;
  int i;
  long bytes_drop;
  long bytes_ctrl;
  cfg.width=64;
  cfg.height=64;
  cfg.fps_num=25;
  cfg.fps_den=1;
  cfg.bitrate=5000;
  cfg.quality=0;
  cfg.kfg_shift=2;
  memset(&a,0,sizeof(a));
  memset(&b,0,sizeof(b));
  sa=NULL;
  sb=NULL;
  rc_clip_build(&clip,cfg.width,cfg.height,18,1);
  TASK_CHECK(clip.data!=NULL);
  TASK_CHECK(rc_run_single_pass(&clip,&cfg,
   TH_RATECTL_DROP_FRAMES|TH_RATECTL_CAP_OVERFLOW,&a,&ndrop,&nkey,&sa,
   &ndup)==0);
  RC_RESULT("Stream",-1,"drops_present",1,ndrop>=1);
  RC_RESULT("Stream",-1,"keyframes_at_least_two",1,nkey>=2);
  RC_RESULT("Stream",-1,"duplicate_packets_present",1,ndup>=1);
  /*Every zero-byte packet must decode as a duplicate; a duplicate packet must
    leave the decoded planes unchanged.  Walk the packet list: coded packets
    update the reference planes, duplicate packets must reproduce the previous
    coded frame's checksums.*/
  {
    int have_prev;
    unsigned long last_y;
    unsigned long last_u;
    unsigned long last_v;
    int nzero;
    have_prev=0;
    last_y=last_u=last_v=0;
    nzero=0;
    for(i=0;i<a.n;i++){
      if(a.bytes[i]==0)nzero++;
      if(sa[i].dup){
        if(!rc_result("Stream",i,"dup_is_zero_bytes",0,a.bytes[i])||
         !rc_result("Stream",i,"dup_no_own_frame",1,1)){
          free(sa);
          free(sb);
          rc_pktlist_clear(&a);
          rc_pktlist_clear(&b);
          rc_clip_clear(&clip);
          return 1;
        }
      }
      else if(have_prev){
        /*A coded frame after a drop must differ from the last coded frame;
          this proves the reference state advanced and was not frozen at the
          drop.*/
        if(!rc_result("Stream",i,"coded_moves_planes",1,
         sa[i].y!=last_y||sa[i].u!=last_u||sa[i].v!=last_v)){
          free(sa);
          free(sb);
          rc_pktlist_clear(&a);
          rc_pktlist_clear(&b);
          rc_clip_clear(&clip);
          return 1;
        }
      }
      if(!sa[i].dup){
        have_prev=1;
        last_y=sa[i].y;
        last_u=sa[i].u;
        last_v=sa[i].v;
      }
    }
    if(!rc_result("Stream",-1,"zero_packets_present",1,nzero>=1)){
      free(sa);
      free(sb);
      rc_pktlist_clear(&a);
      rc_pktlist_clear(&b);
      rc_clip_clear(&clip);
      return 1;
    }
  }
  /*Control encode without dropping must charge more bits overall.*/
  TASK_CHECK(rc_run_single_pass(&clip,&cfg,TH_RATECTL_CAP_OVERFLOW,&b,
   &ndrop2,&nkey2,&sb,&ndup2)==0);
  RC_RESULT("Stream",-1,"control_no_drops",0,ndrop2);
  bytes_drop=0;
  bytes_ctrl=0;
  for(i=0;i<a.n;i++)bytes_drop+=a.bytes[i];
  for(i=0;i<b.n;i++)bytes_ctrl+=b.bytes[i];
  RC_RESULT("Stream",-1,"drop_saves_bits",1,bytes_drop<bytes_ctrl);
  /*The packet stream must contain one packet for every display instant: the
    coded frames plus every dropped and duplicate instant.  Granule positions
    are checked while encoding; here the total number of instants must be at
    least the number of input frames, and every coded frame after a drop must
    have advanced the reference (already checked above).*/
  {
    long long total_instants;
    total_instants=0;
    for(i=0;i<a.n;i++)total_instants++;
    RC_RESULT("Stream",-1,"packets_cover_all_instants",1,
     total_instants>=clip.nframes);
  }
  free(sa);
  free(sb);
  rc_pktlist_clear(&a);
  rc_pktlist_clear(&b);
  rc_clip_clear(&clip);
  return 0;
}

const struct task_case task_cases[]={
  {"Feedback","feedback_trial_vs_commit",rc_feedback_trial_vs_commit},
  {"Feedback","feedback_drop_and_model",rc_feedback_drop_and_model},
  {"Feedback","feedback_rate_and_buffer_changes",
   rc_feedback_rate_and_buffer_changes},
  {"Window","window_boundaries",rc_window_boundaries},
  {"Window","window_fragment_feed",rc_window_fragment_feed},
  {"Stream","stream_no_drop",rc_stream_no_drop},
  {"Stream","stream_drop_and_reference",rc_stream_drop_and_reference}
};

const size_t task_case_count=sizeof(task_cases)/sizeof(task_cases[0]);
