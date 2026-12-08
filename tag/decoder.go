//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package tag

import (
	"encoding/binary"
	"fmt"
	"io"
)

func DecodeFlvTag(r io.Reader, flvTag *FlvTag) error {
	_, err := DecodeFlvTagWithDataSize(r, flvTag)
	return err
}

// DecodeFlvTagWithDataSize decodes a FLV tag like DecodeFlvTag and
// additionally returns the declared size of the tag payload (DataSize).
//
// The tag header is always read completely (11 bytes); a stream which
// ends after only a part of the header is reported as
// io.ErrUnexpectedEOF instead of io.EOF.
//
// When decoding the tag body fails after the header was read, the rest
// of the declared payload is discarded before returning, so the stream
// stays positioned at the next tag and decoding can continue.
func DecodeFlvTagWithDataSize(r io.Reader, flvTag *FlvTag) (uint32, error) {
	buf := make([]byte, 11)
	if _, err := io.ReadAtLeast(r, buf[:1], 1); err != nil {
		return 0, err
	}
	if _, err := io.ReadFull(r, buf[1:]); err != nil {
		if err == io.EOF {
			// The first byte of the header was already read, thus the
			// stream is truncated in the middle of a tag header.
			err = io.ErrUnexpectedEOF
		}
		return 0, err
	}

	tagType := TagType(buf[0])

	dataSize := uint32(buf[1])<<16 | uint32(buf[2])<<8 | uint32(buf[3]) // 24bits

	timestamp := uint32(buf[4])<<16 | uint32(buf[5])<<8 | uint32(buf[6]) // lower 24bits
	timestamp |= uint32(buf[7]) << 24                                    // upper  8bits

	streamID := uint32(buf[8])<<16 | uint32(buf[9])<<8 | uint32(buf[10]) // 24bits

	*flvTag = FlvTag{
		TagType:   tagType,
		Timestamp: timestamp,
		StreamID:  streamID,
	}

	lr := &limitedReader{r: r, n: int64(dataSize)}

	var err error
	switch tagType {
	case TagTypeAudio:
		var v AudioData
		if err = DecodeAudioData(lr, &v); err != nil {
			err = fmt.Errorf("failed to decode audio data: %w", err)
			break
		}
		flvTag.Data = &v

	case TagTypeVideo:
		var v VideoData
		if err = DecodeVideoData(lr, &v); err != nil {
			err = fmt.Errorf("failed to decode video data: %w", err)
			break
		}
		flvTag.Data = &v

	case TagTypeScriptData:
		var v ScriptData
		if err = DecodeScriptData(lr, &v); err != nil {
			err = fmt.Errorf("failed to decode script data: %w", err)
			break
		}
		flvTag.Data = &v

	default:
		err = fmt.Errorf("unsupported tag type: %+v", tagType)
	}

	if err != nil {
		_, _ = io.Copy(io.Discard, lr) // TODO: wrap an error?
		return dataSize, err
	}

	return dataSize, nil
}

// limitedReader reads at most n bytes from the underlying reader. Unlike
// io.LimitReader, it reports io.ErrUnexpectedEOF when the underlying
// stream ends before the limit is reached, so that a truncated stream
// cannot be mistaken for a cleanly terminated one.
type limitedReader struct {
	r io.Reader
	n int64
}

func (l *limitedReader) Read(p []byte) (int, error) {
	if l.n <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > l.n {
		p = p[:l.n]
	}
	n, err := l.r.Read(p)
	l.n -= int64(n)
	if err == io.EOF && l.n > 0 {
		err = io.ErrUnexpectedEOF
	}
	return n, err
}

func DecodeAudioData(r io.Reader, audioData *AudioData) error {
	buf := make([]byte, 1)
	if _, err := io.ReadAtLeast(r, buf, 1); err != nil {
		return err
	}

	soundFormat := SoundFormat(buf[0] & 0xf0 >> 4) // 0b11110000
	soundRate := SoundRate(buf[0] & 0x0c >> 2)     // 0b00001100
	soundSize := SoundSize(buf[0] & 0x02 >> 1)     // 0b00000010
	soundType := SoundType(buf[0] & 0x01)          // 0b00000001

	*audioData = AudioData{
		SoundFormat: soundFormat,
		SoundRate:   soundRate,
		SoundSize:   soundSize,
		SoundType:   soundType,
	}

	if soundFormat == SoundFormatAAC {
		var aacAudioData AACAudioData
		if err := DecodeAACAudioData(r, &aacAudioData); err != nil {
			return wrapEOF(err)
		}

		audioData.AACPacketType = aacAudioData.AACPacketType
		audioData.Data = aacAudioData.Data
	} else {
		audioData.Data = r
	}

	return nil
}

func DecodeAACAudioData(r io.Reader, aacAudioData *AACAudioData) error {
	buf := make([]byte, 1)
	if _, err := io.ReadAtLeast(r, buf, 1); err != nil {
		return err
	}

	aacPacketType := AACPacketType(buf[0])

	*aacAudioData = AACAudioData{
		AACPacketType: aacPacketType,
		Data:          r,
	}

	return nil
}

func DecodeVideoData(r io.Reader, videoData *VideoData) error {
	buf := make([]byte, 1)
	if _, err := io.ReadAtLeast(r, buf, 1); err != nil {
		return err
	}

	frameType := FrameType(buf[0] & 0xf0 >> 4) // 0b11110000
	codecID := CodecID(buf[0] & 0x0f)          // 0b00001111

	*videoData = VideoData{
		FrameType: frameType,
		CodecID:   codecID,
	}

	if codecID == CodecIDAVC {
		var avcVideoPacket AVCVideoPacket
		if err := DecodeAVCVideoPacket(r, &avcVideoPacket); err != nil {
			return wrapEOF(err)
		}
		videoData.AVCPacketType = avcVideoPacket.AVCPacketType
		videoData.CompositionTime = avcVideoPacket.CompositionTime
		videoData.Data = avcVideoPacket.Data
	} else {
		videoData.Data = r
	}

	return nil
}

func DecodeAVCVideoPacket(r io.Reader, avcVideoPacket *AVCVideoPacket) error {
	buf := make([]byte, 4)
	if _, err := io.ReadAtLeast(r, buf, 4); err != nil {
		return err
	}

	avcPacketType := AVCPacketType(buf[0])
	ctBin := make([]byte, 4)
	copy(ctBin[0:3], buf[1:4])
	compositionTime := int32(binary.BigEndian.Uint32(ctBin)) >> 8 // Signed Integer 24 bits. TODO: check

	*avcVideoPacket = AVCVideoPacket{
		AVCPacketType:   avcPacketType,
		CompositionTime: compositionTime,
		Data:            r,
	}

	return nil
}

func wrapEOF(err error) error {
	if err == io.EOF {
		return io.ErrUnexpectedEOF
	}
	return err
}
