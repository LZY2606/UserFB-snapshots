package mkvparse

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"
)

// This file contains the hardening acceptance tests for the parser rewrite:
// error classification (ErrMalformed vs io.ErrUnexpectedEOF), reader
// equivalence, true offsets, unknown-length EOF closure, zero-length integers
// and ParseSections behaviour. All helper names carry the "hard" prefix to
// avoid colliding with other test files.

////////////////////////////////////////////////////////////////////////////////
// Recording handler and canonical event log
////////////////////////////////////////////////////////////////////////////////

type hardEvent struct {
	kind    string
	id      ElementID
	off     int64
	dataOff int64
	size    int64
	level   int
	sval    string
	ival    int64
	fval    float64
	tval    string
	bval    []byte
}

type hardRecorder struct {
	events []hardEvent
	err    error
}

func (h *hardRecorder) HandleMasterBegin(id ElementID, info ElementInfo) (bool, error) {
	h.events = append(h.events, hardEvent{kind: "begin", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level})
	return true, h.err
}

func (h *hardRecorder) HandleMasterEnd(id ElementID, info ElementInfo) error {
	h.events = append(h.events, hardEvent{kind: "end", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level})
	return h.err
}

func (h *hardRecorder) HandleString(id ElementID, v string, info ElementInfo) error {
	h.events = append(h.events, hardEvent{kind: "string", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level, sval: v})
	return h.err
}

func (h *hardRecorder) HandleInteger(id ElementID, v int64, info ElementInfo) error {
	h.events = append(h.events, hardEvent{kind: "int", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level, ival: v})
	return h.err
}

func (h *hardRecorder) HandleFloat(id ElementID, v float64, info ElementInfo) error {
	h.events = append(h.events, hardEvent{kind: "float", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level, fval: v})
	return h.err
}

func (h *hardRecorder) HandleDate(id ElementID, v time.Time, info ElementInfo) error {
	h.events = append(h.events, hardEvent{kind: "date", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level, tval: v.UTC().Format(time.RFC3339Nano)})
	return h.err
}

func (h *hardRecorder) HandleBinary(id ElementID, v []byte, info ElementInfo) error {
	b := make([]byte, len(v))
	copy(b, v)
	h.events = append(h.events, hardEvent{kind: "binary", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level, bval: b})
	return h.err
}

// hardSkipHandler skips masters whose ID is in skip.
type hardSkipHandler struct {
	hardRecorder
	skip map[ElementID]bool
}

func (h *hardSkipHandler) HandleMasterBegin(id ElementID, info ElementInfo) (bool, error) {
	h.events = append(h.events, hardEvent{kind: "begin", id: id, off: info.ElementOffset, dataOff: info.Offset, size: info.Size, level: info.Level})
	return !h.skip[id], h.err
}

////////////////////////////////////////////////////////////////////////////////
// Reader variants
////////////////////////////////////////////////////////////////////////////////

// hardChunkReader returns at most n bytes per Read. When eofWithData is set,
// the final chunk is returned together with io.EOF.
type hardChunkReader struct {
	data        []byte
	pos         int
	n           int
	eofWithData bool
}

func (r *hardChunkReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	n := r.n
	if n > len(p) {
		n = len(p)
	}
	if n > len(r.data)-r.pos {
		n = len(r.data) - r.pos
	}
	nn := copy(p[:n], r.data[r.pos:r.pos+n])
	r.pos += nn
	if r.pos >= len(r.data) && r.eofWithData {
		return nn, io.EOF
	}
	return nn, nil
}

// hardRandReader returns a deterministic pseudo-random number of bytes per
// Read (between 1 and maxChunk), exercising arbitrary short reads.
type hardRandReader struct {
	data []byte
	pos  int
	seed uint64
}

func (r *hardRandReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	r.seed = r.seed*6364136223846793005 + 1442695040888963407
	n := 1 + int((r.seed>>33)%uint64(len(p)))
	if n > len(p) {
		n = len(p)
	}
	if n > len(r.data)-r.pos {
		n = len(r.data) - r.pos
	}
	nn := copy(p[:n], r.data[r.pos:r.pos+n])
	r.pos += nn
	return nn, nil
}

func hardReaders(t *testing.T, path string, data []byte) map[string]io.Reader {
	t.Helper()
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { f.Close() })
	return map[string]io.Reader{
		"file":      f,
		"memory":    bytes.NewReader(data),
		"onebyte":   &hardChunkReader{data: data, n: 1},
		"chunk1":    &hardChunkReader{data: data, n: 1},
		"chunk2":    &hardChunkReader{data: data, n: 2},
		"chunk3":    &hardChunkReader{data: data, n: 3},
		"chunk7":    &hardChunkReader{data: data, n: 7},
		"chunk32":   &hardChunkReader{data: data, n: 32},
		"eofdata7":  &hardChunkReader{data: data, n: 7, eofWithData: true},
		"eofdata1":  &hardChunkReader{data: data, n: 1, eofWithData: true},
		"random":    &hardRandReader{data: data, seed: 42},
		"randomEOF": &hardRandReader{data: data, seed: 7},
	}
}

func hardCanonical(evs []hardEvent) []hardEvent {
	out := make([]hardEvent, len(evs))
	copy(out, evs)
	return out
}

// hardAssertReaderEquivalence parses data through every reader and asserts that the
// callback sequence and error classification are identical to the file reader.
func hardAssertReaderEquivalence(t *testing.T, path string) {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	readers := hardReaders(t, path, data)

	var refEvents []hardEvent
	var refErr error
	refH := &hardRecorder{}
	if err := Parse(readers["file"], refH); err != nil {
		refErr = err
	}
	refEvents = hardCanonical(refH.events)
	refUE := errors.Is(refErr, io.ErrUnexpectedEOF)
	refMal := errors.Is(refErr, ErrMalformed)

	for name, r := range readers {
		if name == "file" {
			continue
		}
		h := &hardRecorder{}
		err := Parse(r, h)
		ue := errors.Is(err, io.ErrUnexpectedEOF)
		mal := errors.Is(err, ErrMalformed)
		if ue != refUE || mal != refMal || (err == nil) != (refErr == nil) {
			t.Errorf("%s (%s): error classification differs: err=%v ue=%v mal=%v (ref err=%v ue=%v mal=%v)",
				filepath.Base(path), name, err, ue, mal, refErr, refUE, refMal)
		}
		if !reflect.DeepEqual(hardCanonical(h.events), refEvents) {
			t.Errorf("%s (%s): event sequence differs from file reader\nref: %s\ngot: %s",
				filepath.Base(path), name, hardFormatEvents(refEvents), hardFormatEvents(h.events))
		}
	}
}

func hardFormatEvents(evs []hardEvent) string {
	var b bytes.Buffer
	for _, e := range evs {
		fmt.Fprintf(&b, "\n  %s %s off=%d data=%d size=%d lvl=%d %q", e.kind, NameForElementID(e.id), e.off, e.dataOff, e.size, e.level, hardEventValue(e))
	}
	return b.String()
}

func hardEventValue(e hardEvent) interface{} {
	switch e.kind {
	case "string":
		return e.sval
	case "int":
		return e.ival
	case "float":
		return e.fval
	case "date":
		return e.tval
	case "binary":
		return fmt.Sprintf("%x", e.bval)
	default:
		return ""
	}
}

////////////////////////////////////////////////////////////////////////////////
// Error classification: ErrMalformed
////////////////////////////////////////////////////////////////////////////////

func TestHardErrMalformedIsExportedSentinel(t *testing.T) {
	if ErrMalformed == nil {
		t.Fatal("ErrMalformed must be a non-nil exported error")
	}
	if !errors.Is(ErrMalformed, ErrMalformed) {
		t.Fatal("ErrMalformed must be usable with errors.Is")
	}
}

func TestHardMalformedStructures(t *testing.T) {
	cases := map[string][]byte{
		"ID first byte zero":          {0x00, 0x00, 0x00},
		"ID longer than 4 bytes":      {0x08, 0xAA, 0xBB, 0xCC, 0xDD},
		"ID all-one reserved 1 byte":  {0xFF},
		"ID all-one reserved 2 bytes": {0x7F, 0xFF},
		"ID all-one reserved 3 bytes": {0x3F, 0xFF, 0xFF},
		"ID all-one reserved 4 bytes": {0x1F, 0xFF, 0xFF, 0xFF},
		"size first byte zero":        {0xE7, 0x00, 0x01},
		"integer wider than 8":        append([]byte{0xE7, 0x89}, make([]byte, 9)...),
		"float size 3":                {0x44, 0x89, 0x83, 0x00, 0x00, 0x00},
		"date size 9":                 append([]byte{0x44, 0x61, 0x89}, make([]byte, 9)...),
		"non-master unknown length":   {0xA3, 0xFF, 0x01, 0x02},
		"child crosses parent end": {
			0x1F, 0x43, 0xB6, 0x75, 0x84, // Cluster, known size 4
			0xE7, 0x81, 0x00, // Timecode (3 bytes)
			0xA3, 0x82, 0xAA, 0xBB, // SimpleBlock claims 2 bytes but parent has no room
		},
		"PB size on binary": {
			0xA3, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x02, 0x03, 0x04,
		},
	}
	for name, data := range cases {
		name, data := name, data
		t.Run(name, func(t *testing.T) {
			h := &hardRecorder{}
			err := Parse(bytes.NewReader(data), h)
			if err == nil {
				t.Fatalf("expected error, got nil; events: %s", hardFormatEvents(h.events))
			}
			if !errors.Is(err, ErrMalformed) {
				t.Fatalf("expected errors.Is(err, ErrMalformed), got %v", err)
			}
			if errors.Is(err, io.ErrUnexpectedEOF) {
				t.Fatalf("malformed structure must not classify as unexpected EOF: %v", err)
			}
		})
	}
}

func TestHardTruncationIsUnexpectedEOF(t *testing.T) {
	cases := map[string][]byte{
		"integer data cut mid-element": {0xE7, 0x88, 0x01, 0x02, 0x03}, // size 8, 3 present
		"binary data cut mid-element":  {0xA3, 0x88, 0x01, 0x02},       // size 8, 2 present
		"header continuation cut":      {0x1A, 0x45},                   // 4-byte ID, 2 present
		"known parent declared end": {
			0x18, 0x53, 0x80, 0x67, 0x8A, // Segment size 10
			0x15, 0x49, 0xA9, 0x66, 0x83, 0x01, 0x02, // Info header + partial
		},
	}
	for name, data := range cases {
		name, data := name, data
		t.Run(name, func(t *testing.T) {
			h := &hardRecorder{}
			err := Parse(bytes.NewReader(data), h)
			if err == nil {
				t.Fatal("expected truncation error")
			}
			if !errors.Is(err, io.ErrUnexpectedEOF) {
				t.Fatalf("expected errors.Is(err, io.ErrUnexpectedEOF), got %v", err)
			}
			if errors.Is(err, ErrMalformed) {
				t.Fatalf("truncation must not be ErrMalformed: %v", err)
			}
		})
	}
}

// Truncation inside a master the handler explicitly skips must still error.
func TestHardTruncationWhileSkipped(t *testing.T) {
	data := []byte{
		0x1F, 0x43, 0xB6, 0x75, 0x8A, // Cluster known size 10
		0xE7, // only one payload byte present
	}
	h := &hardSkipHandler{skip: map[ElementID]bool{ClusterElement: true}}
	err := Parse(bytes.NewReader(data), h)
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("expected io.ErrUnexpectedEOF for truncated skipped cluster, got %v", err)
	}

	// Same bytes through a byte-at-a-time reader must behave identically.
	h2 := &hardSkipHandler{skip: map[ElementID]bool{ClusterElement: true}}
	err2 := Parse(&hardChunkReader{data: data, n: 1}, h2)
	if !errors.Is(err2, io.ErrUnexpectedEOF) {
		t.Fatalf("expected io.ErrUnexpectedEOF on stream reader, got %v", err2)
	}
}

// A huge declared size on a tiny input must return an error quickly and must
// not panic or allocate the claimed size.
func TestHardHugeSizeNoPanic(t *testing.T) {
	data := []byte{0xA3, 0xFF, 0x01, 0x02, 0x03, 0x04} // non-master all-ones -> malformed
	done := make(chan struct{})
	var err error
	go func() {
		defer close(done)
		defer func() {
			if r := recover(); r != nil {
				err = fmt.Errorf("panic: %v", r)
			}
		}()
		h := &hardRecorder{}
		err = Parse(bytes.NewReader(data), h)
	}()
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("parser hung on huge size")
	}
	if err == nil {
		t.Fatal("expected error for huge/unknown size")
	}
}

////////////////////////////////////////////////////////////////////////////////
// Provided damaged samples
////////////////////////////////////////////////////////////////////////////////

func TestHardDamagedSamplesClassification(t *testing.T) {
	dir := "testdata/damaged"
	cutShort := filepath.Join(dir, "cut-short.webm")
	liveCut := filepath.Join(dir, "live-cut.webm")
	oversized := filepath.Join(dir, "oversized-block.webm")
	emptyRef := filepath.Join(dir, "empty-ref.webm")
	private := filepath.Join(dir, "private-element.webm")

	for _, path := range []string{cutShort, liveCut, oversized, emptyRef, private} {
		hardAssertReaderEquivalence(t, path)
	}

	// cut-short and live-cut are truncated inside declared elements.
	for _, path := range []string{cutShort, liveCut} {
		h := &hardRecorder{}
		err := ParsePath(path, h)
		if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Errorf("%s: expected ErrUnexpectedEOF, got %v", filepath.Base(path), err)
		}
	}

	// oversized-block has a known-size child crossing its parent's end.
	h := &hardRecorder{}
	err := ParsePath(oversized, h)
	if !errors.Is(err, ErrMalformed) {
		t.Fatalf("oversized-block: expected ErrMalformed, got %v", err)
	}

	// empty-ref is actually valid: it ends with a zero-length ReferenceBlock.
	h = &hardRecorder{}
	if err := ParsePath(emptyRef, h); err != nil {
		t.Fatalf("empty-ref should parse ok, got %v", err)
	}
	var begins, ends int
	var refZero *hardEvent
	for i := range h.events {
		e := &h.events[i]
		switch e.kind {
		case "begin":
			begins++
		case "end":
			ends++
			if e.id == BlockGroupElement {
				// BlockGroup end must carry the true offset of its ID (95).
				if e.off != 95 || e.dataOff != 97 || e.size != 10 {
					t.Errorf("BlockGroup end info wrong: %+v", *e)
				}
			}
		case "int":
			if e.id == ReferenceBlockElement {
				refZero = e
			}
		}
	}
	if begins != ends {
		t.Fatalf("unbalanced callbacks: %d begin vs %d end", begins, ends)
	}
	if refZero == nil || refZero.ival != 0 || refZero.size != 0 || refZero.off != 105 || refZero.dataOff != 107 {
		t.Fatalf("zero-length ReferenceBlock mishandled: %+v", refZero)
	}

	// private-element.webm contains a valid-but-unknown private ID (0x5F5F)
	// which must be skipped by length with no callback; the real Title follows
	// at the true offset.
	h = &hardRecorder{}
	if err := ParsePath(private, h); err != nil {
		t.Fatalf("private-element should parse ok, got %v", err)
	}
	if len(h.events) != 30 {
		t.Fatalf("private-element: expected 30 events, got %d: %s", len(h.events), hardFormatEvents(h.events))
	}
	var sawPrivate, sawTitle bool
	for _, e := range h.events {
		if e.id == ElementID(0x5F5F) {
			sawPrivate = true
		}
		if e.id == TitleElement && e.kind == "string" {
			sawTitle = true
			if e.sval != "with private element" {
				t.Errorf("title value = %q", e.sval)
			}
			if e.off != 58 || e.dataOff != 61 || e.size != 20 {
				t.Errorf("title offsets wrong: off=%d dataOff=%d size=%d", e.off, e.dataOff, e.size)
			}
		}
	}
	if sawPrivate {
		t.Error("unknown private ID must not produce a callback")
	}
	if !sawTitle {
		t.Error("title event missing after private element")
	}
}

////////////////////////////////////////////////////////////////////////////////
// Healthy files and reader equivalence
////////////////////////////////////////////////////////////////////////////////

func TestHardExampleMkvReaderEquivalence(t *testing.T) {
	path := "testdata/example.mkv"
	hardAssertReaderEquivalence(t, path)

	h := &hardRecorder{}
	if err := ParsePath(path, h); err != nil {
		t.Fatal(err)
	}
	if len(h.events) != 111 {
		t.Fatalf("example.mkv: expected 111 events, got %d", len(h.events))
	}
	var title string
	var begins, ends int
	for _, e := range h.events {
		switch e.kind {
		case "begin":
			begins++
		case "end":
			ends++
		case "string":
			if e.id == TitleElement {
				title = e.sval
			}
		}
	}
	if title != "Awesome Movie" {
		t.Errorf("title = %q", title)
	}
	if begins != 27 || ends != 27 {
		t.Errorf("expected 27/27 begin/end, got %d/%d", begins, ends)
	}
}

func TestHardCoverAndLiveJunkEquivalence(t *testing.T) {
	hardAssertReaderEquivalence(t, "testdata/example-cover.mkv")
	// example-live+junk.mkv contains a raw 0x0A padding run that is not a valid
	// <=4-byte ID; the strict parser must report ErrMalformed on every reader.
	hardAssertReaderEquivalence(t, "testdata/example-live+junk.mkv")
	h := &hardRecorder{}
	err := ParsePath("testdata/example-live+junk.mkv", h)
	if !errors.Is(err, ErrMalformed) {
		t.Fatalf("live+junk: expected ErrMalformed, got %v", err)
	}
}

////////////////////////////////////////////////////////////////////////////////
// Unknown-length elements ending at EOF on a boundary
////////////////////////////////////////////////////////////////////////////////

func hardVSize(n uint64) []byte {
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

func hardEl(id []byte, payload ...[]byte) []byte {
	p := bytes.Join(payload, nil)
	return bytes.Join([][]byte{id, hardVSize(uint64(len(p))), p}, nil)
}

func TestHardUnknownLengthEOFClosesMasters(t *testing.T) {
	// Segment(unknown) > Cluster(unknown) > Timecode + complete SimpleBlock,
	// ending exactly at the end of the stream.
	frame := []byte{0x81, 0x00, 0x00, 0x80, 0x01, 0x02, 0x03}
	cluster := hardEl([]byte{0x1F, 0x43, 0xB6, 0x75},
		hardEl([]byte{0xE7}, []byte{0x00}),
		hardEl([]byte{0xA3}, frame),
	)
	// Force the cluster and segment size to the all-ones unknown encoding.
	clusterUnknown := append([]byte{0x1F, 0x43, 0xB6, 0x75, 0xFF}, cluster[5:]...)
	segmentUnknown := append([]byte{0x18, 0x53, 0x80, 0x67, 0xFF}, clusterUnknown...)

	for _, r := range []io.Reader{bytes.NewReader(segmentUnknown), &hardChunkReader{data: segmentUnknown, n: 1}} {
		h := &hardRecorder{}
		err := Parse(r, h)
		if err != nil {
			t.Fatalf("clean EOF at boundary must parse ok, got %v", err)
		}
		var segBegin, segEnd, clBegin, clEnd int
		for _, e := range h.events {
			switch {
			case e.kind == "begin" && e.id == SegmentElement:
				segBegin++
				if e.size != -1 {
					t.Errorf("Segment info.Size = %d, want -1", e.size)
				}
			case e.kind == "end" && e.id == SegmentElement:
				segEnd++
				if e.size != -1 {
					t.Errorf("Segment end info.Size = %d, want -1", e.size)
				}
			case e.kind == "begin" && e.id == ClusterElement:
				clBegin++
				if e.size != -1 {
					t.Errorf("Cluster info.Size = %d, want -1", e.size)
				}
			case e.kind == "end" && e.id == ClusterElement:
				clEnd++
			}
		}
		if segBegin != 1 || segEnd != 1 {
			t.Errorf("Segment callbacks not paired: begin=%d end=%d", segBegin, segEnd)
		}
		if clBegin != 1 || clEnd != 1 {
			t.Errorf("Cluster callbacks not paired: begin=%d end=%d", clBegin, clEnd)
		}
	}
}

// Unknown-length Segment followed by a known-size sibling-less EOF.
func TestHardUnknownSegmentEOF(t *testing.T) {
	info := hardEl([]byte{0x15, 0x49, 0xA9, 0x66},
		hardEl([]byte{0x7B, 0xA9}, []byte("x")),
	)
	data := append([]byte{0x18, 0x53, 0x80, 0x67, 0xFF}, info...)
	h := &hardRecorder{}
	if err := Parse(&hardChunkReader{data: data, n: 1}, h); err != nil {
		t.Fatal(err)
	}
	var segEnds int
	for _, e := range h.events {
		if e.kind == "end" && e.id == SegmentElement {
			segEnds++
		}
	}
	if segEnds != 1 {
		t.Fatalf("expected one Segment end, got %d", segEnds)
	}
}

////////////////////////////////////////////////////////////////////////////////
// Zero-length integers and unknown-ID skipping
////////////////////////////////////////////////////////////////////////////////

func TestHardZeroLengthIntegerIsZero(t *testing.T) {
	// E7 80: Timecode with a zero-length integer payload.
	h := &hardRecorder{}
	if err := Parse(bytes.NewReader([]byte{0xE7, 0x80}), h); err != nil {
		t.Fatal(err)
	}
	var found bool
	for _, e := range h.events {
		if e.kind == "int" && e.id == TimecodeElement {
			found = true
			if e.ival != 0 || e.size != 0 {
				t.Fatalf("zero-length int = %d size=%d", e.ival, e.size)
			}
		}
	}
	if !found {
		t.Fatal("Timecode callback missing")
	}
}

func TestHardUnknownIDSkippedByLength(t *testing.T) {
	// Unknown 4-byte ID with a 6-byte payload (two Timecodes): no callbacks
	// for the unknown element, parse succeeds and all bytes are consumed.
	data := []byte{
		0x1A, 0x45, 0xDF, 0xA4, 0x86,
		0xE7, 0x81, 0x03,
		0xE7, 0x81, 0x03,
	}
	h := &hardRecorder{}
	if err := Parse(bytes.NewReader(data), h); err != nil {
		t.Fatal(err)
	}
	if len(h.events) != 0 {
		t.Fatalf("unknown ID must produce no callbacks, got %s", hardFormatEvents(h.events))
	}
}

////////////////////////////////////////////////////////////////////////////////
// Handler errors pass through unchanged
////////////////////////////////////////////////////////////////////////////////

func TestHardHandlerErrorPassthrough(t *testing.T) {
	sentinel := errors.New("hard-handler-sentinel")
	h := &hardRecorder{err: sentinel}
	data := hardEl([]byte{0x15, 0x49, 0xA9, 0x66}, hardEl([]byte{0x7B, 0xA9}, []byte("x")))
	err := Parse(bytes.NewReader(data), h)
	if err != sentinel {
		t.Fatalf("handler error must be returned as-is, got %v", err)
	}
}

////////////////////////////////////////////////////////////////////////////////
// ParseSections behaviour
////////////////////////////////////////////////////////////////////////////////

type hardTitleHandler struct {
	DefaultHandler
	title string
}

func (h *hardTitleHandler) HandleString(id ElementID, v string, info ElementInfo) error {
	if id == TitleElement {
		h.title = v
	}
	return nil
}

func TestHardParseSectionsInfo(t *testing.T) {
	f, err := os.Open("testdata/example.mkv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	h := &hardTitleHandler{}
	if err := ParseSections(f, h, InfoElement); err != nil {
		t.Fatal(err)
	}
	if h.title != "Awesome Movie" {
		t.Fatalf("title = %q", h.title)
	}
}

func TestHardParseSectionsTags(t *testing.T) {
	f, err := os.Open("testdata/example.mkv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	h := NewTagsHandler()
	if err := ParseSections(f, h, TagsElement); err != nil {
		t.Fatal(err)
	}
	if got := h.Tags()[Tag_Artist]; got != "John Doe" {
		t.Fatalf("artist = %q", got)
	}
}

func TestHardParseSectionsCover(t *testing.T) {
	f, err := os.Open("testdata/example-cover.mkv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	h := &CoverHandler{}
	if err := ParseSections(f, h, AttachmentsElement); err != nil {
		t.Fatal(err)
	}
	if h.MIMEType != "image/jpeg" || len(h.Data) != 41363 {
		t.Fatalf("cover = %q %d bytes", h.MIMEType, len(h.Data))
	}
}

////////////////////////////////////////////////////////////////////////////////
// Benchmark scaffolding (synthetic ~3 MB recording)
////////////////////////////////////////////////////////////////////////////////

func hardSynthBytes(b *testing.B) []byte {
	b.Helper()
	var clusters [][]byte
	for c := 0; c < 80; c++ {
		parts := [][]byte{hardEl([]byte{0xE7}, []byte{byte(c * 1000 >> 8), byte(c * 1000)})}
		for blk := 0; blk < 700; blk++ {
			frame := make([]byte, 20+((c+blk)%64))
			frame[0] = 0x81
			frame[3] = 0x80
			for i := 4; i < len(frame); i++ {
				frame[i] = byte((c*31 + blk*7 + i*13) & 0xff)
			}
			parts = append(parts, hardEl([]byte{0xA3}, frame))
		}
		clusters = append(clusters, hardEl([]byte{0x1F, 0x43, 0xB6, 0x75}, parts...))
	}
	header := hardEl([]byte{0x1A, 0x45, 0xDF, 0xA3}, hardEl([]byte{0x42, 0x82}, []byte("matroska")))
	info := hardEl([]byte{0x15, 0x49, 0xA9, 0x66},
		hardEl([]byte{0x2A, 0xD7, 0xB1}, []byte{0x0F, 0x42, 0x40}),
		hardEl([]byte{0x7B, 0xA9}, []byte("synthetic")),
	)
	segment := hardEl([]byte{0x18, 0x53, 0x80, 0x67}, append([][]byte{info}, clusters...)...)
	return append(header, segment...)
}

type hardBenchHandler struct {
	DefaultHandler
	skip bool
}

func (h *hardBenchHandler) HandleMasterBegin(id ElementID, info ElementInfo) (bool, error) {
	return !(h.skip && id == ClusterElement), nil
}

func BenchmarkHardParseFull(b *testing.B) {
	data := hardSynthBytes(b)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(bytes.NewReader(data), &hardBenchHandler{}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkHardParseSkipClusters(b *testing.B) {
	data := hardSynthBytes(b)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(bytes.NewReader(data), &hardBenchHandler{skip: true}); err != nil {
			b.Fatal(err)
		}
	}
}
