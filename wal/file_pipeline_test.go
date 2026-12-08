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
	"os"
	"path/filepath"
	"testing"

	"etcdwal/raftpb"
	"etcdwal/wal/walpb"
)

func TestCutWithLazyPipeline(t *testing.T) {
	oldSegmentSize := SegmentSizeBytes
	SegmentSizeBytes = 1 << 20 // 1MB segments to force cuts
	defer func() { SegmentSizeBytes = oldSegmentSize }()

	dir := t.TempDir()
	w, err := Create(nil, dir, []byte("meta"))
	if err != nil {
		t.Fatal(err)
	}

	var want [][]byte
	for i := 0; i < 2000; i++ {
		data := bytes.Repeat([]byte{byte(i)}, 2000)
		want = append(want, data)
		e := &raftpb.Entry{Term: 1, Index: uint64(i + 1), Data: data}
		if err = w.Save(&raftpb.HardState{Term: 1, Vote: 1, Commit: uint64(i + 1)}, []*raftpb.Entry{e}); err != nil {
			t.Fatal(err)
		}
	}
	if err = w.Close(); err != nil {
		t.Fatal(err)
	}

	names, _ := filepath.Glob(filepath.Join(dir, "*.wal"))
	if len(names) < 3 {
		t.Fatalf("expected several segments, got %d", len(names))
	}
	if tmps, _ := filepath.Glob(filepath.Join(dir, "*.tmp")); len(tmps) != 0 {
		t.Fatalf("leftover tmp files: %v", tmps)
	}

	w2, err := Open(nil, dir, &walpb.Snapshot{})
	if err != nil {
		t.Fatal(err)
	}
	_, _, ents, err := w2.ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	w2.Close()
	if len(ents) != len(want) {
		t.Fatalf("recovered %d entries, want %d", len(ents), len(want))
	}
	for i, e := range ents {
		if !bytes.Equal(e.Data, want[i]) {
			t.Fatalf("entry %d differs", i+1)
		}
	}
}

func TestOpenCloseWithoutAppendLeavesNoTmp(t *testing.T) {
	dir := t.TempDir()
	w, err := Create(nil, dir, []byte("meta"))
	if err != nil {
		t.Fatal(err)
	}
	if err = w.Close(); err != nil {
		t.Fatal(err)
	}

	w, err = Open(nil, dir, &walpb.Snapshot{})
	if err != nil {
		t.Fatal(err)
	}
	if _, _, _, err = w.ReadAll(); err != nil {
		t.Fatal(err)
	}
	if err = w.Close(); err != nil {
		t.Fatal(err)
	}
	if tmps, _ := filepath.Glob(filepath.Join(dir, "*.tmp")); len(tmps) != 0 {
		t.Fatalf("tmp files created by open/close without append: %v", tmps)
	}
	if _, err = os.Stat(filepath.Join(dir)); err != nil {
		t.Fatal(err)
	}
}
