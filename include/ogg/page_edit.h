/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE Ogg CONTAINER SOURCE CODE.              *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 ********************************************************************

 function: in-place packet body editing for an existing Ogg image

 ********************************************************************/
#ifndef _OGG_PAGE_EDIT_H
#define _OGG_PAGE_EDIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One same-length packet body replacement.
 *
 * serial is the logical stream serial number.  packet_index is zero based
 * within that logical stream and advances at every lacing value below 255
 * (so zero-length packets and packets whose length is an exact multiple of
 * 255 are numbered normally).
 *
 * before and after must not overlap bytes.  For a zero-length replacement
 * either pointer may be NULL.
 */
typedef struct {
  uint32_t serial;
  uint64_t packet_index;
  const unsigned char *before;
  const unsigned char *after;
  size_t length;
} ogg_packet_edit;

/* Rewrite packet bodies in place in a complete, multiplexed Ogg physical
 * stream image.
 *
 * bytes/length describe the whole image, from the first BOS page through
 * the final EOS page.  Page framing, page numbers, granule positions,
 * lacing values and BOS/EOS flags are left untouched: only the bytes of the
 * targeted packet bodies and the CRC fields of the pages carrying them are
 * written.
 *
 * Every edit is validated against the current image before anything is
 * written.  The function returns 0 on success and -1 on any failure; on
 * failure the whole byte image is left exactly as it was.  A count of zero
 * validates the stream without modifying anything.
 */
extern int ogg_rewrite_packets(unsigned char *bytes, size_t length,
                               const ogg_packet_edit *edits, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* _OGG_PAGE_EDIT_H */
