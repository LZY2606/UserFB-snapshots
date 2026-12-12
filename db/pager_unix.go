//go:build !windows
// +build !windows

// unix implementation of the `pager` interface (the file reader) with POSIX
// advisory locking

package db

import (
	"errors"
	"os"

	"golang.org/x/exp/mmap"
	"golang.org/x/sys/unix"
)

const (
	seekSet = 0 // should be defined in syscall
)

type filePager struct {
	f        *os.File
	readLock *unix.Flock_t
	mm       *mmap.ReaderAt
	fileSize int64
}

func newFilePager(file string) (*filePager, error) {
	f, err := os.Open(file)
	if err != nil {
		return nil, err
	}
	st, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, err
	}
	mm, err := mmap.Open(file)
	if err != nil {
		f.Close()
		return nil, err
	}
	return &filePager{
		f:        f,
		mm:       mm,
		fileSize: st.Size(),
	}, nil
}

func (f *filePager) size() int64 {
	return f.fileSize
}

// inRange reports whether a full page of pagesize bytes at id is fully
// contained in the file.
func (f *filePager) inRange(id, pagesize int) bool {
	if id < 1 || pagesize < 1 {
		return false
	}
	start := int64(id-1) * int64(pagesize)
	if start < 0 {
		return false
	}
	return start+int64(pagesize) <= f.fileSize
}

// pages start counting at 1. The returned buffer is owned by the caller and
// may be retained (it is not pooled).
func (f *filePager) page(id int, pagesize int) ([]byte, error) {
	// The 100-byte file header read keeps the historical behaviour
	// (including io.EOF for a truncated header).
	if pagesize < 512 {
		buf := make([]byte, pagesize)
		_, err := f.mm.ReadAt(buf, int64(id-1)*int64(pagesize))
		return buf, err
	}
	if !f.inRange(id, pagesize) {
		return nil, ErrCorrupted
	}
	buf := make([]byte, pagesize)
	if _, err := f.mm.ReadAt(buf, int64(id-1)*int64(pagesize)); err != nil {
		// A fully in-range read failing means the mapped file changed or is
		// damaged. Callers expect a corruption error, not a raw read error.
		return nil, ErrCorrupted
	}
	return buf, nil
}

// scratchPage returns a page buffer which must be given back with
// releasePage. It may come from a pool, so it must not be retained.
func (f *filePager) scratchPage(id int, pagesize int) ([]byte, error) {
	if pagesize < 512 || !f.inRange(id, pagesize) {
		return nil, ErrCorrupted
	}
	buf := getPageBuffer(pagesize)
	if _, err := f.mm.ReadAt(buf, int64(id-1)*int64(pagesize)); err != nil {
		putPageBuffer(buf)
		return nil, ErrCorrupted
	}
	return buf, nil
}

func (f *filePager) releasePage(b []byte) {
	putPageBuffer(b)
}

func (f *filePager) lock(flock *unix.Flock_t) error {
	return unix.FcntlFlock(f.f.Fd(), unix.F_SETLK, flock)
}

func (f *filePager) RLock() error {
	// Set a 'SHARED' lock, following unixLock() logic from sqlite3.c

	if f.readLock != nil {
		return errors.New("trying to lock a locked lock") // panic?
	}

	// - get PENDING lock
	pending := &unix.Flock_t{
		Type:   unix.F_RDLCK,
		Whence: seekSet,
		Start:  sqlitePendingByte,
		Len:    1,
	}
	if err := f.lock(pending); err != nil {
		return err
	}

	defer func() {
		// - drop the pending lock. No idea what to do with the error :/
		pending.Type = unix.F_UNLCK
		f.lock(pending)
	}()

	// Get the read-lock
	read := &unix.Flock_t{
		Type:   unix.F_RDLCK,
		Whence: seekSet,
		Start:  sqliteSharedFirst,
		Len:    sqliteSharedSize,
	}
	if err := f.lock(read); err != nil {
		return err
	}
	f.readLock = read
	return nil
}

func (f *filePager) RUnlock() error {
	if f.readLock == nil {
		return errors.New("trying to unlock an unlocked lock") // panic?
	}
	f.readLock.Type = unix.F_UNLCK
	f.lock(f.readLock)
	f.readLock = nil
	return nil
}

// True if there is a 'reserved' lock on the database, by any process.
func (f *filePager) CheckReservedLock() (bool, error) {
	// per SQLite's unixCheckReservedLock()
	lock := &unix.Flock_t{
		Type:   unix.F_WRLCK,
		Whence: seekSet,
		Start:  sqliteReservedByte,
		Len:    1,
	}
	err := unix.FcntlFlock(f.f.Fd(), unix.F_GETLK, lock)
	return lock.Type != unix.F_UNLCK, err
}

func (f *filePager) Close() error {
	f.f.Close()
	return f.mm.Close()
}
