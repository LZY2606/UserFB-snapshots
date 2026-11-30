package mount

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"

	"github.com/go-git/go-billy/v6"
	"github.com/go-git/go-billy/v6/helper/polyfill"
)

var separator = string(filepath.Separator)

// Mount is a helper that allows to emulate the behavior of mount in memory.
// Very useful to create a temporal dir, on filesystem where is a performance
// penalty in doing so.
type Mount struct {
	underlying     billy.Filesystem
	source         billy.Filesystem
	mountpoint     string
	readOnlySource bool
}

// New creates a new filesystem wrapping up 'fs' the intercepts all the calls
// made to `mountpoint` path and redirecting it to `source` filesystem.
func New(fs billy.Basic, mountpoint string, source billy.Basic) *Mount {
	return &Mount{
		underlying: polyfill.New(fs),
		source:     polyfill.New(source),
		mountpoint: cleanPath(mountpoint),
	}
}

// NewReadOnlySource behaves like New, but the mounted source filesystem is
// exposed as read-only: its files can be read, listed and stat'ed, while any
// operation that would modify it is rejected with an error satisfying
// errors.Is(err, fs.ErrPermission). The underlying source is never asked to
// perform those writes. Reads from the source return handles that only allow
// reading; their write methods are rejected and no zero-copy Bytes view of the
// source content is provided.
func NewReadOnlySource(fs billy.Basic, mountpoint string, source billy.Basic) *Mount {
	h := New(fs, mountpoint, source)
	h.readOnlySource = true
	return h
}

// writeFlags are the OpenFile flags that request write access.
const writeFlags = os.O_WRONLY | os.O_RDWR | os.O_CREATE | os.O_TRUNC | os.O_APPEND

func hasWriteFlag(flag int) bool {
	return flag&writeFlags != 0
}

func permissionError(op, path string) error {
	return &os.PathError{Op: op, Path: cleanPath(path), Err: fs.ErrPermission}
}

func (h *Mount) Create(path string) (billy.File, error) {
	if h.readOnlySource && h.isMountpoint(path) {
		return nil, permissionError("create", path)
	}

	fs, fullpath := h.getBasicAndPath(path)
	if fullpath == "." {
		return nil, os.ErrInvalid
	}

	f, err := fs.Create(fullpath)
	return wrapFile(f, path), err
}

func (h *Mount) Open(path string) (billy.File, error) {
	fs, fullpath := h.getBasicAndPath(path)
	if fullpath == "." {
		return nil, os.ErrInvalid
	}

	f, err := fs.Open(fullpath)
	if err != nil {
		return nil, err
	}

	if h.readOnlySource && h.isMountpoint(path) {
		return wrapReadOnlyFile(f, path), nil
	}

	return wrapFile(f, path), nil
}

func (h *Mount) OpenFile(path string, flag int, mode fs.FileMode) (billy.File, error) {
	if h.readOnlySource && h.isMountpoint(path) && hasWriteFlag(flag) {
		return nil, permissionError("openfile", path)
	}

	fs, fullpath := h.getBasicAndPath(path)
	if fullpath == "." {
		return nil, os.ErrInvalid
	}

	f, err := fs.OpenFile(fullpath, flag, mode)
	if err != nil {
		return nil, err
	}

	if h.readOnlySource && h.isMountpoint(path) {
		return wrapReadOnlyFile(f, path), nil
	}

	return wrapFile(f, path), nil
}

func (h *Mount) Rename(from, to string) error {
	if h.readOnlySource && (h.isMountpoint(from) || h.isMountpoint(to)) {
		return permissionError("rename", from)
	}

	fromInSource := h.isMountpoint(from)
	toInSource := h.isMountpoint(to)

	var fromFS, toFS billy.Basic

	switch {
	case fromInSource && toInSource:
		from = h.mustRelToMountpoint(from)
		to = h.mustRelToMountpoint(to)
		return h.source.Rename(from, to)
	case !fromInSource && !toInSource:
		return h.underlying.Rename(from, to)
	case fromInSource && !toInSource:
		fromFS = h.source
		from = h.mustRelToMountpoint(from)
		toFS = h.underlying
		to = cleanPath(to)
	case !fromInSource && toInSource:
		fromFS = h.underlying
		from = cleanPath(from)
		toFS = h.source
		to = h.mustRelToMountpoint(to)
	}

	if err := copyPath(fromFS, toFS, from, to); err != nil {
		return err
	}

	return fromFS.Remove(from)
}

func (h *Mount) Stat(path string) (os.FileInfo, error) {
	fs, fullpath := h.getBasicAndPath(path)
	return fs.Stat(fullpath)
}

func (h *Mount) Remove(path string) error {
	if h.readOnlySource && h.isMountpoint(path) {
		return permissionError("remove", path)
	}

	fs, fullpath := h.getBasicAndPath(path)
	if fullpath == "." {
		return os.ErrInvalid
	}

	return fs.Remove(fullpath)
}

func (h *Mount) ReadDir(path string) ([]fs.DirEntry, error) {
	fs, fullpath, err := h.getDirAndPath(path)
	if err != nil {
		return nil, err
	}

	return fs.ReadDir(fullpath)
}

func (h *Mount) MkdirAll(filename string, perm fs.FileMode) error {
	if h.readOnlySource && h.isMountpoint(filename) {
		return permissionError("mkdir", filename)
	}

	fs, fullpath, err := h.getDirAndPath(filename)
	if err != nil {
		return err
	}

	return fs.MkdirAll(fullpath, perm)
}

func (h *Mount) Symlink(target, link string) error {
	fs, fullpath, err := h.getSymlinkAndPath(link)
	if err != nil {
		return err
	}

	resolved := filepath.Join(filepath.Dir(link), target)
	if h.isMountpoint(resolved) != h.isMountpoint(link) {
		return fmt.Errorf("invalid symlink, target is crossing filesystems")
	}

	if h.readOnlySource && h.isMountpoint(link) {
		return permissionError("symlink", link)
	}

	return fs.Symlink(target, fullpath)
}

func (h *Mount) Join(elem ...string) string {
	return h.underlying.Join(elem...)
}

func (h *Mount) Readlink(link string) (string, error) {
	fs, fullpath, err := h.getSymlinkAndPath(link)
	if err != nil {
		return "", err
	}

	return fs.Readlink(fullpath)
}

func (h *Mount) Lstat(path string) (os.FileInfo, error) {
	fs, fullpath, err := h.getSymlinkAndPath(path)
	if err != nil {
		return nil, err
	}

	return fs.Lstat(fullpath)
}

func (h *Mount) Underlying() billy.Basic {
	return h.underlying
}

// Capabilities implements the Capable interface.
func (h *Mount) Capabilities() billy.Capability {
	return billy.Capabilities(h.underlying) & billy.Capabilities(h.source)
}

func (h *Mount) getBasicAndPath(path string) (billy.Basic, string) {
	path = cleanPath(path)
	if !h.isMountpoint(path) {
		return h.underlying, path
	}

	return h.source, h.mustRelToMountpoint(path)
}

func (h *Mount) getDirAndPath(path string) (billy.Dir, string, error) {
	path = cleanPath(path)
	if !h.isMountpoint(path) {
		d, ok := h.underlying.(billy.Dir)
		if !ok {
			return nil, "", errors.New("underlying fs does not implement billy.Dir")
		}
		return d, path, nil
	}

	d, ok := h.source.(billy.Dir)
	if !ok {
		return nil, "", errors.New("source fs does not implement billy.Dir")
	}
	return d, h.mustRelToMountpoint(path), nil
}

func (h *Mount) getSymlinkAndPath(path string) (billy.Symlink, string, error) {
	path = cleanPath(path)
	if !h.isMountpoint(path) {
		sl, ok := h.underlying.(billy.Symlink)
		if !ok {
			return nil, "", errors.New("underlying fs does not implement billy.Symlink")
		}

		return sl, path, nil
	}

	sl, ok := h.source.(billy.Symlink)
	if !ok {
		return nil, "", errors.New("source fs does not implement billy.Symlink")
	}

	return sl, h.mustRelToMountpoint(path), nil
}

func (h *Mount) mustRelToMountpoint(path string) string {
	path = cleanPath(path)
	fullpath, err := filepath.Rel(h.mountpoint, path)
	if err != nil {
		panic(err)
	}

	return fullpath
}

func (h *Mount) isMountpoint(path string) bool {
	path = cleanPath(path)
	return path == h.mountpoint || strings.HasPrefix(path, h.mountpoint+separator)
}

func cleanPath(path string) string {
	path = filepath.FromSlash(path)
	rel, err := filepath.Rel(separator, path)
	if err == nil {
		path = rel
	}

	return filepath.Clean(path)
}

// copyPath copies a file across filesystems.
func copyPath(src, dst billy.Basic, srcPath, dstPath string) error {
	dstFile, err := dst.Create(dstPath)
	if err != nil {
		return err
	}

	srcFile, err := src.Open(srcPath)
	if err != nil {
		return err
	}

	_, err = io.Copy(dstFile, srcFile)
	if err != nil {
		return err
	}

	err = dstFile.Close()
	if err != nil {
		_ = srcFile.Close()
		return err
	}

	return srcFile.Close()
}

type file struct {
	billy.File
	name string
}

func wrapFile(f billy.File, filename string) billy.File {
	if f == nil {
		return nil
	}

	return &file{
		File: f,
		name: cleanPath(filename),
	}
}

func (f *file) Name() string {
	return f.name
}

// Bytes implements [billy.BytesFile] by forwarding to the wrapped file.
// It reports false when the wrapped file does not implement it.
func (f *file) Bytes() ([]byte, bool) {
	if b, ok := f.File.(billy.BytesFile); ok {
		return b.Bytes()
	}
	return nil, false
}

// readOnlyFile wraps a file opened from a read-only source. Reads are
// forwarded, while write and truncate operations are rejected without reaching
// the underlying file. It deliberately does not implement [billy.BytesFile].
type readOnlyFile struct {
	billy.File
	name string
}

func wrapReadOnlyFile(f billy.File, filename string) billy.File {
	if f == nil {
		return nil
	}

	return &readOnlyFile{
		File: f,
		name: cleanPath(filename),
	}
}

func (f *readOnlyFile) Name() string {
	return f.name
}

func (f *readOnlyFile) Write(p []byte) (int, error) {
	return 0, permissionError("write", f.name)
}

func (f *readOnlyFile) WriteAt(p []byte, off int64) (int, error) {
	return 0, permissionError("writeat", f.name)
}

func (f *readOnlyFile) Truncate(size int64) error {
	return permissionError("truncate", f.name)
}

// Bytes reports that no zero-copy view of the source content is available, so
// callers fall back to Read or ReadAt.
func (f *readOnlyFile) Bytes() ([]byte, bool) {
	return nil, false
}
