// Copyright 2024 The LevelDB-Go and Pebble Authors. All rights reserved. Use
// of this source code is governed by a BSD-style license that can be found in
// the LICENSE file.

package wal

import (
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/cockroachdb/pebble/internal/base"
	"github.com/cockroachdb/pebble/internal/errors"
	"github.com/cockroachdb/pebble/record"
)

// File is the subset of file operations used by the WAL manager.
type File interface {
	io.Writer
	io.WriterAt
	io.Closer
	Sync() error
	Stat() (os.FileInfo, error)
}

// FS is the filesystem used by the WAL manager.
type FS interface {
	// Create creates a new, empty file.
	Create(name string) (File, error)
	// ReuseForWrite renames oldname to newname and opens it for writing
	// without truncating its previous contents.
	ReuseForWrite(oldname, newname string) (File, error)
	// Open opens a file for reading.
	Open(name string) (io.ReadCloser, error)
	// Remove removes a file.
	Remove(name string) error
	// List returns the names of the entries in dir.
	List(dir string) ([]string, error)
	// Stat returns information about the named file.
	Stat(name string) (os.FileInfo, error)
}

// Default is the FS backed by the operating system.
var Default FS = defaultFS{}

type defaultFS struct{}

func (defaultFS) Create(name string) (File, error) {
	return os.OpenFile(name, os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0644)
}

func (defaultFS) ReuseForWrite(oldname, newname string) (File, error) {
	if err := os.Rename(oldname, newname); err != nil {
		return nil, err
	}
	return os.OpenFile(newname, os.O_RDWR, 0644)
}

func (defaultFS) Open(name string) (io.ReadCloser, error) { return os.Open(name) }
func (defaultFS) Remove(name string) error                { return os.Remove(name) }
func (defaultFS) Stat(name string) (os.FileInfo, error)   { return os.Stat(name) }

func (defaultFS) List(dir string) ([]string, error) {
	ents, err := os.ReadDir(dir)
	if err != nil {
		return nil, err
	}
	names := make([]string, 0, len(ents))
	for _, e := range ents {
		names = append(names, e.Name())
	}
	return names, nil
}

// Options configures a StandaloneManager.
type Options struct {
	// Dirname is the directory holding the WAL files.
	Dirname string
	// FS defaults to Default.
	FS FS
	// MaxNumRecyclableLogs is the number of obsolete logs kept for reuse.
	MaxNumRecyclableLogs int
	// MinSyncInterval is passed through to the LogWriter.
	MinSyncInterval func() time.Duration
}

func makeLogFilename(wn NumWAL) string { return fmt.Sprintf("%s.log", wn) }

func parseLogFilename(name string) (NumWAL, bool) {
	s, ok := strings.CutSuffix(name, ".log")
	if !ok {
		return 0, false
	}
	n, err := strconv.ParseUint(s, 10, 64)
	if err != nil {
		return 0, false
	}
	return NumWAL(n), true
}

// StandaloneManager manages the WAL files in a single directory.
type StandaloneManager struct {
	o        Options
	recycler LogRecycler

	mu struct {
		sync.Mutex
		// queue holds the live (not yet obsolete) logs in increasing order.
		queue []base.FileInfo
	}
}

// Open scans o.Dirname for existing logs. Every log found is considered live
// until Obsolete is called.
func Open(o Options) (*StandaloneManager, error) {
	if o.FS == nil {
		o.FS = Default
	}
	m := &StandaloneManager{o: o}
	m.recycler.Init(o.MaxNumRecyclableLogs)
	names, err := o.FS.List(o.Dirname)
	if err != nil {
		return nil, err
	}
	for _, name := range names {
		wn, ok := parseLogFilename(name)
		if !ok {
			continue
		}
		fi, err := o.FS.Stat(filepath.Join(o.Dirname, name))
		if err != nil {
			return nil, err
		}
		m.mu.queue = append(m.mu.queue, base.FileInfo{FileNum: base.DiskFileNum(wn), FileSize: uint64(fi.Size())})
	}
	slices.SortFunc(m.mu.queue, func(a, b base.FileInfo) int {
		return int(int64(a.FileNum) - int64(b.FileNum))
	})
	if n := len(m.mu.queue); n > 0 {
		// Logs that exist at open time may have been written by a previous
		// process; they become recyclable once obsolete.
		m.recycler.RatchetMinRecycleLogNum(NumWAL(m.mu.queue[0].FileNum))
	}
	return m, nil
}

// List returns the live logs, in increasing order.
func (m *StandaloneManager) List() []NumWAL {
	m.mu.Lock()
	defer m.mu.Unlock()
	nums := make([]NumWAL, len(m.mu.queue))
	for i, fi := range m.mu.queue {
		nums[i] = NumWAL(fi.FileNum)
	}
	return nums
}

// OpenForRead opens a live log for reading.
func (m *StandaloneManager) OpenForRead(wn NumWAL) (io.ReadCloser, error) {
	return m.o.FS.Open(filepath.Join(m.o.Dirname, makeLogFilename(wn)))
}

// Obsolete marks every live log with a number below minUnflushedNum as
// obsolete. Obsolete logs are recycled when possible and deleted otherwise.
func (m *StandaloneManager) Obsolete(minUnflushedNum NumWAL) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	var err error
	i := 0
	for ; i < len(m.mu.queue); i++ {
		fi := m.mu.queue[i]
		if fi.FileNum >= base.DiskFileNum(minUnflushedNum) {
			break
		}
		if !m.recycler.Add(fi) {
			err = firstError(err, m.o.FS.Remove(filepath.Join(m.o.Dirname, makeLogFilename(NumWAL(fi.FileNum)))))
		}
	}
	m.mu.queue = m.mu.queue[i:]
	return err
}

// Writer is a LogWriter for a single WAL file.
type Writer struct {
	*record.LogWriter
	m    *StandaloneManager
	num  NumWAL
	file File
}

// Close closes the LogWriter and records the final size of the log.
func (w *Writer) Close() error {
	err := w.LogWriter.Close()
	var size uint64
	if fi, statErr := w.file.Stat(); statErr == nil {
		size = uint64(fi.Size())
	}
	w.m.mu.Lock()
	defer w.m.mu.Unlock()
	for i := range w.m.mu.queue {
		if w.m.mu.queue[i].FileNum == base.DiskFileNum(w.num) {
			w.m.mu.queue[i].FileSize = size
		}
	}
	return err
}

// Create creates a new WAL file with number wn, reusing an obsolete log file
// when one is available.
func (m *StandaloneManager) Create(wn NumWAL) (*Writer, error) {
	newLogName := filepath.Join(m.o.Dirname, makeLogFilename(wn))

	// Try to use a recycled log file. Recycling log files is an important
	// performance optimization as it is faster to sync a file that has
	// already been written, than one which is being written for the first
	// time. This is due to the need to sync file metadata when a file is
	// being written for the first time.
	var newLogFile File
	var err error
	recycleLog, recycleOK := m.recycler.Peek()
	if recycleOK {
		recycleLogName := filepath.Join(m.o.Dirname, makeLogFilename(NumWAL(recycleLog.FileNum)))
		newLogFile, err = m.o.FS.ReuseForWrite(recycleLogName, newLogName)
	} else {
		newLogFile, err = m.o.FS.Create(newLogName)
	}
	if err != nil {
		return nil, err
	}
	var newLogSize uint64
	if recycleOK {
		finfo, err := newLogFile.Stat()
		if err == nil {
			newLogSize = uint64(finfo.Size())
			err = scrubRecycledLog(newLogFile, int64(newLogSize))
		}
		err = firstError(err, m.recycler.Pop(recycleLog.FileNum))
		if err != nil {
			return nil, firstError(err, newLogFile.Close())
		}
	}

	m.mu.Lock()
	m.mu.queue = append(m.mu.queue, base.FileInfo{FileNum: base.DiskFileNum(wn), FileSize: newLogSize})
	m.mu.Unlock()

	w := record.NewLogWriter(newLogFile, base.DiskFileNum(wn), record.LogWriterConfig{
		WALMinSyncInterval: m.o.MinSyncInterval,
	})
	return &Writer{LogWriter: w, m: m, num: wn, file: newLogFile}, nil
}

// scrubRecycledLog overwrites the previous contents of a recycled log so that
// replay never observes data from the file's previous incarnation.
func scrubRecycledLog(f File, size int64) error {
	var zeros [64 << 10]byte
	for off := int64(0); off < size; off += int64(len(zeros)) {
		n := min(int64(len(zeros)), size-off)
		if _, err := f.WriteAt(zeros[:n], off); err != nil {
			return err
		}
	}
	return f.Sync()
}

// Close is a no-op; writers are closed individually.
func (m *StandaloneManager) Close() error { return nil }

// ReadAll replays every record of the log numbered wn from r, calling fn for
// each. Replay stops at the end of the log, or at the first chunk that cannot
// belong to this incarnation of the log.
func ReadAll(r io.Reader, wn NumWAL, fn func(rec []byte) error) error {
	rr := record.NewReader(r, base.DiskFileNum(wn))
	for {
		cr, err := rr.Next()
		if err == nil {
			var rec []byte
			rec, err = io.ReadAll(cr)
			if err == nil {
				if err = fn(rec); err != nil {
					return err
				}
				continue
			}
		}
		if err == io.EOF || record.IsInvalidRecord(err) || errors.Is(err, record.ErrInvalidChunk) || errors.Is(err, record.ErrZeroedChunk) {
			return nil
		}
		return err
	}
}

func firstError(err0, err1 error) error {
	if err0 != nil {
		return err0
	}
	return err1
}
