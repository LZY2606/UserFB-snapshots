package positionverify_test

import (
	"bytes"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"testing"

	"github.com/orisano/gosax"
)

// ---- chunk readers that deliver input the way a network stream does ----

// byteReader delivers exactly one byte per Read.
type byteAtATimeReader struct {
	b   []byte
	pos int
}

func (r *byteAtATimeReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.b) {
		return 0, io.EOF
	}
	p[0] = r.b[r.pos]
	r.pos++
	return 1, nil
}

// fixedChunkReader delivers at most n bytes per Read.
type fixedChunkReader struct {
	b   []byte
	n   int
	pos int
}

func (r *fixedChunkReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.b) {
		return 0, io.EOF
	}
	n := r.n
	if n > len(p) {
		n = len(p)
	}
	if rem := len(r.b) - r.pos; n > rem {
		n = rem
	}
	copy(p, r.b[r.pos:r.pos+n])
	r.pos += n
	return n, nil
}

// randomChunkReader delivers 1..max bytes per Read using a fixed seed.
type randomChunkReader struct {
	b   []byte
	rng *rand.Rand
	max int
	pos int
}

func (r *randomChunkReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.b) {
		return 0, io.EOF
	}
	n := 1 + r.rng.Intn(r.max)
	if n > len(p) {
		n = len(p)
	}
	if rem := len(r.b) - r.pos; n > rem {
		n = rem
	}
	copy(p, r.b[r.pos:r.pos+n])
	r.pos += n
	return n, nil
}

// ---- recorded event ----

type posRecord struct {
	typ       uint8
	b         string
	off       int64
	line, col int
}

func collectPositions(t *testing.T, r io.Reader, bufKind int, sc bool) []posRecord {
	t.Helper()
	var x *gosax.Reader
	switch bufKind {
	case 0: // default 2 MiB buffer
		x = gosax.NewReader(r)
	case -1: // NewReaderBuf with a pre-sized slice whose len equals cap
		buf := make([]byte, 512)
		x = gosax.NewReaderBuf(r, buf)
	default:
		x = gosax.NewReaderSize(r, bufKind)
	}
	x.EmitSelfClosingTag = sc
	var out []posRecord
	for {
		e, err := x.Event()
		if err != nil {
			t.Fatalf("Event() error: %v", err)
		}
		line, col := x.InputPos()
		out = append(out, posRecord{
			typ:  e.Type(),
			b:    string(e.Bytes),
			off:  x.InputOffset(),
			line: line,
			col:  col,
		})
		if e.Type() == gosax.EventEOF {
			return out
		}
	}
}

// oraclePos computes the documented position of a cursor at byte offset off
// in doc: lines count '\n' (1-based) and columns are 1-based byte columns.
func oraclePos(doc []byte, off int64) (line, col int) {
	o := int(off)
	prefix := doc[:o]
	line = 1 + bytes.Count(prefix, []byte{'\n'})
	if i := bytes.LastIndexByte(prefix, '\n'); i >= 0 {
		col = o - i
	} else {
		col = o + 1
	}
	return line, col
}

// checkSemantics verifies that every reported offset points just past the
// event bytes and that line/column match an independent linear scan of
// the original document. The synthetic End emitted for a self-closing tag
// with EmitSelfClosingTag duplicates the preceding Start bytes and does
// not advance the cursor again. Record offsets are monotonic, so the
// oracle walks the document once.
func checkSemantics(t *testing.T, doc []byte, recs []posRecord, sc bool) {
	t.Helper()
	var end int64
	oracleLine, oracleCol := 1, 1 // position at byte offset 0
	scanned := 0
	for i, w := range recs {
		if w.typ == gosax.EventEOF {
			break
		}
		dupSelfCloseEnd := sc && i > 0 && w.typ == gosax.EventEnd &&
			recs[i-1].typ == gosax.EventStart && w.b == recs[i-1].b
		if !dupSelfCloseEnd {
			end += int64(len(w.b))
		}
		if w.off != end {
			t.Errorf("event %d (%q type=%d): InputOffset=%d, want end-of-event %d", i, w.b, w.typ, w.off, end)
		}
		for scanned < int(w.off) {
			if doc[scanned] == '\n' {
				oracleLine++
				oracleCol = 1
			} else {
				oracleCol++
			}
			scanned++
		}
		if w.line != oracleLine || w.col != oracleCol {
			t.Errorf("event %d (%q type=%d, off=%d): InputPos=(%d,%d), want (%d,%d)",
				i, w.b, w.typ, w.off, w.line, w.col, oracleLine, oracleCol)
		}
	}
}

func compareRecords(t *testing.T, want, got []posRecord, label string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("%s: event count %d, want %d", label, len(got), len(want))
	}
	for i := range want {
		if got[i] != want[i] {
			t.Errorf("%s: event %d mismatch\n  whole: %+v\n  split: %+v", label, i, want[i], got[i])
			return
		}
	}
}

// ---- document battery ----

const multilineDoc = `<?xml version="1.0" encoding="UTF-8"?>
<root>
  <element
    foo="bar"
    baz='qux'
    >
    text
  </element>
  <self/>
</root>
`

const richDoc = `<?xml version="1.0"?>
<root a="1" b='2'>
  <text>hello &amp; goodbye</text>
  <cdata><![CDATA[<raw> & data]]></cdata>
  <!-- a comment with a > inside -->
  <?pi target data?>
  <deep><nested/><nested attr="x>y"/></deep>
</root>`

const dtdDoc = `<?xml version="1.0"?>
<!DOCTYPE catalog PUBLIC "-//Example//DTD Catalog//EN" "https://example.invalid/catalog.dtd" [
  <!-- subset comment with a > character -->
  <?app-config mode="fast" threshold="a>b"?>
  <!ELEMENT catalog (item+)>
  <!ELEMENT item (name, price)>
  <!ATTLIST item id ID #REQUIRED status (ok|held) "ok">
  <!ENTITY weird "a>b<c">
]>
<catalog><item id="1" status="ok"><name>Widget</name><price>1.25</price><tag k="sale"/><stock/></item></catalog>`

const crlfDoc = "<?xml version=\"1.0\"?>\r\n<root>\r\n  <a>x</a>\r\n<b/>\r\n</root>\r\n"

func TestPositionSemanticsAndSplitParity(t *testing.T) {
	docs := map[string][]byte{
		"simple":    []byte(`<root><a>x</a><b/></root>`),
		"multiline": []byte(multilineDoc),
		"rich":      []byte(richDoc),
		"dtd":       []byte(dtdDoc),
		"crlf":      []byte(crlfDoc),
	}

	strategies := []struct {
		name string
		read func(doc []byte) io.Reader
		buf  int
	}{
		{"byte", func(d []byte) io.Reader { return &byteAtATimeReader{b: d} }, 64},
		{"chunk2", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 2} }, 1},
		{"chunk3", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 3} }, 64},
		{"chunk7", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 7} }, 4096},
		{"chunk64", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 64} }, 64},
		{"chunk4096", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 4096} }, 0},
		{"random1", func(d []byte) io.Reader { return &randomChunkReader{b: d, rng: rand.New(rand.NewSource(1)), max: 1} }, 64},
		{"random3", func(d []byte) io.Reader { return &randomChunkReader{b: d, rng: rand.New(rand.NewSource(2)), max: 3} }, 64},
		{"random8", func(d []byte) io.Reader { return &randomChunkReader{b: d, rng: rand.New(rand.NewSource(3)), max: 8} }, 64},
		{"random64", func(d []byte) io.Reader { return &randomChunkReader{b: d, rng: rand.New(rand.NewSource(4)), max: 64} }, 64},
		{"random512", func(d []byte) io.Reader { return &randomChunkReader{b: d, rng: rand.New(rand.NewSource(5)), max: 512} }, 64},
		{"newreaderbuf", func(d []byte) io.Reader { return &fixedChunkReader{b: d, n: 1} }, -1},
		{"bigbuf", func(d []byte) io.Reader { return &byteAtATimeReader{b: d} }, 1 << 20},
	}

	for name, doc := range docs {
		for _, sc := range []bool{false, true} {
			want := collectPositions(t, bytes.NewReader(doc), 0, sc)
			checkSemantics(t, doc, want, sc)
			for _, st := range strategies {
				got := collectPositions(t, st.read(doc), st.buf, sc)
				checkSemantics(t, doc, got, sc)
				compareRecords(t, want, got, fmt.Sprintf("%s/sc=%v/%s", name, sc, st.name))
			}
		}
	}
}

// TestPosReplaySamples runs the same randomized whole-vs-split comparison as
// examples/posreplay against every shipped sample, including the inline DTD.
func TestPosReplaySamples(t *testing.T) {
	files, err := filepath.Glob(filepath.Join("..", "examples", "posreplay", "testdata", "*.xml"))
	if err != nil {
		t.Fatal(err)
	}
	if len(files) == 0 {
		t.Fatal("no sample files found")
	}
	for _, f := range files {
		doc, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		for _, sc := range []bool{false, true} {
			want := collectPositions(t, bytes.NewReader(doc), 0, sc)
			checkSemantics(t, doc, want, sc)
			rng := rand.New(rand.NewSource(1))
			for i := 0; i < 60; i++ {
				max := []int{1, 3, 8, 64, 512}[i%5]
				got := collectPositions(t, &randomChunkReader{b: doc, rng: rng, max: max}, 64, sc)
				checkSemantics(t, doc, got, sc)
				compareRecords(t, want, got, fmt.Sprintf("%s/sc=%v/iter=%d/max=%d", filepath.Base(f), sc, i, max))
			}
		}
	}
}

// TestDTDIsOneEventUnderFragmentation ensures an inline DTD with an internal
// subset is returned as a single EventDocType whose bytes are the whole
// declaration, even with one-byte reads.
func TestDTDIsOneEventUnderFragmentation(t *testing.T) {
	doc := []byte(dtdDoc)
	for _, sc := range []bool{false, true} {
		whole := collectPositions(t, bytes.NewReader(doc), 0, sc)
		split := collectPositions(t, &byteAtATimeReader{b: doc}, 64, sc)
		compareRecords(t, whole, split, "dtd byte-at-a-time")

		var docType *posRecord
		for i := range split {
			if split[i].typ == gosax.EventDocType {
				if docType != nil {
					t.Fatalf("more than one DocType event: %q and %q", docType.b, split[i].b)
				}
				rec := split[i]
				docType = &rec
			}
		}
		if docType == nil {
			t.Fatal("no EventDocType returned")
		}
		wantPrefix := "<!DOCTYPE catalog"
		wantSuffix := "]>"
		if !bytes.HasPrefix([]byte(docType.b), []byte(wantPrefix)) || !bytes.HasSuffix([]byte(docType.b), []byte(wantSuffix)) {
			t.Fatalf("DocType bytes = %q, want full declaration %q...%q", docType.b, wantPrefix, wantSuffix)
		}
		// The DocType event ends right after the closing '>'.
		if !bytes.HasSuffix(doc[:docType.off], []byte(">")) {
			t.Fatalf("DocType offset %d does not end on '>'", docType.off)
		}
		line, col := oraclePos(doc, docType.off)
		if docType.line != line || docType.col != col {
			t.Fatalf("DocType pos=(%d,%d), want (%d,%d)", docType.line, docType.col, line, col)
		}
	}
}

// TestReaderResetPosition ensures Reset reinitializes position tracking so a
// pooled Reader reports positions of the new document from offset zero.
func TestReaderResetPosition(t *testing.T) {
	x := gosax.NewReader(bytes.NewReader([]byte("<a>first</a>")))
	for {
		e, err := x.Event()
		if err != nil {
			t.Fatal(err)
		}
		if e.Type() == gosax.EventEOF {
			break
		}
	}

	doc2 := []byte("<root>\n  <b>second</b>\n</root>")
	x.Reset(bytes.NewReader(doc2))
	var recs []posRecord
	for {
		e, err := x.Event()
		if err != nil {
			t.Fatal(err)
		}
		l, c := x.InputPos()
		recs = append(recs, posRecord{typ: e.Type(), b: string(e.Bytes), off: x.InputOffset(), line: l, col: c})
		if e.Type() == gosax.EventEOF {
			break
		}
	}
	checkSemantics(t, doc2, recs, false)
	for _, r := range recs {
		switch r.b {
		case "<root>":
			if r.line != 1 || r.col != 7 || r.off != 6 {
				t.Fatalf("after reset <root>: got off=%d (%d,%d), want off=6 (1,7)", r.off, r.line, r.col)
			}
		case "<b>":
			if r.line != 2 || r.col != 6 || r.off != 12 {
				t.Fatalf("after reset <b>: got off=%d (%d,%d), want off=12 (2,6)", r.off, r.line, r.col)
			}
		}
	}
}
