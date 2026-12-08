// Copyright 2026 The go-ethereum Authors
// This file is part of the go-ethereum library.
//
// The go-ethereum library is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// The go-ethereum library is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with the go-ethereum library. If not, see <http://www.gnu.org/licenses/>.

package rawdb

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
)

// shiftRedoTable builds a synced table of n 12-byte items and returns its
// index path along with the shift parameters that pruning to newDeleted
// would use.
func shiftRedoTable(t *testing.T, dir string, n, newDeleted uint64, newTailId uint32) (string, *indexShiftMarker) {
	t.Helper()
	tab, err := pruneOpen(dir, 96*1024)
	if err != nil {
		t.Fatal(err)
	}
	for i := uint64(0); i < n; {
		b := tab.newBatch()
		for k := 0; k < 1000 && i < n; k, i = k+1, i+1 {
			if err := b.AppendRaw(i, pruneItem(i)); err != nil {
				t.Fatal(err)
			}
		}
		if err := b.commit(); err != nil {
			t.Fatal(err)
		}
	}
	if err := tab.Sync(); err != nil {
		t.Fatal(err)
	}
	tab.Close()
	idx := filepath.Join(dir, "prune.ridx")
	stat, err := os.Stat(idx)
	if err != nil {
		t.Fatal(err)
	}
	return idx, &indexShiftMarker{newTailId: newTailId, newDeleted: newDeleted, oldDeleted: 0, oldSize: stat.Size()}
}

// verifyShiftRedo reopens the table and checks it looks exactly as if the
// tail deletion to newDeleted had completed: all items at or above newDeleted
// readable, the one below out of bounds, stale data files gone. It then
// prunes further and appends more items to make sure the table keeps working.
func verifyShiftRedo(t *testing.T, dir string, n, newDeleted uint64, newTailId uint32) {
	t.Helper()
	tab, err := pruneOpen(dir, 96*1024)
	if err != nil {
		t.Fatal(err)
	}
	if got := tab.items.Load(); got != n {
		t.Fatalf("items %d, want %d", got, n)
	}
	if got := tab.itemOffset.Load(); got != newDeleted {
		t.Fatalf("itemOffset %d, want %d", got, newDeleted)
	}
	for _, i := range []uint64{newDeleted, (newDeleted + n) / 2, n - 1} {
		got, err := tab.Retrieve(i)
		if err != nil {
			t.Fatalf("item %d: %v", i, err)
		}
		if string(got) != string(pruneItem(i)) {
			t.Fatalf("item %d: wrong content", i)
		}
	}
	if _, err := tab.Retrieve(newDeleted - 1); !errors.Is(err, errOutOfBounds) {
		t.Fatalf("item %d: want out of bounds, got %v", newDeleted-1, err)
	}
	if _, err := os.Stat(filepath.Join(dir, "prune.0003.rdat")); !os.IsNotExist(err) {
		t.Fatalf("file 3 should be deleted, stat err: %v", err)
	}
	if _, err := os.Stat(filepath.Join(dir, "prune.0004.rdat")); err != nil {
		t.Fatalf("file 4 should exist: %v", err)
	}
	// The table must keep working: prune further and append more items.
	if err := tab.truncateTail(newDeleted + 8192); err != nil {
		t.Fatal(err)
	}
	b := tab.newBatch()
	for i := n; i < n+1000; i++ {
		if err := b.AppendRaw(i, pruneItem(i)); err != nil {
			t.Fatal(err)
		}
	}
	if err := b.commit(); err != nil {
		t.Fatal(err)
	}
	tab.Close()

	tab, err = pruneOpen(dir, 96*1024)
	if err != nil {
		t.Fatal(err)
	}
	defer tab.Close()
	if got := tab.items.Load(); got != n+1000 {
		t.Fatalf("items %d, want %d", got, n+1000)
	}
	got, err := tab.Retrieve(n + 999)
	if err != nil {
		t.Fatalf("item %d: %v", n+999, err)
	}
	if string(got) != string(pruneItem(n + 999)) {
		t.Fatalf("item %d: wrong content", n+999)
	}
}

// TestShiftRedo crafts the on-disk states a kill -9 in the middle of the
// in-place index shift can leave behind, then checks that reopening the
// table finishes the shift correctly.
func TestShiftRedo(t *testing.T) {
	const (
		n          = 50000
		newDeleted = 4 * 8192 // first item of file 4 (96KB / 12-byte items)
		newTailId  = 4
	)
	// Killed right after the shift marker was flushed, shift not started.
	dir := filepath.Join(t.TempDir(), "case1")
	idx, marker := shiftRedoTable(t, dir, n, newDeleted, newTailId)
	f, err := os.OpenFile(idx, os.O_RDWR, 0644)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := f.WriteAt(marker.append(nil), marker.oldSize); err != nil {
		t.Fatal(err)
	}
	if err := f.Sync(); err != nil {
		t.Fatal(err)
	}
	f.Close()
	verifyShiftRedo(t, dir, n, newDeleted, newTailId)

	// Killed mid-shift: new tail entry written, part of the entries moved.
	dir = filepath.Join(t.TempDir(), "case2")
	idx, marker = shiftRedoTable(t, dir, n, newDeleted, newTailId)
	f, err = os.OpenFile(idx, os.O_RDWR, 0644)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := f.WriteAt(marker.append(nil), marker.oldSize); err != nil {
		t.Fatal(err)
	}
	if err := f.Sync(); err != nil {
		t.Fatal(err)
	}
	entry := indexEntry{filenum: newTailId, offset: uint32(newDeleted)}
	if _, err := f.WriteAt(entry.append(nil), 0); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 10*1024)
	if _, err := f.ReadAt(buf, int64((newDeleted+1)*indexEntrySize)); err != nil {
		t.Fatal(err)
	}
	if _, err := f.WriteAt(buf, indexEntrySize); err != nil {
		t.Fatal(err)
	}
	f.Close()
	verifyShiftRedo(t, dir, n, newDeleted, newTailId)

	// Shift fully completed (crash afterwards): nothing left to redo.
	dir = filepath.Join(t.TempDir(), "case3")
	idx, _ = shiftRedoTable(t, dir, n, newDeleted, newTailId)
	if err := shiftIndexFile(idx, newTailId, newDeleted, 0); err != nil {
		t.Fatal(err)
	}
	verifyShiftRedo(t, dir, n, newDeleted, newTailId)
}

// TestTornTailIndex appends garbage to the index file, like a power failure
// tearing an unsynced tail write would, and checks that reopening recovers
// the last synced state. One of the garbage sizes matches the shift marker
// size to make sure it is not mistaken for one.
func TestTornTailIndex(t *testing.T) {
	for _, garbage := range []int{3, indexShiftMarkerSize, 100} {
		dir := filepath.Join(t.TempDir(), "torn")
		tab, err := pruneOpen(dir, 96*1024)
		if err != nil {
			t.Fatal(err)
		}
		for i := 0; i < 20000; {
			b := tab.newBatch()
			for k := 0; k < 1000 && i < 20000; k, i = k+1, i+1 {
				if err := b.AppendRaw(uint64(i), pruneItem(uint64(i))); err != nil {
					t.Fatal(err)
				}
			}
			if err := b.commit(); err != nil {
				t.Fatal(err)
			}
		}
		if err := tab.Sync(); err != nil {
			t.Fatal(err)
		}
		tab.Close()

		f, err := os.OpenFile(filepath.Join(dir, "prune.ridx"), os.O_WRONLY|os.O_APPEND, 0644)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := f.Write(make([]byte, garbage)); err != nil {
			t.Fatal(err)
		}
		f.Close()

		tab, err = pruneOpen(dir, 96*1024)
		if err != nil {
			t.Fatalf("garbage %d: %v", garbage, err)
		}
		if got := tab.items.Load(); got != 20000 {
			t.Fatalf("garbage %d: items %d, want 20000", garbage, got)
		}
		got, err := tab.Retrieve(19999)
		if err != nil {
			t.Fatalf("garbage %d: %v", garbage, err)
		}
		if string(got) != string(pruneItem(19999)) {
			t.Fatalf("garbage %d: wrong content", garbage)
		}
		tab.Close()
	}
}
