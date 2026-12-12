package db

import (
	"bytes"
	"encoding/binary"
	"runtime"
	"testing"
)

// fakeOverflowPager serves synthetic overflow pages without touching disk.
type fakeOverflowPager struct {
	pages    map[int][]byte
	pageSize int
}

func (f *fakeOverflowPager) size() int64 {
	return int64((len(f.pages) + 1) * f.pageSize)
}

func (f *fakeOverflowPager) page(n int, pagesize int) ([]byte, error) {
	return f.pages[n], nil
}

func (f *fakeOverflowPager) scratchPage(n int, pagesize int) ([]byte, error) {
	return f.pages[n], nil
}

func (f *fakeOverflowPager) releasePage(b []byte) {}

func (f *fakeOverflowPager) Close() error                     { return nil }
func (f *fakeOverflowPager) RLock() error                     { return nil }
func (f *fakeOverflowPager) RUnlock() error                   { return nil }
func (f *fakeOverflowPager) CheckReservedLock() (bool, error) { return false, nil }

// buildOverflowCell constructs a cell payload of the requested length spread
// over as many overflow pages as needed, plus a short in-page prefix.
func buildOverflowCell(t *testing.T, pageSize, length int) (cellPayload, *fakeOverflowPager) {
	t.Helper()
	inPage := 100
	if inPage > length {
		inPage = length
	}
	prefix := bytes.Repeat([]byte{'a'}, inPage)

	pager := &fakeOverflowPager{
		pages:    map[int][]byte{},
		pageSize: pageSize,
	}
	dataPerPage := pageSize - 4

	remaining := length - inPage
	firstPage := 10
	pageID := firstPage
	overflow := pageID
	for remaining > 0 {
		buf := make([]byte, pageSize)
		n := remaining
		if n > dataPerPage {
			n = dataPerPage
		}
		next := 0
		if remaining > dataPerPage {
			next = pageID + 1
		}
		binary.BigEndian.PutUint32(buf[0:4], uint32(next))
		for i := 0; i < n; i++ {
			buf[4+i] = 'b'
		}
		pager.pages[pageID] = buf
		pageID++
		remaining -= n
	}

	pl := cellPayload{
		Length:   int64(length),
		Payload:  prefix,
		Overflow: overflow,
	}
	return pl, pager
}

// TestBigPayloadAllocation makes sure reading a record with a ~120 KiB field
// does not allocate several times the field size. Historically the overflow
// reader grew a slice with append, costing more than 5x the payload; it now
// makes one exact-size allocation.
func TestBigPayloadAllocation(t *testing.T) {
	const pageSize = 4096
	const fieldSize = 120 * 1024

	pl, pager := buildOverflowCell(t, pageSize, fieldSize)
	db := &Database{
		header: &header{PageSize: pageSize},
		l:      pager,
	}

	// warm the pools
	for i := 0; i < 3; i++ {
		out, err := addOverflow(db, pl)
		if err != nil {
			t.Fatal(err)
		}
		if len(out) != fieldSize {
			t.Fatalf("have %d bytes, want %d", len(out), fieldSize)
		}
	}

	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	out, err := addOverflow(db, pl)
	runtime.ReadMemStats(&after)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != fieldSize {
		t.Fatalf("have %d bytes, want %d", len(out), fieldSize)
	}

	allocated := after.TotalAlloc - before.TotalAlloc
	// The full record is one exact-size allocation; allow a small constant
	// slack for runtime bookkeeping, but nowhere near the old 5x.
	limit := uint64(fieldSize) + 4096
	if allocated > limit {
		t.Errorf("reading a %d KiB field allocated %d KiB (limit %d KiB)",
			fieldSize/1024, allocated/1024, limit/1024)
	} else {
		t.Logf("reading a %d KiB field allocated %.1f KiB",
			fieldSize/1024, float64(allocated)/1024)
	}
}

// TestBigPayloadTruncated ensures a chain that ends before the declared length
// is reported as corruption rather than a panic.
func TestBigPayloadTruncated(t *testing.T) {
	const pageSize = 4096
	const fieldSize = 120 * 1024

	pl, pager := buildOverflowCell(t, pageSize, fieldSize)
	// cut the chain short by pointing every page at nothing
	for _, buf := range pager.pages {
		binary.BigEndian.PutUint32(buf[0:4], 0)
	}
	db := &Database{
		header: &header{PageSize: pageSize},
		l:      pager,
	}
	if _, err := addOverflow(db, pl); err != ErrCorrupted {
		t.Fatalf("have %v, want %v", err, ErrCorrupted)
	}
}
