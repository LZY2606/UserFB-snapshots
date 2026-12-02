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
 *
 * $Id: layer3.h,v 1.10 2004/01/23 09:41:32 rob Exp $
 */

# ifndef LIBMAD_LAYER3_H
# define LIBMAD_LAYER3_H

# include "stream.h"
# include "frame.h"

int mad_layer_III(struct mad_stream *, struct mad_frame *);

/*
 * Decode the Layer III payload of one RFC 5219 ADU.  The stream is
 * positioned at the first byte after the ADU descriptor; the header has
 * been decoded and stream->ptr points at the side information.
 * descriptor_begin is the main_data_begin value carried by the ADU
 * descriptor; body/body_len is the ADU main-data boundary and holds
 * every byte the decoder needs, so no compressed reservoir has to be
 * supplied by the caller.
 */
int mad_layer_III_adu(struct mad_stream *, struct mad_frame *,
		      unsigned int descriptor_begin,
		      unsigned char const *body, unsigned int body_len);

# endif
