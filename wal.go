package tstorage

import (
	"os"
	"sync"
)

type walOperation byte

const (
	// The record format for operateInsert is as shown below:
	/*
	   +--------+---------------------+--------+--------------------+----------------+
	   | op(1b) | len metric(varints) | metric | timestamp(varints) | value(varints) |
	   +--------+---------------------+--------+--------------------+----------------+
	*/
	operationInsert walOperation = iota
)

// wal represents a write-ahead log, which offers durability guarantees.
type wal interface {
	// append writes the given rows and returns the index of the segment they
	// were written to. The boolean is false for implementations that do not keep
	// numbered segments.
	append(op walOperation, rows []Row) (segmentIndex uint32, ok bool, err error)
	flush() error
	punctuate() error
	removeOldest() error
	// removeSegment removes one specific segment by index. It is a no-op if the
	// segment does not exist or is the currently open (active) segment.
	removeSegment(index uint32) error
	// activeIndex reports the index of the segment that new appends go to. The
	// boolean is false for implementations that do not keep numbered segments.
	activeIndex() (uint32, bool)
	// segmentIndices lists the indices of segment files currently on disk,
	// ordered oldest first.
	segmentIndices() ([]uint32, error)
	removeAll() error
	refresh() error
}

type nopWAL struct {
	filename string
	f        *os.File
	mu       sync.Mutex
}

func (f *nopWAL) append(_ walOperation, _ []Row) (uint32, bool, error) {
	return 0, false, nil
}

func (f *nopWAL) flush() error {
	return nil
}

func (f *nopWAL) punctuate() error {
	return nil
}

func (f *nopWAL) removeOldest() error {
	return nil
}

func (f *nopWAL) removeSegment(_ uint32) error {
	return nil
}

func (f *nopWAL) activeIndex() (uint32, bool) {
	return 0, false
}

func (f *nopWAL) segmentIndices() ([]uint32, error) {
	return nil, nil
}

func (f *nopWAL) removeAll() error {
	return nil
}

func (f *nopWAL) refresh() error {
	return nil
}
