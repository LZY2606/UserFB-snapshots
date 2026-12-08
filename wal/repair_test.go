// Copyright 2026 The etcd Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package wal

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"

	"etcdwal/fileutil"
	"etcdwal/raftpb"
	"etcdwal/wal/walpb"
)

func TestBackupNonZero(t *testing.T) {
	dir := t.TempDir()
	srcPath := filepath.Join(dir, "src")
	// 1MB file: non-zero data at the start, in one block in the middle,
	// and in one block at the very end; zeros elsewhere.
	src, err := os.OpenFile(srcPath, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	if err = src.Truncate(1 << 20); err != nil {
		t.Fatal(err)
	}
	patterns := map[int64][]byte{
		0:            bytes.Repeat([]byte{0xab}, 100000),
		513 * 1024:   bytes.Repeat([]byte{0xcd}, 7000),
		(1 << 20) - 9: {1, 2, 3, 4, 5, 6, 7, 8, 9},
	}
	for off, data := range patterns {
		if _, err = src.WriteAt(data, off); err != nil {
			t.Fatal(err)
		}
	}

	dstPath := filepath.Join(dir, "dst")
	dst, err := os.OpenFile(dstPath, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	if err = backupNonZero(dst, src); err != nil {
		t.Fatal(err)
	}
	src.Close()
	dst.Close()

	got, err := os.ReadFile(dstPath)
	if err != nil {
		t.Fatal(err)
	}
	if int64(len(got)) != 1<<20 {
		t.Fatalf("backup size = %d, want %d", len(got), 1<<20)
	}
	for off, data := range patterns {
		if !bytes.Equal(got[off:off+int64(len(data))], data) {
			t.Fatalf("non-zero data at offset %d not preserved", off)
		}
	}
}

// createTornWAL writes count entries to a fresh WAL and then leaves a
// partial record behind, the way a power loss does. It returns the
// directory, the offset following the last valid record, and the entries.
func createTornWAL(t *testing.T, count int) (string, int64, [][]byte) {
	t.Helper()
	dir := t.TempDir()

	w, err := Create(nil, dir, []byte("meta"))
	if err != nil {
		t.Fatal(err)
	}
	var want [][]byte
	for i := 0; i < count; i++ {
		data := bytes.Repeat([]byte{byte(i + 1)}, 1000+i)
		want = append(want, data)
		e := &raftpb.Entry{Term: 1, Index: uint64(i + 1), Data: data}
		if err = w.Save(&raftpb.HardState{Term: 1, Vote: 1, Commit: uint64(i + 1)}, []*raftpb.Entry{e}); err != nil {
			t.Fatal(err)
		}
	}
	if err = w.Close(); err != nil {
		t.Fatal(err)
	}

	names, err := filepath.Glob(filepath.Join(dir, "*.wal"))
	if err != nil || len(names) != 1 {
		t.Fatalf("expected one wal file, got %v", names)
	}
	seg := names[0]

	// find the offset following the last valid record
	f, err := os.Open(seg)
	if err != nil {
		t.Fatal(err)
	}
	rec := &walpb.Record{}
	decoder := NewDecoder(fileutil.NewFileReader(f))
	for {
		if err = decoder.Decode(rec); err != nil {
			break
		}
	}
	if !errors.Is(err, io.EOF) {
		t.Fatalf("expected clean WAL, got %v", err)
	}
	lastOff := decoder.LastOffset()
	f.Close()

	// leave a torn record: a valid-looking length field but only half of
	// the payload, right after the last valid record
	torn := make([]byte, 8+500)
	binary.LittleEndian.PutUint64(torn, uint64(2000))
	for i := 8; i < len(torn); i++ {
		torn[i] = byte(i)
	}
	wf, err := os.OpenFile(seg, os.O_WRONLY, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	if _, err = wf.WriteAt(torn, lastOff); err != nil {
		t.Fatal(err)
	}
	if err = wf.Truncate(lastOff + int64(len(torn))); err != nil {
		t.Fatal(err)
	}
	wf.Close()
	return dir, lastOff, want
}

func TestRepairTornTail(t *testing.T) {
	dir, lastOff, want := createTornWAL(t, 50)

	if !Repair(nil, dir) {
		t.Fatal("Repair failed")
	}

	names, _ := filepath.Glob(filepath.Join(dir, "*.wal"))
	seg := names[0]

	// the segment must be truncated to the end of the last valid record
	fi, err := os.Stat(seg)
	if err != nil {
		t.Fatal(err)
	}
	if fi.Size() != lastOff {
		t.Fatalf("segment size = %d, want %d", fi.Size(), lastOff)
	}

	// every discarded non-zero byte must be at the same offset in .broken
	broken, err := os.ReadFile(seg + ".broken")
	if err != nil {
		t.Fatalf("no .broken file: %v", err)
	}
	if int64(len(broken)) <= lastOff {
		t.Fatalf(".broken size = %d, want > %d", len(broken), lastOff)
	}
	torn, err := os.ReadFile(seg + ".broken")
	if err != nil {
		t.Fatal(err)
	}
	var lengthField [8]byte
	binary.LittleEndian.PutUint64(lengthField[:], uint64(2000))
	if !bytes.Equal(torn[lastOff:lastOff+8], lengthField[:]) {
		t.Fatal("torn length field not preserved in .broken")
	}
	for i := 0; i < 500; i++ {
		if torn[lastOff+8+int64(i)] != byte(i+8) {
			t.Fatalf("torn payload byte %d not preserved in .broken", i)
		}
	}

	// reopening must work and return exactly the acknowledged entries
	w, err := Open(nil, dir, &walpb.Snapshot{})
	if err != nil {
		t.Fatal(err)
	}
	_, _, ents, err := w.ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	if len(ents) != len(want) {
		t.Fatalf("recovered %d entries, want %d", len(ents), len(want))
	}
	for i, e := range ents {
		if !bytes.Equal(e.Data, want[i]) {
			t.Fatalf("entry %d differs after repair", i+1)
		}
	}

	// appending after recovery and reopening must keep old and new data
	extra := []byte("appended-after-recovery")
	if err = w.Save(&raftpb.HardState{Term: 1, Vote: 1, Commit: uint64(len(want) + 1)},
		[]*raftpb.Entry{{Term: 1, Index: uint64(len(want) + 1), Data: extra}}); err != nil {
		t.Fatal(err)
	}
	if err = w.Close(); err != nil {
		t.Fatal(err)
	}

	w2, err := Open(nil, dir, &walpb.Snapshot{})
	if err != nil {
		t.Fatal(err)
	}
	_, _, ents, err = w2.ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	w2.Close()
	if len(ents) != len(want)+1 || !bytes.Equal(ents[len(ents)-1].Data, extra) {
		t.Fatalf("entries after reopen: %d", len(ents))
	}
}

func TestCorruptAcknowledgedDataFailsOpen(t *testing.T) {
	dir, lastOff, _ := createTornWAL(t, 50)

	// repair the torn tail first so the WAL is clean
	if !Repair(nil, dir) {
		t.Fatal("Repair failed")
	}

	names, _ := filepath.Glob(filepath.Join(dir, "*.wal"))
	seg := names[0]
	// drop the .broken left by the setup repair so the check below is
	// sensitive to new ones
	if err := os.Remove(seg + ".broken"); err != nil {
		t.Fatal(err)
	}

	// corrupt a byte well inside the acknowledged records
	f, err := os.OpenFile(seg, os.O_RDWR, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	b := []byte{0}
	if _, err = f.ReadAt(b, lastOff/2); err != nil {
		t.Fatal(err)
	}
	if _, err = f.WriteAt([]byte{b[0] ^ 0xff}, lastOff/2); err != nil {
		t.Fatal(err)
	}
	f.Close()

	w, err := Open(nil, dir, &walpb.Snapshot{})
	if err != nil {
		t.Fatal(err)
	}
	_, _, _, rerr := w.ReadAll()
	w.Close()
	if rerr == nil {
		t.Fatal("corrupted acknowledged data was silently accepted")
	}
	if errors.Is(rerr, io.ErrUnexpectedEOF) {
		t.Fatalf("corruption misreported as torn tail: %v", rerr)
	}

	// the caller must not repair this away; the file must stay untouched
	img, _ := os.ReadFile(seg)
	if Repair(nil, dir) {
		t.Fatal("Repair reported success on corrupted acknowledged data")
	}
	after, _ := os.ReadFile(seg)
	if !bytes.Equal(img, after) {
		t.Fatal("file was modified despite failed repair")
	}
	if _, serr := os.Stat(seg + ".broken"); !os.IsNotExist(serr) {
		t.Fatal(".broken created for non-torn corruption")
	}
}
