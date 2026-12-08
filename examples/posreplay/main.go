// Command posreplay replays XML files through gosax with the input delivered
// in randomly sized reads, and checks that the events and the reported
// positions match a single whole-document read. It also times a pass that
// asks for the position after every start element.
//
//	go run ./examples/posreplay [-n 200] [-seed 1] [file.xml ...]
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"log"
	"math/rand"
	"os"
	"path/filepath"
	"time"

	"github.com/orisano/gosax"
)

type record struct {
	typ       uint8
	b         string
	off       int64
	line, col int
}

type chunkReader struct {
	b   []byte
	rng *rand.Rand
	max int
}

func (c *chunkReader) Read(p []byte) (int, error) {
	if len(c.b) == 0 {
		return 0, io.EOF
	}
	n := 1 + c.rng.Intn(c.max)
	n = min(n, len(p), len(c.b))
	copy(p, c.b[:n])
	c.b = c.b[n:]
	return n, nil
}

func collect(r io.Reader, bufSize int, selfClosing bool) ([]record, error) {
	var x *gosax.Reader
	if bufSize > 0 {
		x = gosax.NewReaderSize(r, bufSize)
	} else {
		x = gosax.NewReader(r)
	}
	x.EmitSelfClosingTag = selfClosing
	var out []record
	for {
		e, err := x.Event()
		if err != nil {
			return out, err
		}
		line, col := x.InputPos()
		out = append(out, record{e.Type(), string(e.Bytes), x.InputOffset(), line, col})
		if e.Type() == gosax.EventEOF {
			return out, nil
		}
	}
}

func describe(r record) string {
	b := r.b
	if len(b) > 40 {
		b = b[:37] + "..."
	}
	return fmt.Sprintf("type=%d %q offset=%d line=%d col=%d", r.typ, b, r.off, r.line, r.col)
}

func replay(name string, doc []byte, n int, seed int64) int {
	bad := 0
	for _, sc := range []bool{false, true} {
		want, err := collect(bytes.NewReader(doc), 0, sc)
		if err != nil {
			log.Fatalf("%s: %v", name, err)
		}
		// the offset after each event must point just past its bytes
		var end int64
		for i, w := range want {
			if !(sc && i > 0 && w.typ == gosax.EventEnd && w.b == want[i-1].b) {
				end += int64(len(w.b))
			}
			if w.off != end {
				fmt.Printf("%s (self-closing=%v): whole read, event %d %s, expected offset %d\n", name, sc, i, describe(w), end)
				bad++
				break
			}
		}
		rng := rand.New(rand.NewSource(seed))
		for i := 0; i < n; i++ {
			max := []int{1, 3, 8, 64, 512}[i%5]
			got, err := collect(&chunkReader{doc, rng, max}, 64, sc)
			for j := range want {
				if j >= len(got) {
					fmt.Printf("%s (self-closing=%v, reads<=%d): stopped after %d events: %v\n", name, sc, max, len(got), err)
					bad++
					break
				}
				if got[j] != want[j] {
					fmt.Printf("%s (self-closing=%v, reads<=%d): event %d\n  whole: %s\n  split: %s\n", name, sc, max, j, describe(want[j]), describe(got[j]))
					bad++
					break
				}
			}
			if bad > 6 {
				return bad
			}
		}
	}
	return bad
}

func timeIt(doc []byte, withPos bool) time.Duration {
	start := time.Now()
	x := gosax.NewReader(bytes.NewReader(doc))
	x.EmitSelfClosingTag = true
	for {
		e, err := x.Event()
		if err != nil {
			log.Fatal(err)
		}
		if e.Type() == gosax.EventEOF {
			break
		}
		if withPos && e.Type() == gosax.EventStart {
			x.InputPos()
			x.InputOffset()
		}
	}
	return time.Since(start)
}

func main() {
	n := flag.Int("n", 200, "random splits per file")
	seed := flag.Int64("seed", 1, "random seed")
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		files, _ = filepath.Glob(filepath.Join("examples", "posreplay", "testdata", "*.xml"))
	}
	total := 0
	for _, f := range files {
		doc, err := os.ReadFile(f)
		if err != nil {
			log.Fatal(err)
		}
		bad := replay(filepath.Base(f), doc, *n, *seed)
		total += bad
		plain, pos := timeIt(doc, false), timeIt(doc, true)
		fmt.Printf("%s: %d bytes, %d mismatches; parse %v, parse+InputPos per start element %v\n", filepath.Base(f), len(doc), bad, plain, pos)
	}
	if total > 0 {
		os.Exit(1)
	}
}
