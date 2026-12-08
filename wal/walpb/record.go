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

// Package walpb holds the on-disk record types of the WAL. The encoding is
// wire compatible with the proto2 definitions used by etcd.
package walpb

import (
	"errors"
	"fmt"

	"etcdwal/internal/protowire"
)

var ErrCRCMismatch = errors.New("walpb: crc mismatch")

type Record struct {
	Type *int64
	Crc  *uint32
	Data []byte
}

func (rec *Record) Reset() { *rec = Record{} }

func (rec *Record) GetType() int64 {
	if rec == nil || rec.Type == nil {
		return 0
	}
	return *rec.Type
}

func (rec *Record) GetCrc() uint32 {
	if rec == nil || rec.Crc == nil {
		return 0
	}
	return *rec.Crc
}

func (rec *Record) GetData() []byte {
	if rec == nil {
		return nil
	}
	return rec.Data
}

func (rec *Record) Size() int {
	n := 0
	if rec.Type != nil {
		n += 1 + protowire.SizeVarint(uint64(*rec.Type))
	}
	if rec.Crc != nil {
		n += 1 + protowire.SizeVarint(uint64(*rec.Crc))
	}
	if rec.Data != nil {
		n += 1 + protowire.SizeVarint(uint64(len(rec.Data))) + len(rec.Data)
	}
	return n
}

func (rec *Record) MarshalAppend(b []byte) []byte {
	if rec.Type != nil {
		b = protowire.AppendVarint(b, 1, uint64(*rec.Type))
	}
	if rec.Crc != nil {
		b = protowire.AppendVarint(b, 2, uint64(*rec.Crc))
	}
	if rec.Data != nil {
		b = protowire.AppendBytes(b, 3, rec.Data)
	}
	return b
}

func (rec *Record) Marshal() ([]byte, error) {
	return rec.MarshalAppend(make([]byte, 0, rec.Size())), nil
}

// Unmarshal decodes b into rec. Data aliases b.
func (rec *Record) Unmarshal(b []byte) error {
	rec.Reset()
	for len(b) > 0 {
		f, rest, err := protowire.Next(b)
		if err != nil {
			return err
		}
		b = rest
		switch {
		case f.Num == 1 && f.Type == protowire.VarintType:
			v := int64(f.Int)
			rec.Type = &v
		case f.Num == 2 && f.Type == protowire.VarintType:
			v := uint32(f.Int)
			rec.Crc = &v
		case f.Num == 3 && f.Type == protowire.BytesType:
			rec.Data = f.Bytes
		}
	}
	return nil
}

func (rec *Record) Validate(crc uint32) error {
	if rec.GetCrc() == crc {
		return nil
	}
	return fmt.Errorf("%w: expected: %x computed: %x", ErrCRCMismatch, rec.GetCrc(), crc)
}

type Snapshot struct {
	Index *uint64
	Term  *uint64
}

func (s *Snapshot) Reset() { *s = Snapshot{} }

func (s *Snapshot) GetIndex() uint64 {
	if s == nil || s.Index == nil {
		return 0
	}
	return *s.Index
}

func (s *Snapshot) GetTerm() uint64 {
	if s == nil || s.Term == nil {
		return 0
	}
	return *s.Term
}

func (s *Snapshot) String() string {
	return fmt.Sprintf("{index:%d term:%d}", s.GetIndex(), s.GetTerm())
}

func (s *Snapshot) Marshal() ([]byte, error) {
	var b []byte
	if s.Index != nil {
		b = protowire.AppendVarint(b, 1, *s.Index)
	}
	if s.Term != nil {
		b = protowire.AppendVarint(b, 2, *s.Term)
	}
	return b, nil
}

func (s *Snapshot) Unmarshal(b []byte) error {
	s.Reset()
	for len(b) > 0 {
		f, rest, err := protowire.Next(b)
		if err != nil {
			return err
		}
		b = rest
		if f.Type != protowire.VarintType {
			continue
		}
		v := f.Int
		switch f.Num {
		case 1:
			s.Index = &v
		case 2:
			s.Term = &v
		}
	}
	return nil
}

// Clone returns a deep copy of s, or an empty Snapshot if s is nil.
func (s *Snapshot) Clone() *Snapshot {
	if s == nil {
		return &Snapshot{}
	}
	c := &Snapshot{}
	if s.Index != nil {
		v := *s.Index
		c.Index = &v
	}
	if s.Term != nil {
		v := *s.Term
		c.Term = &v
	}
	return c
}

// ValidateSnapshotForWrite ensures the Snapshot the newly written snapshot is valid.
func ValidateSnapshotForWrite(e *Snapshot) error {
	if e.Index == nil {
		return errors.New("snapshot is missing index: " + e.String())
	}
	if e.Term == nil {
		return errors.New("snapshot is missing term: " + e.String())
	}
	return nil
}
