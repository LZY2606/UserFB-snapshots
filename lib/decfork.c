/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE OggTheora SOFTWARE CODEC SOURCE CODE.   *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 * THE Theora SOURCE CODE IS COPYRIGHT (C) 2002-2009,2025           *
 * by the Xiph.Org Foundation and contributors                      *
 * https://www.xiph.org/                                            *
 *                                                                  *
 ********************************************************************

  function:
    Decoder context forking: th_decode_fork() and the reference-counted
    reference-frame storage that backs it.

 ********************************************************************/

#include <stdlib.h>
#include <string.h>
#include "decint.h"



/*Computes the total size, in bytes, of the pixel storage backing the six
   reference frame buffers of a state.
  The buffers were allocated as one contiguous aligned block, and the layout
   computed here must match oc_state_ref_bufs_init() in state.c.*/
static size_t oc_dec_ref_store_data_sz(const oc_theora_state *_state){
  const th_info *info;
  size_t         yplane_sz;
  size_t         cplane_sz;
  size_t         ref_frame_sz;
  int            yhstride;
  int            yheight;
  int            chstride;
  int            cheight;
  int            hdec;
  int            vdec;
  info=&_state->info;
  hdec=!(info->pixel_fmt&1);
  vdec=!(info->pixel_fmt&2);
  yhstride=info->frame_width+2*OC_UMV_PADDING;
  yheight=info->frame_height+2*OC_UMV_PADDING;
  chstride=(yhstride>>hdec)+15&~15;
  cheight=yheight>>vdec;
  yplane_sz=yhstride*(size_t)yheight;
  cplane_sz=chstride*(size_t)cheight;
  /*See oc_state_ref_bufs_init(): each buffer slot reserves yplane_sz, two
     chroma planes, plus 16 bytes of alignment slack.*/
  ref_frame_sz=yplane_sz+2*cplane_sz+16;
  return 3*ref_frame_sz;
}

/*Rebuilds the th_ycbcr_buffer plane descriptors of _dec's private store so
   that they point at the new pixel block, preserving every other field.
  The plane offsets are computed against the old store's block, whose layout
   the new block copied byte-for-byte.*/
static void oc_dec_ref_store_rewire(oc_dec_ctx *_dec,
 const oc_dec_ref_store *_old_store,unsigned char *_new_handle){
  oc_dec_ref_store *store;
  int               rfi;
  int               pli;
  store=_dec->ref_store;
  for(rfi=0;rfi<3;rfi++){
    for(pli=0;pli<3;pli++){
      ptrdiff_t offs;
      offs=_old_store->ref_frame_bufs[rfi][pli].data
       -_old_store->ref_frame_handle;
      _dec->state.ref_frame_bufs[rfi][pli].data=_new_handle+offs;
      store->ref_frame_bufs[rfi][pli].data=_new_handle+offs;
    }
  }
  store->ref_frame_handle=_new_handle;
  /*The state keeps NULL ownership handles while a store is active, so that
     oc_state_clear() does not free memory the store owns.*/
  _dec->state.ref_frame_handle=NULL;
}

int oc_dec_ref_store_attach(oc_dec_ctx *_dec){
  oc_dec_ref_store *store;
  int               rfi;
  store=(oc_dec_ref_store *)_ogg_calloc(1,sizeof(*store));
  if(store==NULL)return TH_EFAULT;
  store->nrefs=1;
  for(rfi=0;rfi<3;rfi++){
    memcpy(store->ref_frame_bufs[rfi],_dec->state.ref_frame_bufs[rfi],
     sizeof(store->ref_frame_bufs[rfi]));
  }
  /*The fragment offsets are owned by the store from now on.
    The state keeps pointing at the same (immutable) table so the decode path
     is unaffected; oc_dec_clear() NULLs it before the generic state cleanup.*/
  store->frag_buf_offs=_dec->state.frag_buf_offs;
  store->ref_frame_handle=_dec->state.ref_frame_handle;
  _dec->state.ref_frame_handle=NULL;
  _dec->ref_store=store;
  return 0;
}

int oc_dec_ref_store_detach(oc_dec_ctx *_dec){
  oc_dec_ref_store *store;
  oc_dec_ref_store *priv;
  size_t            data_sz;
  unsigned char    *new_handle;
  ptrdiff_t        *new_offs;
  int               rfi;
  if(_dec->ref_store==NULL)return 0;
  store=_dec->ref_store;
  if(store->nrefs<=1){
    /*The store is already private; nothing to copy.*/
    return 0;
  }
  data_sz=oc_dec_ref_store_data_sz(&_dec->state);
  new_handle=oc_aligned_malloc(data_sz,16);
  if(new_handle==NULL)return TH_EFAULT;
  memcpy(new_handle,store->ref_frame_handle,data_sz);
  /*The fragment offset table is small, but its lifetime must not be tied to
     the store we are leaving; give the private store its own copy.
    This allocation happens at most once per branch (when it first needs to
     write a shared buffer), not per packet.*/
  new_offs=(ptrdiff_t *)_ogg_malloc(
   _dec->state.nfrags*sizeof(*new_offs));
  if(new_offs==NULL){
    oc_aligned_free(new_handle);
    return TH_EFAULT;
  }
  memcpy(new_offs,store->frag_buf_offs,
   _dec->state.nfrags*sizeof(*new_offs));
  /*This context no longer keeps the old pixel block alive on its own.*/
  store->nrefs--;
  priv=(oc_dec_ref_store *)_ogg_calloc(1,sizeof(*priv));
  if(priv==NULL){
    _ogg_free(new_offs);
    oc_aligned_free(new_handle);
    store->nrefs++;
    return TH_EFAULT;
  }
  priv->nrefs=1;
  priv->frag_buf_offs=new_offs;
  priv->ref_frame_handle=new_handle;
  for(rfi=0;rfi<3;rfi++){
    memcpy(priv->ref_frame_bufs[rfi],store->ref_frame_bufs[rfi],
     sizeof(priv->ref_frame_bufs[rfi]));
  }
  _dec->ref_store=priv;
  _dec->state.frag_buf_offs=new_offs;
  oc_dec_ref_store_rewire(_dec,store,new_handle);
  /*Refresh the cached frame data pointers to the private block.*/
  {
    int i;
    for(i=0;i<6;i++){
      if(_dec->state.ref_frame_idx[i]>=0){
        _dec->state.ref_frame_data[i]=
         _dec->state.ref_frame_bufs[_dec->state.ref_frame_idx[i]][0].data;
      }
    }
  }
  /*If no other context remains on the old store, reclaim it now.*/
  if(store->nrefs<=0){
    oc_aligned_free(store->ref_frame_handle);
    _ogg_free(store->frag_buf_offs);
    _ogg_free(store);
  }
  return 0;
}

void oc_dec_ref_store_release(oc_dec_ctx *_dec){
  oc_dec_ref_store *store;
  if(_dec==NULL)return;
  store=_dec->ref_store;
  if(store==NULL)return;
  _dec->ref_store=NULL;
  if(--store->nrefs>0)return;
  /*Last holder: reclaim the pixel block and the fragment offset table.*/
  oc_aligned_free(store->ref_frame_handle);
  _ogg_free(store->frag_buf_offs);
  _ogg_free(store);
}

/*Duplicates the per-context decoder workspace that is not shared through the
   reference store.
  Return: 0 on success, or a negative error code.*/
static int oc_dec_workspace_dup(oc_dec_ctx *_dst,const oc_dec_ctx *_src){
  int ret;
  /*Huffman tables are always copied per-context, so decoding remains
     independent even after th_setup_free().*/
  ret=oc_huff_trees_copy(_dst->huff_tables,
   (const ogg_int16_t *const *)_src->huff_tables);
  if(ret<0)return ret;
  _dst->dct_tokens=(unsigned char *)_ogg_malloc((64+64+1)*
   _dst->state.nfrags*sizeof(_dst->dct_tokens[0]));
  if(_dst->dct_tokens==NULL){
    oc_huff_trees_clear(_dst->huff_tables);
    return TH_EFAULT;
  }
  return 0;
}

th_dec_ctx *th_decode_fork(const th_dec_ctx *_src){
  oc_dec_ctx       *dst;
  oc_dec_ref_store *store;
  int               ret;
  if(_src==NULL)return NULL;
  /*Forking is only supported for plain decoding without post-processing or
     striped decode callbacks.
    pp_level 0 means post-processing is disabled (OC_PP_LEVEL_DISABLED in
     decode.c).*/
  if(_src->pp_level!=0||
   _src->stripe_cb.stripe_decoded!=NULL)return NULL;
  dst=(oc_dec_ctx *)oc_aligned_malloc(sizeof(*dst),16);
  if(dst==NULL)return NULL;
  /*Copy the whole context first; all embedded arrays (dequant tables,
     pipeline state, granule timing, frame indices, etc.) come over verbatim.
    The borrowed ogg_packet window in opb is not retained as replay history:
     it is re-initialized from the next packet on every th_decode_packetin()
     call.*/
  *dst=*_src;
  /*A fresh context never points at another context's private workspaces;
     the shared reference store is linked explicitly below.*/
  dst->ref_store=NULL;
  memset(dst->huff_tables,0,sizeof(dst->huff_tables));
  dst->dct_tokens=NULL;
  dst->state.frags=NULL;
  dst->state.frag_mvs=NULL;
  dst->state.frag_buf_offs=NULL;
  dst->state.sb_maps=NULL;
  dst->state.sb_flags=NULL;
  dst->state.mb_maps=NULL;
  dst->state.mb_modes=NULL;
  dst->state.coded_fragis=NULL;
  dst->state.ref_frame_handle=NULL;
  /*Drop any pointer into the borrowed ogg_packet storage of the source.
    Packets are only borrowed for the duration of the th_decode_packetin()
     call that consumes them and are never kept as replay history.*/
  memset(&dst->opb,0,sizeof(dst->opb));
  ret=oc_dec_workspace_dup(dst,_src);
  if(ret<0){
    oc_aligned_free(dst);
    return NULL;
  }
  /*The embedded dequant table contents were copied with the state, but the
     dequant_tables pointer array still references the source's embedded
     storage.
    Re-seat it onto the fork's own copy, mirroring oc_dec_init().*/
  {
    int qi;
    int pli;
    int qti;
    for(qi=0;qi<64;qi++)for(pli=0;pli<3;pli++)for(qti=0;qti<2;qti++){
      dst->state.dequant_tables[qi][pli][qti]=
       dst->state.dequant_table_data[qi][pli][qti];
    }
  }
  /*Duplicate the fragment/macroblock analysis arrays; these are per-frame
     scratch and must not be shared between independently advancing branches.
    The contents of the source arrays are copied so that a fork made before
     the first video packet starts from identical state.*/
  {
    oc_theora_state *dstate;
    const oc_theora_state *sstate;
    dstate=&dst->state;
    sstate=&_src->state;
    dstate->frags=(oc_fragment *)_ogg_malloc(
     sstate->nfrags*sizeof(*dstate->frags));
    dstate->frag_mvs=(oc_mv *)_ogg_malloc(
     sstate->nfrags*sizeof(*dstate->frag_mvs));
    dstate->sb_maps=(oc_sb_map *)_ogg_malloc(
     sstate->nsbs*sizeof(*dstate->sb_maps));
    dstate->sb_flags=(oc_sb_flags *)_ogg_calloc(
     sstate->nsbs,sizeof(*dstate->sb_flags));
    dstate->mb_maps=(oc_mb_map *)_ogg_calloc(
     sstate->nmbs,sizeof(*dstate->mb_maps));
    dstate->mb_modes=(signed char *)_ogg_calloc(
     sstate->nmbs,sizeof(*dstate->mb_modes));
    dstate->coded_fragis=(ptrdiff_t *)_ogg_malloc(
     sstate->nfrags*sizeof(*dstate->coded_fragis));
    if(dstate->frags==NULL||dstate->frag_mvs==NULL||dstate->sb_maps==NULL||
     dstate->sb_flags==NULL||dstate->mb_maps==NULL||
     dstate->mb_modes==NULL||dstate->coded_fragis==NULL){
      _ogg_free(dstate->coded_fragis);
      _ogg_free(dstate->mb_modes);
      _ogg_free(dstate->mb_maps);
      _ogg_free(dstate->sb_flags);
      _ogg_free(dstate->sb_maps);
      _ogg_free(dstate->frag_mvs);
      _ogg_free(dstate->frags);
      _ogg_free(dst->dct_tokens);
      oc_huff_trees_clear(dst->huff_tables);
      oc_aligned_free(dst);
      return NULL;
    }
    memcpy(dstate->frags,sstate->frags,
     sstate->nfrags*sizeof(*dstate->frags));
    memcpy(dstate->frag_mvs,sstate->frag_mvs,
     sstate->nfrags*sizeof(*dstate->frag_mvs));
    memcpy(dstate->sb_maps,sstate->sb_maps,
     sstate->nsbs*sizeof(*dstate->sb_maps));
    memcpy(dstate->sb_flags,sstate->sb_flags,
     sstate->nsbs*sizeof(*dstate->sb_flags));
    memcpy(dstate->mb_maps,sstate->mb_maps,
     sstate->nmbs*sizeof(*dstate->mb_maps));
    memcpy(dstate->mb_modes,sstate->mb_modes,
     sstate->nmbs*sizeof(*dstate->mb_modes));
    memcpy(dstate->coded_fragis,sstate->coded_fragis,
     sstate->nfrags*sizeof(*dstate->coded_fragis));
  }
  /*Share the reference images read-only via the reference-counted store.
    If the source has never been attached (a plain, never-forked decoder),
     adopt its buffers into a fresh store without copying any pixels.*/
  if(_src->ref_store==NULL){
    if(oc_dec_ref_store_attach((oc_dec_ctx *)_src)<0){
      _ogg_free(dst->state.coded_fragis);
      _ogg_free(dst->state.mb_modes);
      _ogg_free(dst->state.mb_maps);
      _ogg_free(dst->state.sb_flags);
      _ogg_free(dst->state.sb_maps);
      _ogg_free(dst->state.frag_mvs);
      _ogg_free(dst->state.frags);
      _ogg_free(dst->dct_tokens);
      oc_huff_trees_clear(dst->huff_tables);
      oc_aligned_free(dst);
      return NULL;
    }
  }
  store=_src->ref_store;
  store->nrefs++;
  dst->ref_store=store;
  dst->state.frag_buf_offs=store->frag_buf_offs;
  /*The state's ownership handle stays NULL while a store owns the pixel
     block; the store descriptor above keeps the real allocation handle.*/
  dst->state.ref_frame_handle=NULL;
  {
    int rfi;
    for(rfi=0;rfi<3;rfi++){
      memcpy(dst->state.ref_frame_bufs[rfi],store->ref_frame_bufs[rfi],
       sizeof(dst->state.ref_frame_bufs[rfi]));
    }
  }
  /*The cached data pointers resolve into the shared block in both
     contexts, so th_decode_ycbcr_out() returns identical plane addresses
     until one of the branches advances and detaches.*/
  {
    int i;
    for(i=0;i<6;i++){
      if(dst->state.ref_frame_idx[i]>=0){
        dst->state.ref_frame_data[i]=
         dst->state.ref_frame_bufs[dst->state.ref_frame_idx[i]][0].data;
      }
    }
  }
  /*Post-processing is disabled on a forkable context, so these work buffers
     are not in use; start without any.
    pp_frame_buf, however, is also the image returned by th_decode_ycbcr_out()
     at post-processing level 0, and was copied from the source above.
    Leave it intact so that the fork immediately exposes the same plane data
     addresses and pixels as the source.*/
  dst->pp_frame_data=NULL;
  dst->dc_qis=NULL;
  dst->variances=NULL;
  return dst;
}
