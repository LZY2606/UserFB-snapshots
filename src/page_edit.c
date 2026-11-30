/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE Ogg CONTAINER SOURCE CODE.              *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 * THE Ogg CONTAINER SOURCE CODE IS (C) COPYRIGHT 1994-2024         *
 * by the Xiph.Org Foundation http://www.xiph.org/                  *
 *                                                                  *
 ********************************************************************

 function: fixed-length, in-memory rewriting of packet bodies inside a
           complete Ogg physical bitstream image, without moving any
           page or changing any framing field

 ********************************************************************/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdint.h>

#include <ogg/ogg.h>
#include <ogg/page_edit.h>

#include "crctable.h"

/* One contiguous run of a packet body inside the image. A packet that
   crosses page boundaries is described by several spans; spans of
   interleaved logical streams never touch each other. */
typedef struct {
  size_t off;
  size_t len;
} body_span;

/* Per-logical-stream framing state reconstructed while scanning the
   image. The packet counter advances at every lacing end point, so
   zero-length packets and packets ending on an exact multiple of 255
   bytes are numbered like every other packet. */
typedef struct {
  uint32_t serial;
  uint32_t expected_pageno;
  uint64_t packet_count;
  int      saw_bos;
  int      saw_eos;
  int      open_packet;       /* trailing 255 lacing value seen */

  /* Body spans of the packet currently being assembled. */
  body_span *spans;
  size_t     nspans;
  size_t     capspans;
  size_t     packet_len;      /* total body bytes of open packet */
} edit_stream;

/* One validated body replacement, applied only after the whole image
   has been parsed and every descriptor has been resolved. */
typedef struct {
  body_span *spans;           /* owned copy of the packet spans */
  size_t     nspans;
  size_t     len;
  const unsigned char *after;
} edit_plan;

/* Every page in the scanned image. page_dirty marks the pages whose
   CRC must be recomputed after the body splice. */
typedef struct {
  size_t off;
  int    header_len;
  int    body_len;
} page_info;

static uint32_t pe_read32(const unsigned char *p){
  return ((uint32_t)p[0])       | ((uint32_t)p[1]<<8) |
         ((uint32_t)p[2]<<16)   | ((uint32_t)p[3]<<24);
}

/* Same direct-table CRC as ogg_page_checksum_set() in framing.c; kept
   local so input pages can be validated without mutating the image. */
static ogg_uint32_t pe_crc_update(ogg_uint32_t crc,
                                  const unsigned char *buffer,size_t size){
  while(size>=8){
    crc^=((ogg_uint32_t)buffer[0]<<24)|((ogg_uint32_t)buffer[1]<<16)|
         ((ogg_uint32_t)buffer[2]<<8) |((ogg_uint32_t)buffer[3]);

    crc=crc_lookup[7][ crc>>24      ]^crc_lookup[6][(crc>>16)&0xFF]^
        crc_lookup[5][(crc>> 8)&0xFF]^crc_lookup[4][ crc     &0xFF]^
        crc_lookup[3][buffer[4]     ]^crc_lookup[2][buffer[5]     ]^
        crc_lookup[1][buffer[6]     ]^crc_lookup[0][buffer[7]     ];

    buffer+=8;
    size-=8;
  }
  while(size--)
    crc=(crc<<8)^crc_lookup[0][((crc >> 24)&0xff)^*buffer++];
  return crc;
}

/* CRC of a page with its 4 checksum bytes treated as zero, exactly as
   the framing code computes it. */
static ogg_uint32_t pe_page_crc(const unsigned char *page,
                                int header_len,int body_len){
  static const unsigned char zero_crc[4]={0,0,0,0};
  ogg_uint32_t crc=0;
  crc=pe_crc_update(crc,page,22);
  crc=pe_crc_update(crc,zero_crc,4);
  crc=pe_crc_update(crc,page+26,(size_t)header_len-26);
  crc=pe_crc_update(crc,page+header_len,(size_t)body_len);
  return crc;
}

static int pe_overlaps_image(const unsigned char *p,size_t n,
                             const unsigned char *base,size_t length){
  if(!p || !n)return 0;
  {
    uintptr_t a=(uintptr_t)p;
    uintptr_t b=(uintptr_t)(p+n);
    uintptr_t lo=(uintptr_t)base;
    uintptr_t hi=(uintptr_t)(base+length);
    return a<hi && b>lo;
  }
}

static edit_stream *pe_find_stream(edit_stream *streams,size_t n,
                                   uint32_t serial){
  size_t i;
  for(i=0;i<n;i++)
    if(streams[i].serial==serial)return streams+i;
  return NULL;
}

/* Append one lacing segment to the open packet's span list, merging
   with the previous span when the body bytes are adjacent (segments on
   the same page always are). */
static int pe_add_span(edit_stream *st,size_t off,int v){
  if(st->nspans && st->spans[st->nspans-1].off+
                   st->spans[st->nspans-1].len==off){
    st->spans[st->nspans-1].len+=(size_t)v;
  }else{
    body_span *grown;
    if(st->nspans==st->capspans){
      size_t cap=st->capspans?st->capspans*2:8;
      grown=(body_span *)realloc(st->spans,cap*sizeof(*grown));
      if(!grown)return -1;
      st->spans=grown;
      st->capspans=cap;
    }
    st->spans[st->nspans].off=off;
    st->spans[st->nspans].len=(size_t)v;
    st->nspans++;
  }
  return 0;
}

/* Find the page whose body contains the given offset. Page offsets are
   strictly increasing, so a binary search is enough. Returns -1 if the
   offset does not fall inside any recorded page. */
static long pe_page_for_offset(const page_info *pages,size_t npages,
                               size_t off){
  size_t lo=0,hi=npages;
  while(lo<hi){
    size_t mid=lo+(hi-lo)/2;
    size_t end=pages[mid].off+(size_t)pages[mid].header_len+
                (size_t)pages[mid].body_len;
    if(off<pages[mid].off)
      hi=mid;
    else if(off>=end)
      lo=mid+1;
    else
      return (long)mid;
  }
  return -1;
}

int ogg_rewrite_packets(unsigned char *bytes,size_t length,
                        const ogg_packet_edit *edits,size_t count){
  unsigned char *snapshot=NULL;
  edit_stream *streams=NULL;
  size_t nstreams=0;
  edit_plan *plan=NULL;
  size_t nplan=0;
  page_info *pages=NULL;
  size_t npages=0,cappages=0;
  unsigned char *page_dirty=NULL;
  unsigned char *matched=NULL;
  size_t off;
  size_t i;

  if(!bytes || length<27 || length>(size_t)LONG_MAX)return -1;
  if(count && !edits)return -1;

  /* Descriptor sanity: equal-length replacement is implied by the
     single length field; reject NULL payloads and image overlap up
     front, before any byte is touched. */
  for(i=0;i<count;i++){
    const ogg_packet_edit *e=edits+i;
    if(e->length && (!e->before || !e->after))goto fail;
    if(pe_overlaps_image(e->before,e->length,bytes,length) ||
       pe_overlaps_image(e->after,e->length,bytes,length))
      goto fail;
  }

  snapshot=(unsigned char *)malloc(length);
  if(!snapshot)goto fail;
  memcpy(snapshot,bytes,length);

  if(count){
    if(count>SIZE_MAX/sizeof(*plan) || count>SIZE_MAX/sizeof(*matched))
      return -1;
    plan=(edit_plan *)malloc(count*sizeof(*plan));
    matched=(unsigned char *)calloc(count,1);
    if(!plan || !matched)goto fail;
  }

  /* Parse every page, validate framing and CRC, resolve edits against
     the per-stream packet numbering. No image bytes are changed here. */
  off=0;
  while(off<length){
    unsigned char *h;
    int nseg,header_len,body_len,seg;
    uint32_t serial,pageno,stored_crc;
    unsigned char flags;
    edit_stream *st;
    size_t cursor,page_len;

    if(length-off<27)goto fail;
    h=bytes+off;
    if(memcmp(h,"OggS",4))goto fail;
    if(h[4]!=0)goto fail;                 /* only stream version 0 */

    nseg=h[26];
    header_len=27+nseg;
    if((size_t)header_len>length-off)goto fail;

    body_len=0;
    for(seg=0;seg<nseg;seg++)
      body_len+=h[27+seg];
    page_len=(size_t)header_len+(size_t)body_len;
    if(page_len>length-off)goto fail;

    stored_crc=pe_read32(h+22);
    if(pe_page_crc(h,header_len,body_len)!=stored_crc)goto fail;

    serial=pe_read32(h+14);
    pageno=pe_read32(h+18);
    flags=h[5];

    st=pe_find_stream(streams,nstreams,serial);
    if(!st){
      edit_stream *grown;
      grown=(edit_stream *)realloc(streams,(nstreams+1)*sizeof(*streams));
      if(!grown)goto fail;
      streams=grown;
      st=streams+nstreams;
      memset(st,0,sizeof(*st));
      st->serial=serial;
      nstreams++;
    }

    /* Each logical stream must open with its BOS page at page number
       zero, keep page numbers consecutive, and never page again after
       EOS. */
    if(!st->saw_bos){
      if(!(flags&0x02) || pageno!=0)goto fail;
      st->saw_bos=1;
    }else if(flags&0x02){
      goto fail;
    }
    if(st->saw_eos)goto fail;
    if(pageno!=st->expected_pageno)goto fail;

    /* The continued flag must agree with whether a packet is still
       open from the previous page of this stream. */
    if(((flags&0x01)!=0)!=st->open_packet)goto fail;

    /* Record the page first so body spans can map back to it. */
    if(npages==cappages){
      page_info *grown;
      size_t cap=cappages?cappages*2:16;
      unsigned char *flags_grown;
      grown=(page_info *)realloc(pages,cap*sizeof(*grown));
      flags_grown=(unsigned char *)realloc(page_dirty,cap);
      if(!grown || !flags_grown){
        free(grown);
        free(flags_grown);
        goto fail;
      }
      pages=grown;
      page_dirty=flags_grown;
      memset(page_dirty+cappages,0,cap-cappages);
      cappages=cap;
    }
    pages[npages].off=off;
    pages[npages].header_len=header_len;
    pages[npages].body_len=body_len;
    page_dirty[npages]=0;
    npages++;

    /* Walk the segment table; packet bodies are contiguous inside a
       page body, so cursor always points at the next body byte. */
    cursor=off+(size_t)header_len;
    for(seg=0;seg<nseg;seg++){
      int v=h[27+seg];
      if(!st->open_packet){
        /* First segment of a new packet. */
        st->nspans=0;
        st->packet_len=0;
      }
      if(pe_add_span(st,cursor,v))goto fail;
      cursor+=(size_t)v;
      st->packet_len+=(size_t)v;
      if(v<255){
        /* Lacing end point: one fully numbered packet. */
        uint64_t packet_index=st->packet_count++;
        st->open_packet=0;

        for(i=0;i<count;i++){
          const ogg_packet_edit *e=edits+i;
          size_t k,pos,s;
          if(e->serial!=serial || e->packet_index!=packet_index)
            continue;
          /* Same target named by two descriptors, in any order. */
          for(k=0;k<i;k++)
            if(edits[k].serial==serial &&
               edits[k].packet_index==packet_index)
              goto fail;
          if(matched[i])goto fail;       /* duplicated target */
          if(e->length!=st->packet_len)goto fail;
          /* Check the before image across the (possibly paged) spans. */
          pos=0;
          for(s=0;s<st->nspans;s++){
            if(st->spans[s].len &&
               memcmp(bytes+st->spans[s].off,e->before+pos,
                      st->spans[s].len))
              goto fail;                 /* before value mismatch */
            pos+=st->spans[s].len;
          }
          if(pos!=st->packet_len)goto fail;
          matched[i]=1;

          plan[nplan].len=st->packet_len;
          plan[nplan].after=e->after;
          plan[nplan].nspans=st->nspans;
          plan[nplan].spans=(body_span *)malloc(
              (st->nspans?st->nspans:1)*sizeof(body_span));
          if(!plan[nplan].spans)goto fail;
          memcpy(plan[nplan].spans,st->spans,
                 st->nspans*sizeof(body_span));
          nplan++;
        }
      }else{
        st->open_packet=1;
      }
    }

    if(flags&0x04)st->saw_eos=1;
    st->expected_pageno=pageno+1;
    off+=page_len;
  }

  /* Only complete BOS..EOS streams with every packet terminated are
     accepted; every descriptor must have resolved to exactly one
     packet. */
  for(i=0;i<nstreams;i++){
    if(!streams[i].saw_bos || !streams[i].saw_eos ||
       streams[i].open_packet)
      goto fail;
  }
  for(i=0;i<count;i++)
    if(!matched[i])goto fail;

  /* Commit: splice the new bodies span by span (cross-page packets
     land back in exactly their original segments), marking every page
     that actually receives a changed byte. Each marked page is then
     re-checksummed exactly once through the original page checksum
     entry point. */
  for(i=0;i<nplan;i++){
    size_t s,pos=0;
    for(s=0;s<plan[i].nspans;s++){
      if(plan[i].spans[s].len){
        long pidx;
        if(memcmp(bytes+plan[i].spans[s].off,plan[i].after+pos,
                  plan[i].spans[s].len)){
          memcpy(bytes+plan[i].spans[s].off,plan[i].after+pos,
                 plan[i].spans[s].len);
          pidx=pe_page_for_offset(pages,npages,plan[i].spans[s].off);
          if(pidx<0)goto fail;
          page_dirty[pidx]=1;
        }
      }
      pos+=plan[i].spans[s].len;
    }
  }
  for(i=0;i<npages;i++){
    if(!page_dirty[i])continue;
    {
      ogg_page og;
      og.header=bytes+pages[i].off;
      og.header_len=pages[i].header_len;
      og.body=og.header+pages[i].header_len;
      og.body_len=pages[i].body_len;
      ogg_page_checksum_set(&og);
    }
  }

  /* Re-verify the resulting image with the public sync/stream framing
     path: every page must resync, page into its stream in sequence,
     yield no gaps, and every stream must report EOS. */
  {
    ogg_sync_state sync;
    typedef struct {
      uint32_t serial;
      ogg_stream_state state;
      int initialized;
    } decoder;
    decoder *decoders=NULL;
    size_t ndecoders=0;
    char *in;
    size_t consumed=0;
    int ok=0;

    if(ogg_sync_init(&sync))goto fail;
    in=ogg_sync_buffer(&sync,(long)length);
    if(!in)goto sync_fail;
    memcpy(in,bytes,length);
    if(ogg_sync_wrote(&sync,(long)length))goto sync_fail;

    for(;;){
      ogg_page pg;
      int r=ogg_sync_pageout(&sync,&pg);
      decoder *d;
      ogg_packet pk;
      int pr;

      if(r==0)break;
      if(r<0)goto sync_fail;

      {
        size_t k;
        uint32_t serno=(uint32_t)ogg_page_serialno(&pg);
        for(k=0;k<ndecoders;k++)
          if(decoders[k].serial==serno)break;
        if(k==ndecoders){
          decoder *grown=(decoder *)realloc(decoders,
                                  (ndecoders+1)*sizeof(*decoders));
          if(!grown)goto sync_fail;
          decoders=grown;
          d=decoders+ndecoders;
          d->serial=serno;
          d->initialized=0;
          if(ogg_stream_init(&d->state,(int)serno))goto sync_fail;
          d->initialized=1;
          ndecoders++;
        }else{
          d=decoders+k;
        }
      }

      if(ogg_stream_pagein(&d->state,&pg))goto sync_fail;
      while((pr=ogg_stream_packetout(&d->state,&pk))==1);
      if(pr<0)goto sync_fail;
      consumed+=(size_t)(pg.header_len+pg.body_len);
    }

    if(consumed!=length)goto sync_fail;
    for(i=0;i<ndecoders;i++)
      if(!ogg_stream_eos(&decoders[i].state))goto sync_fail;

    ok=1;
  sync_fail:
    if(decoders){
      for(i=0;i<ndecoders;i++)
        if(decoders[i].initialized)
          ogg_stream_clear(&decoders[i].state);
      free(decoders);
    }
    ogg_sync_clear(&sync);
    if(!ok)goto fail;
  }

  for(i=0;i<nplan;i++)free(plan[i].spans);
  for(i=0;i<nstreams;i++)free(streams[i].spans);
  free(matched);
  free(page_dirty);
  free(pages);
  free(plan);
  free(streams);
  free(snapshot);
  return 0;

fail:
  /* Any failure, including on the final descriptor, restores the
     complete original image before returning. */
  if(snapshot)memcpy(bytes,snapshot,length);
  if(plan){
    /* spans of entries already committed to the plan are owned here */
    for(i=0;i<nplan;i++)free(plan[i].spans);
  }
  if(streams){
    for(i=0;i<nstreams;i++)free(streams[i].spans);
  }
  free(matched);
  free(page_dirty);
  free(pages);
  free(plan);
  free(streams);
  free(snapshot);
  return -1;
}
