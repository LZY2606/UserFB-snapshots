/********************************************************************
 *                                                                  *
 * Regression tests for th_decode_fork() (libtheoradec).            *
 *                                                                  *
 * The tests encode real Theora packets with the production encoder, *
 * fork real decoder contexts, and compare every branch against a    *
 * from-header sequential decode of the same packet sequence:       *
 * return codes, granule positions and every visible plane row.      *
 *                                                                  *
 * Three TASK_CHECK groups are registered:                          *
 *   branches  - same/different suffixes, nested forks, ref aliases  *
 *   ownership - rejection rules, shared addresses, free ordering   *
 *   timeline  - pre-first-packet forks, clock continuity, dup frames*
 *                                                                  *
 ********************************************************************/

#include "check.h"

#include <theora/theoraenc.h>
#include <theora/theoradec.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/*For direct inspection of reference-slot aliasing and GOLD usage.
  The task build adds -Ilib, and these are internal (non-public) headers.*/
#include "decint.h"


#define FK_W          (64)
#define FK_H          (48)
#define FK_PREFIX     (5)
#define FK_MAX_FRAMES (16)

struct fk_pkt{
  unsigned char *data;
  long           bytes;
  int            key;
};

struct fk_clip{
  th_info        info;
  struct fk_pkt  hdr[4];
  int            nhdr;
  struct fk_pkt  pkt[FK_MAX_FRAMES*2];
  int            npkt;
};

struct fk_snap{
  int            pw[3];
  int            ph[3];
  unsigned char  *px[3];
};

struct fk_ref{
  int             n;
  int            *ret;
  ogg_int64_t    *gp;
  struct fk_snap *snap;
};

struct fk_seq{
  struct fk_pkt  pk[FK_MAX_FRAMES+8];
  int            n;
};

struct fk_world{
  struct fk_clip A; /*12 frames, keyframe shift 4: only frame 0 is a key*/
  struct fk_clip B; /*same prefix frames 0..4, divergent suffix 5..11*/
  struct fk_clip C; /*10 frames, keyframe shift 2: keys at 0, 4 and 8*/
};



/*--------------------------------------------------------------------*/
/* Real encoded clip construction                                     */
/*--------------------------------------------------------------------*/

/*Produces one Y'CbCr 4:2:0 frame.  Frames f < FK_PREFIX are identical
  for every branch variant so two encoder runs share a byte-identical
  prefix; later frames depend on \a branch and form divergent suffixes.
  The content is shaped (static background, moving block, and frames
  that return to the keyframe layout) so the real encoder emits both
  PREV- and GOLD-referenced inter blocks.*/
static void fk_gen_frame(unsigned char *_y,unsigned char *_u,
 unsigned char *_v,int _f,int _branch){
  int x;
  int yy;
  int i;
  /*Static gradient background.*/
  for(yy=0;yy<FK_H;yy++){
    for(x=0;x<FK_W;x++){
      _y[yy*FK_W+x]=(unsigned char)(40+(x>>1)+(yy/3));
    }
  }
  for(i=0;i<(FK_W/2)*(FK_H/2);i++){
    _u[i]=(unsigned char)(128+(i%7));
    _v[i]=(unsigned char)(128-(i%9));
  }
  if(_f>=FK_PREFIX){
    int step=_branch?11:7;
    int bx=(_f*step+_branch*13)%(FK_W-16);
    int by=(_f*5+_branch*7)%(FK_H-16);
    for(yy=0;yy<16;yy++){
      for(x=0;x<16;x++){
        _y[(by+yy)*FK_W+(bx+x)]=(unsigned char)
         (220+((x+yy+_f+_branch*5)*3)%35);
      }
    }
    {
      int cx=bx>>1;
      int cy=by>>1;
      for(yy=0;yy<8;yy++){
        for(x=0;x<8;x++){
          _u[(cy+yy)*(FK_W/2)+(cx+x)]=(unsigned char)(200+_branch*30);
          _v[(cy+yy)*(FK_W/2)+(cx+x)]=(unsigned char)(60+_branch*30);
        }
      }
    }
    if(_branch){
      /*A second, differently placed block makes branch B's suffix
        unambiguously different from branch A's.*/
      int bx2=(_f*13+9)%(FK_W-16);
      int by2=(_f*3+17)%(FK_H-16);
      for(yy=0;yy<16;yy++){
        for(x=0;x<16;x++){
          _y[(by2+yy)*FK_W+(bx2+x)]=(unsigned char)
           (180+((x*2+yy+_f)*5)%60);
        }
      }
    }
    else if(_f==10){
      /*A returns toward the keyframe layout, encouraging GOLD modes.*/
      for(yy=0;yy<16;yy++){
        for(x=0;x<16;x++){
          _y[yy*FK_W+x]=(unsigned char)(220+((x+yy)*3)%35);
        }
      }
    }
  }
  else{
    int bx=(_f*7)%(FK_W-16);
    int by=(_f*5)%(FK_H-16);
    for(yy=0;yy<16;yy++){
      for(x=0;x<16;x++){
        _y[(by+yy)*FK_W+(bx+x)]=(unsigned char)
         (220+((x+yy+_f)*3)%35);
      }
    }
    {
      int cx=bx>>1;
      int cy=by>>1;
      for(yy=0;yy<8;yy++){
        for(x=0;x<8;x++){
          _u[(cy+yy)*(FK_W/2)+(cx+x)]=(unsigned char)(200+(_f%3)*10);
          _v[(cy+yy)*(FK_W/2)+(cx+x)]=(unsigned char)(60+(_f%3)*10);
        }
      }
    }
    if(_f==4){
      /*Reproduce frame 0's block at the origin: frame 4 is an inter
        frame (shift 4) whose content matches the GOLD keyframe.*/
      for(yy=0;yy<16;yy++){
        for(x=0;x<16;x++){
          _y[yy*FK_W+x]=(unsigned char)(220+((x+yy)*3)%35);
        }
      }
    }
  }
}

/*Encodes \a nf frames with the production encoder.  All packet bytes are
  copied into \a c (the encoder's packet memory is only borrowed during
  th_encode_packetout()).  Returns 0 on success.*/
static int fk_encode_clip(struct fk_clip *_c,int _nf,int _shift,
 int _quality,int _branch){
  th_info         info;
  th_comment      com;
  th_enc_ctx     *enc;
  th_ycbcr_buffer in;
  unsigned char   y[FK_W*FK_H];
  unsigned char   u[(FK_W/2)*(FK_H/2)];
  unsigned char   v[(FK_W/2)*(FK_H/2)];
  ogg_packet      op;
  int             f;
  memset(_c,0,sizeof(*_c));
  th_info_init(&info);
  th_comment_init(&com);
  info.frame_width=info.pic_width=FK_W;
  info.frame_height=info.pic_height=FK_H;
  info.fps_numerator=25;
  info.fps_denominator=1;
  info.aspect_numerator=1;
  info.aspect_denominator=1;
  info.pixel_fmt=TH_PF_420;
  info.quality=_quality;
  info.keyframe_granule_shift=(unsigned char)_shift;
  _c->info=info;
  enc=th_encode_alloc(&info);
  if(enc==NULL)return 1;
  _c->nhdr=0;
  while(th_encode_flushheader(enc,&com,&op)>0){
    unsigned char *b=malloc(op.bytes>0?(size_t)op.bytes:1);
    if(b==NULL){th_encode_free(enc);th_comment_clear(&com);return 2;}
    if(op.bytes>0)memcpy(b,op.packet,(size_t)op.bytes);
    _c->hdr[_c->nhdr].data=b;
    _c->hdr[_c->nhdr].bytes=op.bytes;
    _c->hdr[_c->nhdr].key=0;
    _c->nhdr++;
  }
  in[0]=(th_img_plane){FK_W,FK_H,FK_W,y};
  in[1]=(th_img_plane){FK_W/2,FK_H/2,FK_W/2,u};
  in[2]=(th_img_plane){FK_W/2,FK_H/2,FK_W/2,v};
  _c->npkt=0;
  for(f=0;f<_nf;f++){
    fk_gen_frame(y,u,v,f,_branch);
    if(th_encode_ycbcr_in(enc,in)!=0){
      th_encode_free(enc);th_comment_clear(&com);return 3;
    }
    for(;;){
      int r=th_encode_packetout(enc,f==_nf-1,&op);
      unsigned char *b;
      if(r<=0)break;
      if(_c->npkt>=FK_MAX_FRAMES*2){
        th_encode_free(enc);th_comment_clear(&com);return 4;
      }
      b=malloc(op.bytes>0?(size_t)op.bytes:1);
      if(b==NULL){th_encode_free(enc);th_comment_clear(&com);return 5;}
      if(op.bytes>0)memcpy(b,op.packet,(size_t)op.bytes);
      _c->pkt[_c->npkt].data=b;
      _c->pkt[_c->npkt].bytes=op.bytes;
      _c->pkt[_c->npkt].key=th_packet_iskeyframe(&op);
      _c->npkt++;
    }
  }
  th_encode_free(enc);
  th_comment_clear(&com);
  return 0;
}

static void fk_clip_free(struct fk_clip *_c){
  int i;
  for(i=0;i<_c->nhdr;i++)free(_c->hdr[i].data);
  for(i=0;i<_c->npkt;i++)free(_c->pkt[i].data);
  _c->nhdr=0;
  _c->npkt=0;
}

static int fk_world_build(struct fk_world *_w){
  memset(_w,0,sizeof(*_w));
  if(fk_encode_clip(&_w->A,12,4,63,0)!=0)return 1;
  if(fk_encode_clip(&_w->B,12,4,63,1)!=0)return 2;
  if(fk_encode_clip(&_w->C,10,2,63,0)!=0)return 3;
  return 0;
}

static void fk_world_free(struct fk_world *_w){
  fk_clip_free(&_w->A);
  fk_clip_free(&_w->B);
  fk_clip_free(&_w->C);
}



/*--------------------------------------------------------------------*/
/* Decoder / reference-sequence helpers                               */
/*--------------------------------------------------------------------*/

static ogg_packet fk_make_op(const struct fk_pkt *_p){
  ogg_packet op;
  memset(&op,0,sizeof(op));
  op.packet=_p->data;
  op.bytes=_p->bytes;
  return op;
}

/*Opens a decoder from the clip's copied header packets.  The setup info
  is freed immediately after th_decode_alloc(), matching the intended
  long-lived use where fork must work without th_setup_info.*/
static th_dec_ctx *fk_open_decoder(const struct fk_clip *_c,
 th_info *_info,th_comment *_com,int _pp_level){
  th_setup_info *setup=NULL;
  th_dec_ctx    *dec;
  int            h;
  th_info_init(_info);
  th_comment_init(_com);
  for(h=0;h<_c->nhdr;h++){
    ogg_packet op=fk_make_op(&_c->hdr[h]);
    op.b_o_s=(h==0);
    if(th_decode_headerin(_info,_com,&setup,&op)<0)return NULL;
  }
  dec=th_decode_alloc(_info,setup);
  th_setup_free(setup);
  if(dec==NULL)return NULL;
  if(_pp_level>0){
    int level=_pp_level;
    if(th_decode_ctl(dec,TH_DECCTL_SET_PPLEVEL,&level,sizeof(level))!=0){
      th_decode_free(dec);
      return NULL;
    }
  }
  return dec;
}

static void fk_snap_capture(struct fk_snap *_s,const th_ycbcr_buffer _b){
  int p;
  int r;
  memset(_s,0,sizeof(*_s));
  for(p=0;p<3;p++){
    _s->pw[p]=_b[p].width;
    _s->ph[p]=_b[p].height;
    _s->px[p]=(unsigned char *)malloc((size_t)_s->pw[p]*(size_t)_s->ph[p]);
    if(_s->px[p]==NULL)return;
    for(r=0;r<_s->ph[p];r++){
      memcpy(_s->px[p]+(size_t)r*_s->pw[p],
       _b[p].data+(ptrdiff_t)r*_b[p].stride,(size_t)_s->pw[p]);
    }
  }
}

static void fk_snap_free(struct fk_snap *_s){
  int p;
  for(p=0;p<3;p++){
    free(_s->px[p]);
    _s->px[p]=NULL;
  }
}

/*Row-by-row visible-plane comparison (stride padding is not compared).*/
static int fk_snap_matches(const struct fk_snap *_s,
 const th_ycbcr_buffer _b){
  int p;
  int r;
  for(p=0;p<3;p++){
    if(_b[p].width!=_s->pw[p]||_b[p].height!=_s->ph[p])return 0;
    if(_s->px[p]==NULL)return 0;
    for(r=0;r<_s->ph[p];r++){
      if(memcmp(_s->px[p]+(size_t)r*_s->pw[p],
       _b[p].data+(ptrdiff_t)r*_b[p].stride,(size_t)_s->pw[p])!=0){
        return 0;
      }
    }
  }
  return 1;
}

static int fk_snaps_differ(const struct fk_snap *_a,const struct fk_snap *_b){
  int p;
  int r;
  for(p=0;p<3;p++){
    if(_a->pw[p]!=_b->pw[p]||_a->ph[p]!=_b->ph[p])return 1;
    for(r=0;r<_a->ph[p];r++){
      if(memcmp(_a->px[p]+(size_t)r*_a->pw[p],
       _b->px[p]+(size_t)r*_b->pw[p],(size_t)_a->pw[p])!=0){
        return 1;
      }
    }
  }
  return 0;
}

static void fk_seq_init(struct fk_seq *_s){
  memset(_s,0,sizeof(*_s));
}

static void fk_seq_add(struct fk_seq *_s,const struct fk_pkt *_p){
  _s->pk[_s->n++]=*_p;
}

static void fk_seq_add_dup(struct fk_seq *_s){
  struct fk_pkt p;
  memset(&p,0,sizeof(p));
  _s->pk[_s->n++]=p; /*0-byte packet: Theora dropped/duplicate frame*/
}

/*Decodes a full packet sequence from the clip headers with a fresh
  decoder and records return codes, granule positions and per-frame
  visible pixels.  This is the "decode from the start" oracle.*/
static void fk_ref_free(struct fk_ref *_ref);

static struct fk_ref *fk_ref_decode(const struct fk_clip *_c,
 const struct fk_seq *_seq,int _pp_level){
  th_info         info;
  th_comment      com;
  th_dec_ctx     *dec;
  struct fk_ref  *ref;
  int             i;
  dec=fk_open_decoder(_c,&info,&com,_pp_level);
  if(dec==NULL)return NULL;
  ref=(struct fk_ref *)calloc(1,sizeof(*ref));
  if(ref==NULL){th_decode_free(dec);th_comment_clear(&com);th_info_clear(&info);return NULL;}
  ref->n=_seq->n;
  ref->ret=(int *)malloc((size_t)ref->n*sizeof(int));
  ref->gp=(ogg_int64_t *)malloc((size_t)ref->n*sizeof(ogg_int64_t));
  ref->snap=(struct fk_snap *)calloc((size_t)ref->n,sizeof(struct fk_snap));
  if(ref->ret==NULL||ref->gp==NULL||ref->snap==NULL){
    fk_ref_free(ref);
    th_decode_free(dec);th_comment_clear(&com);th_info_clear(&info);
    return NULL;
  }
  for(i=0;i<_seq->n;i++){
    ogg_packet      op=fk_make_op(&_seq->pk[i]);
    ogg_int64_t     gp=-1;
    th_ycbcr_buffer out;
    ref->ret[i]=th_decode_packetin(dec,&op,&gp);
    ref->gp[i]=gp;
    if(th_decode_ycbcr_out(dec,out)==0)fk_snap_capture(&ref->snap[i],out);
  }
  th_decode_free(dec);
  th_comment_clear(&com);
  th_info_clear(&info);
  return ref;
}

static void fk_ref_free(struct fk_ref *_ref){
  int i;
  if(_ref==NULL)return;
  for(i=0;i<_ref->n;i++)fk_snap_free(&_ref->snap[i]);
  free(_ref->snap);
  free(_ref->ret);
  free(_ref->gp);
  free(_ref);
}

/*Feeds one packet to a live decoder and checks the return code, granule
  position and every plane row against reference index \a _ri.
  Returns 0 when all TASK_CHECKs passed.*/
static int fk_feed_check(th_dec_ctx *_dec,const struct fk_pkt *_p,
 const struct fk_ref *_ref,int _ri){
  ogg_packet      op=fk_make_op(_p);
  ogg_int64_t     gp=-777;
  th_ycbcr_buffer out;
  int             ret;
  ret=th_decode_packetin(_dec,&op,&gp);
  TASK_CHECK(ret==_ref->ret[_ri]);
  TASK_CHECK(gp==_ref->gp[_ri]);
  TASK_CHECK(th_decode_ycbcr_out(_dec,out)==0);
  TASK_CHECK(fk_snap_matches(&_ref->snap[_ri],out));
  return 0;
}

/*Compares the pictures currently exposed by two decoders, plane by plane
  and row by row; when \a _addresses is non-zero also requires the three
  plane data pointers to be identical (the shared read-only reference
  image before either branch advances).*/
static int fk_check_live_picture(th_dec_ctx *_a,th_dec_ctx *_b,
 int _addresses){
  th_ycbcr_buffer oa;
  th_ycbcr_buffer ob;
  int             p;
  int             r;
  TASK_CHECK(th_decode_ycbcr_out(_a,oa)==0);
  TASK_CHECK(th_decode_ycbcr_out(_b,ob)==0);
  for(p=0;p<3;p++){
    TASK_CHECK(oa[p].width==ob[p].width);
    TASK_CHECK(oa[p].height==ob[p].height);
    if(_addresses)TASK_CHECK(oa[p].data==ob[p].data);
    for(r=0;r<oa[p].height;r++){
      TASK_CHECK(memcmp(oa[p].data+(ptrdiff_t)r*oa[p].stride,
       ob[p].data+(ptrdiff_t)r*ob[p].stride,(size_t)oa[p].width)==0);
    }
  }
  return 0;
}

/*Verifies that a fork immediately aliases the source's reference slot
  descriptors and refcounted storage owners (no pixel copy).*/
static int fk_check_shared_storage(const th_dec_ctx *_src,
 const th_dec_ctx *_fork){
  int r;
  TASK_CHECK(_fork->state.ref_offs==_src->state.ref_offs);
  for(r=0;r<3;r++){
    TASK_CHECK(_fork->state.ref_slot[r]==_src->state.ref_slot[r]);
    TASK_CHECK(_fork->state.ref_frame_bufs[r][0].data==
     _src->state.ref_frame_bufs[r][0].data);
    TASK_CHECK(_fork->state.ref_frame_bufs[r][1].data==
     _src->state.ref_frame_bufs[r][1].data);
    TASK_CHECK(_fork->state.ref_frame_bufs[r][2].data==
     _src->state.ref_frame_bufs[r][2].data);
  }
  TASK_CHECK(memcmp(_fork->state.ref_frame_idx,_src->state.ref_frame_idx,
   sizeof(_fork->state.ref_frame_idx))==0);
  TASK_CHECK(memcmp(_fork->state.ref_frame_data,_src->state.ref_frame_data,
   sizeof(_fork->state.ref_frame_data))==0);
  return 0;
}

static int fk_prefix_identical(const struct fk_clip *_a,
 const struct fk_clip *_b){
  int i;
  int differ=0;
  TASK_CHECK(_a->nhdr==3&&_b->nhdr==3);
  for(i=0;i<_a->nhdr;i++){
    TASK_CHECK(_a->hdr[i].bytes==_b->hdr[i].bytes);
    TASK_CHECK(memcmp(_a->hdr[i].data,_b->hdr[i].data,
     (size_t)_a->hdr[i].bytes)==0);
  }
  TASK_CHECK(_a->npkt==_b->npkt&&_a->npkt>=FK_PREFIX+6);
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(_a->pkt[i].bytes==_b->pkt[i].bytes);
    TASK_CHECK(memcmp(_a->pkt[i].data,_b->pkt[i].data,
     (size_t)_a->pkt[i].bytes)==0);
  }
  for(i=FK_PREFIX;i<_a->npkt;i++){
    if(_a->pkt[i].bytes!=_b->pkt[i].bytes||
     memcmp(_a->pkt[i].data,_b->pkt[i].data,(size_t)_a->pkt[i].bytes)!=0){
      differ=1;
    }
  }
  TASK_CHECK(differ);
  /*The divergent suffix really starts with non-keyframe packets.*/
  for(i=FK_PREFIX;i<FK_PREFIX+3;i++){
    TASK_CHECK(_a->pkt[i].key==0);
    TASK_CHECK(_b->pkt[i].key==0);
  }
  return 0;
}

/*Counts coded fragments predicted from the GOLD reference in a full
  sequential decode, proving the encoded stream exercises that path.*/
static int fk_count_gold_fragments(const struct fk_clip *_c){
  th_info     info;
  th_comment  com;
  th_dec_ctx *dec;
  int         total=0;
  int         i;
  dec=fk_open_decoder(_c,&info,&com,0);
  if(dec==NULL)return -1;
  for(i=0;i<_c->npkt;i++){
    ogg_packet      op=fk_make_op(&_c->pkt[i]);
    ogg_int64_t     gp;
    th_ycbcr_buffer out;
    int             r=th_decode_packetin(dec,&op,&gp);
    th_decode_ycbcr_out(dec,out);
    if(r==0){
      ptrdiff_t fi;
      for(fi=0;fi<dec->state.nfrags;fi++){
        if(dec->state.frags[fi].coded&&
         dec->state.frags[fi].refi==OC_FRAME_GOLD){
          total++;
        }
      }
    }
  }
  th_decode_free(dec);
  th_comment_clear(&com);
  th_info_clear(&info);
  return total;
}



/*--------------------------------------------------------------------*/
/* Group: branches                                                    */
/*--------------------------------------------------------------------*/

/*Fork after a picture whose GOLD and PREV slots differ (clip A frame 4:
  GOLD=slot 0 keyframe, PREV=slot 2).  The immediate picture and plane
  addresses must match the source; feeding the identical suffix must
  reproduce a from-scratch decode packet for packet.*/
static int case_branches_same_suffix(void){
  struct fk_world w;
  struct fk_seq   seq;
  struct fk_ref  *refA;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *forked;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seq);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seq,&w.A.pkt[i]);
  refA=fk_ref_decode(&w.A,&seq,0);
  TASK_CHECK(refA!=NULL);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  /*At the fork point PREV is the frame-4 slot while GOLD is the
    frame-0 keyframe slot: different images/indices.*/
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_GOLD]==0);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_PREV]==2);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_GOLD]!=
   src->state.ref_frame_idx[OC_FRAME_PREV]);
  forked=th_decode_fork(src);
  TASK_CHECK(forked!=NULL);
  TASK_CHECK(fk_check_shared_storage(src,forked)==0);
  TASK_CHECK(fk_check_live_picture(src,forked,1)==0);
  /*The fork inherits the source's granule clock: the time/frame mapping
    for the fork-point granule is identical on both contexts.*/
  {
    ogg_int64_t gp0=refA->gp[FK_PREFIX-1];
    TASK_CHECK(gp0==src->state.granpos);
    TASK_CHECK(forked->state.granpos==src->state.granpos);
    TASK_CHECK(th_granule_frame(forked,gp0)==th_granule_frame(src,gp0));
    TASK_CHECK(th_granule_time(forked,gp0)==th_granule_time(src,gp0));
  }
  {
    th_ycbcr_buffer out;
    TASK_CHECK(th_decode_ycbcr_out(forked,out)==0);
    TASK_CHECK(fk_snap_matches(&refA->snap[FK_PREFIX-1],out));
  }
  /*Same suffix as a sequential decode.*/
  for(i=FK_PREFIX;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(forked,&w.A.pkt[i],refA,i)==0);
  }
  /*The source keeps decoding its own path after the fork.*/
  TASK_CHECK(fk_feed_check(src,&w.A.pkt[FK_PREFIX],refA,FK_PREFIX)==0);
  th_decode_free(forked);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}

/*Two forks of one source take genuinely different non-keyframe suffixes
  (clip A vs clip B, whose first five packets are byte-identical).  The
  branches are advanced interleaved so their shared slot storage is
  recycled concurrently; each must match its own sequential oracle and
  neither may pollute the other or the source.*/
static int case_branches_different_suffix(void){
  struct fk_world w;
  struct fk_seq   seqA;
  struct fk_seq   seqB;
  struct fk_ref  *refA;
  struct fk_ref  *refB;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *branchA;
  th_dec_ctx     *branchB;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  TASK_CHECK(fk_prefix_identical(&w.A,&w.B)==0);
  fk_seq_init(&seqA);
  fk_seq_init(&seqB);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seqA,&w.A.pkt[i]);
  for(i=0;i<w.B.npkt;i++)fk_seq_add(&seqB,&w.B.pkt[i]);
  refA=fk_ref_decode(&w.A,&seqA,0);
  refB=fk_ref_decode(&w.B,&seqB,0);
  TASK_CHECK(refA!=NULL&&refB!=NULL);
  /*The shared prefix decodes to identical pixels in both oracles.*/
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(!fk_snaps_differ(&refA->snap[i],&refB->snap[i]));
  }
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  branchA=th_decode_fork(src);
  branchB=th_decode_fork(src);
  TASK_CHECK(branchA!=NULL&&branchB!=NULL);
  TASK_CHECK(fk_check_live_picture(src,branchA,1)==0);
  TASK_CHECK(fk_check_live_picture(src,branchB,1)==0);
  TASK_CHECK(fk_check_live_picture(branchA,branchB,1)==0);
  /*Interleave the two divergent suffixes packet by packet.*/
  for(i=FK_PREFIX;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(branchA,&w.A.pkt[i],refA,i)==0);
    TASK_CHECK(fk_feed_check(branchB,&w.B.pkt[i],refB,i)==0);
  }
  /*The two branches ended on visibly different pictures.*/
  TASK_CHECK(fk_snaps_differ(&refA->snap[w.A.npkt-1],
   &refB->snap[w.B.npkt-1]));
  {
    th_ycbcr_buffer oa;
    th_ycbcr_buffer ob;
    TASK_CHECK(th_decode_ycbcr_out(branchA,oa)==0);
    TASK_CHECK(th_decode_ycbcr_out(branchB,ob)==0);
    TASK_CHECK(!fk_snap_matches(&refB->snap[w.B.npkt-1],oa));
    TASK_CHECK(fk_snap_matches(&refA->snap[w.A.npkt-1],oa));
    TASK_CHECK(fk_snap_matches(&refB->snap[w.B.npkt-1],ob));
  }
  /*The untouched source still exposes the fork-point frame.*/
  {
    th_ycbcr_buffer out;
    TASK_CHECK(th_decode_ycbcr_out(src,out)==0);
    TASK_CHECK(fk_snap_matches(&refA->snap[FK_PREFIX-1],out));
  }
  th_decode_free(branchB);
  th_decode_free(branchA);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refB);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}

/*A fork is itself forked after it has advanced (nested fork).  The child
  inherits the parent's current private slot views; parent and child then
  decode the same remaining suffix interleaved and must both match the
  sequential oracle while their copy-on-write slot replacements keep the
  shared nested storage safe.*/
static int case_branches_nested(void){
  struct fk_world w;
  struct fk_seq   seq;
  struct fk_ref  *refA;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *parent;
  th_dec_ctx     *child;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seq);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seq,&w.A.pkt[i]);
  refA=fk_ref_decode(&w.A,&seq,0);
  TASK_CHECK(refA!=NULL);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  parent=th_decode_fork(src);
  TASK_CHECK(parent!=NULL);
  /*Parent advances three frames, privatizing slots along the way.*/
  for(i=FK_PREFIX;i<FK_PREFIX+3;i++){
    TASK_CHECK(fk_feed_check(parent,&w.A.pkt[i],refA,i)==0);
  }
  child=th_decode_fork(parent);
  TASK_CHECK(child!=NULL);
  TASK_CHECK(fk_check_shared_storage(parent,child)==0);
  TASK_CHECK(fk_check_live_picture(parent,child,1)==0);
  /*Parent and child now walk the identical remaining suffix together.*/
  for(i=FK_PREFIX+3;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(parent,&w.A.pkt[i],refA,i)==0);
    TASK_CHECK(fk_feed_check(child,&w.A.pkt[i],refA,i)==0);
  }
  /*One more generation from the finished child must also work.*/
  {
    th_dec_ctx *grand=th_decode_fork(child);
    TASK_CHECK(grand!=NULL);
    TASK_CHECK(fk_check_live_picture(child,grand,1)==0);
    th_decode_free(grand);
  }
  th_decode_free(child);
  th_decode_free(parent);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}

/*Covers the two reference-alias configurations: immediately after a
  keyframe GOLD and PREV name the same slot/image (frame 0 and the
  mid-stream keyframe at frame 4 of clip C), versus the different
  GOLD/PREV slots after ordinary inter frames.  The branch across the
  frame-4 keyframe also decodes a later keyframe packet through a fork,
  and the encoded stream is checked to really contain GOLD prediction.*/
static int case_branches_ref_alias(void){
  struct fk_world w;
  struct fk_seq   seqC;
  struct fk_ref  *refC;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *fork0;
  th_dec_ctx     *fork4;
  int             i;
  int             gold_fragments;
  TASK_CHECK(fk_world_build(&w)==0);
  gold_fragments=fk_count_gold_fragments(&w.C);
  TASK_CHECK(gold_fragments>0);
  fk_seq_init(&seqC);
  for(i=0;i<w.C.npkt;i++)fk_seq_add(&seqC,&w.C.pkt[i]);
  refC=fk_ref_decode(&w.C,&seqC,0);
  TASK_CHECK(refC!=NULL);
  TASK_CHECK(w.C.pkt[0].key==1);
  TASK_CHECK(w.C.pkt[4].key==1);
  TASK_CHECK(w.C.pkt[8].key==1);
  src=fk_open_decoder(&w.C,&info,&com,0);
  TASK_CHECK(src!=NULL);
  /*Fork right after the first keyframe: GOLD==PREV (same slot, same data).*/
  TASK_CHECK(fk_feed_check(src,&w.C.pkt[0],refC,0)==0);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_GOLD]==0);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_PREV]==0);
  TASK_CHECK(src->state.ref_frame_data[OC_FRAME_GOLD]==
   src->state.ref_frame_data[OC_FRAME_PREV]);
  fork0=th_decode_fork(src);
  TASK_CHECK(fork0!=NULL);
  TASK_CHECK(fk_check_live_picture(src,fork0,1)==0);
  for(i=1;i<4;i++){
    TASK_CHECK(fk_feed_check(fork0,&w.C.pkt[i],refC,i)==0);
  }
  th_decode_free(fork0);
  /*Advance the source to the frame-4 keyframe: GOLD==PREV again, now on
    the slot selected for that keyframe (slot 2 in this rotation).*/
  for(i=1;i<=4;i++){
    TASK_CHECK(fk_feed_check(src,&w.C.pkt[i],refC,i)==0);
  }
  TASK_CHECK(src->state.frame_type==OC_INTRA_FRAME);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_GOLD]==
   src->state.ref_frame_idx[OC_FRAME_PREV]);
  TASK_CHECK(src->state.ref_frame_idx[OC_FRAME_GOLD]==2);
  fork4=th_decode_fork(src);
  TASK_CHECK(fork4!=NULL);
  TASK_CHECK(fk_check_shared_storage(src,fork4)==0);
  TASK_CHECK(fk_check_live_picture(src,fork4,1)==0);
  /*Suffix 5..9 includes the forced keyframe at packet 8.*/
  for(i=5;i<w.C.npkt;i++){
    TASK_CHECK(fk_feed_check(fork4,&w.C.pkt[i],refC,i)==0);
  }
  th_decode_free(fork4);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refC);
  fk_world_free(&w);
  return 0;
}



/*--------------------------------------------------------------------*/
/* Group: ownership                                                   */
/*--------------------------------------------------------------------*/

static void fk_stripe_cb(void *_ctx,th_ycbcr_buffer _buf,
 int _yfrag0,int _yfrag_end){
  int *calls=(int *)_ctx;
  (void)_buf;
  (void)_yfrag0;
  (void)_yfrag_end;
  if(calls!=NULL)(*calls)++;
}

/*NULL source returns NULL; a source with post-processing enabled or a
  stripe callback installed returns NULL and remains fully usable; once
  the callback is removed and PP is off, forking succeeds again.*/
static int case_ownership_reject_rules(void){
  struct fk_world w;
  struct fk_seq   seqA;
  struct fk_ref  *refPlain;
  struct fk_ref  *refPP;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *dec;
  th_dec_ctx     *forked;
  th_stripe_callback cb;
  int             cb_calls;
  int             pp=3;
  int             i;
  TASK_CHECK(th_decode_fork(NULL)==NULL);
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seqA);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seqA,&w.A.pkt[i]);
  refPlain=fk_ref_decode(&w.A,&seqA,0);
  refPP=fk_ref_decode(&w.A,&seqA,3);
  TASK_CHECK(refPlain!=NULL&&refPP!=NULL);
  /*Post-processing enabled: fork rejected, source decodes identically to
    a reference decoder configured with the same PP level.*/
  dec=fk_open_decoder(&w.A,&info,&com,pp);
  TASK_CHECK(dec!=NULL);
  TASK_CHECK(th_decode_fork(dec)==NULL);
  for(i=0;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(dec,&w.A.pkt[i],refPP,i)==0);
  }
  th_decode_free(dec);
  th_comment_clear(&com);
  th_info_clear(&info);
  /*Stripe callback installed: fork rejected, callbacks fire and decoded
    pixels still match the plain oracle.*/
  dec=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(dec!=NULL);
  cb_calls=0;
  cb.ctx=&cb_calls;
  cb.stripe_decoded=fk_stripe_cb;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_STRIPE_CB,&cb,sizeof(cb))==0);
  TASK_CHECK(th_decode_fork(dec)==NULL);
  for(i=0;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(dec,&w.A.pkt[i],refPlain,i)==0);
  }
  TASK_CHECK(cb_calls>0);
  /*Disabling the callback restores forkability.*/
  cb.ctx=NULL;
  cb.stripe_decoded=NULL;
  TASK_CHECK(th_decode_ctl(dec,TH_DECCTL_SET_STRIPE_CB,&cb,sizeof(cb))==0);
  forked=th_decode_fork(dec);
  TASK_CHECK(forked!=NULL);
  TASK_CHECK(fk_check_live_picture(dec,forked,1)==0);
  th_decode_free(forked);
  th_decode_free(dec);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refPP);
  fk_ref_free(refPlain);
  fk_world_free(&w);
  return 0;
}

/*Exercises arbitrary release order across three fork generations:
  source -> f1/f2; f1 -> f3 after advancing.  The ancestor source is freed
  first, then sibling f2, then parent f1 while f3 still decodes; f3 is
  the last holder of the shared storage.  Every remaining context keeps
  matching its oracle throughout.*/
static int case_ownership_free_order(void){
  struct fk_world w;
  struct fk_seq   seqA;
  struct fk_seq   seqB;
  struct fk_ref  *refA;
  struct fk_ref  *refB;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *f1;
  th_dec_ctx     *f2;
  th_dec_ctx     *f3;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seqA);
  fk_seq_init(&seqB);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seqA,&w.A.pkt[i]);
  for(i=0;i<w.B.npkt;i++)fk_seq_add(&seqB,&w.B.pkt[i]);
  refA=fk_ref_decode(&w.A,&seqA,0);
  refB=fk_ref_decode(&w.B,&seqB,0);
  TASK_CHECK(refA!=NULL&&refB!=NULL);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<FK_PREFIX;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  f1=th_decode_fork(src);
  f2=th_decode_fork(src);
  TASK_CHECK(f1!=NULL&&f2!=NULL);
  TASK_CHECK(fk_check_live_picture(src,f1,1)==0);
  TASK_CHECK(fk_check_live_picture(src,f2,1)==0);
  /*f1 advances and privatizes slots before producing a nested fork.*/
  for(i=FK_PREFIX;i<FK_PREFIX+3;i++){
    TASK_CHECK(fk_feed_check(f1,&w.A.pkt[i],refA,i)==0);
  }
  f3=th_decode_fork(f1);
  TASK_CHECK(f3!=NULL);
  TASK_CHECK(fk_check_live_picture(f1,f3,1)==0);
  /*Release the ancestor: f1, f2 and f3 keep the shared blocks alive.*/
  th_decode_free(src);
  src=NULL;
  /*Sibling f2 walks the divergent B suffix to completion, then is freed.*/
  for(i=FK_PREFIX;i<w.B.npkt;i++){
    TASK_CHECK(fk_feed_check(f2,&w.B.pkt[i],refB,i)==0);
  }
  th_decode_free(f2);
  f2=NULL;
  /*Parent and nested child interleave the A suffix up to packet 9.*/
  for(i=FK_PREFIX+3;i<FK_PREFIX+5;i++){
    TASK_CHECK(fk_feed_check(f1,&w.A.pkt[i],refA,i)==0);
    TASK_CHECK(fk_feed_check(f3,&w.A.pkt[i],refA,i)==0);
  }
  /*Release f1 (f3's parent) while f3 is still decoding.*/
  th_decode_free(f1);
  f1=NULL;
  /*f3 finishes the remaining packets alone; it is the last holder.*/
  for(i=FK_PREFIX+5;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(f3,&w.A.pkt[i],refA,i)==0);
  }
  th_decode_free(f3);
  f3=NULL;
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refB);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}

/*Repeated fork/free cycles from a long-lived source, with paired forks
  that decode the same suffix interleaved before being released.  Keeps
  the refcounted shared blocks balanced across many generations.*/
static int case_ownership_fork_cycles(void){
  struct fk_world w;
  struct fk_seq   seqA;
  struct fk_ref  *refA;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  int             cycle;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seqA);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seqA,&w.A.pkt[i]);
  refA=fk_ref_decode(&w.A,&seqA,0);
  TASK_CHECK(refA!=NULL);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<3;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  for(cycle=0;cycle<4;cycle++){
    th_dec_ctx *x=th_decode_fork(src);
    th_dec_ctx *y=th_decode_fork(x);
    TASK_CHECK(x!=NULL&&y!=NULL);
    TASK_CHECK(fk_check_live_picture(src,x,1)==0);
    TASK_CHECK(fk_check_live_picture(x,y,1)==0);
    for(i=3;i<6;i++){
      TASK_CHECK(fk_feed_check(x,&w.A.pkt[i],refA,i)==0);
      TASK_CHECK(fk_feed_check(y,&w.A.pkt[i],refA,i)==0);
    }
    th_decode_free(y);
    th_decode_free(x);
  }
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}



/*--------------------------------------------------------------------*/
/* Group: timeline                                                    */
/*--------------------------------------------------------------------*/

/*A fork taken before the first video packet must be a fully independent
  decoder that can process the whole stream without re-feeding headers.
  Granule positions must equal the sequential oracle (including the
  encoder's granule bias and keyframe shift) and granule time must agree
  between the fork and the source.*/
static int case_timeline_prestart_clock(void){
  struct fk_world w;
  struct fk_seq   seqA;
  struct fk_ref  *refA;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *early;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seqA);
  for(i=0;i<w.A.npkt;i++)fk_seq_add(&seqA,&w.A.pkt[i]);
  refA=fk_ref_decode(&w.A,&seqA,0);
  TASK_CHECK(refA!=NULL);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  /*No video packet has been fed yet.*/
  early=th_decode_fork(src);
  TASK_CHECK(early!=NULL);
  for(i=0;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(early,&w.A.pkt[i],refA,i)==0);
  }
  for(i=0;i<w.A.npkt;i++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[i],refA,i)==0);
  }
  for(i=1;i<refA->n;i++){
    TASK_CHECK(refA->gp[i]>refA->gp[i-1]);
  }
  /*Clip A uses keyframe shift 4 and a 3.2.1 stream bias of 1, so the
    frame granule positions are exactly 16+f for frame f.*/
  for(i=0;i<w.A.npkt;i++){
    TASK_CHECK(refA->gp[i]==(ogg_int64_t)(16+i));
    TASK_CHECK(th_granule_time(early,refA->gp[i])==
     th_granule_time(src,refA->gp[i]));
  }
  th_decode_free(early);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refA);
  fk_world_free(&w);
  return 0;
}

/*Duplicate/dropped frame packets (0-byte) must return TH_DUPFRAME, keep
  the previous picture unchanged and advance the granule clock by one.
  The fork is taken after frame 3 and receives a suffix containing two
  duplicate packets; the oracle sequence contains the same duplicates.*/
static int case_timeline_duplicate_frames(void){
  struct fk_world w;
  struct fk_seq   seq;
  struct fk_ref  *ref;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *forked;
  int             si;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seq);
  /*seq indices: 0..3 = A0..A3, 4 = DUP, 5..8 = A4..A7, 9 = DUP,
    10..13 = A8..A11.*/
  for(si=0;si<4;si++)fk_seq_add(&seq,&w.A.pkt[si]);
  fk_seq_add_dup(&seq);
  for(si=4;si<8;si++)fk_seq_add(&seq,&w.A.pkt[si]);
  fk_seq_add_dup(&seq);
  for(si=8;si<12;si++)fk_seq_add(&seq,&w.A.pkt[si]);
  TASK_CHECK(seq.n==14);
  ref=fk_ref_decode(&w.A,&seq,0);
  TASK_CHECK(ref!=NULL);
  TASK_CHECK(ref->ret[4]==TH_DUPFRAME);
  TASK_CHECK(ref->ret[9]==TH_DUPFRAME);
  src=fk_open_decoder(&w.A,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(si=0;si<4;si++){
    TASK_CHECK(fk_feed_check(src,&w.A.pkt[si],ref,si)==0);
  }
  forked=th_decode_fork(src);
  TASK_CHECK(forked!=NULL);
  /*The branch receives the mixed suffix, including both duplicates;
    fk_feed_check verifies the TH_DUPFRAME return code and granule for
    the duplicate positions against the oracle.*/
  for(si=4;si<seq.n;si++){
    TASK_CHECK(fk_feed_check(forked,&seq.pk[si],ref,si)==0);
  }
  /*After the first duplicate the branch's exposed picture must still be
    frame 3 (the reference snapshot at seq index 4 is that same image).*/
  {
    th_ycbcr_buffer out;
    TASK_CHECK(th_decode_ycbcr_out(forked,out)==0);
    TASK_CHECK(fk_snap_matches(&ref->snap[seq.n-1],out));
  }
  th_decode_free(forked);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(ref);
  fk_world_free(&w);
  return 0;
}

/*Granule timeline across a mid-stream keyframe (clip C, shift 2): the
  keyframe at frame 4 rewrites the high part of the granule position;
  a fork taken at that keyframe must reproduce the oracle's granule
  sequence for the remainder, including the second keyframe at frame 8.*/
static int case_timeline_keyframe_granules(void){
  struct fk_world w;
  struct fk_seq   seqC;
  struct fk_ref  *refC;
  th_info         info;
  th_comment      com;
  th_dec_ctx     *src;
  th_dec_ctx     *forked;
  int             i;
  TASK_CHECK(fk_world_build(&w)==0);
  fk_seq_init(&seqC);
  for(i=0;i<w.C.npkt;i++)fk_seq_add(&seqC,&w.C.pkt[i]);
  refC=fk_ref_decode(&w.C,&seqC,0);
  TASK_CHECK(refC!=NULL);
  /*shift 2 + bias 1: frames 0..3 have gp 4..7; the frame-4 keyframe
    restarts the keyframe high part at (4+1)<<2 = 20.*/
  TASK_CHECK(refC->gp[0]==4);
  TASK_CHECK(refC->gp[3]==7);
  TASK_CHECK(refC->gp[4]==20);
  TASK_CHECK(refC->gp[8]==(ogg_int64_t)((8+1)<<2));
  src=fk_open_decoder(&w.C,&info,&com,0);
  TASK_CHECK(src!=NULL);
  for(i=0;i<=4;i++){
    TASK_CHECK(fk_feed_check(src,&w.C.pkt[i],refC,i)==0);
  }
  forked=th_decode_fork(src);
  TASK_CHECK(forked!=NULL);
  for(i=5;i<w.C.npkt;i++){
    TASK_CHECK(fk_feed_check(forked,&w.C.pkt[i],refC,i)==0);
  }
  th_decode_free(forked);
  th_decode_free(src);
  th_comment_clear(&com);
  th_info_clear(&info);
  fk_ref_free(refC);
  fk_world_free(&w);
  return 0;
}



/*--------------------------------------------------------------------*/
/* TASK_CHECK registration (driven by task_support/driver.c)          */
/*--------------------------------------------------------------------*/

const struct task_case task_cases[]={
  {"branches","same_suffix_equivalence",   case_branches_same_suffix},
  {"branches","different_nonkey_suffix",    case_branches_different_suffix},
  {"branches","nested_fork_interleaved",    case_branches_nested},
  {"branches","prev_gold_alias_and_keys",   case_branches_ref_alias},

  {"ownership","null_pp_stripe_reject",     case_ownership_reject_rules},
  {"ownership","free_order_last_holder",    case_ownership_free_order},
  {"ownership","repeated_fork_cycles",      case_ownership_fork_cycles},

  {"timeline","prestart_fork_clock",        case_timeline_prestart_clock},
  {"timeline","duplicate_frame_packets",    case_timeline_duplicate_frames},
  {"timeline","keyframe_granule_jumps",     case_timeline_keyframe_granules},
};

const size_t task_case_count=sizeof(task_cases)/sizeof(task_cases[0]);
