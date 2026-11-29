package oggvorbis_test

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"os"

	"github.com/jfreymuth/oggvorbis"
)

// withSerial rewrites every ogg page of data with a new stream serial number
// and recomputes its CRC, producing a valid independent logical stream that can
// be concatenated to build a chained file.
func withSerial(data []byte, serial uint32) []byte {
	out := append([]byte(nil), data...)
	for off := 0; off < len(out); {
		nseg := int(out[off+26])
		end := off + 27 + nseg
		for _, s := range out[off+27 : end] {
			end += int(s)
		}
		binary.LittleEndian.PutUint32(out[off+14:], serial)
		binary.LittleEndian.PutUint32(out[off+22:], 0)
		var crc uint32
		for _, v := range out[off:end] {
			crc ^= uint32(v) << 24
			for bit := 0; bit < 8; bit++ {
				if crc&0x80000000 != 0 {
					crc = crc<<1 ^ 0x04c11db7
				} else {
					crc <<= 1
				}
			}
		}
		binary.LittleEndian.PutUint32(out[off+22:], crc)
		off = end
	}
	return out
}

// ExampleNewReader shows that a chained file (two independent vorbis streams
// concatenated in one container) is exposed in a single global frame
// coordinate space: the second segment simply continues where the first ends,
// with no reset of Position or Length.
func ExampleNewReader() {
	first, err := os.ReadFile("testdata/test.ogg")
	if err != nil {
		panic(err)
	}
	// 44100 frames per segment, distinct serial numbers.
	chain := append(append([]byte(nil), first...), withSerial(first, 0x4242)...)

	r, err := oggvorbis.NewReader(bytes.NewReader(chain))
	if err != nil {
		panic(err)
	}
	// Length is the sum of the trimmed lengths of every segment.
	fmt.Println("length:", r.Length())

	// Read exactly 1000 frames (the file is mono here).
	buf := make([]float32, 1000)
	for read := 0; read < len(buf); {
		n, err := r.Read(buf[read:])
		read += n
		if err != nil && err != io.EOF {
			panic(err)
		}
	}
	fmt.Println("position:", r.Position())

	// Jump to the first frame of the second segment, using global coordinates.
	if err := r.SetPosition(44100); err != nil {
		panic(err)
	}
	fmt.Println("after seek:", r.Position())
	// Output:
	// length: 88200
	// position: 1000
	// after seek: 44100
}

// ExampleNewReader_streaming shows that a plain io.Reader (without Seek) still
// decodes a whole chain, but cannot report its length until the physical EOF
// has been reached, and rejects SetPosition.
func ExampleNewReader_streaming() {
	first, err := os.ReadFile("testdata/test.ogg")
	if err != nil {
		panic(err)
	}
	chain := append(append([]byte(nil), first...), withSerial(first, 0x5151)...)

	// A type that only implements io.Reader: no index is built and SetPosition
	// would return an error.
	type onlyReader struct{ io.Reader }
	r, err := oggvorbis.NewReader(onlyReader{bytes.NewReader(chain)})
	if err != nil {
		panic(err)
	}
	fmt.Println("length before EOF:", r.Length())
	fmt.Println("seekable:", r.SetPosition(0) == nil)

	buf := make([]float32, 1024)
	for {
		if _, err := r.Read(buf); err == io.EOF {
			break
		} else if err != nil {
			panic(err)
		}
	}
	// After the whole chain has been consumed the total length is known.
	fmt.Println("length after EOF:", r.Length())
	// Output:
	// length before EOF: 0
	// seekable: false
	// length after EOF: 88200
}
