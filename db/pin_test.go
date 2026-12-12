package db

import (
	"testing"
)

// TestPinBalance makes sure every traversal releases the pages it pinned,
// including after errors. A leaked pin would keep a pooled buffer alive forever
// and stop cache eviction from reclaiming it.
func TestPinBalance(t *testing.T) {
	path := "../testdata/northwind.sqlite"
	d, err := OpenFile(path)
	if err != nil {
		t.Fatal(err)
	}
	defer d.Close()

	exercise := func() {
		tables, _ := d.Tables()
		for _, name := range tables {
			tab, err := d.Table(name)
			if err != nil {
				continue
			}
			_ = tab.Scan(func(int64, Record) bool { return false })
			_, _ = tab.Rowid(1)
			_, _ = tab.Rowid(999999)
		}
		indexes, _ := d.Indexes()
		for _, name := range indexes {
			ix, err := d.Index(name)
			if err != nil {
				continue
			}
			_ = ix.Scan(func(Record) bool { return false })
			_ = ix.ScanEq(Key{KeyCol{V: "x"}}, func(Record) bool { return true })
			_ = ix.ScanMin(Key{KeyCol{V: int64(1)}}, func(Record) bool { return true })
		}
	}

	for i := 0; i < 5; i++ {
		exercise()
	}

	d.btreeCache.mu.RLock()
	for id, p := range d.btreeCache.elem {
		if p.pins != 0 {
			t.Errorf("page %d still has %d pins after traversal", id, p.pins)
		}
	}
	d.btreeCache.mu.RUnlock()

	// clear must now be able to evict every entry
	d.btreeCache.clear()
	d.btreeCache.mu.RLock()
	n := len(d.btreeCache.elem)
	d.btreeCache.mu.RUnlock()
	if n != 0 {
		t.Errorf("cache not empty after clear: %d entries remain", n)
	}
}

// TestPinBalanceOnError checks that aborted, erroring traversals still release
// every page they pinned, so a corrupted database cannot wedge the cache.
func TestPinBalanceOnError(t *testing.T) {
	for _, path := range []string{
		"../testdata/damaged/overflow_cut.sqlite",
		"../testdata/damaged/overflow_loop.sqlite",
		"../testdata/damaged/shared_leaf.sqlite",
	} {
		d, err := OpenFile(path)
		if err != nil {
			continue
		}
		_ = readEverything(path)
		d.btreeCache.mu.RLock()
		for id, p := range d.btreeCache.elem {
			if p.pins != 0 {
				t.Errorf("%s: page %d has %d pins after failed read", path, id, p.pins)
			}
		}
		d.btreeCache.mu.RUnlock()
		d.Close()
	}
}
