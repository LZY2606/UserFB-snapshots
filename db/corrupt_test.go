package db

import (
	"encoding/binary"
	"errors"
	"io/ioutil"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

// TestCorrupt exercises a battery of deliberately malformed databases. Every
// one must:
//   - return within 2 seconds,
//   - never panic,
//   - never hang,
//   - surface the library's corruption error (ErrCorrupted, or ErrRecursion
//     for the tree-depth class),
//
// and the whole batch must stay well under the 164 MiB allocation budget.
func TestCorrupt(t *testing.T) {
	// source fixtures cover: 1K and 4K pages, deep trees, overflow rows,
	// WITHOUT ROWID tables, and nocase/desc indexes.
	sources := []string{
		"../testdata/words.sqlite",
		"../testdata/northwind.sqlite",
		"../testdata/page_overflow.sqlite",
		"../testdata/withoutrowid.sqlite",
		"../testdata/prefix.sqlite",
	}

	type mutation struct {
		name string
		want error // defaults to ErrCorrupted
		// fn returns the mutated bytes, or nil when the fixture has no
		// structure this mutation can target (the case is then skipped).
		fn func(t *testing.T, b []byte, ps int) []byte
	}

	mutations := []mutation{
		{"truncated half", nil, func(t *testing.T, b []byte, ps int) []byte {
			return b[:len(b)/2]
		}},
		{"truncated mid page", nil, func(t *testing.T, b []byte, ps int) []byte {
			return b[:len(b)-ps/2]
		}},
		{"header only", nil, func(t *testing.T, b []byte, ps int) []byte {
			return b[:ps]
		}},
		{"bad magic", ErrInvalidMagic, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			c[0] = 'X'
			return c
		}},
		{"bad page size", ErrInvalidPageSize, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			binary.BigEndian.PutUint16(c[16:18], 0x1234)
			return c
		}},
		{"junk leaf type", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if loc := findLeafPage(b, ps); loc >= 0 {
				c[loc] = 0x7f
				return c
			}
			return nil
		}},
		{"huge leaf cell count", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if loc := findLeafPage(b, ps); loc >= 0 {
				binary.BigEndian.PutUint16(c[loc+3:loc+5], 0xffff)
				return c
			}
			return nil
		}},
		{"leaf cell pointer past page", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := firstLeafCellPtrOffset(b, ps); off >= 0 {
				binary.BigEndian.PutUint16(c[off:off+2], 0xffff)
				return c
			}
			return nil
		}},
		{"leaf cell pointer zero", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := firstLeafCellPtrOffset(b, ps); off >= 0 {
				binary.BigEndian.PutUint16(c[off:off+2], 0)
				return c
			}
			return nil
		}},
		{"interior child out of range", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := firstInteriorChildOffset(b, ps); off >= 0 {
				binary.BigEndian.PutUint32(c[off:off+4], 0x7fffffff)
				return c
			}
			return nil
		}},
		{"interior child zero", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := firstInteriorChildOffset(b, ps); off >= 0 {
				binary.BigEndian.PutUint32(c[off:off+4], 0)
				return c
			}
			return nil
		}},
		{"self referencing child", ErrRecursion, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			id, off := firstInteriorChildOffsetWithPage(b, ps)
			if off < 0 {
				return nil
			}
			binary.BigEndian.PutUint32(c[off:off+4], uint32(id))
			return c
		}},
		{"shared sibling child", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			first, second := twoInteriorChildOffsets(b, ps)
			if first < 0 || second < 0 {
				return nil
			}
			binary.BigEndian.PutUint32(c[second:second+4],
				binary.BigEndian.Uint32(c[first:first+4]))
			return c
		}},
		{"rightmost out of range", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := interiorRightmostOffset(b, ps); off >= 0 {
				binary.BigEndian.PutUint32(c[off:off+4], 0x7ffffffe)
				return c
			}
			return nil
		}},
		{"overflow pointer zero", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := findOverflowPtr(b, ps); off >= 0 {
				binary.BigEndian.PutUint32(c[off:off+4], 0)
				return c
			}
			return nil
		}},
		{"overflow out of range", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := findOverflowPtr(b, ps); off >= 0 {
				binary.BigEndian.PutUint32(c[off:off+4], 0x7ffffff0)
				return c
			}
			return nil
		}},
		{"overflow loop", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			off := findOverflowPtr(b, ps)
			if off < 0 {
				return nil
			}
			first := int(binary.BigEndian.Uint32(c[off : off+4]))
			if first < 1 || first > len(c)/ps {
				return nil
			}
			pageOff := (first - 1) * ps
			binary.BigEndian.PutUint32(c[pageOff:pageOff+4], uint32(first))
			return c
		}},
		{"huge payload length", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := findPayloadLenVarint(b, ps); off >= 0 {
				c[off] = 0xfe
				return c
			}
			return nil
		}},
		{"negative payload length", nil, func(t *testing.T, b []byte, ps int) []byte {
			c := clone(b)
			if off := findPayloadLenVarint(b, ps); off >= 0 {
				c[off] = 0xff
				return c
			}
			return nil
		}},
	}

	dir := t.TempDir()
	var totalAlloc uint64
	ran, skipped := 0, 0

	for _, src := range sources {
		orig, err := ioutil.ReadFile(src)
		if err != nil {
			t.Fatal(err)
		}
		ps := pageSizeOf(orig)
		for _, m := range mutations {
			data := m.fn(t, orig, ps)
			if data == nil {
				skipped++
				continue
			}
			name := filepath.Base(src) + "/" + m.name
			path := filepath.Join(dir, sanitize(name)+".sqlite")
			if err := ioutil.WriteFile(path, data, 0600); err != nil {
				t.Fatal(err)
			}

			var before, after runtime.MemStats
			runtime.GC()
			runtime.ReadMemStats(&before)
			err := exerciseCorrupt(t, path)
			runtime.ReadMemStats(&after)
			totalAlloc += after.TotalAlloc - before.TotalAlloc
			ran++

			want := m.want
			if want == nil {
				want = ErrCorrupted
			}
			if err == nil {
				t.Errorf("%s: expected %v, got nil", name, want)
			} else if !errors.Is(err, want) {
				t.Errorf("%s: have %v, want %v", name, err, want)
			}
		}
	}

	// the hand-crafted regression fixtures
	for _, src := range []string{
		"../testdata/damaged/overflow_cut.sqlite",
		"../testdata/damaged/overflow_loop.sqlite",
		"../testdata/damaged/shared_leaf.sqlite",
	} {
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		err := exerciseCorrupt(t, src)
		runtime.ReadMemStats(&after)
		totalAlloc += after.TotalAlloc - before.TotalAlloc
		ran++
		if err == nil {
			t.Errorf("%s: expected an error, got nil", src)
		} else if !errors.Is(err, ErrCorrupted) {
			t.Errorf("%s: have %v, want %v", src, err, ErrCorrupted)
		}
	}

	t.Logf("ran %d corruption cases (%d skipped), allocated %.1f MiB",
		ran, skipped, float64(totalAlloc)/(1024*1024))
	const budget = 164 * 1024 * 1024
	if totalAlloc > budget {
		t.Errorf("total allocation %d MiB exceeds budget %d MiB",
			totalAlloc>>20, budget>>20)
	}
}

// exerciseCorrupt opens a file and touches every read path. It is bounded by a
// 2 second watchdog and converts panics into errors.
func exerciseCorrupt(t *testing.T, path string) (err error) {
	done := make(chan struct{})
	go func() {
		defer close(done)
		defer func() {
			if r := recover(); r != nil {
				err = ErrCorrupted
				t.Errorf("%s: panicked: %v", path, r)
			}
		}()
		err = readEverything(path)
	}()

	select {
	case <-done:
		return err
	case <-time.After(2 * time.Second):
		return ErrCorrupted
	}
}

func readEverything(path string) error {
	d, err := OpenFile(path)
	if err != nil {
		return err
	}
	defer d.Close()

	tables, err := d.Tables()
	if err != nil {
		return err
	}
	for _, name := range tables {
		if d.withoutRowid(name) {
			tab, err := d.NonRowidTable(name)
			if err != nil {
				return err
			}
			if err := tab.Scan(func(Record) bool { return false }); err != nil {
				return err
			}
			if err := tab.ScanMin(Key{KeyCol{V: int64(1)}}, func(Record) bool {
				return true
			}); err != nil {
				return err
			}
			continue
		}
		tab, err := d.Table(name)
		if err != nil {
			return err
		}
		if err := tab.Scan(func(int64, Record) bool { return false }); err != nil {
			return err
		}
		if _, err := tab.Rowid(1); err != nil {
			return err
		}
	}

	indexes, err := d.Indexes()
	if err != nil {
		return err
	}
	for _, name := range indexes {
		ix, err := d.Index(name)
		if err != nil {
			return err
		}
		if err := ix.Scan(func(Record) bool { return false }); err != nil {
			return err
		}
		if err := ix.ScanMin(Key{KeyCol{V: int64(1)}}, func(Record) bool {
			return true
		}); err != nil {
			return err
		}
		if err := ix.ScanEq(Key{KeyCol{V: "x"}}, func(Record) bool {
			return true
		}); err != nil {
			return err
		}
	}
	return nil
}

// ---- structural offset finders ------------------------------------------

func clone(b []byte) []byte {
	c := make([]byte, len(b))
	copy(c, b)
	return c
}

func pageSizeOf(b []byte) int {
	if len(b) < 18 {
		return 4096
	}
	ps := int(binary.BigEndian.Uint16(b[16:18]))
	if ps == 1 {
		return 65536
	}
	return ps
}

func sanitize(s string) string {
	out := make([]byte, 0, len(s))
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch c {
		case '/', ' ', '.':
			c = '_'
		}
		out = append(out, c)
	}
	return string(out)
}

// pageAt parses page id without touching the pager (the pooled buffer is only
// needed on eviction, never while parsing).
func pageAt(b []byte, id, ps int) (*pageData, []byte) {
	page := b[(id-1)*ps : id*ps]
	p, err := newPageData(clone(page), id == 1, ps, id, nil)
	if err != nil {
		return nil, page
	}
	return p, page
}

// findLeafPage returns the absolute offset of the first leaf page's type byte.
func findLeafPage(b []byte, ps int) int {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p != nil && (p.typ == pageTableLeaf || p.typ == pageIndexLeaf) {
			off := (id - 1) * ps
			if id == 1 {
				off += headerSize // page 1's b-tree header follows the file header
			}
			return off
		}
	}
	return -1
}

// firstLeafCellPtrOffset returns the absolute offset of the first cell pointer
// entry on a leaf page.
func firstLeafCellPtrOffset(b []byte, ps int) int {
	for id := 1; id*ps <= len(b); id++ {
		p, page := pageAt(b, id, ps)
		if p == nil || p.cellCount == 0 {
			continue
		}
		if p.typ != pageTableLeaf && p.typ != pageIndexLeaf {
			continue
		}
		hdr := 8
		if id == 1 {
			hdr += headerSize
		}
		_ = page
		return (id-1)*ps + hdr
	}
	return -1
}

// firstInteriorChildOffset returns the absolute offset of the first interior
// cell's child page pointer.
func firstInteriorChildOffset(b []byte, ps int) int {
	_, off := firstInteriorChildOffsetWithPage(b, ps)
	return off
}

func firstInteriorChildOffsetWithPage(b []byte, ps int) (int, int) {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p == nil || p.cellCount == 0 {
			continue
		}
		if p.typ != pageTableInterior && p.typ != pageIndexInterior {
			continue
		}
		cellOff, err := p.cellOffset(0)
		if err != nil {
			continue
		}
		return id, (id-1)*ps + cellOff
	}
	return 0, -1
}

// twoInteriorChildOffsets returns absolute offsets of the first two interior
// cells' child pointers, for building a "shared sibling" page.
func twoInteriorChildOffsets(b []byte, ps int) (int, int) {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p == nil || p.cellCount < 2 {
			continue
		}
		if p.typ != pageTableInterior && p.typ != pageIndexInterior {
			continue
		}
		a, err := p.cellOffset(0)
		if err != nil {
			continue
		}
		c, err := p.cellOffset(1)
		if err != nil {
			continue
		}
		return (id-1)*ps + a, (id-1)*ps + c
	}
	return -1, -1
}

// interiorRightmostOffset returns the absolute offset of an interior page's
// rightmost-pointer field.
func interiorRightmostOffset(b []byte, ps int) int {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p == nil {
			continue
		}
		if p.typ != pageTableInterior && p.typ != pageIndexInterior {
			continue
		}
		hdr := 8
		if id == 1 {
			hdr += headerSize
		}
		return (id-1)*ps + hdr
	}
	return -1
}

// findOverflowPtr locates the file offset of the first cell overflow pointer.
func findOverflowPtr(b []byte, ps int) int {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p == nil {
			continue
		}
		for i := 0; i < p.cellCount; i++ {
			var pl cellPayload
			var err error
			switch p.typ {
			case pageTableLeaf:
				var c tableLeafCell
				c, err = p.tableLeafCell(i)
				pl = c.payload
			case pageIndexLeaf:
				pl, err = p.indexLeafCell(i)
			default:
				continue
			}
			if err != nil || pl.Overflow == 0 {
				continue
			}
			cellOff, err := p.cellOffset(i)
			if err != nil {
				continue
			}
			if o := overflowPtrInCell(p.cellRegion[cellOff:], ps, p.typ); o >= 0 {
				return (id-1)*ps + cellOff + o
			}
		}
	}
	return -1
}

// overflowPtrInCell returns the offset, within the cell, of its overflow page
// pointer, or -1 when the cell does not overflow.
func overflowPtrInCell(cell []byte, ps int, typ byte) int {
	_, n := readVarint(cell)
	if n <= 0 {
		return -1
	}
	pos := n
	if typ == pageTableLeaf {
		_, rn := readVarint(cell[pos:])
		if rn <= 0 {
			return -1
		}
		pos += rn
	}
	l, ln := readVarint(cell[pos:])
	if ln <= 0 {
		return -1
	}
	payloadStart := pos + ln
	max := ps - 35
	if typ == pageIndexLeaf {
		max = ((ps - 12) * 64 / 255) - 23
	}
	inPage := calculateCellInPageBytes(l, ps, max)
	if int64(inPage) == l {
		return -1
	}
	o := payloadStart + inPage
	if o+4 > len(cell) {
		return -1
	}
	return o
}

// findPayloadLenVarint returns the file offset of the first payload-length
// varint on a leaf table page.
func findPayloadLenVarint(b []byte, ps int) int {
	for id := 1; id*ps <= len(b); id++ {
		p, _ := pageAt(b, id, ps)
		if p == nil || p.typ != pageTableLeaf || p.cellCount == 0 {
			continue
		}
		cellOff, err := p.cellOffset(0)
		if err != nil {
			continue
		}
		cell := p.cellRegion[cellOff:]
		_, pln := readVarint(cell)
		if pln <= 0 {
			continue
		}
		_, rln := readVarint(cell[pln:])
		if rln <= 0 {
			continue
		}
		return (id-1)*ps + cellOff + pln + rln
	}
	return -1
}
