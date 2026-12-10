// Command frame-replay feeds a synthetic broker conversation through
// frame.Reader the way different transports deliver it (one large read,
// TCP-sized segments, tiny writes, a peer that hangs up early) and compares
// the frames with a parse of the same bytes from a single buffer that holds
// the whole conversation. It also reports heap allocations per frame for
// a typical consumer stream.
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"runtime"
	"strings"

	"github.com/go-stomp/stomp/v3/frame"
)

type chunked struct {
	data []byte
	rng  *rand.Rand
	max  int
}

func (c *chunked) Read(p []byte) (int, error) {
	if len(c.data) == 0 {
		return 0, io.EOF
	}
	n := min(1+c.rng.Intn(c.max), len(p), len(c.data))
	copy(p, c.data[:n])
	c.data = c.data[n:]
	return n, nil
}

func conversation(seed int64, frames int) []byte {
	rng := rand.New(rand.NewSource(seed))
	var b bytes.Buffer
	for i := 0; i < frames; i++ {
		eol := "\n"
		if i%3 == 0 {
			eol = "\r\n"
		}
		body := strings.Repeat(string(rune('a'+i%26)), 10+rng.Intn(300))
		switch i % 5 {
		case 0:
			// browser clients send SEND without content-length
			fmt.Fprintf(&b, "SEND%sdestination:/queue/orders%sauthorization:Bearer %s%s%s%s\x00",
				eol, eol, strings.Repeat("x", 200+rng.Intn(6000)), eol, eol, body)
		default:
			fmt.Fprintf(&b, "MESSAGE%sdestination:/topic/t.%d%smessage-id:ID\\c%d%ssubscription:0%scontent-length:%d%s%s%s\x00",
				eol, i%7, eol, i, eol, eol, len(body), eol, eol, body)
		}
		if i%4 == 0 {
			b.WriteString(eol)
		}
	}
	return b.Bytes()
}

type summary struct {
	frames []*frame.Frame
	err    error
}

func parse(r io.Reader, bufSize int) summary {
	rd := frame.NewReaderSize(r, bufSize)
	var s summary
	for {
		f, err := rd.Read()
		if err != nil {
			s.err = err
			return s
		}
		if f != nil {
			s.frames = append(s.frames, f)
		}
	}
}

func same(a, b *frame.Frame) bool {
	if a.Command != b.Command || !bytes.Equal(a.Body, b.Body) || a.Header.Len() != b.Header.Len() {
		return false
	}
	for i := 0; i < a.Header.Len(); i++ {
		k1, v1 := a.Header.GetAt(i)
		k2, v2 := b.Header.GetAt(i)
		if k1 != k2 || v1 != v2 {
			return false
		}
	}
	return true
}

func report(name string, ref, got summary) {
	bad := 0
	for i := range got.frames {
		if i >= len(ref.frames) || !same(ref.frames[i], got.frames[i]) {
			bad++
		}
	}
	fmt.Printf("%-28s frames=%4d (reference %d) differing=%d end=%v\n", name, len(got.frames), len(ref.frames), bad, got.err)
}

func allocsPerFrame() float64 {
	var b bytes.Buffer
	for i := 0; i < 3000; i++ {
		body := strings.Repeat("p", 20+i%400)
		fmt.Fprintf(&b, "MESSAGE\ndestination:/topic/prices.%d\nmessage-id:ID\\cb-%d\\c1\nsubscription:sub-1\nack:client\ncontent-type:application/json\ncontent-length:%d\n\n%s\x00", i%80, i, len(body), body)
	}
	data := b.Bytes()
	var m0, m1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&m0)
	rd := frame.NewReader(bytes.NewReader(data))
	n := 0
	for {
		f, err := rd.Read()
		if err != nil {
			break
		}
		if f != nil {
			n++
		}
	}
	runtime.ReadMemStats(&m1)
	return float64(m1.Mallocs-m0.Mallocs) / float64(n)
}

func main() {
	frames := flag.Int("frames", 400, "frames in the synthetic conversation")
	seed := flag.Int64("seed", 1, "random seed")
	flag.Parse()

	data := conversation(*seed, *frames)
	ref := parse(bytes.NewReader(data), len(data)+64)
	fmt.Printf("conversation: %d bytes\n", len(data))
	report("single read, 4 KiB buffer", ref, parse(bytes.NewReader(data), 4096))
	report("TCP segments, 4 KiB buffer", ref, parse(&chunked{data, rand.New(rand.NewSource(*seed)), 1448}, 4096))
	report("TCP segments, 1 KiB buffer", ref, parse(&chunked{data, rand.New(rand.NewSource(*seed)), 1448}, 1024))
	report("1..7 byte writes, 4 KiB buf", ref, parse(&chunked{data, rand.New(rand.NewSource(*seed)), 7}, 4096))
	cut := bytes.Index(data[100:], []byte("MESSAGE")) + 100 + 3
	report("peer hangs up mid-command", parse(bytes.NewReader(data[:cut]), len(data)+64), parse(bytes.NewReader(data[:cut]), 4096))
	fmt.Printf("allocations per frame (consumer stream): %.1f\n", allocsPerFrame())
}
