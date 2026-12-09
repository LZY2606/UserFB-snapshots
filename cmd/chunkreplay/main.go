// Command chunkreplay replays a captured RTMP chunk stream (the bytes a peer
// sent after the handshake) through ChunkStreamer, feeding it with several
// read patterns, and prints what came out for each pattern.
package main

import (
	"bufio"
	"flag"
	"fmt"
	"hash/fnv"
	"io"
	"math/rand"
	"os"
	"runtime"
	"strconv"
	"strings"

	rtmp "github.com/yutopp/go-rtmp"
	"github.com/yutopp/go-rtmp/message"
)

type patternReader struct {
	data   []byte
	off    int
	fixed  int
	lo, hi int
	rng    *rand.Rand
}

func (p *patternReader) Read(b []byte) (int, error) {
	if p.off >= len(p.data) {
		return 0, io.EOF
	}
	n := p.fixed
	if p.rng != nil {
		n = p.lo + p.rng.Intn(p.hi-p.lo+1)
	}
	if n <= 0 || n > len(b) {
		n = len(b)
	}
	if n > len(p.data)-p.off {
		n = len(p.data) - p.off
	}
	copy(b, p.data[p.off:p.off+n])
	p.off += n
	return n, nil
}

func newPattern(data []byte, spec string, seed int64) (*patternReader, error) {
	p := &patternReader{data: data}
	switch {
	case spec == "whole":
	case strings.HasPrefix(spec, "rand:"):
		parts := strings.SplitN(strings.TrimPrefix(spec, "rand:"), "-", 2)
		if len(parts) != 2 {
			return nil, fmt.Errorf("bad pattern %q", spec)
		}
		lo, err1 := strconv.Atoi(parts[0])
		hi, err2 := strconv.Atoi(parts[1])
		if err1 != nil || err2 != nil || lo < 1 || hi < lo {
			return nil, fmt.Errorf("bad pattern %q", spec)
		}
		p.lo, p.hi, p.rng = lo, hi, rand.New(rand.NewSource(seed))
	default:
		n, err := strconv.Atoi(spec)
		if err != nil || n < 1 {
			return nil, fmt.Errorf("bad pattern %q", spec)
		}
		p.fixed = n
	}
	return p, nil
}

type result struct {
	msgs    int
	digest  uint64
	err     error
	mallocs uint64
	bytes   uint64
}

func replay(r io.Reader) (res result) {
	var a, b runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&a)
	defer func() {
		if x := recover(); x != nil {
			res.err = fmt.Errorf("panic: %v", x)
		}
		runtime.ReadMemStats(&b)
		res.mallocs = b.Mallocs - a.Mallocs
		res.bytes = b.TotalAlloc - a.TotalAlloc
	}()

	cs := rtmp.NewChunkStreamer(bufio.NewReaderSize(r, 4096), io.Discard, nil)
	defer cs.Close()

	d := fnv.New64a()
	buf := make([]byte, 32*1024)
	for {
		var cm rtmp.ChunkMessage
		csid, ts, err := cs.Read(&cm)
		if err != nil {
			if err != io.EOF {
				res.err = err
			}
			break
		}
		var payload io.Reader
		switch m := cm.Message.(type) {
		case *message.SetChunkSize:
			if err := cs.PeerState().SetChunkSize(m.ChunkSize); err != nil {
				res.err = err
				return
			}
			continue
		case *message.AudioMessage:
			payload = m.Payload
		case *message.VideoMessage:
			payload = m.Payload
		default:
			continue
		}
		fmt.Fprintf(d, "%d/%d/%d/%d:", csid, cm.Message.TypeID(), cm.StreamID, ts)
		if _, err := io.CopyBuffer(d, payload, buf); err != nil {
			res.err = err
			return
		}
		res.msgs++
	}
	res.digest = d.Sum64()
	return
}

func main() {
	patterns := flag.String("patterns", "whole,1,3,rand:1-64,rand:100-9000", "comma separated read patterns: whole, N (bytes per read), rand:LO-HI")
	seed := flag.Int64("seed", 1, "seed for rand patterns")
	flag.Parse()
	if flag.NArg() != 1 {
		fmt.Fprintln(os.Stderr, "usage: chunkreplay [-patterns ...] <capture>")
		os.Exit(2)
	}
	data, err := os.ReadFile(flag.Arg(0))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	fmt.Printf("capture %s: %d bytes\n", flag.Arg(0), len(data))
	for _, spec := range strings.Split(*patterns, ",") {
		pr, err := newPattern(data, spec, *seed)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		res := replay(pr)
		errs := "-"
		if res.err != nil {
			errs = res.err.Error()
		}
		fmt.Printf("%-14s msgs=%-4d digest=%016x mallocs=%-6d alloc_bytes=%-8d err=%s\n",
			spec, res.msgs, res.digest, res.mallocs, res.bytes, errs)
	}
}
