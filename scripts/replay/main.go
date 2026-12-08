// Command replay decodes a synthetic agent-gateway log through the logfmt
// Decoder twice: once from an in-memory reader that hands over large reads,
// and once through a reader that delivers the same bytes in small pieces the
// way a pipe or socket does. It prints throughput and an output digest for
// both runs.
package main

import (
	"bytes"
	"crypto/sha256"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"strings"
	"time"

	"github.com/go-logfmt/logfmt"
)

type chunkReader struct {
	data []byte
	n    int
}

func (r *chunkReader) Read(p []byte) (int, error) {
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	n := r.n
	if n > len(p) {
		n = len(p)
	}
	if n > len(r.data) {
		n = len(r.data)
	}
	copy(p, r.data[:n])
	r.data = r.data[n:]
	return n, nil
}

var words = []string{"the", "tool", "call", "returned", "检索", "结果", "for", "user", "query", "λ", "context", "window", "tokens", "summary", "日志", "emoji🙂"}

// prompt returns a quoted value of about size bytes. Chat transcripts quote
// things now and then; code and table dumps are mostly line breaks and tabs.
func prompt(rng *rand.Rand, size int, chat bool) string {
	var b strings.Builder
	b.WriteByte('"')
	for b.Len() < size {
		switch rng.Intn(24) {
		case 0:
			b.WriteString(`\n`)
		case 1:
			if chat {
				b.WriteString(`\"`)
			} else {
				b.WriteString(`\n`)
			}
		case 2:
			b.WriteString(`\t`)
		default:
			b.WriteString(words[rng.Intn(len(words))])
			b.WriteByte(' ')
		}
	}
	b.WriteByte('"')
	return b.String()
}

func corpus(long, longSize, short int) []byte {
	rng := rand.New(rand.NewSource(1))
	var buf bytes.Buffer
	n, stride := long+short, (long+short)/max(long, 1)
	for i := 0; i < n; i++ {
		fmt.Fprintf(&buf, "ts=2026-12-01T08:%02d:%02d.%03dZ level=info svc=gateway req=%08x ", i/60%60, i%60, i%1000, rng.Uint32())
		if long > 0 && i%stride == stride/2 {
			fmt.Fprintf(&buf, "msg=\"model call\" prompt=%s tokens=%d\n", prompt(rng, longSize, i/stride%2 == 0), rng.Intn(100000))
			continue
		}
		fmt.Fprintf(&buf, "msg=\"tool result\" tool=search latency_ms=%d ok=true note=%q\n", rng.Intn(900), words[rng.Intn(len(words))])
	}
	return buf.Bytes()
}

func decode(r io.Reader, size int) (string, int, error) {
	h := sha256.New()
	dec := logfmt.NewDecoderSize(r, size)
	recs := 0
	for dec.ScanRecord() {
		recs++
		for dec.ScanKeyval() {
			h.Write(dec.Key())
			h.Write([]byte{0})
			h.Write(dec.Value())
			h.Write([]byte{0})
		}
		h.Write([]byte{'\n'})
	}
	fmt.Fprintf(h, "err=%v", dec.Err())
	return fmt.Sprintf("%x", h.Sum(nil)[:8]), recs, dec.Err()
}

func main() {
	long := flag.Int("long", 6, "number of long records")
	longSize := flag.Int("long-size", 1<<20, "approximate size of each long prompt value in bytes")
	short := flag.Int("short", 3000, "number of ordinary records")
	chunk := flag.Int("chunk", 512, "bytes per read for the streamed run")
	flag.Parse()

	data := corpus(*long, *longSize, *short)
	size := 16 << 20
	mb := float64(len(data)) / (1 << 20)
	fmt.Printf("corpus: %.1f MiB, %d long records of ~%d KiB\n", mb, *long, *longSize>>10)

	t0 := time.Now()
	d1, recs, err := decode(bytes.NewReader(data), size)
	el := time.Since(t0)
	fmt.Printf("whole reads:      %8.1f MB/s  records=%d digest=%s err=%v\n", mb/el.Seconds(), recs, d1, err)

	t0 = time.Now()
	d2, recs, err := decode(&chunkReader{data: data, n: *chunk}, size)
	el = time.Since(t0)
	fmt.Printf("%d-byte reads: %8.1f MB/s  records=%d digest=%s err=%v\n", *chunk, mb/el.Seconds(), recs, d2, err)
	if d1 != d2 {
		fmt.Println("digest mismatch between whole and streamed decoding")
		os.Exit(1)
	}
}
