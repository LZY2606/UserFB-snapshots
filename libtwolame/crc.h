/*
 *  TwoLAME: an optimized MPEG Audio Layer Two encoder
 *
 *  Copyright (C) 2001-2004 Michael Cheng
 *  Copyright (C) 2004-2018 The TwoLAME Project
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

#ifndef TWOLAME_CRC_H
#define TWOLAME_CRC_H

/* Compute the Layer II CRC-16 over the frame prefix starting at
 * bitstream[0] (4 byte header, 2 byte CRC placeholder, then the
 * bit-allocation / SCFSI bits described by bit_count).  Returns the CRC
 * value that belongs in bitstream[4..5]. */
unsigned int twolame_crc_compute(const unsigned char *bitstream, int bit_count);

void twolame_crc_writeheader(unsigned char *bitstream, int bit_count);

#endif


// vim:ts=4:sw=4:nowrap:
