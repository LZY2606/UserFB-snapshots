package mount

import (
	"errors"
	"io"
	"io/fs"
	"os"
	"testing"

	"github.com/go-git/go-billy/v6"
	"github.com/go-git/go-billy/v6/memfs"
	"github.com/go-git/go-billy/v6/task_support/taskcheck"
)

// countingSource wraps a billy.Filesystem and counts the calls that would
// modify it, so the regression can assert that a read-only mount never asks
// the underlying source to write.
type countingSource struct {
	billy.Filesystem

	creates    int
	mkdirs     int
	removes    int
	renames    int
	symlinks   int
	writeOpens int
}

func (s *countingSource) Create(filename string) (billy.File, error) {
	s.creates++
	return s.Filesystem.Create(filename)
}

func (s *countingSource) OpenFile(filename string, flag int, perm fs.FileMode) (billy.File, error) {
	if hasWriteFlag(flag) {
		s.writeOpens++
	}
	return s.Filesystem.OpenFile(filename, flag, perm)
}

func (s *countingSource) Rename(oldpath, newpath string) error {
	s.renames++
	return s.Filesystem.Rename(oldpath, newpath)
}

func (s *countingSource) Remove(filename string) error {
	s.removes++
	return s.Filesystem.Remove(filename)
}

func (s *countingSource) MkdirAll(filename string, perm fs.FileMode) error {
	s.mkdirs++
	return s.Filesystem.MkdirAll(filename, perm)
}

func (s *countingSource) Symlink(target, link string) error {
	s.symlinks++
	return s.Filesystem.Symlink(target, link)
}

func (s *countingSource) writeCalls() int {
	return s.creates + s.mkdirs + s.removes + s.renames + s.symlinks + s.writeOpens
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		put := func(filesystem billy.Basic, name, text string) {
			t.Helper()
			f, err := filesystem.Create(name)
			if err != nil {
				c.Check(false, "create %q on writable fs: %v", name, err)
				return
			}
			_, werr := io.WriteString(f, text)
			cerr := f.Close()
			c.Check(werr == nil && cerr == nil, "seed %q: write=%v close=%v", name, werr, cerr)
		}
		read := func(filesystem billy.Basic, name string) (string, error) {
			t.Helper()
			f, err := filesystem.Open(name)
			if err != nil {
				return "", err
			}
			defer f.Close()
			b, err := io.ReadAll(f)
			return string(b), err
		}

		workspace, archive := memfs.New(), memfs.New()
		put(archive, "trace", "original")
		put(archive, "dir/inner", "nested")
		source := &countingSource{Filesystem: archive}
		m := NewReadOnlySource(workspace, "/archive", source)

		// Read-only side still reads, lists and stats.
		got, err := read(m, "/archive/trace")
		c.Check(err == nil && got == "original", "read through mount: %q, %v", got, err)

		entries, rerr := m.ReadDir("/archive/dir")
		c.Check(rerr == nil && len(entries) == 1 && entries[0].Name() == "inner",
			"readdir source dir: %v, %v", entries, rerr)

		fi, serr := m.Stat("/archive/trace")
		c.Check(serr == nil && fi != nil && fi.Size() == int64(len("original")),
			"stat source file: %v, %v", fi, serr)

		// File handles from the source expose the read contract but reject
		// every write path without reaching the source.
		rf, oerr := m.Open("/archive/trace")
		c.Check(oerr == nil, "open source for read: %v", oerr)
		if oerr == nil {
			buf := make([]byte, 4)
			n, rerr := rf.Read(buf)
			c.Check(rerr == nil && string(buf[:n]) == "orig", "handle Read: %q, %v", buf[:n], rerr)

			n, rerr = rf.ReadAt(buf, 4)
			c.Check(rerr == nil && string(buf[:n]) == "inal", "handle ReadAt: %q, %v", buf[:n], rerr)

			pos, rerr := rf.Seek(0, io.SeekStart)
			c.Check(rerr == nil && pos == 0, "handle Seek: %d, %v", pos, rerr)

			_, werr := rf.Write([]byte("bad"))
			c.Check(errors.Is(werr, fs.ErrPermission), "handle Write rejected: %v", werr)

			_, werr = rf.WriteAt([]byte("bad"), 0)
			c.Check(errors.Is(werr, fs.ErrPermission), "handle WriteAt rejected: %v", werr)

			terr := rf.Truncate(0)
			c.Check(errors.Is(terr, fs.ErrPermission), "handle Truncate rejected: %v", terr)

			view, ok := rf.(billy.BytesFile)
			c.Check(ok, "read-only handle keeps BytesFile interface")
			if ok {
				data, available := view.Bytes()
				c.Check(!available && data == nil, "no zero-copy Bytes view: %v, %v", data, available)
			}

			cerr := rf.Close()
			c.Check(cerr == nil, "close read-only handle: %v", cerr)
		}

		// Mutating calls targeting the source are rejected with ErrPermission.
		_, cerr := m.Create("/archive/new")
		c.Check(errors.Is(cerr, fs.ErrPermission), "Create on source rejected: %v", cerr)

		_, cerr = m.OpenFile("/archive/trace", os.O_RDWR, 0)
		c.Check(errors.Is(cerr, fs.ErrPermission), "OpenFile write flag rejected: %v", cerr)

		cerr = m.Remove("/archive/trace")
		c.Check(errors.Is(cerr, fs.ErrPermission), "Remove on source rejected: %v", cerr)

		cerr = m.MkdirAll("/archive/more", 0o755)
		c.Check(errors.Is(cerr, fs.ErrPermission), "MkdirAll on source rejected: %v", cerr)

		cerr = m.Symlink("trace", "/archive/link")
		c.Check(errors.Is(cerr, fs.ErrPermission), "Symlink in source rejected: %v", cerr)

		c.Check(source.writeCalls() == 0, "source saw write calls: creates=%d mkdirs=%d removes=%d renames=%d symlinks=%d writeOpens=%d",
			source.creates, source.mkdirs, source.removes, source.renames, source.symlinks, source.writeOpens)

		// Rename out of the source is blocked before copy or delete.
		rerr = m.Rename("/archive/trace", "/work")
		c.Check(errors.Is(rerr, fs.ErrPermission), "outbound Rename rejected: %v", rerr)
		got, err = read(m, "/archive/trace")
		c.Check(err == nil && got == "original", "source unchanged after outbound rename: %q, %v", got, err)

		// Rename into the source is blocked and leaves the workspace intact.
		put(m, "/work", "scratch")
		rerr = m.Rename("/work", "/archive/other")
		c.Check(errors.Is(rerr, fs.ErrPermission), "inbound Rename rejected: %v", rerr)
		got, err = read(m, "/work")
		c.Check(err == nil && got == "scratch", "workspace unchanged after inbound rename: %q, %v", got, err)
		_, err = m.Stat("/archive/other")
		c.Check(errors.Is(err, fs.ErrNotExist), "no file materialised in source: %v", err)
		c.Check(source.renames == 0, "source Rename not called: %d", source.renames)

		// The workspace keeps normal read/write and rename behaviour.
		put(m, "/ws-a", "draft")
		got, err = read(m, "/ws-a")
		c.Check(err == nil && got == "draft", "workspace write/read: %q, %v", got, err)
		rerr = m.Rename("/ws-a", "/ws-b")
		c.Check(rerr == nil, "workspace Rename: %v", rerr)
		got, err = read(m, "/ws-b")
		c.Check(err == nil && got == "draft", "workspace file moved: %q, %v", got, err)

		// The original constructor stays writable on both sides.
		ossWorkspace, ossArchive := memfs.New(), memfs.New()
		rw := New(ossWorkspace, "/archive", ossArchive)
		put(rw, "/archive/note", "source-write")
		got, err = read(rw, "/archive/note")
		c.Check(err == nil && got == "source-write", "New source writable via Create: %q, %v", got, err)

		rf, err = rw.OpenFile("/archive/note", os.O_RDWR, 0)
		c.Check(err == nil, "New OpenFile O_RDWR on source: %v", err)
		if err == nil {
			_, werr := rf.WriteAt([]byte("SOURCE"), 0)
			cerr := rf.Close()
			c.Check(werr == nil && cerr == nil, "New source writable via OpenFile: write=%v close=%v", werr, cerr)
		}

		put(rw, "/work", "ws")
		rerr = rw.Rename("/work", "/archive/moved")
		c.Check(rerr == nil, "New inbound Rename: %v", rerr)
		got, err = read(rw, "/archive/moved")
		c.Check(err == nil && got == "ws", "New inbound rename content: %q, %v", got, err)

		rerr = rw.Rename("/archive/moved", "/back")
		c.Check(rerr == nil, "New outbound Rename: %v", rerr)
		got, err = read(rw, "/back")
		c.Check(err == nil && got == "ws", "New outbound rename content: %q, %v", got, err)
	})
}
