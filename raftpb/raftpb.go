// Copyright 2015 The etcd Authors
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

// Package raftpb carries the subset of raft types persisted by the WAL.
package raftpb

import (
	"etcdwal/internal/protowire"
)

type EntryType int32

const (
	EntryNormal     EntryType = 0
	EntryConfChange EntryType = 1
)

type Entry struct {
	Term  uint64
	Index uint64
	Type  EntryType
	Data  []byte
}

func (m *Entry) Reset()           { *m = Entry{} }
func (m *Entry) GetTerm() uint64  { return m.Term }
func (m *Entry) GetIndex() uint64 { return m.Index }

func (m *Entry) Marshal() ([]byte, error) {
	b := make([]byte, 0, 24+len(m.Data))
	b = protowire.AppendVarint(b, 2, m.Term)
	b = protowire.AppendVarint(b, 3, m.Index)
	b = protowire.AppendVarint(b, 1, uint64(m.Type))
	if m.Data != nil {
		b = protowire.AppendBytes(b, 4, m.Data)
	}
	return b, nil
}

func (m *Entry) Unmarshal(b []byte) error {
	m.Reset()
	for len(b) > 0 {
		f, rest, err := protowire.Next(b)
		if err != nil {
			return err
		}
		b = rest
		switch f.Num {
		case 1:
			m.Type = EntryType(f.Int)
		case 2:
			m.Term = f.Int
		case 3:
			m.Index = f.Int
		case 4:
			m.Data = append([]byte(nil), f.Bytes...)
		}
	}
	return nil
}

type HardState struct {
	Term   uint64
	Vote   uint64
	Commit uint64
}

func (m *HardState) Reset()            { *m = HardState{} }
func (m *HardState) GetTerm() uint64   { return m.Term }
func (m *HardState) GetVote() uint64   { return m.Vote }
func (m *HardState) GetCommit() uint64 { return m.Commit }

func (m *HardState) Marshal() ([]byte, error) {
	var b []byte
	b = protowire.AppendVarint(b, 1, m.Term)
	b = protowire.AppendVarint(b, 2, m.Vote)
	b = protowire.AppendVarint(b, 3, m.Commit)
	return b, nil
}

func (m *HardState) Unmarshal(b []byte) error {
	m.Reset()
	for len(b) > 0 {
		f, rest, err := protowire.Next(b)
		if err != nil {
			return err
		}
		b = rest
		switch f.Num {
		case 1:
			m.Term = f.Int
		case 2:
			m.Vote = f.Int
		case 3:
			m.Commit = f.Int
		}
	}
	return nil
}

var emptyState = HardState{}

func isHardStateEqual(a, b HardState) bool {
	return a.Term == b.Term && a.Vote == b.Vote && a.Commit == b.Commit
}

// IsEmptyHardState returns true if the given HardState is empty.
func IsEmptyHardState(st *HardState) bool {
	if st == nil {
		return true
	}
	return isHardStateEqual(*st, emptyState)
}

// MustSync returns true if the hard state and count of Raft entries indicate
// that a synchronous write to persistent storage is required.
func MustSync(st, prevst *HardState, entsnum int) bool {
	// Persistent state on all servers:
	// (Updated on stable storage before responding to RPCs)
	// currentTerm
	// votedFor
	// log entries[]
	return entsnum != 0 || st.Vote != prevst.Vote || st.Term != prevst.Term
}
