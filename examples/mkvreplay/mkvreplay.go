// Replays MKV/WebM files through the parser with different kinds of readers,
// and optionally measures parse cost on a synthetic recording.
//
//	mkvreplay [-bench] [file-or-dir ...]
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"syscall"
	"testing/iotest"

	"github.com/remko/go-mkvparse"
)

type countHandler struct {
	mkvparse.DefaultHandler
	events       int
	skipClusters bool
	begins, ends int
	lastTitle    string
}

func (h *countHandler) HandleMasterBegin(id mkvparse.ElementID, info mkvparse.ElementInfo) (bool, error) {
	h.events++
	h.begins++
	return !(h.skipClusters && id == mkvparse.ClusterElement), nil
}

func (h *countHandler) HandleMasterEnd(id mkvparse.ElementID, info mkvparse.ElementInfo) error {
	h.events++
	h.ends++
	return nil
}

func (h *countHandler) HandleString(id mkvparse.ElementID, v string, info mkvparse.ElementInfo) error {
	h.events++
	if id == mkvparse.TitleElement {
		h.lastTitle = v
	}
	return nil
}

func (h *countHandler) HandleInteger(id mkvparse.ElementID, v int64, info mkvparse.ElementInfo) error {
	h.events++
	return nil
}

func (h *countHandler) HandleFloat(id mkvparse.ElementID, v float64, info mkvparse.ElementInfo) error {
	h.events++
	return nil
}

func (h *countHandler) HandleBinary(id mkvparse.ElementID, v []byte, info mkvparse.ElementInfo) error {
	h.events++
	return nil
}

func replay(name string, open func() (io.Reader, func())) string {
	h := &countHandler{}
	r, done := open()
	defer done()
	var err error
	panicked := func() (p interface{}) {
		defer func() { p = recover() }()
		err = mkvparse.Parse(r, h)
		return nil
	}()
	if panicked != nil {
		return fmt.Sprintf("PANIC after %d events: %v", h.events, panicked)
	}
	res := fmt.Sprintf("%d events (%d begin / %d end)", h.events, h.begins, h.ends)
	if h.lastTitle != "" {
		res += fmt.Sprintf(", title=%q", h.lastTitle)
	}
	if err != nil {
		return res + ", error: " + err.Error()
	}
	return res + ", ok"
}

func replayFile(path string) {
	data, err := os.ReadFile(path)
	if err != nil {
		fmt.Println(path, err)
		return
	}
	fmt.Printf("%s (%d bytes)\n", path, len(data))
	fmt.Printf("  file    : %s\n", replay(path, func() (io.Reader, func()) {
		f, err := os.Open(path)
		if err != nil {
			panic(err)
		}
		return f, func() { f.Close() }
	}))
	fmt.Printf("  memory  : %s\n", replay(path, func() (io.Reader, func()) { return bytes.NewReader(data), func() {} }))
	fmt.Printf("  stream  : %s\n", replay(path, func() (io.Reader, func()) {
		return iotest.OneByteReader(bytes.NewReader(data)), func() {}
	}))
}

////////////////////////////////////////////////////////////////////////////////

func vsize(n uint64) []byte {
	l := 1
	for n >= (uint64(1)<<(7*uint(l)))-1 {
		l++
	}
	b := make([]byte, l)
	v := n | uint64(1)<<(7*uint(l))
	for i := l - 1; i >= 0; i-- {
		b[i] = byte(v)
		v >>= 8
	}
	return b
}

func el(id []byte, payload ...[]byte) []byte {
	p := bytes.Join(payload, nil)
	return bytes.Join([][]byte{id, vsize(uint64(len(p))), p}, nil)
}

func uintEl(id []byte, v uint64) []byte {
	b := make([]byte, 8)
	binary.BigEndian.PutUint64(b, v)
	return el(id, b[4:])
}

// synthetic recording: a few hundred clusters of small frames
func synth(path string) error {
	rng := rand.New(rand.NewSource(1))
	var clusters [][]byte
	for c := 0; c < 80; c++ {
		parts := [][]byte{uintEl([]byte{0xE7}, uint64(c*1000))}
		for b := 0; b < 700; b++ {
			frame := make([]byte, 4+16+rng.Intn(64))
			frame[0] = 0x81
			frame[3] = 0x80
			rng.Read(frame[4:])
			parts = append(parts, el([]byte{0xA3}, frame))
		}
		clusters = append(clusters, el([]byte{0x1F, 0x43, 0xB6, 0x75}, parts...))
	}
	header := el([]byte{0x1A, 0x45, 0xDF, 0xA3}, el([]byte{0x42, 0x82}, []byte("matroska")))
	info := el([]byte{0x15, 0x49, 0xA9, 0x66}, uintEl([]byte{0x2A, 0xD7, 0xB1}, 1000000), el([]byte{0x7B, 0xA9}, []byte("synthetic")))
	segment := el([]byte{0x18, 0x53, 0x80, 0x67}, info, bytes.Join(clusters, nil))
	return os.WriteFile(path, append(header, segment...), 0o644)
}

func cpuSeconds() float64 {
	var ru syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &ru)
	return float64(ru.Utime.Sec+ru.Stime.Sec) + float64(ru.Utime.Usec+ru.Stime.Usec)/1e6
}

func bench() {
	dir, err := os.MkdirTemp("", "mkvreplay")
	if err != nil {
		panic(err)
	}
	defer os.RemoveAll(dir)
	path := filepath.Join(dir, "synthetic.mkv")
	if err := synth(path); err != nil {
		panic(err)
	}
	st, _ := os.Stat(path)
	fmt.Printf("synthetic recording: %d bytes\n", st.Size())
	for _, skip := range []bool{false, true} {
		passes := 3
		if skip {
			passes = 200
		}
		t0 := cpuSeconds()
		events := 0
		for i := 0; i < passes; i++ {
			f, err := os.Open(path)
			if err != nil {
				panic(err)
			}
			h := &countHandler{skipClusters: skip}
			if err := mkvparse.Parse(f, h); err != nil {
				fmt.Println("  error:", err)
			}
			f.Close()
			events = h.events
		}
		label := "full parse        "
		if skip {
			label = "skipping clusters "
		}
		fmt.Printf("  %s: %8.3f ms CPU per pass, %d events\n", label, (cpuSeconds()-t0)*1000/float64(passes), events)
	}
}

func main() {
	doBench := flag.Bool("bench", false, "measure parse cost on a synthetic recording")
	flag.Parse()
	var files []string
	for _, arg := range flag.Args() {
		if st, err := os.Stat(arg); err == nil && st.IsDir() {
			matches, _ := filepath.Glob(filepath.Join(arg, "*"))
			sort.Strings(matches)
			files = append(files, matches...)
		} else {
			files = append(files, arg)
		}
	}
	for _, f := range files {
		replayFile(f)
	}
	if *doBench {
		bench()
	}
}
