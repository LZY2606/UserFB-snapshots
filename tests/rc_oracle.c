/*Independent numerical reference for the libtheora rate controller.
  This file deliberately contains its own accumulators and loops.  It does not
  call the production rate-control entry points and does not copy their loop
  bodies; only the scalar log/exp conversions from lib/mathops.c are reused.

  Fixed-point units are documented in rc_oracle.h.  In brief: logs are Q57
  (1<<57 per octave), per-frame metrics are Q24, exp[] is Q8, and bit counts
  are plain integers.  Saturation and rounding follow the conventions stated
  there.*/

#include <stdio.h>
#include <string.h>
#include "rc_oracle.h"

#define RC_Q57(_v) ((ogg_int64_t)(_v)*((ogg_int64_t)1<<57))

ogg_int64_t rc_oracle_bits_per_frame(const th_info *_info){
  ogg_int64_t bpf;
  bpf=(ogg_int64_t)_info->target_bitrate*_info->fps_denominator/
   _info->fps_numerator;
  if(bpf>0x400000000000LL)return 0x400000000000LL;
  if(bpf<32)return 32;
  return bpf;
}

ogg_int64_t rc_oracle_buffer_max(ogg_int64_t _bits_per_frame,int _buf_delay){
  return _bits_per_frame*_buf_delay;
}

ogg_int64_t rc_oracle_buffer_target(ogg_int64_t _bits_per_frame,int _buf_delay,
 unsigned _keyframe_frequency_force){
  int nframes;
  ogg_int64_t max;
  max=rc_oracle_buffer_max(_bits_per_frame,_buf_delay);
  nframes=(int)((ogg_int64_t)_keyframe_frequency_force<_buf_delay?
   (int)_keyframe_frequency_force:_buf_delay);
  return (max+1>>1)+(_bits_per_frame+2>>2)*nframes;
}

ogg_int64_t rc_oracle_buf_delta(ogg_int64_t _bits_per_frame,
 unsigned _dup_count){
  /*The committed instant carries the current frame plus every requested
    duplicate: (1+dup_count) frame intervals of bit supply.*/
  return _bits_per_frame*(ogg_int64_t)(1+_dup_count);
}

ogg_int64_t rc_oracle_fullness_update(ogg_int64_t _fullness,
 ogg_int64_t _buf_delta,long _bits,int _cap_overflow,int _cap_underflow,
 ogg_int64_t _max){
  ogg_int64_t f;
  f=_fullness+_buf_delta-_bits;
  if(_cap_overflow&&f>_max)f=_max;
  if(_cap_underflow&&f<0)f=0;
  return f;
}

ogg_int32_t rc_oracle_q57_to_q24(ogg_int64_t _v){
  ogg_int64_t r;
  /*Round-to-nearest at bit 33 and clamp to the signed 32-bit range.*/
  r=_v+((ogg_int64_t)1<<32)>>33;
  if(r<-0x7FFFFFFF-1)r=-0x7FFFFFFF-1;
  if(r>0x7FFFFFFF)r=0x7FFFFFFF;
  return (ogg_int32_t)r;
}

ogg_int64_t rc_oracle_bexp_q24(ogg_int32_t _log_scale){
  /*Q24 log -> Q24 scale.  Saturate when the exponent would reach 2**47.*/
  if(_log_scale<(ogg_int32_t)23<<24){
    ogg_int64_t r;
    r=oc_bexp64(((ogg_int64_t)_log_scale<<33)+RC_Q57(24));
    return r<0x7FFFFFFFFFFFLL?r:0x7FFFFFFFFFFFLL;
  }
  return 0x7FFFFFFFFFFFLL;
}

ogg_int64_t rc_oracle_model_log_scale_q57(long _bits,int _qti,
 ogg_int64_t _log_qtarget,unsigned _exp,ogg_int64_t _log_npixels){
  ogg_int64_t log_bits;
  ogg_int64_t log_qexp;
  ogg_int64_t log_scale;
  (void)_qti;
  if(_bits<=0){
    /*No coded blocks: fixed sentinel logarithm.*/
    return RC_Q57(-64);
  }
  log_bits=oc_blog64(_bits);
  log_qexp=(_log_qtarget-RC_Q57(2))>>6;
  log_qexp*=((ogg_int64_t)_exp);
  log_scale=log_bits-_log_npixels+log_qexp;
  return log_scale<RC_Q57(16)?log_scale:RC_Q57(16);
}

ogg_int64_t rc_oracle_predicted_bits(ogg_int64_t _log_cur_scale_q57,
 ogg_int64_t _log_npixels,ogg_int64_t _log_qtarget,unsigned _exp){
  ogg_int64_t log_qexp;
  log_qexp=(_log_qtarget-RC_Q57(2))>>6;
  log_qexp*=((ogg_int64_t)_exp);
  return oc_bexp64(_log_cur_scale_q57+_log_npixels-log_qexp);
}

static ogg_int64_t rc_le(const unsigned char *_p,int _n){
  ogg_int64_t v;
  int i;
  v=0;
  for(i=_n;i-->0;)v=v<<8|_p[i];
  return v;
}

int rc_oracle_pass1_parse(const unsigned char *_data,size_t _bytes,
 rc_oracle_pass1 *_p1){
  static const unsigned char magic[4]={'O','T','2','P'};
  ogg_uint32_t nframes;
  ogg_int64_t sum[2];
  size_t off;
  size_t i;
  if(_data==NULL||_p1==NULL||_bytes<38)return 1;
  if(memcmp(_data,magic,4))return 1;
  if(rc_le(_data+4,4)!=2)return 1;
  memset(_p1,0,sizeof(*_p1));
  _p1->frames_total[0]=(ogg_uint32_t)rc_le(_data+8,4);
  _p1->frames_total[1]=(ogg_uint32_t)rc_le(_data+12,4);
  _p1->frames_total[2]=(ogg_uint32_t)rc_le(_data+16,4);
  _p1->exp[0]=(int)rc_le(_data+20,1);
  _p1->exp[1]=(int)rc_le(_data+21,1);
  _p1->scale_sum[0]=rc_le(_data+22,8);
  _p1->scale_sum[1]=rc_le(_data+30,8);
  nframes=_p1->frames_total[0]+_p1->frames_total[1];
  if(nframes>RC_ORACLE_MAX_RECORDS)return 1;
  if(_bytes!=38+(size_t)nframes*12)return 1;
  sum[0]=sum[1]=0;
  _p1->nrecords=nframes;
  for(i=0,off=38;i<nframes;i++,off+=12){
    ogg_uint32_t dup;
    dup=(ogg_uint32_t)rc_le(_data+off,4);
    _p1->records[i].frame_type=(dup&0x80000000U)>>31;
    _p1->records[i].dup_count=dup&0x7FFFFFFFU;
    _p1->records[i].log_scale=(ogg_int32_t)rc_le(_data+off+4,4);
    _p1->records[i].activity_avg=(unsigned)rc_le(_data+off+8,4);
    sum[_p1->records[i].frame_type]+=
     rc_oracle_bexp_q24(_p1->records[i].log_scale);
  }
  /*The header summary must agree with the records it summarizes.*/
  if(sum[0]!=_p1->scale_sum[0]||sum[1]!=_p1->scale_sum[1])return 2;
  return 0;
}

void rc_oracle_window_at(const rc_oracle_pass1 *_p1,long _committed,
 int _buf_delay,rc_oracle_window *_win){
  size_t nrecords;
  size_t i;
  int t;
  memset(_win,0,sizeof(*_win));
  nrecords=_p1->nrecords;
  /*Every uncommitted record is still left to encode.*/
  _win->frames_left[0]=_p1->frames_total[0];
  _win->frames_left[1]=_p1->frames_total[1];
  _win->frames_left[2]=_p1->frames_total[2];
  for(i=0;i<(size_t)(_committed+1)&&i<nrecords;i++){
    t=_p1->records[i].frame_type;
    _win->frames_left[t]--;
    _win->frames_left[2]-=_p1->records[i].dup_count;
  }
  /*A window starts at the display time of the next uncommitted frame.
    Committed frames contribute their dup_count+1 display instants.*/
  _win->window0=(int)(_committed+1);
  for(i=0;i<(size_t)(_committed+1)&&i<nrecords;i++){
    _win->window0+=_p1->records[i].dup_count;
  }
  _win->window_end=_win->window0;
  /*Extend the window until _buf_delay display instants are covered, or until
    no records remain.  A record with dup_count duplicates contributes
    dup_count+1 instants; duplicates count toward the window length but not
    toward nframes.*/
  for(i=(size_t)(_committed+1);i<nrecords;i++){
    int span;
    if(_win->window_end-_win->window0>=_buf_delay)break;
    span=_p1->records[i].dup_count+1;
    t=_p1->records[i].frame_type;
    _win->nframes[t]++;
    _win->nframes[2]+=_p1->records[i].dup_count;
    _win->scale_sum[t]+=rc_oracle_bexp_q24(_p1->records[i].log_scale);
    _win->window_end+=span;
    _win->nrecords++;
  }
}

int rc_oracle_expect(const char *_group,int _frame,const char *_field,
 long long _expected,long long _actual){
  if(_expected==_actual)return 1;
  /*Print exactly one diagnostic per first deviation, in the stable format the
    audit harness matches.*/
  fprintf(stderr,"RC_MISMATCH %s frame=%d field=%s expected=%lld actual=%lld\n",
   _group,_frame,_field,_expected,_actual);
  return 0;
}
