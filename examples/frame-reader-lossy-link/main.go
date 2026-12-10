// Package main contains an example.
package main

// This example replays a synthetic telemetry capture taken from a lossy
// serial radio link through the low-level frame.Reader and prints how many
// of the intact frames came out, how many parse errors were reported and how
// many heap allocations the reader needed per frame.
//
// usage: go run ./examples/frame-reader-lossy-link [-seed N] [-frames N] [-damage N] [-chunk N]

import (
	"bufio"
	"bytes"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"runtime"

	"github.com/bluenviron/gomavlib/v4/pkg/dialect"
	"github.com/bluenviron/gomavlib/v4/pkg/dialects/common"
	"github.com/bluenviron/gomavlib/v4/pkg/frame"
	"github.com/bluenviron/gomavlib/v4/pkg/message"
)

func x25(data []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, b := range data {
		tmp := uint16(b) ^ (crc & 0xFF)
		tmp ^= (tmp << 4)
		tmp &= 0xFF
		crc = (crc >> 8) ^ (tmp << 8) ^ (tmp << 3) ^ (tmp >> 4)
	}
	return crc
}

func randomMessage(r *rand.Rand) message.Message {
	switch r.Intn(4) {
	case 0:
		return &common.MessageHeartbeat{Type: 2, Autopilot: 3, BaseMode: 81, SystemStatus: 4, MavlinkVersion: 3}
	case 1:
		return &common.MessageAttitude{TimeBootMs: uint32(r.Intn(1 << 24)), Roll: r.Float32(), Pitch: r.Float32(), Yaw: r.Float32()}
	case 2:
		return &common.MessageParamValue{ParamId: fmt.Sprintf("RATE_%d", r.Intn(100)), ParamValue: r.Float32(), ParamType: 9}
	default:
		return &common.MessageGlobalPositionInt{TimeBootMs: uint32(r.Intn(1 << 24)), Lat: int32(r.Intn(9e8)), Lon: int32(r.Intn(9e8)), Alt: int32(r.Intn(1e5))}
	}
}

func encodeFrame(drw *dialect.ReadWriter, r *rand.Rand, seq byte) []byte {
	for {
		msg := randomMessage(r)
		mp := drw.GetMessage(msg.GetID())
		v1 := r.Intn(4) == 0
		payload := mp.Write(msg, !v1).Payload
		var b []byte
		if v1 {
			b = []byte{frame.V1MagicByte, byte(len(payload)), seq, 1, 1, byte(msg.GetID())}
		} else {
			id := msg.GetID()
			b = []byte{frame.V2MagicByte, byte(len(payload)), 0, 0, seq, 1, 1, byte(id), byte(id >> 8), byte(id >> 16)}
		}
		b = append(b, payload...)
		c := x25(append(append([]byte(nil), b[1:]...), mp.CRCExtra()))
		b = append(b, byte(c), byte(c>>8))
		if bytes.IndexByte(b[1:], frame.V1MagicByte) < 0 && bytes.IndexByte(b[1:], frame.V2MagicByte) < 0 {
			return b
		}
	}
}

type chunkReader struct {
	data  []byte
	chunk int
}

func (c *chunkReader) Read(p []byte) (int, error) {
	if len(c.data) == 0 {
		return 0, io.EOF
	}
	n := min(c.chunk, len(p), len(c.data))
	copy(p, c.data[:n])
	c.data = c.data[n:]
	return n, nil
}

func main() {
	seed := flag.Int64("seed", 1, "random seed")
	nframes := flag.Int("frames", 2000, "frames sent")
	damage := flag.Int("damage", 10, "one frame in N loses its tail on the radio link (0 = clean link)")
	chunk := flag.Int("chunk", 4096, "bytes returned by each read of the link")
	flag.Parse()

	drw := &dialect.ReadWriter{Dialect: common.Dialect}
	if err := drw.Initialize(); err != nil {
		panic(err)
	}

	r := rand.New(rand.NewSource(*seed))
	var capture bytes.Buffer
	intact := 0
	seq := byte(0)
	for i := 0; i < *nframes; i++ {
		seq++
		for seq == frame.V1MagicByte || seq == frame.V2MagicByte {
			seq++
		}
		b := encodeFrame(drw, r, seq)
		if *damage > 0 && i%*damage == *damage-1 {
			hdr := 6
			if b[0] == frame.V2MagicByte {
				hdr = 10
			}
			capture.Write(b[:hdr+1+r.Intn(len(b)-hdr-1)])
			continue
		}
		capture.Write(b)
		intact++
	}

	reader := &frame.Reader{
		BufByteReader: bufio.NewReaderSize(&chunkReader{data: capture.Bytes(), chunk: *chunk}, 512),
		DialectRW:     drw,
	}
	if err := reader.Initialize(); err != nil {
		panic(err)
	}

	var ms0, ms1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&ms0)
	received, parseErrors := 0, 0
	for {
		_, err := reader.Read()
		if err != nil {
			if _, ok := err.(frame.ReadError); ok {
				parseErrors++
				continue
			}
			break
		}
		received++
	}
	runtime.ReadMemStats(&ms1)

	fmt.Printf("capture: %d bytes, %d frames sent, %d intact on the wire\n", capture.Len(), *nframes, intact)
	fmt.Printf("reader:  %d frames received, %d parse errors, %.2f allocations per received frame\n",
		received, parseErrors, float64(ms1.Mallocs-ms0.Mallocs)/float64(max(received, 1)))
}
