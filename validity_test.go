package tsz

import (
	"bytes"
	"errors"
	"io"
	"math"
	"os"
	"runtime"
	"testing"

	"github.com/dgryski/go-tsz/testdata"
)

func encodePoints(t0 uint32, pts []testdata.Point, finish bool) []byte {
	s := New(t0)
	for _, p := range pts {
		s.Push(p.T, p.V)
	}
	if finish {
		s.Finish()
	}
	b := s.Bytes()
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

type point struct {
	t uint32
	v float64
}

func collect(it *Iter) []point {
	var pts []point
	for it.Next() {
		t, v := it.Values()
		pts = append(pts, point{t, v})
	}
	return pts
}

// TestTruncationPrefix checks that decoding a prefix of a valid block either
// finishes cleanly on a point boundary or reports io.ErrUnexpectedEOF, and
// never yields a point that is not a prefix of the original series.
func TestTruncationPrefix(t *testing.T) {
	pts := make([]testdata.Point, 0, 120)
	for _, p := range testdata.TwoHoursData {
		pts = append(pts, p)
	}
	full := encodePoints(pts[0].T, pts, true)

	want := collect(mustIter(t, full))
	if len(want) != len(pts) {
		t.Fatalf("full block decoded %d points, want %d", len(want), len(pts))
	}

	for cut := 0; cut < len(full); cut++ {
		b := full[:cut]
		it, err := NewIterator(b)
		if err != nil {
			if !errors.Is(err, io.ErrUnexpectedEOF) {
				t.Fatalf("cut=%d: NewIterator err = %v, want ErrUnexpectedEOF", cut, err)
			}
			continue
		}
		got := collect(it)
		if len(got) > len(want) {
			t.Fatalf("cut=%d: decoded %d points, want at most %d", cut, len(got), len(want))
		}
		for i, p := range got {
			if p != want[i] {
				t.Fatalf("cut=%d: point %d = %+v, want %+v", cut, i, p, want[i])
			}
		}
		if err := it.Err(); err != nil && !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("cut=%d: err = %v, want nil or ErrUnexpectedEOF", cut, err)
		}
	}
}

func mustIter(t *testing.T, b []byte) *Iter {
	t.Helper()
	it, err := NewIterator(b)
	if err != nil {
		t.Fatalf("NewIterator: %v", err)
	}
	return it
}

// TestCorruptBlock flips bits of a valid block.  Decoding must never panic,
// must never report bare io.EOF, and whenever it reports an error that error
// must be a corruption error or io.ErrUnexpectedEOF (a flip can also make the
// byte stream look like a shorter, truncated block, which is not
// distinguishable from real truncation).  A flip inside value/dod payload bits
// may decode cleanly to different values; no decoder can detect that against
// a well-formed block.
func TestCorruptBlock(t *testing.T) {
	pts := make([]testdata.Point, 0, 120)
	for _, p := range testdata.TwoHoursData {
		pts = append(pts, p)
	}
	full := encodePoints(pts[0].T, pts, true)

	for i := range full {
		for bit := 0; bit < 8; bit++ {
			b := append([]byte(nil), full...)
			b[i] ^= 1 << uint(bit)
			it, err := NewIterator(b)
			if err != nil {
				if errors.Is(err, io.EOF) {
					t.Fatalf("byte=%d bit=%d: NewIterator err=%v, bare EOF", i, bit, err)
				}
				continue
			}
			for it.Next() {
			}
			err = it.Err()
			if errors.Is(err, io.EOF) {
				t.Fatalf("byte=%d bit=%d: err=%v, bare EOF", i, bit, err)
			}
		}
	}
}

// TestCorruptTail checks flips in the end-of-stream marker and the zero
// padding after it never decode as a clean success: either a corruption error
// or io.ErrUnexpectedEOF (if the damaged marker turns into data that runs off
// the end of the block) must be reported.
func TestCorruptTail(t *testing.T) {
	full := encodePoints(testdata.TwoHoursData[0].T, testdata.TwoHoursData, true)
	want := collect(mustIter(t, full))

	// Locate the terminator: decode a pristine copy.
	it := mustIter(t, full)
	for it.Next() {
	}
	if it.Err() != nil {
		t.Fatalf("pristine block: %v", it.Err())
	}
	termBit := it.br.pos*8 + int(8-it.br.count) - 36 // start of the 4+32 marker

	for bit := termBit; bit < len(full)*8; bit++ {
		b := append([]byte(nil), full...)
		b[bit/8] ^= 1 << uint(7-bit%8)
		it, err := NewIterator(b)
		if err != nil {
			if !isCorrupt(err) && !errors.Is(err, io.ErrUnexpectedEOF) {
				t.Fatalf("bit=%d: NewIterator err=%v", bit, err)
			}
			continue
		}
		got := collect(it)
		if it.Err() == nil {
			t.Fatalf("bit=%d: no error", bit)
		}
		if !isCorrupt(it.Err()) && !errors.Is(it.Err(), io.ErrUnexpectedEOF) {
			t.Fatalf("bit=%d: err=%v", bit, it.Err())
		}
		// When the marker's 4-bit prefix is mistaken for a 32-bit dod, the
		// damaged bits can decode as one more legal point before the input
		// runs out; that point is then reported alongside the truncation and
		// cannot be distinguished from data.  In the corruption-error case
		// decoding stops exactly at the damaged point, so only the clean
		// prefix is returned.
		if isCorrupt(it.Err()) {
			for j, p := range got {
				if j >= len(want) || p != want[j] {
					t.Fatalf("bit=%d: bad point %d: %+v", bit, j, p)
				}
			}
		}
	}
}

// TestNeverPanics feeds arbitrary inputs (including random noise and
// truncations) to the decoder and checks it terminates without panicking.
func TestNeverPanics(t *testing.T) {
	full := encodePoints(testdata.TwoHoursData[0].T, testdata.TwoHoursData, true)
	for seed := uint32(1); seed <= 200; seed++ {
		b := append([]byte(nil), full...)
		x := seed * 2654435761
		for k := 0; k < 1+int(seed%40); k++ {
			x = x*1664525 + 1013904223
			b[int(x)%len(b)] ^= byte(x >> 24)
		}
		if seed%3 == 0 {
			b = b[:int(x)%len(b)]
		}
		it, err := NewIterator(b)
		if err != nil {
			continue
		}
		for it.Next() {
		}
	}
}

func isCorrupt(err error) bool {
	return err != nil && !errors.Is(err, io.EOF) && !errors.Is(err, io.ErrUnexpectedEOF)
}

// TestTruncatedBlock checks the known 12078-byte block truncated to 7268
// bytes reports io.ErrUnexpectedEOF.
func TestTruncatedBlock(t *testing.T) {
	full, err := readBlock("testdata/blocks/node7-load1.tsz")
	if err != nil {
		t.Fatal(err)
	}
	partial, err := readBlock("testdata/blocks/node7-load1.partial.tsz")
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(partial, full[:len(partial)]) {
		t.Fatal("partial block is not a prefix of the full block")
	}
	it, err := NewIterator(partial)
	if err != nil {
		t.Fatalf("NewIterator: %v", err)
	}
	n := 0
	var lastT uint32
	for it.Next() {
		lastT, _ = it.Values()
		n++
	}
	if n != 874 {
		t.Errorf("decoded %d points, want 874", n)
	}
	if !errors.Is(it.Err(), io.ErrUnexpectedEOF) {
		t.Errorf("err = %v, want io.ErrUnexpectedEOF", it.Err())
	}
	fullIt := mustIter(t, full)
	for i := 0; i < n; i++ {
		if !fullIt.Next() {
			t.Fatalf("full block ended early at %d", i)
		}
		if tt, _ := fullIt.Values(); tt != lastT && i == n-1 {
			t.Errorf("last truncated t=%d, full block t=%d", lastT, tt)
		}
	}
}

// TestCorruptStops checks the fuzz fixture (one byte changed from the valid
// block) is reported as corruption, without returning bad values beyond the
// valid prefix.
func TestCorruptStops(t *testing.T) {
	b, err := readBlock("testdata/blocks/node7-load1.fuzz-0193.tsz")
	if err != nil {
		t.Fatal(err)
	}
	full, err := readBlock("testdata/blocks/node7-load1.tsz")
	if err != nil {
		t.Fatal(err)
	}
	want := collect(mustIter(t, full))

	it, err := NewIterator(b)
	if err != nil {
		if !isCorrupt(err) {
			t.Fatalf("NewIterator err = %v, want corruption", err)
		}
		return
	}
	got := collect(it)
	if !isCorrupt(it.Err()) {
		t.Fatalf("err = %v, want corruption", it.Err())
	}
	for i, p := range got {
		if i >= len(want) || p != want[i] {
			t.Fatalf("wrong value at %d: %+v", i, p)
		}
	}
}

// TestStableAfterEnd checks that once iteration stops, it keeps reporting the
// same result forever.
func TestStableAfterEnd(t *testing.T) {
	pts := make([]testdata.Point, 0, 120)
	for _, p := range testdata.TwoHoursData {
		pts = append(pts, p)
	}
	full := encodePoints(pts[0].T, pts, true)
	it := mustIter(t, full)
	for it.Next() {
	}
	first := it.Err()
	for i := 0; i < 100; i++ {
		if it.Next() {
			t.Fatal("Next() = true after end")
		}
		if it.Err() != first {
			t.Fatalf("Err() changed from %v to %v", first, it.Err())
		}
	}

	// Same for a corrupt/truncated stream.
	it = mustIter(t, full[:len(full)/2])
	for it.Next() {
	}
	first = it.Err()
	if first == nil {
		t.Fatal("expected an error")
	}
	for i := 0; i < 100; i++ {
		if it.Next() {
			t.Fatal("Next() = true after error")
		}
		if it.Err() != first {
			t.Fatalf("Err() changed from %v to %v", first, it.Err())
		}
	}
}

// TestNoInputMutation checks decoding never writes to the caller's buffer.
func TestNoInputMutation(t *testing.T) {
	for _, name := range []string{
		"testdata/blocks/node7-load1.tsz",
		"testdata/blocks/node7-load1.partial.tsz",
		"testdata/blocks/node7-load1.fuzz-0193.tsz",
	} {
		b, err := readBlock(name)
		if err != nil {
			t.Fatal(err)
		}
		orig := append([]byte(nil), b...)
		it, err := NewIterator(b)
		if err == nil {
			for it.Next() {
			}
		}
		if !bytes.Equal(b, orig) {
			t.Errorf("%s: input buffer was modified", name)
		}
	}
}

// TestDecodeAllocations checks that decoding a block allocates O(1) memory,
// independent of the block size, and that interleaving two blocks does not
// change that.
func TestDecodeAllocations(t *testing.T) {
	small := encodePoints(testdata.TwoHoursData[0].T, testdata.TwoHoursData[:10], true)
	large := encodePoints(testdata.TwoHoursData[0].T, testdata.TwoHoursData, true)

	decode := func(bs ...[]byte) {
		its := make([]*Iter, len(bs))
		for i, b := range bs {
			it, err := NewIterator(b)
			if err != nil {
				t.Fatal(err)
			}
			its[i] = it
		}
		active := true
		for active {
			active = false
			for _, it := range its {
				if it.Next() {
					active = true
				}
			}
		}
	}

	allocs := func(bs [][]byte) uint64 {
		runtime.GC()
		var a, b runtime.MemStats
		runtime.ReadMemStats(&a)
		decode(bs...)
		runtime.ReadMemStats(&b)
		return b.TotalAlloc - a.TotalAlloc
	}

	decode(small, large)
	decode(large, small)

	for _, bs := range [][][]byte{{small}, {large}, {small, large}, {large, small}} {
		if n := allocs(bs); n > 1024 {
			t.Errorf("decoding %d block(s) allocated %d bytes, want <= 1024", len(bs), n)
		}
	}
}

func TestRejectBadValueHeader(t *testing.T) {
	// leading=40, mbits=64 does not fit in 64 bits: the encoder could never
	// produce it, so decoding must stop with a corruption error.
	b := []byte{}
	var w bstream
	w.stream = make([]byte, 0, 16)
	w.writeBits(uint64(1000), 32) // T0
	w.writeBits(1, 14)            // first tDelta
	w.writeBits(math.Float64bits(1), 64)
	w.writeBits(0x0f, 4) // 32-bit dod follows
	w.writeBits(0, 32)   // dod = 0
	w.writeBit(one)      // value changed
	w.writeBit(one)      // new header
	w.writeBits(40, 5)   // leading
	w.writeBits(0, 6)    // mbits -> 64, leading+mbits = 104 > 64
	b = w.bytes()

	it, err := NewIterator(b)
	if err != nil {
		if !isCorrupt(err) {
			t.Fatalf("NewIterator err = %v, want corruption", err)
		}
		return
	}
	for it.Next() {
	}
	if !isCorrupt(it.Err()) {
		t.Fatalf("err = %v, want corruption", it.Err())
	}
}

func readBlock(name string) ([]byte, error) {
	return os.ReadFile(name)
}

// TestEmptyBlock checks a finished series with no points decodes as an empty
// series, and that a live series with no points iterates cleanly.
func TestEmptyBlock(t *testing.T) {
	s := New(5000)
	s.Finish()
	it, err := NewIterator(s.Bytes())
	if err != nil {
		t.Fatalf("NewIterator: %v", err)
	}
	if it.Next() {
		t.Fatal("Next() = true for empty block")
	}
	if it.Err() != nil {
		t.Fatalf("empty block err = %v, want nil", it.Err())
	}

	live := New(7000)
	it = live.Iter()
	if it.Next() {
		t.Fatal("Next() = true for empty live series")
	}
	if it.Err() != nil {
		t.Fatalf("empty live err = %v, want nil", it.Err())
	}
}

// TestLiveSeriesNoMutation checks Iter() does not modify the series buffer and
// that reading while writing still works.
func TestLiveSeriesNoMutation(t *testing.T) {
	s := New(testdata.TwoHoursData[0].T)
	for _, p := range testdata.TwoHoursData[:20] {
		s.Push(p.T, p.V)
	}
	b := s.Bytes()
	orig := append([]byte(nil), b...)

	it := s.Iter()
	if got := collect(it); len(got) != 20 || it.Err() != nil {
		t.Fatalf("iter: %d points, err %v", len(got), it.Err())
	}
	if !bytes.Equal(b, orig) {
		t.Fatal("Iter modified the series buffer")
	}

	s.Push(testdata.TwoHoursData[20].T, testdata.TwoHoursData[20].V)
	it = s.Iter()
	if got := collect(it); len(got) != 21 || it.Err() != nil {
		t.Fatalf("iter after push: %d points, err %v", len(got), it.Err())
	}
}

// TestConcurrentDecodeSameBuffer checks many goroutines can decode the same
// block concurrently: the decoder is read-only.
func TestConcurrentDecodeSameBuffer(t *testing.T) {
	b := encodePoints(testdata.TwoHoursData[0].T, testdata.TwoHoursData, true)
	want := collect(mustIter(t, b))
	done := make(chan error, 8)
	for g := 0; g < 8; g++ {
		go func() {
			for k := 0; k < 20; k++ {
				it, err := NewIterator(b)
				if err != nil {
					done <- err
					return
				}
				got := collect(it)
				if len(got) != len(want) {
					done <- errShort(len(got))
					return
				}
				for i := range got {
					if got[i] != want[i] {
						done <- errShort(i)
						return
					}
				}
			}
			done <- nil
		}()
	}
	for g := 0; g < 8; g++ {
		if err := <-done; err != nil {
			t.Fatal(err)
		}
	}
}

type errShort int

func (e errShort) Error() string { return "concurrent decode mismatch" }

// TestRandomRoundtrips checks encoding/decoding agreement on randomly shaped
// series.
func TestRandomRoundtrips(t *testing.T) {
	seed := uint32(1234)
	for trial := 0; trial < 100; trial++ {
		n := 1 + int(seed%500)
		t0 := seed &^ 0xffff
		tt := t0 + seed%16000
		first := tt
		var v float64 = 1.5
		pts := make([]point, n)
		for i := range pts {
			seed = seed*1664525 + 1013904223
			switch seed % 5 {
			case 0:
				tt += seed % 100
			case 1:
				tt += seed % 5000
			case 2:
				tt -= seed % 100
			case 3:
				tt += seed % 3
			default:
				tt += seed % 300
			}
			if tt == 0 {
				tt = 1
			}
			switch (seed >> 8) % 4 {
			case 0:
			case 1:
				v += float64(int32(seed) % 100)
			case 2:
				v = math.Float64frombits(uint64(seed)<<32 | uint64(seed))
			default:
				v = float64(seed % 1000)
			}
			pts[i] = point{tt, v}
		}
		pts[0].t = first
		s := New(t0)
		for _, p := range pts {
			s.Push(p.t, p.v)
		}
		s.Finish()
		it := mustIter(t, s.Bytes())
		i := 0
		for it.Next() {
			tt2, vv2 := it.Values()
			if i >= n || tt2 != pts[i].t || math.Float64bits(vv2) != math.Float64bits(pts[i].v) {
				t.Fatalf("trial %d point %d mismatch", trial, i)
			}
			i++
		}
		if it.Err() != nil || i != n {
			t.Fatalf("trial %d: %d/%d points, err %v", trial, i, n, it.Err())
		}
	}
}
