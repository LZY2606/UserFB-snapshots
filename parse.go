// Copyright 2016 Albert Nigmatzianov. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package id3v2

import (
	"errors"
	"fmt"
	"io"
)

const frameHeaderSize = 10

var ErrUnsupportedVersion = errors.New("unsupported version of ID3 tag")
var errBlankFrame = errors.New("id or size of frame are blank")

// ErrBodyOverflow is returned when a frame has greater size than the remaining tag size
var ErrBodyOverflow = errors.New("frame went over tag area")

// ID3v2.4 frame header flags.
const (
	// frameFlagDataLengthIndicator is set when the first four frame body
	// bytes are a synchsafe data length indicator.
	frameFlagDataLengthIndicator = 0x01
	// frameFlagUnsynchronisation is set when the frame body uses
	// unsynchronisation (0xFF 0x00 escaping).
	frameFlagUnsynchronisation = 0x02
)

type frameHeader struct {
	ID       string
	BodySize int64

	// Unsync reports frame-level unsynchronisation (ID3v2.4 only).
	Unsync bool
	// DataLengthIndicator reports that the frame body starts with a
	// four-byte synchsafe data length indicator, which has to be skipped
	// before parsing the actual body.
	DataLengthIndicator bool
}

// parse finds ID3v2 tag in rd and parses it to tag considering opts.
// If rd is smaller than expected, it returns ErrSmallHeaderSize.
func (tag *Tag) parse(rd io.Reader, opts Options) error {
	if rd == nil {
		return errors.New("rd is nil")
	}

	header, err := parseHeader(rd)
	if err == errNoTag || err == io.EOF {
		tag.init(rd, 0, 4)
		return nil
	}
	if err != nil {
		// Wrap with %w so errors.Is keeps recognizing exported errors such
		// as ErrInvalidSizeFormat.
		return fmt.Errorf("error by parsing tag header: %w", err)
	}
	if header.Version < 3 {
		return ErrUnsupportedVersion
	}

	tag.init(rd, tagHeaderSize+header.FramesSize, header.Version)
	if !opts.Parse {
		return nil
	}

	// Bound every read to the declared frames area first, so no frame can
	// consume bytes of the audio part (or beyond the upload), regardless
	// of the flags below.
	areaLimit := getLimitedReader(rd, header.FramesSize, false)
	defer putLimitedReader(areaLimit)
	area := io.Reader(areaLimit)

	// Tag-level unsynchronisation only exists in ID3v2.3. ID3v2.4 moved
	// unsynchronisation to frame level (frame flag 0x02), so a v2.4 tag
	// with the old flag set is parsed as ordinary frame-level data.
	tagUnsync := header.Unsync && header.Version == 3
	if tagUnsync {
		area = &tagUnsynchronisedReader{r: area}
	}

	// A buffered reader makes every frame header read work even when the
	// underlying reader delivers just one byte at a time, like a socket
	// receiving an upload in tiny pieces.
	areaBR := getBufReader(area)
	defer putBufReader(areaBR)

	framesSize := header.FramesSize
	if header.ExtendedHeader {
		extSize, err := parseExtendedHeader(areaBR, header.Version, framesSize)
		if err != nil {
			return mapStructureError(err)
		}
		framesSize -= extSize
	}

	return tag.parseFrames(areaBR, framesSize, opts)
}

func (tag *Tag) init(rd io.Reader, originalSize int64, version byte) {
	tag.DeleteAllFrames()

	tag.reader = rd
	tag.originalSize = originalSize
	tag.version = version
	tag.setDefaultEncodingBasedOnVersion(version)
}

// mapStructureError turns an unexpected EOF while reading declared tag
// structures into io.ErrUnexpectedEOF and leaves every other error intact.
func mapStructureError(err error) error {
	if err == io.EOF || err == io.ErrUnexpectedEOF {
		return io.ErrUnexpectedEOF
	}
	return err
}

func (tag *Tag) parseFrames(rd io.Reader, framesSize int64, opts Options) error {
	parseableIDs := tag.makeIDsFromDescriptions(opts.ParseFrames)
	isParseFramesProvided := len(opts.ParseFrames) > 0

	synchSafe := tag.Version() == 4

	br := getBufReader(nil)
	defer putBufReader(br)

	buf := getByteSlice(32 * 1024)
	defer putByteSlice(buf)

	for framesSize > 0 {
		header, err := parseFrameHeader(buf, rd, synchSafe, framesSize)
		if err == errBlankFrame || err == ErrInvalidSizeFormat {
			// Padding or data that cannot start a frame. Drain the rest of
			// the declared area: the outer wire-level limit turns a
			// truncated upload into io.ErrUnexpectedEOF there.
			return skipReaderBuf(rd, buf)
		}
		if err == io.ErrUnexpectedEOF {
			// The source ended while declared tag bytes were missing.
			return io.ErrUnexpectedEOF
		}
		if err == io.EOF {
			// The declared frames area ended cleanly.
			return nil
		}
		if err != nil {
			return err
		}
		id, bodySize := header.ID, header.BodySize

		framesSize -= frameHeaderSize + bodySize
		if framesSize < 0 {
			return ErrBodyOverflow
		}

		bodyRd := getLimitedReader(rd, bodySize, header.Unsync)

		if isParseFramesProvided && !parseableIDs[id] {
			err := skipReaderBuf(bodyRd, buf)
			putLimitedReader(bodyRd)
			if err != nil {
				return mapStructureError(err)
			}
			continue
		}

		br.ResetBody(bodyRd, bodySize)
		if header.DataLengthIndicator {
			// The first four body bytes are a synchsafe data length
			// indicator and are not part of the frame content.
			br.Discard(4)
		}

		frame, err := parseFrameBody(id, br, tag.version)
		putLimitedReader(bodyRd)
		if err != nil && err != io.EOF {
			return mapStructureError(err)
		}
		if br.Err() != nil && br.Err() != io.EOF {
			return mapStructureError(br.Err())
		}

		tag.AddFrame(id, frame)

		if isParseFramesProvided && !mustFrameBeInSequence(id) {
			delete(parseableIDs, id)

			// If it was last ID in parseIDs, we don't need to parse
			// other frames, so end the parsing.
			if len(parseableIDs) == 0 {
				break
			}
		}
	}

	return nil
}

func (tag *Tag) makeIDsFromDescriptions(parseFrames []string) map[string]bool {
	ids := make(map[string]bool, len(parseFrames))

	for _, description := range parseFrames {
		ids[tag.CommonID(description)] = true
	}

	return ids
}

// parseFrameHeader reads and decodes one frame header. remaining is the
// number of bytes still declared as part of the frames area; it is used to
// tolerate v2.4 tags whose frame sizes were written with the old, plain
// ID3v2.3 size encoding.
func parseFrameHeader(buf []byte, rd io.Reader, synchSafe bool, remaining int64) (frameHeader, error) {
	var header frameHeader

	if len(buf) < frameHeaderSize {
		return header, errors.New("parseFrameHeader: buf is smaller than frame header size")
	}

	fhBuf := buf[:frameHeaderSize]
	if _, err := io.ReadFull(rd, fhBuf); err != nil {
		// A plain io.EOF means a bounded reader reached its limit cleanly;
		// io.ErrUnexpectedEOF means the underlying data ended too early.
		// Callers distinguish the two.
		return header, err
	}

	id := string(fhBuf[:4])
	bodySize, err := parseFrameSize(fhBuf[4:8], synchSafe, remaining)
	if err != nil {
		return header, err
	}

	if id == "\x00\x00\x00\x00" || bodySize == 0 {
		return header, errBlankFrame
	}

	header.ID = id
	header.BodySize = bodySize
	if synchSafe {
		header.Unsync = fhBuf[9]&frameFlagUnsynchronisation != 0
		header.DataLengthIndicator = fhBuf[9]&frameFlagDataLengthIndicator != 0
	}
	return header, nil
}

// parseFrameSize decodes a frame size field. In ID3v2.4 the size is
// synchsafe, but tags written by older software sometimes keep the plain
// ID3v2.3 encoding. A plain size is accepted only when the whole frame
// still fits into the declared frames area, so corrupt padding can never
// make the parser read past the tag.
func parseFrameSize(data []byte, synchSafe bool, remaining int64) (int64, error) {
	if !synchSafe {
		return parseSize(data, false)
	}

	size, err := parseSize(data, true)
	if err == nil {
		return size, nil
	}

	var plain int64
	for _, b := range data {
		plain = (plain << 8) | int64(b)
	}
	if plain >= 0 && frameHeaderSize+plain <= remaining {
		return plain, nil
	}
	return 0, err
}

// skipReaderBuf just reads rd until io.EOF.
func skipReaderBuf(rd io.Reader, buf []byte) error {
	for {
		_, err := rd.Read(buf)
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
	}
	return nil
}

func parseFrameBody(id string, br *bufReader, version byte) (Framer, error) {
	if id[0] == 'T' && id != "TXXX" {
		return parseTextFrame(br)
	}

	if parseFunc, exists := parsers[id]; exists {
		return parseFunc(br, version)
	}

	return parseUnknownFrame(br)
}
