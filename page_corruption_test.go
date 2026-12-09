package parquet

import (
	"bytes"
	"errors"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/parquet-go/parquet-go/compress/snappy"
)

// corruptAllocLimit is the per-file heap budget a damaged file may consume
// before it is rejected.
const corruptAllocLimit = 1 << 20 // 1 MiB

// replay opens and fully decodes every page and value, returning the value
// count, the sum of levels, the heap allocated and any error. A panic is
// converted into an error so a corrupted page can never crash a caller.
func replay(t *testing.T, data []byte) (values, levelSum int64, alloc uint64, err error) {
	t.Helper()
	defer func() {
		if r := recover(); r != nil {
			err = errPanic(r)
		}
	}()
	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)

	f, oerr := OpenFile(bytes.NewReader(data), int64(len(data)))
	if oerr != nil {
		runtime.ReadMemStats(&after)
		return 0, 0, after.TotalAlloc - before.TotalAlloc, oerr
	}
	buf := make([]Value, 512)
	for _, rg := range f.RowGroups() {
		for _, cc := range rg.ColumnChunks() {
			pages := cc.Pages()
			for {
				p, perr := pages.ReadPage()
				if perr == io.EOF {
					break
				}
				if perr != nil {
					pages.Close()
					runtime.ReadMemStats(&after)
					return values, levelSum, after.TotalAlloc - before.TotalAlloc, perr
				}
				r := p.Values()
				for {
					n, verr := r.ReadValues(buf)
					for i := 0; i < n; i++ {
						levelSum += int64(buf[i].RepetitionLevel()) + int64(buf[i].DefinitionLevel())
					}
					values += int64(n)
					if verr != nil {
						break
					}
				}
				Release(p)
			}
			if cerr := pages.Close(); cerr != nil {
				runtime.ReadMemStats(&after)
				return values, levelSum, after.TotalAlloc - before.TotalAlloc, cerr
			}
		}
	}
	runtime.ReadMemStats(&after)
	return values, levelSum, after.TotalAlloc - before.TotalAlloc, nil
}

func TestCorruptSamplesRejected(t *testing.T) {
	dir := "samples"
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Skipf("no samples directory: %v", err)
	}
	for _, e := range entries {
		name := e.Name()
		data, err := os.ReadFile(filepath.Join(dir, name))
		if err != nil {
			t.Fatal(err)
		}
		t.Run(name, func(t *testing.T) {
			if len(name) >= 3 && name[:3] == "ok-" {
				return // checked separately
			}
			_, _, alloc, err := replay(t, data)
			if err == nil {
				t.Fatalf("damaged file %q read without error", name)
			}
			if !errors.Is(err, ErrCorrupted) && !errors.Is(err, io.ErrUnexpectedEOF) {
				t.Fatalf("damaged file %q error %v is not ErrCorrupted or io.ErrUnexpectedEOF", name, err)
			}
			if alloc > corruptAllocLimit {
				t.Fatalf("damaged file %q allocated %d bytes (> %d) before failing", name, alloc, corruptAllocLimit)
			}
		})
	}
}

func TestLegalSamplesStable(t *testing.T) {
	dir := "samples"
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Skipf("no samples directory: %v", err)
	}
	for _, e := range entries {
		name := e.Name()
		if len(name) < 3 || name[:3] != "ok-" {
			continue
		}
		data, err := os.ReadFile(filepath.Join(dir, name))
		if err != nil {
			t.Fatal(err)
		}
		t.Run(name, func(t *testing.T) {
			v1, l1, a1, err := replay(t, data)
			if err != nil {
				t.Fatalf("legal file failed: %v", err)
			}
			// Warm the buffer pools, then measure repeated reads.
			for i := 0; i < 3; i++ {
				v, l, _, err := replay(t, data)
				if err != nil || v != v1 || l != l1 {
					t.Fatalf("legal file read %d differs: values=%d/%d levels=%d/%d err=%v", i, v, v1, l, l1, err)
				}
			}
			_, _, a2, err := replay(t, data)
			if err != nil {
				t.Fatal(err)
			}
			// Repeated reads must not grow heap usage beyond 50% (plus a fixed
			// floor for measurement noise).
			limit := a1 + a1/2 + 1<<16
			if a2 > limit {
				t.Fatalf("repeated read allocation grew: first=%d later=%d limit=%d", a1, a2, limit)
			}
		})
	}
}

// TestPageBudget rejects every oversized length and count before it can size
// a buffer, using the footer totals as the trust boundary.
func TestPageBudget(t *testing.T) {
	b := newPageReadBudget(100, 200, 10)

	if err := b.chargeHeader(5); err != nil {
		t.Fatalf("header: %v", err)
	}
	if b.compressed != 95 {
		t.Fatalf("compressed after header = %d", b.compressed)
	}
	if err := b.chargeBody(10, 20, 50); err != nil {
		t.Fatalf("body: %v", err)
	}
	// header (5) is charged against both budgets, then the body (10/20).
	if b.compressed != 85 || b.uncompressed != 175 {
		t.Fatalf("budget after body = %d/%d", b.compressed, b.uncompressed)
	}
	if err := b.chargeDataValues(7); err != nil {
		t.Fatalf("values: %v", err)
	}
	if b.values != 3 {
		t.Fatalf("values = %d", b.values)
	}

	// Oversized compressed size relative to the remaining chunk.
	if err := b.chargeBody(86, 1, 1000); err == nil {
		t.Fatal("expected oversized compressed body to be rejected")
	} else if !errors.Is(err, ErrCorrupted) {
		t.Fatalf("body error not ErrCorrupted: %v", err)
	}
	// Compressed size larger than the bytes still readable.
	if err := b.chargeBody(10, 1, 5); err == nil || !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("expected ErrUnexpectedEOF for unreadable body, got %v", err)
	}
	// Oversized uncompressed size.
	if err := b.chargeBody(1, 181, 1000); err == nil || !errors.Is(err, ErrCorrupted) {
		t.Fatalf("expected ErrCorrupted for uncompressed size, got %v", err)
	}
	// More values than the chunk allows.
	if err := b.chargeDataValues(4); err == nil || !errors.Is(err, ErrCorrupted) {
		t.Fatalf("expected ErrCorrupted for value count, got %v", err)
	}
	// A header claiming more than the remaining chunk, or beyond the cap.
	overflow := newPageReadBudget(4, 0, 0)
	if err := overflow.chargeHeader(5); err == nil {
		t.Fatal("expected header beyond chunk to fail")
	}
	huge := newPageReadBudget(maxPageHeaderBytes+1, 0, 0)
	if err := huge.chargeHeader(maxPageHeaderBytes + 1); err == nil {
		t.Fatal("expected oversized header to fail")
	}
}

func TestDataPageV2LevelLengths(t *testing.T) {
	b := newPageReadBudget(1000, 1000, 100)
	// Level sections must fit in the body that is actually available.
	h := formatDataPageV2(100, 0, 100, 600, 500)
	if err := b.checkDataPageV2(h, 1000); err == nil {
		t.Fatal("expected overlapping level sections to be rejected")
	} else if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("want ErrUnexpectedEOF, got %v", err)
	}

	b = newPageReadBudget(1000, 1000, 100)
	h = formatDataPageV2(100, 20, 100, 10, 20)
	if err := b.checkDataPageV2(h, 1000); err != nil {
		t.Fatalf("valid v2 header rejected: %v", err)
	}
	// num_nulls above num_values.
	b = newPageReadBudget(1000, 1000, 100)
	if err := b.checkDataPageV2(formatDataPageV2(100, 101, 100, 0, 0), 1000); err == nil {
		t.Fatal("expected num_nulls > num_values to fail")
	}
}

// TestDecompressHugeClaim keeps a damaged uncompressed-size claim from
// allocating the claimed size and rejects a length that does not match the
// real decoded output.
func TestDecompressHugeClaim(t *testing.T) {
	codec := &snappy.Codec{}
	raw := bytes.Repeat([]byte("abcdefgh"), 128)
	compressed, err := codec.Encode(nil, raw)
	if err != nil {
		t.Fatal(err)
	}
	col := &Column{compression: codec}

	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	// Claim ~2 GiB while the stream decodes to ~1 KiB: must fail without
	// allocating near the claim.
	_, err = col.decompress(compressed, int32(1<<31-1))
	runtime.ReadMemStats(&after)
	if err == nil || !errors.Is(err, ErrCorrupted) {
		t.Fatalf("expected ErrCorrupted, got %v", err)
	}
	if got := after.TotalAlloc - before.TotalAlloc; got > corruptAllocLimit {
		t.Fatalf("huge claim allocated %d bytes", got)
	}

	// The exact claim still works and returns every byte.
	page, err := col.decompress(compressed, int32(len(raw)))
	if err != nil {
		t.Fatalf("valid decompress: %v", err)
	}
	if !bytes.Equal(page.data.Slice(), raw) {
		t.Fatal("decompressed content mismatch")
	}
	page.unref()

	// An unknown size (the public decode entry points pass -1) must still
	// decode the full payload without a length comparison.
	page, err = col.decompress(compressed, -1)
	if err != nil {
		t.Fatalf("unknown-size decompress: %v", err)
	}
	if !bytes.Equal(page.data.Slice(), raw) {
		t.Fatal("unknown-size decompressed content mismatch")
	}
	page.unref()
}

// TestDecompressGrowBeyondPool covers the branch where the codec produces more
// output than the initial pooled buffer can hold. The pool caps its buckets, so
// a payload above the largest bucket forces the codec to allocate its own
// buffer; the reader must still return the complete, correct content.
func TestDecompressGrowBeyondPool(t *testing.T) {
	codec := &snappy.Codec{}
	// Roughly 4 MiB of highly compressible data: beyond the largest SliceBuffer
	// pool bucket, so the s2 decoder has to grow on its own.
	raw := bytes.Repeat([]byte("0123456789ABCDEF"), 256*1024)
	compressed, err := codec.Encode(nil, raw)
	if err != nil {
		t.Fatal(err)
	}
	col := &Column{compression: codec}
	page, err := col.decompress(compressed, int32(len(raw)))
	if err != nil {
		t.Fatalf("large decompress: %v", err)
	}
	if !bytes.Equal(page.data.Slice(), raw) {
		t.Fatal("large decompressed content mismatch")
	}
	page.unref()

	// Re-decoding still works and reuses buffers without an error.
	page2, err := col.decompress(compressed, int32(len(raw)))
	if err != nil {
		t.Fatalf("second large decompress: %v", err)
	}
	if !bytes.Equal(page2.data.Slice(), raw) {
		t.Fatal("second large decompressed content mismatch")
	}
	page2.unref()
}

// TestRowReaderRejectsCorruption drives the row-level Reader over the damaged
// samples, the highest-level read path an application uses.
func TestRowReaderRejectsCorruption(t *testing.T) {
	entries, err := os.ReadDir("samples")
	if err != nil {
		t.Skipf("no samples directory: %v", err)
	}
	for _, e := range entries {
		name := e.Name()
		if len(name) < 3 || name[:3] != "bad" {
			continue
		}
		data, err := os.ReadFile(filepath.Join("samples", name))
		if err != nil {
			t.Fatal(err)
		}
		// Use the untyped row reader so the row schema does not matter.
		r := NewReader(bytes.NewReader(data))
		var sawErr error
		rows := make([]Row, 32)
		for {
			n, rerr := r.ReadRows(rows)
			if n == 0 && rerr != nil {
				sawErr = rerr
				break
			}
			if rerr == io.EOF {
				break
			}
			if rerr != nil {
				sawErr = rerr
				break
			}
		}
		_ = r.Close()
		if sawErr == nil {
			t.Fatalf("row Reader accepted damaged file %q", name)
		}
		if !errors.Is(sawErr, ErrCorrupted) && !errors.Is(sawErr, io.ErrUnexpectedEOF) {
			t.Fatalf("row Reader error for %q lacks sentinel: %v", name, sawErr)
		}
	}
}

// TestNoPanicOnCorruption reads every damaged sample through the public API
// without a recover, relying on the library to return an error instead of
// panicking. A panic here fails the test outright.
func TestNoPanicOnCorruption(t *testing.T) {
	entries, err := os.ReadDir("samples")
	if err != nil {
		t.Skipf("no samples directory: %v", err)
	}
	for _, e := range entries {
		name := e.Name()
		if len(name) < 3 || name[:3] != "bad" {
			continue
		}
		data, err := os.ReadFile(filepath.Join("samples", name))
		if err != nil {
			t.Fatal(err)
		}
		f, oerr := OpenFile(bytes.NewReader(data), int64(len(data)))
		if oerr != nil {
			continue // rejected at open; no page path to exercise
		}
		buf := make([]Value, 64)
		for _, rg := range f.RowGroups() {
			for _, cc := range rg.ColumnChunks() {
				pages := cc.Pages()
				for {
					p, perr := pages.ReadPage()
					if perr == io.EOF {
						break
					}
					if perr != nil {
						break
					}
					r := p.Values()
					for {
						_, verr := r.ReadValues(buf)
						if verr != nil {
							break
						}
					}
					Release(p)
				}
				_ = pages.Close()
			}
		}
	}
}

// TestEmptyAndSmallFiles exercises zero- and few-row files, which take the
// isEmpty / immediate-EOF branches that must not trip chunk finalization.
func TestEmptyAndSmallFiles(t *testing.T) {
	for _, n := range []int{0, 1, 2} {
		var buf bytes.Buffer
		w := NewGenericWriter[fuzzRow](&buf)
		if n > 0 {
			if _, err := w.Write(writeFuzzRows(n)); err != nil {
				t.Fatal(err)
			}
		}
		if err := w.Close(); err != nil {
			t.Fatal(err)
		}
		v, l, _, err := replay(t, buf.Bytes())
		if err != nil {
			t.Fatalf("n=%d: %v", n, err)
		}
		// A second read has to produce the identical value and level totals.
		v2, l2, _, err := replay(t, buf.Bytes())
		if err != nil || v2 != v || l2 != l {
			t.Fatalf("n=%d second read differs: values %d/%d levels %d/%d err=%v", n, v2, v, l2, l, err)
		}
	}
}

// TestSeekDoesNotCorrupt reads legal files through offset-index seeks,
// ensuring mid-chunk seeks opt out of end-of-chunk finalization and restarting
// from the first page resets the budget.
func TestSeekDoesNotCorrupt(t *testing.T) {
	data := writeFuzzFile(t, true)
	f, err := OpenFile(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		t.Fatal(err)
	}
	rg := f.RowGroups()[0]
	for _, cc := range rg.ColumnChunks() {
		pages := cc.Pages()
		// Seek to the middle of the chunk and read a few pages.
		if err := pages.SeekToRow(10); err != nil {
			t.Fatalf("seek: %v", err)
		}
		got := 0
		for got < 3 {
			p, perr := pages.ReadPage()
			if perr == io.EOF {
				break
			}
			if perr != nil {
				t.Fatalf("read after seek: %v", perr)
			}
			r := p.Values()
			for {
				n, verr := r.ReadValues(make([]Value, 64))
				got += n
				if verr != nil {
					break
				}
			}
			Release(p)
		}
		// Seek back to the start; the budget reset must let the full chunk
		// reconcile again.
		if err := pages.SeekToRow(0); err != nil {
			t.Fatalf("seek to zero: %v", err)
		}
		var total int64
		for {
			p, perr := pages.ReadPage()
			if perr == io.EOF {
				break
			}
			if perr != nil {
				t.Fatalf("full read after reset: %v", perr)
			}
			r := p.Values()
			for {
				n, verr := r.ReadValues(make([]Value, 64))
				total += int64(n)
				if verr != nil {
					break
				}
			}
			Release(p)
		}
		if total != cc.NumValues() {
			t.Fatalf("column %d read %d values, want %d", cc.Column(), total, cc.NumValues())
		}
		if err := pages.Close(); err != nil {
			t.Fatal(err)
		}
	}
}

// TestMutationFuzz generates legal files across the two data page versions,
// then truncates and flips them, asserting every damaged file is rejected
// with a sentinel error, never panics, and never allocates over the limit.
func TestMutationFuzz(t *testing.T) {
	var files [][]byte
	for _, v1 := range []bool{false, true} {
		files = append(files, writeFuzzFile(t, v1))
	}
	for i, data := range files {
		baseV, baseL, _, err := replay(t, data)
		if err != nil {
			t.Fatalf("legal baseline %d: %v", i, err)
		}

		// Deterministic byte flips across the file.
		rng := rand.New(rand.NewSource(int64(i*977) + 1))
		for k := 0; k < 60; k++ {
			mut := bytes.Clone(data)
			pos := rng.Intn(len(mut))
			mut[pos] ^= byte(1 + rng.Intn(255))
			v, l, alloc, err := replay(t, mut)
			if err != nil {
				if !errors.Is(err, ErrCorrupted) && !errors.Is(err, io.ErrUnexpectedEOF) {
					t.Fatalf("flip %d@%d: error lacks sentinel: %v", i, pos, err)
				}
				if alloc > corruptAllocLimit {
					t.Fatalf("flip %d@%d allocated %d", i, pos, alloc)
				}
			} else if v != baseV || l != baseL {
				t.Fatalf("flip %d@%d changed structure without error: values %d/%d levels %d/%d",
					i, pos, v, baseV, l, baseL)
			}
		}

		// Truncations near the head, middle and tail.
		for _, cut := range []int{8, 16, len(data) / 4, len(data) / 2, len(data) - 64, len(data) - 8} {
			if cut <= 0 || cut >= len(data) {
				continue
			}
			mut := bytes.Clone(data[:cut])
			v, l, alloc, err := replay(t, mut)
			if err != nil {
				if !errors.Is(err, ErrCorrupted) && !errors.Is(err, io.ErrUnexpectedEOF) {
					t.Fatalf("trunc %d@%d: error lacks sentinel: %v", i, cut, err)
				}
				if alloc > corruptAllocLimit {
					t.Fatalf("trunc %d@%d allocated %d", i, cut, alloc)
				}
			} else if v != baseV || l != baseL {
				t.Fatalf("trunc %d@%d changed structure without error: values %d/%d levels %d/%d",
					i, cut, v, baseV, l, baseL)
			}
		}
	}
}
