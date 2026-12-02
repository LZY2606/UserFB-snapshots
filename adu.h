/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

# ifndef LIBMAD_ADU_H
# define LIBMAD_ADU_H

/*
 * NAME:	struct mad_adu_packer
 * DESCRIPTION:
 *	A streaming packetizer that repacketizes a continuous stream of
 *	ordinary MPEG-1/2 Layer III frames (no ID3/APE tags, starting at
 *	the first complete frame) into Audio Data Units as defined by
 *	section 4.1 of RFC 5219.  The RTP transport layer described in
 *	that RFC is not implemented here.
 *
 *	An ADU consists of:
 *
 *	  - the two-byte ADU descriptor: a one-bit must-be-zero field,
 *	    the nine-bit main_data_begin value and six reserved zero bits,
 *	  - the frame header, the optional CRC word and the side
 *	    information, copied byte-for-byte from the corresponding
 *	    physical frame,
 *	  - the reorganized main data for this frame's audio data unit,
 *	    taken from the continuous main-data slot axis formed by
 *	    stripping the header/CRC/side-information prefix from every
 *	    physical frame.
 *
 *	The packer keeps only the frames not yet delivered, a bounded
 *	main-data history and a finite parse buffer; its memory use does
 *	not grow with the length of the recording.
 */

struct mad_adu_packer;

/*
 * NAME:	ADU packer callback
 * DESCRIPTION:
 *	Called once for every complete ADU, in frame order.  The buffer
 *	is valid only for the duration of the call and must not be
 *	freed by the callback.  A non-zero return value permanently
 *	terminates the packer instance; the callback is never invoked
 *	again for it.
 */
typedef int (*mad_adu_emit_func)(void *user,
				 unsigned char const *adu,
				 unsigned long length);

/*
 * NAME:	mad_adu_packer_new()
 * DESCRIPTION:
 *	Allocate and initialize a packer.  Returns a null pointer when
 *	memory cannot be allocated.
 */
struct mad_adu_packer *mad_adu_packer_new(mad_adu_emit_func emit,
					 void *user);

/*
 * NAME:	mad_adu_packer_feed()
 * DESCRIPTION:
 *	Feed an arbitrary fragment of the continuous MPEG Layer III
 *	byte stream.  Zero-length fragments do not advance the stream.
 *	As soon as the frame following a frame whose ADU is fully
 *	determined has been seen, the earlier ADU is delivered through
 *	the emit callback.  Returns 0 on success and -1 on failure
 *	(invalid input, allocation failure or a non-zero callback
 *	result); after a failure the instance is permanently stopped.
 */
int mad_adu_packer_feed(struct mad_adu_packer *,
			unsigned char const *, unsigned long);

/*
 * NAME:	mad_adu_packer_finish()
 * DESCRIPTION:
 *	Signal the end of the input stream.  The final ADU is delivered
 *	at this point.  An empty stream finishes successfully without
 *	any callback.  A truncated or otherwise invalid tail fails.
 *	Repeated calls are idempotent and never deliver data twice.
 *	Returns 0 on success and -1 on failure.
 */
int mad_adu_packer_finish(struct mad_adu_packer *);

/*
 * NAME:	mad_adu_packer_free()
 * DESCRIPTION:
 *	Release all resources held by a packer.  A null pointer is
 *	ignored.
 */
void mad_adu_packer_free(struct mad_adu_packer *);

# endif
