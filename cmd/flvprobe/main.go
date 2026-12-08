// flvprobe decodes FLV files with go-flv the way our HTTP-FLV ingest does:
// the stream arrives over the network in arbitrarily sized reads.
//
//	go run ./cmd/flvprobe [-chunk whole|N|LO-HI] [-seed S] [-v] file.flv...
//
// For every file it decodes the stream once from a single buffer and once
// with the requested read pattern, prints a summary of both and whether the
// resulting tag lists are identical, plus Go runtime memory statistics.
package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"runtime"
	"strconv"
	"strings"

	flv "github.com/yutopp/go-flv"
	"github.com/yutopp/go-flv/tag"
)

type netReader struct {
	data []byte
	pos  int
	next func() int
}

func (c *netReader) Read(p []byte) (int, error) {
	if c.pos >= len(c.data) {
		return 0, io.EOF
	}
	n := c.next()
	if n > len(p) {
		n = len(p)
	}
	if n > len(c.data)-c.pos {
		n = len(c.data) - c.pos
	}
	copy(p, c.data[c.pos:c.pos+n])
	c.pos += n
	return n, nil
}

func reader(data []byte, chunk string, seed int64) io.Reader {
	if chunk == "whole" {
		return &netReader{data: data, next: func() int { return len(data) }}
	}
	lo, hi := 0, 0
	if a, b, ok := strings.Cut(chunk, "-"); ok {
		lo, _ = strconv.Atoi(a)
		hi, _ = strconv.Atoi(b)
	} else {
		lo, _ = strconv.Atoi(chunk)
		hi = lo
	}
	if lo < 1 || hi < lo {
		fmt.Fprintln(os.Stderr, "bad -chunk:", chunk)
		os.Exit(2)
	}
	rng := rand.New(rand.NewSource(seed))
	return &netReader{data: data, next: func() int { return lo + rng.Intn(hi-lo+1) }}
}

type result struct {
	lines []string
	end   string
}

func decode(r io.Reader) result {
	var res result
	dec, err := flv.NewDecoder(r)
	if err != nil {
		res.end = "error: " + err.Error()
		return res
	}
	for {
		var t tag.FlvTag
		if err := dec.Decode(&t); err != nil {
			if err == io.EOF {
				res.end = "eof"
			} else {
				res.end = "error: " + err.Error()
			}
			return res
		}
		h := sha256.New()
		line := fmt.Sprintf("type=%d ts=%d", t.TagType, t.Timestamp)
		var body io.Reader
		switch d := t.Data.(type) {
		case *tag.AudioData:
			line += fmt.Sprintf(" audio fmt=%d aac=%d", d.SoundFormat, d.AACPacketType)
			body = d.Data
		case *tag.VideoData:
			line += fmt.Sprintf(" video frame=%d codec=%d avc=%d cts=%d", d.FrameType, d.CodecID, d.AVCPacketType, d.CompositionTime)
			body = d.Data
		case *tag.ScriptData:
			j, _ := json.Marshal(d.Objects)
			h.Write(j)
			line += fmt.Sprintf(" script keys=%d", len(d.Objects))
		}
		n := int64(0)
		var rerr error
		if body != nil {
			n, rerr = io.Copy(h, body)
		}
		t.Close()
		res.lines = append(res.lines, fmt.Sprintf("%s len=%d sha=%s", line, n, hex.EncodeToString(h.Sum(nil))[:12]))
		if rerr != nil {
			res.end = "error: payload: " + rerr.Error()
			return res
		}
	}
}

func same(a, b result) bool {
	if a.end != b.end || len(a.lines) != len(b.lines) {
		return false
	}
	for i := range a.lines {
		if a.lines[i] != b.lines[i] {
			return false
		}
	}
	return true
}

func main() {
	chunk := flag.String("chunk", "1-64", "read pattern for the second pass: whole, N or LO-HI bytes per read")
	seed := flag.Int64("seed", 1, "random seed for LO-HI reads")
	verbose := flag.Bool("v", false, "print every tag of the chunked pass")
	flag.Parse()

	for _, f := range flag.Args() {
		data, err := os.ReadFile(f)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		whole := decode(reader(data, "whole", 0))
		split := decode(reader(data, *chunk, *seed))
		if *verbose {
			for i, l := range split.lines {
				fmt.Printf("  #%d %s\n", i, l)
			}
		}
		var ms runtime.MemStats
		runtime.ReadMemStats(&ms)
		fmt.Printf("%s\n  whole:    tags=%d end=%s\n  chunk=%s: tags=%d end=%s\n  same=%v sys=%.1fMiB stack=%.1fMiB\n",
			f, len(whole.lines), whole.end, *chunk, len(split.lines), split.end, same(whole, split),
			float64(ms.Sys)/(1<<20), float64(ms.StackSys)/(1<<20))
	}
}
