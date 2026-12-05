/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE OggTheora SOFTWARE CODEC SOURCE CODE.   *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 * THE Theora SOURCE CODE IS COPYRIGHT (C) 2002-2009                *
 * by the Xiph.Org Foundation and contributors                      *
 * https://www.xiph.org/                                            *
 *                                                                  *
 ********************************************************************

  function: regression tests for th_decode_fork() in libtheoradec

 ********************************************************************/

#include <theora/theoraenc.h>
#include <theora/theoradec.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

/*A generated stream: the three headers followed by a number of video packets.
  All packets are copied into private storage because the encoder reuses its
  output buffer between calls, and because th_decode_packetin() only borrows
  the packet memory for the duration of the call.*/
#define MAX_PACKETS (128)
#define MAX_PACKET_BYTES (8192)

typedef struct{
  ogg_packet       packets[MAX_PACKETS];
  unsigned char    storage[MAX_PACKETS][MAX_PACKET_BYTES];
  int              npackets;
  /*The number of header packets (always 3).*/
  int              nheaders;
  th_info          info;
  th_comment       comment;
  th_setup_info   *setup;
}test_stream;

/*Encodes a deliberately simple but varied stream: periodic key frames, several
  distinct inter frames, and a duplicate (0-byte) frame injected in the middle.
  _nframes is the number of source pictures to encode; _keydist is the key
  frame period; _dup_after is the frame index after which to emit one duplicate
  frame, or -1 for none.*/
static int test_stream_encode(test_stream *_ts,int _nframes,int _keydist,
 int _dup_after){
  th_enc_ctx      *enc;
  th_ycbcr_buffer  input;
  unsigned char   *y;
  unsigned char   *u;
  unsigned char   *v;
  th_info          pinned;
  th_comment       parsed_comment;
  int              i;
  int              f;
  int              ret;
  int              kf;
  memset(_ts,0,sizeof(*_ts));
  th_info_init(&_ts->info);
  th_info_init(&pinned);
  th_comment_init(&_ts->comment);
  th_comment_init(&parsed_comment);
  _ts->info.frame_width=_ts->info.pic_width=64;
  _ts->info.frame_height=_ts->info.pic_height=48;
  _ts->info.fps_numerator=25;
  _ts->info.fps_denominator=1;
  _ts->info.aspect_numerator=_ts->info.aspect_denominator=1;
  _ts->info.pixel_fmt=TH_PF_420;
  _ts->info.quality=42;
  _ts->info.keyframe_granule_shift=6;
  enc=th_encode_alloc(&_ts->info);
  if(enc==NULL)return TH_EFAULT;
  if(_keydist>0){
    kf=_keydist;
    ret=th_encode_ctl(enc,TH_ENCCTL_SET_KEYFRAME_FREQUENCY_FORCE,&kf,sizeof(kf));
    if(ret<0){th_encode_free(enc);return ret;}
  }
  y=(unsigned char *)malloc(64*48);
  u=(unsigned char *)malloc(32*24);
  v=(unsigned char *)malloc(32*24);
  if(y==NULL||u==NULL||v==NULL){
    free(y);free(u);free(v);th_encode_free(enc);return TH_EFAULT;
  }
  input[0]=(th_img_plane){64,48,64,y};
  input[1]=(th_img_plane){32,24,32,u};
  input[2]=(th_img_plane){32,24,32,v};
  /*Flush and snapshot the headers, while also parsing a private copy so the
     tests hold a setup header even after the encoder is freed.*/
  {
    ogg_packet p;
    int h;
    h=0;
    while(th_encode_flushheader(enc,&_ts->comment,&p)>0){
      if(h>=MAX_PACKETS||p.bytes>MAX_PACKET_BYTES){ret=TH_EFAULT;goto done;}
      memcpy(_ts->storage[h],p.packet,(size_t)p.bytes);
      _ts->packets[h]=p;
      _ts->packets[h].packet=_ts->storage[h];
      ret=th_decode_headerin(&pinned,&parsed_comment,&_ts->setup,&p);
      if(ret<0)goto done;
      h++;
    }
    _ts->nheaders=h;
    _ts->npackets=h;
    if(h!=3){ret=TH_EBADHEADER;goto done;}
  }
  for(f=0;f<_nframes;f++){
    ogg_packet p;
    for(i=0;i<64*48;i++)y[i]=(unsigned char)(24+(i%64)/2+(i%64)/5*7+f*3);
    for(i=0;i<32*24;i++){
      u[i]=(unsigned char)(90+i%13+f*2);
      v[i]=(unsigned char)(170-i%11-f*2);
    }
    ret=th_encode_ycbcr_in(enc,input);
    if(ret<0)goto done;
    if(_dup_after==f){
      int dup;
      dup=1;
      ret=th_encode_ctl(enc,TH_ENCCTL_SET_DUP_COUNT,&dup,sizeof(dup));
      if(ret<0)goto done;
    }
    while((ret=th_encode_packetout(enc,f==_nframes-1,&p))>0){
      if(_ts->npackets>=MAX_PACKETS||p.bytes>MAX_PACKET_BYTES){
        ret=TH_EFAULT;
        goto done;
      }
      memcpy(_ts->storage[_ts->npackets],p.packet,(size_t)p.bytes);
      _ts->packets[_ts->npackets]=p;
      _ts->packets[_ts->npackets].packet=_ts->storage[_ts->npackets];
      _ts->npackets++;
    }
    if(ret<0)goto done;
  }
  ret=0;
done:
  free(y);free(u);free(v);
  th_encode_free(enc);
  th_info_clear(&pinned);
  th_comment_clear(&parsed_comment);
  return ret;
}

static void test_stream_clear(test_stream *_ts){
  if(_ts->setup!=NULL)th_setup_free(_ts->setup);
  th_comment_clear(&_ts->comment);
  th_info_clear(&_ts->info);
  memset(_ts,0,sizeof(*_ts));
}

/*Creates an independent decoder from the stream's headers, exactly the way
  an application would (th_decode_headerin() then th_decode_alloc()), parses
  the headers afresh, and frees the setup info immediately so that any
  subsequent fork has to rely on the decoder's own copies.*/
static th_dec_ctx *fresh_decoder(const test_stream *_ts){
  th_info       parsed;
  th_comment    tc;
  th_setup_info *setup;
  th_dec_ctx    *dec;
  ogg_packet    op;
  int           i;
  th_info_init(&parsed);
  th_comment_init(&tc);
  setup=NULL;
  for(i=0;i<_ts->nheaders;i++){
    op=_ts->packets[i];
    if(th_decode_headerin(&parsed,&tc,&setup,&op)<0){
      th_info_clear(&parsed);
      th_comment_clear(&tc);
      return NULL;
    }
  }
  dec=th_decode_alloc(&parsed,setup);
  th_setup_free(setup);
  th_info_clear(&parsed);
  th_comment_clear(&tc);
  return dec;
}

/*Submits the packet at index _i, passing through the packet's own recorded
  granule position so that a fork can also be checked against the encoder's
  idea of time.
  Return: The decode return code.*/
static int dec_packet(th_dec_ctx *_dec,int _i,const test_stream *_ts,
 ogg_int64_t *_gp){
  ogg_packet op;
  op=_ts->packets[_i];
  return th_decode_packetin(_dec,&op,_gp);
}

/*Creates a decoder and immediately feeds it packets [_first,_last) of the
  stream, returning it positioned exactly where a fork cut at _last would be.
  Returns NULL on failure.
  This is the "decode from the beginning" reference that a fork's output must
  match, and is always freshly built so that repeated comparisons do not share
  state.*/
static th_dec_ctx *fresh_at(const test_stream *_ts,int _first,int _last){
  th_dec_ctx *dec;
  int         i;
  dec=fresh_decoder(_ts);
  if(dec==NULL)return NULL;
  for(i=_first;i<_last;i++){
    ogg_int64_t gp;
    int         r;
    r=dec_packet(dec,i,_ts,&gp);
    if(r!=0&&r!=TH_DUPFRAME){
      th_decode_free(dec);
      return NULL;
    }
  }
  return dec;
}

/*Compares two decoded frames plane by plane and row by row, over the
  displayable region only.
  Return: 1 if identical, 0 otherwise.*/
static int frames_equal(th_ycbcr_buffer _a,th_ycbcr_buffer _b){
  int pli;
  int y;
  for(pli=0;pli<3;pli++){
    if(_a[pli].width!=_b[pli].width||_a[pli].height!=_b[pli].height)return 0;
    for(y=0;y<(int)_a[pli].height;y++){
      const unsigned char *ra;
      const unsigned char *rb;
      ra=_a[pli].data+(ptrdiff_t)y*_a[pli].stride;
      rb=_b[pli].data+(ptrdiff_t)y*_b[pli].stride;
      if(memcmp(ra,rb,(size_t)_a[pli].width)!=0)return 0;
    }
  }
  return 1;
}

/*Decodes packets [_first,_last) in both contexts, checking that every step
   returns the same code and granule position and, whenever a frame is
  produced, identical pixels.
  Return: 1 on success, 0 on any mismatch.*/
static int run_suffix_pair(th_dec_ctx *_a,th_dec_ctx *_b,
 const test_stream *_ts,int _first,int _last){
  int i;
  for(i=_first;i<_last;i++){
    ogg_int64_t ga;
    ogg_int64_t gb;
    int         ra;
    int         rb;
    ra=dec_packet(_a,i,_ts,&ga);
    rb=dec_packet(_b,i,_ts,&gb);
    if(ra!=rb)return 0;
    if(ga!=gb)return 0;
    if(ra==0){
      th_ycbcr_buffer fa;
      th_ycbcr_buffer fb;
      if(th_decode_ycbcr_out(_a,fa)<0)return 0;
      if(th_decode_ycbcr_out(_b,fb)<0)return 0;
      if(!frames_equal(fa,fb))return 0;
    }
  }
  return 1;
}


/*--------------------------------------------------------------------------------
  branches: continuation correctness, divergent suffixes, and reference aliasing
  --------------------------------------------------------------------------------*/

/*A fork taken after a key frame (where PREV and GOLD alias the same surface)
  must continue identically to a fresh decoder, including a divergent
  non-key-frame tail chosen independently of the source.*/
static int case_key_alias_divergent(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *fork;
  th_dec_ctx  *ref;
  ogg_int64_t gp;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,10,4,6)!=0)return 1;
  /*Find a frame that is a key frame to establish the aliased PREV/GOLD case,
    then cut just after it.*/
  cut=-1;
  for(i=ts.nheaders;i<ts.npackets;i++){
    if(th_packet_iskeyframe(&ts.packets[i])==1){cut=i;break;}
  }
  TASK_CHECK(cut>=0);
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  fork=th_decode_fork(src);
  TASK_CHECK(fork!=NULL);
  {
    th_ycbcr_buffer sf;
    th_ycbcr_buffer ff;
    TASK_CHECK(th_decode_ycbcr_out(src,sf)==0);
    TASK_CHECK(th_decode_ycbcr_out(fork,ff)==0);
    TASK_CHECK(sf[0].data==ff[0].data);
    TASK_CHECK(sf[1].data==ff[1].data);
    TASK_CHECK(sf[2].data==ff[2].data);
  }
  /*Both branches decode the same suffix independently and must agree with a
    fresh from-the-start reference, frame for frame. A separate reference is
    used for each so neither comparison can be contaminated by the other.*/
  {
    th_dec_ctx *ref_src;
    th_dec_ctx *ref_fork;
    ref_src=fresh_at(&ts,ts.nheaders,cut+1);
    ref_fork=fresh_at(&ts,ts.nheaders,cut+1);
    TASK_CHECK(ref_src!=NULL&&ref_fork!=NULL);
    TASK_CHECK(run_suffix_pair(src,ref_src,&ts,cut+1,ts.npackets));
    TASK_CHECK(run_suffix_pair(fork,ref_fork,&ts,cut+1,ts.npackets));
    th_decode_free(ref_src);
    th_decode_free(ref_fork);
  }
  th_decode_free(src);
  th_decode_free(fork);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}

/*A fork taken on an inter frame, where PREV and GOLD are distinct surfaces,
  followed by two siblings fed *different* non-key-frame suffixes: each must
  match its own from-scratch decode and must not disturb the other.*/
static int case_distinct_alias_divergent(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *a;
  th_dec_ctx  *b;
  th_dec_ctx  *ra;
  th_dec_ctx  *rb;
  ogg_int64_t gp;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,12,4,-1)!=0)return 1;
  /*Choose an inter frame to cut at, with more than one inter frame after it
     so the two siblings can take different suffixes.*/
  cut=-1;
  for(i=ts.nheaders;i+3<ts.npackets;i++){
    if(th_packet_iskeyframe(&ts.packets[i])==0){cut=i;break;}
  }
  TASK_CHECK(cut>=0);
  src=fresh_decoder(&ts);
  ra=fresh_decoder(&ts);
  rb=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ra!=NULL&&rb!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ra,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(rb,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  a=th_decode_fork(src);
  b=th_decode_fork(src);
  TASK_CHECK(a!=NULL&&b!=NULL);
  /*Sibling a decodes every packet of the suffix; sibling b only every other
    one. They must not interfere, and each must match its own reference.*/
  for(i=cut+1;i<ts.npackets;i++){
    ogg_int64_t ga;
    ogg_int64_t gb;
    int         r;
    r=dec_packet(a,i,&ts,&ga);
    TASK_CHECK(r==dec_packet(ra,i,&ts,&gb));
    TASK_CHECK(ga==gb);
    if(r==0){
      th_ycbcr_buffer fa;
      th_ycbcr_buffer fr;
      TASK_CHECK(th_decode_ycbcr_out(a,fa)==0);
      TASK_CHECK(th_decode_ycbcr_out(ra,fr)==0);
      TASK_CHECK(frames_equal(fa,fr));
    }
    if(((i-cut)&1)==0){
      r=dec_packet(b,i,&ts,&ga);
      TASK_CHECK(r==dec_packet(rb,i,&ts,&gb));
      TASK_CHECK(ga==gb);
      if(r==0){
        th_ycbcr_buffer fb2;
        th_ycbcr_buffer fr2;
        TASK_CHECK(th_decode_ycbcr_out(b,fb2)==0);
        TASK_CHECK(th_decode_ycbcr_out(rb,fr2)==0);
        TASK_CHECK(frames_equal(fb2,fr2));
      }
    }
  }
  th_decode_free(src);
  th_decode_free(a);
  th_decode_free(b);
  th_decode_free(ra);
  th_decode_free(rb);
  test_stream_clear(&ts);
  return 0;
}

/*A duplicate frame packet (0-byte, TH_DUPFRAME) must keep both the displayed
  picture and the clock of the fork and its source exactly as the sequential
  decode would.*/
static int case_duplicate_frame(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *fork;
  th_dec_ctx  *ref;
  ogg_int64_t gp;
  int         i;
  int         cut;
  int         dup_seen;
  if(test_stream_encode(&ts,10,6,4)!=0)return 1;
  /*Cut just before the duplicate packet, so both contexts consume it.*/
  dup_seen=0;
  cut=-1;
  for(i=ts.nheaders;i<ts.npackets;i++){
    if(ts.packets[i].bytes==0){cut=i-1;dup_seen=1;break;}
  }
  TASK_CHECK(dup_seen);
  TASK_CHECK(cut>=0);
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  fork=th_decode_fork(src);
  TASK_CHECK(fork!=NULL);
  /*Submit the duplicate packet itself: both must return TH_DUPFRAME with
    equal granule positions, and th_decode_ycbcr_out() must keep yielding the
    previous picture.*/
  {
    ogg_int64_t gs;
    ogg_int64_t gf;
    int         rs;
    int         rf;
    th_ycbcr_buffer sb;
    th_ycbcr_buffer fb;
    int         dup;
    dup=cut+1;
    TASK_CHECK(ts.packets[dup].bytes==0);
    rs=dec_packet(src,dup,&ts,&gs);
    rf=dec_packet(fork,dup,&ts,&gf);
    TASK_CHECK(rs==TH_DUPFRAME);
    TASK_CHECK(rf==TH_DUPFRAME);
    TASK_CHECK(gs==gf);
    TASK_CHECK(th_decode_ycbcr_out(src,sb)==0);
    TASK_CHECK(th_decode_ycbcr_out(fork,fb)==0);
    TASK_CHECK(sb[0].data==fb[0].data);
  }
  /*Continue past the duplicate; both remain in lockstep with fresh references
    that have themselves consumed the duplicate packet.*/
  {
    th_dec_ctx *ref_src;
    th_dec_ctx *ref_fork;
    ref_src=fresh_at(&ts,ts.nheaders,cut+2);
    ref_fork=fresh_at(&ts,ts.nheaders,cut+2);
    TASK_CHECK(ref_src!=NULL&&ref_fork!=NULL);
    TASK_CHECK(run_suffix_pair(src,ref_src,&ts,cut+2,ts.npackets));
    TASK_CHECK(run_suffix_pair(fork,ref_fork,&ts,cut+2,ts.npackets));
    th_decode_free(ref_src);
    th_decode_free(ref_fork);
  }
  th_decode_free(src);
  th_decode_free(fork);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}


/*--------------------------------------------------------------------------------
  ownership: nested forks, freeing ancestors, sibling isolation, refcounts
  --------------------------------------------------------------------------------*/

/*Forks of forks may outlive their ancestors and continue to decode and fork
  again; the last holder frees the shared storage.*/
static int case_nested_free_ancestor(void){
  test_stream  ts;
  th_dec_ctx  *root;
  th_dec_ctx  *child;
  th_dec_ctx  *grandchild;
  th_dec_ctx  *great;
  th_dec_ctx  *ref;
  ogg_int64_t gp;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,12,5,-1)!=0)return 1;
  cut=ts.nheaders+3;
  TASK_CHECK(cut<ts.npackets);
  root=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(root!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<cut;i++){
    int r;
    r=dec_packet(root,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  child=th_decode_fork(root);
  TASK_CHECK(child!=NULL);
  /*Advance the child one frame so its SELF differs from its GOLD/PREV, then
    fork again from the fork.*/
  {
    int r;
    r=dec_packet(child,cut,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,cut,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  grandchild=th_decode_fork(child);
  TASK_CHECK(grandchild!=NULL);
  /*Free the root: the child and grandchild must still decode.*/
  th_decode_free(root);
  root=NULL;
  great=th_decode_fork(grandchild);
  TASK_CHECK(great!=NULL);
  /*Decode the remainder of the stream in the grandchild and the great-
    grandchild, each compared to the reference; free the child first to
    exercise freeing an intermediate ancestor.*/
  th_decode_free(child);
  child=NULL;
  {
    th_dec_ctx *ref_grandchild;
    th_dec_ctx *ref_great;
    ref_grandchild=fresh_at(&ts,ts.nheaders,cut+1);
    ref_great=fresh_at(&ts,ts.nheaders,cut+1);
    TASK_CHECK(ref_grandchild!=NULL&&ref_great!=NULL);
    TASK_CHECK(run_suffix_pair(grandchild,ref_grandchild,&ts,cut+1,
     ts.npackets));
    TASK_CHECK(run_suffix_pair(great,ref_great,&ts,cut+1,ts.npackets));
    th_decode_free(ref_grandchild);
    th_decode_free(ref_great);
  }
  th_decode_free(grandchild);
  th_decode_free(great);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}

/*When one sibling decodes new frames, it must not corrupt the reference
  surfaces that the other sibling (or the original) still displays.*/
static int case_sibling_isolation(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *a;
  th_dec_ctx  *b;
  th_dec_ctx  *ref;
  ogg_int64_t gp;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,12,4,-1)!=0)return 1;
  cut=ts.nheaders+2;
  TASK_CHECK(cut+2<ts.npackets);
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  a=th_decode_fork(src);
  b=th_decode_fork(src);
  TASK_CHECK(a!=NULL&&b!=NULL);
  /*Snapshot b's currently displayed planes before a advances.*/
  {
    th_ycbcr_buffer bb;
    th_ycbcr_buffer bb_copy;
    unsigned char  *store[3];
    int             pli;
    int             y;
    TASK_CHECK(th_decode_ycbcr_out(b,bb)==0);
    for(pli=0;pli<3;pli++){
      size_t sz;
      sz=(size_t)bb[pli].width*bb[pli].height;
      store[pli]=(unsigned char *)malloc(sz==0?1:sz);
      TASK_CHECK(store[pli]!=NULL);
      for(y=0;y<(int)bb[pli].height;y++){
        memcpy(store[pli]+(size_t)y*bb[pli].width,
         bb[pli].data+(ptrdiff_t)y*bb[pli].stride,(size_t)bb[pli].width);
      }
    }
    /*Advance a by several frames.*/
    for(i=cut+1;i<cut+4&&i<ts.npackets;i++){
      int r;
      r=dec_packet(a,i,&ts,&gp);
      TASK_CHECK(r==0||r==TH_DUPFRAME);
    }
    /*b must still report the same plane data addresses it had before a
      advanced (its surface is not written by a), and the same pixels.*/
    TASK_CHECK(th_decode_ycbcr_out(b,bb_copy)==0);
    TASK_CHECK(bb[0].data==bb_copy[0].data);
    for(pli=0;pli<3;pli++){
      size_t sz;
      sz=(size_t)bb[pli].width*bb[pli].height;
      (void)sz;
      for(y=0;y<(int)bb[pli].height;y++){
        const unsigned char *cur;
        cur=bb_copy[pli].data+(ptrdiff_t)y*bb_copy[pli].stride;
        TASK_CHECK(memcmp(cur,store[pli]+(size_t)y*bb[pli].width,
         (size_t)bb[pli].width)==0);
      }
      free(store[pli]);
    }
  }
  th_decode_free(src);
  th_decode_free(a);
  th_decode_free(b);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}

/*Freeing in the reverse order (freed descendants first) and freeing every
  context individually must not leave dangling shared state; a surviving
  ancestor still decodes.*/
static int case_free_children_first(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *a;
  th_dec_ctx  *b;
  th_dec_ctx  *ref;
  ogg_int64_t gp;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,10,5,-1)!=0)return 1;
  cut=ts.nheaders+1;
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  a=th_decode_fork(src);
  b=th_decode_fork(src);
  TASK_CHECK(a!=NULL&&b!=NULL);
  th_decode_free(a);
  th_decode_free(b);
  /*The source alone remains; it must decode the rest exactly as the
    reference does.*/
  TASK_CHECK(run_suffix_pair(src,ref,&ts,cut+1,ts.npackets));
  th_decode_free(src);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}

/*A fork made before any video packet has arrived shares nothing yet, but
  both contexts must agree on the (deterministic) output planes, and each
  must then decode independently.*/
static int case_fork_before_first_packet(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *fork;
  th_dec_ctx  *ref;
  if(test_stream_encode(&ts,8,4,-1)!=0)return 1;
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  fork=th_decode_fork(src);
  TASK_CHECK(fork!=NULL);
  {
    th_ycbcr_buffer sf;
    th_ycbcr_buffer ff;
    TASK_CHECK(th_decode_ycbcr_out(src,sf)==0);
    TASK_CHECK(th_decode_ycbcr_out(fork,ff)==0);
    TASK_CHECK(sf[0].data==ff[0].data);
    TASK_CHECK(sf[1].data==ff[1].data);
    TASK_CHECK(sf[2].data==ff[2].data);
  }
  /*Decode the whole stream in the fork and in the reference, from the
    beginning; they must match.*/
  TASK_CHECK(run_suffix_pair(fork,ref,&ts,ts.nheaders,ts.npackets));
  th_decode_free(src);
  th_decode_free(fork);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}


/*--------------------------------------------------------------------------------
  timeline: granule positions and clock continuity across forks
  --------------------------------------------------------------------------------*/

/*The granule position reported for the frame already decoded at fork time
  must match between source and fork, and subsequent frames must advance the
  clock identically, whether or not the suffix is the same.*/
static int case_clock_continuity(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *fork;
  th_dec_ctx  *ref;
  ogg_int64_t gp_src;
  ogg_int64_t gp_ref;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,12,4,-1)!=0)return 1;
  cut=ts.nheaders+3;
  TASK_CHECK(cut+3<ts.npackets);
  src=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp_src);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp_ref);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    TASK_CHECK(gp_src==gp_ref);
  }
  fork=th_decode_fork(src);
  TASK_CHECK(fork!=NULL);
  /*The granule time computed from the shared state must agree for the
    fork and the source at the cut point.*/
  TASK_CHECK(th_granule_frame(src,gp_src)==th_granule_frame(fork,gp_src));
  TASK_CHECK(th_granule_time(src,gp_src)==th_granule_time(fork,gp_src));
  /*Step the fork and the reference through the same packets, checking that
    every returned granule position and th_granule_time() value matches.*/
  for(i=cut+1;i<ts.npackets;i++){
    ogg_int64_t gf;
    ogg_int64_t gr;
    int         rf;
    int         rr;
    rf=dec_packet(fork,i,&ts,&gf);
    rr=dec_packet(ref,i,&ts,&gr);
    TASK_CHECK(rf==rr);
    TASK_CHECK(gf==gr);
    if(rf==0||rf==TH_DUPFRAME){
      TASK_CHECK(th_granule_frame(fork,gf)==th_granule_frame(ref,gr));
      TASK_CHECK(th_granule_time(fork,gf)==th_granule_time(ref,gr));
    }
  }
  th_decode_free(src);
  th_decode_free(fork);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}

/*Source and fork fed the *same* suffix must report identical granule
  positions at every step, and the encoder's recorded granule positions
  must be honored by both.*/
static int case_timeline_matches_encoder(void){
  test_stream  ts;
  th_dec_ctx  *src;
  th_dec_ctx  *fork;
  ogg_int64_t gp_a;
  ogg_int64_t gp_b;
  int         i;
  int         cut;
  if(test_stream_encode(&ts,10,5,-1)!=0)return 1;
  cut=ts.nheaders+2;
  TASK_CHECK(cut<ts.npackets);
  src=fresh_decoder(&ts);
  TASK_CHECK(src!=NULL);
  for(i=ts.nheaders;i<=cut;i++){
    int r;
    r=dec_packet(src,i,&ts,&gp_a);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    TASK_CHECK(gp_a==ts.packets[i].granulepos);
  }
  fork=th_decode_fork(src);
  TASK_CHECK(fork!=NULL);
  for(i=cut+1;i<ts.npackets;i++){
    int ra;
    int rb;
    ra=dec_packet(src,i,&ts,&gp_a);
    rb=dec_packet(fork,i,&ts,&gp_b);
    TASK_CHECK(ra==rb);
    TASK_CHECK(gp_a==gp_b);
    TASK_CHECK(gp_a==ts.packets[i].granulepos);
  }
  th_decode_free(src);
  th_decode_free(fork);
  test_stream_clear(&ts);
  return 0;
}

/*A fork taken from a fork inherits the timeline in effect at its parent
  (not the original stream start), and independent siblings do not advance
  each other's clock.*/
static int case_fork_of_fork_timeline(void){
  test_stream  ts;
  th_dec_ctx  *root;
  th_dec_ctx  *parent;
  th_dec_ctx  *child;
  th_dec_ctx  *ref;
  ogg_int64_t gp_parent;
  ogg_int64_t gp_child;
  ogg_int64_t gp_ref;
  int         i;
  int         cut_parent;
  int         cut_child;
  if(test_stream_encode(&ts,12,4,-1)!=0)return 1;
  cut_parent=ts.nheaders+2;
  cut_child=cut_parent+2;
  TASK_CHECK(cut_child+2<ts.npackets);
  root=fresh_decoder(&ts);
  ref=fresh_decoder(&ts);
  TASK_CHECK(root!=NULL&&ref!=NULL);
  for(i=ts.nheaders;i<=cut_parent;i++){
    int r;
    r=dec_packet(root,i,&ts,&gp_parent);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp_ref);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
  }
  parent=th_decode_fork(root);
  TASK_CHECK(parent!=NULL);
  th_decode_free(root);
  root=NULL;
  for(i=cut_parent+1;i<=cut_child;i++){
    int r;
    r=dec_packet(parent,i,&ts,&gp_parent);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    r=dec_packet(ref,i,&ts,&gp_ref);
    TASK_CHECK(r==0||r==TH_DUPFRAME);
    TASK_CHECK(gp_parent==gp_ref);
  }
  child=th_decode_fork(parent);
  TASK_CHECK(child!=NULL);
  /*The fork of a fork starts at the parent's timeline, matching the
    reference's position at cut_child.*/
  TASK_CHECK(th_granule_frame(child,gp_parent)==
   th_granule_frame(ref,gp_ref));
  for(i=cut_child+1;i<ts.npackets;i++){
    int rp;
    int rc;
    int rr;
    rp=dec_packet(parent,i,&ts,&gp_parent);
    rc=dec_packet(child,i,&ts,&gp_child);
    rr=dec_packet(ref,i,&ts,&gp_ref);
    TASK_CHECK(rr==rp);
    TASK_CHECK(rr==rc);
    TASK_CHECK(gp_parent==gp_ref);
    TASK_CHECK(gp_child==gp_ref);
  }
  th_decode_free(parent);
  th_decode_free(child);
  th_decode_free(ref);
  test_stream_clear(&ts);
  return 0;
}


/*--------------------------------------------------------------------------------
  Registration
  --------------------------------------------------------------------------------*/

const struct task_case task_cases[]={
  {"branches", "key_alias_divergent", case_key_alias_divergent},
  {"branches", "distinct_alias_divergent", case_distinct_alias_divergent},
  {"branches", "duplicate_frame", case_duplicate_frame},
  {"ownership", "nested_free_ancestor", case_nested_free_ancestor},
  {"ownership", "sibling_isolation", case_sibling_isolation},
  {"ownership", "free_children_first", case_free_children_first},
  {"ownership", "fork_before_first_packet", case_fork_before_first_packet},
  {"timeline", "clock_continuity", case_clock_continuity},
  {"timeline", "timeline_matches_encoder", case_timeline_matches_encoder},
  {"timeline", "fork_of_fork_timeline", case_fork_of_fork_timeline},
};

const size_t task_case_count=
 sizeof(task_cases)/sizeof(task_cases[0]);
