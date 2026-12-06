/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE OggVorbis SOFTWARE CODEC SOURCE CODE.   *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 * THE OggVorbis SOURCE CODE IS (C) COPYRIGHT 1994-2015             *
 * by the Xiph.Org Foundation https://xiph.org/                     *
 *                                                                  *
 ********************************************************************/

/* Strict audio packet synthesis.  The packet is decoded through the
   same production paths as vorbis_synthesis(), but into a scratch
   vorbis_block.  The caller's block is only touched once the whole
   packet has decoded cleanly, so a failure leaves any pending block
   and the dsp state completely untouched. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ogg/ogg.h>
#include "vorbis/codec.h"
#include "codec_internal.h"
#include "registry.h"
#include "misc.h"
#include "os.h"
#include "strict.h"

static void strict_clear_error(vorbis_packet_error *error){
  if(!error)return;
  error->stage=VORBIS_PACKET_STAGE_NONE;
  error->channel=-1;
  error->submap=-1;
  error->bit_offset=-1;
}

/* ---- shared strict-control helpers (declared in strict.h) ---- */

vorbis_block_strict *_vorbis_block_strict(vorbis_block *vb){
  return (vorbis_block_strict *)vb->internal;
}

void _vorbis_strict_fail(vorbis_block_strict *st,vorbis_packet_stage stage,
                         int channel,int submap,long bit_offset){
  if(st && !st->failed){
    st->failed=1;
    st->error.stage=stage;
    st->error.channel=channel;
    st->error.submap=submap;
    st->error.bit_offset=bit_offset;
  }
}

long _vorbis_strict_bitpos(const oggpack_buffer *opb){
  if(opb->ptr)
    return (opb->ptr-opb->buffer)*8+opb->endbit;
  return opb->storage*8;
}

/* free every allocation owned by a scratch block */
static void strict_block_destroy(vorbis_block *vb){
  struct alloc_chain *reap=vb->reap;
  while(reap){
    struct alloc_chain *next=reap->next;
    _ogg_free(reap->ptr);
    _ogg_free(reap);
    reap=next;
  }
  if(vb->localstore)_ogg_free(vb->localstore);
  vb->localstore=NULL;
  vb->reap=NULL;
  vb->localtop=0;
  vb->localalloc=0;
  vb->totaluse=0;
}

/* the strict twin of vorbis_synthesis(); vb carries the strict control
   block in vb->internal */
static int strict_synthesis(vorbis_block *vb,ogg_packet *op){
  vorbis_dsp_state     *vd= vb ? vb->vd : 0;
  private_state        *b= vd ? vd->backend_state : 0;
  vorbis_info          *vi= vd ? vd->vi : 0;
  codec_setup_info     *ci= vi ? vi->codec_setup : 0;
  oggpack_buffer       *opb=vb ? &vb->opb : 0;
  vorbis_block_strict  *st=_vorbis_block_strict(vb);
  int                   type,mode,i;

  if (!vd || !b || !vi || !ci || !opb) {
    return OV_EBADPACKET;
  }

  /* the scratch block starts with empty storage */
  _vorbis_block_ripcord(vb);
  oggpack_readinit(opb,op->packet,op->bytes);

  /* Check the packet type */
  if(oggpack_read(opb,1)!=0){
    /* Oops.  This is not an audio data packet (also covers a zero
       byte packet, whose first read fails immediately) */
    _vorbis_strict_fail(st,VORBIS_PACKET_STAGE_HEADER,-1,-1,0);
    return(OV_ENOTAUDIO);
  }

  /* read our mode and pre/post windowsize */
  long pos=_vorbis_strict_bitpos(opb);
  mode=oggpack_read(opb,b->modebits);
  if(mode==-1){
    _vorbis_strict_fail(st,VORBIS_PACKET_STAGE_HEADER,-1,-1,pos);
    return(OV_EBADPACKET);
  }

  vb->mode=mode;
  if(!ci->mode_param[mode]){
    _vorbis_strict_fail(st,VORBIS_PACKET_STAGE_HEADER,-1,-1,pos);
    return(OV_EBADPACKET);
  }

  vb->W=ci->mode_param[mode]->blockflag;
  if(vb->W){
    /* this doesn;t get mapped through mode selection as it's used
       only for window selection */
    pos=_vorbis_strict_bitpos(opb);
    vb->lW=oggpack_read(opb,1);
    if(vb->lW==-1){
      _vorbis_strict_fail(st,VORBIS_PACKET_STAGE_HEADER,-1,-1,pos);
      return(OV_EBADPACKET);
    }
    pos=_vorbis_strict_bitpos(opb);
    vb->nW=oggpack_read(opb,1);
    if(vb->nW==-1){
      _vorbis_strict_fail(st,VORBIS_PACKET_STAGE_HEADER,-1,-1,pos);
      return(OV_EBADPACKET);
    }
  }else{
    vb->lW=0;
    vb->nW=0;
  }

  /* more setup */
  vb->granulepos=op->granulepos;
  vb->sequence=op->packetno;
  vb->eofflag=op->e_o_s;

  /* alloc pcm passback storage */
  vb->pcmend=ci->blocksizes[vb->W];
  vb->pcm=_vorbis_block_alloc(vb,sizeof(*vb->pcm)*vi->channels);
  for(i=0;i<vi->channels;i++)
    vb->pcm[i]=_vorbis_block_alloc(vb,vb->pcmend*sizeof(*vb->pcm[i]));

  /* unpack_header enforces range checking; the strict-aware mapping
     inverse reports the first floor/residue failure via st */
  type=ci->map_type[ci->mode_param[mode]->mapping];

  return(_mapping_P[type]->inverse(vb,ci->map_param[ci->mode_param[mode]->
                                                   mapping]));
}

int vorbis_synthesis_strict(vorbis_block *vb,ogg_packet *op,
                            vorbis_packet_error *error){
  vorbis_dsp_state     *vd;
  vorbis_info          *vi;
  vorbis_block          scratch;
  vorbis_block_strict   st;
  int                  *chmap=NULL;
  int                   ret;

  strict_clear_error(error);

  if(!vb || !op || !vb->vd || !vb->vd->backend_state || !vb->vd->vi ||
     !vb->vd->vi->codec_setup){
    return(OV_EBADPACKET);
  }
  vd=vb->vd;
  vi=vd->vi;

  memset(&st,0,sizeof(st));
  st.error.stage=VORBIS_PACKET_STAGE_NONE;
  st.error.channel=-1;
  st.error.submap=-1;
  st.error.bit_offset=-1;
  st.channel=-1;
  st.submap=-1;
  chmap=_ogg_malloc((vi->channels>0?vi->channels:1)*sizeof(*chmap));
  if(!chmap)return(OV_EFAULT);
  st.chmap=chmap;

  /* decode into a scratch block sharing the dsp state; the caller's
     block and its already synthesized PCM stay untouched until the
     packet proves complete */
  memset(&scratch,0,sizeof(scratch));
  scratch.vd=vd;
  scratch.internal=&st;

  ret=strict_synthesis(&scratch,op);

  if(ret){
    /* discard all scratch storage; the caller's block is intact */
    strict_block_destroy(&scratch);
    _ogg_free(chmap);
    if(error)*error=st.error;
    return(ret);
  }

  /* success: retire the old block's storage exactly the way a normal
     synthesis would, then adopt the scratch block wholesale */
  strict_block_destroy(vb);
  scratch.internal=NULL;
  *vb=scratch;
  _ogg_free(chmap);

  strict_clear_error(error);
  return(0);
}
