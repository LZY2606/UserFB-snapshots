// mpa, an MPEG-1 Audio library
// Copyright (C) 2014 KORÁNDI Zoltán <korandi.z@gmail.com>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License, version 3 as
// published by the Free Software Foundation.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// Please note that, being hungarian, my last name comes before my first
// name. That's why it's in all caps, and not because I like to shout my
// name. So please don't start your emails with "Hi Korandi" or "Dear Mr.
// Zoltan", because it annoys the hell out of me. Thanks.

package mpa

import (
	"errors"
	"fmt"
)

// ErrUnsupportedCRC is returned by Decoder.DecodeFrame when Decoder.CheckCRC
// is enabled and the current frame is protected (its protection_bit is 0)
// but its protection range is not verified by this build:
//
//   - Layer III frames, whose CRC protection covers the side information and
//     part of the main data in a way that is tied to the reservoir, and
//   - free-format frames (bitrate_index == 0), whose frame length and
//     protected syntax cannot be determined without guessing.
//
// Unprotected frames (protection_bit == 1) are always decoded through the
// regular path, even with CheckCRC enabled.
var ErrUnsupportedCRC = errors.New("mpa: CRC verification is only supported for protected, non-free Layer I and Layer II frames")

// A CRCError is returned by Decoder.DecodeFrame when CheckCRC is enabled and
// the CRC stored in a protected Layer I or Layer II frame does not match the
// CRC computed over the protected fields of that frame.
//
// The error is only reported after the whole frame has been read, so the
// decoder is positioned at the beginning of the next frame. The rejected
// frame has not been fed to the synthesis filterbank, and the next
// DecodeFrame call continues with the following frame.
type CRCError struct {
	// Stored is the CRC value read from the frame's crc_check field.
	Stored uint16

	// Computed is the CRC value calculated over the protected fields.
	Computed uint16
}

// Error implements the error interface.
func (e *CRCError) Error() string {
	return fmt.Sprintf("mpa: CRC mismatch in frame: stored 0x%04x, computed 0x%04x", e.Stored, e.Computed)
}

// crc16 is the CRC-16 check used by the crc_check field of MPEG-1 Audio
// frames (ISO/IEC 11172-3): initial value 0xffff, polynomial 0x8005, bits
// processed MSB-first, and no final XOR.
//
// The covered bit sequence is the last 16 bits of the frame header (header
// bytes 2 and 3), followed by the protected audio syntax fields in stream
// order. The crc_check field itself is never fed to the accumulator.
type crc16 struct {
	value uint16
}

// newCRC16 returns a freshly initialized CRC accumulator.
func newCRC16() *crc16 {
	return &crc16{value: 0xffff}
}

// writeBits feeds n bits of v into the CRC, most significant bit first.
// n must be between 1 and 16.
func (c *crc16) writeBits(v, n int) {
	for i := n - 1; i >= 0; i-- {
		bit := uint16(v>>uint(i)) & 1
		c.value ^= bit << 15
		if c.value&0x8000 != 0 {
			c.value = (c.value << 1) ^ 0x8005
		} else {
			c.value <<= 1
		}
	}
}
