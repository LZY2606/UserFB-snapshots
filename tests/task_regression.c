#include "../task_support/check.h"

#include <ogg/ogg.h>
#include <ogg/page_edit.h>

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

/* PacketEdit regression sample.
 *
 * Two logical streams are multiplexed into one physical image:
 *
 *   serial A (100): 1-byte BOS packet, a 76540-byte packet (301 lacing
 *                   values, so it cannot fit on one 255-segment page and
 *                   must span pages), a zero-length packet, a 510-byte
 *                   packet whose length is an exact multiple of 255,
 *                   and a 4-byte EOS packet.
 *   serial B (200): 2-byte BOS, 300-byte, 3-byte and 5-byte EOS packets.
 *
 * The build order forces B pages physically between the two continued
 * pages of A's big packet, so every packet body has to be located
 * through lacing rather than assumed contiguous in the image. */

#define SAMPLE_LIMIT 200000u
#define SER_A 100u
#define SER_B 200u
#define BIG_PACKET_LEN (255u * 300u + 40u) /* 76540 bytes, 301 segments */

struct page_snapshot {
  size_t off;
  int header_len;
  int body_len;
  unsigned char header[282];
  uint32_t serial;
  uint32_t pageno;
  unsigned char flags;
};

struct sample {
  unsigned char *image;
  size_t len;
  struct page_snapshot pages[16];
  size_t npages;

  unsigned char *a[5];
  unsigned char *b[4];
  size_t alen[5];
  size_t blen[4];
};

static void pe_fill(unsigned char *p, size_t n, unsigned seed){
  size_t i;
  for(i=0;i<n;i++)
    p[i]=(unsigned char)(seed + (unsigned)(i * 131u + 17u));
}

static uint32_t pe_read32(const unsigned char *p){
  return ((uint32_t)p[0])     | ((uint32_t)p[1]<<8) |
         ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static int pe_push(ogg_stream_state *s, unsigned char *data, size_t n,
                   long packetno, int bos, int eos){
  ogg_packet p;
  memset(&p,0,sizeof(p));
  p.packet=data;
  p.bytes=(long)n;
  p.b_o_s=bos;
  p.e_o_s=eos;
  p.granulepos=packetno;
  p.packetno=packetno;
  return ogg_stream_packetin(s,&p);
}

/* Flush one page of s into the sample image and snapshot its header. */
static int pe_drain_one(ogg_stream_state *s, struct sample *sm){
  ogg_page pg;
  struct page_snapshot *sn;
  if(!ogg_stream_flush(s,&pg))return 0;
  if(sm->npages>=sizeof(sm->pages)/sizeof(sm->pages[0]))return -1;
  if(sm->len+(size_t)pg.header_len+(size_t)pg.body_len>SAMPLE_LIMIT)
    return -1;
  sn=sm->pages+sm->npages;
  sn->off=sm->len;
  sn->header_len=(int)pg.header_len;
  sn->body_len=(int)pg.body_len;
  if(pg.header_len>(int)sizeof(sn->header))return -1;
  memcpy(sn->header,pg.header,(size_t)pg.header_len);
  sn->serial=(uint32_t)ogg_page_serialno(&pg);
  sn->pageno=(uint32_t)ogg_page_pageno(&pg);
  sn->flags=pg.header[5];
  memcpy(sm->image+sm->len,pg.header,(size_t)pg.header_len);
  sm->len+=(size_t)pg.header_len;
  memcpy(sm->image+sm->len,pg.body,(size_t)pg.body_len);
  sm->len+=(size_t)pg.body_len;
  sm->npages++;
  return 1;
}

static int pe_drain_all(ogg_stream_state *s, struct sample *sm){
  int r;
  do{ r=pe_drain_one(s,sm); }while(r==1);
  return r;
}

static void sample_free(struct sample *sm){
  size_t i;
  if(!sm->image)return;
  for(i=0;i<5;i++)free(sm->a[i]);
  for(i=0;i<4;i++)free(sm->b[i]);
  free(sm->image);
  sm->image=NULL;
}

static int sample_build(struct sample *sm){
  ogg_stream_state A,B;
  size_t i;
  int r;

  memset(sm,0,sizeof(*sm));
  sm->image=(unsigned char *)malloc(SAMPLE_LIMIT);
  if(!sm->image)return 1;

  sm->alen[0]=1;          sm->alen[1]=BIG_PACKET_LEN; sm->alen[2]=0;
  sm->alen[3]=510;        sm->alen[4]=4;
  sm->blen[0]=2;          sm->blen[1]=300;
  sm->blen[2]=3;          sm->blen[3]=5;

  for(i=0;i<5;i++){
    sm->a[i]=(unsigned char *)malloc(sm->alen[i]?sm->alen[i]:1);
    if(!sm->a[i])goto oom;
    pe_fill(sm->a[i],sm->alen[i],(unsigned)(10+(unsigned)i*20));
  }
  for(i=0;i<4;i++){
    sm->b[i]=(unsigned char *)malloc(sm->blen[i]);
    if(!sm->b[i])goto oom;
    pe_fill(sm->b[i],sm->blen[i],(unsigned)(110+(unsigned)i*20));
  }

  if(ogg_stream_init(&A,(int)SER_A) || ogg_stream_init(&B,(int)SER_B))
    goto oom;

  if(pe_push(&A,sm->a[0],sm->alen[0],0,1,0))goto oom;
  if(pe_drain_all(&A,sm))goto oom;                 /* A page 0: BOS */
  if(pe_push(&B,sm->b[0],sm->blen[0],0,1,0))goto oom;
  if(pe_drain_all(&B,sm))goto oom;                 /* B page 0: BOS */

  if(pe_push(&A,sm->a[1],sm->alen[1],1,0,0))goto oom;
  r=pe_drain_one(&A,sm);                           /* first A1 fragment */
  if(r!=1)goto oom;

  if(pe_push(&B,sm->b[1],sm->blen[1],1,0,0))goto oom;
  if(pe_drain_all(&B,sm))goto oom;                 /* B page between fragments */

  if(pe_drain_all(&A,sm))goto oom;                 /* A1 remainder */

  if(pe_push(&A,sm->a[2],sm->alen[2],2,0,0))goto oom;
  if(pe_push(&A,sm->a[3],sm->alen[3],3,0,0))goto oom;
  if(pe_push(&A,sm->a[4],sm->alen[4],4,0,1))goto oom;
  if(pe_drain_all(&A,sm))goto oom;                 /* A EOS page, 3 packets */

  if(pe_push(&B,sm->b[2],sm->blen[2],2,0,0))goto oom;
  if(pe_push(&B,sm->b[3],sm->blen[3],3,0,1))goto oom;
  if(pe_drain_all(&B,sm))goto oom;                 /* B EOS page, 2 packets */

  ogg_stream_clear(&A);
  ogg_stream_clear(&B);
  return 0;

oom:
  ogg_stream_clear(&A);
  ogg_stream_clear(&B);
  sample_free(sm);
  return 1;
}

/* Locate the snapshot page whose [begin,end) range contains off. */
static int pe_find_page(const struct sample *sm, size_t off, size_t *idx){
  size_t k;
  for(k=0;k<sm->npages;k++){
    size_t begin=sm->pages[k].off;
    size_t end=begin+(size_t)sm->pages[k].header_len+
                (size_t)sm->pages[k].body_len;
    if(off>=begin && off<end){ *idx=k; return 0; }
  }
  return 1;
}

/* Decode the whole image through the public sync/stream path and hand
   every depacketized payload to the caller. Returns 0 on success. */
struct got_packet {
  uint32_t serial;
  uint64_t idx;
  unsigned char *data;      /* owned copy; freed via pe_got_free */
  long bytes;
};

static void pe_got_free(struct got_packet *got, size_t n){
  size_t i;
  for(i=0;i<n;i++)free(got[i].data);
}

static int pe_decode(const unsigned char *image, size_t length,
                     struct got_packet *out, size_t cap, size_t *nout){
  ogg_sync_state sync;
  ogg_stream_state sa,sb;
  char *buf;
  size_t used=0;
  int have_a=0,have_b=0;

  if(ogg_sync_init(&sync))return 1;
  buf=ogg_sync_buffer(&sync,(long)length);
  if(!buf){ ogg_sync_clear(&sync); return 1; }
  memcpy(buf,image,length);
  if(ogg_sync_wrote(&sync,(long)length)){ ogg_sync_clear(&sync); return 1; }

  for(;;){
    ogg_page pg;
    int pr=ogg_sync_pageout(&sync,&pg);
    ogg_stream_state *st;
    ogg_packet pk;
    if(pr==0)break;
    if(pr<0){ ogg_sync_clear(&sync); return 1; }

    if((uint32_t)ogg_page_serialno(&pg)==SER_A){
      if(!have_a){
        if(ogg_stream_init(&sa,(int)SER_A)){ ogg_sync_clear(&sync); return 1; }
        have_a=1;
      }
      st=&sa;
    }else{
      if(!have_b){
        if(ogg_stream_init(&sb,(int)SER_B)){ ogg_sync_clear(&sync); return 1; }
        have_b=1;
      }
      st=&sb;
    }

    if(ogg_stream_pagein(st,&pg))goto fail;
    while((pr=ogg_stream_packetout(st,&pk))==1){
      unsigned char *copy;
      if(*nout>=cap)goto fail;
      copy=(unsigned char *)malloc((size_t)(pk.bytes?pk.bytes:1));
      if(!copy)goto fail;
      if(pk.bytes)memcpy(copy,pk.packet,(size_t)pk.bytes);
      out[*nout].serial=(uint32_t)ogg_page_serialno(&pg);
      out[*nout].idx=(uint64_t)pk.packetno;
      out[*nout].data=copy;
      out[*nout].bytes=pk.bytes;
      (*nout)++;
    }
    if(pr<0)goto fail;
    used+=(size_t)(pg.header_len+pg.body_len);
  }

  if(used!=length)goto fail;
  if(have_a && !ogg_stream_eos(&sa))goto fail;
  if(have_b && !ogg_stream_eos(&sb))goto fail;
  if(have_a)ogg_stream_clear(&sa);
  if(have_b)ogg_stream_clear(&sb);
  ogg_sync_clear(&sync);
  return 0;

fail:
  if(have_a)ogg_stream_clear(&sa);
  if(have_b)ogg_stream_clear(&sb);
  ogg_sync_clear(&sync);
  return 1;
}

static const struct got_packet *
pe_lookup(const struct got_packet *got, size_t n, uint32_t serial,
          uint64_t idx){
  size_t i;
  for(i=0;i<n;i++)
    if(got[i].serial==serial && got[i].idx==idx)return got+i;
  return NULL;
}

/* ---- case 1: full successful rewrite -------------------------------- */

static int case_interleaved_rewrite(void){
  struct sample sm;
  unsigned char *original;
  unsigned char *after_a1, *after_a3, *after_a4;
  unsigned char *after_b2, *after_b3;
  ogg_packet_edit edits[5];
  struct got_packet got[16];
  size_t ngot=0, k;
  unsigned char touched[16];
  size_t ntouched=0;

  if(sample_build(&sm))return 1;
  original=(unsigned char *)malloc(sm.len);
  TASK_CHECK(original!=NULL);
  memcpy(original,sm.image,sm.len);

  /* Structural assumptions of the sample: seven pages. A's big packet
     starts on page 2 (a full 255-segment page, no continued flag) and
     resumes on page 4 with the continued flag, with B's page 3 sitting
     physically between the two fragments. */
  TASK_CHECK(sm.npages==7);
  TASK_CHECK(sm.pages[2].serial==SER_A && !(sm.pages[2].flags&0x01));
  TASK_CHECK(sm.pages[2].header[26]==255);
  TASK_CHECK(sm.pages[3].serial==SER_B);
  TASK_CHECK(sm.pages[4].serial==SER_A && (sm.pages[4].flags&0x01));
  TASK_CHECK((sm.pages[5].flags&0x04)!=0);
  TASK_CHECK((sm.pages[6].flags&0x04)!=0);

  after_a1=(unsigned char *)malloc(sm.alen[1]);
  after_a3=(unsigned char *)malloc(sm.alen[3]);
  after_a4=(unsigned char *)malloc(sm.alen[4]);
  after_b2=(unsigned char *)malloc(sm.blen[2]);
  after_b3=(unsigned char *)malloc(sm.blen[3]);
  TASK_CHECK(after_a1 && after_a3 && after_a4 && after_b2 && after_b3);
  pe_fill(after_a1,sm.alen[1],211);
  pe_fill(after_a3,sm.alen[3],222);
  pe_fill(after_a4,sm.alen[4],233);
  pe_fill(after_b2,sm.blen[2],244);
  pe_fill(after_b3,sm.blen[3],255);

  /* Two edits share A's EOS page (a3,a4) and two share B's EOS page
     (b2,b3); the big packet spans two pages. */
  edits[0]=(ogg_packet_edit){SER_A,1,sm.a[1],after_a1,sm.alen[1]};
  edits[1]=(ogg_packet_edit){SER_A,3,sm.a[3],after_a3,sm.alen[3]};
  edits[2]=(ogg_packet_edit){SER_A,4,sm.a[4],after_a4,sm.alen[4]};
  edits[3]=(ogg_packet_edit){SER_B,2,sm.b[2],after_b2,sm.blen[2]};
  edits[4]=(ogg_packet_edit){SER_B,3,sm.b[3],after_b3,sm.blen[3]};

  TASK_CHECK(ogg_rewrite_packets(sm.image,sm.len,edits,5)==0);

  /* The image length never changes; page headers (except the four CRC
     fields) and every page offset survive the edit. */
  for(k=0;k<sm.npages;k++){
    const struct page_snapshot *sn=sm.pages+k;
    unsigned char *hp=sm.image+sn->off;
    TASK_CHECK(!memcmp(hp,sn->header,22));
    TASK_CHECK(!memcmp(hp+26,sn->header+26,(size_t)sn->header_len-26));
    TASK_CHECK(pe_read32(hp+14)==sn->serial);
    TASK_CHECK(pe_read32(hp+18)==sn->pageno);
    TASK_CHECK(hp[5]==sn->flags);
  }

  /* Every differing byte must be either a body byte of a page carrying
     an edit, or one of that page's four CRC bytes. */
  memset(touched,0,sizeof(touched));
  for(k=0;k<sm.len;k++){
    size_t pi;
    const struct page_snapshot *sn;
    if(sm.image[k]==original[k])continue;
    TASK_CHECK(pe_find_page(&sm,k,&pi)==0);
    sn=sm.pages+pi;
    TASK_CHECK((k>=sn->off+(size_t)sn->header_len) ||
               (k>=sn->off+22 && k<sn->off+26));
    if(!touched[pi]){ touched[pi]=1; ntouched++; }
  }
  /* Exactly the two A1 fragment pages, A's EOS page and B's EOS page. */
  TASK_CHECK(ntouched==4);
  TASK_CHECK(touched[2] && touched[4] && touched[5] && touched[6]);
  TASK_CHECK(!touched[0] && !touched[1] && !touched[3]);

  /* Untouched pages remain byte-for-byte identical, CRC included. */
  for(k=0;k<sm.npages;k++){
    size_t begin,span;
    if(touched[k])continue;
    begin=sm.pages[k].off;
    span=(size_t)sm.pages[k].header_len+(size_t)sm.pages[k].body_len;
    TASK_CHECK(!memcmp(sm.image+begin,original+begin,span));
  }

  /* Depacketize the result and check every payload. */
  TASK_CHECK(pe_decode(sm.image,sm.len,got,16,&ngot)==0);
  TASK_CHECK(ngot==9);
  {
    const struct got_packet *p;
    p=pe_lookup(got,ngot,SER_A,0);
    TASK_CHECK(p && p->bytes==(long)sm.alen[0] &&
              !memcmp(p->data,sm.a[0],sm.alen[0]));
    p=pe_lookup(got,ngot,SER_A,1);
    TASK_CHECK(p && (size_t)p->bytes==sm.alen[1] &&
              !memcmp(p->data,after_a1,sm.alen[1]));
    p=pe_lookup(got,ngot,SER_A,2);
    TASK_CHECK(p && p->bytes==0);
    p=pe_lookup(got,ngot,SER_A,3);
    TASK_CHECK(p && (size_t)p->bytes==sm.alen[3] &&
              !memcmp(p->data,after_a3,sm.alen[3]));
    p=pe_lookup(got,ngot,SER_A,4);
    TASK_CHECK(p && (size_t)p->bytes==sm.alen[4] &&
              !memcmp(p->data,after_a4,sm.alen[4]));
    p=pe_lookup(got,ngot,SER_B,0);
    TASK_CHECK(p && (size_t)p->bytes==sm.blen[0] &&
              !memcmp(p->data,sm.b[0],sm.blen[0]));
    p=pe_lookup(got,ngot,SER_B,1);
    TASK_CHECK(p && (size_t)p->bytes==sm.blen[1] &&
              !memcmp(p->data,sm.b[1],sm.blen[1]));
    p=pe_lookup(got,ngot,SER_B,2);
    TASK_CHECK(p && (size_t)p->bytes==sm.blen[2] &&
              !memcmp(p->data,after_b2,sm.blen[2]));
    p=pe_lookup(got,ngot,SER_B,3);
    TASK_CHECK(p && (size_t)p->bytes==sm.blen[3] &&
              !memcmp(p->data,after_b3,sm.blen[3]));
  }

  pe_got_free(got,ngot);
  free(after_b3);free(after_b2);free(after_a4);free(after_a3);free(after_a1);
  free(original);
  sample_free(&sm);
  return 0;
}

/* ---- case 2: every failure rolls the whole buffer back -------------- */

static int pe_expect_rollback(const struct sample *base,
                              const ogg_packet_edit *edits, size_t count,
                              int corrupt_crc, size_t trim){
  unsigned char *work=(unsigned char *)malloc(base->len);
  unsigned char *before=(unsigned char *)malloc(base->len);
  size_t work_len;
  int rc;
  if(!work || !before){ free(work); free(before); return 1; }
  memcpy(work,base->image,base->len);
  work_len=base->len-trim;
  if(corrupt_crc)
    work[base->pages[1].off+(size_t)base->pages[1].header_len+1]^=0x80;
  /* Snapshot whatever the caller-owned buffer holds going in: a failed
     rewrite must leave exactly these bytes behind. */
  memcpy(before,work,base->len);
  rc=ogg_rewrite_packets(work,work_len,edits,count);
  if(rc!=-1){ free(work); free(before); return 1; }
  if(memcmp(work,before,base->len)){ free(work); free(before); return 1; }
  free(work);
  free(before);
  return 0;
}

static int case_rollback_failures(void){
  struct sample sm;
  unsigned char *good_after, *wrong_before, *wrong_after;
  ogg_packet_edit e[4];

  if(sample_build(&sm))return 1;
  good_after=(unsigned char *)malloc(sm.alen[1]);
  wrong_before=(unsigned char *)malloc(sm.alen[1]);
  wrong_after=(unsigned char *)malloc(sm.alen[3]);
  TASK_CHECK(good_after && wrong_before && wrong_after);
  pe_fill(good_after,sm.alen[1],211);
  pe_fill(wrong_before,sm.alen[1],99);   /* never matches a1 */
  pe_fill(wrong_after,sm.alen[3],222);

  /* before value mismatch; bad descriptor deliberately comes last. */
  e[0]=(ogg_packet_edit){SER_B,3,sm.b[3],
                         (unsigned char *)"xyz",3};
  e[1]=(ogg_packet_edit){SER_A,1,wrong_before,good_after,sm.alen[1]};
  TASK_CHECK(pe_expect_rollback(&sm,e,2,0,0)==0);

  /* length mismatch on an existing packet. */
  e[0]=(ogg_packet_edit){SER_A,4,sm.a[4],
                         (unsigned char *)"abcd",4};
  e[1]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]-1};
  TASK_CHECK(pe_expect_rollback(&sm,e,2,0,0)==0);

  /* missing target: packet index out of range. */
  e[0]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]};
  e[1]=(ogg_packet_edit){SER_A,42,sm.a[0],(unsigned char*)"q",1};
  TASK_CHECK(pe_expect_rollback(&sm,e,2,0,0)==0);

  /* unknown serial number. */
  e[0]=(ogg_packet_edit){999u,0,sm.a[0],(unsigned char*)"q",1};
  TASK_CHECK(pe_expect_rollback(&sm,e,1,0,0)==0);

  /* duplicated target. */
  e[0]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]};
  e[1]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]};
  TASK_CHECK(pe_expect_rollback(&sm,e,2,0,0)==0);

  /* input page CRC failure, even though the edit itself is valid. */
  e[0]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]};
  TASK_CHECK(pe_expect_rollback(&sm,e,1,1,0)==0);

  /* incomplete physical stream: trim the final EOS page off. */
  e[0]=(ogg_packet_edit){SER_A,1,sm.a[1],good_after,sm.alen[1]};
  TASK_CHECK(pe_expect_rollback(&sm,e,1,0,
                                sm.len-sm.pages[sm.npages-1].off)==0);

  /* after pointer overlapping the image is rejected. This must use the
     actual buffer handed to the call, so it cannot go through the
     helper's private copy. */
  {
    unsigned char *work=(unsigned char *)malloc(sm.len);
    unsigned char *before=(unsigned char *)malloc(sm.len);
    TASK_CHECK(work && before);
    memcpy(work,sm.image,sm.len);
    memcpy(before,work,sm.len);
    e[0]=(ogg_packet_edit){SER_A,0,sm.a[0],work,1};
    TASK_CHECK(ogg_rewrite_packets(work,sm.len,e,1)==-1);
    TASK_CHECK(!memcmp(work,before,sm.len));
    free(before);
    free(work);
  }

  /* a length field that does not match an untouched small packet. */
  e[0]=(ogg_packet_edit){SER_B,2,sm.b[2],wrong_after,sm.alen[3]};
  TASK_CHECK(pe_expect_rollback(&sm,e,1,0,0)==0);

  free(wrong_after);free(wrong_before);free(good_after);
  sample_free(&sm);
  return 0;
}

/* ---- case 3: count == 0 only validates the image -------------------- */

static int case_validation_only(void){
  struct sample sm;
  unsigned char *work;
  size_t cut;

  if(sample_build(&sm))return 1;
  work=(unsigned char *)malloc(sm.len);
  TASK_CHECK(work!=NULL);

  memcpy(work,sm.image,sm.len);
  TASK_CHECK(ogg_rewrite_packets(work,sm.len,NULL,0)==0);
  TASK_CHECK(!memcmp(work,sm.image,sm.len));

  /* truncated image (EOS page missing) fails and stays untouched. */
  cut=sm.pages[sm.npages-1].off;
  TASK_CHECK(ogg_rewrite_packets(work,cut,NULL,0)==-1);
  TASK_CHECK(!memcmp(work,sm.image,sm.len));

  /* a garbage byte sequence is rejected without a write. */
  work[0]^=0xff;
  TASK_CHECK(ogg_rewrite_packets(work,sm.len,NULL,0)==-1);
  TASK_CHECK(work[0]==(unsigned char)(sm.image[0]^0xff));

  free(work);
  sample_free(&sm);
  return 0;
}

/* ---- case 4: zero-length packet with NULL payload pointers ---------- */

static int case_nil_packet_null_pointers(void){
  struct sample sm;
  unsigned char *original;
  ogg_packet_edit nil_edit;
  ogg_packet_edit with_real;
  unsigned char *after_b3;
  struct got_packet got[16];
  size_t ngot=0;
  const struct got_packet *p;

  if(sample_build(&sm))return 1;
  original=(unsigned char *)malloc(sm.len);
  TASK_CHECK(original!=NULL);
  memcpy(original,sm.image,sm.len);

  /* nil packet: NULL before/after are legal for length zero. */
  nil_edit=(ogg_packet_edit){SER_A,2,NULL,NULL,0};
  TASK_CHECK(ogg_rewrite_packets(sm.image,sm.len,&nil_edit,1)==0);
  TASK_CHECK(!memcmp(sm.image,original,sm.len));

  /* nil edit mixed with a real edit on another page still works. */
  after_b3=(unsigned char *)malloc(sm.blen[3]);
  TASK_CHECK(after_b3!=NULL);
  pe_fill(after_b3,sm.blen[3],255);
  with_real=(ogg_packet_edit){SER_B,3,sm.b[3],after_b3,sm.blen[3]};
  {
    ogg_packet_edit both[2]={nil_edit,with_real};
    TASK_CHECK(ogg_rewrite_packets(sm.image,sm.len,both,2)==0);
  }
  TASK_CHECK(pe_decode(sm.image,sm.len,got,16,&ngot)==0);
  TASK_CHECK(ngot==9);
  p=pe_lookup(got,ngot,SER_A,2);
  TASK_CHECK(p && p->bytes==0);
  p=pe_lookup(got,ngot,SER_B,3);
  TASK_CHECK(p && (size_t)p->bytes==sm.blen[3] &&
            !memcmp(p->data,after_b3,sm.blen[3]));

  pe_got_free(got,ngot);
  free(after_b3);
  free(original);
  sample_free(&sm);
  return 0;
}

const struct task_case task_cases[]={
  {"PacketEdit","InterleavedRewrite",case_interleaved_rewrite},
  {"PacketEdit","RollbackFailures",case_rollback_failures},
  {"PacketEdit","ValidationOnly",case_validation_only},
  {"PacketEdit","NilPacketNullPointers",case_nil_packet_null_pointers},
};
const size_t task_case_count=sizeof(task_cases)/sizeof(task_cases[0]);
