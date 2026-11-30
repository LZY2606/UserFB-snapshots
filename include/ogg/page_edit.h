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

 function: in-memory, fixed-length rewriting of packet bodies inside a
           complete, valid Ogg physical bitstream image

 ********************************************************************/

#ifndef _OGG_PAGE_EDIT_H
#define _OGG_PAGE_EDIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ogg_packet_edit describes one fixed-length replacement of a packet
   body inside the Ogg image passed to ogg_rewrite_packets().

   serial       : serial number of the logical stream holding the packet
   packet_index : packet number within that logical stream, counted from
                  zero at the BOS packet and advanced at every lacing
                  end point (zero-length packets and packets whose body
                  length is an exact multiple of 255 are counted too)
   before       : expected current packet body; must not overlap the
                  Ogg image. May be NULL when length is zero.
   after        : new packet body of the same length; must not overlap
                  the Ogg image. May be NULL when length is zero.
   length       : byte length of before/after and of the target packet */
typedef struct {
  uint32_t serial;
  uint64_t packet_index;
  const unsigned char *before;
  const unsigned char *after;
  size_t length;
} ogg_packet_edit;

/* ogg_rewrite_packets rewrites packet bodies directly inside the
   caller-owned Ogg image bytes[0..length-1]. Page boundaries, page
   numbers, granule positions, lacing values and BOS/EOS flags are
   preserved byte for byte; only the touched page bodies and the CRC
   fields of pages carrying edits change. Each modified page is
   checksummed exactly once with the standard Ogg page CRC.

   The image must contain one or more complete logical streams, each
   running from a BOS page to an EOS page with page numbers consecutive
   from zero. Every input page is CRC-validated before anything is
   written. With count == 0 the call only validates the image.

   Returns 0 on success. Returns -1 and leaves the whole buffer
   untouched (including when the failing descriptor is the last one in
   the list) on any validation failure: mismatched before/length,
   missing or duplicated target packet, incomplete stream state, bad
   input page CRC, or descriptors overlapping the image. */
extern int ogg_rewrite_packets(unsigned char *bytes, size_t length,
                               const ogg_packet_edit *edits, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* _OGG_PAGE_EDIT_H */
