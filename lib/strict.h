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

/* Strict packet synthesis diagnostics.  A control block is attached to
   vorbis_block.internal only while vorbis_synthesis_strict() drives the
   production floor/residue decoding paths; normal synthesis leaves it
   NULL so the legacy tolerant behavior is unchanged. */

#ifndef _V_STRICT_H_
#define _V_STRICT_H_

#include "vorbis/codec.h"

typedef struct vorbis_block_strict {
  vorbis_packet_error error;
  int                 failed;

  /* context for the decode in progress */
  vorbis_packet_stage stage;     /* FLOOR or RESIDUE */
  int                 channel;   /* current channel, -1 when not applicable */
  int                 submap;    /* current submap, -1 when not applicable */
  int                 residue2;  /* nonzero while a type 2 residue interleaves */

  /* original channel index for each slot in the active residue bundle;
     used to report real channel numbers from the compacted bundle */
  int                *chmap;
  int                 chmap_n;
} vorbis_block_strict;

/* accessor used by the floor/residue backends; returns NULL for the
   legacy tolerant entry points */
extern vorbis_block_strict *_vorbis_block_strict(vorbis_block *vb);

/* record the first failure only; the bit position is captured by the
   caller before the failing operation so fast lookup pre-reads never
   leak into the reported offset */
extern void _vorbis_strict_fail(vorbis_block_strict *st,
                                vorbis_packet_stage stage,int channel,
                                int submap,long bit_offset);

/* snapshot the current read position relative to the packet start;
   NULL ptr means an earlier read already overflowed the bitpacker, in
   which case the position is clamped to the packet end */
extern long _vorbis_strict_bitpos(const oggpack_buffer *opb);

#endif
