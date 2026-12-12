package db

import (
	"encoding/binary"
	"io/ioutil"
	"path/filepath"
	"testing"
)

// TestTolerantVariations makes sure benign file variations are read the same as
// a pristine database:
//   - an in-header page count that an old writer failed to update,
//   - unrelated trailing bytes after the last complete page.
func TestTolerantVariations(t *testing.T) {
	orig, err := ioutil.ReadFile("../testdata/words.sqlite")
	if err != nil {
		t.Fatal(err)
	}
	want := countRows(t, orig)

	dir := t.TempDir()

	// stale in-header "database size in pages" field (bytes 28..32)
	stale := make([]byte, len(orig))
	copy(stale, orig)
	binary.BigEndian.PutUint32(stale[28:32], 1)
	p1 := filepath.Join(dir, "stale.sqlite")
	if err := ioutil.WriteFile(p1, stale, 0600); err != nil {
		t.Fatal(err)
	}
	if have := countRows(t, stale); have != want {
		t.Errorf("stale header page count: have %d rows, want %d", have, want)
	}

	// trailing junk, both sub-page and a full page
	for _, extra := range [][]byte{
		make([]byte, 37),
		make([]byte, pageSizeOf(orig)),
	} {
		junk := append(append([]byte{}, orig...), extra...)
		p2 := filepath.Join(dir, "junk.sqlite")
		if err := ioutil.WriteFile(p2, junk, 0600); err != nil {
			t.Fatal(err)
		}
		if have := countRows(t, junk); have != want {
			t.Errorf("trailing %d junk bytes: have %d rows, want %d",
				len(extra), have, want)
		}
	}
}

func countRows(t *testing.T, b []byte) int {
	t.Helper()
	p := bytePager(b)
	d, err := newDatabase(&p, "")
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer d.Close()
	tab, err := d.Table("words")
	if err != nil {
		t.Fatal(err)
	}
	n := 0
	if err := tab.Scan(func(int64, Record) bool { n++; return false }); err != nil {
		t.Fatalf("scan: %v", err)
	}
	return n
}
