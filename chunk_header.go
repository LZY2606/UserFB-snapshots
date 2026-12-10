//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import (
	"encoding/binary"
	"fmt"
	"io"
)

type chunkBasicHeader struct {
	fmt           byte
	chunkStreamID int /* [2, 65599] */
}

func decodeChunkBasicHeader(r *ChunkStreamerReader, bh *chunkBasicHeader) error {
	b0, err := r.readByte()
	if err != nil {
		return err
	}

	fmtTy := (b0 & 0xc0) >> 6 // 0b11000000 >> 6
	csID := int(b0 & 0x3f)    // 0b00111111

	switch csID {
	case 0:
		b1, err := r.readByte()
		if err != nil {
			return err
		}
		csID = int(b1) + 64

	case 1:
		var b [2]byte
		if err := r.readFull(b[:]); err != nil {
			return err
		}
		csID = int(b[1])*256 + int(b[0]) + 64
	}

	bh.fmt = fmtTy
	bh.chunkStreamID = csID

	return nil
}

func encodeChunkBasicHeader(w io.Writer, mh *chunkBasicHeader) error {
	var buf [3]byte
	buf[0] = byte(mh.fmt&0x03) << 6

	switch {
	case mh.chunkStreamID >= 2 && mh.chunkStreamID <= 63:
		buf[0] |= byte(mh.chunkStreamID & 0x3f)
		_, err := w.Write(buf[:1])
		return err

	case mh.chunkStreamID >= 64 && mh.chunkStreamID <= 319:
		buf[0] |= 0
		buf[1] = byte(mh.chunkStreamID - 64)
		_, err := w.Write(buf[:2])
		return err

	case mh.chunkStreamID >= 320 && mh.chunkStreamID <= 65599:
		buf[0] |= 1
		buf[1] = byte(int(mh.chunkStreamID-64) % 256)
		buf[2] = byte(int(mh.chunkStreamID-64) / 256)
		_, err := w.Write(buf[:])
		return err

	default:
		return fmt.Errorf("Chunk stream id is out of range: %d must be in range [2, 65599]", mh.chunkStreamID)
	}
}

type chunkMessageHeader struct {
	timestamp       uint32 // fmt = 0
	timestampDelta  uint32 // fmt = 1 | 2
	messageLength   uint32 // fmt = 0 | 1
	messageTypeID   byte   // fmt = 0 | 1
	messageStreamID uint32 // fmt = 0

	// Extended timestamp state. The marker 0xFFFFFF in the 24-bit field means
	// the real value follows in a 32-bit extended timestamp field. Type 3
	// chunks carry that field too when the previous chunk on the same stream
	// used it (RTMP spec 5.3.1.3).
	hasExtendedTimestamp bool
	extendedTimestamp    uint32
}

// decodeChunkMessageHeader parses the message header of a chunk. prevExt is
// the extended-timestamp flag of the preceding chunk on the same chunk
// stream, which decides whether a type 3 chunk has an extended timestamp
// field. The flag effective for this chunk is written back into
// mh.hasExtendedTimestamp.
func decodeChunkMessageHeader(r *ChunkStreamerReader, fmtType byte, prevExt bool, mh *chunkMessageHeader) error {
	*mh = chunkMessageHeader{}

	var b [11]byte
	switch fmtType {
	case 0:
		if err := r.readFull(b[:11]); err != nil {
			return err
		}

		mh.timestamp = uint32(b[0])<<16 | uint32(b[1])<<8 | uint32(b[2])
		mh.messageLength = uint32(b[3])<<16 | uint32(b[4])<<8 | uint32(b[5])
		mh.messageTypeID = b[6]
		mh.messageStreamID = binary.LittleEndian.Uint32(b[7:11])

		if mh.timestamp == 0xffffff {
			var ext [4]byte
			if err := r.readFull(ext[:]); err != nil {
				return err
			}
			mh.hasExtendedTimestamp = true
			mh.extendedTimestamp = binary.BigEndian.Uint32(ext[:])
			mh.timestamp = mh.extendedTimestamp
		}

	case 1:
		if err := r.readFull(b[:7]); err != nil {
			return err
		}

		mh.timestampDelta = uint32(b[0])<<16 | uint32(b[1])<<8 | uint32(b[2])
		mh.messageLength = uint32(b[3])<<16 | uint32(b[4])<<8 | uint32(b[5])
		mh.messageTypeID = b[6]

		if mh.timestampDelta == 0xffffff {
			var ext [4]byte
			if err := r.readFull(ext[:]); err != nil {
				return err
			}
			mh.hasExtendedTimestamp = true
			mh.extendedTimestamp = binary.BigEndian.Uint32(ext[:])
			mh.timestampDelta = mh.extendedTimestamp
		}

	case 2:
		if err := r.readFull(b[:3]); err != nil {
			return err
		}

		mh.timestampDelta = uint32(b[0])<<16 | uint32(b[1])<<8 | uint32(b[2])

		if mh.timestampDelta == 0xffffff {
			var ext [4]byte
			if err := r.readFull(ext[:]); err != nil {
				return err
			}
			mh.hasExtendedTimestamp = true
			mh.extendedTimestamp = binary.BigEndian.Uint32(ext[:])
			mh.timestampDelta = mh.extendedTimestamp
		}

	case 3:
		// A type 3 chunk has no message header fields, but it still has an
		// extended timestamp field when the previous chunk on this stream had
		// one. The value is informational (state is continued), it only has
		// to be consumed to keep the stream in sync.
		if prevExt {
			var ext [4]byte
			if err := r.readFull(ext[:]); err != nil {
				return err
			}
			mh.hasExtendedTimestamp = true
			mh.extendedTimestamp = binary.BigEndian.Uint32(ext[:])
		}

	default:
		return fmt.Errorf("unexpected chunk format type: %d", fmtType)
	}

	return nil
}

func encodeChunkMessageHeader(w io.Writer, fmtType byte, mh *chunkMessageHeader) error {
	var buf [15]byte

	switch fmtType {
	case 0:
		buflen := 11
		ts := mh.timestamp
		ext := false
		if ts >= 0xffffff {
			ts = 0xffffff
			ext = true
			buflen += 4
		}

		buf[0] = byte(ts >> 16)
		buf[1] = byte(ts >> 8)
		buf[2] = byte(ts)
		buf[3] = byte(mh.messageLength >> 16)
		buf[4] = byte(mh.messageLength >> 8)
		buf[5] = byte(mh.messageLength)
		buf[6] = mh.messageTypeID
		binary.LittleEndian.PutUint32(buf[7:11], mh.messageStreamID)

		if ext {
			binary.BigEndian.PutUint32(buf[11:], mh.timestamp)
		}

		_, err := w.Write(buf[:buflen])
		return err

	case 1:
		buflen := 7
		td := mh.timestampDelta
		ext := false
		if td >= 0xffffff {
			td = 0xffffff
			ext = true
			buflen += 4
		}

		buf[0] = byte(td >> 16)
		buf[1] = byte(td >> 8)
		buf[2] = byte(td)
		buf[3] = byte(mh.messageLength >> 16)
		buf[4] = byte(mh.messageLength >> 8)
		buf[5] = byte(mh.messageLength)
		buf[6] = mh.messageTypeID

		if ext {
			binary.BigEndian.PutUint32(buf[7:], mh.timestampDelta)
		}

		_, err := w.Write(buf[:buflen])
		return err

	case 2:
		buflen := 3
		td := mh.timestampDelta
		ext := false
		if td >= 0xffffff {
			td = 0xffffff
			ext = true
			buflen += 4
		}

		buf[0] = byte(td >> 16)
		buf[1] = byte(td >> 8)
		buf[2] = byte(td)

		if ext {
			binary.BigEndian.PutUint32(buf[3:], mh.timestampDelta)
		}

		_, err := w.Write(buf[:buflen])
		return err

	case 3:
		if mh.hasExtendedTimestamp {
			binary.BigEndian.PutUint32(buf[:4], mh.extendedTimestamp)
			_, err := w.Write(buf[:4])
			return err
		}
		return nil

	default:
		return fmt.Errorf("unexpected chunk format type: %d", fmtType)
	}
}
