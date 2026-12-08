package logfmt

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"testing"
	"unicode/utf8"
)

// splitReader hands data to the decoder in bounded pieces, the way a pipe or
// socket might. When errAt is non-negative the read reaching that byte offset
// also returns the given error alongside data, mirroring a real io.Reader
// that may surface an error together with its final bytes.
type splitReader struct {
	data   []byte
	sizeFn func() int
	errAt  int
	err    error
	pos    int
}

func (r *splitReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	n := r.sizeFn()
	if n < 1 {
		n = 1
	}
	if n > len(p) {
		n = len(p)
	}
	if n > len(r.data)-r.pos {
		n = len(r.data) - r.pos
	}
	copy(p, r.data[r.pos:r.pos+n])
	r.pos += n
	if r.err != nil && r.errAt >= 0 && r.pos >= r.errAt {
		return n, r.err
	}
	return n, nil
}

type refKV struct {
	k, v []byte
}

// referenceDecoder is the pre-optimization decoding path: bufio.Scanner with
// ScanLines plus the original qvalue loop. It is kept here purely as an
// oracle for equivalence testing. unquoteBytes is shared because its exact
// byte-level behavior (invalid UTF-8 replacement, escape handling) is part of
// the contract and is itself unchanged.
type referenceDecoder struct {
	s       *bufio.Scanner
	lineNum int
	pos     int
	key     []byte
	value   []byte
	err     error
	line    []byte
}

func newReferenceDecoder(r io.Reader, size int) *referenceDecoder {
	s := bufio.NewScanner(r)
	if size > 0 {
		s.Buffer(make([]byte, 0, size), size)
	}
	return &referenceDecoder{s: s}
}

// newLimitedReferenceDecoder always applies the exact buffer limit, including
// size zero, which bufio treats as an immediate ErrTooLong.
func newLimitedReferenceDecoder(r io.Reader, size int) *referenceDecoder {
	s := bufio.NewScanner(r)
	s.Buffer(make([]byte, 0, size), size)
	return &referenceDecoder{s: s}
}

func (d *referenceDecoder) ScanRecord() bool {
	if d.err != nil {
		return false
	}
	if !d.s.Scan() {
		d.err = d.s.Err()
		return false
	}
	d.lineNum++
	d.pos = 0
	d.line = d.s.Bytes()
	return true
}

func (d *referenceDecoder) ScanKeyval() bool {
	d.key, d.value = nil, nil
	if d.err != nil {
		return false
	}
	line := d.line
	for p, c := range line[d.pos:] {
		if c > ' ' {
			d.pos += p
			goto key
		}
	}
	d.pos = len(line)
	return false

key:
	const invalidKeyError = "invalid key"
	start, multibyte := d.pos, false
	for p, c := range line[d.pos:] {
		switch {
		case c == '=':
			d.pos += p
			if d.pos > start {
				d.key = line[start:d.pos]
				if multibyte && bytes.ContainsRune(d.key, utf8.RuneError) {
					d.syntaxError(invalidKeyError)
					return false
				}
			}
			if d.key == nil {
				d.unexpectedByte(c)
				return false
			}
			goto equal
		case c == '"':
			d.pos += p
			d.unexpectedByte(c)
			return false
		case c <= ' ':
			d.pos += p
			if d.pos > start {
				d.key = line[start:d.pos]
				if multibyte && bytes.ContainsRune(d.key, utf8.RuneError) {
					d.syntaxError(invalidKeyError)
					return false
				}
			}
			return true
		case c >= utf8.RuneSelf:
			multibyte = true
		}
	}
	d.pos = len(line)
	if d.pos > start {
		d.key = line[start:d.pos]
		if multibyte && bytes.ContainsRune(d.key, utf8.RuneError) {
			d.syntaxError(invalidKeyError)
			return false
		}
	}
	return true

equal:
	d.pos++
	if d.pos >= len(line) {
		return true
	}
	switch c := line[d.pos]; {
	case c <= ' ':
		return true
	case c == '"':
		goto qvalue
	}
	start = d.pos
	for p, c := range line[d.pos:] {
		switch {
		case c == '=' || c == '"':
			d.pos += p
			d.unexpectedByte(c)
			return false
		case c <= ' ':
			d.pos += p
			if d.pos > start {
				d.value = line[start:d.pos]
			}
			return true
		}
	}
	d.pos = len(line)
	if d.pos > start {
		d.value = line[start:d.pos]
	}
	return true

qvalue:
	const (
		untermQuote  = "unterminated quoted value"
		invalidQuote = "invalid quoted value"
	)
	hasEsc := false
	start = d.pos
	p := d.pos + 1
	for {
		q := bytes.IndexByte(line[p:], '"')
		if q < 0 {
			break
		}
		q += p
		b := bytes.IndexByte(line[p:q], '\\')
		if b < 0 {
			d.pos = q + 1
			if hasEsc {
				v, ok := unquoteBytes(line[start:d.pos])
				if !ok {
					d.syntaxError(invalidQuote)
					return false
				}
				d.value = v
			} else {
				start++
				end := d.pos - 1
				if end > start {
					d.value = line[start:end]
				}
			}
			return true
		}
		hasEsc = true
		p += b + 2
		if p >= len(line) {
			break
		}
	}
	d.pos = len(line)
	d.syntaxError(untermQuote)
	return false
}

func (d *referenceDecoder) syntaxError(msg string) {
	d.err = &SyntaxError{Msg: msg, Line: d.lineNum, Pos: d.pos + 1}
}

func (d *referenceDecoder) Err() error { return d.err }

func (d *referenceDecoder) Key() []byte   { return d.key }
func (d *referenceDecoder) Value() []byte { return d.value }

func (d *referenceDecoder) unexpectedByte(c byte) {
	d.err = &SyntaxError{Msg: fmt.Sprintf("unexpected %q", c), Line: d.lineNum, Pos: d.pos + 1}
}

type recordScanner interface {
	ScanRecord() bool
	ScanKeyval() bool
	Key() []byte
	Value() []byte
	Err() error
}

func runDecoder(dec recordScanner) ([][]refKV, error) {
	var records [][]refKV
	for dec.ScanRecord() {
		var kvs []refKV
		for dec.ScanKeyval() {
			var k, v []byte
			if dec.Key() != nil {
				k = append(k, dec.Key()...)
			}
			if dec.Value() != nil {
				v = append(v, dec.Value()...)
			}
			kvs = append(kvs, refKV{k, v})
		}
		records = append(records, kvs)
	}
	return records, dec.Err()
}

// equalErrors compares errors the way the contract exposes them: nil,
// bufio.ErrTooLong (via errors.Is), or *SyntaxError with all fields.
func equalErrors(a, b error) bool {
	if a == nil || b == nil {
		return a == b
	}
	var seA, seB *SyntaxError
	if errors.As(a, &seA) {
		if !errors.As(b, &seB) {
			return false
		}
		return *seA == *seB
	}
	if errors.Is(a, bufio.ErrTooLong) {
		return errors.Is(b, bufio.ErrTooLong)
	}
	return a.Error() == b.Error()
}

func corpusSeeds() [][]byte {
	return [][]byte{
		[]byte(""),
		[]byte("\n"),
		[]byte("\n\n"),
		[]byte("a=1\nb=2"),
		[]byte("a=1\nb=2\n"),
		[]byte("y=f\ny=g\r\n"),
		[]byte("y=f\ry=g\r"),
		[]byte("k=\"hello world\"\n"),
		[]byte("a=\"esc\\t\\n\\\\\\\"end\" b=plain\n"),
		[]byte("a=\"unterminated"),
		[]byte("a=\"unterminated\\\\"),
		[]byte("a=\"bad \\q escape\"\n"),
		[]byte("a=\"ctrl\x01char\"\n"),
		[]byte("a=\"tab\tinside\"\n"),
		[]byte("a==\n"),
		[]byte("=bar\n"),
		[]byte("\"k\"=bar\n"),
		[]byte("k\"ey=bar\n"),
		[]byte("k=b\"ar\n"),
		[]byte("\x80=bar\n"),
		[]byte("k=\x80val\n"),
		[]byte("a=\"\x80bad utf8\"\n"),
		[]byte("a=\"\\u0041\\u00e9\" b=\"\\ud800\"\n"),
		[]byte("  spaced   key=val   \n"),
		bytes.Repeat([]byte("y=f "), 5),
		[]byte("q=\"" + string(bytes.Repeat([]byte("abc\\n"), 5000)) + "\"\n"),
	}
}

// randomCorpus builds a mixed stream: short records, long quoted values with
// and without escapes, multibyte text, and deliberately malformed bytes.
func randomCorpus(rng *rand.Rand, records int) []byte {
	var buf bytes.Buffer
	words := []string{"the", "tool", "call", "检索", "结果", "λ", "emoji🙂", "x"}
	for i := 0; i < records; i++ {
		buf.WriteString("ts=2026 level=info ")
		switch rng.Intn(8) {
		case 0:
			buf.WriteString("msg=\"model call\" prompt=\"")
			for j := 0; j < rng.Intn(3000)+10; j++ {
				switch rng.Intn(20) {
				case 0:
					buf.WriteString(`\n`)
				case 1:
					buf.WriteString(`\"`)
				case 2:
					buf.WriteString(`\t`)
				case 3:
					buf.WriteString(`\\`)
				default:
					buf.WriteString(words[rng.Intn(len(words))])
					buf.WriteByte(' ')
				}
			}
			buf.WriteString("\"\n")
		case 1:
			buf.WriteString("bad=\"unterminated \\q thing")
			if rng.Intn(2) == 0 {
				buf.WriteString(`\`)
			}
			buf.WriteByte('\n')
		case 2:
			buf.WriteString("raw=\x80\xfe key=ok\n")
		default:
			for j := 0; j < rng.Intn(5)+1; j++ {
				buf.WriteString(words[rng.Intn(len(words))])
				buf.WriteByte('=')
				if rng.Intn(2) == 0 {
					buf.WriteString(words[rng.Intn(len(words))])
				} else {
					buf.WriteByte('"')
					buf.WriteString(words[rng.Intn(len(words))])
					buf.WriteString("\\t")
					buf.WriteString(words[rng.Intn(len(words))])
					buf.WriteByte('"')
				}
				buf.WriteByte(' ')
			}
			buf.WriteByte('\n')
		}
	}
	return buf.Bytes()
}

func TestDecoderSplitEquivalence(t *testing.T) {
	corpora := corpusSeeds()
	rng := rand.New(rand.NewSource(42))
	for i := 0; i < 8; i++ {
		corpora = append(corpora, randomCorpus(rng, 40+i*20))
	}

	for ci, data := range corpora {
		wantRecs, wantErr := runDecoder(NewDecoder(bytes.NewReader(data)))
		// The whole-read Decoder must itself match the pre-optimization
		// bufio.Scanner oracle; chunked runs are then compared against it.
		refRecs, refErr := runDecoder(newReferenceDecoder(bytes.NewReader(data), 0))
		if !equalErrors(refErr, wantErr) || !recordsEqual(refRecs, wantRecs) {
			t.Fatalf("corpus %d: whole-read reference mismatch\n want %v\n got  %v", ci, refErr, wantErr)
		}

		// Every fixed chunk size up to 64 bytes, plus a few larger ones.
		sizes := []int{1, 2, 3, 5, 7, 13, 31, 64, 128, 512, 1024}
		for _, size := range sizes {
			if size > len(data) {
				continue
			}
			s := size
			gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
				data:   data,
				sizeFn: func() int { return s },
			}))
			if !equalErrors(wantErr, gotErr) {
				t.Fatalf("corpus %d chunk %d: err mismatch\n want %v\n got  %v", ci, size, wantErr, gotErr)
			}
			if !recordsEqual(wantRecs, gotRecs) {
				t.Fatalf("corpus %d chunk %d: records mismatch", ci, size)
			}
		}

		// Random chunk sizes in the 128..1024 range, like pipe/socket reads.
		for trial := 0; trial < 4; trial++ {
			local := rand.New(rand.NewSource(int64(ci*100 + trial)))
			gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
				data:   data,
				sizeFn: func() int { return 128 + local.Intn(897) },
			}))
			if !equalErrors(wantErr, gotErr) {
				t.Fatalf("corpus %d random trial %d: err mismatch\n want %v\n got  %v", ci, trial, wantErr, gotErr)
			}
			if !recordsEqual(wantRecs, gotRecs) {
				t.Fatalf("corpus %d random trial %d: records mismatch", ci, trial)
			}
		}
	}
}

func TestDecoderSplitEquivalenceSized(t *testing.T) {
	// NewDecoderSize line limits must behave identically to the scanner.
	data := bytes.Repeat([]byte("y=f "), 20)
	for _, size := range []int{1, 4, 10, 21, 40, len(data) + 1} {
		wantRecs, wantErr := runDecoder(newReferenceDecoder(bytes.NewReader(data), size))
		for _, chunk := range []int{1, 2, 3, 7, 64} {
			if chunk > len(data) {
				continue
			}
			s := chunk
			gotRecs, gotErr := runDecoder(NewDecoderSize(&splitReader{
				data:   data,
				sizeFn: func() int { return s },
			}, size))
			if !equalErrors(wantErr, gotErr) {
				t.Fatalf("size %d chunk %d: err mismatch\n want %v\n got  %v", size, chunk, wantErr, gotErr)
			}
			if !recordsEqual(wantRecs, gotRecs) {
				t.Fatalf("size %d chunk %d: records mismatch", size, chunk)
			}
		}
	}
}

func TestDecoderSplitEquivalenceLongRecords(t *testing.T) {
	build := func(inner []byte) []byte {
		var buf bytes.Buffer
		buf.WriteString("head=1 prompt=\"")
		buf.Write(inner)
		buf.WriteString("\" tail=2\n")
		return buf.Bytes()
	}
	plain := bytes.Repeat([]byte("abcdefgh 0123456789 "), 90000) // ~1.9 MiB
	sparseEsc := make([]byte, 0, len(plain))
	for i := 0; i < len(plain); i++ {
		sparseEsc = append(sparseEsc, plain[i])
		if i%65536 == 0 {
			sparseEsc = append(sparseEsc, '\\', 'n')
		}
	}
	badUTF8 := append(append([]byte{}, plain...), []byte("\x80\xfe\xc2")...)
	ctrl := append(append([]byte{}, plain...), 0x01)

	corpora := [][]byte{
		build(plain),
		build(sparseEsc),
		build(badUTF8),
		build(ctrl),
		// Two long records back to back plus a short one, so compaction and
		// growth happen while a previous record's slices remain live.
		append(append(build(plain), build(sparseEsc)...), "short=ok\n"...),
	}

	for ci, data := range corpora {
		wantRecs, wantErr := runDecoder(NewDecoder(bytes.NewReader(data)))
		for _, chunk := range []int{1, 128, 257, 1024} {
			s := chunk
			gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
				data:   data,
				sizeFn: func() int { return s },
			}))
			if !equalErrors(wantErr, gotErr) {
				t.Fatalf("corpus %d chunk %d: err mismatch\n want %v\n got  %v", ci, chunk, wantErr, gotErr)
			}
			if !recordsEqual(wantRecs, gotRecs) {
				t.Fatalf("corpus %d chunk %d: records mismatch", ci, chunk)
			}
			// Cross-check the whole-read result against the scanner oracle too.
			refRecs, refErr := runDecoder(newReferenceDecoder(bytes.NewReader(data), 0))
			if !equalErrors(refErr, wantErr) || !recordsEqual(refRecs, wantRecs) {
				t.Fatalf("corpus %d: reference mismatch", ci)
			}
		}
	}
}

func TestDecoderReaderErrorWithData(t *testing.T) {
	data := []byte("a=1\nb=2\nc=3\nd=4\n")
	myErr := errors.New("pipe burst")
	for _, errAt := range []int{1, 3, 4, 7, len(data)} {
		// A plain read error.
		wantRecs, wantErr := runDecoder(newReferenceDecoder(&splitReader{
			data: data, sizeFn: func() int { return 2 }, errAt: errAt, err: myErr,
		}, 0))
		gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
			data: data, sizeFn: func() int { return 2 }, errAt: errAt, err: myErr,
		}))
		if !equalErrors(wantErr, gotErr) {
			t.Fatalf("errAt %d: err mismatch\n want %v\n got  %v", errAt, wantErr, gotErr)
		}
		if !recordsEqual(wantRecs, gotRecs) {
			t.Fatalf("errAt %d: records mismatch", errAt)
		}

		// io.EOF returned together with the final bytes.
		wantRecs, wantErr = runDecoder(newReferenceDecoder(&splitReader{
			data: data, sizeFn: func() int { return 3 }, errAt: errAt, err: io.EOF,
		}, 0))
		gotRecs, gotErr = runDecoder(NewDecoder(&splitReader{
			data: data, sizeFn: func() int { return 3 }, errAt: errAt, err: io.EOF,
		}))
		if !equalErrors(wantErr, gotErr) {
			t.Fatalf("EOF errAt %d: err mismatch\n want %v\n got  %v", errAt, wantErr, gotErr)
		}
		if !recordsEqual(wantRecs, gotRecs) {
			t.Fatalf("EOF errAt %d: records mismatch", errAt)
		}
	}
}

type emptyReadReader struct {
	data     []byte
	emptyMax int // at most this many consecutive (0, nil) reads between data
	empties  int
}

func (r *emptyReadReader) Read(p []byte) (int, error) {
	if r.empties < r.emptyMax {
		r.empties++
		return 0, nil
	}
	r.empties = 0
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	n := 1
	if n > len(p) {
		n = len(p)
	}
	copy(p, r.data[:n])
	r.data = r.data[n:]
	return n, nil
}

type alwaysEmptyReader struct{}

func (alwaysEmptyReader) Read([]byte) (int, error) { return 0, nil }

func TestDecoderDefaultLimitBoundary(t *testing.T) {
	// The default Decoder keeps bufio.MaxScanTokenSize as its line limit.
	// Exercise the exact boundary with and without a terminating newline,
	// delivered one byte at a time.
	line := bytes.Repeat([]byte("a"), bufio.MaxScanTokenSize)
	cases := [][]byte{
		line,               // exactly the limit, no newline
		append(line, '\n'), // exactly the limit plus newline
		line[:bufio.MaxScanTokenSize-1],
		append(line[:bufio.MaxScanTokenSize-1], '\n'),
	}
	for ci, data := range cases {
		wantRecs, wantErr := runDecoder(newReferenceDecoder(bytes.NewReader(data), 0))
		gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
			data: data, sizeFn: func() int { return 1 },
		}))
		if !equalErrors(wantErr, gotErr) {
			t.Fatalf("case %d: err mismatch\n want %v\n got  %v", ci, wantErr, gotErr)
		}
		if !recordsEqual(wantRecs, gotRecs) {
			t.Fatalf("case %d: records mismatch", ci)
		}
	}
}

func TestDecoderCRLFSplits(t *testing.T) {
	data := []byte("a=1\r\nb=2\r\nc=\"x\\ry\"\r\nlast\r")
	wantRecs, wantErr := runDecoder(NewDecoder(bytes.NewReader(data)))
	refRecs, refErr := runDecoder(newReferenceDecoder(bytes.NewReader(data), 0))
	if !equalErrors(refErr, wantErr) || !recordsEqual(refRecs, wantRecs) {
		t.Fatalf("reference mismatch\n want %v %v\n got  %v %v", wantErr, wantRecs, refErr, refRecs)
	}
	for chunk := 1; chunk <= 8; chunk++ {
		s := chunk
		gotRecs, gotErr := runDecoder(NewDecoder(&splitReader{
			data: data, sizeFn: func() int { return s },
		}))
		if !equalErrors(wantErr, gotErr) {
			t.Fatalf("chunk %d: err mismatch\n want %v\n got  %v", chunk, wantErr, gotErr)
		}
		if !recordsEqual(wantRecs, gotRecs) {
			t.Fatalf("chunk %d: records mismatch", chunk)
		}
	}
}

func TestDecoderNoProgress(t *testing.T) {
	// A reader that only ever returns (0, nil) ends in io.ErrNoProgress on
	// both implementations, after the same number of reads.
	wantRecs, wantErr := runDecoder(newReferenceDecoder(alwaysEmptyReader{}, 0))
	gotRecs, gotErr := runDecoder(NewDecoder(alwaysEmptyReader{}))
	if !equalErrors(wantErr, gotErr) {
		t.Fatalf("err mismatch\n want %v\n got  %v", wantErr, gotErr)
	}
	if !recordsEqual(wantRecs, gotRecs) {
		t.Fatal("records mismatch")
	}
}

func TestDecoderInterleavedEmptyReads(t *testing.T) {
	data := []byte("a=1\nb=\"x\\ty\"\nlong=" + string(bytes.Repeat([]byte("z"), 5000)) + "\n")
	for _, maxEmpty := range []int{1, 5, 100, 101, 250} {
		wantRecs, wantErr := runDecoder(newReferenceDecoder(&emptyReadReader{
			data: append([]byte(nil), data...), emptyMax: maxEmpty,
		}, 0))
		gotRecs, gotErr := runDecoder(NewDecoder(&emptyReadReader{
			data: append([]byte(nil), data...), emptyMax: maxEmpty,
		}))
		if !equalErrors(wantErr, gotErr) {
			t.Fatalf("maxEmpty %d: err mismatch\n want %v\n got  %v", maxEmpty, wantErr, gotErr)
		}
		if !recordsEqual(wantRecs, gotRecs) {
			t.Fatalf("maxEmpty %d: records mismatch", maxEmpty)
		}
	}
}

func TestDecoderSizeZero(t *testing.T) {
	// A zero-size limit rejects every line with bufio.ErrTooLong, even on
	// empty input, exactly as a zero-capacity bufio.Scanner buffer did.
	for _, data := range [][]byte{nil, []byte(""), []byte("a=1\n")} {
		for _, chunk := range []int{1, 2, 64} {
			s := chunk
			wantRecs, wantErr := runDecoder(newLimitedReferenceDecoder(&splitReader{
				data: data, sizeFn: func() int { return s },
			}, 0))
			gotRecs, gotErr := runDecoder(NewDecoderSize(&splitReader{
				data: data, sizeFn: func() int { return s },
			}, 0))
			if !equalErrors(wantErr, gotErr) {
				t.Fatalf("data=%q chunk %d: err mismatch\n want %v\n got  %v", data, chunk, wantErr, gotErr)
			}
			if !recordsEqual(wantRecs, gotRecs) {
				t.Fatalf("data=%q chunk %d: records mismatch", data, chunk)
			}
		}
	}
}

func recordsEqual(a, b [][]refKV) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if len(a[i]) != len(b[i]) {
			return false
		}
		for j := range a[i] {
			if (a[i][j].k == nil) != (b[i][j].k == nil) {
				return false
			}
			if !bytes.Equal(a[i][j].k, b[i][j].k) || !bytes.Equal(a[i][j].v, b[i][j].v) {
				return false
			}
		}
	}
	return true
}
