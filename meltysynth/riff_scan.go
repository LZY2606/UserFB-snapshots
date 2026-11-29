package meltysynth

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
)

// riffChunk describes a chunk payload inside the file, in absolute byte
// offsets. Scanning never reads a chunk payload; it only reads chunk headers.
type riffChunk struct {
	id     string
	offset int64
	size   int64
}

// readFullAt reads exactly len(b) bytes at off. A short read is a failure,
// even when the source returns a nil error and leaves the rest of b zeroed.
func readFullAt(r io.ReaderAt, b []byte, off int64) error {
	n, err := r.ReadAt(b, off)
	if n == len(b) {
		return nil
	}
	if err != nil && !errors.Is(err, io.EOF) {
		return err
	}
	return io.ErrUnexpectedEOF
}

// scanChunks walks the chunks in [begin, end) without touching their payloads.
func scanChunks(r io.ReaderAt, begin int64, end int64) ([]riffChunk, error) {
	if begin < 0 || end < begin {
		return nil, errors.New("invalid chunk range")
	}
	var chunks []riffChunk
	pos := begin
	for pos < end {
		if end-pos < 8 {
			return nil, fmt.Errorf("truncated chunk header at offset %d", pos)
		}
		var header [8]byte
		if err := readFullAt(r, header[:], pos); err != nil {
			return nil, fmt.Errorf("failed to read chunk header at offset %d: %w", pos, err)
		}
		size := int64(binary.LittleEndian.Uint32(header[4:]))
		payload := pos + 8
		if size < 0 || size > end-payload {
			return nil, fmt.Errorf("chunk %q at offset %d overruns its container", string(header[0:4]), pos)
		}
		chunks = append(chunks, riffChunk{id: string(header[0:4]), offset: payload, size: size})
		pos = payload + size
		if size%2 != 0 {
			pos++
		}
		if pos > end {
			return nil, errors.New("chunk padding overruns its container")
		}
	}
	if pos != end {
		return nil, errors.New("chunk list does not end at its container boundary")
	}
	return chunks, nil
}

func scanListPayload(r io.ReaderAt, list riffChunk, expectedForm string) ([]riffChunk, error) {
	if list.id != "LIST" {
		return nil, fmt.Errorf("expected a list chunk, but found %q", list.id)
	}
	if list.size < 4 {
		return nil, errors.New("the list chunk is too short")
	}
	var form [4]byte
	if err := readFullAt(r, form[:], list.offset); err != nil {
		return nil, err
	}
	if string(form[:]) != expectedForm {
		return nil, fmt.Errorf(`the type of the list chunk must be %q, but was %q`, expectedForm, string(form[:]))
	}
	return scanChunks(r, list.offset+4, list.offset+list.size)
}

type soundFontLayout struct {
	info        riffChunk
	sdta        riffChunk
	pdta        riffChunk
	smpl        riffChunk
	sampleCount int64
}

func scanSoundFontLayout(r io.ReaderAt, size int64) (*soundFontLayout, error) {
	if r == nil {
		return nil, errors.New("the reader must not be nil")
	}
	if size <= 0 {
		return nil, errors.New("the size must be positive")
	}
	if size < 12 {
		return nil, errors.New("the file is too short to contain a soundfont")
	}

	var header [12]byte
	if err := readFullAt(r, header[:], 0); err != nil {
		return nil, err
	}
	if string(header[0:4]) != "RIFF" {
		return nil, errors.New("the riff chunk was not found")
	}
	riffSize := int64(binary.LittleEndian.Uint32(header[4:8]))
	if riffSize < 4 {
		return nil, errors.New("the riff chunk is too short")
	}
	riffEnd := int64(8) + riffSize
	if riffEnd > size {
		return nil, errors.New("the riff chunk extends beyond the end of the file")
	}
	if string(header[8:12]) != "sfbk" {
		return nil, fmt.Errorf(`the type of the riff chunk must be "sfbk", but was %q`, string(header[8:12]))
	}

	top, err := scanChunks(r, 12, riffEnd)
	if err != nil {
		return nil, err
	}
	if len(top) != 3 {
		return nil, fmt.Errorf("the soundfont must contain exactly 3 list chunks, but found %d", len(top))
	}
	forms := [3]string{"INFO", "sdta", "pdta"}
	for i := 0; i < 3; i++ {
		if top[i].id != "LIST" {
			return nil, fmt.Errorf("top level chunk %d must be a list chunk", i)
		}
		var form [4]byte
		if err := readFullAt(r, form[:], top[i].offset); err != nil {
			return nil, err
		}
		if string(form[:]) != forms[i] {
			return nil, fmt.Errorf("top level list %d must be %q, but was %q", i, forms[i], string(form[:]))
		}
	}
	layout := &soundFontLayout{info: top[0], sdta: top[1], pdta: top[2]}

	infoChildren, err := scanListPayload(r, layout.info, "INFO")
	if err != nil {
		return nil, err
	}
	for _, child := range infoChildren {
		if child.size > math.MaxInt32 {
			return nil, fmt.Errorf("the info chunk %q is too large", child.id)
		}
		switch child.id {
		case "ifil", "iver":
			if child.size != 4 {
				return nil, fmt.Errorf("the info chunk %q has an invalid size %d", child.id, child.size)
			}
		case "isng", "INAM", "irom", "ICRD", "IENG", "IPRD", "ICOP", "ICMT", "ISFT":
			// Fixed-length strings are read using the declared size.
		default:
			return nil, fmt.Errorf("the info list contains an unknown id %q", child.id)
		}
	}

	sdtaChildren, err := scanListPayload(r, layout.sdta, "sdta")
	if err != nil {
		return nil, err
	}
	foundSmpl := false
	for _, child := range sdtaChildren {
		switch child.id {
		case "smpl":
			if foundSmpl {
				return nil, errors.New("the sample data chunk appears more than once")
			}
			foundSmpl = true
			if child.size%2 != 0 {
				return nil, errors.New("the sample data chunk has an odd size")
			}
			if child.size/2 > math.MaxInt32 {
				return nil, errors.New("the sample pool is too large for 32-bit sample addresses")
			}
			layout.smpl = child
			layout.sampleCount = child.size / 2
		case "sm24":
			return nil, errors.New("24-bit sample data is not supported")
		default:
			return nil, fmt.Errorf("the sample data list contains an unknown id %q", child.id)
		}
	}
	if !foundSmpl {
		return nil, errors.New("no valid sample data was found")
	}
	if layout.sampleCount == 0 {
		return nil, errors.New("the sample data chunk is empty")
	}

	pdtaChildren, err := scanListPayload(r, layout.pdta, "pdta")
	if err != nil {
		return nil, err
	}
	for _, child := range pdtaChildren {
		if child.size > math.MaxInt32 {
			return nil, fmt.Errorf("the parameter chunk %q is too large", child.id)
		}
		switch child.id {
		case "phdr":
			if child.size%38 != 0 || child.size < 76 {
				return nil, fmt.Errorf("the preset header list is invalid (size %d)", child.size)
			}
		case "inst":
			if child.size%22 != 0 || child.size < 44 {
				return nil, fmt.Errorf("the instrument list is invalid (size %d)", child.size)
			}
		case "pbag", "ibag":
			if child.size%4 != 0 || child.size < 8 {
				return nil, fmt.Errorf("the zone list %q is invalid (size %d)", child.id, child.size)
			}
		case "pgen", "igen":
			if child.size%4 != 0 || child.size < 8 {
				return nil, fmt.Errorf("the generator list %q is invalid (size %d)", child.id, child.size)
			}
		case "pmod", "imod":
			if child.size%10 != 0 {
				return nil, fmt.Errorf("the modulator list %q is invalid (size %d)", child.id, child.size)
			}
		case "shdr":
			if child.size%46 != 0 || child.size < 92 {
				return nil, fmt.Errorf("the sample header list is invalid (size %d)", child.size)
			}
		default:
			return nil, fmt.Errorf("the parameter list contains an unknown id %q", child.id)
		}
	}

	return layout, nil
}
